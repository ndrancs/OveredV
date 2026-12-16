import json
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent / "dev"))
import acv_debug  # noqa: E402


class TestAcvDebugHarness(unittest.TestCase):
    def test_resolve_scene_aliases(self):
        self.assertEqual(acv_debug.resolve_scene_name("debug"), "SortieDebugSettingScene")
        self.assertEqual(acv_debug.resolve_scene_name("ACTEST"), "AcTestScene")
        self.assertEqual(acv_debug.resolve_scene_name("viewer"), "AppViewer")
        self.assertEqual(acv_debug.resolve_scene_name("movies"), "MovieSelectScene")
        self.assertEqual(acv_debug.resolve_scene_name("CustomScene"), "CustomScene")

    def test_generate_viewer_inis(self):
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            usrdir = root / "USRDIR"
            (usrdir / "mission").mkdir(parents=True)
            (usrdir / "mission" / "mission_0000.xml").write_text("<m/>", encoding="utf-8")
            (usrdir / "mission" / "arena_2000.xml").write_text("<m/>", encoding="utf-8")
            (usrdir / "model" / "map" / "m0050").mkdir(parents=True)
            (usrdir / "model" / "map" / "m720").mkdir(parents=True)
            (usrdir / "model" / "map" / "notamap").mkdir(parents=True)
            out = root / "app_home"
            mc, mapc = acv_debug.generate_viewer_inis(usrdir, out)
            self.assertEqual(mc, 2)
            self.assertEqual(mapc, 2)
            mtxt = (out / "missions.ini").read_text(encoding="utf-8")
            self.assertIn("mission_0000 = 0", mtxt)
            self.assertIn("arena_2000 = 2000", mtxt)
            maptxt = (out / "map.ini").read_text(encoding="utf-8")
            self.assertIn("m0050 = m0050", maptxt)
            self.assertIn("m720 = m720", maptxt)
            self.assertNotIn("notamap", maptxt)

    def test_summarize_telemetry_jsonl_and_live_cmd(self):
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            tel = root / "tel.jsonl"
            tel.write_text(
                "\n".join([
                    json.dumps({"fps": 59.5, "scene": "AppViewer", "flags_mask": "0x1",
                                "move": {"kick_frames": 0, "kick_max_vy": 0.0, "col_vclose": 0.0}}),
                    json.dumps({"fps": 60.0, "scene": "AcTestScene", "flags_mask": "0x3",
                                "move": {"kick_frames": 4, "kick_max_vy": 15.2, "col_vclose": 240.5}}),
                ]) + "\n",
                encoding="utf-8",
            )
            summary = acv_debug.summarize_telemetry_jsonl(tel)
            self.assertEqual(summary["samples"], 2)
            self.assertEqual(summary["scenes"], ["AppViewer", "AcTestScene"])
            self.assertEqual(summary["kick_frames"], 4)
            self.assertEqual(summary["kick_max_vy"], 15.2)
            self.assertEqual(summary["max_col_vclose"], 240.5)
            self.assertEqual(summary["last_flags_mask"], "0x3")

            cmd = root / "cmd.txt"
            acv_debug.write_live_command(cmd, ["flag inf_en 1", "step 2"])
            self.assertEqual(cmd.read_text(encoding="utf-8"), "flag inf_en 1\nstep 2\n")


if __name__ == "__main__":
    unittest.main()
