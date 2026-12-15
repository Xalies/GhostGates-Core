/* Leave the course library flat for placement and sync. Only the Race menu groups
 * a Windows editor set. No gate coordinates or add-on data are parsed here. */
static int race_roots[CORE_MAXCOURSES], race_levels[CORE_MAXCOURSES];

static int race_library_root(int i) {
    return i >= 0 && i < g_lib_n ? race_roots[i] : i;
}

static int race_library_level(int i) {
    return i >= 0 && i < g_lib_n ? race_levels[i] : 0;
}

static int race_library_variant(int i, int level) {
    if (i < 0 || i >= g_lib_n) return -1;
    int root = race_roots[i];
    for (int j = 0; j < g_lib_n; j++)
        if (race_roots[j] == root && race_levels[j] == level) return j;
    return -1;
}

/* -1 is an old, untagged file. -2 means keep it separate, including unreadable
 * files and malformed tags. The phone and PC put the tag within the first headers. */
static int race_library_tag(const char *path, char set[33]) {
    FILE *f = fopen(path, "r");
    if (!f) return -2;
    int level = -1;
    char line[160];
    for (int n = 0; n < 6 && fgets(line, sizeof(line), f) && line[0] == '#'; n++) {
        if (strncmp(line, "# race: ", 8)) continue;
        line[strcspn(line, "\r\n")] = 0;
        char extra;
        if (line[8] >= '0' && line[8] <= '3' && line[9] == ' ' &&
            sscanf(line + 10, "%32[a-z0-9-]%c", set, &extra) == 1) level = line[8] - '0';
        else level = -2;
        break;
    }
    fclose(f);
    return level;
}

static int race_library_unique(const char *name) {
    int found = -1;
    for (int i = 0; i < g_lib_n; i++) if (!strcasecmp(name, g_lib_name[i])) {
        if (found >= 0 || strcmp(name, g_lib_name[i])) return -1;
        found = i;
    }
    return found;
}

static void race_library_build(void) {
    char set[CORE_MAXCOURSES][33];
    int tag[CORE_MAXCOURSES];
    for (int i = 0; i < g_lib_n; i++) {
        race_roots[i] = i;
        race_levels[i] = 0;
        tag[i] = race_library_tag(g_lib_path[i], set[i]);
    }
    for (int root = 0; root < g_lib_n; root++) {
        int members[4] = {-1, -1, -1, -1};
        if (tag[root] == 0) {
            /* Incomplete sets are fine. Never choose between duplicate members. */
            int duplicate = 0;
            for (int j = 0; j < g_lib_n; j++) {
                if (tag[j] < 0 || strcmp(set[j], set[root])) continue;
                if (members[tag[j]] >= 0) duplicate = 1;
                members[tag[j]] = j;
            }
            if (duplicate) continue;
        } else if (tag[root] == -1 && race_library_unique(g_lib_name[root]) == root) {
            /* 0.3.31 only provided titles. Require a complete, exact triplet and
             * an unambiguous parent. Never group a lone "Easy - ..." by guesswork. */
            const char *base = g_lib_name[root];
            if (strstr(base, " - ") &&
                (!strncmp(base, "Easy ", 5) || !strncmp(base, "Normal ", 7) || !strncmp(base, "Ace ", 4))) continue;
            int latest = 0;
            for (int j = 0; j < g_lib_n; j++) {
                if (tag[j] != -1 || strncmp(g_lib_name[j], "Easy ", 5)) continue;
                const char *p = g_lib_name[j] + 5;
                int number = 1;
                char suffix[12] = "";
                if (*p >= '1' && *p <= '9') {
                    long n = strtol(p, NULL, 10);
                    if (n < 2 || n > 99999) continue;
                    number = (int)n;
                    snprintf(suffix, sizeof(suffix), " %d", number);
                }
                if (number <= latest) continue;
                const char *labels[] = {"", "Easy", "Normal", "Ace"};
                int candidate[4], complete = 1;
                for (int l = 1; l <= 3; l++) {
                    char title[CORE_COURSE_NAME + 24];
                    snprintf(title, sizeof(title), "%s%s - %.*s", labels[l], suffix, CORE_COURSE_NAME - 1, base);
                    candidate[l] = race_library_unique(title);
                    if (candidate[l] < 0 || tag[candidate[l]] != -1) { complete = 0; break; }
                }
                if (complete) {
                    latest = number;
                    for (int l = 1; l <= 3; l++) members[l] = candidate[l];
                }
            }
        }
        for (int l = 1; l <= 3; l++) if (members[l] >= 0) {
            race_roots[members[l]] = root;
            race_levels[members[l]] = l;
        }
    }
}
