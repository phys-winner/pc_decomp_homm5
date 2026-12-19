"""The game's side of the launcher base: GameActivity's actual switch dialog, native exit routing
and back key run in Java against a recording Launch, and the order of its Launch calls."""
import re
import json
import subprocess
import unittest

from test_d3d_lifecycle import function
from test_touch_controls import JAVA, ROOT

SOURCE = ROOT / "android/app/src/org/homm5/port"

LAUNCH = r'''
package org.homm5.port.launcher;
import java.util.*;
/* Records what the game asks of the launcher base (org.homm5.port.launcher.Launch). */
public final class Launch {
    public static List<String> ready = new ArrayList<>();
    public static List<String> opened = new ArrayList<>();
    public static boolean readyFails;
    public final List<String> calls = new ArrayList<>();
    public static List<String> ready(Object context) {
        if (readyFails) throw new IllegalStateException("no port.json");
        return new ArrayList<>(ready);
    }
    public static void openLauncher(Object activity, String distribution) { opened.add("open " + distribution); }
    public static void openLauncher(Object activity, String distribution, boolean play) { opened.add("open " + distribution + (play ? " play" : "")); }
    public void exiting(int code, String next) { calls.add("exiting " + code + " " + next); openLauncher(null, next != null ? next : "current", next != null); }
    public void failed(String reason) { calls.add("failed " + reason); }
}
'''

SWITCH = r'''
package org.homm5.port;
import java.io.*;
import java.lang.ref.WeakReference;
import java.util.*;
import org.homm5.port.launcher.Launch;
class Assets {static Set<String> available=new HashSet<>();static boolean runtimeAvailable(Object c,File base,String id){return available.contains(id);}}
class VanillaGameActivity extends GameActivity {}class HofGameActivity extends GameActivity {}
class android {
 static class util {static class Log {static int w(String tag,String text){return 0;}}}
 static class R {static class style {static final int Theme_Material_Dialog_Alert=16974374;}}
 static class app {static class AlertDialog {
 interface Click {void run(AlertDialog d,int which);}interface Dismiss {void run(AlertDialog d);}
 String[] titles;Click item,neutral,positive;Dismiss dismissed;boolean visible;int theme;
 static class Builder {
  AlertDialog d=new AlertDialog();Builder(Object c,int theme){d.theme=theme;}Builder setTitle(String t){return this;}
  Builder setItems(String[] t,Click c){d.titles=t;d.item=c;return this;}
  Builder setNeutralButton(String t,Click c){d.neutral=c;return this;}
  Builder setPositiveButton(String t,Click c){d.positive=c;return this;}
  Builder setNegativeButton(String t,Click c){return this;}AlertDialog create(){return d;}
 }
 void setOnDismissListener(Dismiss d){dismissed=d;}void show(){visible=true;}
 void dismiss(){visible=false;if(dismissed!=null)dismissed.run(this);}
 void select(int i){item.run(this,i);dismiss();}void launcher(){neutral.run(this,0);dismiss();}
}}}
public class GameActivity {
 private static String language;
 private static volatile WeakReference<GameActivity> currentActivity=new WeakReference<>(null);
 private android.app.AlertDialog gameSwitchDialog;
 private volatile boolean switchRequested,exitOnlyRequested;private volatile String pendingSwitch;
 private Launch launch=new Launch();private boolean nativeReady=true,finished,launcherUnderneath=true;
 private String edition="toe";private String gameEdition(){return edition;}
 private static final int T_CURRENT_GAME=1,T_SWITCH_GAME=2,T_OPEN_LAUNCHER=3,T_CANCEL=4,ESC=1;
 private static String text(int n){return Integer.toString(n);}
 private static int requests;private int uiPosts,releases,escapes;
 private static void nativeRequestGameSwitch(){requests++;}
 private static File baseDir(){return new File("HeroesV");}
 private boolean isFinishing(){return false;}private boolean isDestroyed(){return false;}
 private void releaseAll(){releases++;}private void hideSystemUi(){}private void finish(){finished=true;}
 private void finishAffinity(){finished=true;launcherUnderneath=false;}
 private void pulseKey(int code){assert code==ESC;escapes++;}
 private void finishLaunchDimming(String reason){}
 private static class Touch {void requestFocus(){}}private Touch touch=new Touch();
 private void runOnUiThread(Runnable r){uiPosts++;r.run();}
 /* ACTUAL */
 static GameActivity fresh(String id){GameActivity a=new GameActivity();a.edition=id;currentActivity=new WeakReference<>(a);return a;}
 public static void main(String[] args)throws Exception{
  Launch.ready.addAll(Arrays.asList("toe","hof","vanilla"));Assets.available.addAll(Launch.ready);
  GameActivity a=fresh("toe");onSwitchGame();assert a.gameSwitchDialog.titles.length==2&&a.releases==1;
  assert a.gameSwitchDialog.theme==android.R.style.Theme_Material_Dialog_Alert : "a coherent dark dialog";
  assert a.gameSwitchDialog.titles[0].equals(Games.title("hof")) : "only other editions are offered";
  a.gameSwitchDialog.dismiss();assert a.launcherUnderneath&&!a.finished;assert requests==0&&!a.switchRequested&&Launch.opened.isEmpty() : "cancel changes nothing";
  a.switchToGame("toe");assert requests==0&&!a.switchRequested : "the current edition is no switch";
  onSwitchGame();Assets.available.remove("hof");a.gameSwitchDialog.select(0);assert requests==0 : "its engine left the build meanwhile";
  Assets.available.add("hof");
  Launch.ready.remove("hof");assert a.readyGames().equals(Arrays.asList("toe","vanilla")) : "only editions with their files";
  Launch.ready.add(1,"hof");
  Launch.readyFails=true;assert a.readyGames().isEmpty();Launch.readyFails=false;
  onSwitchGame();a.gameSwitchDialog.select(0);
  assert requests==1&&a.switchRequested&&"hof".equals(a.pendingSwitch)&&Launch.opened.isEmpty() : "the engine saves and exits first";
  int posts=a.uiPosts;onSwitchGame();assert a.gameSwitchDialog==null : "no second dialog while the switch runs";
  onGameExit();assert a.uiPosts==posts+1 : "the exit callback itself is synchronous";
  assert a.launch.calls.equals(Arrays.asList("exiting 0 hof"))&&Launch.opened.equals(Arrays.asList("open hof play")) : Launch.opened;
  Launch.opened.clear();a=fresh("vanilla");onSwitchGame();a.gameSwitchDialog.launcher();assert requests==2&&a.switchRequested&&a.pendingSwitch==null;
  onGameExit();assert a.launch.calls.equals(Arrays.asList("exiting 0 null"))&&Launch.opened.equals(Arrays.asList("open current")) : Launch.opened;
  Launch.opened.clear();a=fresh("hof");onGameExit();assert a.launch.calls.equals(Arrays.asList("exiting 0 null")) : "the options' Launcher item";
  Launch.opened.clear();a=fresh("hof");a.launch=null;a.switchRequested=true;a.pendingSwitch="toe";onGameExit();
  assert Launch.opened.equals(Arrays.asList("open toe play")) : "without the launcher's record the switch still opens it";
  Launch.opened.clear();a=fresh("toe");a.back();assert a.escapes==1&&a.releases==1&&!a.finished : "back is the game's Escape";
  a.nativeReady=false;a.back();assert a.finished&&Launch.opened.equals(Arrays.asList("open toe")) : "before the engine runs back leads to the launcher";
  Launch.opened.clear();a=fresh("vanilla");a.refuse("files missing");
  assert a.launch.calls.equals(Arrays.asList("failed files missing"))&&a.finished&&Launch.opened.equals(Arrays.asList("open vanilla"));
  language=null;assert russianWords()&&cheatText("English","Russian").equals("Russian");
  language="en";assert !russianWords()&&cheatText("English","Russian").equals("English");
  language="ru";assert russianWords();
  Launch.ready.clear();Launch.ready.add("toe");a=fresh("toe");onSwitchGame();
  assert a.gameSwitchDialog.titles.length==0 : "a single installed edition still offers Launcher, Exit and Cancel";
  a.gameSwitchDialog.dismiss();Launch.ready.addAll(Arrays.asList("hof","vanilla"));
  for(String id:Games.IDS) {
   Launch.opened.clear();a=fresh(id);int before=requests;onSwitchGame();
   a.gameSwitchDialog.positive.run(a.gameSwitchDialog,0);a.gameSwitchDialog.dismiss();
   assert requests==before+1&&a.switchRequested&&a.exitOnlyRequested;
   a.exitGame();assert requests==before+1 : "exit queues only once";
   int pendingPosts=a.uiPosts;
   onGameExit();assert Launch.opened.isEmpty()&&a.launch.calls.isEmpty();
   assert a.finished&&!a.launcherUnderneath&&a.uiPosts==pendingPosts : "plain Exit finishes the shared stack before native exit";
  }
  System.out.println("PASS game flow: switch list from the launcher's ready editions and this build, cancel/current/no-runtime, deferred switch through Launch.exiting, launcher item, back, refusal, hint language");
 }
}
'''


class LauncherGameFlowTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.activity = (SOURCE / "GameActivity.java").read_text(encoding="utf-8")

    def test_actual_switch_exit_and_back_routing(self):
        methods = "\n".join(function(self.activity, signature) for signature in (
            "    private static void onGameExit()", "    private static void onSwitchGame()",
            "    private java.util.List<String> readyGames()", "    private void showGameSwitch()",
            "    private void switchToGame(String edition)", "    private void exitGame()", "    private void back()", "    private void toLauncher()",
            "    private void refuse(String reason)", "    static boolean russianWords()", "    private static String cheatText("))
        out = ROOT / "build/tests/launcher-game-flow"
        (out / "src/org/homm5/port/launcher").mkdir(parents=True, exist_ok=True)
        (out / "src/org/homm5/port/launcher/Launch.java").write_text(LAUNCH, encoding="utf-8")
        (out / "src/org/homm5/port/GameActivity.java").write_text(SWITCH.replace("/* ACTUAL */", methods), encoding="utf-8")
        subprocess.run([str(JAVA / "javac.exe"), "--release", "8", "-encoding", "UTF-8", "-d", str(out / "classes"),
                        str(SOURCE / "Games.java"), str(out / "src/org/homm5/port/launcher/Launch.java"),
                        str(out / "src/org/homm5/port/GameActivity.java")], check=True)
        result = subprocess.run([str(JAVA / "java.exe"), "-ea", "-cp", str(out / "classes"), "org.homm5.port.GameActivity"],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("PASS game flow", result.stdout)

    def test_launch_is_attached_first_and_told_how_the_start_went(self):
        create = function(self.activity, "    @Override protected void onCreate(Bundle state)")
        worker = function(self.activity, "    private void startLibrary(boolean allowUnsupported)")
        body = re.sub(r"/\*.*?\*/", "", create[create.index("super.onCreate(state);") + len("super.onCreate(state);"):], flags=re.S)
        first = next(line.strip() for line in body.splitlines() if line.strip())
        self.assertEqual(first, "launch = attachLauncher();")       # before the native library and its thread
        self.assertLess(create.index("attachLauncher()"), create.index("startLibrary(false);"))
        self.assertLess(worker.index("Assets.verifyOriginals("), worker.index("NativeLibrary.load("))
        self.assertIn("getOnBackInvokedDispatcher().registerOnBackInvokedCallback(", create)   # target SDK 36+
        self.assertIn("launch.failed(reason)", worker)               # the engine could not be loaded
        self.assertIn("Launch.attach(this)", function(self.activity, "    private Launch attachLauncher()"))
        start = function(self.activity, "    private void startGame()")
        for refusal in ("refuse(String.format(", "refuse(text(T_RUNTIME_MISSING))"):
            self.assertLess(start.index(refusal), start.index("launch.starting()"))
        self.assertLess(start.index("launch.starting()"), start.index('SessionLog.begin(this, data)'))
        self.assertLess(start.index("launch.starting()"), start.index("nativeStart(gameDir"))
        self.assertIn("File gameDir = gameFolder();", start)
        self.assertIn("Games.installed(gameDir, gameEdition())", start)
        self.assertIn('if ("toe".equals(gameEdition())) nativeNewCreatureFramework(optionOn("new_creature_framework"));', start)
        self.assertIn('        nativeLanPeers(option("lan_peers"));', start)     # every engine exports it
        self.assertIn('        nativeRefreshRates(displayRefreshRates());', start)
        self.assertIn("        SessionLog.begin(this, data);", start)    # every edition, its own userdata folder
        self.assertNotIn('"toe".equals(gameEdition())) SessionLog', start)
        self.assertIn("Assets.overlay(this, skipIntro(), gameEdition())", start)
        folder = function(self.activity, "    private File gameFolder()")
        self.assertIn("launch.folder(PART_GAME)", folder)
        self.assertIn("getStringExtra(EXTRA_GAME)", folder)        # tools keep their own folder
        ready = self.activity[self.activity.index("            if (ready) {"):self.activity.index("                View done = loading;")]
        self.assertIn("launch.firstFrame(game);", ready)          # where the old start marker was written
        exit_ = function(self.activity, "    private static void onGameExit()")
        self.assertIn("activity.launch.exiting(0, next);", exit_)   # the engine's own exit() follows
        self.assertNotIn("killProcess", self.activity)
        renew = function(self.activity, "    @Override protected void onNewIntent(Intent intent)")
        self.assertIn("launch.firstFrame(null);", renew)
        destroy = function(self.activity, "    @Override protected void onDestroy()")
        self.assertIn("unregisterOnBackInvokedCallback(", destroy)
        for old in ("Launcher.", "RendererPolicy", "Renderers.", "markStarted", "startupMarker"):
            self.assertNotIn(old, re.sub(r"/\*.*?\*/", "", self.activity, flags=re.S))

    def test_every_edition_renders_with_the_launchers_choice(self):
        # 2026-11-14: the launcher's renderer for every edition; DXVK needs Android 11 and the APK's
        # bridge, and anything else (or a DXVK start that fails in d3d9_dxvk.c) renders with OpenGL ES.
        # 2026-11-15: the runtime travels packed; the library thread installs it for a DXVK start
        # (DxvkRuntime) and a start without it renders with OpenGL ES.
        choose = function(self.activity, "    private void chooseRenderer(File runtime, File shaders)")
        self.assertIn('launch.renderer()', choose)
        self.assertNotIn('edition', choose.lower())                     # the same rule for all three editions
        # 2026-11-24: the APK packs no DXVK (a Direct3D shader bytecode compiler): its runtime is never installed.
        install = function(self.activity, "    private File dxvkRuntime()")
        self.assertNotIn('install(', install)
        self.assertIn('return null;', install)
        self.assertFalse((ROOT / "android/app/src/org/homm5/port/DxvkRuntime.java").exists())
        # The Mesa drivers of the native Vulkan renderer: the chosen set, or only the loader with the player's own
        # driver; a set that cannot be installed leaves the mode's error to the renderer (no system driver instead).
        drivers = function(self.activity, "    private File vulkanDriverSet()")
        self.assertIn('VulkanDrivers.kind(chosen)', drivers)
        self.assertIn('"PORT_TURNIP_DRIVER" : "PORT_PANVK_DRIVER"', drivers)
        self.assertIn('return VulkanDrivers.install(this, chosen, own != null && !own.isEmpty());', drivers)
        self.assertNotIn('edition', drivers.lower())
        self.assertIn('nativeVulkanDriver(VulkanDrivers.kind(launch != null ? launch.renderer() : null),', self.activity)
        # 2026-11-24 (owner's renderer failure policy): no OpenGL ES with a toast after a failed Vulkan start; the
        # native renderer records the failure and ends the start (h5r_journal.c), the launcher offers the next row.
        self.assertNotIn('rendererFallbackNotice', self.activity)
        device = (ROOT / "android/render/h5r_device.c").read_text(encoding="utf-8").replace("\r\n", "\n")
        start = device[device.index("static int backend_start(void)"):device.index("void h5r_finish(void)")]
        self.assertNotIn("selected = H5R_BACKEND_GLES;\n            continue;", start)
        self.assertIn("h5r_renderer_failed(0, h5r_start_error_text());", start)
        journal = (ROOT / "android/render/h5r_journal.c").read_text(encoding="utf-8")
        self.assertIn('#include "replacements/renderer_failure.h"', journal)
        self.assertIn("port_renderer_failure_init();", journal)
        self.assertIn("port_renderer_failed(reason, device_lost)", journal)
        self.assertIn("void_android_return_to_launcher();", journal)
        vulkan = (ROOT / "android/render/h5r_vulkan.c").read_text(encoding="utf-8")
        self.assertIn("if (r == VK_ERROR_DEVICE_LOST) device_lost(what);", vulkan)
        self.assertIn('if (r == VK_ERROR_DEVICE_LOST) device_lost("vkAcquireNextImageKHR");', vulkan)
        self.assertIn("if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) h5r_renderer_presented();", vulkan)
        gles = (ROOT / "android/render/h5r_gles.c").read_text(encoding="utf-8")
        self.assertIn('h5r_renderer_failed(1, "eglSwapBuffers: EGL_CONTEXT_LOST")', gles)
        # 2026-11-21: Tribes of the East renders only with its native renderers (android/render): the launcher's
        # "vulkan" mode, else OpenGL ES (a DXVK mode an older launcher saved too). 2026-11-22: Heroes V 1.6 and
        # Hammers of Fate 2.1 as well (TECHDEBT-LEGACY T20/T22), each with the shader library of its own exe.
        wanted = function(self.activity, "    private int nativeWanted(String chosen)")
        self.assertNotIn('gameEdition', wanted)
        self.assertIn('return "vulkan".equals(chosen) || VulkanDrivers.kind(chosen) != 0 ? NATIVE_VULKAN : NATIVE_GLES;', wanted)
        self.assertNotIn('optionOn', wanted)
        self.assertIn('Assets.shaders(this, gameEdition())', function(self.activity, "    private File nativeShaders()"))
        self.assertIn('nativeRenderer(nativeBackend, shaderLibrary != null ? shaderLibrary.getAbsolutePath() : null,',
                      self.activity)
        # Every APK engine compiles the DXVK side; -DHOMM5_NO_DXVK alone keeps the GLES stubs.
        bridge = (ROOT / "android/host/d3d9_dxvk.c").read_text(encoding="utf-8")
        guard = "#if defined(VOID_ANDROID_APP) && defined(HOMM5_DXVK)"
        self.assertEqual(bridge.count(guard), 1)
        head = re.sub(r"/\*.*?\*/", "", bridge[:bridge.index(guard)], flags=re.S)
        self.assertIn("#if !defined(HOMM5_DXVK) && !defined(HOMM5_NO_DXVK)\n#define HOMM5_DXVK 1\n#endif", head)
        self.assertNotIn('"-DHOMM5_NO_DXVK"', (ROOT / "tools/build_android.py").read_text())
        spec = json.loads((ROOT / "android/port.json").read_text(encoding="utf-8"))
        self.assertEqual([m['id'] for m in spec['renderers']['modes']], ['gles', 'vulkan', 'vulkan-turnip', 'vulkan-panvk'])
        self.assertEqual(spec['renderers']['default'], 'gles')
        every = ('gles', 'vulkan', 'vulkan-turnip', 'vulkan-panvk')
        self.assertEqual({d['id']: tuple(d['renderers']) for d in spec['distributions']},
                         {'toe': every, 'hof': every, 'vanilla': every})


if __name__ == "__main__":
    unittest.main()
