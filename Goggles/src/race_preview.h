/* A menu selection is only a preview. Never place a course, switch the live
   difficulty, change the recording, or touch the pilot's saved records here. */
enum { PREVIEW_W = 432, PREVIEW_MAP_H = 308 };
typedef struct {
    unsigned revision;
    int selection, moved, root, level, count, route, matches;
    uint32_t layout;
    int x[MAXG], y[MAXG], metres;
    char name[CORE_COURSE_NAME];
    const char *error;
} race_preview_t;

static int preview_track(int index, gate_t *gates, int *route, course_origin_t *origin,
                         gate_limits_t *limits, int edited) {
    track_t k;
    if (!track_parse(g_lib_path[index], &k, limits)) return 0;
    /* Reject invalid geometry before heading wrapping and screen projection. */
    for (int i = 0; i < k.n; i++) {
        const traw *r = &k.raw[i];
        if (!isfinite(r->north) || !isfinite(r->east) || !isfinite(r->up) ||
            !isfinite(r->hdg) || fabsf(r->hdg) > 36000) return 0;
    }
    *origin = (course_origin_t){k.hash, k.lat0, k.lon0, 0};
    *route = k.p2p;
    int skipped, n = track_gates(&k, k.lat0, k.lon0, 0, gates, &skipped);
    return edited && (skipped || n < 2) ? 0 : n;
}

static int preview_project(race_preview_t *p, const gate_t *gates, int n) {
    double east[MAXG], north[MAXG], left = 0, right = 0, top = 0, bottom = 0;
    double scale = EARTH_R * cos(gates[0].lat), distance = 0;
    for (int i = 0; i < n; i++) {
        east[i] = (gates[i].lon - gates[0].lon) * scale;
        north[i] = (gates[i].lat - gates[0].lat) * EARTH_R;
        if (!isfinite(east[i]) || !isfinite(north[i])) return 0;
        left = fmin(left, east[i]), right = fmax(right, east[i]);
        bottom = fmin(bottom, north[i]), top = fmax(top, north[i]);
    }
    /* Same horizontal centre-to-centre measurement as the race designer.
       The final leg goes back to gate one on circuits only. */
    for (int i = 1; i < n + !p->route; i++) {
        int j = i % n;
        distance += hypot(east[j] - east[i - 1], north[j] - north[i - 1]);
    }
    if (!isfinite(distance) || distance > 9999999) return 0;
    p->metres = (int)lround(distance);
    double fit = fmin((PREVIEW_W - 108) / fmax(1, right - left), (PREVIEW_MAP_H - 88) / fmax(1, top - bottom));
    for (int i = 0; i < n; i++) {
        p->x[i] = PREVIEW_W / 2 + (int)lround((east[i] - (left + right) / 2) * fit);
        p->y[i] = PREVIEW_MAP_H / 2 - (int)lround((north[i] - (top + bottom) / 2) * fit);
    }
    return 1;
}

static void preview_load(race_preview_t *p) {
    gate_t gates[MAXG];
    course_origin_t origin = {0};
    gate_limits_t limits = {0, MAX_TOP_M};
    int n = 0, route = 0;
    p->error = "COURSE UNAVAILABLE";
    /* A hand-placed course can survive a reboot alongside a synced library.
       Race will resume it until the pilot actually changes the course row. */
    if (p->root >= 0 && g_course_pending && !g_lib_moved && !g_start_course[0]) {
        char saved[CORE_COURSE_NAME];
        if (!saved_course_header(saved)) {
            n = course_read(gates, &route, &origin, p->name, &limits);
            if (n && !origin.hash) p->root = -1;
        }
    }
    if (p->root >= 0) {
        n = preview_track(p->root, gates, &route, &origin, &limits, 0);
        if (!n) return;
        char saved[CORE_COURSE_NAME];
        uint32_t hash = g_course_pending ? saved_course_header(saved) : g_from.hash;
        p->matches = hash == origin.hash && !strcasecmp(g_course_pending ? saved : g_course_name, g_lib_name[p->root]);
    } else {
        /* Includes gates dropped on the goggles, before and after restarting AR. */
        if (g_ng) {
            n = g_difficulty ? race_base_n : g_ng;
            route = g_difficulty ? race_base_route : g_p2p;
            memcpy(gates, g_difficulty ? race_base : g_gates, n * sizeof(gate_t));
            origin = g_from;
            snprintf(p->name, sizeof(p->name), "%s", g_course_name);
            for (int i = 0; i < g_naddon; i++)
                if (g_addons[i]->gate_bounds) g_addons[i]->gate_bounds(&limits.bottom, &limits.top);
        } else if (g_course_pending && !n) {
            n = course_read(gates, &route, &origin, p->name, &limits);
        }
        if (!n) { p->error = "NO COURSE"; return; }
        if (!origin.hash || !p->name[0]) strcpy(p->name, "MY GATES");
        p->matches = 1;
    }

    if (p->level) {
        if (n < 2) { p->error = "NEED TWO GATES"; return; }
        int edited = race_library_variant(p->root, p->level);
        if (edited >= 0) {
            n = preview_track(edited, gates, &route, &origin, &limits, 1);
            if (!n) { p->error = "CHECK VARIANT GATES"; return; }
            p->layout = origin.hash;
        } else {
            gate_t generated[MAXG];
            if (!race_variant_at(generated, gates, n, !(g_route && route), p->level,
                                 limits.bottom, limits.top, &origin)) {
                p->error = limits.top - limits.bottom < 3 ? "NEED 3 M OF HEIGHT" : "CHECK GATE SPACING";
                return;
            }
            /* Generated layouts change height and size, never the map points. */
            p->layout = race_dimensions_hash(generated, n);
        }
    }
    p->route = g_route && route && n > 1;
    if (!preview_project(p, gates, n)) return;
    p->count = n;
    p->error = NULL;
}

/* Read files only on menu open or a layout change. Lap changes need no I/O. */
static const race_preview_t *race_preview(void) {
    static race_preview_t p = {.selection = -2};
    int own = g_ng && !g_from.hash && !g_lib_moved && !g_start_course[0];
    int root = own || !g_lib_n ? -1 : race_library_root(g_lib_sel);
    if (p.revision != race_preview_revision || p.selection != root || p.level != g_menu_difficulty ||
        p.moved != g_lib_moved) {
        p = (race_preview_t){.revision = race_preview_revision, .root = root, .selection = root,
                            .level = g_menu_difficulty, .moved = g_lib_moved};
        preview_load(&p);
    }
    return &p;
}

static float preview_best(const race_preview_t *p) {
    if (!p->matches || !p->count || (p->level && p->layout != g_level_hash[p->level])) return 0;
    return g_pb_race[p->level][p->route ? 1 : g_menu_laps];
}

static void draw_race_preview(const race_preview_t *p, int x, int y) {
    const int right = x + PREVIEW_W, mid = x + PREVIEW_W / 2;
    panel(x, y, right, y + PREVIEW_MAP_H + 128, PANEL_CUT, 0, 0xDE0C1014u);
    panel(x, y, right, y + PREVIEW_MAP_H + 128, PANEL_CUT, 3, UI(0xC0));
    if (p->error) {
        text(mid - text_w(3, p->error) / 2, y + 208, 3, HUD_RAIL, p->error);
        return;
    }
    int n = p->count;
    for (int i = 1; i < n + (!p->route && n > 2); i++) {
        int j = i % n;
        line(x + p->x[i-1], y + p->y[i-1], x + p->x[j], y + p->y[j], 5, 0xDFB8C5CFu);
    }
    /* A chevron points along the first leg. Skip it when the gates are close. */
    if (n > 1) {
        float dx = p->x[1] - p->x[0], dy = p->y[1] - p->y[0], len = hypotf(dx, dy);
        if (len > 52) {
            dx /= len, dy /= len;
            float a = x + p->x[0] + dx * 37, b = y + p->y[0] + dy * 37;
            for (int side = -1; side <= 1; side += 2)
                linef(a, b, a - dx * 9 + side * dy * 7, b - dy * 9 - side * dx * 7, 5, UI(255));
        }
    }
    for (int i = n - 1; i >= 0; i--) {
        int cx = x + p->x[i], cy = y + p->y[i];
        disc(cx, cy, i ? 8 : 16, 0xFF0C1014u);
        if (!i) {
            disc(cx, cy, 13, UI(255));
            disc(cx, cy, 9, 0xFF0C1014u);
            disc(cx, cy, 5, UI(255));
        } else if (p->route && i == n - 1) {
            rect(cx - 6, cy - 6, cx + 6, cy + 6, HUD_INK);
        } else disc(cx, cy, 5, HUD_INK);
    }
    y += PREVIEW_MAP_H;
    line(x + 28, y, right - 28, y, 2, 0x64788D99u);
    char s[40];
    snprintf(s, sizeof(s), "%d GATE%s", n, n == 1 ? "" : "S");
    text(x + 30, y + 21, 3, HUD_INK, s);
    snprintf(s, sizeof(s), "%d M", p->metres);
    text(right - 30 - text_w(3, s), y + 21, 3, HUD_INK, s);
    text(x + 30, y + 72, 3, HUD_RAIL, "BEST");
    float best = preview_best(p);
    if (best > 0 && best < 360000) {
        int cs = (int)lround((double)best * 100);
        snprintf(s, sizeof(s), "%02d:%02d.%02d", cs / 6000, cs / 100 % 60, cs % 100);
    } else strcpy(s, "--:--.--");
    text(right - 30 - text_w(4, s), y + 65, 4, HUD_INK, s);
}
