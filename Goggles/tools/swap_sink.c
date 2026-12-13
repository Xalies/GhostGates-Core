/* stand-in for DJI's libOmxLiveDispSink.so: the same two functions, the same checks and struct offsets (see swap_test.c).
 * Built with -fsemantic-interposition: DJI's library calls its own drawAToB through its PLT too. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct { uint32_t w, h, x, y; uint8_t frame[0x70]; } layer_t;
long drawAToB(void *self, layer_t *a, layer_t *b) __asm__("_ZN17IGraphicProcessor8drawAToBEP16GraphicProcLayerS1_");
long drawAToB(void *self, layer_t *a, layer_t *b) {
    printf("%c%c %ux%u>%ux%u+%u+%u;", a->frame[0], b->frame[0], a->w, a->h, b->w, b->h, b->x, b->y);
    return 0;
}
void comp(void *self, uint8_t *m, uint8_t *s, uint8_t *out) __asm__("_ZN3dji11DisplaySink11doCompositeE14InputLayerInfoS1_P20OMX_BUFFERHEADERTYPE");
static void one(void *self, uint8_t *in, uint8_t *out) {
    layer_t a, b;
    memcpy(&a, in + 8, 16), memcpy(a.frame, in + 0x28, 0x70);
    memcpy(&b, in + 0x18, 16), memcpy(b.frame, out, 0x70);
    drawAToB(self, &a, &b);
}
void comp(void *self, uint8_t *m, uint8_t *s, uint8_t *out) {
    uint32_t w, h;
    one(self, m, out);
    if (!s[4]) return;
    memcpy(&w, s + 8, 4), memcpy(&h, s + 12, 4);
    if (w > 640 || h > 360) { printf("refused;"); return; }
    one(self, s, out);
}
void *table[1] = {(void *)comp}; /* DJI calls it through a table of functions */
