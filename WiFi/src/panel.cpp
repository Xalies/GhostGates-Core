#include "radio.hpp"
#include "policy.hpp"
#include "requests.hpp"
#include "canvas.hpp"
#ifdef GG_CORE_UPDATES
#include "updates.hpp"
#endif
#include <linux/input.h>
#include <sys/stat.h>
extern "C" {
#include "../../Goggles/src/g3hal.h"
}

namespace wifi {
constexpr char dir[]="/data/local/tmp/goggles-wifi";
static volatile sig_atomic_t done;
static Radio radio;
static Requests apps;
#ifdef GG_CORE_UPDATES
static update::Task<> updater;
#endif
static Policy<Radio>& policy() {
    static Policy<Radio> instance(radio,std::string(dir)+"/private/settings");
    return instance;
}
static void service() {
#ifdef GG_CORE_UPDATES
    // Continue to reap cancelled checks and finish an offline install when
    // the pilot has already left the menu. The radio follows request lifetime.
    updater.poll();
#endif
    auto count=apps.poll();
    policy().tick(count>0);
    if(count) apps.publish(policy().connected(),policy().configured(),radio.dns());
}
bool Client::scan() {return policy().scan();}
bool Client::join(const std::string& s,const std::string& p) {return policy().join(s,p);}
bool Client::connect(){return policy().connect();}
bool Client::automatic(bool on){return policy().automatic(on);}
bool Client::forget(){return policy().forget();}
State Client::state(){return policy().state();}
using Clock=std::chrono::steady_clock;

static bool idle() {
    std::ifstream planes("/proc/display/plane");
    std::string line;
    while(std::getline(planes,line)) {
        if(line.find("plane 4 - video")!=std::string::npos)
            return std::getline(planes,line) && line.find("actually disabled")!=std::string::npos;
    }
    return false;
}

class Buttons {
    int fd[2]={-1,-1};
public:
    ~Buttons(){
        for(int f:fd) if(f>=0) close(f); // releases EVIOCGRAB even on process exit
    }
    bool open_devices() {
        for(int i=0;i<16;i++) {
            std::string path="event"+std::to_string(i),name;
            std::ifstream("/sys/class/input/"+path+"/device/name")>>name;
            int slot=name=="gpio_keys"?0:name=="omc_keys"?1:-1;
            if(slot<0 || fd[slot]>=0) continue;
            int f=open(("/dev/input/"+path).c_str(),O_RDONLY|O_NONBLOCK|O_CLOEXEC);
            if(f<0 || ioctl(f,EVIOCGRAB,1)) {if(f>=0)close(f);return false;}
            fd[slot]=f;
        }
        return fd[0]>=0 && fd[1]>=0;
    }
    Key next(int ms) {
        pollfd p[]={{fd[0],POLLIN,0},{fd[1],POLLIN,0}};
        if(poll(p,2,ms)<=0) return Key::None;
        for(auto& item:p) {
            if(item.revents&(POLLERR|POLLHUP|POLLNVAL)) return Key::Exit;
            input_event e{};
            while(read(item.fd,&e,sizeof(e))==sizeof(e)) {
                if(e.type!=EV_KEY || !e.value) continue;
                switch(e.code) {
                    case KEY_BACK: if(e.value==1) return Key::Back; break;
                    case KEY_ENTER: if(e.value==1) return Key::OK; break;
                    case KEY_UP: return Key::Up;
                    case KEY_DOWN: return Key::Down;
                    case KEY_LEFT: return Key::Left;
                    case KEY_RIGHT: return Key::Right;
                }
            }
        }
        return Key::None;
    }
};

class Display {
    static constexpr int count=2;
    duss_hal_device_desc_t devices[3]={
        {"/dev/dji_display",duss_hal_attach_disp,duss_hal_detach_disp,nullptr},
        {"/dev/ion",duss_hal_attach_ion_mem,duss_hal_detach_ion_mem,nullptr},
        {}
    };
    duss_hal_obj_handle_t dev=nullptr;
    duss_disp_instance_handle_t *inst=nullptr;
    int8_t plane=6;
    bool acquired=false,fb_ready=false,initialised=false;
    alignas(16) uint8_t fb[count][G3_FB_STRUCT_SIZE]{};
    uint32_t* pixels[count]{};
    int index=0;
public:
    bool init() {
        uint64_t arg=0;
        if(!initialised && duss_hal_initialize(devices)) return false;
        initialised=true;
        plane=6;
        if((!dev && duss_hal_device_open("/dev/dji_display",&arg,&dev)) ||
           (!inst && duss_hal_display_open(dev,&inst,0)) ||
           duss_hal_display_aquire_plane(inst,6,&plane)) return false;
        acquired=true;
        if(plane!=6) return false;
        duss_disp_plane_blending_t blend{};
        blend.is_enable=1; blend.glb_alpha_val=255; blend.order=2;
        if(duss_hal_display_plane_blending_set(inst,plane,&blend) || (!fb_ready && fb_mem_init())) return false;
        fb_ready=true;
        for(int i=0;i<count;i++) {
            if(!pixels[i]) pixels[i]=(uint32_t*)fb_mem_alloc_with_info(nullptr,1920,1080,G3_PIXFMT_BGRA,0x100,1,0,fb[i]);
            if(!pixels[i]) return false;
        }
        return true;
    }
    uint32_t* clear() {
        memset(pixels[index],0,1920*1080*4);
        return pixels[index];
    }
    bool present() {
        duss_hal_mem_sync(G3_FB_MEM_HANDLE(fb[index]),0);
        auto rc=duss_hal_display_push_frame(inst,plane,fb[index]);
        index=(index+1)%count;
        return !rc;
    }
    // Like GhostGates, keep ION allocations for the process lifetime. The
    // firmware's fb_mem_free ABI differs from the declaration in g3hal.h.
    void release() {
        if(acquired && pixels[index]) {clear();present();usleep(80000);}
        if(acquired) duss_hal_display_release_plane(inst,plane);
        acquired=false;
    }
};

template<class Page>
static void interact(Display& display,Buttons& keys,Page& menu) {
    auto last=Clock::now(),redraw=last;
    Key k=Key::None;
    while(!done && Clock::now()-last<std::chrono::minutes(3)) {
        if(k!=Key::None || Clock::now()>=redraw) {
            if(!idle()) break;
            if(k!=Key::None) last=Clock::now();
            Canvas s(display.clear());
            if(!menu.step(s,k) || !display.present()) break;
            redraw=Clock::now()+std::chrono::milliseconds(350);
        }
        service();
        k=keys.next(70);
    }
}

static void panel(char page) {
    static Display display;
    struct Release { Display& d; ~Release(){d.release();} } guard{display};
    if(!display.init()) {puts("Display unavailable");return;}
    Buttons keys;
    if(!keys.open_devices()) {puts("5D unavailable");return;}
    puts("Opened");
    if(page=='W') {
        Menu menu;
        policy().menu(true);
        interact(display,keys,menu);
        policy().menu(false);
    }
#ifdef GG_CORE_UPDATES
    if(page=='U') {
        update::Updates<> updates(updater);
        interact(display,keys,updates);
    }
#endif
    puts("Closed");
}

// Session supervisor watches for this marker, including on unexpected exit.
static bool arhome(bool start) {
    pid_t p=fork();
    if(p==0) {
        execl("/system/bin/runcon","runcon","u:r:init:s0","/system/bin/setprop",
              start?"ctl.start":"ctl.stop","dji_arhome",(char*)nullptr);
        _exit(1);
    }
    int status=0;
    return p>0 && waitpid(p,&status,0)==p && status==0;
}

static int listen_menu(bool with_ui) {
    if(chdir(dir)) return 1;
    setvbuf(stdout,nullptr,_IOLBF,0);
    signal(SIGTERM,[](int){done=1;});
    signal(SIGINT,[](int){done=1;});
    if(!apps.start()) {puts("Cannot start Wi-Fi request socket");return 1;}
    int fd=with_ui ? open("events",O_CLOEXEC|O_RDWR|O_NONBLOCK|O_NOFOLLOW) : -1;
    if(with_ui && fd<0) return 1;
    puts("Ready");
    while(!done) {
        service();
        pollfd p{fd,POLLIN,0};
        if(poll(&p,1,400)<=0) continue;
        char msg;
        if(read(fd,&msg,1)!=1) continue;
        if(msg=='R') {puts("More menu populated");continue;}
        bool supported=msg=='W';
#ifdef GG_CORE_UPDATES
        supported=supported || msg=='U';
#endif
        if(!supported || !idle()) continue;
        int marker=open("paused",O_CLOEXEC|O_WRONLY|O_NOFOLLOW|O_CREAT,0600);
        if(marker<0) continue;
        close(marker);
        if(arhome(false)) {
            usleep(650000);
            if(idle() && !done) panel(msg);
        }
        if(arhome(true)) unlink("paused");
        usleep(400000);
        while(read(fd,&msg,1)==1) {} // discard repeated launches while open
    }
    if(fd>=0) close(fd);
    return 0;
}
} // namespace wifi

int main(int argc,char **argv) {
    if(argc!=2) return 1;
    if(!strcmp(argv[1],"listen")) return wifi::listen_menu(true);
    if(!strcmp(argv[1],"serve")) return wifi::listen_menu(false);
    for(const char* ev:{"deconfig","bound","renew","leasefail","nak"})
        if(!strcmp(argv[1],ev)) return wifi::dhcp_event(ev);
    return 1;
}
