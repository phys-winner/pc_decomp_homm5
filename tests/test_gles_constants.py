"""Generation hooks and per-program UBO ranges, including ring expiry and TEXBEM."""
import re
import unittest
from test_static_tls import ROOT, compile_probe
from test_fmod_stream import COMPILER
from test_d3d_lifecycle import function


def typedef(source, name):
    begin = source.index('typedef struct ' + name + ' {')
    end = source.index('} ' + name + ';', begin) + len('} ' + name + ';')
    return source[begin:end]


class ConstantsTest(unittest.TestCase):
    def test_program_reuse_real_packing_and_ring_lifetime(self):
        gl = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        draw = (ROOT / 'android/render/h5r_draw.c').read_text(encoding='utf8')
        state = (ROOT / 'android/host/d3d9_internal.h').read_text(encoding='utf8')
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "shaderlib.h"
#include "state.h"
typedef unsigned GLuint;
typedef intptr_t GLintptr;
#include "program.h"
typedef struct {uint64_t constant_generation[2];int constants_tracked;d3d_state st;} h5r_device;
typedef struct {GLuint name;uint32_t used;uint8_t data[65536];} gl_ring;
static struct {
    gl_ring uniforms;int constant_cache;uint64_t uniform_epoch;
    gl_program *constant_bound[2];uint8_t last_block[4][4096];uint32_t last_block_size[4];
} G;
static unsigned packs,copies,binds;
static uint32_t offset[4],length[4];
#define GL_UNIFORM_BUFFER 1
#define AUDIT_GL(op,name,amount,call) (call)
static void glBindBufferRange(unsigned target,unsigned binding,GLuint name,GLintptr at,uint32_t size) {
    assert(target==1 && binding<4 && name==7 && at>=0 && at+size<=sizeof G.uniforms.data);
    ++binds;offset[binding]=(uint32_t)at;length[binding]=size;
}
static uint32_t ring_put(gl_ring *r,const void *data,uint32_t size) {
    if(size>sizeof r->data)return UINT32_MAX;
    if(r->used+size>sizeof r->data) {
        ++G.uniform_epoch;r->used=0;memset(G.last_block_size,0,sizeof G.last_block_size);
        memset(G.constant_bound,0,sizeof G.constant_bound);
    }
    uint32_t at=r->used;r->used+=size;memcpy(r->data+at,data,size);++copies;return at;
}
#define h5r_pack_constants real_pack_constants
#include "pack.h"
#undef h5r_pack_constants
static uint32_t h5r_pack_constants(const h5r_lib_shader *s,const d3d_state *st,uint8_t *out,uint32_t cap) {
    ++packs;return real_pack_constants(s,st,out,cap);
}
#include "upload.h"
#include "shader_upload.h"
#include "reset.h"
int main(void) {
    static h5r_device d;d.constants_tracked=1;d.constant_generation[0]=d.constant_generation[1]=1;
    G.uniforms.name=7;G.constant_cache=1;
    const h5r_lib_map maps[]={{0,5,2},{0,2,1},{0,3,1}};
    h5r_lib_shader vs={0};vs.maps=maps;vs.f_total=2;vs.i_total=vs.b_total=1;
    vs.fmap_count=vs.imap_count=vs.bmap_count=1;
    for(unsigned i=0;i<4;++i) {d.st.vs_f[5][i]=(float)i+1;d.st.vs_f[6][i]=(float)i+5;d.st.vs_i[2][i]=-(int32_t)i;}
    d.st.vs_b[3]=-1;
    gl_program a={0},b={0},c={0};
    upload_shader_block(&d,&a,&vs,0);assert(packs==1 && copies==1 && binds==1 && length[0]==64);
    uint32_t first=offset[0];uint8_t expected[64];real_pack_constants(&vs,&d.st,expected,sizeof expected);
    assert(!memcmp(expected,G.uniforms.data+first,64));assert(*(int32_t *)(expected+48)==1);
    for(unsigned i=0;i<10000;++i) upload_shader_block(&d,&a,&vs,0);
    assert(packs==1 && copies==1 && binds==1); /* No packing, byte comparison or GL bind. */
    upload_shader_block(&d,&b,&vs,0);assert(packs==2 && copies==2);
    upload_shader_block(&d,&a,&vs,0);assert(packs==2 && copies==2 && offset[0]==first && binds==3);
    uint8_t ordinary[64];memset(ordinary,0x55,sizeof ordinary);
    upload_block(0,ordinary,sizeof ordinary);assert(!G.constant_bound[0]);
    upload_shader_block(&d,&a,&vs,0);assert(packs==2 && offset[0]==first && !G.last_block_size[0]);
    upload_block(0,ordinary,sizeof ordinary);assert(!memcmp(G.uniforms.data+offset[0],ordinary,64));
    ++d.constant_generation[0];d.st.vs_f[5][0]=42;
    upload_shader_block(&d,&a,&vs,0);assert(packs==3);
    real_pack_constants(&vs,&d.st,expected,sizeof expected);assert(!memcmp(G.uniforms.data+offset[0],expected,64));
    h5r_lib_shader ps=vs;ps.pixel=1;d.st.ps_b[3]=0;d.st.ps_f[5][0]=19;
    upload_shader_block(&d,&a,&ps,1);unsigned n=packs;
    ++d.constant_generation[0];upload_shader_block(&d,&a,&ps,1);assert(packs==n); /* Independent stage generation. */
    ++G.uniform_epoch;G.uniforms.used=0;upload_shader_block(&d,&a,&ps,1);assert(packs==n+1 && offset[1]==0);
    /* A TEXBEM entry has no ordinary float maps but still depends on texture-stage state. */
    h5r_lib_shader bem={0};bem.pixel=1;bem.f_total=2;bem.texbem_count=1;bem.texbem_stage[0]=3;bem.texbem_dst[0]=0;
    for(unsigned i=7;i<=10;++i)d.st.tss[3][i]=i*123;
    d.st.tss[3][22]=22;d.st.tss[3][23]=23;
    upload_shader_block(&d,&c,&bem,1);assert(!memcmp(G.uniforms.data+offset[1],&d.st.tss[3][7],16));
    assert(!memcmp(G.uniforms.data+offset[1]+16,&d.st.tss[3][22],8));
    ++d.constant_generation[1];d.st.tss[3][7]=99;upload_shader_block(&d,&c,&bem,1);
    assert(!memcmp(G.uniforms.data+offset[1],&d.st.tss[3][7],16));
    /* A new device can reuse both the program and the exact generation values. */
    static h5r_device other;other=d;
    other.st.ps_f[5][0]=812.0f;other.st.ps_i[2][0]=-456;other.st.ps_b[3]=1;
    upload_shader_block(&d,&a,&ps,1);n=packs;
    assert(G.constant_bound[1]==&a);
    gles_constant_cache_reset();
    assert(!G.constant_bound[1] && !G.last_block_size[1]);
    upload_shader_block(&other,&a,&ps,1);assert(packs==n+1);
    real_pack_constants(&ps,&other.st,expected,sizeof expected);
    assert(!memcmp(expected,G.uniforms.data+offset[1],64));
    G.constant_cache=0;n=packs;
    upload_shader_block(&d,&a,&ps,1);upload_shader_block(&d,&a,&ps,1);assert(packs==n+2);
    puts("PASS shader constants: exact F/I/B packing and padding, stable draws, program return, ordinary upload interleave, stage generations, ring expiry, TEXBEM and marker-off path");
    return 0;
}
'''
        compile_probe('gles_constants_cache', harness, {
            'shaderlib.h': (ROOT / 'android/render/h5r_shaderlib.h').read_text(encoding='utf8'),
            'state.h': typedef(state, 'd3d_state'), 'program.h': typedef(gl, 'gl_program'),
            'pack.h': function(draw, 'uint32_t h5r_pack_constants('),
            'upload.h': function(gl, 'static void upload_block('),
            'shader_upload.h': function(gl, 'static void upload_shader_block('),
            'reset.h': function(gl, 'static void gles_constant_cache_reset('),
        })
        lifecycle = (ROOT / 'android/render/h5r_device.c').read_text(encoding='utf8')
        create = function(lifecycle[lifecycle.rindex('static uint32_t device_create('):], 'static uint32_t device_create(')
        self.assertLess(create.index('h5r_gles_device_created(dev)'), create.index('make_backbuffer(dev)'))

    def test_native_write_hooks_recording_stateblocks_and_abi(self):
        gl = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        device = (ROOT / 'android/render/h5r_device.c').read_text(encoding='utf8')
        objects = (ROOT / 'android/render/h5r_objects.c').read_text(encoding='utf8')
        internal = (ROOT / 'android/render/h5r_internal.h').read_text(encoding='utf8')
        state = (ROOT / 'android/host/d3d9_internal.h').read_text(encoding='utf8')
        com = (ROOT / 'android/host/com.h').read_text(encoding='utf8')
        setters = device[device.index('#define CONST_SET('):device.index('#define CONST_GET(')]
        for stage in ('Vertex', 'Pixel'):
            for kind in ('F', 'I', 'B'):
                setters += function(device, 'COM_METHOD(dev, Set' + stage + 'ShaderConstant' + kind + ',') + '\n'
        setters += function(device, 'COM_METHOD(dev, SetTextureStageState,')
        hooks = gl[gl.index('#define CONSTANT_HOOK('):gl.index('#undef CONSTANT_HOOK')]
        hooks += '\n' + function(gl, 'static int gles_constant_hooks(')
        apply = function(objects, 'static inline int next_flag(') + '\n'
        apply += '#define FOR_FLAGS(i,flags,n) for(int i=next_flag(flags,0,n);i<(n);i=next_flag(flags,i+1,n))\n'
        apply += function(objects, 'static void stateblock_apply(')
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef void (*void_fn)(void);
typedef struct {int count;uint32_t vtable;const void_fn *methods;} void_com_class;
typedef struct {void_com_class *cls;} void_com_object;
typedef struct h5r_device h5r_device;
#include "state.h"
#include "stateblock.h"
struct h5r_device {void_com_object com;d3d_state st;h5r_stateblock *recording;uint64_t constant_generation[2];int constants_tracked;};
static h5r_device device;static uint8_t memory[4096];static uint32_t g_esp,g_eax;
#define GPTR(a) (memory+(a))
#define MEM32(a) (*(uint32_t *)GPTR(a))
#define ARG(i) MEM32(g_esp+4u+4u*(i))
#define THIS_ ARG(0)
#define DEV (&device)
#define D3D_OK 0
#define D3DERR_INVALIDCALL UINT32_C(0x8876086c)
static d3d_state *target_state(h5r_device *d) {return d->recording?&d->recording->state:&d->st;}
static void *void_com_host(uint32_t guest) {assert(guest==42);return &device;}
static void_fn dispatch[119];static unsigned installs;
static void void_dispatch_add(uint32_t va,void_fn fn) {assert(va>=0x8000 && (va-0x8000)/4<119);dispatch[(va-0x8000)/4]=fn;++installs;}
static void h5r_ref_set(void **to,void *from) {*to=from;}
#include "com_macro.h"
#include "setters.h"
COM_METHOD(dev, Reset, 2) {return D3D_OK;}
#include "hooks.h"
#include "apply.h"
static void call(unsigned slot,unsigned first,unsigned data,unsigned count,unsigned nargs) {
    g_esp=0x100;MEM32(0x104)=42;MEM32(0x108)=first;MEM32(0x10c)=data;MEM32(0x110)=count;
    dispatch[slot]();assert(!g_eax && g_esp==0x100+4+4*nargs);
}
int main(void) {
    void_fn originals[119]={0};
    originals[94]=dev_SetVertexShaderConstantF;originals[96]=dev_SetVertexShaderConstantI;originals[98]=dev_SetVertexShaderConstantB;
    originals[109]=dev_SetPixelShaderConstantF;originals[111]=dev_SetPixelShaderConstantI;originals[113]=dev_SetPixelShaderConstantB;
    originals[67]=dev_SetTextureStageState;originals[16]=dev_Reset;
    void_com_class cls={119,0x600,originals};device.com.cls=&cls;
    for(unsigned i=0;i<119;++i) MEM32(cls.vtable+4*i)=0x8000+4*i;
    assert(gles_constant_hooks(&device) && installs==8 && device.constants_tracked);
    assert(gles_constant_hooks(&device) && installs==8);
    const unsigned slots[]={94,96,98,109,111,113};
    memset(memory+0x300,0x37,16);
    for(unsigned i=0;i<6;++i) {
        unsigned stage=i>=3;uint64_t a=device.constant_generation[stage],b=device.constant_generation[!stage];
        call(slots[i],5,0x300,1,4);
        assert(device.constant_generation[stage]==a+1 && device.constant_generation[!stage]==b);
    }
    assert(!memcmp(device.st.vs_f[5],memory+0x300,16));
    h5r_stateblock sb={0};sb.dev=&device;device.recording=&sb;
    uint64_t vs=device.constant_generation[0],ps=device.constant_generation[1];
    memset(memory+0x300,0x43,16);call(94,5,0x300,1,4);
    assert(device.constant_generation[0]==vs && sb.rec_vs_f[5]);
    assert(memcmp(device.st.vs_f[5],sb.state.vs_f[5],16));
    device.recording=NULL;stateblock_apply(&sb);
    assert(device.constant_generation[0]==vs+1 && device.constant_generation[1]==ps);
    assert(!memcmp(device.st.vs_f[5],sb.state.vs_f[5],16));
    vs=device.constant_generation[0];call(67,3,4,123,4);assert(device.constant_generation[0]==vs);
    call(67,3,7,456,4);assert(device.constant_generation[0]==vs+1 && device.constant_generation[1]==ps+1);
    memset(&sb,0,sizeof sb);sb.dev=&device;sb.rec_tss[3][22]=1;sb.state.tss[3][22]=789;
    stateblock_apply(&sb);assert(device.st.tss[3][22]==789 && device.constant_generation[0]==vs+2);
    call(16,0,0,0,2);assert(device.constant_generation[0]==vs+3);
    puts("PASS native constant hooks: real setters and stdcall epilogues, stages F/I/B, recording/capture, state-block Apply, TEXBEM, Reset and cached method VAs");
    return 0;
}
'''
        compile_probe('gles_constant_generations', harness, {
            'state.h': typedef(state, 'd3d_state'), 'stateblock.h': typedef(internal, 'h5r_stateblock'),
            'com_macro.h': com[com.index('#define COM_METHOD('):com.index('/* An unimplemented slot')],
            'setters.h': setters, 'hooks.h': hooks, 'apply.h': apply,
        }, compiler_override=COMPILER,
           extra_flags=('/clang:-Wno-unused-parameter', '/clang:-Wno-unused-function'))
        methods = re.findall(r'\bdev_\w+\b', device[device.index('static const void_fn device_methods[119]'):device.index('static void_com_class device_class')])
        expected = {94:'SetVertexShaderConstantF',96:'SetVertexShaderConstantI',98:'SetVertexShaderConstantB',
                    109:'SetPixelShaderConstantF',111:'SetPixelShaderConstantI',113:'SetPixelShaderConstantB',67:'SetTextureStageState',16:'Reset'}
        for slot, method in expected.items(): self.assertEqual(methods[slot], 'dev_' + method)
        init = function(gl, 'static int gl_init(')
        self.assertLess(init.index('memset(&G, 0'), init.index('G.constant_cache ='))
