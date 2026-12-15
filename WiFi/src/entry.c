/*
 * Session-only More menu extension for the native Embedded Wizard GUI
 * on Goggles 3 build 38460. The launch script checks the build before loading.
 * No display, input, network or process management on DJI's UI thread.
 *
 * The firmware UI layout is not a stable SDK. See the public natartos and
 * More menu interoperability notes in README.md for field provenance.
 */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
// This session runs its own copy of the DJI UI. Reuse the companion's
// disconnected picture when present, with the same stock fallback as AR.
#include "../../Goggles/src/idle_wallpaper.h"

#define DIR "/data/local/tmp/goggles-wifi/"
typedef struct {int x,y;} Point;
typedef struct {Point top_left,bottom_right;} Area;
typedef struct {unsigned char *pixels; int xstep,ystep;} Locked;
typedef struct {
    void *header[4], *owner;
    void (*select)(void *);
    void *detail, *reserved;
} Action;
typedef struct {
    void *header[4];
    Action *action;
    void *icon,*style[10],*title,*detail,*reserved[14];
} Row;
typedef struct {void *vmt,*fields[72]; void ***model;} Menu;
typedef struct {
    void *header[5], *bitmap;
    int frames, delay;
    Point size;
    unsigned char flags[2];
} Image;

static void send_event(char c) {
    int fd=open(DIR "events",O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW|O_WRONLY);
    if(fd<0) return;
    ssize_t sent=write(fd,&c,1);
    (void)sent;
    close(fd);
}

static void wifi_selected(void *unused) {
    (void)unused;
    send_event('W');
}

static float wifi_icon(float x,float y) {
    float dx=fabsf(x-51.5f),dy=79.f-y,r=sqrtf(dx*dx+dy*dy);
    float arc=fminf(fabsf(r-22),fminf(fabsf(r-39),fabsf(r-56)));
    return fminf(r-6,fmaxf(arc-3.7f,(dx-1.16f*dy)*.65f));
}

#ifdef GG_CORE_UPDATES
static void updates_selected(void *unused) {
    (void)unused;
    send_event('U');
}

// Download arrow in a circle, with the same line weight as the radio glyph.
static float updates_icon(float x,float y) {
    float dx=fabsf(x-51.5f),dy=y-51.5f;
    float circle=fabsf(sqrtf(dx*dx+dy*dy)-40.f)-3.2f;
    float stem=fmaxf(dx-3.5f,fabsf(dy+3.f)-19.f);
    float d=fminf(18.f,fmaxf(0.f,(dx-dy+19.f)*.5f));
    float s=dx-d,t=dy+d-19.f;
    return fminf(circle,fminf(stem,sqrtf(s*s+t*t)-3.5f));
}
#endif

// Paint a new white glyph into its own resource. Never edit a stock bitmap.
static Image *glyph(float (*distance)(float,float)) {
    void *(*make)(int,Point,Point,int)=dlsym(RTLD_DEFAULT,"EwCreateBitmap");
    Locked *(*map)(void*,int,Area,int,int)=dlsym(RTLD_DEFAULT,"EwLockBitmap");
    void (*unmap)(Locked*)=dlsym(RTLD_DEFAULT,"EwUnlockBitmap");
    Image *(*new_resource)(void*,int)=dlsym(RTLD_DEFAULT,"EwNewObjectIndirect");
    void *type=dlsym(RTLD_DEFAULT,"__vmt_ResourcesBitmap");
    if(!make || !map || !unmap || !new_resource || !type) return NULL;
    Point size={104,104};
    Image *im=new_resource(type,0);
    if(!im) return NULL;
    void *bmp=make(0,size,(Point){0,0},1);
    if(!bmp) return NULL;
    im->bitmap=bmp;
    // The resource needs the frame geometry and timing from the actual
    // Embedded Wizard bitmap, including the frame height for this target.
    memcpy(&im->frames,(uint8_t*)bmp+12,4);
    memcpy(&im->delay,(uint8_t*)bmp+20,4);
    memcpy(&im->size,(uint8_t*)bmp+4,8);
    im->flags[1]=1;
    Locked *l=map(bmp,0,(Area){{0,0},size},0,1);
    if(!l) return NULL;
    if(l->pixels && l->xstep>=4 && l->ystep!=0) {
        for(int y=0;y<size.y;y++) for(int x=0;x<size.x;x++) {
            float edge=distance(x,y);
            uint8_t *p=l->pixels+l->ystep*y+l->xstep*x;
            p[0]=p[1]=p[2]=255;
            p[3]=(uint8_t)(255*fmaxf(0,fminf(1,.5f-edge)));
        }
    }
    unmap(l);
    return im;
}

void MxBindableAbstractMenu_Reload(Menu *menu) {
    void (*reload)(Menu*)=dlsym(RTLD_NEXT,"MxBindableAbstractMenu_Reload");
    if(!reload) return;
    reload(menu);
    void *more=dlsym(RTLD_DEFAULT,"__vmt_DuThemedControlsMoreMenu");
    if(!menu || !more || menu->vmt!=more || !menu->model || !*menu->model) return;
    void (*append)(Menu*,Row*)=dlsym(RTLD_DEFAULT,"MxBindableAbstractMenu_AddItemFromData");
    void (*update)(Menu*)=dlsym(RTLD_DEFAULT,"MxBindableAbstractMenu_Postreload");
    void (*invalidate)(Menu*,int)=dlsym(RTLD_DEFAULT,"CoreVerticalList_OnSetNoOfItems");
    void *(*label)(const char*)=dlsym(RTLD_DEFAULT,"EwNewStringAnsi");
    int (*length)(void*)=(*menu->model)[11];
    Row *(*at)(void*,int)=(*menu->model)[12];
    if(!append || !update || !label || !length || !at) return;
    int n=length(menu->model);
    if(n<1 || n>64) return;
    Row *base=at(menu->model,n-1);
    if(!base || !base->action) return;
    // Embedded Wizard may retain the row and its action after Reload returns.
    // Each menu entry must therefore have distinct, stable backing storage.
    static const struct {
        const char *name, *detail;
        void (*select)(void *);
        float (*icon)(float,float);
    } items[]={
        {"Wi-Fi","Available Networks",wifi_selected,wifi_icon},
#ifdef GG_CORE_UPDATES
        {"Software Updates","GhostGates Core",updates_selected,updates_icon},
#endif
    };
    enum { entries=sizeof(items)/sizeof(items[0]) };
    static Row rows[entries];
    static Action actions[entries];
    for(int i=0;i<entries;i++) {
        rows[i]=*base;
        actions[i]=*base->action;
        actions[i].owner=&rows[i];
        actions[i].select=items[i].select;
        rows[i].action=&actions[i];
        Image *icon=glyph(items[i].icon);
        if(icon) rows[i].icon=icon;
        rows[i].title=label(items[i].name);
        rows[i].detail=actions[i].detail=label(items[i].detail);
        append(menu,&rows[i]);
    }
    if(invalidate) invalidate(menu,0);
    update(menu);
    send_event('R');
}
