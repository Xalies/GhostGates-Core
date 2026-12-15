/* Race levels are temporary views of the placed original. Keep course.txt, its
   placement hash and the editor library untouched. All work happens on selection. */
static gate_t race_base[MAXG];
static int race_base_n, race_base_route, race_custom;

static void race_scan_library(void) {
    race_preview_revision++;
    g_lib_n = core_courses ? core_courses(g_lib_name, g_lib_path, CORE_MAXCOURSES) : 0;
    race_library_build();
}

static void race_original(void) {
    if (!g_difficulty) return;
    g_ng = race_base_n, g_p2p = race_base_route;
    memcpy(g_gates, race_base, sizeof(gate_t) * g_ng);
    if (race_custom)
        for (int i = 0; i < g_naddon; i++) if (g_addons[i]->race_backup) g_addons[i]->race_backup(0);
    g_difficulty = 0;
    race_reset(0);
}

static uint32_t race_dimensions_hash(const gate_t *gates, int count) {
    uint32_t hash = 2166136261u;
    for (int i = 0; i < count; i++) {
        int dimensions[] = {lroundf(gates[i].h * 10), lroundf(gates[i].half * 20), gates[i].ring};
        hash = fnv(hash, dimensions, sizeof(dimensions));
    }
    return hash ? hash : 1;
}

static int race_apply_level(double t, int level) {
    race_original();
    if (!level) return 1;
    if (level < 1 || level > 3 || g_ng < 2) {
        say(t, "NEED TWO GATES FOR DIFFICULTY");
        return 0;
    }
    /* Only an unmodified library course can have a matching editor variant.
       A pilot's added gates must never disappear when changing difficulty. */
    int pos = -1;
    if (g_from.hash && g_course_name[0]) {
        if (!g_menu) race_scan_library();
        for (int i = 0; i < g_lib_n; i++) if (!strcmp(g_lib_name[i], g_course_name)) {
            if (!race_library_level(i)) pos = race_library_variant(i, level);
            break;
        }
    }
    race_base_n = g_ng, race_base_route = g_p2p;
    memcpy(race_base, g_gates, sizeof(gate_t) * g_ng);
    race_custom = pos >= 0;
    uint32_t hash;
    if (race_custom) {
        track_t k;
        if (!track_read(g_lib_path[pos], &k)) { say(t, "COURSE UNAVAILABLE"); return 0; }
        double lat = k.gps ? k.lat0 : g_from.lat, lon = k.gps ? k.lon0 : g_from.lon;
        float yaw = k.gps ? 0 : g_from.yaw;
        int skipped, n = track_gates(&k, lat, lon, yaw, g_gates, &skipped);
        if (n < 2 || skipped) {
            memcpy(g_gates, race_base, sizeof(gate_t) * g_ng);
            say(t, "CHECK VARIANT GATES");
            return 0;
        }
        for (int i = 0; i < g_naddon; i++) if (g_addons[i]->race_backup) g_addons[i]->race_backup(1);
        addons_track_lay(lat, lon, yaw);
        g_ng = n, g_p2p = k.p2p;
        hash = k.hash;
    } else {
        float bottom = 0, top = MAX_TOP_M;
        for (int i = 0; i < g_naddon; i++) if (g_addons[i]->gate_bounds) g_addons[i]->gate_bounds(&bottom, &top);
        if (!race_variant(g_gates, race_base, g_ng, !ROUTE, level, bottom, top)) {
            memcpy(g_gates, race_base, sizeof(gate_t) * g_ng);
            say(t, top - bottom < 3 ? "NEED 3 M OF HEIGHT" : "CHECK GATE SPACING");
            return 0;
        }
        /* The base identity already changes on a new course. Include generated
           dimensions in case a height limit or the editor algorithm changes. */
        hash = race_dimensions_hash(g_gates, g_ng);
    }
    g_difficulty = level;
    if (!hash) hash = 1;
    if (g_level_hash[level] != hash) {
        g_level_hash[level] = hash;
        memset(g_pb_race[level], 0, sizeof(g_pb_race[level]));
        best_path(level);
        if (g_course) remove(g_best_path);
        chal_save();
    }
    race_reset(0);
    if (g_rec && g_have_origin) {
        fprintf(g_rec, "M %.3f clear\n", t - g_rec_t0);
        rec_gates();
    }
    printf("race: %s (%s), %d gates\n", race_level_names[level], race_custom ? "editor" : "generated", g_ng);
    return 1;
}
