"""tools/log_report.py: the diagnosis of a player's log, on excerpts of real device logs without names."""
import io
import sys
import tempfile
import unittest
import zipfile
from contextlib import redirect_stdout
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import log_report  # noqa: E402

HEADER = ("[session] Heroes V 0.11-dev (23) started 2026-12-24 02:10:11 on HUAWEI LLD-L31 (HWLLD-H), Android 9 (SDK 28), hi6250, arm64-v8a\n"
          "[session] passport edition=toe renderer=native-gles language=ru system_language=ru-RU new_creatures=0 skip_intro=1 ram_mb=2791 ram_free_mb=901 storage_free_mb=9000\n"
          "[session] switches app=none edition=none\n[session] files mods=none archives=data.pak:900 maps=53\n"
          "[session] t=02:10:50 edition=toe renderer=opengl-es driver=\"ARM / Mali-T830 / OpenGL ES 3.2\" display=2160x1080@60 picture=2160x1080 ui_scale=1 render_scale=1\n"
          "[session] t=02:10:50 changed gfx_noshadows=1(default:0) port_fps_choice=30(default:60)\n")


def perf(scene, fps, bound, p99=90, hot=0, free=700, count=6, limit="30/30/60Hz", battery="80%", clock="2360/2360"):
    line = (f"[perf] t=02:20:00 s=10.0 scene={scene} day=3 fps={fps} p50=40.1 p95=52.6 p99={p99} worst=141 hitches=1 bound={bound} limit={limit} "
            f"game=91% lock=1% lost=3% render=44% gpu=n/a pace=0% draws=811 ai=0 file=3 shader=0 textures=0.4MB faults=0 cpu_mhz=1700/1700,{clock} "
            f"gpu_state=n/a battery_c=43.5 soc_c=61 thermal=n/a hot={hot} mem_free={free} swap_free=700 rss=901 battery={battery}\n")
    return line * count


class LogReportTests(unittest.TestCase):
    def diagnose(self, text):
        return log_report.report(log_report.Log("homm5.log", text))

    def test_cpu_bound_battle_and_heat(self):
        text = (HEADER + "[scene] t=02:12:00 name=map ui=CAdventureScreen map=\"Maps/SingleMissions/A2S1\" size=136x136x2 day=3 date=1/1/3 players=3 heroes=9 towns=5 prev=loading prev_s=31.2\n"
                + perf("map", 29.9, "limiter") + perf("battle", 17.4, "cpu-game", hot=1, clock="1800/1800")
                + "[hitch] t=02:21:00 ms=640 scene=battle cause=file cpu=60 shader=0 file=500/3.2MB\n" * 6)
        out = self.diagnose(text)
        for part in ("бой         1.0 мин   17.4 FPS", "карта", "136x136x2, день 3, героев 9", "упор: процессор: поток игры 100 %", "горячо с 1-й минуты",
                     "Медленно идёт бой: 17 FPS", "чтение файлов (6 из 6", "gfx_noshadows=1 (0)", "Mali-T830", "снизила частоту"):
            self.assertIn(part, out)

    def test_gpu_limiter_memory_saver(self):
        self.assertIn("port_render_scale", self.diagnose(HEADER + perf("map", 14, "gpu")))
        self.assertIn("держит заданный предел", self.diagnose(HEADER + perf("map", 30, "limiter")))
        out = self.diagnose(HEADER + perf("map", 14, "cpu-starved", free=120, battery="31%,saver"))
        self.assertIn("энергосбережения", out)
        self.assertIn("Памяти почти нет", out)

    def test_kill_and_crash(self):
        out = self.diagnose(HEADER + "[session] [exit] the game process ended 2026-12-24 01:00:00: killed by Android for low memory, status 0\n" + perf("map", 30, "limiter"))
        self.assertIn("killed by Android for low memory", out)
        out = self.diagnose(HEADER + "[void] host signal 11 (Segmentation fault) code 1 at 0x10 on thread 5 \"h5-game\"\n")
        self.assertIn("Игра упала", out)

    def test_old_logs(self):
        h5r = ("[session] Heroes V 0.10-dev (22) started 2026-12-16 05:33:48 on HUAWEI LLD-L31 (HWLLD-H), Android 9 (SDK 28), hi6250, arm64-v8a\n" + "".join(
            f"[h5r] frame {n * 50} (OpenGL ES): 8.8 fps; per frame 113.39 ms wall, 98.16 ms cpu, 2.38 ms machine wait, 1.21 ms present, 71 draws (71 streamed), "
            "63307 primitives; 73.16 ms query wait, 0.00 ms GPU; pool 1173.5 KiB\n[h5r] submit 25: per frame 2.7 replies, 20.04 ms reply wait, 0.46 ms present wait, "
            "42.64 ms worker\n" for n in range(1, 30)) + "[void] VirtualAlloc(1000)\n")
        out = self.diagnose(h5r)
        self.assertIn("вся игра", out)
        self.assertIn("поток игры 100 %", out)
        self.assertIn("подробный журнал", out)
        gl = ("[gl] frame 2890: 61.0 fps; per frame 16.4 ms wall, 8.6 ms cpu, 0.6 ms machine wait, 106 draws, 3.6 ms swap; compact VB 9031.7 KiB/frame\n"
              "[hitch] frame 300: 780.0 ms; open 3/1.0 ms; read 44/600.5 ms/12.0 MiB;\n")
        out = self.diagnose(gl)
        self.assertIn("рывков 1 (худший 780 мс)", out)
        self.assertIn("чтение файлов 1", out)

    def test_lines_of_a_device(self):
        """Lines of the test phone (0.11-dev, Vanilla): slow menu frames say nothing about the battle."""
        out = self.diagnose(DEVICE)
        self.assertIn("Maps/SingleMissions/SL2 (176x176x1, день 1, героев 4)", out)
        self.assertIn("Медленно идёт бой", out)
        self.assertIn("упор: процессор: поток игры", out)
        self.assertIn("Рывки по причинам: ожидание GPU", out)

    def test_zip_folder_and_nothing(self):
        with tempfile.TemporaryDirectory() as folder:
            report = Path(folder) / "report.zip"
            with zipfile.ZipFile(report, "w") as archive:
                archive.writestr("toe/homm5.log", HEADER + perf("battle", 17, "gpu"))
                archive.writestr("device.txt", "model=HUAWEI LLD-L31\n")
            (Path(folder) / "userdata").mkdir()
            (Path(folder) / "userdata/homm5.1.log").write_text(HEADER, encoding="utf-8")
            (Path(folder) / "other.log").write_text("nothing", encoding="utf-8")
            out = io.StringIO()
            with redirect_stdout(out):
                self.assertEqual(log_report.main([str(report), str(Path(folder) / "userdata")]), 0)
                self.assertEqual(log_report.main([str(Path(folder) / "other.log")]), 1)
            self.assertIn("model=HUAWEI LLD-L31", out.getvalue())
            self.assertIn("toe/homm5.log", out.getvalue())
            self.assertIn("homm5.1.log", out.getvalue())


DEVICE = """[session] Heroes V 0.11-dev (23) started 2026-12-24 03:13:54 on HUAWEI LLD-L31 (HWLLD-H), Android 9 (SDK 28), hi6250, arm64-v8a
[scene] t=03:14:00 name=menu ui=CMainMenuScreen prev=start prev_s=2.7
[hitch] t=03:14:01 ms=159 scene=menu cause=gpu cpu=15 shader=0 file=0/0.0MB texture=0/0.0MB ai=0 gpu=144 lock=1 lost_cpu=1 faults=0
[hitch] t=03:14:01 ms=157 scene=menu cause=gpu cpu=18 shader=0 file=16/0.0MB texture=0/0.0MB ai=0 gpu=138 lock=3 lost_cpu=1 faults=0
[hitch] t=03:14:02 ms=149 scene=menu cause=gpu cpu=21 shader=0 file=15/0.0MB texture=0/0.0MB ai=0 gpu=127 lock=2 lost_cpu=0 faults=0
[hitch] t=03:14:03 ms=160 scene=menu cause=gpu cpu=20 shader=0 file=19/0.0MB texture=0/0.0MB ai=0 gpu=137 lock=16 lost_cpu=1 faults=0
[hitch] t=03:14:04 ms=153 scene=menu cause=gpu cpu=20 shader=0 file=11/0.0MB texture=0/0.0MB ai=0 gpu=134 lock=3 lost_cpu=0 faults=0
[hitch] t=03:14:05 ms=153 scene=menu cause=gpu cpu=17 shader=0 file=12/0.0MB texture=0/0.0MB ai=0 gpu=137 lock=2 lost_cpu=1 faults=0
[scene] t=03:13:19 name=map ui=CAdventureScreen map="Maps/SingleMissions/SL2" size=176x176x1 day=1 date=1/1/1 players=4 heroes=4 towns=4 prev=loading prev_s=64.1
[scene] t=03:14:48 name=battle ui=CCombatArenaScreen prev=menu prev_s=48.0
[scene] t=03:14:50 name=battle stacks=3
[perf] t=03:15:08 s=10.0 scene=battle stacks=3 fps=27.0 p50=36.1 p95=43.4 p99=44.4 worst=48 hitches=0 bound=cpu-game limit=60/144/60Hz game=83% lock=13% lost=1% render=22% gpu=n/a present=8% pace=0% draws=149 ai=0 file=1 shader=0 textures=0.0MB faults=0 cpu_mhz=480/1306,1907/1805 gpu_state=n/a battery_c=34.0 soc_c=n/a thermal=n/a hot=1 mem_free=1193 swap_free=1055 rss=553 battery=77%,plugged
[perf] t=03:15:18 s=10.0 scene=battle stacks=17 fps=19.8 p50=41.4 p95=78.0 p99=258.0 worst=268 hitches=6+ bound=cpu-game limit=60/144/60Hz game=82% lock=13% lost=1% render=20% gpu=n/a present=6% pace=0% draws=186 ai=0 file=131 shader=0 textures=1.4MB faults=38 cpu_mhz=755/1306,1805/1805 gpu_state=n/a battery_c=34.0 soc_c=n/a thermal=n/a hot=1 mem_free=1180 swap_free=1056 rss=582 battery=77%,plugged
"""


if __name__ == "__main__":
    unittest.main()
