"""Focused production GLSL 300 generation, binding, addressing and host-driver probes.

No generated/ writes, engine builds or device use. ANGLE is a host compiler /
D3D execution witness, never an older Android GPU admission witness.
"""
import ast
import ctypes as C
import json
import math
from pathlib import Path
import re
import subprocess
import sys
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe
from test_legacy_shaders import Angle

sys.path.insert(0, str(ROOT / "tools"))
import build_shaderlib as shaderlib

OUT = ROOT / "build/tests/gles30"
RENDER = ROOT / "android/render"


def literals(source):
    return "".join(ast.literal_eval(s) for s in re.findall(r'"(?:\\.|[^"\\])*"', source))


def shadow_helper():
    source = (RENDER / "h5r_translate.c").read_text()
    part = source[source.index('    const char *helper =', source.index('static char *fix_color_shadow(')):]
    return literals(part[:part.index('    char *with_helper')])


def definitions(groups, values=None):
    entries = {name: 0 for group in groups for _, name in shaderlib.spec_lists()[group]}
    entries.update(values or {})
    return "".join(f"#define {name} {value}\n" for name, value in entries.items())


def link(angle, vertex, fragment):
    gl = angle.gl
    vs = angle.compile(vertex.encode(), 0x8B31)
    fs = angle.compile(fragment.encode(), 0x8B30)
    program = gl.glCreateProgram()
    gl.glAttachShader(program, vs)
    gl.glAttachShader(program, fs)
    gl.glLinkProgram(program)
    ok = C.c_int()
    gl.glGetProgramiv(program, 0x8B82, C.byref(ok))
    if not ok.value:
        log = C.create_string_buffer(32768)
        gl.glGetProgramInfoLog(program, len(log), None, log)
        raise AssertionError(log.value.decode())
    gl.glDeleteShader(vs)
    gl.glDeleteShader(fs)
    return program


class ProfileFunctionsTest(unittest.TestCase):
    def test_production_filter_metadata_excludes_vulkan_only_programs(self):
        # Execute the real production builtin-construction loop without running
        # the builder's EXE scan, writes or SPIR-V subprocesses.
        tree = ast.parse(Path(shaderlib.__file__).read_text())
        loop = next(node for node in ast.walk(tree) if isinstance(node,ast.For)
                    and isinstance(node.iter,ast.Call) and isinstance(node.iter.func,ast.Attribute)
                    and isinstance(node.iter.func.value,ast.Call)
                    and isinstance(node.iter.func.value.func,ast.Name)
                    and node.iter.func.value.func.id=='filter_sources')
        namespace = {'filter_sources':shaderlib.filter_sources, 'work':[], 'builtins':{}, 'spv_dir':OUT}
        exec(compile(ast.Module(body=[loop],type_ignores=[]),shaderlib.__file__,'exec'),namespace)
        builtins = namespace['builtins']
        active = {entry['name'] for entry in builtins.values() if entry['gles'] is not None}
        self.assertEqual(active, {'filter.vert','filter_cubic.frag','filter_easu.frag','filter_rcas.frag'})
        self.assertIsNone(builtins['depth_copy_ms']['gles'])
        self.assertEqual(len(namespace['work']),len(shaderlib.filter_sources()))
        self.assertTrue(any('sampler2DMS' in job[1] for job in namespace['work']))

    def test_real_postlink_bindings_inactive_and_program_cache(self):
        source = (RENDER / "h5r_gles.c").read_text()
        production = function(source, 'static void bind_program_300(')
        production += function(source, 'static void shadow_address(')
        harness = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
typedef unsigned GLuint; typedef int GLint;
#define GL_INVALID_INDEX (~0u)
static struct {int gles_minor; GLuint cur_program;} G;
static unsigned current,uses,block_calls,uniforms;
typedef struct {int unused;} h5r_device;
typedef struct {GLint shadow_wrap_loc;} gl_program;
static uint32_t sampler_states[14];
static const uint32_t *h5r_stage_states(h5r_device *d,unsigned stage,uint32_t *scratch) {
 (void)d;(void)scratch;assert(stage==1);return sampler_states;
}
static void glUniform2i(GLint loc,GLint u,GLint v) {assert(current==91 && loc==53&&u==2&&v==1);++uniforms;}
static GLuint glGetUniformBlockIndex(GLuint p,const char *name) {
 assert(p==77);
 const char *names[]={"H5R_VS_CONST","H5R_PS_CONST","H5R_FF","H5R_PORT","H5R_ROUTE"};
 for(unsigned i=0;i<5;++i) if(!strcmp(name,names[i])) return i==2 ? GL_INVALID_INDEX : i+10;
 assert(0);return GL_INVALID_INDEX;
}
static void glUniformBlockBinding(GLuint p,GLuint i,GLuint b) {
 assert(p==77 && ((i==10&&b==0)||(i==11&&b==1)||(i==13&&b==3)||(i==14&&b==0)));++block_calls;
}
static void glUseProgram(GLuint p) {current=p;++uses;}
static GLint glGetUniformLocation(GLuint p,const char *name) {
 assert(p==77);
 if(!strcmp(name,"ps_s0"))return 100;
 if(!strcmp(name,"ps_s15"))return 101;
 if(!strcmp(name,"vs_s0"))return 102;
 if(!strcmp(name,"vs_s3"))return 103;
 if(!strcmp(name,"ff_2d0"))return 104;
 if(!strcmp(name,"ff_cube1"))return 105;
 if(!strcmp(name,"ff_vol7"))return 106;
 return -1;
}
static void glUniform1i(GLint loc,GLint unit) {
 const int want[]={4,19,20,23,4,5,11};
 assert(current==77 && loc>=100 && loc<=106 && unit==want[loc-100]);++uniforms;
}
#include "production.h"
int main(void) {
 G.gles_minor=0;G.cur_program=current=91;bind_program_300(77);
 assert(current==91 && G.cur_program==91 && uses==2 && block_calls==4 && uniforms==7);
 G.cur_program=current=0;bind_program_300(77);assert(!current && !G.cur_program);
 G.gles_minor=1;unsigned before=uses;bind_program_300(77);assert(uses==before);
 G.gles_minor=2;bind_program_300(77);assert(uses==before);
 G.cur_program=current=91;gl_program shadow={53};sampler_states[1]=2;sampler_states[2]=99;
 unsigned before_uniforms=uniforms;shadow_address(NULL,&shadow);assert(uniforms==before_uniforms+1);
 shadow.shadow_wrap_loc=-1;shadow_address(NULL,&shadow);assert(uniforms==before_uniforms+1);
 puts("PASS actual 300 link bindings, inactive reflection, 310/320 no-op, wrap-state upload and program restoration");return 0;
}
"""
        compile_probe("gles30-bindings", harness, {"production.h": production})

    def test_real_egl_fallback_and_profile_cap(self):
        source = (RENDER / "h5r_gles.c").read_text()
        start = source.index('    char profile_prop[92]')
        selected = source[start:source.index('    if (!G.context)', start)]
        harness = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef int EGLint;
enum {EGL_CONTEXT_MAJOR_VERSION=1,EGL_CONTEXT_MINOR_VERSION=2,EGL_NONE=3,EGL_NO_CONTEXT=0,F_OK=0};
static struct {int display,config,context,gles_minor;} G;
static const char *prop="",*submit_dir="/userdata";
static int marker,available,calls,requested[3];
static int __system_property_get(const char *n,char *v) {assert(!strcmp(n,"debug.homm5.gles_profile"));strcpy(v,prop);return (int)strlen(v);}
static int access(const char *p,int mode) {assert(!strcmp(p,"/userdata/gles-profile-300")&&mode==F_OK);return marker?0:-1;}
static int eglCreateContext(int d,int cfg,int share,const EGLint *a) {
 (void)d;(void)cfg;assert(!share && a[0]==1&&a[1]==3&&a[2]==2&&a[4]==3);
 requested[calls++]=a[3];return a[3]<=available;
}
static void select_profile(void) {
 G.context=0;G.gles_minor=-1;calls=0;
 /* SELECT */
}
int main(void) {
 available=2;select_profile();assert(calls==1&&requested[0]==2&&G.gles_minor==2);
 available=1;select_profile();assert(calls==2&&requested[1]==1&&G.gles_minor==1);
 available=0;select_profile();assert(calls==3&&requested[2]==0&&G.gles_minor==0);
 available=2;prop="300";select_profile();assert(calls==1&&requested[0]==0&&G.gles_minor==0);
 prop="invalid";select_profile();assert(calls==1&&G.gles_minor==2);
 marker=1;select_profile();assert(calls==1&&G.gles_minor==0);
 marker=0;submit_dir=NULL;select_profile();assert(calls==1&&G.gles_minor==2);
 puts("PASS real EGL 3.2/3.1/3.0 fallback and strict 300 profile cap");return 0;
}
""".replace('/* SELECT */', selected)
        compile_probe("gles30-context", harness, {})

    def test_production_version_builder(self):
        production = function((RENDER / "h5r_draw.c").read_text(), 'char *h5r_gles_program_text(')
        harness = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "production.h"
int main(void) {
 for(int p=0;p<=2;++p) {
  char *s=h5r_gles_program_text("BODY","#define VARIANT 7\n",p);
  assert(!strcmp(s,p==0?"#version 300 es\n#define VARIANT 7\nBODY":"#version 310 es\n#define VARIANT 7\nBODY"));free(s);
 }
 puts("PASS real source builder keeps 3.2/3.1 GLSL 310 and selects GLSL 300");return 0;
}
"""
        compile_probe("gles30-source-version", harness, {"production.h": production})


class ShaderCompile300Test(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        OUT.mkdir(parents=True, exist_ok=True)
        cls.saved_config = {name: getattr(shaderlib,name) for name in
                            ('EDITION','EXE','OUT_DIR','WORK','LIBRARY','VARIANTS','TOOL_DIR')}
        cls.addClassCleanup(lambda: [setattr(shaderlib,name,value) for name,value in cls.saved_config.items()])
        shaderlib.TOOL_DIR = OUT / "host"
        shaderlib.WORK = OUT
        cls.tool = shaderlib.build_tool()
        cls.ui = shaderlib.ui_filter_text(cls.tool)
        cls.angle = Angle()

    def test_reachable_builtins_and_fixed_function_variants_compile_and_link(self):
        gl = self.angle.gl
        for version in (300, 310):
            for ui in (0, 1, 2, 3, 4, 11):
                values = {"FF_UI_FILTER": ui, "FF_STAGES": 8, "FF_ADD_SPECULAR": 1,
                          "FF_ALPHA_FUNC": 5, "FF_FOG": 2}
                for i in range(8):
                    values.update({f"FF_TEX_{i}": 1, f"FF_KIND_{i}": i % 3,
                                   f"FF_COP_{i}": 4, f"FF_AOP_{i}": 4})
                vertex = f"#version {version} es\n" + definitions(['in', 'ff_vs'], {"FF_LIGHTING": 1,"FF_NORMAL": 1,"FF_FOG_COORD": 2})
                vertex += shaderlib.gles_source((RENDER / 'shaders/ff.vert').read_text())
                fragment = f"#version {version} es\n" + definitions(['ff_ps'], values)
                fragment += shaderlib.gles_source((RENDER / 'shaders/ff.frag').read_text().replace('#pragma h5r_ui_filter\n', self.ui))
                program = link(self.angle, vertex, fragment)
                gl.glDeleteProgram(program)
            sources = [shaderlib.gles_source((RENDER / f'shaders/route.{stage}').read_text()) for stage in ('vert','frag')]
            program = link(self.angle, *[f'#version {version} es\n'+s for s in sources])
            gl.glDeleteProgram(program)
            filters = shaderlib.filter_sources()
            for name in ('filter_cubic.frag','filter_easu.frag','filter_rcas.frag'):
                program = link(self.angle, f'#version {version} es\n'+filters['filter.vert'][1],
                               f'#version {version} es\n'+filters[name][1])
                gl.glDeleteProgram(program)
        # Compile the exact gamma sources embedded in GLES, independently of profile.
        gamma = function((RENDER / 'h5r_gles.c').read_text(), 'static int gamma_present(')
        vs = literals(gamma[gamma.index('static const char *vs_src ='):gamma.index('static const char *fs_src =')])
        fs = literals(gamma[gamma.index('static const char *fs_src ='):gamma.index('        GLuint prog =')])
        program = link(self.angle, vs, fs)
        gl.glDeleteProgram(program)
        # Negative control: merely changing a raw GLSL 310 binding shader's version is rejected.
        with self.assertRaises(AssertionError):
            self.angle.compile(b'#version 300 es\nprecision highp float;layout(binding=4) uniform sampler2D ps_s0;out vec4 color;void main(){color=texture(ps_s0,vec2(0.5));}')

    def test_all_editions_real_translator_bodies_compile(self):
        summary = {}
        for edition in ('toe', 'vanilla', 'hof'):
            shaderlib.configure(edition)
            shaderlib.WORK = OUT / edition
            shaderlib.WORK.mkdir(exist_ok=True)
            data = shaderlib.EXE.read_bytes()
            view = memoryview(data)
            blobs = []
            for section, va, raw, size in shaderlib.pe_sections(data):
                end = raw + size
                covered = raw
                for match in re.finditer(rb"[\x00-\x04][\x01-\x03][\xfe\xff]\xff", data[raw:end]):
                    off = raw + match.start()
                    if off < covered or off % 4:
                        continue
                    size = shaderlib.bytecode_size(view[:end], off)
                    if size < 12:
                        continue
                    blobs.append({'pixel': data[off+2] == 255, 'va': va + off - raw, 'code': data[off:off+size]})
                    covered = off + size
            jobs, seen = [], set()
            for blob in blobs:
                key = (blob['pixel'], shaderlib.fnv64(blob['code']))
                if key in seen:
                    continue
                seen.add(key)
                path = shaderlib.WORK / f"{blob['va']:08x}.bin"
                path.write_bytes(blob['code'])
                jobs.append((blob['pixel'], 0, path))
            records = shaderlib.translate(self.tool, jobs, 'translated')
            # SM1 texm shaders can require a cube map; exercise that real variant.
            retries = [job for job,record in zip(jobs,records) if 'error' in record and job[0] and job[2].read_bytes()[1]==1]
            variants = []
            configured = json.loads(shaderlib.VARIANTS.read_text()).get('ps_1_x', []) if shaderlib.VARIANTS.exists() else []
            for job,record in zip(jobs,records):
                if 'error' in record or not record['pixel'] or record['major']!=1:
                    continue
                h = shaderlib.fnv64(job[2].read_bytes())
                maps = shaderlib.sampler_maps(record, [int(row['types'],16) for row in configured if int(row['hash'],16)==h])
                variants += [(job[0],types,job[2]) for types in sorted(maps) if types]
            variants += [(p,0x5555,path) for p,_,path in retries]
            extra = shaderlib.translate(self.tool, variants, 'variants') if variants else []
            errors = [r for r in records if 'error' in r and r['path'] not in {str(j[2]) for j in retries}]
            # The production build probes impossible cube variants too; these
            # must stay rejected rather than hiding a sampler type mismatch.
            rejected = [r for r in extra if 'error' in r]
            self.assertTrue(all(r['error']=='TEXM3X2TEX needs a 2D sampler' for r in rejected), rejected)
            self.assertFalse(errors, errors[:2])
            records = [r for r in records if 'error' not in r] + [r for r in extra if 'error' not in r]
            for i, record in enumerate(records):
                groups = ['ps'] if record['pixel'] else ['in','vs']
                defs = definitions(groups)
                # Same body is used by H5R_DEVICE_TRANSLATOR and offline shaderc.
                for version in (300,310):
                    text = f'#version {version} es\n' + defs + record['glsl']
                    try:
                        obj = self.angle.compile(text.encode(), 0x8B30 if record['pixel'] else 0x8B31)
                        self.angle.gl.glDeleteShader(obj)
                    except AssertionError:
                        (OUT / f'{edition}-failed-{i}-{version}.glsl').write_text(text)
                        raise
            summary[edition] = {'compiled_300': len(records), 'compiled_310': len(records), 'pcf': sum(r['shadow_pcf'] for r in records), 'invalid_cube_variants_rejected': len(rejected)}
            print('GLSL300', edition, summary[edition], flush=True)
        (OUT / 'all-editions.json').write_text(json.dumps(summary, indent=2))

    def test_runtime_mods_entry_matches_offline_bodies(self):
        # Link the actual H5R_DEVICE_TRANSLATOR runtime entry to the same
        # translator/MojoShader objects used by shaderc. No engine build.
        source = (RENDER / 'h5r_shaderlib.c').read_text()
        entry = function(source, 'static rt_shader *runtime_entry(')
        harness = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "h5r_shaderlib.h"
#include "h5r_translate.h"
typedef int pthread_mutex_t;
static void pthread_mutex_lock(pthread_mutex_t *p){(void)p;}
static void pthread_mutex_unlock(pthread_mutex_t *p){(void)p;}
static uint64_t h5r_now_ns(void){return 1;}
#define H5R_LOG(...) ((void)0)
typedef struct rt_shader {h5r_lib_shader lib;struct rt_shader *next;} rt_shader;
static rt_shader *rt_shaders;
static pthread_mutex_t rt_lock;
int void_mojoshader_texm_semantics(void){return 1;}
/* ENTRY */
static char *read_file(const char *path,uint32_t *size) {
 FILE *f=fopen(path,"rb");assert(f);fseek(f,0,SEEK_END);*size=(uint32_t)ftell(f);rewind(f);
 char *s=calloc((size_t)*size+1,1);assert(s&&fread(s,1,*size,f)==*size);fclose(f);return s;
}
int main(int argc,char **argv){
 assert(argc==5);uint32_t n=0,m=0;uint8_t *code=(uint8_t *)read_file(argv[3],&n);char *expected=read_file(argv[4],&m);
 int pixel=atoi(argv[1]);unsigned types=(unsigned)strtoul(argv[2],NULL,16);
 rt_shader *r=runtime_entry(pixel,code,n,123,types);assert(r&&r->lib.runtime&&r->lib.text);
 assert(strlen(r->lib.text)==m&&!memcmp(r->lib.text,expected,m));assert(!r->lib.spirv);
 assert(runtime_entry(pixel,code,n,123,types)==r);
 assert(strstr(r->lib.text,"H5R_BLOCK(")&&strstr(r->lib.text,"#if __VERSION__ >= 310"));
 puts("PASS actual mods runtime_entry matches offline translation and cache");return 0;
}
""".replace('/* ENTRY */',entry)
        path = OUT / 'runtime_entry.c'
        path.write_text(harness)
        obj,exe=OUT/'runtime_entry.obj',OUT/'runtime_entry.exe'
        env,linker=shaderlib.host_environment()
        command=[str(shaderlib.CLANG_CL),'/nologo','/W0','/std:c11','/D_CRT_SECURE_NO_WARNINGS',
                 '/I'+str(RENDER),'/c',str(path),'/Fo'+str(obj)]
        result=subprocess.run(command,env=env,capture_output=True,text=True)
        self.assertEqual(result.returncode,0,result.stdout+result.stderr)
        objects=[str(p) for p in (OUT/'host').glob('*.obj') if p.stem!='h5_shaderc']
        result=subprocess.run([str(linker),'/nologo',str(obj),*objects,'/OUT:'+str(exe)],env=env,capture_output=True,text=True)
        self.assertEqual(result.returncode,0,result.stdout+result.stderr)
        # Independent test invocation still prepares its own real EXE bytecode.
        for edition in ('toe','vanilla','hof'):
            folder=OUT/edition
            if not (folder/'translated.json').exists():
                self.test_all_editions_real_translator_bodies_compile()
            rows=json.loads((folder/'translated.json').read_text())
            selected=[next(r for r in rows if not r.get('pixel',1) and 'error' not in r),
                      next(r for r in rows if r.get('pixel') and r.get('major')==1),
                      next(r for r in rows if r.get('shadow_pcf'))]
            variants=json.loads((folder/'variants.json').read_text())
            selected.append(next(r for r in variants if 'error' not in r and r.get('pixel') and r.get('types')))
            for i,r in enumerate(selected):
                expected=folder/f'runtime-{i}.glsl'
                expected.write_text(r['glsl'],newline='\n')
                result=subprocess.run([str(exe),str(r['pixel']),format(r['types'],'x'),r['path'],str(expected)],capture_output=True,text=True)
                self.assertEqual(result.returncode,0,result.stdout+result.stderr)
        print('PASS actual mods entry: VS/PS1/PCF/cube variant for all three editions, text identity and runtime cache')

    def test_pcf_real_shader_numeric_gather_differential(self):
        angle = self.angle
        gl = angle.gl
        Angle.api(gl, 'glUniform2i', None, C.c_int, C.c_int, C.c_int)
        Angle.api(gl, 'glUniform2f', None, C.c_int, C.c_float, C.c_float)
        Angle.api(gl, 'glUniform1f', None, C.c_int, C.c_float)
        Angle.api(gl, 'glTexParameterf', None, C.c_uint, C.c_uint, C.c_float)
        vertex = 'precision highp float;void main(){vec2 p=vec2(gl_VertexID&1,gl_VertexID>>1)*2.0;gl_Position=vec4(p*2.0-1.0,0,1);}'
        common = 'precision highp float;precision highp int;uniform highp sampler2D ps_s1;uniform vec2 test_uv;uniform float reference,bias;out vec4 color;\n'
        helper = shadow_helper()
        tail = 'void main(){color=vec4(vec3(vpShadowCoverage(test_uv,reference,bias)),1);}'
        programs = [link(angle, f'#version {v} es\n'+vertex, f'#version {v} es\n'+common+helper+tail) for v in (300,310)]
        # Negative controls deliberately break edge addressing and gather order.
        clamp = helper.replace('if (mode == 3 || mode == 4)', 'if (true)')
        swap = helper.replace('base + ivec2(1,0)', 'base + ivec2(9,9)').replace(
            'base + ivec2(0,1)', 'base + ivec2(1,0)').replace('base + ivec2(9,9)', 'base + ivec2(0,1)')
        programs += [link(angle, '#version 300 es\n'+vertex, '#version 300 es\n'+common+h+tail) for h in (clamp,swap)]
        disagreements = [0,0]

        def address(i, size, mode):
            if mode in (3,4):
                return max(0,min(i,size-1))
            if mode in (2,5):
                i %= 2*size
                return min(i,2*size-1-i)
            return i % size

        def expected(size, uv, au, av, reference, bias):
            # Uniforms are highp float32, so use their actual incoming values.
            uv = [C.c_float(u).value for u in uv]
            reference,bias = C.c_float(reference).value,C.c_float(bias).value
            if size == 1:
                return 255 if bias+max(0,min(1,(31/255-reference)*4))>0.5 else 0
            p = [u*size-0.5 for u in uv]
            base = [math.floor(u) for u in p]
            f = [u-b for u,b in zip(p,base)]
            lit=[]
            for x,y in ((0,0),(1,0),(0,1),(1,1)):
                x,y=address(base[0]+x,size,au),address(base[1]+y,size,av)
                depth=((x*83+y*137+31)%256)/255
                lit.append(float(bias+max(0,min(1,(depth-reference)*4))>0.5))
            bottom=lit[0]*(1-f[0])+lit[1]*f[0]
            top=lit[2]*(1-f[0])+lit[3]*f[0]
            return round(255*(bottom*(1-f[1])+top*f[1]))
        texture = C.c_uint()
        gl.glGenTextures(1, C.byref(texture))
        gl.glActiveTexture(0x84C0)
        gl.glBindTexture(0x0DE1, texture)
        gl.glViewport(0,0,8,8)
        tested = 0
        for size in (1, 2, 3, 7):
            pixels = bytes(c for y in range(size) for x in range(size) for c in (0,0,0,(x*83+y*137+31)%256))
            gl.glTexImage2D(0x0DE1,0,0x8058,size,size,0,0x1908,0x1401,pixels)
            mip,side=0,size
            while side>1:
                mip+=1;side=max(1,side//2)
                gl.glTexImage2D(0x0DE1,mip,0x8058,side,side,0,0x1908,0x1401,bytes([0,0,0,255])*side*side)
            gl.glTexParameteri(0x0DE1,0x813D,mip) # GL_TEXTURE_MAX_LEVEL
            gl.glTexParameterf(0x0DE1,0x813A,1.0) # GL_TEXTURE_MIN_LOD: gather/fetch still use base
            for au,av in ((1,1),(3,3),(2,2),(4,5),(5,1),(1,3)):
                wrap = {1:0x2901,2:0x8370,3:0x812F,4:0x812F,5:0x8370}
                gl.glTexParameteri(0x0DE1,0x2802,wrap[au]);gl.glTexParameteri(0x0DE1,0x2803,wrap[av])
                for filtering in (0x2600,0x2601,0x2703):
                    gl.glTexParameteri(0x0DE1,0x2800,0x2600 if filtering==0x2600 else 0x2601)
                    gl.glTexParameteri(0x0DE1,0x2801,filtering)
                    coordinates=[(-1.13,0.27),(-0.02,1.02),(0,0),(0.5,0.5),(1,1),(1.17,-0.23),(0.37,0.81)]
                    if size==1:
                        coordinates.append((float('nan'),float('nan')))
                    for uv in coordinates:
                        for ref,bias in ((0.0,0.484),(0.4,0.0),(0.75,0.6)):
                            results=[]
                            for program in programs:
                                gl.glUseProgram(program)
                                gl.glUniform1i(gl.glGetUniformLocation(program,b'ps_s1'),0)
                                gl.glUniform2i(gl.glGetUniformLocation(program,b'h5r_shadow_wrap'),au,av)
                                gl.glUniform2f(gl.glGetUniformLocation(program,b'test_uv'),*uv)
                                gl.glUniform1f(gl.glGetUniformLocation(program,b'reference'),ref)
                                gl.glUniform1f(gl.glGetUniformLocation(program,b'bias'),bias)
                                gl.glDrawArrays(4,0,3)
                                pixel=(C.c_ubyte*4)();gl.glReadPixels(4,4,1,1,0x1908,0x1401,pixel)
                                results.append(tuple(pixel))
                            self.assertTrue(all(abs(a-b)<=1 for a,b in zip(results[0],results[1])), (size,au,av,filtering,uv,ref,bias,results))
                            want = expected(size,uv,au,av,ref,bias)
                            self.assertLessEqual(abs(results[0][0]-want),1,(size,uv,au,av,ref,bias,results,want))
                            for i in range(2):
                                disagreements[i] += abs(results[i+2][0]-results[1][0])>1
                            tested += 1
        self.assertEqual(gl.glGetError(),0)
        for program in programs:
            gl.glDeleteProgram(program)
        self.assertTrue(all(n>0 for n in disagreements), disagreements)
        print('PASS PCF texelFetch vs gather/CPU rendered cases', tested, 'clamp/order negative differences', disagreements)


if __name__ == '__main__':
    unittest.main()
