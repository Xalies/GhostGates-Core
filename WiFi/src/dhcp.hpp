#pragma once

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <ifaddrs.h>
#include <string>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace wifi {
namespace dhcp_detail {

// BusyBox udhcpc reserves descriptors 3 and 4 for its signal pipe.
constexpr int callback_fd = 9;
constexpr const char* metric = "42760";
#ifdef WIFI_DHCP_MOCK
constexpr const char* busybox = "/proc/self/exe";
constexpr const char* ip = "/proc/self/exe";
#else
constexpr const char* busybox = "/sbin/busybox";
constexpr const char* ip = "/system/bin/ip";
#endif

enum class Action : uint32_t { failure, clear, apply };
struct Event {
    Action action = Action::failure;
    uint32_t address = 0, prefix = 0, router = 0;
    uint32_t dns[3]{};
};

inline bool ipv4(const char* text, uint32_t& value) {
    in_addr addr{};
    if (!text || inet_pton(AF_INET, text, &addr) != 1) return false;
    value = ntohl(addr.s_addr);
    const auto first = value >> 24;
    return first != 0 && first != 127 && first < 224;
}

inline std::string dotted(uint32_t value) {
    char text[INET_ADDRSTRLEN]{};
    in_addr addr{htonl(value)};
    return inet_ntop(AF_INET, &addr, text, sizeof(text)) ? text : "";
}

// These fields come from a DHCP server. Only binary numeric values pass to
// the service. Never forward arbitrary environment strings to the ip process.
inline bool addresses(const char* list, uint32_t* out, size_t maximum) {
    if (!list) return true;
    size_t used = 0;
    while (*list) {
        list += std::strspn(list, " \t");
        if (!*list) break;
        const auto n = std::strcspn(list, " \t");
        uint32_t address;
        if (n >= INET_ADDRSTRLEN || !ipv4(std::string(list, n).c_str(), address)) return false;
        if (used < maximum) out[used++] = address;
        list += n;
    }
    return true;
}

inline Event parse(const char* event) {
    const char* device = std::getenv("interface");
    if (!device || std::strcmp(device, "wlan0") || !event) return {};
    Event lease;
    if (!std::strcmp(event, "deconfig")) {
        lease.action = Action::clear;
        return lease;
    }
    // nak and leasefail both tear down any active lease.
    if (std::strcmp(event, "bound") && std::strcmp(event, "renew")) return {};
    const char* subnet = std::getenv("subnet");
    in_addr mask{};
    if (!subnet || inet_pton(AF_INET, subnet, &mask) != 1) return {};
    const uint32_t hosts = ~ntohl(mask.s_addr);
    if (hosts == UINT32_MAX || (hosts & (hosts + 1))) return {};
    lease.prefix = __builtin_popcount(ntohl(mask.s_addr));
    auto usable = [hosts](uint32_t value) {
        return hosts < 2 || ((value & hosts) != 0 && (value & hosts) != hosts);
    };
    if (!ipv4(std::getenv("ip"), lease.address) || !usable(lease.address) ||
        !addresses(std::getenv("router"), &lease.router, 1) ||
        !addresses(std::getenv("dns"), lease.dns, 3)) return {};
    if (lease.router && (!usable(lease.router) || lease.router == lease.address ||
                         ((lease.router ^ lease.address) & ~hosts))) return {};
    lease.action = Action::apply;
    return lease;
}

inline bool unconfigured() {
#ifdef WIFI_DHCP_MOCK
    return true;
#else
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return false;
    bool available = true;
    for (auto* i = list; i; i = i->ifa_next) {
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && !std::strcmp(i->ifa_name, "wlan0")) {
            available = false;
            break;
        }
    }
    freeifaddrs(list);
    return available;
#endif
}

inline void silence() {
    const int fd = open("/dev/null", O_RDWR);
    if (fd < 0) _exit(126);
    for (int i = 0; i < 3; ++i) if (dup2(fd, i) < 0) _exit(126);
    if (fd > 2) close(fd);
}

using Clock = std::chrono::steady_clock;
inline bool running(pid_t pid, int& status) {
    pid_t result;
    do { result = waitpid(pid, &status, WNOHANG); } while (result < 0 && errno == EINTR);
    if (result < 0) status = -1;
    return result == 0;
}

// Only wait for our own short-lived ip commands or an explicit DHCP release.
// Lease acquisition itself is asynchronous.
inline bool finish(pid_t pid, int timeout_ms) {
    const auto end = Clock::now() + std::chrono::milliseconds(timeout_ms);
    int status = 0;
    while (running(pid, status)) {
        if (Clock::now() >= end) {
            kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            return false;
        }
        usleep(2000);
    }
    return status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

inline bool configure(const Event& lease, bool route, bool add) {
    const auto address = dotted(lease.address) + "/" + std::to_string(lease.prefix);
    const auto gateway = dotted(lease.router);
    const char* verb = add ? "add" : "del";
    const pid_t pid = fork();
    if (pid < 0) return false;
    if (!pid) {
        silence();
        char* const empty[] = {nullptr};
        if (route)
            execle(ip, "ip", "route", verb, "default", "via", gateway.c_str(),
                   "dev", "wlan0", "metric", metric, nullptr, empty);
        else
            execle(ip, "ip", "addr", verb, address.c_str(), "dev", "wlan0", nullptr, empty);
        _exit(127);
    }
    return finish(pid, 250);
}

} // namespace dhcp_detail

// Called in the short-lived executable started by udhcpc -s. The service alone
// owns network changes so an unrelated invocation cannot add or remove routes.
inline int dhcp_event(const char* event) {
    using namespace dhcp_detail;
    const Event lease = parse(event);
    return send(callback_fd, &lease, sizeof(lease), MSG_NOSIGNAL | MSG_DONTWAIT)
           == ssize_t(sizeof(lease)) ? 0 : 1;
}

class Dhcp {
    using Event = dhcp_detail::Event;
    using Clock = dhcp_detail::Clock;
    pid_t child = -1;
    int events = -1;
    Event active{};
    Clock::time_point deadline{};
    bool error = false;

    void clear() {
        // Never flush a device, replace a route, or delete a failed addition.
        if (active.router) dhcp_detail::configure(active, true, false);
        if (active.address) dhcp_detail::configure(active, false, false);
        active = {};
    }

    bool install(const Event& lease) {
        using namespace dhcp_detail;
        if (active.address != lease.address || active.prefix != lease.prefix) {
            clear();
            if (!unconfigured() || !configure(lease, false, true)) return false;
            active.address = lease.address;
            active.prefix = lease.prefix;
        }
        if (active.router != lease.router) {
            if (active.router) configure(active, true, false);
            active.router = 0;
            if (lease.router && !configure(lease, true, true)) return false;
        }
        active = lease;
        return true;
    }

    bool fail() {
        stop();
        error = true;
        return false;
    }

    void update() {
        using namespace dhcp_detail;
        if (child < 0) return;
        int status;
        if (!running(child, status)) {
            child = -1;
            fail();
            return;
        }
        for (;;) {
            Event next;
            const auto n = recv(events, &next, sizeof(next), MSG_DONTWAIT | MSG_TRUNC);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            if (n != ssize_t(sizeof(next)) || next.action == Action::failure) {
                fail();
                return;
            }
            if (next.action == Action::clear) {
                clear();
                deadline = Clock::now() + std::chrono::seconds(18);
            } else if (next.action != Action::apply || !install(next)) {
                fail();
                return;
            }
        }
        if (!active.address && Clock::now() > deadline) fail();
    }

public:
    Dhcp() = default;
    Dhcp(const Dhcp&) = delete;
    Dhcp& operator=(const Dhcp&) = delete;
    ~Dhcp() { stop(); }

    bool start() {
        using namespace dhcp_detail;
        stop();
        int pair[2];
        if (!unconfigured() ||
            socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, pair)) return fail();
        const pid_t parent = getpid();
        const auto script = "/proc/" + std::to_string(parent) + "/exe";
        child = fork();
        if (child == 0) {
            close(pair[0]);
            if (prctl(PR_SET_PDEATHSIG, SIGTERM) || getppid() != parent ||
                dup2(pair[1], callback_fd) < 0 || fcntl(callback_fd, F_SETFD, 0) < 0) _exit(126);
            if (pair[1] != callback_fd) close(pair[1]);
            silence();
            char* const empty[] = {nullptr};
            execle(busybox, "busybox", "udhcpc", "-f", "-R", "-n", "-t", "4", "-T", "3",
                   "-i", "wlan0", "-s", script.c_str(), nullptr, empty);
            _exit(127);
        }
        close(pair[1]);
        events = pair[0];
        if (child < 0) return fail();
        deadline = Clock::now() + std::chrono::seconds(18);
        return true;
    }

    bool ready() { update(); return active.address != 0; }
    bool failed() { update(); return error; }
    std::vector<std::string> dns() {
        update();
        std::vector<std::string> result;
        for (auto server : active.dns) if (server) result.push_back(dhcp_detail::dotted(server));
        return result;
    }
    void stop() {
        int status;
        if (child > 0 && dhcp_detail::running(child, status)) {
            kill(child, SIGTERM); // udhcpc -R releases the lease before exiting.
            dhcp_detail::finish(child, 180);
        }
        if (events >= 0) close(events);
        events = -1;
        child = -1;
        clear();
        error = false;
    }
};
} // namespace wifi
