#pragma once
#include "dhcp.hpp"
#include "networks.hpp"
#include "profiles.hpp"
#include <array>
#include <chrono>
#include <cstdio>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <net/if.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace wifi {
inline bool other_wifi() {
    DIR* d=opendir("/proc");
    if(!d) return true;
    bool found=false;
    while(auto e=readdir(d)) {
        if(e->d_name[0]<'0' || e->d_name[0]>'9') continue;
        std::ifstream comm(std::string("/proc/")+e->d_name+"/comm");
        std::string name;
        std::getline(comm,name);
        if(name=="hostapd" || name=="wpa_supplicant") {found=true; break;}
    }
    closedir(d);
    return found;
}
inline bool remote_debugging() {
    for(auto file:{"/proc/net/tcp","/proc/net/tcp6"}) {
        std::ifstream in(file);
        std::string row;
        while(std::getline(in,row)) {
            std::istringstream fields(row);
            std::string id,local,peer,st;
            fields>>id>>local>>peer>>st;
            if(st=="0A" && local.size()>5 && local.substr(local.size()-5)==":15B3" &&
               local!="0100007F:15B3") return true;
        }
    }
    return false;
}
inline int wlan_flags(int change=0) {
    int s=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
    if(s<0) return -1;
    ifreq req{};
    strcpy(req.ifr_name,"wlan0");
    int rc=ioctl(s,SIOCGIFFLAGS,&req);
    if(!rc && change) {
        if(change>0) req.ifr_flags|=IFF_UP;
        else req.ifr_flags&=~IFF_UP;
        rc=ioctl(s,SIOCSIFFLAGS,&req);
    }
    close(s);
    return rc ? -1 : req.ifr_flags;
}

class Radio {
    using Clock=std::chrono::steady_clock;
    using Seconds=std::chrono::seconds;
    Clock::time_point deadline{},check{};
    State view;
    Dhcp dhcp;
    std::string joining,dir;
    int control=-1;
    pid_t child=-1;
    bool raised=false,scan_done=false,bad_key=false,has_ip_request=false;
    bool alive() {
        if(child<=0) return false;
        if(waitpid(child,nullptr,WNOHANG)==0) return true;
        child=-1; return false;
    }
    // An unnamed (kernel-autobound) local socket. No network listener or
    // credentials in process arguments, shell history or persistent files.
    bool socket_open() {
        sockaddr_un a{};
        a.sun_family=AF_UNIX;
        int s=socket(AF_UNIX,SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
        if(s<0) return false;
        if(bind(s,(sockaddr*)&a,offsetof(sockaddr_un,sun_path))) {close(s); return false;}
        snprintf(a.sun_path,sizeof(a.sun_path),"%s/wlan0",dir.c_str());
        if(::connect(s,(sockaddr*)&a,sizeof(a))) {close(s); return false;}
        control=s; return true;
    }
    std::string receive(int wait) {
        pollfd p{control,POLLIN,0};
        auto until=Clock::now()+std::chrono::milliseconds(wait);
        for(int i=0;i<64;++i) {
            int ms=std::max(0,int(std::chrono::duration_cast<std::chrono::milliseconds>(until-Clock::now()).count()));
            if(poll(&p,1,ms)<=0) break;
            char data[16384];
            ssize_t n=recv(control,data,sizeof(data),0);
            if(n<=0) break;
            std::string msg(data,n);
            if(msg[0]!='<') return msg;
            if(msg.find("CTRL-EVENT-SCAN-RESULTS")!=std::string::npos) scan_done=true;
            if(msg.find("WRONG_KEY")!=std::string::npos || msg.find("AUTH_FAILED")!=std::string::npos)
                bad_key=true;
        }
        return {};
    }
    std::string cmd(const std::string& request) {
        if(control<0 || send(control,request.data(),request.size(),MSG_NOSIGNAL)!=ssize_t(request.size()))
            return {};
        return receive(600);
    }
    bool ok(const std::string& request) {return cmd(request)=="OK\n";}
    bool fail(const char* reason) {view.status=reason; return false;}
    bool start() {
        if(alive() && control>=0) return true;
        stop();
        if(other_wifi()) return fail("Wi-Fi is in use by another service.");
        if(!if_nametoindex("wlan0")) {
            pid_t pid=fork();
            if(!pid) {
                execl("/system/bin/insmod","insmod","/system/lib/modules/sprdwl_ng.ko",(char*)nullptr);
                _exit(1);
            }
            if(pid<0) return fail("Cannot start Wi-Fi.");
            while(waitpid(pid,nullptr,0)<0 && errno==EINTR) {}
            for(int i=0;i<40 && !if_nametoindex("wlan0");++i) usleep(50000);
        }
        int orig=wlan_flags();
        if(orig<0) return fail("Wi-Fi driver is unavailable.");
        if((orig&IFF_UP) || other_wifi()) return fail("Wi-Fi is already in use.");
        if(wlan_flags(1)<0) return fail("Cannot enable Wi-Fi.");
        raised=true;
        char tmp[]="/tmp/ggwifi-XXXXXX";
        if(!mkdtemp(tmp)) return fail("Cannot create a Wi-Fi session.");
        dir=tmp;
        // The stock supplicant switches to Android's wifi UID before opening its socket.
        if(chown(tmp,1010,1010)) return fail("Cannot initialise Wi-Fi.");
        child=fork();
        if(child==0) {
            prctl(PR_SET_PDEATHSIG,SIGTERM);
            execl("/system/bin/wpa_supplicant","wpa_supplicant","-qq","-Dnl80211","-i","wlan0","-C",tmp,(char*)nullptr);
            _exit(1);
        }
        for(int i=0;i<60 && alive();++i) {
            if(socket_open()) {
                if(ok("ATTACH")) return true;
                break;
            }
            usleep(50000);
        }
        return fail("Wi-Fi did not start. Try again.");
    }
    void drop() {
        dhcp.stop(); has_ip_request=false;
        if(control>=0) ok("REMOVE_NETWORK all");
        joining.clear(); view.busy=view.connected=false; view.current.clear();
    }
    void abort_join(const char* reason) {drop(); view.status=reason;}
public:
    ~Radio(){stop();}
    bool active() const {return view.connected || view.busy;}
    void stop(){
        drop();
        if(control>=0) {close(control); control=-1;}
        if(alive()) {
            kill(child,SIGTERM);
            for(int i=0;i<30 && alive();++i) usleep(30000);
            if(alive()) {kill(child,SIGKILL); waitpid(child,nullptr,0); child=-1;}
        }
        if(!dir.empty()) {
            unlink((dir+"/wlan0").c_str());
            unlink((dir+"/p2p-dev-wlan0").c_str());
            rmdir(dir.c_str()); dir.clear();
        }
        if(raised && !other_wifi()) wlan_flags(-1);
        raised=false; view.scanning=false;
    }
    bool scan() {
        if(view.busy || view.scanning) return false;
        if(!start()) {stop();return true;}
        receive(0); scan_done=false;
        auto response=cmd("SCAN");
        if(response!="OK\n" && response.find("FAIL-BUSY")!=0) {
            view.status="Scan unavailable. Try again."; return true;
        }
        view.scanning=true; view.status.clear();
        deadline=Clock::now()+Seconds(10);
        return true;
    }
    bool join(const Profile& p) {
        if(control<0 || view.scanning || view.busy) return false;
        const auto& ssid=p.ssid;
        if(!profile_detail::valid(p)) return false;
        auto it=std::find_if(view.networks.begin(),view.networks.end(),[&](auto& n){return n.ssid==ssid;});
        if(it==view.networks.end() || it->security==Security::Unsupported ||
           (it->security==Security::Open)!=p.psk.empty()) return false;
        if(remote_debugging()) return fail("Network debugging is active. Cannot join.");
        drop();
        std::string id=cmd("ADD_NETWORK");
        if(!id.empty() && id.back()=='\n') id.pop_back();
        if(id.empty() || id.find_first_not_of("0123456789")!=std::string::npos) return false;
        std::string set="SET_NETWORK "+id+" ";
        bad_key=false;
        bool ready=ok(set+"ssid "+hex_name(ssid)) &&
            (p.psk.empty()?ok(set+"key_mgmt NONE"):
                (ok(set+"key_mgmt WPA-PSK") && ok(set+"proto RSN") && ok(set+"psk "+p.psk))) &&
            ok("SELECT_NETWORK "+id);
        if(!ready) {drop();return false;}
        joining=ssid; view.status="Connecting..."; view.busy=true;
        deadline=Clock::now()+Seconds(22); check={};
        return true;
    }
    void tick() {
        if(control<0) return;
        if(!alive()) {stop(); view.status="Wi-Fi stopped. Scan again.";return;}
        receive(0);
        auto now=Clock::now();
        if(view.scanning && (scan_done || now>=deadline)) {
            auto response=cmd("SCAN_RESULTS");
            view.networks=parse_scan(response);
            view.scanning=false;
            view.status=response.empty()?"Scan failed. Try again.":view.connected?"Connected":"";
        }
        if(!active() || now<check) return;
        check=now+std::chrono::milliseconds(view.busy?300:1500);
        if(remote_debugging()) {abort_join("Network debugging is active. Disconnected.");return;}
        if(bad_key) {abort_join("Incorrect password. Try again.");return;}
        auto status=cmd("STATUS");
        if(status.find("wpa_state=COMPLETED\n")!=std::string::npos) {
            if(!has_ip_request) {
                if(!dhcp.start()) {abort_join("Could not request an address.");return;}
                has_ip_request=true; view.status="Getting IP address...";
                deadline=now+Seconds(18);
            }
            if(dhcp.ready()) {
                view.busy=false; view.connected=true; view.current=joining;
                view.status="Connected";
            } else if(dhcp.failed() || now>=deadline) abort_join("Could not get an IP address.");
        } else if(view.connected || has_ip_request) abort_join("Connection lost.");
        else if(now>=deadline) abort_join("Could not connect. Check the password.");
    }
    State state(){tick();return view;}
    const State& snapshot() const {return view;}
    std::vector<std::string> dns() {return view.connected ? dhcp.dns() : std::vector<std::string>{};}
    void disconnect(){drop(); view.status.clear();}
};
} // namespace wifi
