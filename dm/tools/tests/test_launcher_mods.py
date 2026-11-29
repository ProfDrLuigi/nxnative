"""Exercise the Mac launcher's real mod-list resolver against temporary folders."""
import os
import plistlib
import shutil
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[3]


@unittest.skipUnless(sys.platform == "darwin", "the Mac launcher uses CoreFoundation")
class LauncherMods(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.root = Path(cls.temp.name)
        source = cls.root / "mods_driver.c"
        source.write_text(
            '#define main launcher_program_main\n'
            f'#include "{REPO / "dm/mac/launcher.c"}"\n'
            '#undef main\n'
            'int dm_mac_launcher(int window) { (void)window; return 0; }\n'
            'void dm_mac_record_launch_keys(void) {}\n'
            'void dm_prewarm_upload_schedule(void) {}\n'
            'int dm_mac_microphone_consent(void) { return 0; }\n'
            'int dm_mac_settings_available(void) { return 0; }\n'
            'int dm_mac_launcher_wait(pid_t pid) { (void)pid; return 0; }\n'
            'int main(int argc, char **argv) {\n'
            ' if (argc != 2) return 2; mods_overlay(argv[1]);\n'
            ' const char *keys[] = {"DM_ROMFS_OVERLAY", "DM_EXEFS_PATCHES", "DM_AOC_OVERLAY_1", "DM_AOC_OVERLAY_2", "DM_UPSCALER", "DM_NVN_ENC_THREAD", "DM_FPS_HOLD"};\n'
            ' for (unsigned i = 0; i < sizeof(keys)/sizeof(keys[0]); i++) {\n'
            '   const char *v = getenv(keys[i]); if (v) printf("%s=%s\\n", keys[i], v);\n'
            ' }\n'
            ' return 0;\n'
            '}\n'
        )
        cls.exe = cls.root / "mods_driver"
        subprocess.run(
            ["xcrun", "clang", "-arch", "arm64", "-mmacosx-version-min=26.6",
             "-O1", "-I", str(REPO / "dm/host"), str(source),
             str(REPO / "dm/host/save_sync.c"), str(REPO / "dm/host/save_sync_apple.m"),
             "-fobjc-arc", "-framework", "Foundation", "-framework", "CoreFoundation",
             "-o", str(cls.exe)], check=True, capture_output=True, text=True
        )

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_mods(self, listing=None, extra=None):
        case = Path(tempfile.mkdtemp(dir=self.root))
        for name in ("Alpha/romfs", "Alpha/exefs", "Alpha/aoc/1", "Beta/romfs", "Beta/aoc/2", "Loose"):
            (case / "mods" / name).mkdir(parents=True)
        if listing is not None:
            (case / "mods.txt").write_text(listing)
        env = {k: v for k, v in os.environ.items()
               if not k.startswith("DM_ROMFS_OVERLAY") and not k.startswith("DM_EXEFS_PATCHES")
               and not k.startswith("DM_AOC_OVERLAY_")}
        env.update(extra or {})
        run = subprocess.run([str(self.exe), str(case)], env=env, check=True,
                             capture_output=True, text=True)
        return case, dict(line.split("=", 1) for line in run.stdout.splitlines())

    # Default precedence and value validation are exercised by test_nsp_mac_app.test_saved_choices
    # through the shared Swift resolver; the removed duplicate C defaults reader had separate tests here.

    def test_missing_list_keeps_mods_disabled(self):
        _, got = self.run_mods()
        self.assertEqual(got, {})

    def test_order_romfs_code_dlc_and_loose_files(self):
        case, got = self.run_mods(" # comment\n Alpha \nBeta\r\nLoose\n")
        self.assertEqual(got["DM_ROMFS_OVERLAY"], ":".join(
            str(case / "mods" / p) for p in ("Alpha/romfs", "Beta/romfs", "Loose")))
        self.assertEqual(got["DM_EXEFS_PATCHES"], str(case / "mods/Alpha/exefs"))
        self.assertEqual(got["DM_AOC_OVERLAY_1"], str(case / "mods/Alpha/aoc/1"))
        self.assertEqual(got["DM_AOC_OVERLAY_2"], str(case / "mods/Beta/aoc/2"))

    def test_explicit_overrides_win_including_disabled_overlay(self):
        overrides = {"DM_ROMFS_OVERLAY": "", "DM_EXEFS_PATCHES": "/chosen/code",
                     "DM_AOC_OVERLAY_1": "/chosen/dlc"}
        _, got = self.run_mods("Alpha\n", overrides)
        self.assertEqual(got, overrides)

    def test_invalid_and_missing_names_do_not_escape_mod_directory(self):
        _, got = self.run_mods("../Alpha\n/absolute\n.\n..\nAlpha:Beta\nMissing\n")
        self.assertEqual(got, {})


if __name__ == "__main__":
    unittest.main()
