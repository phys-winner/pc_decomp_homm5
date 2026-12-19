"""Duel entry readiness and destination fitting, using each native edition layout."""
import re
import struct
import unittest

from test_deployment_zone import DeploymentZoneTests, PROVEN, CANONICAL
from test_static_tls import ROOT, compile_probe
from port_patches import load_contract


EXTRA = {
    'toe': ('00E48A8C', '00E4493C', 0x3B8),
    'vanilla': ('00E25524', '00E21444', 0x38C),
    'hof': ('00DF9A24', '00DF63A4', 0x3A4),
}

DEADLINE = r'''
static void duel_deadline_probe(float height){
    assert(!framing.duel_wait&&!void_verbose);
    unsigned logs=deadline_logs;
    assert(void_touch_combat_unfitted(1)&&!framing.duel_wait);
    combat_modal=1;
    assert(!void_touch_combat_unfitted(0)&&!framing.duel_wait);
    combat_modal=0;
    uint64_t start=fixture_now;
    assert(void_touch_combat_unfitted(0)&&framing.duel_wait==start);
    fixture_now=start+5000000000ull;
    assert(void_touch_combat_unfitted(0)&&!framing.presented&&deadline_logs==logs);
    float resized=height*.9f;
    void_touch_combat_frame(screen,resized*2.22265625f,resized,resized,0,0);
    assert(framing.duel_wait==start);
    fixture_now=start+9999999999ull;
    assert(void_touch_combat_unfitted(0)&&!framing.presented&&deadline_logs==logs);
    fixture_now=start+10000000001ull;
    assert(!void_touch_combat_unfitted(0)&&framing.presented&&framing.held==3);
    assert(deadline_logs==logs+1);
    for(int i=0;i<4;i++)assert(!void_touch_combat_unfitted(0));
    assert(deadline_logs==logs+1);
    /* A new duel at the same addresses gets its own deadline. */
    framing.camera=0;
    void_touch_combat_frame(screen,height*2.22265625f,height,height,0,0);
    assert(framing.duel&&!framing.presented&&!framing.duel_wait);
    assert(void_touch_combat_unfitted(0)&&framing.duel_wait==fixture_now);
    assert(deadline_logs==logs+1);
    puts("PASS duel 10 s deadline: resize continuity, one unconditional log, duel reset");
}
'''

DUEL = r'''
static void duel_probe(float height,float hud){
    setup();memset(&framing,0,sizeof framing);original_projection=NULL;
    const uint32_t camera=0x60000,hand=0xA1000,iface=0xA0000;
    MEM32(screen+0xA4)=camera;MEM32(screen+0x3B8)=hand;
    MEM32(0xFE719C)=0xA3000;MEM32(0xA3000)=0xA3010;
    MEM32(0xA3004)=0xA3010;MEM32(0xA3010)=0xA3000;MEM32(0xA3018)=iface;
    MEM32(iface+0x10)=0xA4000;MEM32(0xA4010)=combat;
    MEM32(camera)=0xE44224;MEM32(iface)=0xE48A8C;MEM32(hand)=0xE4493C;
    const float halfpi=1.57079632679f;
    float pose[10]={42,-.785398f,-halfpi,0,54,1,500,0,0,0};
    memcpy(GPTR(hand+0x118),pose,sizeof pose);memcpy(GPTR(camera+0x70),pose,sizeof pose);
    MEMF(camera+0x70)=9;MEMF(0xF74BE4)=height;
    MEM32(screen+0x2E0)=0;matrix(fixture_projection_matrix);duel_pose_projection=1;
    /* A real duel can expose its native close-up before deployment is ready.
       Neither scale nor an arbitrary present count may release that picture. */
    void_touch_combat_frame(screen,height*2.22265625f,height,height,0,0);
    assert(framing.duel&&!framing.presented);
    for(int i=0;i<8;i++)assert(void_touch_combat_unfitted(0));
    uint32_t checked_hand=0;
    MEM32(0xA4010)=combat+4;assert(!duel_camera_info(screen,&checked_hand));
    MEM32(0xA3010)=0xA3010;assert(!duel_camera_info(screen,&checked_hand)); /* Bounded malformed list. */
    MEM32(0xA3010)=0xA3000;MEM32(iface+0x10)=0xA4000;MEM32(0xA4010)=combat;
    MEM32(screen+0x2E0)=0x1000;
    void_touch_combat_frame(screen,height*2.22265625f,height,height,0,0);
    capture_projection(camera,1);assert(!framing.duel_ready&&void_touch_combat_unfitted(0));
    void_touch_combat_frame(screen,height*2.22265625f,height,hud,0,0);
    capture_projection(camera,1);
    float native_bottom=(534.62016f/614.4f+.1f)*height;
    float first=2*(hud-height*.015f-native_bottom)/height;
    assert(fabsf(framing.centre-first)<.00001f&&framing.duel_ready);
    assert(void_touch_combat_unfitted(0)); /* Target was fitted, native pose is still close-up. */
    memcpy(GPTR(camera+0x70),pose,sizeof pose);capture_projection(camera,1);
    MEMF(camera+0x78)=0; /* Mid-turn with fitted non-yaw geometry. */
    capture_projection(camera,1);
    assert(void_touch_combat_unfitted(1)&&!framing.presented);
    assert(void_touch_combat_unfitted(0)); /* The UI veto consumed that frame. */
    capture_projection(camera,1);
    assert(!void_touch_combat_unfitted(0)&&framing.presented);
    assert(fabsf(native_bottom+framing.centre*height/2-(hud-height*.015f))<.001f);
    assert(framing.ratio==1); /* PC native scale, no forced dolly/FOV. */
    /* New army with the SAME rectangle: endpoint, not yaw-sign, selects a side. */
    MEMF(camera+0x78)=-halfpi;
    const uint32_t second=0xA2000;
    MEM32(second)=0xE17BCC;MEM32(second+8)=combat;MEM32(info+0x24)=second;
    pose[2]=halfpi;memcpy(GPTR(hand+0x118),pose,sizeof pose);
    void_touch_combat_frame(screen,height*2.22265625f,height,hud,0,0);
    capture_projection(camera,1);
    float target=2*(hud-height*.015f-(534.62016f/614.4f-.1f)*height)/height;
    target=fminf(0,target);
    assert(fabsf(framing.duel_target-target)<.00001f&&fabsf(framing.centre-first)<.00001f);
    assert(!void_touch_combat_unfitted(0)); /* Side changes never suppress native motion. */
    for(int i=1;i<=16;i++){
        float progress=i/16.0f;
        MEMF(camera+0x78)=-halfpi+(height==384?-2:2)*halfpi*progress;
        if(i==16)MEMF(camera+0x78)-=.0003f; /* Small live destination change. */
        void_touch_combat_frame(screen,height*2.22265625f,height,hud,0,0);
        capture_projection(camera,1);
        assert(fabsf(framing.centre-(first+progress*(target-first)))<.00001f);
        assert(!void_touch_combat_unfitted(0));
    }
    assert(!framing.duel_turning&&fabsf(framing.centre-target)<.00001f);
    for(int i=0;i<32;i++){
        capture_projection(camera,1);assert(fabsf(framing.centre-target)<.00001f);
        assert(!void_touch_combat_unfitted(0));
    }
    /* Manual camera destination and current pose can change without grid refit. */
    unsigned calls=position_calls;
    MEMF(hand+0x118)=21;MEMF(hand+0x120)=.4f;MEMF(hand+0x134)=35;
    MEMF(camera+0x70)=21;MEMF(camera+0x78)=.4f;MEMF(camera+0x8C)=35;
    capture_projection(camera,1);
    assert(position_calls==calls&&fabsf(framing.centre-target)<.00001f);
    /* A normal battle with identical deployment objects keeps the old path. */
    MEM32(iface)=0;void_touch_combat_frame(0,0,0,0,0,0);
    void_touch_combat_frame(screen,height*2.22265625f,height,hud,0,0);
    assert(!framing.duel);
    if(height==768){capture_projection(camera,1);assert(framing.centre==0);}
    duel_pose_projection=0;
}
int main(void){
    zone_regressions();duel_probe(768,640);duel_probe(614.4f,437);duel_probe(384,250);
    puts("PASS duel UI100/125/200: fresh fitted mid-turn entry, UI veto, side handoff, manual controls and normal battle");
    return 0;
}
'''


class DuelCameraTests(unittest.TestCase):
    def fixture(self, edition, deadline=False):
        harness, source = DeploymentZoneTests.fixture(self, edition)
        harness = harness.replace('static uint64_t void_monotonic_ns(void) {return 0;}',
            'static uint64_t fixture_now=1000000000ull;\n'
            'static uint64_t void_monotonic_ns(void) {return fixture_now;}')
        harness = harness.replace('static void fixture_log(const char *format,...) {(void)format;}',
            'static unsigned deadline_logs;\n'
            'static void fixture_log(const char *format,...){\n'
            '    if(!strcmp(format,"[touch] duel entry framing not ready after 10 s; presenting"))++deadline_logs;\n'
            '}')
        harness = harness.replace('#define VLOG(...) fixture_log(__VA_ARGS__)',
            '#define VLOG(...) do{if(void_verbose)fixture_log(__VA_ARGS__);}while(0)')
        # The fixture camera is independent of the production endpoint selection.
        harness = harness.replace('static float fixture_projection_matrix[16];',
            'static float fixture_projection_matrix[16];\nstatic int duel_pose_projection;')
        harness = harness.replace('for(unsigned i=0;i<4;i++)m[4+i]-=',
            'if(duel_pose_projection)m[7]+=.2f*sinf(MEMF(g_ecx+0x78))+(MEMF(g_ecx+0x70)-42)*.001f;\n'
            '    for(unsigned i=0;i<4;i++)m[4+i]-=')
        harness = harness.replace('MEMF(0x90000)=1365.6f;MEMF(0x90004)=614.4f;',
            'MEMF(0x90000)=framing.width;MEMF(0x90004)=framing.height;')
        harness = harness.replace('int main(void){', 'int zone_regressions(void){')
        addresses, fields, _, _ = PROVEN[edition]
        iface, manual, hand_offset = EXTRA[edition]
        mapping = dict(zip(CANONICAL, addresses))
        mapping.update({'00E48A8C': iface, '00E4493C': manual})
        mapping['00FE719C'] = load_contract(edition)['addresses'].get('00FE719C','00FE719C')
        field_map = dict(zip((0x488, 0x2A0, 0xA4, 0x2E0), fields))
        field_map.update({0x3B8: hand_offset})
        extra = DUEL
        if deadline:
            extra = DEADLINE + extra.replace(
                'for(int i=0;i<8;i++)assert(void_touch_combat_unfitted(0));',
                'duel_deadline_probe(height);\n'
                '    for(int i=0;i<8;i++)assert(void_touch_combat_unfitted(0));')
        extra = re.sub(r'(screen\s*\+\s*)0x([0-9A-Fa-f]+)',
            lambda m: m[1]+hex(field_map.get(int(m[2],16),int(m[2],16))), extra)
        extra = re.sub(r'0x([0-9A-Fa-f]+)',
            lambda m: '0x'+mapping.get(f'{int(m[1],16):08X}',m[1]), extra)
        return harness+extra, source

    def test_deadline_and_hud_resize_all_editions(self):
        for edition in EXTRA:
            with self.subTest(edition=edition):
                harness, source = self.fixture(edition, deadline=True)
                compile_probe('duel-camera-deadline-'+edition,harness,{'actual.h':source},extra_flags=('/O2',))

    def test_all_editions_entry_destination_turn_and_native_scale(self):
        for edition in EXTRA:
            with self.subTest(edition=edition):
                harness, source = self.fixture(edition)
                compile_probe('duel-camera-'+edition,harness,{'actual.h':source},extra_flags=('/O2',))

    def test_endpoint_regression_rejects_current_pose_measurement(self):
        harness, source = self.fixture('toe')
        wrong = source.replace('memcpy(GPTR(camera + 0x70), pose, sizeof pose);', '(void)pose;')
        self.assertNotEqual(source, wrong)
        with self.assertRaises(AssertionError):
            compile_probe('duel-camera-current-pose-negative',harness,{'actual.h':wrong},extra_flags=('/O2',))

    def test_native_rtti_and_destination_abi_prove_new_mappings(self):
        import pefile
        for edition,(iface,manual,hand_offset) in EXTRA.items():
            folder=ROOT/'generated'/('' if edition=='toe' else edition)
            with self.subTest(edition=edition), pefile.PE(str(folder/'input/H5_Game.exe')) as pe:
                base=pe.OPTIONAL_HEADER.ImageBase
                for table,name in ((iface,b'.?AVCDuelInterface@NMP@@'),
                                   (manual,b'.?AVCCameraOperator@@')):
                    col=struct.unpack('<I',pe.get_data(int(table,16)-base-4,4))[0]
                    td=struct.unpack('<5I',pe.get_data(col-base,20))[3]
                    actual=pe.get_string_at_rva(td-base+8)
                    self.assertEqual(actual,name)
                setter=struct.unpack('<I',pe.get_data(int(manual,16)-base+0x50,4))[0]
                marker=f'void sub_{setter:08X}(void) {{'
                found=[]
                for path in (folder/'game-x86').glob('game_*.c'):
                    text=path.read_text()
                    if marker in text:
                        body=text.split(marker,1)[1].split('\n}',1)[0];found.append(body)
                        break
                self.assertEqual(len(found),1)
                self.assertIn('ebp = ebx + 0x118;',found[0])
                self.assertIn('ecx = 0xAu;',found[0])
                if edition!='toe':
                    contract=load_contract(edition)
                    self.assertEqual(contract['addresses']['00E48A8C'],iface)
                    self.assertEqual(contract['addresses']['00E4493C'],manual)
                    refs=contract['reference_addresses']['android/host/touch_camera.c']
                    self.assertIn('00E48A8C',refs);self.assertIn('00E4493C',refs)


if __name__ == '__main__':
    unittest.main()
