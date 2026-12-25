"""The production Turnip suggestion needs no device-side QA marker."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_d3d_lifecycle import function
from test_touch_controls import JAVA, ROOT


class LauncherRenderScaleTests(unittest.TestCase):
    def test_production_gate_lifecycle_acceptance_and_persistence(self):
        source = (ROOT / 'android/app/src/org/homm5/port/GameActivity.java').read_text(encoding='utf-8')
        methods = function(source, '    static boolean shouldOfferRenderScaleRestore(')
        methods += function(source, '    private void offerRenderScaleRestore(')
        methods = methods.replace('new android.app.AlertDialog.Builder(this, android.R.style.Theme_Material_Dialog_Alert)', 'new Builder()')
        self.assertNotIn('turnip-prompt-test', source)
        fixture = r'''
public class ScaleCheck {
    static final int NATIVE_VULKAN=4,T_RENDER_SCALE=10,T_TURNIP_SCALE=11,T_RESTORE_SCALE=12,T_KEEP_SCALE=13;
    boolean firstFrameShown=true,renderScalePromptShown,finishing,destroyed;
    float effectiveRenderScale=.8f;
    int nativeBackend=NATIVE_VULKAN,restores,dialogs;
    String edition="toe";
    Launch launch=new Launch(); Prefs preferences=new Prefs(); Builder shown;
    static class Launch { String mode="vulkan-turnip"; String renderer(){return mode;} }
    static class VulkanDrivers { static int kind(String mode){return "vulkan-turnip".equals(mode)?1:"vulkan-panvk".equals(mode)?2:0;} }
    static class Prefs {
        float saved=.8f; int writes;
        Prefs edit(){return this;}
        Prefs putFloat(String key,float value){assert key.equals("render_scale");saved=value;return this;}
        void apply(){writes++;}
    }
    interface Action { void run(Object d,int which); }
    static class Builder {
        Action restore,keep;
        Builder setTitle(String s){return this;} Builder setMessage(String s){return this;}
        Builder setPositiveButton(String label,Action a){restore=a;return this;}
        Builder setNegativeButton(String label,Action a){keep=a;return this;}
    }
    boolean isFinishing(){return finishing;} boolean isDestroyed(){return destroyed;}
    static String text(int id){return "localized";}
    void nativeRestoreRenderScale(){restores++;}
    void showStartupDialog(Builder builder){dialogs++;shown=builder;}
    /* METHODS */
    public static void main(String[] args) {
        for(boolean vk:new boolean[]{false,true}) for(int driver:new int[]{0,1,2})
            for(float scale:new float[]{.25f,.8f,.9f,1f,1.25f,0f,-1f,Float.NaN,Float.POSITIVE_INFINITY})
                assert shouldOfferRenderScaleRestore(vk,driver,scale)==
                    (vk&&driver==1&&Float.isFinite(scale)&&scale>0&&scale<1);
        for(String edition:new String[]{"toe","vanilla","hof"}) {
            ScaleCheck p=new ScaleCheck();p.edition=edition;
            p.firstFrameShown=false;p.offerRenderScaleRestore();assert p.dialogs==0;
            p.firstFrameShown=true;p.finishing=true;p.offerRenderScaleRestore();assert p.dialogs==0;
            p.finishing=false;p.destroyed=true;p.offerRenderScaleRestore();assert p.dialogs==0;
            p.destroyed=false;p.offerRenderScaleRestore();assert p.dialogs==1&&p.preferences.writes==0;
            assert p.shown.keep==null;
            p.offerRenderScaleRestore();assert p.dialogs==1;
            p.shown.restore.run(null,0);
            assert p.preferences.saved==1f&&p.preferences.writes==1&&p.restores==1&&p.effectiveRenderScale==1f;
            for(String mode:new String[]{"vulkan","vulkan-panvk","gles"}) {
                p=new ScaleCheck();p.launch.mode=mode;p.offerRenderScaleRestore();assert p.dialogs==0;
            }
        }
        System.out.println("PASS production Turnip scale gate, lifecycle, all editions, restore/keep persistence");
    }
}
'''.replace('    /* METHODS */', methods)
        with tempfile.TemporaryDirectory(prefix='homm5-launcher-scale-') as tmp:
            path = Path(tmp) / 'ScaleCheck.java'
            path.write_text(fixture, encoding='utf-8')
            subprocess.run([str(JAVA / 'javac.exe'), '--release', '8', '-encoding', 'UTF-8', '-d', tmp, str(path)], check=True)
            subprocess.run([str(JAVA / 'java.exe'), '-ea', '-cp', tmp, 'ScaleCheck'], check=True)


if __name__ == '__main__':
    unittest.main()
