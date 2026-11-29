// Mac app launcher (CFBundleExecutable of the .app that dm/mac/pack_app.py packs): sets the host's environment from the bundle, then runs the Mac host (Contents/MacOS/dmhost) as a child.
// The host is not exec'ed: macOS privacy checks (TCC) attribute a child's file access to the app that launched it, while a launcher that hands its process over (a shell script exec'ing
// dmhost) gets EPERM on every open on a removable volume, with no prompt, signed or not. The launcher forwards SIGTERM / SIGINT / SIGHUP to the host and returns its exit code.
// Bundle layout: Resources/romfs.img (the game's RomFS image; legacy romfs/ also supported), Resources/msl/<b-chain.img | vk | gl> (the Mac shader libraries), Resources/aoc/<index> (DLC), Resources/pso (the pipeline archive made
// offline, handed to the host as DM_PSO_BUNDLE as the iOS app's main.m does), Resources/dm (the rewritten modules, the shader tables and pairs, font/, env.txt); romfs.img, msl, aoc and pso are links into the signed data bundles in Contents/PlugIns (pack_app.py). Saves, the pipeline list and temporary files go to ~/Library/Application Support/nxnative/<title ID>/, the host's output to ~/Library/Logs/nxnative/<title ID>.log
// (the previous run's kept as <title ID>.prev.log). Environment switches: one KEY=VALUE per line in <Application Support folder>/env.txt, then Resources/dm/env.txt (the first one wins; neither
// replaces a variable already set), as the iOS app reads Documents/env.txt and dm/env.txt. Then the player's saved choices: launcher.<VAR> strings in the app's preferences domain (its bundle ID), which a
// front end or a settings window writes, each checked against the bundle's settings (Info.plist DMSettings, from launcher.json) and used only for a variable still unset; DM_SAVED_CHOICES=0 ignores them.
// DM_KEYMAP and DM_PAD_MAP are saved choices too (launcher.DM_KEYMAP, launcher.DM_PAD_MAP) but no launcher.json rows, so DMSettings cannot check them: the host's own parser does (dm/host/input_map.h,
// keymap.h for keyboard maps; input_map.h for controller maps), and a value it would not take whole is ignored. They are read whether or not the settings window ran, and so is the controls profile (controls_profile below) the window's Input tab edits.
// So the order is: the launch environment, the player's env.txt, the bundle's, saved choices, the host's tested defaults (docs/frontends.md, Saved choices).
// Before the host starts, the settings window (dm/mac/Launcher.swift dm_mac_launcher, linked in by pack_app.py) runs in this process and puts the player's settings into the environment; it keeps
// what the launch environment and the env files set (DM_ENV_LAUNCH_KEYS, DM_ENV_FILE_KEYS). DM_LAUNCHER=0 or --no-launcher (open <app> --args --no-launcher) starts the game without the window,
// with the saved choices; so does "Show this window at launch" turned off.
#include <CoreFoundation/CoreFoundation.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "romfs_image.h"
#include "save_sync.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"   // the header is the host's: this file uses only its checks (input_map_valid, stick_*_valid)
#include "input_map.h"
#pragma clang diagnostic pop
#include "keymap.h"

extern char **environ;
int dm_mac_launcher(void);   // Launcher.swift: 1 = Play (the settings are in the environment), 0 = the player quit, 2 = no window (apply the saved choices here)
int dm_mac_microphone_consent(void);
int dm_mac_settings_available(void);   // Launcher.swift: 1 = the settings window can be shown while the game runs
int dm_mac_launcher_wait(pid_t pid);   // Launcher.swift: waits for the host with the run loop that shows it (the game's Settings…); waitpid's status, -1 on failure
static pid_t g_child;
static char *g_file_keys, *g_launch_keys;   // the variables the env files set, and the settings the launch environment set (DM_ENV_FILE_KEYS, DM_ENV_LAUNCH_KEYS)

static void add_key(char **list, const char *k) {   // a space-separated list of names
    char *s;
    if (asprintf(&s, "%s%s%s", *list ? *list : "", *list ? " " : "", k) < 0) { fputs("[RED] launcher: out of memory\n", stderr); exit(1); }
    free(*list); *list = s;
}

static void forward(int sig) { if (g_child > 0) kill(g_child, sig); }

static int info_string(const char *key, char *out, size_t n) {   // a string key of the bundle's Info.plist
    CFBundleRef b = CFBundleGetMainBundle(); if (!b) return 0;
    CFStringRef k = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
    CFTypeRef v = CFBundleGetValueForInfoDictionaryKey(b, k); CFRelease(k);
    return v && CFGetTypeID(v) == CFStringGetTypeID() && CFStringGetCString(v, out, (CFIndex)n, kCFStringEncodingUTF8) && *out;
}

static void alert(const char *title, const char *msg) {   // a dialog (the app has no window of its own), and the same line on stderr
    fprintf(stderr, "[RED] %s\n", msg);
    char *script = "on run argv\ndisplay alert (item 1 of argv) message (item 2 of argv) as critical\nend run";
    char *argv[] = {"osascript", "-e", script, (char *)title, (char *)msg, NULL}; pid_t pid; int st;
    if (!posix_spawnp(&pid, "osascript", NULL, NULL, argv, environ)) while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
}

static int modules_present(const char *dm) {   // the packer's inventory detects even a missing binary/table pair
    CFBundleRef b = CFBundleGetMainBundle(); if (!b) return 0;
    CFTypeRef files = CFBundleGetValueForInfoDictionaryKey(b, CFSTR("DMModuleFiles"));
    if (!files || CFGetTypeID(files) != CFArrayGetTypeID() || !CFArrayGetCount(files)) return 0;
    for (CFIndex i = 0; i < CFArrayGetCount(files); i++) {
        CFTypeRef v = CFArrayGetValueAtIndex(files, i); char name[PATH_MAX], path[PATH_MAX]; struct stat st;
        if (CFGetTypeID(v) != CFStringGetTypeID() || !CFStringGetCString(v, name, sizeof name, kCFStringEncodingUTF8) || !*name || strchr(name, '/')) return 0;
        int n = snprintf(path, sizeof path, "%s/%s", dm, name);
        if (n < 0 || (size_t)n >= sizeof path || stat(path, &st) || !S_ISREG(st.st_mode) || access(path, R_OK)) return 0;
    }
    return 1;
}

static void mkdirs(const char *path) {   // mkdir -p
    char p[PATH_MAX]; snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    mkdir(p, 0755);
}

static void env_file(const char *path) {   // KEY=VALUE lines, # starts a comment; a variable already set stays
    FILE *f = fopen(path, "r"); if (!f) return;
    char ln[4096];
    while (fgets(ln, sizeof ln, f)) {
        char *s = ln; while (*s == ' ' || *s == '\t') s++;
        char *e = s + strlen(s); while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        char *eq = strchr(s, '=');
        if (*s == '#' || !eq || eq == s) continue;
        *eq = 0; char *k = s; for (char *t = eq - 1; t > k && (*t == ' ' || *t == '\t'); t--) *t = 0;
        if (!getenv(k)) { setenv(k, eq + 1, 0); add_key(&g_file_keys, k); fprintf(stderr, "launcher: env %s=%s (%s)\n", k, eq + 1, path); }
    }
    fclose(f);
}

static int saved_accepted(CFDictionaryRef rule, CFStringRef v, const char *s) {   // a saved choice this build still offers: one of its values, or a number in its range
    CFTypeRef values = CFDictionaryGetValue(rule, CFSTR("values"));
    if (values && CFGetTypeID(values) == CFArrayGetTypeID()) {
        for (CFIndex i = 0; i < CFArrayGetCount(values); i++) {
            CFTypeRef o = CFArrayGetValueAtIndex(values, i);
            if (CFGetTypeID(o) == CFStringGetTypeID() && CFStringCompare(o, v, 0) == kCFCompareEqualTo) return 1;
        }
        return 0;
    }
    CFTypeRef lo = CFDictionaryGetValue(rule, CFSTR("min")), hi = CFDictionaryGetValue(rule, CFSTR("max")); double l, h;
    if (!lo || !hi || CFGetTypeID(lo) != CFNumberGetTypeID() || CFGetTypeID(hi) != CFNumberGetTypeID()) return 0;
    CFNumberGetValue(lo, kCFNumberDoubleType, &l); CFNumberGetValue(hi, kCFNumberDoubleType, &h);
    char *end; double x = strtod(s, &end);
    return *s && !isspace((unsigned char)*s) && !strpbrk(s, "xX") && !*end && x == x && x >= l && x <= h;   // as Setting.accepts (LauncherSettings.swift): no leading space, no hex, no NaN
}

static CFArrayRef setting_rules(void) {   // Info.plist DMSettings (pack_app.py, from launcher.json): each setting's variable and the values it takes
    CFBundleRef b = CFBundleGetMainBundle(); if (!b) return NULL;
    CFTypeRef rules = CFBundleGetValueForInfoDictionaryKey(b, CFSTR("DMSettings"));
    return rules && CFGetTypeID(rules) == CFArrayGetTypeID() ? rules : NULL;
}

static int rule_env(CFTypeRef rule, char *env, size_t n) {   // a rule's variable name
    if (CFGetTypeID(rule) != CFDictionaryGetTypeID()) return 0;
    CFTypeRef e = CFDictionaryGetValue(rule, CFSTR("env"));
    return e && CFGetTypeID(e) == CFStringGetTypeID() && CFStringGetCString(e, env, (CFIndex)n, kCFStringEncodingUTF8);
}

// A community app may keep established launch defaults different from a newer host's defaults. The signed optional dictionary is checked against DMSettings;
// environment and saved choices already applied above win, including an explicit empty value. This also keeps launches without the settings window consistent.
static void app_default_choices(void) {
    CFBundleRef bundle = CFBundleGetMainBundle(); if (!bundle) return;
    CFTypeRef defaults = CFBundleGetValueForInfoDictionaryKey(bundle, CFSTR("DMSettingDefaults"));
    CFArrayRef rules = setting_rules();
    if (!defaults || CFGetTypeID(defaults) != CFDictionaryGetTypeID() || !rules) return;
    for (CFIndex i = 0; i < CFArrayGetCount(rules); i++) {
        CFTypeRef rule = CFArrayGetValueAtIndex(rules, i); char env[128], text[256];
        if (!rule_env(rule, env, sizeof env) || getenv(env)) continue;
        CFStringRef key = CFStringCreateWithCString(NULL, env, kCFStringEncodingUTF8);
        CFTypeRef value = CFDictionaryGetValue(defaults, key); CFRelease(key);
        if (value && CFGetTypeID(value) == CFStringGetTypeID() &&
            CFStringGetCString(value, text, sizeof text, kCFStringEncodingUTF8) && saved_accepted(rule, value, text))
            setenv(env, text, 0);
    }
}

static void saved_control(CFStringRef domain, const char *env, int pad) {   // DM_KEYMAP / DM_PAD_MAP: checked by the host's parser, not by DMSettings
    CFStringRef key = CFStringCreateWithFormat(NULL, NULL, CFSTR("launcher.%s"), env);
    CFPropertyListRef v = CFPreferencesCopyAppValue(key, domain); CFRelease(key);
    if (!v) return;
    char s[1024];
    if (CFGetTypeID(v) != CFStringGetTypeID() || !CFStringGetCString(v, s, sizeof s, kCFStringEncodingUTF8)) fprintf(stderr, "launcher: saved choice for %s ignored: not a string of at most %zu bytes\n", env, sizeof s - 1);
    else if (!input_map_valid(s, pad)) fprintf(stderr, "launcher: saved choice %s=%s ignored: the host does not take it\n", env, s);
    else if (getenv(env)) fprintf(stderr, "launcher: saved choice %s=%s not used: %s=%s is set (environment or env.txt)\n", env, s, env, getenv(env));
    else { setenv(env, s, 0); fprintf(stderr, "launcher: env %s=%s (saved choice)\n", env, s); }
    CFRelease(v);
}

// The controls profile: ~/Library/Application Support/nxnative/controls/<name>.txt, the one this game picked in the settings window's Input tab (controls.profile in the app's
// preferences), else Default.txt, which every game shares. KEY=VALUE lines of DM_KEYMAP, DM_PAD_MAP, DM_PAD_ABXY, DM_PAD_STICK_DZ, DM_PAD_STICK_SENS, each checked by the host's parser (input_map.h);
// a variable already set (the environment, an env file, a launcher.<VAR> saved choice) keeps its value. No file: the host's own mapping
static const char *const controls[] = {"DM_KEYMAP", "DM_PAD_MAP", "DM_PAD_STICK_DZ", "DM_PAD_STICK_SENS", "DM_PAD_ABXY"};
enum { NCONTROLS = sizeof controls / sizeof *controls };
static int keymap_valid(const char *s) { keymap m; return !km_parse(&m, s, NULL, 0); }
static void controls_profile(CFStringRef domain, const char *home) {
    char name[128] = "Default", path[PATH_MAX];
    CFPropertyListRef v = CFPreferencesCopyAppValue(CFSTR("controls.profile"), domain);
    if (v && CFGetTypeID(v) == CFStringGetTypeID()) CFStringGetCString(v, name, sizeof name, kCFStringEncodingUTF8);
    if (v) CFRelease(v);
    if (!*name || strchr(name, '/') || *name == '.') { fprintf(stderr, "launcher: controls profile name '%s' ignored, Default used\n", name); snprintf(name, sizeof name, "Default"); }
    snprintf(path, sizeof path, "%s/Library/Application Support/nxnative/controls/%s.txt", home, name);
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "launcher: no controls profile %s (%s): the host's own mapping\n", name, path); return; }
    char ln[KM_FORMAT_MAX + 64];
    while (fgets(ln, sizeof ln, f)) {
        ln[strcspn(ln, "\r\n")] = 0;
        char *eq = strchr(ln, '='); if (*ln == '#' || !eq) continue;
        *eq = 0; const char *k = ln, *s = eq + 1; int i = 0;
        while (i < NCONTROLS && strcmp(k, controls[i])) i++;
        if (i == NCONTROLS) { fprintf(stderr, "launcher: controls profile %s: %s is not a control, ignored\n", name, k); continue; }
        int ok = i == 0 ? keymap_valid(s) : i == 1 ? input_map_valid(s, 1) : i == 2 ? stick_dz_valid(s) : i == 3 ? stick_sens_valid(s) : pad_abxy_valid(s);
        if (!ok) fprintf(stderr, "launcher: controls profile %s: %s=%s ignored: the host does not take it\n", name, k, s);
        else if (getenv(k)) fprintf(stderr, "launcher: controls profile %s: %s=%s not used: %s=%s is set\n", name, k, s, k, getenv(k));
        else { setenv(k, s, 0); fprintf(stderr, "launcher: env %s=%s (controls profile %s)\n", k, s, name); }
    }
    fclose(f);
}

static void saved_keymap(void);

static void saved_choices(int window) {   // after the env files, before the bundle's own defaults (DM_LANG): a variable already set keeps its value. window: the settings window ran and applied its own settings
    CFArrayRef rules = setting_rules(); CFStringRef domain = CFBundleGetIdentifier(CFBundleGetMainBundle());
    if (!domain) return;
    const char *off = getenv("DM_SAVED_CHOICES");
    if (off && !strcmp(off, "0")) { fprintf(stderr, "launcher: saved choices ignored (DM_SAVED_CHOICES=0)\n"); return; }
    for (CFIndex i = 0; rules && !window && i < CFArrayGetCount(rules); i++) {   // packed without launcher settings: nothing of these to choose
        CFTypeRef rule = CFArrayGetValueAtIndex(rules, i); char env[128], s[256];
        if (!rule_env(rule, env, sizeof env)) continue;
        CFStringRef key = CFStringCreateWithFormat(NULL, NULL, CFSTR("launcher.%s"), env);
        CFPropertyListRef v = CFPreferencesCopyAppValue(key, domain); CFRelease(key);
        if (!v) continue;
        if (CFGetTypeID(v) != CFStringGetTypeID() || !CFStringGetCString(v, s, sizeof s, kCFStringEncodingUTF8)) fprintf(stderr, "launcher: saved choice for %s ignored: not a string of at most %zu bytes\n", env, sizeof s - 1);
        else if (!saved_accepted(rule, v, s)) fprintf(stderr, "launcher: saved choice %s=%s ignored: this build does not offer it\n", env, s);
        else if (getenv(env)) fprintf(stderr, "launcher: saved choice %s=%s not used: %s=%s is set (environment or env.txt)\n", env, s, env, getenv(env));
        else { setenv(env, s, 0); fprintf(stderr, "launcher: env %s=%s (saved choice)\n", env, s); }
        CFRelease(v);
    }
    saved_keymap(); saved_control(domain, "DM_PAD_MAP", 1);
    const char *home = getenv("HOME"); if (home && *home) controls_profile(domain, home);
}

// Cloud saves: the folder chosen in the settings window (Launcher.swift CloudSavesSection, cloudSaves.folder in the app's preferences) becomes DM_SAVE_SYNC
// (dm/host/save_sync.h), with or without the window; a DM_SAVE_SYNC the launch environment or an env file set wins. A front end may write the key too (docs/frontends.md, The cloud saves folder)
static void cloud_saves_folder(void) {
    CFStringRef domain = CFBundleGetIdentifier(CFBundleGetMainBundle());
    if (getenv("DM_SAVE_SYNC") || !domain) return;
    CFPropertyListRef v = CFPreferencesCopyAppValue(CFSTR("cloudSaves.folder"), domain); char s[PATH_MAX];
    if (v && CFGetTypeID(v) == CFStringGetTypeID() && CFStringGetCString(v, s, sizeof s, kCFStringEncodingUTF8) && *s) {
        setenv("DM_SAVE_SYNC", s, 1); fprintf(stderr, "launcher: cloud saves through %s\n", s);
    }
    if (v) CFRelease(v);
}

// Run after either launch path has applied its choices, before spawning dmhost. The bundle
// owns the OS permission request. Denial disables capture for this run, without changing the saved choice.
static void microphone_at_launch(void) {
    const char *enabled = getenv("DM_MIC");
    if (!enabled || strcmp(enabled, "1")) return;
    const char *file = getenv("DM_MIC_FILE");
    if (file && *file) return;   // diagnostic file input never opens the hardware microphone
    if (!CFBundleGetValueForInfoDictionaryKey(CFBundleGetMainBundle(), CFSTR("NSMicrophoneUsageDescription")) ||
        !dm_mac_microphone_consent()) {
        setenv("DM_MIC", "0", 1);
        return;
    }
    const char *ignore = getenv("DM_SAVED_CHOICES");
    CFStringRef domain = CFBundleGetIdentifier(CFBundleGetMainBundle());
    if (getenv("DM_MIC_DEVICE") || (ignore && !strcmp(ignore, "0")) || !domain) return;
    CFPropertyListRef value = CFPreferencesCopyAppValue(CFSTR("launcher.DM_MIC_DEVICE"), domain);
    char uid[256];
    if (value && CFGetTypeID(value) == CFStringGetTypeID() && CFStringGetCString(value, uid, sizeof uid, kCFStringEncodingUTF8) && *uid)
        setenv("DM_MIC_DEVICE", uid, 0);
    if (value) CFRelease(value);
}

// Dynamic display choices are not part of the app's static DMSettings list. Keep the same override order and saved-choice opt-out.
static void screen_at_launch(void) {
    const char *ignore = getenv("DM_SAVED_CHOICES");
    CFStringRef domain = CFBundleGetIdentifier(CFBundleGetMainBundle());
    if (getenv("DM_SCREEN") || (ignore && !strcmp(ignore, "0")) || !domain) return;
    CFPropertyListRef value = CFPreferencesCopyAppValue(CFSTR("launcher.DM_SCREEN"), domain);
    char screen[1024];
    if (value && CFGetTypeID(value) == CFStringGetTypeID() &&
        CFStringGetCString(value, screen, sizeof screen, kCFStringEncodingUTF8) && *screen)
        setenv("DM_SCREEN", screen, 0);
    if (value) CFRelease(value);
}

// The keyboard map: a saved choice as the others (launcher.DM_KEYMAP in the app's preferences, keymap.h's full form, written by the settings window's Keyboard section and the
// in-game Keyboard Map panel), in the same order and with DM_SAVED_CHOICES=0. It has no launcher.json row, so DMSettings cannot check it: the host's own parser does, and a value
// it would not take whole is ignored. Read whether or not the settings window ran, since the window applies only launcher.json's settings
static void saved_keymap(void) {
    CFStringRef domain = CFBundleGetIdentifier(CFBundleGetMainBundle());
    const char *off = getenv("DM_SAVED_CHOICES");
    if (!domain || (off && !strcmp(off, "0"))) return;
    CFPropertyListRef v = CFPreferencesCopyAppValue(CFSTR("launcher.DM_KEYMAP"), domain); static char s[KM_FORMAT_MAX]; keymap m;
    if (!v) return;
    if (CFGetTypeID(v) != CFStringGetTypeID() || !CFStringGetCString(v, s, sizeof s, kCFStringEncodingUTF8)) fprintf(stderr, "launcher: saved choice for DM_KEYMAP ignored: not a string of at most %zu bytes\n", sizeof s - 1);
    else if (km_parse(&m, s, NULL, 0)) fprintf(stderr, "launcher: saved choice DM_KEYMAP=%s ignored: the host does not take it\n", s);
    else if (getenv("DM_KEYMAP")) fprintf(stderr, "launcher: saved choice DM_KEYMAP=%s not used: DM_KEYMAP=%s is set (environment or env.txt)\n", s, getenv("DM_KEYMAP"));
    else { setenv("DM_KEYMAP", s, 0); fprintf(stderr, "launcher: env DM_KEYMAP=%s (saved choice)\n", s); }
    CFRelease(v);
}

// keymap.h for the settings window (Launcher.swift imports no C header: @_silgen_name): the targets, the bindings' labels, and a map read and written as KM_SLOTS targets by binding
// (mouse buttons from key code 128) with the mouse's settings, KM_OUTS of each: the outputs' sources (KM_SRC_OFF, KM_SRC_MOUSE or a key code), speeds and inverts
int dm_km_groups(void) { return KM_NGROUPS; }   // the sheet's groups, as the panel's and the keymap files' (km_groups)
const char *dm_km_group_title(int g) { return g >= 0 && g < KM_NGROUPS ? km_groups[g].title : ""; }
int dm_km_group_size(int g) { return g >= 0 && g < KM_NGROUPS ? km_groups[g].n : 0; }
int dm_km_group_target(int g, int i) { return g >= 0 && g < KM_NGROUPS && i >= 0 && i < km_groups[g].n ? km_groups[g].targets[i] : -1; }
int dm_km_slot(int code, int mods) { return km_layer(mods) * KM_KEYS + code; }   // a key pressed with mods (KM_MOD_*: 1 Shift, 2 Control, 4 Option) as a binding, as the panel binds it
const char *dm_km_target_label(int t) { return t >= 0 && t < KM_N ? km_targets[t].label : ""; }
int dm_km_slots(void) { return KM_SLOTS; }
int dm_km_keys(void) { return KM_KEYS; }
const char *dm_km_slot_label(int slot) { static char b[64]; return km_slot_label(slot, b, sizeof b); }
int dm_km_bindable(int slot) { return km_slot_bindable(slot); }
static keymap km_of(const uint8_t *key, const int *src, const float *speed, const int *invert) {
    keymap m; memcpy(m.key, key, KM_SLOTS); memcpy(m.mouse_src, src, sizeof m.mouse_src); memcpy(m.mouse_speed, speed, sizeof m.mouse_speed); memcpy(m.mouse_invert, invert, sizeof m.mouse_invert); return m;
}
int dm_km_read(const char *map, uint8_t *key, int *src, float *speed, int *invert) {   // key: KM_SLOTS bytes
    keymap m; int bad = km_parse(&m, map ? map : "", NULL, 0); memcpy(key, m.key, KM_SLOTS);
    memcpy(src, m.mouse_src, sizeof m.mouse_src); memcpy(speed, m.mouse_speed, sizeof m.mouse_speed); memcpy(invert, m.mouse_invert, sizeof m.mouse_invert); return bad;
}
int dm_km_format_max(void) { return KM_FORMAT_MAX; }
int dm_km_bind(uint8_t *key, int target, int slot, int add) {   // the binding presses target (slot -1: target loses all; add: it keeps its others); the target the binding had, -1 none
    keymap m; memcpy(m.key, key, KM_SLOTS); int was = slot >= 0 && slot < KM_SLOTS && m.key[slot] != KM_NONE && m.key[slot] != target ? m.key[slot] : -1;
    if (!add || slot < 0) km_bind(&m, target, -1);
    if (slot >= 0) km_bind(&m, target, slot);
    memcpy(key, m.key, KM_SLOTS); return was;
}
int dm_km_write(const uint8_t *key, const int *src, const float *speed, const int *invert, char *out, size_t n) { keymap m = km_of(key, src, speed, invert); return km_format(&m, out, n); }
int dm_km_outs(void) { return KM_OUTS; }
const char *dm_km_out_label(int o) { return o >= 0 && o < KM_OUTS ? km_out_labels[o] : ""; }
int dm_km_src_off(void) { return KM_SRC_OFF; }
int dm_km_src_mouse(void) { return KM_SRC_MOUSE; }
int dm_km_mouse_key(int button) { return button >= 0 && button < KM_MOUSE_N ? KM_MOUSE + button : -1; }   // a mouse button's key code (NSEvent buttonNumber), -1 none
const char *dm_km_src_label(int src) { static char b[64]; return km_src_label(src, b, sizeof b); }
void dm_km_mouse_set(int *src, int out, int v) { keymap m; memcpy(m.mouse_src, src, sizeof m.mouse_src); km_mouse_set(&m, out, v); memcpy(src, m.mouse_src, sizeof m.mouse_src); }   // keymap.h km_mouse_set
static km_preset g_presets[KM_MAX_PRESETS]; static int g_npresets;   // Default and the keymap files (keymap.h), as the last dm_km_presets_load found them
int dm_km_presets_load(void) {
    char err[2048]; g_npresets = km_presets_load(g_presets, KM_MAX_PRESETS, err, sizeof err);
    if (*err) fprintf(stderr, "[RED] launcher: keymap files: lines skipped: %s\n", err);
    return g_npresets;
}
const char *dm_km_preset_name(int i) { return i >= 0 && i < g_npresets ? g_presets[i].name : ""; }
const char *dm_km_preset_map(int i) { return i >= 0 && i < g_npresets ? g_presets[i].map : ""; }
int dm_km_preset_save(const uint8_t *key, const int *src, const float *speed, const int *invert, const char *name, char *path, size_t n) { keymap m = km_of(key, src, speed, invert); return km_preset_save(&m, name, path, n); }
const char *dm_km_preset_dir(void) { static char d[1024]; return km_preset_dir(d, sizeof d) ? d : ""; }

// Mods (docs/frontends.md, Mods): <sup>/mods.txt names the mods that are on, one folder of <sup>/mods per line, the first winning where two have the same file. Of each one:
//   - romfs/ (or the folder itself when it has no romfs/, exefs/ or aoc/) becomes a DM_ROMFS_OVERLAY folder
//   - exefs/ becomes a DM_EXEFS_PATCHES folder: its IPS and pchtxt patches are applied at load (hle_exefs.c)
//   - aoc/<index>/ becomes a DM_AOC_OVERLAY_<index> folder, over the add-on content of that index (hle_fs.c)
// A variable the launch environment or an env file set wins over the list
static void env_append(char **v, size_t *n, const char *p) {
    size_t k = strlen(p); char *o = realloc(*v, *n + k + 2); if (!o) return;
    *v = o; if (*n) o[(*n)++] = ':'; memcpy(o + *n, p, k + 1); *n += k;
}
static int is_dir(const char *p) { struct stat st; return !stat(p, &st) && S_ISDIR(st.st_mode); }
#define AOC_MAX 256
static void mods_overlay(const char *sup) {
    char p[PATH_MAX], ln[512], *rom = NULL, *exe = NULL, *aoc[AOC_MAX] = { 0 }; size_t nrom = 0, nexe = 0, naoc[AOC_MAX] = { 0 };
    int keep_rom = getenv("DM_ROMFS_OVERLAY") != NULL, keep_exe = getenv("DM_EXEFS_PATCHES") != NULL;
    snprintf(p, sizeof p, "%s/mods.txt", sup);
    FILE *f = fopen(p, "r"); if (!f) return;
    while (fgets(ln, sizeof ln, f)) {
        char *s = ln; while (*s == ' ' || *s == '\t') s++;
        char *e = s + strlen(s); while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        if (!*s || *s == '#' || strchr(s, '/') || strchr(s, ':') || !strcmp(s, ".") || !strcmp(s, "..")) continue;
        char mod[PATH_MAX]; snprintf(mod, sizeof mod, "%s/mods/%s", sup, s);
        if (!is_dir(mod)) { fprintf(stderr, "[RED] launcher: mod %s: no folder %s\n", s, mod); continue; }
        char ex[PATH_MAX], ao[PATH_MAX]; snprintf(p, sizeof p, "%s/romfs", mod); snprintf(ex, sizeof ex, "%s/exefs", mod); snprintf(ao, sizeof ao, "%s/aoc", mod);
        int has_rom = is_dir(p), has_exe = is_dir(ex), has_aoc = is_dir(ao);
        if (has_rom) env_append(&rom, &nrom, p);
        else if (!has_exe && !has_aoc) env_append(&rom, &nrom, mod);   // the game's files directly in the mod's folder
        if (has_exe) env_append(&exe, &nexe, ex);
        if (has_aoc) for (int i = 0; i < AOC_MAX; i++) { snprintf(p, sizeof p, "%s/%d", ao, i); if (is_dir(p)) env_append(&aoc[i], &naoc[i], p); }
        fprintf(stderr, "launcher: mod %s (%s%s%s%s)\n", s, mod, has_rom || (!has_exe && !has_aoc) ? ", files" : "", has_exe ? ", exefs patches" : "", has_aoc ? ", add-on content files" : "");
    }
    fclose(f);
    if (rom && !keep_rom) setenv("DM_ROMFS_OVERLAY", rom, 1);
    if (exe && !keep_exe) setenv("DM_EXEFS_PATCHES", exe, 1);
    for (int i = 0; i < AOC_MAX; i++) if (aoc[i]) {
        char key[40]; snprintf(key, sizeof key, "DM_AOC_OVERLAY_%d", i);
        if (!getenv(key)) setenv(key, aoc[i], 1);
        free(aoc[i]);
    }
    free(rom); free(exe);
}

// A game of several programs (Super Mario 3D All-Stars): pack_app.py's table of them, with this app's paths filled in (it may move), for oe::ExecuteProgram (DM_PROGRAMS, hle_oe.c)
static void programs_table(const char *contents, const char *res, const char *sup) {
    char in[PATH_MAX], out[PATH_MAX]; snprintf(in, sizeof in, "%s/dm/programs.tsv", res); snprintf(out, sizeof out, "%s/programs.tsv", sup);
    FILE *f = fopen(in, "r"); if (!f) return;
    FILE *o = fopen(out, "w"); if (!o) { fprintf(stderr, "[RED] launcher: cannot write %s\n", out); fclose(f); return; }
    int c;
    while ((c = fgetc(f)) != EOF) {
        if (c != '@') { fputc(c, o); continue; }
        int k = fgetc(f), e = fgetc(f); const char *v = k == 'R' ? res : k == 'C' ? contents : k == 'S' ? sup : NULL;
        if (v && e == '@') fputs(v, o); else { fputc(c, o); if (k != EOF) fputc(k, o); if (e != EOF) fputc(e, o); }
    }
    fclose(f); fclose(o); setenv("DM_PROGRAMS", out, 0);
}

int main(int argc, char **argv) {
    char self[PATH_MAX], exe[PATH_MAX]; uint32_t n = sizeof self;
    if (_NSGetExecutablePath(self, &n) || !realpath(self, exe)) return 1;
    char contents[PATH_MAX], res[PATH_MAX], host[PATH_MAX], dm[PATH_MAX], romfs[PATH_MAX], p[PATH_MAX];
    snprintf(contents, sizeof contents, "%s", exe); *strrchr(contents, '/') = 0; *strrchr(contents, '/') = 0;   // .../Contents/MacOS/<launcher> → .../Contents
    snprintf(res, sizeof res, "%s/Resources", contents); snprintf(host, sizeof host, "%s/MacOS/dmhost", contents);
    snprintf(dm, sizeof dm, "%s/dm", res); snprintf(romfs, sizeof romfs, "%s/romfs", res);
    char name[256] = "nxnative", id[64] = "", marker[512] = "", lang[32] = "";
    if (!info_string("CFBundleName", name, sizeof name)) snprintf(name, sizeof name, "nxnative");
    info_string("DMRomfsMarker", marker, sizeof marker); info_string("DMLanguage", lang, sizeof lang);
    if (!info_string("DMTitleID", id, sizeof id) || strchr(id, '/')) { alert(name, "This app has no title ID in its Info.plist (DMTitleID): pack it again with build_ipa_from_nsp.py --platform mac-app."); return 1; }
    struct stat st; snprintf(p, sizeof p, "%s/romfs.img", res);
    int valid_romfs;
    if (!stat(p, &st)) {
        romfs_img *image = romfs_image_open(p); valid_romfs = image != NULL;
        romfs_image_close(image); snprintf(romfs, sizeof romfs, "%s", p);
    } else { snprintf(p, sizeof p, "%s/%s", romfs, marker); valid_romfs = !stat(p, &st); }
    if (access(host, X_OK) || !valid_romfs || !modules_present(dm)) {
        alert(name, "The game data inside this app is missing or incomplete (Contents/Resources/romfs.img, Contents/Resources/dm or Contents/MacOS/dmhost): pack it again with build_ipa_from_nsp.py --platform mac-app.");
        return 1;
    }
    const char *home = getenv("HOME"); if (!home || !*home) return 1;
    char sup[PATH_MAX], save[PATH_MAX], temp[PATH_MAX], logs[PATH_MAX], log[PATH_MAX], prev[PATH_MAX];
    snprintf(sup, sizeof sup, "%s/Library/Application Support/nxnative/%s", home, id);
    snprintf(save, sizeof save, "%s/save", sup); snprintf(temp, sizeof temp, "%s/temp", sup);
    snprintf(logs, sizeof logs, "%s/Library/Logs/nxnative", home);
    snprintf(log, sizeof log, "%s/%s.log", logs, id); snprintf(prev, sizeof prev, "%s/%s.prev.log", logs, id);
    mkdirs(save); mkdirs(temp); mkdirs(logs);
    rename(log, prev);
    int fd = open(log, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); close(fd); setvbuf(stdout, NULL, _IOLBF, 0); }
    fprintf(stderr, "launcher: %s (%s), host %s\n", name, id, host);
    CFArrayRef rules = setting_rules();   // the settings the launch environment already set: the window shows them, fixed
    for (CFIndex i = 0; rules && i < CFArrayGetCount(rules); i++) { char env[128]; if (rule_env(CFArrayGetValueAtIndex(rules, i), env, sizeof env) && getenv(env)) add_key(&g_launch_keys, env); }
    for (int i = 0; i < NCONTROLS; i++) if (getenv(controls[i])) add_key(&g_launch_keys, controls[i]);   // the controls too: the Input tab shows them fixed, also once the profile is in the environment
    if (getenv("DM_SCREEN")) add_key(&g_launch_keys, "DM_SCREEN");
    snprintf(p, sizeof p, "%s/env.txt", sup); env_file(p);
    snprintf(p, sizeof p, "%s/env.txt", dm); env_file(p);
    setenv("DM_ENV_FILE_KEYS", g_file_keys ? g_file_keys : "", 1); setenv("DM_ENV_LAUNCH_KEYS", g_launch_keys ? g_launch_keys : "", 1);
    free(g_file_keys); free(g_launch_keys);
    setenv("DM_SAVE", save, 0);   // before the window: its cloud-save check compares this save with the cloud's (Launcher.swift SaveCheck)
    int window = !(getenv("DM_LAUNCHER") && !strcmp(getenv("DM_LAUNCHER"), "0"));
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--no-launcher")) window = 0;
    if (!window) fprintf(stderr, "launcher: no settings window (DM_LAUNCHER=0 or --no-launcher)\n");
    int shown = window ? dm_mac_launcher() : 2;
    if (!shown) return 0;   // Quit: no game
    saved_choices(shown == 1);   // the window applied its settings; the controls are not among them
    app_default_choices();
    cloud_saves_folder();
    microphone_at_launch();
    screen_at_launch();
    setenv("DM_ROOT", sup, 0); setenv("DM_ROMFS", romfs, 0); setenv("DM_TEMP", temp, 0);
    snprintf(p, sizeof p, "%s/Pictures/nxnative/%s", home, id); setenv("DM_ALBUM_DIR", p, 0);   // local album screenshots (hle_album.c); created lazily on first save
    mods_overlay(getenv("DM_ROOT"));
    snprintf(p, sizeof p, "%s/Library/Application Support/nxnative/system", home); setenv("DM_SYSTEM_DIR", p, 0);   // the player's own console files, for every game
    snprintf(p, sizeof p, "%s/msl", res); setenv("DM_MSL_DIR", p, 0);
    snprintf(p, sizeof p, "%s/font", dm); setenv("DM_FONT_DIR", p, 0);
    snprintf(p, sizeof p, "%s/shader_map.tsv", dm); if (!stat(p, &st)) setenv("DM_NVN_SHMAP", p, 0);
    snprintf(p, sizeof p, "%s/shader_missing.txt", sup); setenv("DM_NVN_MISSING_KEYS", p, 0);   // the shaders this app's library lacked, for the next --seen-shaders build: a log is gone after two more starts (nvn_mtl.m shader_missing_note)
    snprintf(p, sizeof p, "%s/nvn-compiler/python/bin/python3", res);
    if (!access(p, X_OK)) {
        setenv("DM_NVN_RUNTIME_PYTHON", p, 0);
        snprintf(p, sizeof p, "%s/nvn-compiler/dm/gfx/tools/dmsh_live.py", res);
        setenv("DM_NVN_RUNTIME_COMPILER", p, 0);
        setenv("DM_NVN_RUNTIME_SOURCE", "1", 0);
    }
    snprintf(p, sizeof p, "%s/aoc", res); if (!stat(p, &st)) setenv("DM_AOC_DIR", p, 0);
    snprintf(p, sizeof p, "%s/pso", res); if (!stat(p, &st)) setenv("DM_PSO_BUNDLE", p, 0);   // the bases of every shader pair: the first start builds none
    if (*lang) setenv("DM_LANG", lang, 0);
    setenv("DM_WINDOW", "1", 0); setenv("DM_AUDIO", "1", 0);
    programs_table(contents, res, sup);
    if (chdir(sup)) { fprintf(stderr, "[RED] launcher: cannot enter %s\n", sup); return 1; }
    struct sigaction sa = {.sa_handler = forward};   // no SA_RESTART: waitpid below sees EINTR and waits again
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL); sigaction(SIGHUP, &sa, NULL);
    // The game's Settings… (dm/host/front_mac.m) asks this process for the settings window: DM_SETTINGS_PID names it, and the wait runs with the window's run loop
    int live = dm_mac_settings_available();
    if (live) { snprintf(p, sizeof p, "%d", (int)getpid()); setenv("DM_SETTINGS_PID", p, 1); }
    char *host_argv[] = {host, dm, NULL};
    int err = posix_spawn(&g_child, host, NULL, NULL, host_argv, environ);
    if (err) { fprintf(stderr, "[RED] launcher: cannot start %s: %s\n", host, strerror(err)); return 1; }
    int status;
    if (live) { if ((status = dm_mac_launcher_wait(g_child)) == -1) return 1; }
    else while (waitpid(g_child, &status, 0) < 0) if (errno != EINTR) return 1;
    // Cloud saves (DM_SAVE_SYNC, dm/host/save_sync.h): what the host committed and had not sent yet goes now, after a crash too (the committed save is whole whatever the host was doing)
    // DM_SAVE as the host had it: an env file or the launch environment may have set another folder than this app's own
    if (!save_sync_after_exit(getenv("DM_SAVE"), id)) fprintf(stderr, "launcher: the save did not reach the cloud; it goes at the next start\n");
    if (WIFSIGNALED(status)) { fprintf(stderr, "launcher: the host stopped on signal %d\n", WTERMSIG(status)); return 128 + WTERMSIG(status); }
    fprintf(stderr, "launcher: the host exited with %d\n", WEXITSTATUS(status));
    return WEXITSTATUS(status);
}
