"""All-edition defaults and the actual Java Turnip prompt policy, without a device."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from test_touch_controls import ROOT, JAVA
from test_d3d_lifecycle import function


class TurnipRenderScaleTests(unittest.TestCase):
    def setUp(self):
        self.app = ROOT / "android/app/src/org/homm5/port"
        self.source = (self.app / "GameActivity.java").read_text(encoding="utf8")

    def test_all_edition_defaults_and_preserved_choices(self):
        self.assertIn('nativeRenderScale(savedFloat("render_scale", 1.0f));', self.source)
        host = (ROOT / "android/host/port_settings.c").read_text(encoding="utf8")
        defaults = re.search(r"port_defaults\[PORT_COUNT\] = \{([^}]+)", host)[1]
        self.assertEqual(defaults.split(",")[1].strip(), "1.0f")
        for edition in ("Vanilla", "Hof"):
            subclass = (self.app / (edition + "GameActivity.java")).read_text(encoding="utf8")
            self.assertIn("extends GameActivity", subclass)
            self.assertNotIn("nativeRenderScale", subclass)
        saved = function(self.source, "    private float savedFloat(")
        self.assertIn("preferences.getFloat(key, fallback)", saved)
        hooks = (self.app / "LauncherHooks.java").read_text(encoding="utf8")
        self.assertNotIn('putFloat("render_scale"', hooks)

    def test_effective_profile_value_and_localized_prompt_wiring(self):
        notify = function(self.source, "    private static void onPortSetting(")
        self.assertIn("if (which == 1) activity.renderScaleChanged(value);", notify)
        self.assertIn("effectiveRenderScale = value;", function(self.source, "    private void renderScaleChanged("))
        self.assertIn("nativeMenuReady();\n                        offerRenderScaleRestore();", self.source)
        for key in ("T_RENDER_SCALE", "T_TURNIP_SCALE", "T_RESTORE_SCALE", "T_KEEP_SCALE"):
            self.assertRegex(self.source, r"case " + key + r': return ru \? "[^"\n]+"\s*:\s*"[^"\n]+";')
        jni = (ROOT / "android/host/android_main.c").read_text(encoding="utf8")
        self.assertIn("void_port_request_render_scale_restore();", function(
            jni, "JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeRestoreRenderScale("))

    def test_actual_java_gate_and_dialog_actions(self):
        methods = function(self.source, "    static boolean shouldOfferRenderScaleRestore(")
        methods += function(self.source, "    private void offerRenderScaleRestore(")
        methods = methods.replace("new android.app.AlertDialog.Builder(this, android.R.style.Theme_Material_Dialog_Alert)", "new Builder()")
        fixture = r'''
import java.io.File;
public class PromptCheck {
    static final int NATIVE_VULKAN=4, T_RENDER_SCALE=10, T_TURNIP_SCALE=11, T_RESTORE_SCALE=12, T_KEEP_SCALE=13;
    boolean firstFrameShown=true, renderScalePromptShown, finishing, destroyed;
    float effectiveRenderScale=.8f;
    int nativeBackend=NATIVE_VULKAN, restores, dialogs;
    File base;
    String edition="toe";
    Launch launch=new Launch();
    Prefs preferences=new Prefs();
    Builder shown;
    static class Launch { String mode="vulkan-turnip"; String renderer() { return mode; } }
    static class VulkanDrivers { static int kind(String mode) { return "vulkan-turnip".equals(mode)?1:"vulkan-panvk".equals(mode)?2:0; } }
    static class Games { static String userdata(String edition) { return "userdata"+(edition.equals("toe")?"":"-"+edition); } }
    static class Prefs {
        float saved=.8f; int writes;
        Prefs edit() { return this; }
        Prefs putFloat(String key,float value) { assert key.equals("render_scale"); saved=value; return this; }
        void apply() { writes++; }
    }
    interface Action { void run(Object dialog,int which); }
    static class Builder {
        Action restore, keep;
        Builder setTitle(String value) { return this; }
        Builder setMessage(String value) { return this; }
        Builder setPositiveButton(String label,Action action) { restore=action; return this; }
        Builder setNegativeButton(String label,Action action) { keep=action; return this; }
    }
    File baseDir() { return base; }
    String gameEdition() { return edition; }
    boolean isFinishing() { return finishing; }
    boolean isDestroyed() { return destroyed; }
    static String text(int id) { return "localized"; }
    void nativeRestoreRenderScale() { restores++; }
    void showStartupDialog(Builder builder) { dialogs++; shown=builder; }
    /* METHODS */
    public static void main(String[] args) throws Exception {
        for(boolean test:new boolean[]{false,true}) for(boolean vk:new boolean[]{false,true})
            for(int driver:new int[]{0,1,2}) for(float scale:new float[]{.25f,.8f,1f,1.25f,0f,-1f,Float.NaN,Float.POSITIVE_INFINITY}) {
                boolean expected=vk&&(driver==1||test)&&Float.isFinite(scale)&&scale>0&&scale<1;
                assert shouldOfferRenderScaleRestore(vk,driver,scale,test)==expected;
            }
        for(String edition:new String[]{"toe","vanilla","hof"}) {
            PromptCheck p=new PromptCheck(); p.base=new File(args[0]); p.edition=edition;
            p.firstFrameShown=false; p.offerRenderScaleRestore(); assert p.dialogs==0;
            p.firstFrameShown=true; p.finishing=true; p.offerRenderScaleRestore(); assert p.dialogs==0;
            p.finishing=false; p.destroyed=true; p.offerRenderScaleRestore(); assert p.dialogs==0;
            p.destroyed=false; p.offerRenderScaleRestore(); assert p.dialogs==1&&p.preferences.writes==0;
            assert p.shown.keep==null; // Dismiss/keep has no settings side effect.
            p.offerRenderScaleRestore(); assert p.dialogs==1;
            p.shown.restore.run(null,0);
            assert p.preferences.saved==1f&&p.preferences.writes==1&&p.restores==1&&p.effectiveRenderScale==1f;
            p=new PromptCheck(); p.base=new File(args[0]); p.edition=edition; p.launch.mode="vulkan-panvk";
            p.offerRenderScaleRestore(); assert p.dialogs==0;
            File data=new File(p.base,Games.userdata(edition)); assert data.mkdirs();
            File flag=new File(data,"turnip-prompt-test"); assert flag.createNewFile();
            p.offerRenderScaleRestore(); assert p.dialogs==1;
            assert flag.delete();
        }
        PromptCheck p=new PromptCheck(); p.base=new File(args[0]); p.launch.mode="vulkan";
        File flag=new File(p.base,"turnip-prompt-test"); assert flag.createNewFile();
        p.nativeBackend=3; p.offerRenderScaleRestore(); assert p.dialogs==0;
        p.nativeBackend=4; p.effectiveRenderScale=1f; p.offerRenderScaleRestore(); assert p.dialogs==0;
        p.effectiveRenderScale=.8f; p.offerRenderScaleRestore(); assert p.dialogs==1;
        System.out.println("PASS Turnip/PanVK/system/GLES gates, effective scale, all-edition flags, lifecycle, once per start, restore/keep");
    }
}
'''
        with tempfile.TemporaryDirectory(prefix="homm5-turnip-prompt-") as temp:
            out = Path(temp)
            source = out / "PromptCheck.java"
            source.write_text(fixture.replace("    /* METHODS */", methods), encoding="utf8")
            subprocess.run([str(JAVA / "javac.exe"), "--release", "8", "-encoding", "UTF-8", "-d", temp, str(source)], check=True)
            subprocess.run([str(JAVA / "java.exe"), "-ea", "-cp", temp, "PromptCheck", temp], check=True)


if __name__ == "__main__":
    unittest.main()
