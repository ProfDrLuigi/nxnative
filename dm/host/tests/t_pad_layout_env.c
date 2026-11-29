#include "../pad_layout_env.h"
#include <assert.h>
#include <unistd.h>

static void directory(const char *path) { assert(!mkdir(path, 0700)); }
static void file(const char *path) { FILE *f = fopen(path, "w"); assert(f); assert(!fclose(f)); }
static void expect(const char *key, const char *value) {
    const char *got = getenv(key); assert(value ? got && !strcmp(got, value) : !got);
}
int main(void) {
    char tmp[] = "/tmp/nxnative-layout-XXXXXX"; assert(mkdtemp(tmp));
    char font[PATH_MAX], xbox[PATH_MAX], ps[PATH_MAX], local[PATH_MAX], fx[PATH_MAX], fp[PATH_MAX], root[PATH_MAX], expected[PATH_MAX * 2];
    snprintf(font, sizeof font, "%s/font", tmp); directory(font);
    snprintf(xbox, sizeof xbox, "%s/overlay_xbox", tmp); directory(xbox);
    snprintf(ps, sizeof ps, "%s/overlay_playstation", tmp); directory(ps);
    snprintf(root, sizeof root, "%s/user", tmp); directory(root);
    snprintf(local, sizeof local, "%s/overlay_xbox", root); directory(local);
    snprintf(fx, sizeof fx, "%s/nintendo_ext_xbox.ttf", font); file(fx);
    snprintf(fp, sizeof fp, "%s/nintendo_ext_playstation.ttf", font); file(fp);
    setenv("DM_FONT_DIR", font, 1); unsetenv("DM_ROOT"); unsetenv("DM_SHARED_FONT_EXT"); unsetenv("DM_ROMFS_OVERLAY");
    setenv("DM_PAD_LAYOUT", "xbox", 1); pad_layout_env();
    expect("DM_SHARED_FONT_EXT", fx); expect("DM_ROMFS_OVERLAY", xbox);
    pad_layout_env(); expect("DM_ROMFS_OVERLAY", xbox);   // preload/main must not append it twice
    setenv("DM_PAD_LAYOUT", "playstation", 1); pad_layout_env();
    expect("DM_SHARED_FONT_EXT", fp); expect("DM_ROMFS_OVERLAY", ps);
    setenv("DM_PAD_LAYOUT", "switch", 1); pad_layout_env();
    expect("DM_SHARED_FONT_EXT", NULL); expect("DM_ROMFS_OVERLAY", NULL);
    setenv("DM_ROOT", root, 1); setenv("DM_PAD_LAYOUT", "xbox", 1); pad_layout_env();
    expect("DM_ROMFS_OVERLAY", local);   // player-provided icons precede the bundle
    setenv("DM_SHARED_FONT_EXT", "/custom/button-font.ttf", 1); setenv("DM_ROMFS_OVERLAY", "/mods/first:/mods/second", 1);
    pad_layout_env(); snprintf(expected, sizeof expected, "/mods/first:/mods/second:%s", local);
    expect("DM_SHARED_FONT_EXT", "/custom/button-font.ttf"); expect("DM_ROMFS_OVERLAY", expected);
    pad_layout_env(); expect("DM_ROMFS_OVERLAY", expected);
    setenv("DM_PAD_LAYOUT", "switch", 1); pad_layout_env();
    expect("DM_SHARED_FONT_EXT", "/custom/button-font.ttf"); expect("DM_ROMFS_OVERLAY", "/mods/first:/mods/second");
    setenv("DM_PAD_LAYOUT", "xbox", 1); setenv("DM_ROMFS_OVERLAY", "", 1); pad_layout_env(); expect("DM_ROMFS_OVERLAY", "");
    setenv("DM_ROMFS_OVERLAY", local, 1); pad_layout_env(); expect("DM_ROMFS_OVERLAY", local);
    setenv("DM_PAD_LAYOUT", "switch", 1); pad_layout_env(); expect("DM_ROMFS_OVERLAY", local);
    unsetenv("DM_SHARED_FONT_EXT"); unsetenv("DM_ROMFS_OVERLAY"); setenv("DM_FONT_DIR", "/nonexistent/font", 1); unsetenv("DM_ROOT");
    setenv("DM_PAD_LAYOUT", "playstation", 1); pad_layout_env(); expect("DM_SHARED_FONT_EXT", NULL); expect("DM_ROMFS_OVERLAY", NULL);
    assert(!unlink(fx)); assert(!unlink(fp)); assert(!rmdir(local)); assert(!rmdir(root)); assert(!rmdir(font)); assert(!rmdir(xbox)); assert(!rmdir(ps)); assert(!rmdir(tmp));
    puts("t_pad_layout_env: fonts, private/bundled overlays, mod precedence, repeat/late choices and missing assets passed");
}
