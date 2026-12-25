"""Developer settings execute at a protected frame boundary and never save profiles."""
import re,sys,unittest,subprocess
from test_static_tls import ROOT,compile_probe
from test_render_frame_boundary import boundary_fixture
from test_ui_scale_settings import NATIVE_HARNESS,JAVA_FIXTURE,JAVA
from test_d3d_lifecycle import function

QUEUE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <math.h>
typedef int pthread_mutex_t;
#define PTHREAD_MUTEX_INITIALIZER 0
static void pthread_mutex_lock(int *m){assert(!*m);*m=1;}
static void pthread_mutex_unlock(int *m){assert(*m);*m=0;}
static void void_log(const char *format,...){(void)format;}
static int calls;
void void_port_live_command(const char *a,const char *n,const char *v){
    assert(!strcmp(a,"getvar")||!strcmp(a,"setvar")||!strcmp(a,"apply")||!strcmp(a,"sync"));
    (void)n;(void)v;++calls;
}
#include "queue.h"
int main(void){
    assert(!atomic_load(&void_input_live_pending));
    assert(live_setting_enqueue("setvar gfx_fsaa 4"));assert(!live_settings_count&&!calls);
    live_settings_enabled=1;
    const char *bad[]={"setvar", "setvar gfx_fsaa", "setvar gfx_fsaa 4 extra", "getvar a b",
        "apply extra", "setvar a nan", "setvar a inf", "setvar a 1oops", "setvar ../a 1",
        "setvar a 1x2", "setvar gfx_resolution 1x", "setvar gfx_resolution 0x4",
        "setvar gfx_resolution 1.5x2", "setvar gfx_resolution 1e3x2"};
    for(unsigned i=0;i<sizeof bad/sizeof *bad;++i){assert(live_setting_enqueue(bad[i]));assert(!live_settings_count);}
    assert(!live_setting_enqueue("cursor 10 20"));
    assert(live_setting_enqueue("setvar gfx_fsaa 4"));
    assert(live_setting_enqueue("getvar gfx_fsaa"));
    assert(live_setting_enqueue("apply"));
    assert(live_setting_enqueue("sync witness_1"));
    assert(!calls&&live_settings_count==4&&atomic_load(&void_input_live_pending));
    assert(!strcmp(live_settings[0].name,"gfx_fsaa")&&!strcmp(live_settings[0].value,"4"));
    void_input_live_frame();assert(calls==4&&!live_settings_count&&!atomic_load(&void_input_live_pending));
    void_input_live_frame();assert(calls==4);
    assert(live_setting_enqueue("setvar gfx_resolution 2944x1840"));void_input_live_frame();assert(calls==5);
    for(int i=0;i<65;++i)assert(live_setting_enqueue("getvar gfx_fsaa"));
    assert(live_settings_count==64);void_input_live_frame();assert(calls==69);
    puts("PASS live parser: file gate, strict tokens, finite values, resolution, deferred guest calls, FIFO bound");return 0;
}
'''

class LiveSettingsTest(unittest.TestCase):
    def queue_source(self):
        source=(ROOT/'android/host/script.c').read_text(encoding='utf8')
        return source[source.index('typedef struct { char action[16], name[64], value[64]; }'):source.index('void d3d_request_frame_dump')]

    def test_parser_file_gate_and_deferred_execution(self):
        compile_probe('live-settings-parser',QUEUE,{'queue.h':self.queue_source()},extra_flags=('/experimental:c11atomics',))

    def test_parser_mutations_are_detected(self):
        source=self.queue_source()
        mutants=[source.replace('!live_settings_enabled || ',''),
                 source.replace('!isfinite(number)','number == 1234567.0f'),
                 source.replace('events[i] = live_settings[(live_settings_head + i) % 64];',
                                'events[i] = live_settings[live_settings_head];')]
        # The third mutation is tested by a FIFO witness independent of call count.
        fifo=QUEUE.replace('(void)n;(void)v;++calls;',
            'if(calls==0)assert(!strcmp(a,"setvar"));if(calls==1)assert(!strcmp(a,"getvar"));(void)n;(void)v;++calls;')
        for i,mutant in enumerate(mutants):
            with self.assertRaisesRegex(AssertionError,'Assertion failed'):
                compile_probe('live-parser-negative-'+str(i),fifo,{'queue.h':mutant},extra_flags=('/experimental:c11atomics',))

    def test_thread_boundary_loading_gate_and_vm_restore(self):
        fixture,headers=boundary_fixture()
        fixture=fixture.replace('void void_input_live_frame(void) {}',
            'static unsigned live_calls;\nvoid void_input_live_frame(void);')
        fixture=fixture.replace('void void_touch_menu_pump(void){',
            'void void_input_live_frame(void){assert_callback();assert(!device.in_scene);++live_calls;'
            'atomic_store(&void_input_live_pending,0);void_regs_load(&poison);}\nvoid void_touch_menu_pump(void){')
        checks=r'''
    device.in_scene=0;callback_mode=0;g_d3d_device=&device;void_regs_load(&expected);
    atomic_store(&void_input_live_pending,1);
    thread_id=8;assert(begin(0xA3FB70)==D3D_OK);thread_id=7;device.in_scene=0;assert(!live_calls);
    void_touch_loading_present(1);assert(begin(0xA3FB70)==D3D_OK);device.in_scene=0;
    void_touch_loading_present(0);assert(!live_calls&&atomic_load(&void_input_live_pending));
    assert(begin(0xA3FB70)==D3D_OK);device.in_scene=0;assert(live_calls==1);assert_context(&expected);
    assert(begin(0xA3FB70)==D3D_OK);assert(live_calls==1);assert_context(&expected);
'''
        fixture=fixture.replace('    puts("PASS native frame boundary:',checks+'    puts("PASS native frame boundary:')
        flags=('/experimental:c11atomics','/DRECOMP_GENERATED_CODE','/DRECOMP_LOCAL_REGS')
        compile_probe('live-settings-boundary',fixture,headers,extra_flags=flags)
        for key,before,after in [
            ('touch_queue.h',' && !loading_present_depth',''),
            ('touch_queue.h','        void_input_live_frame();\n        void_regs_load(&saved);','        void_input_live_frame();')]:
            mutant=dict(headers);mutant[key]=mutant[key].replace(before,after,1)
            with self.assertRaisesRegex(AssertionError,'Assertion failed'):
                compile_probe('live-boundary-negative-'+str(len(after)),fixture,mutant,extra_flags=flags)

    def test_engine_readback_unknown_names_and_no_profile_write_all_editions(self):
        # Reuse the actual registration/copier model; registry values deliberately
        # differ from the storage mirror to catch fake getvar implementations.
        sys.path.insert(0,str(ROOT/'tools'))
        from port_patches import legacy_ui_branch,load_contract
        for edition in ('toe','vanilla','hof'):
            source=(ROOT/'android/host/port_settings.c').read_bytes()
            source=legacy_ui_branch(source,edition!='toe')
            addresses=load_contract(edition)['addresses'] if edition!='toe' else {}
            source=re.sub(rb'(0x|sub_)([0-9A-Fa-f]{8})(?![0-9A-Fa-f])',
                lambda m:m[1]+addresses.get(m[2].decode().upper(),m[2].decode()).encode(),source).decode()
            for h in ('host.h','touch.h'):source=source.replace('#include "'+h+'"','')
            h=NATIVE_HARNESS[:NATIVE_HARNESS.index('int main(void)')]
            h=h.replace('static int void_dispatch_find(uint32_t va) { (void)va; return 0; }','')
            h=h.replace('static uint32_t void_call_guest(',
                'static uint32_t live_guest_get(void);\nstatic int apply_calls, preview_calls;\n'
                'static int void_dispatch_find(uint32_t va){(void)va;return 1;}\nstatic uint32_t void_call_guest(')
            h=h.replace('    /* 0x008353E0 (mapped per edition)',
                '    if(va==GETTER){assert(!n&&!pops);return live_guest_get();}\n'
                '    if(va==APPLY){assert(n==1&&args[0]==0&&pops);++apply_calls;return 1;}\n'
                '    if(va==PREVIEW){assert(n==1&&args[0]==0&&pops);++preview_calls;return 1;}\n'
                '    /* 0x008353E0 (mapped per edition)')
            h=h.replace('MEMF(registered[i].storage) = MEMF(value);',
                'registered[i].value=MEMF(value);MEMF(registered[i].storage) = MEMF(value);')
            getter={'toe':'00C11860','vanilla':'00AA5B30','hof':'00B54DA0'}[edition]
            apply={'toe':'00C70AF0','vanilla':'00A5A390','hof':'00AD37C0'}[edition]
            preview={'toe':'00832750','vanilla':'007C36F0','hof':'007A9FE0'}[edition]
            h='#define HOMM5_EDITION "'+edition+'"\n'+h.replace('GETTER','0x'+getter+'u').replace('APPLY','0x'+apply+'u').replace('PREVIEW','0x'+preview+'u')
            h=h.replace('static const char *const names[PORT_COUNT]', 'static const char *const names[PORT_COUNT]')
            h=h.replace('/* SPLIT_NAMES */',', "port_split_hints", "port_split_zones", "port_combat_confirm", "port_attack_hints", "port_combat_route", "port_lod_fix", "port_fog", "port_battle_blur", "port_fast_ai", "port_army_actions", "port_shadow_fix", "port_cutout_margin"')
            for old,new in addresses.items():h=h.replace('0x'+old+'u','0x'+new+'u').replace('sub_'+old,'sub_'+new)
            if edition!='toe':h='#define HOMM5_LEGACY_UI 1\n'+h
            h+=r'''
static uint32_t live_guest_get(void){
    char name[64];uint32_t b=MEM32(g_ecx),e=MEM32(g_ecx+4);assert(!g_edx&&e-b<64);
    memcpy(name,GPTR(b),e-b);name[e-b]=0;
    for(int i=0;i<registrations;++i)if(!strcmp(name,registered[i].name)){
        uint32_t at=0x4000u+128u*(uint32_t)i;MEMF(at)=registered[i].value;
        MEM32(at+4)=at+16;MEM32(at+8)=at+18;MEM16(at+16)='1';return at;
    }
    return 0;
}
int main(void){
    engine_name=void_galloc(64);engine_registers("net_timeout");
    float number;char text[64];
    registered[1].value=1.75f;MEMF(registered[1].storage)=.5f;
    assert(port_live_get("port_ui_scale",&number,text,sizeof text)&&number==1.75f);
    assert(!port_live_get("gfx_unknown",&number,text,sizeof text));
    int sets=engine_sets;void_port_live_command("setvar","gfx_unknown","4");assert(engine_sets==sets);
    void_port_live_command("setvar","port_ui_scale","1.5");
    assert(engine_sets>sets&&registered[1].value==1.5f&&port_live_session);
    void_port_settings_pump();assert(ui_applied==1.5f&&!notifications&&!profile_saves&&preview_notifications>0);
    void_port_live_command("apply","","");assert(apply_calls==1&&!profile_saves);
    registration *gamma=&registered[registrations++];strcpy(gamma->name,"gfx_gamma");gamma->storage=0x2F100;
    void_port_live_command("setvar","gfx_gamma","1.2");assert(preview_calls==1&&!profile_saves);
    puts("PASS engine live settings: registry readback, unknown-name refusal, original apply callback, no profile/Java preference save");return 0;
}
'''
            compile_probe('live-engine-'+edition,h,{'port_settings_impl.h':source})
            if edition=='toe':
                for index,mutant in enumerate((
                    source.replace('*number = MEMF(result);','*number = MEMF(port_storage);'),
                    source.replace('if (port_live_session) void_android_settings_preview(which, value);',
                                   'if (port_live_session) void_android_settings_changed(which, value);'))):
                    with self.assertRaisesRegex(AssertionError,'Assertion failed'):
                        compile_probe('live-engine-negative-'+str(index),h,{'port_settings_impl.h':mutant})

    def test_java_transient_preview_updates_ui_without_saving_or_dialogs(self):
        source=(ROOT/'android/app/src/org/homm5/port/GameActivity.java').read_text(encoding='utf8')
        normal=function(source,'    private static void onPortSetting(')
        preview=function(source,'    private static void onPortSettingPreview(')
        expected=normal.replace('onPortSetting(','onPortSettingPreview(')
        expected=expected.replace('        activity.preferences.edit().putFloat(key, value).apply();\n','')
        expected=expected.replace('        if (which == 1) activity.renderScaleChanged(value);\n','')
        self.assertEqual(preview,expected)
        methods=(function(source,'    private float savedFloat(')+normal+preview).replace('GameActivity activity','PortSettingsCheck activity')
        start=source.index('        nativeUiScale(savedFloat(')
        end=source.index('\n',source.index('        nativeCameraSensitivity(savedFloat('))+1
        fixture=JAVA_FIXTURE.replace('    /* ACTUAL_METHODS */',methods).replace('        /* ACTUAL_SEEDS */',source[start:end])
        check=r'''
        currentActivity=new WeakReference<>(check);
        int writes=check.preferences.applies;Map<String,Object> before=new HashMap<>(check.preferences.values);
        int refresh=check.refreshRequests;
        onPortSettingPreview(0,1.5f);onPortSettingPreview(1,.8f);onPortSettingPreview(2,1.2f);
        onPortSettingPreview(3,90);onPortSettingPreview(4,1);check.flushUi();
        assert check.preferences.applies==writes&&check.preferences.values.equals(before);
        assert check.combatOverlay.uiScale==1.5f&&check.frameRate==90&&check.refreshRequests==refresh+1&&check.armyActions.enabled;
'''
        fixture=fixture.replace('        System.out.println(',check+'        System.out.println(')
        out=ROOT/'build/tests/live-java-preview';out.mkdir(parents=True,exist_ok=True)
        path=out/'PortSettingsCheck.java';path.write_text(fixture,encoding='utf8')
        subprocess.run([str(JAVA/'javac.exe'),'--release','8','-encoding','UTF-8','-d',str(out),str(path)],check=True,capture_output=True)
        subprocess.run([str(JAVA/'java.exe'),'-ea','-cp',str(out),'PortSettingsCheck'],check=True,capture_output=True)
        native=(ROOT/'android/host/android_main.c').read_text(encoding='utf8')
        self.assertIn('"onPortSettingPreview", "(IF)V"',function(native,'void void_android_settings_preview('))

if __name__=='__main__':unittest.main()
