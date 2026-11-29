// Keep controller labels in the shared font and optional game icon overlays aligned with DM_PAD_LAYOUT.
// Explicit font choices win; enabled mods/user overlays precede the layout's fallback files. Called before loading and again after an iOS launcher's choices.
#pragma once
#include "dm_input.h"
#include <limits.h>
#include <stdio.h>
#include <sys/stat.h>

typedef struct { char *before, *after; } pad_layout_env_choice;
static pad_layout_env_choice g_pad_font_choice, g_pad_overlay_choice;

// Undo only a value this helper still owns. A later launcher/environment choice is left alone.
static void pad_layout_env_restore(const char *key, pad_layout_env_choice *choice) {
    if (!choice->after) return;
    const char *current = getenv(key);
    if (current && !strcmp(current, choice->after)) {
        if (choice->before) setenv(key, choice->before, 1); else unsetenv(key);
    }
    free(choice->before); free(choice->after);
    choice->before = choice->after = NULL;
}
static void pad_layout_env_set(const char *key, const char *value, pad_layout_env_choice *choice) {
    const char *current = getenv(key);
    char *before = current ? strdup(current) : NULL, *after = strdup(value);
    if ((current && !before) || !after) { free(before); free(after); return; }
    if (setenv(key, value, 1)) { free(before); free(after); return; }
    choice->before = before; choice->after = after;
}
static int pad_layout_env_path(char *out, size_t cap, const char *base, const char *prefix, const char *layout, const char *suffix, int directory) {
    if (!base || !*base) return 0;
    int n = snprintf(out, cap, "%s/%s%s%s", base, prefix, layout, suffix);
    if (n < 0 || (size_t)n >= cap) return 0;
    struct stat st;
    return !stat(out, &st) && (directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode));
}
static int pad_layout_env_has(const char *list, const char *path) {
    size_t n = strlen(path);
    for (const char *p = list; p && *p;) {
        const char *end = strchr(p, ':'); size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len == n && !memcmp(p, path, n)) return 1;
        p = end ? end + 1 : NULL;
    }
    return 0;
}
static void pad_layout_env(void) {
    pad_layout_env_restore("DM_SHARED_FONT_EXT", &g_pad_font_choice);
    pad_layout_env_restore("DM_ROMFS_OVERLAY", &g_pad_overlay_choice);
    int layout = dm_pad_face_layout();
    if (layout == DM_PAD_LAYOUT_SWITCH) return;
    const char *name = layout == DM_PAD_LAYOUT_PLAYSTATION ? "playstation" : "xbox";
    const char *font = getenv("DM_FONT_DIR"), *root = getenv("DM_ROOT");
    char path[PATH_MAX];
    if (!getenv("DM_SHARED_FONT_EXT") && pad_layout_env_path(path, sizeof path, font, "nintendo_ext_", name, ".ttf", 0))
        pad_layout_env_set("DM_SHARED_FONT_EXT", path, &g_pad_font_choice);
    int found = pad_layout_env_path(path, sizeof path, root, "overlay_", name, "", 1);
    if (!found && font && *font) {
        char parent[PATH_MAX]; int n = snprintf(parent, sizeof parent, "%s", font);
        if (n >= 0 && (size_t)n < sizeof parent) {
            char *slash = strrchr(parent, '/');
            if (slash) { *slash = 0; found = pad_layout_env_path(path, sizeof path, parent, "overlay_", name, "", 1); }
        }
    }
    if (!found) return;
    const char *base = getenv("DM_ROMFS_OVERLAY");
    if (base && (!*base || pad_layout_env_has(base, path))) return;   // an explicit empty overlay choice disables it; never duplicate a chosen folder
    size_t n = (base ? strlen(base) + 1 : 0) + strlen(path) + 1;
    char *combined = malloc(n); if (!combined) return;
    if (base) snprintf(combined, n, "%s:%s", base, path); else snprintf(combined, n, "%s", path);
    pad_layout_env_set("DM_ROMFS_OVERLAY", combined, &g_pad_overlay_choice);
    free(combined);
}
