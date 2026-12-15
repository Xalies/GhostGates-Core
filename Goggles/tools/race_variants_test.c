/* From Goggles: cc -std=c11 -D_GNU_SOURCE -O2 -Isrc tools/race_variants_test.c -lm -pthread -o /tmp/variants && /tmp/variants */
#include "../src/ghostgates_core.c"

static int fails;
#define CHECK(test) do { if (!(test)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #test); fails++; } } while (0)

/* Expected values from the Windows editor's generateVariants(parseCourse(serializeCourse(...)), closes).
   Source cases match PC/test/race-variants.test.mjs. Each result lists height and size in decimetres,
   ring flag, and the colour calculated for the finished manoeuvre. */
enum { G = 0x00ff40, Y = 0xffe820, O = 0xff8c1a, R = 0xff4040 };
typedef struct { int height, size, ring; uint32_t colour; } wanted;
static const wanted point[3][8] = {
    {{100,78,0,G}, {112,71,1,G}, {115,91,0,Y}, {114,79,0,Y}, {100,89,0,G}, {98,96,0,O}, {97,96,0,O}, {85,70,1,G}},
    {{100,55,0,G}, {133,51,1,G}, {139,64,0,Y}, {137,56,1,O}, {100,63,1,Y}, {95,67,0,O}, {91,67,0,O}, {60,50,1,G}},
    {{100,35,0,G}, {150,31,1,Y}, {159,44,1,Y}, {156,36,1,O}, {100,43,1,Y}, {93,47,0,R}, {87,47,1,R}, {40,30,1,Y}}
};
static const wanted loop[3][4] = {
    {{100,94,0,Y}, {115,82,1,Y}, {100,82,0,Y}, {85,82,0,Y}},
    {{100,66,0,Y}, {140,58,1,Y}, {100,58,1,Y}, {60,58,0,Y}},
    {{100,46,0,O}, {160,38,1,O}, {100,38,1,O}, {40,38,1,O}}
};

static void compare_editor(int closes, float yaw) {
    track_t circuit = {.n = 4, .raw = {{0,0,10,0,4,0}, {50,0,10,0,4,0}, {50,50,10,90,4,0}, {0,50,10,180,4,0}}};
    track_t line = {.n = 8, .raw = {{0,0,10,0,4,0}, {50,0,10,0,4,0}, {90,0,10,0,4,0}, {90,10,10,90,4,0},
                                    {90,70,10,90,4,0}, {96,72,10,18.4f,4,0}, {91,71,10,-168.7f,4,0}, {160,70,10,-0.8f,4,0}}};
    track_t *source = closes ? &circuit : &line;
    gate_t gates[MAXG], original[MAXG], result[MAXG];
    g_from.hash = 1, g_from.lat = -0.6, g_from.lon = 2.5, g_from.yaw = yaw;
    int skipped = 0, n = track_gates(source, g_from.lat, g_from.lon, yaw, gates, &skipped);
    CHECK(n == source->n && !skipped);
    memcpy(original, gates, n * sizeof(*gates));
    for (int k = 0; k < 3; k++) {
        CHECK(race_variant(result, gates, n, closes, k + 1, 0, 61));
        CHECK(!memcmp(original, gates, n * sizeof(*gates)));
        for (int i = 0; i < n; i++) {
            wanted w = closes ? loop[k][i] : point[k][i];
            CHECK(result[i].lat == gates[i].lat && result[i].lon == gates[i].lon && result[i].hdg == gates[i].hdg);
            CHECK(lroundf(result[i].h * 10) == w.height && lroundf(result[i].half * 20) == w.size);
            CHECK(result[i].ring == w.ring && result[i].rgb == w.colour);
        }
    }
}

int main(void) {
    for (int closes = 0; closes <= 1; closes++) {
        compare_editor(closes, 0);
        compare_editor(closes, 1.321f);
    }
    /* Gates dropped in the field have no library placement. */
    g_from.hash = 0;
    gate_t src[MAXG], dst[MAXG];
    for (int i = 0; i < MAXG; i++) {
        double north = i == MAXG - 1 ? 0 : i * 6;
        src[i] = (gate_t){.lat = -0.5 + north / EARTH_R, .lon = 2.5 + (i % 2) / (EARTH_R * cos(-0.5)),
                          .h = i % 3 ? 0.5f : 59, .half = 2};
    }
    for (int k = 1; k <= 3; k++) {
        CHECK(race_variant(dst, src, MAXG, 1, k, 5.06f, 12.88f));
        for (int i = 0; i < MAXG; i++)
            CHECK(dst[i].h - dst[i].half >= 5.06f && dst[i].h + dst[i].half <= 12.88f);
        CHECK(fabsf(dst[0].h - dst[MAXG-1].h) <= 0.24f);
        for (int n = 2; n <= 3; n++) {
            CHECK(race_variant(dst, src, n, 1, k, 8, 11));
            int rings = 0;
            for (int i = 0; i < n; i++) {
                CHECK(dst[i].h == 9.5f && dst[i].half == 1.5f);
                rings += dst[i].ring;
            }
            CHECK(rings == k - 1);
        }
    }
    CHECK(!race_variant(dst, src, 1, 0, 1, 0, 61));
    CHECK(!race_variant(dst, src, MAXG + 1, 0, 1, 0, 61));
    CHECK(!race_variant(dst, src, 2, 0, 1, 59, 90));
    CHECK(!race_variant(dst, src, 2, 0, 1, 8, 10.9f));
    CHECK(!race_variant(dst, src, 2, 0, 4, 0, 61));
    src[2] = src[0];
    CHECK(!race_variant(dst, src, 3, 1, 1, 0, 61));
    CHECK(race_variant(dst, src, 3, 0, 1, 0, 61));
    src[1].lat = NAN;
    CHECK(!race_variant(dst, src, 2, 0, 1, 0, 61));
    printf("race_variants_test: %d failures\n", fails);
    return fails != 0;
}
