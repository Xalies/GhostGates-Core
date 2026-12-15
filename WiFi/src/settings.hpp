#pragma once

#include "profiles.hpp"
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace wifi {

struct Settings {
    bool automatic = false;
    Profile saved;
};

namespace settings_detail {

inline bool valid_saved(const Profile& p) {
    if (p.ssid.empty()) return p.psk.empty();
    return !p.psk.empty() && profile_detail::valid(p);
}

struct File {
    int fd = -1;
    File() = default;
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    ~File() { if (fd >= 0) close(fd); }
};

// Walk from an anchored directory descriptor. O_NOFOLLOW on the final
// settings file alone would still allow a symlink in any earlier component.
inline bool directory(const std::string& path, bool create, File& dir, std::string& name) {
    const auto last = path.rfind('/');
    if (last == std::string::npos || path.find('\0') != std::string::npos ||
        path.find("//") != std::string::npos) return false;
    name = path.substr(last + 1);
    if (name.empty() || name == "." || name == "..") return false;
    constexpr int flags = O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
    const bool absolute = path.front() == '/';
    dir.fd = open(absolute ? "/" : ".", O_PATH | flags);
    if (dir.fd < 0 || last == 0) return false;
    for (size_t start = absolute ? 1 : 0; start < last;) {
        const auto end = path.find('/', start);
        const auto part = path.substr(start, end - start);
        if (part.empty() || part == "." || part == "..") return false;
        const bool leaf = end == last;
        if (leaf && create && mkdirat(dir.fd, part.c_str(), 0700) && errno != EEXIST) return false;
        const int next = openat(dir.fd, part.c_str(), flags | (leaf ? O_RDONLY : O_PATH));
        if (next < 0) return false;
        close(dir.fd);
        dir.fd = next;
        start = end + 1;
    }
    struct stat st{};
    return !fstat(dir.fd, &st) && st.st_uid == geteuid() && (st.st_mode & 0777) == 0700;
}

inline bool private_file(const struct stat& st) {
    return S_ISREG(st.st_mode) && st.st_uid == geteuid() && st.st_nlink == 1 &&
           (st.st_mode & 0777) == 0600;
}

// Magic/version, automatic byte, SSID byte count, raw SSID and derived key.
// An empty SSID ends the record. No password or open network is serialised.
constexpr char magic[] = "GWF1";
constexpr size_t header_size = sizeof(magic) - 1 + 2;

} // namespace settings_detail

inline bool load_settings(const std::string& path, Settings& out) {
    using namespace settings_detail;
    File dir, file;
    std::string name;
    if (!directory(path, false, dir, name)) return false;
    file.fd = openat(dir.fd, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    struct stat st{};
    if (file.fd < 0 || fstat(file.fd, &st) || !private_file(st) ||
        st.st_size < off_t(header_size) || st.st_size > off_t(header_size + 32 + 64)) return false;
    std::string data(size_t(st.st_size), '\0');
    for (size_t pos = 0; pos < data.size();) {
        const auto n = read(file.fd, data.data() + pos, data.size() - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        pos += n;
    }
    const auto flag = static_cast<unsigned char>(data[header_size - 2]);
    const auto len = static_cast<unsigned char>(data[header_size - 1]);
    if (data.compare(0, sizeof(magic) - 1, magic) || flag > 1 || len > 32 ||
        data.size() != header_size + len + (len ? 64 : 0)) return false;
    Settings s{flag != 0, {data.substr(header_size, len), data.substr(header_size + len)}};
    if (!valid_saved(s.saved)) return false;
    out = std::move(s);
    return true;
}

inline bool save_settings(const std::string& path, const Settings& value) {
    using namespace settings_detail;
    if (!valid_saved(value.saved)) return false;
    File dir;
    std::string name;
    if (!directory(path, true, dir, name)) return false;
    struct stat st{};
    if (fstatat(dir.fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!private_file(st)) return false;
    } else if (errno != ENOENT) return false;

    std::string data(magic);
    data += char(value.automatic);
    data += char(value.saved.ssid.size());
    data += value.saved.ssid;
    data += value.saved.psk;

    std::string tmp;
    int fd = -1;
    for (int i = 0; i < 32; ++i) {
        tmp = name + ".tmp." + std::to_string(getpid()) + "." + std::to_string(i);
        fd = openat(dir.fd, tmp.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd >= 0) break;
        if (errno != EEXIST) return false;
    }
    if (fd < 0) return false;
    bool ok = fchmod(fd, 0600) == 0;
    for (size_t pos = 0; ok && pos < data.size();) {
        const auto n = write(fd, data.data() + pos, data.size() - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) ok = false;
        else pos += n;
    }
    if (ok) ok = fsync(fd) == 0;
    if (close(fd) != 0) ok = false;
    if (!ok || renameat(dir.fd, tmp.c_str(), dir.fd, name.c_str())) {
        unlinkat(dir.fd, tmp.c_str(), 0);
        return false;
    }
    return fsync(dir.fd) == 0;
}

} // namespace wifi
