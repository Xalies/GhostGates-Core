#pragma once
// App-side Wi-Fi request. Keep the Connection alive while the app needs Wi-Fi.
// request() starts a non-blocking request; connected() reports actual readiness.
#include <arpa/inet.h>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace wifi {
namespace request_detail {
constexpr char endpoint[]="/data/local/tmp/goggles-wifi/requests.sock";
inline bool address(const std::string& path,sockaddr_un& a) {
    if(path.empty() || path.size()>=sizeof(a.sun_path) || path.find('\0')!=std::string::npos) return false;
    a.sun_family=AF_UNIX;
    memcpy(a.sun_path,path.c_str(),path.size()+1);
    return true;
}
inline bool same_user(int fd) {
    ucred peer{};
    socklen_t len=sizeof(peer);
    return !getsockopt(fd,SOL_SOCKET,SO_PEERCRED,&peer,&len) && len==sizeof(peer) && peer.uid==geteuid();
}

// Two flags, a DNS address count and at most three IPv4 addresses. No SSID or key.
struct Status {
    uint8_t connected,configured,count;
    uint8_t dns[3][4];
};
static_assert(sizeof(Status)==15);
} // namespace request_detail

class Connection {
    std::string path;
    int fd=-1;
    bool received=false;
    request_detail::Status status{};

    void update() {
        while(fd>=0) {
            request_detail::Status next{};
            auto n=recv(fd,&next,sizeof(next),MSG_TRUNC);
            if(n<0 && errno==EINTR) continue;
            if(n<0 && (errno==EAGAIN || errno==EWOULDBLOCK)) return;
            if(n!=ssize_t(sizeof(next)) || next.count>3) {release();return;}
            status=next;
            received=true;
        }
    }
public:
    explicit Connection(std::string socket_path=request_detail::endpoint):path(socket_path){}
    Connection(const Connection&)=delete;
    Connection& operator=(const Connection&)=delete;
    ~Connection(){release();}

    bool request() {
        update();
        if(fd>=0) return true;
        sockaddr_un a{};
        if(!request_detail::address(path,a)) return false;
        fd=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
        if(fd<0) return false;
        if(connect(fd,(sockaddr*)&a,sizeof(a)) || !request_detail::same_user(fd)) {
            release();return false;
        }
        return true;
    }
    void release(){
        if(fd>=0) close(fd);
        fd=-1; status={}; received=false;
    }
    bool has_status(){update();return received;}
    bool connected(){update();return status.connected;}
    bool configured(){update();return status.configured;}
    std::vector<std::string> dns() {
        update();
        std::vector<std::string> result;
        char ip[INET_ADDRSTRLEN];
        for(int i=0;i<status.count;i++)
            if(inet_ntop(AF_INET,status.dns[i],ip,sizeof(ip))) result.emplace_back(ip);
        return result;
    }
};
} // namespace wifi
