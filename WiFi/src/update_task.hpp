#pragma once
#include "connection.hpp"
#include <array>
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <utility>

namespace wifi::update {

enum class Action { Status, Check, Download, Install, Rollback };
inline bool online(Action a) {return a==Action::Check || a==Action::Download;}
inline bool applying(Action a) {return a==Action::Install || a==Action::Rollback;}

using Version=std::array<int,3>;
inline bool parse_version(const std::string& s,Version& v) {
    size_t i=0;
    for(int k=0;k<3;k++) {
        if(k && (i==s.size() || s[i++]!='.')) return false;
        size_t first=i;
        int part=0;
        while(i<s.size() && s[i]>='0' && s[i]<='9') {
            if(i-first>=9) return false;
            part=part*10+s[i++]-'0';
        }
        if(first==i || (i-first>1 && s[first]=='0')) return false;
        v[k]=part;
    }
    return i==s.size();
}

struct Reply {
    std::string current,other,error;
    bool newer=false;
    bool success() const {return error.empty() && !current.empty();}
    static Reply failure(const std::string& why) {return {"","",why,false};}
};

inline Reply decode(std::string line,bool success) {
    if(!line.empty() && line.back()=='\n') line.pop_back();
    if(!line.empty() && line.back()=='\r') line.pop_back();
    if(line.size()<=512 && line.find_first_of("\n\r\0",0,3)==std::string::npos) {
        if(line.compare(0,6,"ERROR ")==0 && line.size()>6) return Reply::failure(line.substr(6));
        auto split=line.find(' ',3);
        if(success && line.compare(0,3,"OK ")==0 && split!=std::string::npos) {
            Version a,b;
            auto current=line.substr(3,split-3),other=line.substr(split+1);
            if(parse_version(current,a) && a!=Version{} && parse_version(other,b))
                return {current,other,"",b>a};
        }
    }
    return Reply::failure("Could not read the updater response.");
}

// Run a fixed executable with a fixed subcommand and zero to three IPv4 DNS
// addresses. Only stdout carries the single-line reply. Never run a shell.
class Child {
#ifdef WIFI_UPDATE_CHILD_TEST
    static constexpr const char *path="/proc/self/exe"; // synthetic command fixture
#else
    static constexpr const char *path="/data/local/tmp/goggles-wifi/core-updater";
#endif
    pid_t pid=-1;
    int pipefd=-1;
    std::string output;
    void read_output() {
        char buf[513];
        while(output.size()<=512) {
            ssize_t n=read(pipefd,buf,sizeof(buf));
            if(n<=0) break;
            output.append(buf,n);
        }
    }
public:
    Child()=default;
    Child(const Child&)=delete;
    Child& operator=(const Child&)=delete;
    ~Child(){if(pipefd>=0) close(pipefd);}
    bool start(Action action,const std::vector<std::string>& dns) {
        if(pid>0 || dns.size()>3) return false;
        constexpr const char *verbs[]={"status","check","download","install","rollback"};
        const char *args[6]={path,verbs[static_cast<int>(action)]};
        for(size_t i=0;i<dns.size();i++) args[i+2]=dns[i].c_str();
        int ends[2];
        if(pipe2(ends,O_CLOEXEC)) return false;
        if(fcntl(ends[0],F_SETFL,O_NONBLOCK)<0) {
            close(ends[0]); close(ends[1]); return false;
        }
        auto parent=getpid();
        pid=fork();
        if(pid==0) {
            if(!applying(action) && (prctl(PR_SET_PDEATHSIG,SIGTERM) || getppid()!=parent)) _exit(126);
            close(ends[0]);
            if(dup2(ends[1],STDOUT_FILENO)<0) _exit(126);
            close(ends[1]);
            int nullfd=open("/dev/null",O_RDWR|O_CLOEXEC);
            if(nullfd<0 || dup2(nullfd,STDERR_FILENO)<0 || dup2(nullfd,STDIN_FILENO)<0) _exit(126);
            execv(path,const_cast<char *const *>(args));
            _exit(127);
        }
        close(ends[1]);
        if(pid<0) {close(ends[0]);return false;}
        pipefd=ends[0];
        output.clear();
        return true;
    }
    void cancel(bool force=false) {if(pid>0) kill(pid,force?SIGKILL:SIGTERM);}
    bool poll(Reply& result) {
        if(pid<=0) return false;
        read_output();
        int status=0;
        auto child=waitpid(pid,&status,WNOHANG);
        if(!child || (child<0 && errno==EINTR)) return false;
        read_output();
        close(pipefd);
        pipefd=-1;
        pid=-1;
        if(child<0 || !WIFEXITED(status)) result=Reply::failure("Updater stopped unexpectedly.");
        else if(WEXITSTATUS(status)==127) result=Reply::failure("Core updater is missing. Reinstall it from the companion app.");
        else result=decode(output,WEXITSTATUS(status)==0);
        return true;
    }
};

// The launcher owns one task, so polling continues even if the display closes
// during an install. Never interrupt an install or rollback from the 5D menu.
template<class Link=Connection,class Process=Child,class Timer=std::chrono::steady_clock>
class Task {
    using Sec=std::chrono::seconds;
    enum class Phase { Idle, Connecting, Running, Stopping, Finished };
    Process child;
    Link link;
    Phase phase=Phase::Idle;
    typename Timer::time_point deadline{};
    Action action=Action::Status;
    Reply result;
    void fail(const char *why) {
        link.release();
        result=Reply::failure(why);
        phase=Phase::Finished;
    }
    void launch() {
        if(!child.start(action,online(action)?link.dns():std::vector<std::string>{})) {
            fail("Could not start the Core updater.");
            return;
        }
        deadline=Timer::now()+Sec(action==Action::Download?120:action==Action::Check?60:15);
        phase=Phase::Running;
    }
    void stop(const char *error) {
        link.release();
        result=error?Reply::failure(error):Reply{};
        child.cancel();
        deadline=Timer::now()+Sec(2);
        phase=Phase::Stopping;
    }
public:
    bool connecting() const {return phase==Phase::Connecting;}
    bool busy() const {return connecting() || phase==Phase::Running || phase==Phase::Stopping;}
    Action operation() const {return action;}
    bool finished() const {return phase==Phase::Finished;}
    const Reply& reply() const {return result;}

    void start(Action a) {
        if(busy()) return;
        result={};
        action=a;
        if(!online(a)) {launch();return;}
        if(!link.request()) {fail("Wi-Fi is unavailable.");return;}
        deadline=Timer::now()+Sec(55);
        phase=Phase::Connecting;
    }
    void close() {
        if(phase==Phase::Running) {
            if(!applying(action)) stop(nullptr);
        } else if(phase!=Phase::Stopping) {
            link.release();
            phase=Phase::Idle;
        }
    }
    void poll() {
        if(!busy()) return;
        auto now=Timer::now();
        if(connecting()) {
            if(link.connected()) launch();
            else if(link.has_status() && !link.configured()) fail("Save a network under More > Wi-Fi first.");
            else if(now>=deadline) fail("Could not connect. Check your Wi-Fi settings.");
            return;
        }
        Reply r;
        if(child.poll(r)) {
            if(phase==Phase::Running) result=std::move(r);
            link.release();
            phase=(result.error.empty() && result.current.empty())?Phase::Idle:Phase::Finished;
        } else if(phase==Phase::Stopping) {
            if(now>=deadline) child.cancel(true);
        } else if(online(action) && !link.connected()) {
            stop("Wi-Fi disconnected. Try again.");
        } else if(!applying(action) && now>=deadline) {
            stop("The update request timed out.");
        }
    }
};
} // namespace wifi::update
