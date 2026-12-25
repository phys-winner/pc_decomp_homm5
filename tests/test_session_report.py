"""The report ZIP of the launcher's "Send report": nothing of the player leaves the device, the diagnosis stays.

The real ReportCleaner and SessionReport run on made-up user data: logs with names (Latin and Cyrillic, with
spaces, in paths, events and the game's own code page), addresses, mails, serial numbers and packet bytes."""
import re
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from build_game_apk import JAVA_HOME  # noqa: E402

NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)
SOURCES = [ROOT / "android/app/src/org/homm5/port" / name for name in ("ReportCleaner.java", "SessionReport.java")]
HARNESS = r'''
package org.homm5.port;
import java.io.File;
import java.util.*;
public class Harness {
    public static void main(String[] a) throws Exception {
        ReportCleaner cleaner = new ReportCleaner();
        cleaner.folder("/storage/emulated/0/Download/Мои игры Коли/Heroes 5", "<game-toe>");
        cleaner.name("Телефон Коли");
        Map<String, File> userdata = new LinkedHashMap<>();
        for (String id : new String[] {"vanilla", "hof", "toe"}) userdata.put(id, new File(a[1], "userdata-" + id));
        SessionReport.write(new File(a[0]), userdata, "app=test\nname of nothing\nmodel=HONOR LLD-L31 (HWLLD-H)\n", cleaner);
    }
}
'''
SECRETS = ["Коля", "Коли", "Петров", "Anna", "Smith", "Zed", "Kolya", "GAMER-PC", "Соперник", "Старый", "192.0.2.17", "198.51.100.7",
           "203.0.113.44", "2001:db8", "fe80", "a4:c3", "example.org", "почта", "QWERT55501234567", "7abcdefghijklmno", "R58M123ABCD",
           "abc12345", "490154203237518", "Мои игры", "Семейное", "1A2B-3C4D", "0123abcd4567ef89", "Homyak", "4B 00 6F", "секрет"]
KEPT = [
    '[perf] t=23:15:07 s=10.0 scene=map day=12 fps=24.9 p50=40.1 p95=52.6 p99=88.0 worst=141 hitches=1 bound=cpu-game limit=30/30/60Hz game=91% '
    'lock=1% lost=3% render=44% gpu=n/a pace=0% draws=811 ai=0 file=3 shader=0 textures=0.4MB faults=0 cpu_mhz=1700/1700,2360/2360 gpu_state=n/a '
    'battery_c=36.0 soc_c=61 thermal=n/a hot=0 mem_free=812 swap_free=700 rss=901 battery=80%,plugged',
    '[scene] t=23:15:07 name=map ui=CAdventureScreen map="Maps/SingleMissions/A2S1" size=136x136x2 day=12 date=1/2/5 players=3 heroes=9 towns=5 prev=loading prev_s=31.2',
    '[session] t=23:14:01 setting gfx_lag: 0 -> 2',
    '[session] t=23:14:01 changed gfx_resolution=1944x972(default:1024x768) port_fps_choice=30(default:60)',
    '[h5r-gl] ARM / Mali-T830 / OpenGL ES 3.2 v1.r18p0-01rel0.8a1c2f',
    '[void] fatal signal 11 at 0x00000000DEADBEEF in sub_00AF4450+0x18 (libhomm5.so, build 5d41402abc4b2a76b9719d911017c592)',
    '[hitch] t=23:15:09 ms=141 scene=map cause=file cpu=60 shader=0 file=77/3.2MB',
    '[void] CreateFile(data\\Maps\\SingleMissions\\A2S1\\map.xdb) -> data/data.pak handle 0000031C',
    '[lan] host 0.0.0.0 any, 127.0.0.1 own',
]
LOG = KEPT + [
    "[void] Heroes V ARM64 static host: game=/storage/emulated/0/Download/Мои игры Коли/Heroes 5 data=/sdcard/HeroesV/userdata images=/data/user/0/org.homm5.port/files/lifted",
    "[void] CreateFile(Profiles\\Коля Петров\\Saves\\save_3.sav) -> /sdcard/HeroesV/userdata/Documents/My Games/Heroes/Profiles/Коля Петров/Saves/save_3.sav handle 00000320",
    "[void] FindFirstFile(Profiles\\Anna O'Smith\\Saves\\*.sav): 4 matches",
    "[void] CreateDirectory(C:\\Users\\Kolya P\\Documents\\My Games) = 1",
    "[event] player=Anna Smith color=2 turn=5",
    "[event] Коля Петров захватил шахту, соперник: Соперник",
    "[chat] login: \"Соперник Старый\" joined",
    "[network] WinSock up: GAMER-PC, 1 address(es), first 192.0.2.17",
    "[network] bind 5 to 192.0.2.17:8888",
    "[network] sendto 5 -> 198.51.100.7:8889 120 bytes (#1)",
    "[network]   0000 4B 00 6F 00 6C 00 79 00 61 00",
    "[network] peer at 203.0.113.44.",
    "[network] peer 2001:db8::12:5 and fe80::a4c3:1%wlan0 mac a4:c3:f0:11:22:33",
    "[debug] mail to kolya@example.org, copy почта@пример.рф done",
    "[usb] serial=QWERT55501234567 state=device",
    "[usb] QWERT55501234567 device, 7abcdefghijklmno device, R58M123ABCD device",
    "imei: 490154203237518",
    "[launcher] picked /storage/1A2B-3C4D/Семейное фото/Heroes V/data/data.pak",
    "[launcher] copy /storage/emulated/0/Семейное/Heroes -> /sdcard/HeroesV/game",
    "[void] SetWindowTextW: секрет Коли",
    "[void] MessageBox(\"Heroes\", \"GAMER-PC left the game\", 00000010) from 00401000",
    "[device] Телефон Коли connected, android_id=0123abcd4567ef89",
    "[lan] cd_key = abc12345",
    "[void] CreateFile(Profiles\\Map\\user_a2.cfg) -> missing",
    "[void] CreateFile(Profiles\\Homyak) failed: not listed",
]
CONFIG = "setvar gfx_lag = 2\nsetvar lan_last_login = Коля Петров\nsetvar profile_name = Zed\nsetvar combat_turn_speed = 0\nsetvar net_game_port = 8888\n"


class SessionReportTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix="session report ")
        cls.folder = Path(cls.temporary.name)
        (cls.folder / "Harness.java").write_text(HARNESS, encoding="utf-8")
        done = subprocess.run([str(JAVA_HOME / "bin/javac.exe"), "--release", "8", "-Xlint:-options", "-encoding", "UTF-8", "-d",
                               str(cls.folder / "classes"), *map(str, SOURCES), str(cls.folder / "Harness.java")],
                              capture_output=True, text=True, creationflags=NO_WINDOW)
        if done.returncode:
            raise AssertionError(done.stdout + done.stderr)
        for edition in ("vanilla", "hof", "toe"):
            data = cls.folder / f"userdata-{edition}"
            profiles = data / "Documents/My Games/Heroes of Might and Magic V — Tribes of the East/Profiles"
            for name in ("Коля Петров", "Anna O'Smith", "Zed", "Map"):
                (profiles / name / "Saves").mkdir(parents=True)
                (profiles / name / "Saves/save_0.sav").write_bytes(b"SAVE of " + name.encode())
                (profiles / name / "user_a2.cfg").write_text(CONFIG, encoding="utf-8")
            (profiles / "global_a2.cfg").write_text(CONFIG, encoding="utf-8")
            text = "\r\n".join(LOG) + "\r\n"
            (data / "homm5.log").write_bytes(text.encode() + "[guest-debug] Коля Петров вошёл\n".encode("windows-1251"))
            (data / "homm5.1.log").write_text("[old] Старый here\nplayer: Старый\n" + text, encoding="utf-8")
            filler = "[perf] t=01:02:03 filler\n" * 80000
            (data / "homm5.2.log").write_text(KEPT[2] + "\nplayer=Homyak\n" + filler + "Homyak at the end\n" + KEPT[3] + "\n", encoding="utf-8")
        cls.zip = cls.folder / "report.zip"
        done = subprocess.run([str(JAVA_HOME / "bin/java.exe"), "-Dfile.encoding=UTF-8", "-cp", str(cls.folder / "classes"),
                               "org.homm5.port.Harness", str(cls.zip), str(cls.folder)],
                              capture_output=True, text=True, creationflags=NO_WINDOW)
        if done.returncode:
            raise AssertionError(done.stdout + done.stderr)
        with zipfile.ZipFile(cls.zip) as archive:
            cls.entries = {name: archive.read(name).decode("utf-8") for name in archive.namelist()}

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def test_only_logs_settings_and_device(self):
        expected = {"device.txt"} | {f"{e}/{n}" for e in ("vanilla", "hof", "toe")
                                     for n in ("homm5.log", "homm5.1.log", "homm5.2.log", "user_a2.cfg", "global_a2.cfg")}
        self.assertEqual(set(self.entries), expected)
        self.assertNotIn("SAVE", "".join(self.entries.values()))

    def test_no_personal_data(self):
        everything = "\n".join(list(self.entries) + list(self.entries.values()))
        for secret in SECRETS:
            found = re.search(r".*" + re.escape(secret) + r".*", everything, re.IGNORECASE)
            self.assertIsNone(found, f"{secret!r} stayed: {found and found.group(0)[:200]}")
        self.assertNotRegex(everything, r"Profiles[\\/]+Map")

    def test_diagnosis_stays(self):
        lines = self.entries["toe/homm5.log"].splitlines()
        for line in KEPT:
            self.assertIn(line, lines)
        self.assertIn("[void] CreateFile(Profiles\\<name>\\Saves\\save_3.sav) -> /sdcard/HeroesV/userdata/Documents/My Games/Heroes/Profiles/"
                      "<name>/Saves/save_3.sav handle 00000320", lines)
        self.assertIn("[void] Heroes V ARM64 static host: game=<game-toe> data=/sdcard/HeroesV/userdata images=/data/user/0/org.homm5.port/files/lifted", lines)
        self.assertIn("[network] sendto 5 -> <address>:8889 120 bytes (#1)", lines)
        self.assertIn("[launcher] picked /storage/<card>/<folder>/data/data.pak", lines)
        config = self.entries["toe/user_a2.cfg"]
        for line in ("setvar gfx_lag = 2", "setvar combat_turn_speed = 0", "setvar net_game_port = 8888"):
            self.assertIn(line, config)

    def test_button_speaks_every_launcher_language(self):
        button = (ROOT / "android/app/src/org/homm5/port/launcher/ReportButton.java").read_text(encoding="utf-8")
        for name in ("BUTTON", "HINT", "FAILED"):
            texts = re.findall(r'"([^"]+)"', re.search(r"String\[\] " + name + r" = \{(.*?)\};", button, re.S)[1])
            self.assertEqual(len(set(texts)), 8, name)

    def test_provider_is_private(self):
        manifest = (ROOT / "android/app/AndroidManifest.xml").read_text(encoding="utf-8")
        provider = re.search(r'<provider android:name="\.ReportProvider".*?/>', manifest, re.S)[0]
        self.assertIn('android:exported="false"', provider)
        self.assertIn('android:grantUriPermissions="true"', provider)

    def test_long_log_keeps_both_ends(self):
        text = self.entries["toe/homm5.2.log"]
        self.assertTrue(text.startswith(KEPT[2]))
        self.assertTrue(text.rstrip().endswith(KEPT[3]))
        self.assertIn("KiB left out", text)
        self.assertLess(len(text), 2 << 20)


if __name__ == "__main__":
    unittest.main()
