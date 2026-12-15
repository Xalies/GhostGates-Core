/* Local counterpart of PC/src/core/race-variants.ts. Called when selecting a level,
   never per frame. Work in the editor's metres, with integer decimetres for the
   openings, climb budgets and height bounds. The source layout stays untouched. */
#pragma once

static double variant_unit(double x) { return fmin(1, fmax(0, x)); }
static double variant_tightness(double d) { return variant_unit((45 - d) / 37); }

static int race_variant_at(gate_t *out, const gate_t *src, int n, int closes, int difficulty,
                           float floor_m, float ceiling_m, const course_origin_t *origin) {
    static const struct { double min, max, amplitude, grade, rings; } profiles[] = {
        {7, 10, 1.5, 0.07, 0.2}, /* Easy */
        {5,  7, 4.0, 0.15, 0.5}, /* Normal */
        {3,  5, 6.0, 0.24, 0.8}, /* Ace */
    };
    static const uint32_t colours[] = {0x00ff40u, 0xffe820u, 0xff8c1au, 0xff4040u};
    if (!src || !out || n < 2 || n > MAXG || difficulty < 1 || difficulty > 3 ||
        !isfinite(floor_m) || !isfinite(ceiling_m) || floor_m > 58 || ceiling_m < 3) return 0;
    int k = difficulty - 1;
    int bottom = (int)ceilf(fmaxf(0, floor_m) * 10), top = (int)floorf(fminf(61, ceiling_m) * 10);
    int room = 2 * ((top - bottom) / 2);
    if (room < 30) return 0;

    /* Undo the placement rotation and round to the saved track precision. This
       keeps equal approaches tied even after a lat/lon round trip. */
    double lat = origin->hash ? origin->lat : src[0].lat, lon = origin->hash ? origin->lon : src[0].lon;
    double yaw = origin->hash ? origin->yaw : 0, cy = cos(yaw), sy = sin(yaw), scale = EARTH_R * cos(lat);
    struct {
        double x, y, at, distance, bearing, turn, alignment, pressure, offset;
        int size, low, high, height;
    } p[MAXG] = {0};
    for (int i = 0; i < n; i++) {
        double north = (src[i].lat - lat) * EARTH_R, east = (src[i].lon - lon) * scale;
        if (!isfinite(north) || !isfinite(east) || !isfinite(src[i].h) || !isfinite(src[i].hdg) ||
            !isfinite(src[i].half) || src[i].half <= 0) return 0;
        p[i].x = round(100 * (north * cy + east * sy)) / 100;
        p[i].y = round(100 * (east * cy - north * sy)) / 100;
    }
    double length = 0;
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;
        p[i].at = length;
        if (!closes && !j) break;
        double dx = p[j].x - p[i].x, dy = p[j].y - p[i].y;
        p[i].distance = hypot(dx, dy);
        if (p[i].distance < 0.01 || !isfinite(p[i].distance)) return 0;
        p[i].bearing = atan2(dy, dx);
        length += p[i].distance;
    }
    if (!isfinite(length)) return 0;
    for (int i = 0; i < n; i++) {
        int prev = (i + n - 1) % n;
        double a = p[prev].distance, b = p[i].distance;
        if (a && b) p[i].turn = variant_unit(acos(cos(p[i].bearing - p[prev].bearing)) / (2 * M_PI / 3));
        double heading = round((src[i].hdg - yaw) * 1800 / M_PI) * M_PI / 1800;
        double angle = (a ? p[prev].bearing : p[i].bearing) - heading;
        p[i].alignment = acos(fabs(cos(angle))) / (M_PI / 2);
        double d = a && b ? fmin(a, b) : a + b;
        p[i].pressure = 0.55 * p[i].turn + 0.3 * variant_tightness(d) + 0.15 * p[i].alignment;
    }

    /* Grade limits accumulate along the line. A loop also constrains the return
       leg, so the finish can never demand an impossible climb back to gate 1. */
    double total = 0;
    for (int i = 0; i < n; i++) {
        double width = profiles[k].min + (profiles[k].max - profiles[k].min) *
                       variant_unit(p[i].pressure + (i ? 0 : 0.25));
        p[i].size = (int)fmin(room, round(width * 10));
        p[i].low = bottom + (p[i].size + 1) / 2;
        p[i].high = top - (p[i].size + 1) / 2;
        double pressure = fmax(p[i].pressure, p[(i + 1) % n].pressure);
        p[i].offset = total;
        total += floor(p[i].distance * 10 * profiles[k].grade * (1 - 0.55 * pressure));
    }
    double cycles = fmax(1, fmin(round(length / 250), (n - 1) / 3));
    double radians = closes && n > 2 ? 2 * M_PI * cycles : M_PI * (2 * cycles - 0.5);
    for (int i = 0; i < n; i++) {
        int lo = p[i].low, hi = p[i].high;
        double base = fmin(hi, fmax(lo, round(src[i].h * 10.0)));
        int target = (int)floor(base + 10 * profiles[k].amplitude * sin(radians * p[i].at / length) + 0.5);
        for (int j = 0; j < n; j++) {
            double gap = fabs(p[i].offset - p[j].offset);
            double reach = closes ? fmin(gap, total - gap) : gap;
            lo = (int)fmax(lo, p[j].low - reach);
            hi = (int)fmin(hi, p[j].high + reach);
        }
        p[i].low = p[i].high = p[i].height = target < lo ? lo : target > hi ? hi : target;
    }

    /* Put rings on the easiest approaches first, with a stable tie break by
       index. Gate 1 takes a ring only if every opening needs one. */
    int ring_count = n == 3 ? k : (int)round(n * profiles[k].rings);
    for (int i = 0; i < n; i++) {
        int rank = i ? 0 : n - 1;
        for (int j = 1; i && j < n; j++)
            if (p[j].pressure < p[i].pressure || (p[j].pressure == p[i].pressure && j < i)) rank++;
        int prev = (i + n - 1) % n;
        double d = p[prev].distance, tight = d ? variant_tightness(d) : 0;
        double grade = d ? variant_unit(fabs(p[i].height / 10.0 - p[prev].height / 10.0) / (d * 0.16)) : 0;
        double bend = fmax(p[i].turn, p[prev].turn * tight);
        double precision = variant_unit((10 - p[i].size / 10.0) / 7);
        double score = 30 * bend + 20 * tight + 20 * grade + 15 * precision + 10 * p[i].alignment +
                       (rank < ring_count ? 5 : 0);
        out[i] = src[i];
        out[i].h = p[i].height / 10.0f;
        out[i].half = p[i].size / 20.0f;
        out[i].ring = rank < ring_count;
        out[i].rgb = colours[(int)fmin(3, floor(score / 25))];
    }
    return 1;
}

static int race_variant(gate_t *out, const gate_t *src, int n, int closes, int difficulty,
                        float floor_m, float ceiling_m) {
    return race_variant_at(out, src, n, closes, difficulty, floor_m, ceiling_m, &g_from);
}
