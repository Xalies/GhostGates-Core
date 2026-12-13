/* swap_test: g3vidhook.so's passthrough against a stand-in for DJI's blender (tools/swap_test.sh runs it on a phone):
 *   LD_PRELOAD=g3vidhook.so G3VID_DIR=. ./swap_test */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
static int fails;
static char buf[4096];
static void input(uint8_t *p, char name, int valid, uint32_t w, uint32_t h, uint32_t dw, uint32_t dh, uint32_t dx, uint32_t dy) {
    uint32_t v[8] = {w, h, 0, 0, dw, dh, dx, dy};
    memset(p, 0, 0x120), p[4] = valid, memcpy(p + 8, v, 32), memset(p + 0x28, name, 0x70);
}
static void (*comp)(void *, uint8_t *, uint8_t *, uint8_t *);
static void run(const char *what, int valid, uint32_t w, uint32_t h, const char *want) {
    uint8_t m[0x120], s[0x120], out[0x120];
    input(m, 'D', 1, 1920, 1080, 1916, 1080, 2, 0), input(s, 'C', valid, w, h, 496, 280, 144, 64), memset(out, 'O', sizeof(out));
    memset(buf, 0, sizeof(buf)), setbuffer(stdout, buf, sizeof(buf));
    comp((void *)7, m, s, out);
    char got[4096];
    strcpy(got, buf);
    memset(buf, 0, sizeof(buf)), setvbuf(stdout, 0, _IONBF, 0);
    uint32_t sw;
    memcpy(&sw, s + 8, 4);
    int ok = !strcmp(got, want) && sw == w; /* DJI's own numbers must be left as they were */
    fprintf(stderr, "  %s %s\n", ok ? "ok  " : "FAIL", what), fails += !ok;
    if (!ok) fprintf(stderr, "       got  %s\n       want %s\n", got, want);
}
static void set(const char *v) {
    if (v) { FILE *f = fopen("pip", "w"); fputs(v, f), fclose(f); } else remove("pip");
    usleep(400000);
}
int main(void) {
    void *lv = dlopen("./libWorkModeLiveview.so", RTLD_NOW | RTLD_LOCAL), *ds = dlopen("./libOmxLiveDispSink.so", RTLD_NOW | RTLD_LOCAL);
    if (!lv || !ds) { fprintf(stderr, "%s\n", dlerror()); return 2; }
    comp = *(void (**)(void *, uint8_t *, uint8_t *, uint8_t *))dlsym(ds, "table");
    set(0), ((long (*)(void))dlsym(lv, "start"))();
#define DRONE "DO 1920x1080>1916x1080+2+0;"
    run("off: as DJI does it", 1, 640, 360, DRONE "CO 640x360>496x280+144+64;");
    run("off, no second picture", 0, 0, 0, DRONE);
    set("1\n");
    run("small window", 1, 640, 360, DRONE "CO 640x360>496x280+144+64;");
    run("small window from a 1280x720 camera picture", 1, 1280, 720, DRONE "CO 1280x720>496x280+144+64;");
    set("2\n");
    run("passthrough: the camera first and full, the drone small on top", 1, 640, 360, "CO 640x360>1916x1080+2+0;DO 1920x1080>496x280+144+64;");
    run("passthrough from a 1280x720 camera picture", 1, 1280, 720, "CO 1280x720>1916x1080+2+0;DO 1920x1080>496x280+144+64;");
    run("passthrough without a camera picture: the drone's video stays", 0, 0, 0, DRONE);
    set("1\n");
    run("back to the small window", 1, 640, 360, DRONE "CO 640x360>496x280+144+64;");
    set(0);
    run("and off again", 1, 640, 360, DRONE "CO 640x360>496x280+144+64;");
    fprintf(stderr, "swap_test: %s (%d failed)\n", fails ? "FAILED" : "all passed", fails);
    return fails != 0;
}
