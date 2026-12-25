"""Desktop execution of F4 hints, integrated probe policy, and the deferred game-mode patch."""
from pathlib import Path
import importlib.util
import re
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET
from test_launcher_base import ROOT, APP, LAUNCHER, JAVA, ANDROID, javac, java, prepare
from test_d3d_lifecycle import function

OUT = ROOT / 'build/relay-gen63/fix11'


class LauncherDiagnosticsTest(unittest.TestCase):
    def test_integrated_full_java_compile_and_deferred_game_mode_patch(self):
        with tempfile.TemporaryDirectory() as work:
            work = Path(work)
            prepared = prepare(work / 'integrated')
            javac(work / 'classes', sorted((ROOT / 'android/app/src').rglob('*.java')) + list(map(Path, prepared['sources'])))
            # Keep coverage of the deferred generator patch in isolation; never apply it to the base.
            for patch_name in ('launcher-game-mode.patch',):
                patch = OUT / patch_name
                for relative in re.findall(r'^--- a/(.+)$', patch.read_text(encoding='utf-8'), re.M):
                    dest = work / relative
                    dest.parent.mkdir(parents=True, exist_ok=True)
                    dest.write_bytes((LAUNCHER / relative).read_bytes())
                result = subprocess.run(['git', 'apply', '--unsafe-paths', '--ignore-space-change', str(patch)],
                                        cwd=work, capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stderr)
                for relative in re.findall(r'^--- a/(.+)$', patch.read_text(encoding='utf-8'), re.M):
                    self.assertEqual((work / relative).read_text(encoding='utf-8'),
                                     (OUT / 'launcher' / relative).read_text(encoding='utf-8'))
            spec = importlib.util.spec_from_file_location('fix11_launcher', work / 'tools/launcher.py')
            module = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(module)
            module.SOURCES = LAUNCHER / 'android/src/port/launcher'
            prepared = module.prepare(ROOT / 'android/port.json', ROOT / 'android/app/AndroidManifest.xml', work / 'prepared')
            # Generic base injection also works when a port has neither declaration.
            manifest = (ROOT / 'android/app/AndroidManifest.xml').read_text(encoding='utf-8')
            manifest = manifest.replace('android:appCategory="game"', '')
            manifest = re.sub(r'\s*<meta-data android:name="android.game_mode_config"[^>]*/>', '', manifest)
            expanded = module.expand_manifest(manifest, __import__('json').loads((ROOT / 'android/port.json').read_text(encoding='utf-8')), prepared['package'])
            app = ET.fromstring(expanded).find('application')
            self.assertEqual(app.get(ANDROID + 'appCategory'), 'game')
            self.assertEqual(len([m for m in app.findall('meta-data') if m.get(ANDROID + 'name') == 'android.game_mode_config']), 1)
            generic_manifest = work / 'generic-manifest.xml'
            generic_manifest.write_text(manifest, encoding='utf-8')
            generic = module.prepare(ROOT / 'android/port.json', generic_manifest, work / 'generic')
            policy = ET.parse(Path(generic['res']) / 'xml/game_mode_config.xml').getroot()
            self.assertIsNone(prepared['res'])
            self.assertEqual(policy.get(ANDROID + 'allowGameDownscaling'), 'false')
            self.assertEqual(policy.get(ANDROID + 'allowGameFpsOverride'), 'false')

    def test_firmware_hints_api_guards_modes_dedup_and_optional_service(self):
        with tempfile.TemporaryDirectory() as work:
            work = Path(work)
            texts = {
                'android/os/Build.java': 'package android.os; public class Build {public static class VERSION {public static int SDK_INT=26;}}',
                'android/util/Log.java': 'package android.util; public class Log {public static int w(String a,String b){return 0;}}',
                'android/app/Activity.java': '''package android.app; public class Activity {
                    public GameManager manager=new GameManager(); public int lookups;
                    public <T> T getSystemService(Class<T> cls){lookups++;return cls.cast(manager);}}''',
                'android/app/GameManager.java': '''package android.app; public class GameManager {
                    public int calls; public boolean fail; public GameState state;
                    public void setGameState(GameState s){calls++;if(fail)throw new IllegalStateException();state=s;}}''',
                'android/app/GameState.java': '''package android.app; public class GameState {
                    public static final int MODE_CONTENT=11,MODE_GAMEPLAY_INTERRUPTIBLE=12,MODE_GAMEPLAY_UNINTERRUPTIBLE=13;
                    public final boolean loading; public final int mode;
                    public GameState(boolean a,int b){loading=a;mode=b;}}''',
                'org/homm5/port/Check.java': '''package org.homm5.port;
                    import android.app.*; import android.os.Build;
                    public class Check {public static void main(String[] args){
                    Activity a=new Activity();FirmwareGameState s=new FirmwareGameState();
                    s.update(a,true,2);assert a.lookups==0;
                    Build.VERSION.SDK_INT=32;s.update(a,true,2);assert a.lookups==0;
                    Build.VERSION.SDK_INT=33;s.update(a,true,2);assert a.manager.calls==1&&a.manager.state.loading;
                    assert a.manager.state.mode==GameState.MODE_GAMEPLAY_INTERRUPTIBLE;
                    s.update(a,true,2);assert a.manager.calls==1;
                    s.update(a,false,1);assert a.manager.calls==2&&!a.manager.state.loading;
                    assert a.manager.state.mode==GameState.MODE_CONTENT;
                    s.update(a,false,3);assert a.manager.state.mode==GameState.MODE_GAMEPLAY_UNINTERRUPTIBLE;
                    a.manager.fail=true;s.update(a,true,2);int n=a.manager.calls;s.update(a,true,2);assert a.manager.calls==n;
                    a.manager=null;s.update(a,false,2);a.manager=new GameManager();s.update(a,false,2);assert a.manager.calls==1;
                    System.out.println("PASS API guards, modes, loading, dedup, throwing and absent services");}}''',
            }
            sources = [APP / 'FirmwareGameState.java']
            for relative, text in texts.items():
                path = work / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text, encoding='utf-8')
                sources.append(path)
            javac(work / 'classes', sources)
            self.assertIn('PASS', java(work / 'classes', 'org.homm5.port.Check'))

    def test_effective_renderer_falls_back_without_changing_manual_policy(self):
        source = (LAUNCHER / 'android/src/port/launcher/Renderers.java').read_text(encoding='utf-8')
        methods = function(source, 'static String effective(') + function(source, 'static Status status(')
        harness = r'''import java.util.*;
public class Choice {
 static class Mode {String id;Mode(String s){id=s;}}
 static class Status {Mode mode;boolean available,verified;
 Status(String s,boolean a,boolean v){mode=new Mode(s);available=a;verified=v;}}
 /*METHODS*/
 public static void main(String[] args) {
 for(String edition:Arrays.asList("toe","vanilla","hof")){
 Status safe=new Status("gles",true,true),vk=new Status("vulkan",false,false);
 List<Status> list=Arrays.asList(safe,vk);
 String saved="vulkan";
 assert effective("gles",list,saved,true).equals("gles");assert saved.equals("vulkan");
 vk.available=true;assert effective("gles",list,saved,true).equals("vulkan");
 assert effective("gles",list,saved,false).equals("gles");
 vk.verified=true;assert effective("gles",list,saved,true).equals("vulkan");
 }
 System.out.println("PASS safe effective fallback, retained manual choice and explicit unverified override");
 }}'''.replace('/*METHODS*/', methods)
        with tempfile.TemporaryDirectory() as work:
            work = Path(work)
            path = work / 'Choice.java'
            path.write_text(harness, encoding='utf-8')
            javac(work / 'classes', [path])
            self.assertIn('PASS', java(work / 'classes', 'Choice'))

    def test_timeout_preserves_partial_suppresses_retry_and_kills_only_probe(self):
        source = (LAUNCHER / 'android/src/port/launcher/Probe.java').read_text(encoding='utf-8')
        methods = '\n'.join(function(source, marker) for marker in (
            'private static Map<String, String> timeout(', 'static Map<String, String> parse(',
            'static boolean timedOut(', 'private static void killHungProbe(', 'private void watchdog(',
            'static void forget(', 'static void start(', 'static boolean running(',
            'private static boolean reported(', 'static Map<String, String> report(',
            'private static long age(', 'static String startFailure(', 'private static String line('))
        # Compile and execute production methods with filesystem, clock and process spies.
        harness = r'''import java.io.*;import java.nio.file.*;import java.util.*;
class android {
 static class os {static class SystemClock {static void sleep(long t){Probe.slept=t;}}
 static class Process {static int myPid(){return 10;}static int myUid(){return 5;}static void killProcess(int p){Probe.killed.add(p);}}}
 static class util {static class Log {static int w(String a,String b){return 0;}static int w(String a,String b,Exception e){return 0;}}}
 static class content {static class ComponentName {ComponentName(Context c,Class<?> k){}}
 static class pm {static class ServiceInfo {String processName="app:probe";}}}
 static class app {static class ActivityManager {static class RunningAppProcessInfo {int uid,pid;String processName;
 RunningAppProcessInfo(int u,int p,String n){uid=u;pid=p;processName=n;}}
 List<RunningAppProcessInfo> getRunningAppProcesses(){return Arrays.asList(
 new RunningAppProcessInfo(5,10,"app:launcher"),new RunningAppProcessInfo(5,11,"app:probe"),
 new RunningAppProcessInfo(6,12,"app:probe"),new RunningAppProcessInfo(5,13,"app:vanilla"));}}}
}
class Context {static final String ACTIVITY_SERVICE="activity";int stopped,starts;
 Context getPackageManager(){return this;}android.content.pm.ServiceInfo getServiceInfo(android.content.ComponentName c,int f){return new android.content.pm.ServiceInfo();}
 Object getSystemService(String n){return new android.app.ActivityManager();}void stopService(Intent i){stopped++;}
 void startService(Intent i){starts++;}}
class Intent {Intent(Context c,Class<?> k){}}
class Spec {static class Mode {String driver;Mode(String d){driver=d;}String driverKey(){return driver;}}}
class State {static File folder(Object c){return Probe.dir;}}
public class Probe extends Context {
 static final String REPORT="probe.txt",PARTIAL="probe.part",STAGE="probe.stage";static final long TIMEOUT_MS=15000;
 static File dir;static List<Integer> killed=new ArrayList<>();static long slept;boolean finished;
 static boolean needed(Spec s){return true;}static boolean carried(Context c){return true;}
 static String key(Object c){return "build|driver";}
 static String read(File f){try{return new String(Files.readAllBytes(f.toPath()),"UTF-8");}catch(Exception e){return null;}}
 static void write(File f,String s){try{Files.write(f.toPath(),s.getBytes("UTF-8"));}catch(Exception e){throw new AssertionError(e);}}
 /*METHODS*/
 public static void main(String[] args)throws Exception {
 dir=new File(args[0]);dir.mkdirs();String key=key(null);
 for(String driver:Arrays.asList("stock","turnip","panvk","start")){
 write(new File(dir,STAGE),key+"\n"+driver+"\n");
 write(new File(dir,PARTIAL),key+"\n"+(driver.equals("stock")||driver.equals("start")?"":"stock.status=ok\n"));
 Map<String,String> r=timeout(dir,key);String fail=driver.equals("start")?"stock":driver;
 assert "crash".equals(r.get(fail+".status"));assert timedOut(r,new Spec.Mode(fail));
 assert read(new File(dir,REPORT)).startsWith(key+"\n");assert !new File(dir,STAGE).exists();
 if(!fail.equals("stock"))assert "ok".equals(r.get("stock.status"));
 }
 Context c=new Context();killHungProbe(c);assert killed.equals(Arrays.asList(11));assert c.stopped==1;
 killed.clear();Probe p=new Probe();p.finished=true;p.watchdog();assert killed.isEmpty();
 p.finished=false;write(new File(dir,STAGE),key+"\nstock\n");p.watchdog();
 assert slept==15000;assert killed.equals(Arrays.asList(10));assert p.finished;
 assert "crash".equals(parse(read(new File(dir,REPORT))).get("stock.status"));
 // Cached timeout suppresses every subsequent start until explicit forget.
 start(c,new Spec());start(c,new Spec());assert c.starts==0;
 write(new File(dir,STAGE),key+"\nstock\n");write(new File(dir,PARTIAL),key+"\nstock.status=ok\n");
 killed.clear();forget(c);assert killed.equals(Arrays.asList(11));
 for(String name:Arrays.asList(REPORT,STAGE,PARTIAL))assert !new File(dir,name).exists():name;
 assert report(c)==null&&!running(c);
 start(c,new Spec());assert c.starts==1&&running(c)&&report(c)==null;
 assert read(new File(dir,STAGE)).equals(key+"\nstart\n");
 start(c,new Spec());assert c.starts==1;
 System.out.println("PASS stages, partial reports, persistence, scoped kill and independent watchdog");
 }}'''.replace('/*METHODS*/', methods)
        with tempfile.TemporaryDirectory() as work:
            work = Path(work)
            path = work / 'Probe.java'
            path.write_text(harness, encoding='utf-8')
            javac(work / 'classes', [path])
            self.assertIn('PASS', java(work / 'classes', 'Probe', work / 'state'))
        # Polling/start still use the persisted fingerprint/build/driver key; manual UI choice is not rewritten.
        self.assertIn('report(context) != null || running(context)', source)
        launcher = (LAUNCHER / 'android/src/port/launcher/LauncherActivity.java').read_text(encoding='utf-8')
        self.assertIn('explicit != null && !Probe.timedOut(probe, spec.mode(explicit))', launcher)
        self.assertIn('Probe.forget(this);\n                checkRenderer();', launcher)

    def test_updatable_gpu_package_cache_identity(self):
        source = (LAUNCHER / 'android/src/port/launcher/Probe.java').read_text(encoding='utf-8')
        methods = '\n'.join(function(source, marker) for marker in (
            'private static String key(Context context, Spec spec,', 'private static String gpuDriverIdentity('))
        texts = {
            'android/os/SystemProperties.java': '''package android.os; public class SystemProperties {
                public static String value="";public static boolean fail;
                public static String get(String key){assert key.equals("ro.gfx.driver.0");
                if(fail)throw new SecurityException();return value;}}''',
            'android/content/pm/PackageInfo.java': '''package android.content.pm; public class PackageInfo {
                public long version=4294967297L,lastUpdateTime=123;public int versionCode=1;
                public long getLongVersionCode(){return version;}}''',
            'Check.java': r'''import java.io.*;
class Build {static String FINGERPRINT="fingerprint";static class VERSION {static int SDK_INT=28;}}
class Launch {static String build(Context c){return "42:100";}}
class VulkanDriver {static String identity(File f){return "builtin";}}
class Spec {Object modes;}
class Context {
 android.content.pm.PackageInfo info=new android.content.pm.PackageInfo();boolean missing;
 Context getPackageManager(){return this;}
 android.content.pm.PackageInfo getPackageInfo(String pkg,int flags)throws Exception {
 assert pkg.equals("gpu.package");if(missing)throw new Exception();return info;}}
public class Check {
 static Object panvkMode(Spec s){return null;}static String requirements(Object modes){return "|probe:test=1.1";}
 /*METHODS*/
 public static void main(String[] args){Context c=new Context();Spec s=new Spec();
 String original="fingerprint|42:100|builtin|formats:2|probe:test=1.1";
 assert key(c,s,null,null).equals(original);
 android.os.SystemProperties.value="gpu.package";c.missing=true;
 assert key(c,s,null,null).equals(original);
 c.missing=false;String first=key(c,s,null,null);
 assert first.equals(original+"|gpudrv:gpu.package:4294967297:123"):first;
 c.info.version++;String second=key(c,s,null,null);assert !second.equals(first);
 c.info.lastUpdateTime++;assert !key(c,s,null,null).equals(second);
 Build.VERSION.SDK_INT=26;assert key(c,s,null,null).endsWith("|gpudrv:gpu.package:1:124");
 android.os.SystemProperties.fail=true;assert key(c,s,null,null).equals(original);
 System.out.println("PASS unchanged absent/missing/denied property, long version and update invalidation");}}
'''.replace('/*METHODS*/', methods),
        }
        with tempfile.TemporaryDirectory() as work:
            work = Path(work)
            sources = []
            for relative, text in texts.items():
                path = work / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text, encoding='utf-8')
                sources.append(path)
            javac(work / 'classes', sources)
            self.assertIn('PASS', java(work / 'classes', 'Check'))


if __name__ == '__main__':
    unittest.main()

