#pragma once
#include "connection.hpp"
#include <algorithm>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>

namespace wifi {
class Requests {
    struct App {
        int fd;
        bool sent=false;
        request_detail::Status last{};
    };
    std::vector<App> apps;
    std::string path;
    int listener=-1,dir=-1;
    static constexpr size_t maximum=32;

    void stop() {
        for(auto& app:apps) close(app.fd);
        apps.clear();
        if(listener>=0) {close(listener);unlink(path.c_str());listener=-1;}
        if(dir>=0) {close(dir);dir=-1;}
    }
public:
    explicit Requests(std::string socket_path=request_detail::endpoint):path(socket_path){}
    Requests(const Requests&)=delete;
    Requests& operator=(const Requests&)=delete;
    ~Requests(){stop();}

    bool start() {
        if(listener>=0) return true;
        sockaddr_un a{};
        if(!request_detail::address(path,a) || path[0]!='/') return false;
        dir=open(path.substr(0,path.rfind('/')).c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
        struct stat st{};
        // Lock the service's private directory before clearing a stale socket.
        if(dir<0 || fstat(dir,&st) || st.st_uid!=geteuid() || (st.st_mode&0077) ||
           flock(dir,LOCK_EX|LOCK_NB)) {stop();return false;}
        if(!lstat(path.c_str(),&st) && S_ISSOCK(st.st_mode) && st.st_uid==geteuid())
            unlink(path.c_str());
        int fd=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
        if(fd<0 || bind(fd,(sockaddr*)&a,sizeof(a))) {
            if(fd>=0) close(fd);
            stop();return false;
        }
        listener=fd;
        if(chmod(path.c_str(),0600) || listen(fd,maximum)) {stop();return false;}
        return true;
    }

    size_t poll() {
        if(listener<0) return 0;
        for(size_t i=0;i<maximum;i++) {
            int fd=accept4(listener,nullptr,nullptr,SOCK_CLOEXEC|SOCK_NONBLOCK);
            if(fd<0) break;
            if(apps.size()<maximum && request_detail::same_user(fd)) apps.push_back({fd});
            else close(fd);
        }
        // Requests are held by open descriptors. There is no inbound command
        // stream. A closed peer, a protocol error or unexpected data releases it.
        apps.erase(std::remove_if(apps.begin(),apps.end(),[](App& app){
            char c;
            if(recv(app.fd,&c,1,MSG_PEEK)<0 &&
               (errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR)) return false;
            close(app.fd);return true;
        }),apps.end());
        return apps.size();
    }

    void publish(bool connected,bool configured,const std::vector<std::string>& dns) {
        request_detail::Status s{};
        s.connected=connected;
        s.configured=configured;
        if(connected) for(auto& ip:dns) {
            if(s.count==3) break;
            if(inet_pton(AF_INET,ip.c_str(),s.dns[s.count])==1) ++s.count;
        }
        for(auto& app:apps) {
            if(app.sent && !memcmp(&app.last,&s,sizeof(s))) continue;
            if(send(app.fd,&s,sizeof(s),MSG_NOSIGNAL)==ssize_t(sizeof(s))) {
                app.last=s;app.sent=true;
            }
        }
    }
};
} // namespace wifi
