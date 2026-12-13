/* stand-in for DJI's libWorkModeLiveview.so: only so the hook starts watching its switch file */
long a(void *s, int on) __asm__("_ZN3dji24LiveviewObjectMainStream14setAuxLiveviewEb");
long a(void *s, int on) { return 0; }
long b(void *s, int on) __asm__("_ZN3dji24LiveviewObjectMainStream24setDrawWhenStreamIsAliveEb");
long b(void *s, int on) { return 0; }
long c(void *s, int on) __asm__("_ZN3dji24LiveviewObjectMainStream20setDisplayCompositorEb");
long c(void *s, int on) { return 0; }
long start(void) { return a((void *)1, 0); }
