"""Exercise the edition/build/driver recovery store and deliberate Vulkan retries."""
from pathlib import Path
import subprocess
import tempfile
import unittest
import os

from test_d3d_lifecycle import function
from test_touch_controls import JAVA, ROOT
from test_launcher_base import LAUNCHER, PLATFORM_JAR


class LauncherVulkanRecoveryTests(unittest.TestCase):
    def test_scoped_recovery_and_retry_use_real_store_functions(self):
        hooks = (ROOT / 'android/app/src/org/homm5/port/LauncherHooks.java').read_text(encoding='utf-8')
        methods = '\n'.join(function(hooks, signature) for signature in (
            '    static Map<String, String> recoveryRecord(',
            '    static boolean recoveryMatches(',
            '    static boolean recoverSystemVulkan(',
            '    static boolean automaticVulkanRetryBlocked(String scope,'))
        harness = r'''
import java.io.*;
import java.util.*;
import java.nio.charset.StandardCharsets;
import org.homm5.port.launcher.StateRaceCheck;
public class RecoveryCheck {
    static class android { static class util { static class Log {
        static void w(String tag, String message, Exception e) { throw new AssertionError(e); }
    } } }
    /* METHODS */
    static Properties choices(File dir) throws Exception {
        Properties p = new Properties();
        try (FileInputStream in = new FileInputStream(new File(dir,"choices.properties"))) { p.load(in); }
        return p;
    }
    static void save(File dir, Properties p) throws Exception {
        try (FileOutputStream out = new FileOutputStream(new File(dir,"choices.properties"))) { p.store(out,null); }
    }
    static void marker(File dir, String edition, String event) throws Exception {
        String s="event="+event+"\nedition="+edition+"\nbuild=7:100\nsystem=os|driver:1\n"
            +"device=Generic GPU\ndriver=Generic Vulkan 1.2\ndriver_version=12345\n";
        try (FileOutputStream out = new FileOutputStream(new File(dir,"homm5-system-vulkan-lost-"+edition))) {
            out.write(s.getBytes(StandardCharsets.UTF_8));
        }
    }
    static boolean recover(File dir, String edition, String build, String system, String device, String driver) {
        return recoverSystemVulkan(dir, edition, build, system, device, driver);
    }
    public static void main(String[] args) throws Exception {
        File dir = new File(args[0]);
        File raceDir=new File(dir,"race");assert raceDir.mkdir();
        StateRaceCheck.verify(raceDir, () -> recover(raceDir,"toe","7:100","os|driver:1","Generic GPU","Generic Vulkan 1.2"));
        Properties p = new Properties();
        for (String id : new String[]{"toe","vanilla","hof"}) p.setProperty("renderer."+id,"vulkan");
        p.setProperty("option.unrelated","kept"); save(dir,p);
        marker(dir,"vanilla","event1");
        assert !recover(dir,"toe","7:100","os|driver:1","Generic GPU","Generic Vulkan 1.2");
        assert !recover(dir,"vanilla","8:200","os|driver:1","Generic GPU","Generic Vulkan 1.2");
        assert !recover(dir,"vanilla","7:100","os|driver:2","Generic GPU","Generic Vulkan 1.2");
        assert !recover(dir,"vanilla","7:100","os|driver:1","Other GPU","Generic Vulkan 1.2");
        assert !recover(dir,"vanilla","7:100","os|driver:1","Generic GPU","Generic Vulkan 1.3");
        assert choices(dir).equals(p);
        assert recover(dir,"vanilla","7:100","os|driver:1","Generic GPU","Generic Vulkan 1.2");
        p=choices(dir); assert p.getProperty("renderer.vanilla").equals("gles");
        assert p.getProperty("renderer.toe").equals("vulkan") && p.getProperty("renderer.hof").equals("vulkan");
        assert p.getProperty("option.unrelated").equals("kept");
        String scope=p.getProperty("homm5.vulkanFailureScope.vanilla");
        Map<String,String> probe=new HashMap<>();
        probe.put("stock.status","ok");probe.put("stock.device","Generic GPU");probe.put("stock.driver","Generic Vulkan 1.2");
        assert automaticVulkanRetryBlocked(scope,"7:100","os|driver:1",probe);
        assert !automaticVulkanRetryBlocked(scope,"8:200","os|driver:1",probe);
        assert !automaticVulkanRetryBlocked(scope,"7:100","os|driver:2",probe);
        probe.put("stock.device","Other GPU");
        assert !automaticVulkanRetryBlocked(scope,"7:100","os|driver:1",probe);
        probe.put("stock.device","Generic GPU");probe.put("stock.driver","Generic Vulkan 1.3");
        assert !automaticVulkanRetryBlocked(scope,"7:100","os|driver:1",probe);
        probe.put("stock.driver","Generic Vulkan 1.2");probe.put("stock.status","crash");
        assert !automaticVulkanRetryBlocked(scope,"7:100","os|driver:1",probe);
        // Explicit Vulkan choice after the message is a retry, even if marker deletion failed.
        p.setProperty("renderer.vanilla","vulkan"); save(dir,p); marker(dir,"vanilla","event1");
        assert !recover(dir,"vanilla","7:100","os|driver:1","Generic GPU","Generic Vulkan 1.2");
        assert choices(dir).getProperty("renderer.vanilla").equals("vulkan");
        // A new real failure can recover the same edition again.
        marker(dir,"vanilla","event2");
        assert recover(dir,"vanilla","7:100","os|driver:1","Generic GPU","Generic Vulkan 1.2");
        for (String id : new String[]{"toe","hof"}) {
            marker(dir,id,"event-"+id);
            assert recover(dir,id,"7:100","os|driver:1","Generic GPU","Generic Vulkan 1.2");
        }
        new File(dir,"homm5-legacy-system-vulkan-lost").createNewFile();
        assert !recover(dir,"toe","7:100","os|driver:1","Generic GPU","Generic Vulkan 1.2");
        System.out.println("PASS edition/build/system/device/driver scope, preserved choices, stale global, deliberate retry");
    }
}
'''.replace('    /* METHODS */', methods)
        with tempfile.TemporaryDirectory(prefix='homm5-vulkan-recovery-') as tmp:
            source = Path(tmp) / 'RecoveryCheck.java'
            source.write_text(harness, encoding='utf-8')
            # Compile the actual State implementation; only its logging dependency is stubbed.
            state = Path(tmp) / 'State.java'
            state.write_text((LAUNCHER / 'android/src/port/launcher/State.java').read_text(encoding='utf-8')
                             .replace('package port.launcher;', 'package org.homm5.port.launcher;'), encoding='utf-8')
            work = Path(tmp) / 'Work.java'
            work.write_text('package org.homm5.port.launcher; final class Work { '
                            'static void warn(String s, Exception e) { throw new AssertionError(s,e); } }', encoding='utf-8')
            race = Path(tmp) / 'StateRaceCheck.java'
            race.write_text(r'''
package org.homm5.port.launcher;
import java.io.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.*;
public final class StateRaceCheck {
    public static void verify(File dir, Runnable recover) throws Exception {
        try (FileOutputStream out=new FileOutputStream(new File(dir,"homm5-system-vulkan-lost-toe"))) {
            out.write(("event=race\nedition=toe\nbuild=7:100\nsystem=os|driver:1\n"
                +"device=Generic GPU\ndriver=Generic Vulkan 1.2\ndriver_version=12345\n").getBytes("UTF-8"));
        }
        State.update(dir,State.CHOICES,p->p.setProperty("renderer.toe","vulkan"));
        CountDownLatch locked=new CountDownLatch(1),release=new CountDownLatch(1),attempted=new CountDownLatch(1);
        AtomicReference<Throwable> failure=new AtomicReference<>();
        Thread normal=new Thread(()->{
            try { assert State.update(dir,State.CHOICES,p->{
                locked.countDown();
                try { assert release.await(5,TimeUnit.SECONDS); } catch(InterruptedException e){throw new AssertionError(e);}
                p.setProperty("option.concurrent","preserved");
            }); } catch(Throwable e){failure.set(e);}
        });
        Thread recovery=new Thread(()->{try {attempted.countDown();recover.run();}catch(Throwable e){failure.set(e);}});
        normal.start();assert locked.await(5,TimeUnit.SECONDS);recovery.start();
        assert attempted.await(5,TimeUnit.SECONDS);
        try {
            // While State.update owns choices.lock, recovery must wait on State.class
            // before attempting a second same-JVM OS file lock.
            long deadline=System.nanoTime()+TimeUnit.SECONDS.toNanos(3);
            while(recovery.getState()!=Thread.State.BLOCKED && recovery.isAlive() && System.nanoTime()<deadline)
                Thread.yield();
            assert recovery.getState()==Thread.State.BLOCKED : "recovery did not share State.class monitor: "+failure.get();
        } finally {release.countDown();normal.join(5000);recovery.join(5000);}
        assert !normal.isAlive()&&!recovery.isAlive();
        if(failure.get()!=null)throw new AssertionError(failure.get());
        java.util.Properties p=State.read(dir,State.CHOICES);
        assert "gles".equals(p.getProperty("renderer.toe"));
        assert "preserved".equals(p.getProperty("option.concurrent"));
    }
}
''', encoding='utf-8')
            bridge = ROOT / 'android/app/src/org/homm5/port/launcher/VulkanRecoveryState.java'
            subprocess.run([str(JAVA / 'javac.exe'), '--release', '8', '-encoding', 'UTF-8', '-cp', str(PLATFORM_JAR),
                            '-d', tmp, str(state), str(work), str(race), str(bridge), str(source)], check=True)
            subprocess.run([str(JAVA / 'java.exe'), '-ea', '-cp', os.pathsep.join((tmp, str(PLATFORM_JAR))),
                            'RecoveryCheck', tmp], check=True)

    def test_capability_probe_is_authority_and_device_loss_still_terminates(self):
        hooks = (ROOT / 'android/app/src/org/homm5/port/LauncherHooks.java').read_text(encoding='utf-8')
        problem = function(hooks, '    @Override public String rendererProblem(')
        self.assertNotIn('MIDGARD', hooks)
        self.assertNotIn('Pattern.compile', problem)
        self.assertNotIn('homm5-legacy-system-vulkan-lost', problem)
        self.assertIn('homm5-legacy-system-vulkan-lost', function(hooks, '    @Override public void migrate('))
        journal = (ROOT / 'android/render/h5r_journal.c').read_text(encoding='utf-8')
        fail = function(journal, 'void h5r_renderer_failed(')
        self.assertNotIn('HOMM5_LEGACY_UI', fail)
        self.assertIn('strncmp(reason, "QA ", 3)', fail)
        self.assertIn('system_vulkan_failure_marker', fail)
        self.assertIn('void_process_exit(device_lost ? 3u : 2u, 0);', fail)
        self.assertIn('_exit(device_lost ? 3 : 2);', fail)


if __name__ == '__main__':
    unittest.main()
