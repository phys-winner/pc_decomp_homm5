"""Run the production lazy-stage/program path and disk cache with host GL spies."""
import unittest
import re
import sys
from test_static_tls import ROOT, compile_probe
from test_d3d_lifecycle import function

sys.path.insert(0, str(ROOT / "tools"))


# Only adapt POSIX directory enumeration to the Windows host. File contents,
# stat, reads, writes, deletion and rename all use the real host filesystem.
DIRENT = r'''
#include <io.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
struct dirent { char d_name[260]; };
typedef struct { intptr_t handle; int first; struct _finddata_t found; struct dirent entry; } DIR;
static DIR *opendir(const char *path) {
    char glob[1400]; snprintf(glob,sizeof glob,"%s/*",path);
    DIR *d=(DIR *)calloc(1,sizeof *d);
    if (!d) return NULL;
    d->handle=_findfirst(glob,&d->found); d->first=1;
    if (d->handle==-1) {free(d);return NULL;} return d;
}
static struct dirent *readdir(DIR *d) {
    if (!d->first && _findnext(d->handle,&d->found)) return NULL;
    d->first=0; strcpy(d->entry.d_name,d->found.name);return &d->entry;
}
static int closedir(DIR *d) {int rc=_findclose(d->handle);free(d);return rc;}
'''

HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <direct.h>
#include <io.h>
#include <process.h>
#include <sys/stat.h>
#define S_ISREG(mode) (((mode)&_S_IFMT)==_S_IFREG)
#define strdup _strdup
static int cache_mkdir(const char *p,int mode) {(void)mode;return _mkdir(p);}
#define mkdir cache_mkdir
typedef unsigned GLuint;
typedef unsigned GLenum;
typedef int GLint;
typedef int GLsizei;
enum {GL_VENDOR=1,GL_RENDERER,GL_VERSION,GL_NUM_PROGRAM_BINARY_FORMATS,
 GL_VERTEX_SHADER,GL_FRAGMENT_SHADER,GL_COMPILE_STATUS,GL_LINK_STATUS,
 GL_PROGRAM_BINARY_LENGTH,GL_PROGRAM_BINARY_RETRIEVABLE_HINT,GL_TRUE};
static int test_formats=1, reject_binary, fail_compile, fail_link;
static int compiles, links, binary_loads, binary_stores, hints, deletes;
static unsigned next_name=1;
static int loaded[4096];
static const char *renderer="Mali-test";
static char test_root[1024], userdata[1024];
static const char *void_cache_dir(void) {return test_root;}
static const char *void_data_dir(void) {return userdata;}
static void void_blocking_begin(void) {}
static void void_blocking_end(void) {}
#define LOGGL(...) ((void)0)
static int void_verbose;
enum { VOID_PERF_PROGRAM_LINK = 5 };
#define void_perf_now_ns() 0ull
#define void_perf_add(kind, ns, bytes) ((void)(ns))
static const unsigned char *glGetString(GLenum type) {
 return (const unsigned char *)(type==GL_RENDERER?renderer:type==GL_VENDOR?"ARM":"OpenGL ES test");
}
static void glGetIntegerv(GLenum type,GLint *v) {assert(type==GL_NUM_PROGRAM_BINARY_FORMATS);*v=test_formats;}
static GLenum glGetError(void) {return 0;}
static GLuint glCreateProgram(void) {return next_name++;}
static GLuint glCreateShader(GLenum type) {(void)type;return next_name++;}
static void glShaderSource(GLuint p,int n,const char **src,const int *size) {
 (void)p;(void)size;assert(n==1 && *src && **src);
}
static void glCompileShader(GLuint p) {(void)p;++compiles;}
static void glGetShaderiv(GLuint p,GLenum q,GLint *v) {(void)p;assert(q==GL_COMPILE_STATUS);*v=!fail_compile;}
static void glGetShaderInfoLog(GLuint p,int size,int *n,char *s) {(void)p;(void)size;(void)n;*s=0;}
static void glDeleteShader(GLuint p) {(void)p;}
static void glAttachShader(GLuint p,GLuint s) {assert(p && s);}
static void glProgramParameteri(GLuint p,GLenum q,GLint v) {
 assert(p && q==GL_PROGRAM_BINARY_RETRIEVABLE_HINT && v==GL_TRUE);++hints;
}
static void glLinkProgram(GLuint p) {assert(p);++links;}
static void glGetProgramiv(GLuint p,GLenum q,GLint *v) {
 if(q==GL_PROGRAM_BINARY_LENGTH)*v=8;
 else {assert(q==GL_LINK_STATUS);*v=loaded[p]?!reject_binary:!fail_link;}
}
static void glGetProgramInfoLog(GLuint p,int size,int *n,char *s) {(void)p;(void)size;(void)n;*s=0;}
static void glDeleteProgram(GLuint p) {assert(p);++deletes;}
static void glProgramBinary(GLuint p,GLenum format,const void *bytes,GLsizei n) {
 assert(format==77 && n==8 && !memcmp(bytes,"binary!!",8));loaded[p]=1;++binary_loads;
}
static void glGetProgramBinary(GLuint p,GLsizei cap,GLsizei *n,GLenum *format,void *bytes) {
 assert(p && cap==8);*n=8;*format=77;memcpy(bytes,"binary!!",8);++binary_stores;
}
#include "cache.h"
typedef struct { const char *name,*text; } h5r_lib_shader;
typedef struct { unsigned gles; } h5r_lib_builtin;
static struct { h5r_lib_builtin builtins[2]; const char *text; } h5r_shader_library={{{0},{0}},"ff"};
enum {H5R_BUILTIN_FF_PS=1,H5R_BUILTIN_FF_VS=0};
typedef struct {uint8_t vs[96],ps[96];unsigned vs_hash,ps_hash;} FF;
typedef struct {const h5r_lib_shader *vs,*ps;FF ff;unsigned alpha_func,fog,fog_depth,ui_filter;} h5r_draw;
typedef struct {int unused;} h5r_device;
/*TYPES*/
static struct {gl_stage *stages[256];gl_program *programs[256];unsigned next_uid;int simulate_black;uint64_t frame;} G;
static int h5r_trace_frame;
static uint64_t test_clock(void) {static uint64_t n;return ++n;}
#define H5GL_NOW_NS test_clock
#include "timing.h"
static int h5q_active;
static h5gl_timing_args queued_timing;
static void (*queued_timing_run)(void *);
static void *h5q_begin(void (*run)(void *), size_t size) {
 assert(size==sizeof queued_timing);queued_timing_run=run;return &queued_timing;
}
static void h5q_end(void *data,int sync) {assert(sync);queued_timing_run(data);}
static uint64_t h5r_decode_modes(h5r_device *d,const h5r_lib_shader *s,int pixel,uint8_t modes[16]) {
 (void)d;(void)s;(void)pixel;memset(modes,0,16);return 0;
}
static int h5r_ff_valid(const FF *ff,int pixel) {(void)ff;(void)pixel;return 1;}
static void h5r_ff_defines(const FF *ff,int pixel,char *out,size_t cap) {(void)ff;(void)pixel;(void)cap;*out=0;}
static void h5r_shader_defines(char *out,size_t cap,int pixel,const uint8_t *modes,unsigned a,unsigned f,unsigned z,unsigned u) {
 (void)pixel;(void)modes;snprintf(out,cap,"%u %u %u %u",a,f,z,u);
}
static char *h5r_gles_program_text(const char *body,const char *defs) {
 size_t n=strlen(body)+strlen(defs)+2;char *s=(char *)malloc(n);snprintf(s,n,"%s\n%s",body,defs);return s;
}
/*PROGRAMS*/
/*LINK_PROGRAM*/
static void reset_programs(void) {
 for(unsigned i=0;i<256;++i) {
  gl_stage *s=G.stages[i];while(s){gl_stage *next=s->next;free(s->source);free(s);s=next;}
  gl_program *p=G.programs[i];while(p){gl_program *next=p->next;free(p);p=next;}
 }
 memset(&G,0,sizeof G);
}
static void new_process(void) {reset_programs();memset(&h5pc,0,sizeof h5pc);h5pc_init();}
static void write_file(const char *path,const char *text) {
 FILE *f=fopen(path,"wb");assert(f);assert(fwrite(text,1,strlen(text),f)==strlen(text));assert(!fclose(f));
}
// What map_warmup_native.c is told: how many programs a later start will find, -1 when they are not all kept.
static int kept(uint64_t *driver) {
 uint64_t mark=0,amount=0;const char *folder=h5r_gl_programs_kept(&mark,&amount);
 if(driver) *driver=mark;
 if(folder) assert(folder==h5pc.dir);
 return folder?(int)amount:-1;
}
int main(void) {
 uint64_t driver,driver2;
 char base[900],path[1200],flag[1200],other[1200];
 const char *tmp=getenv("TEMP");assert(tmp);
 snprintf(base,sizeof base,"%s/h5pc-test-%ld",tmp,(long)_getpid());assert(!_mkdir(base));
 snprintf(test_root,sizeof test_root,"%s/gl",base);assert(!_mkdir(test_root));
 snprintf(userdata,sizeof userdata,"%s/userdata",base);assert(!_mkdir(userdata));
 h5r_lib_shader vs={"vs","vertex"},ps={"ps","pixel"};
 h5r_draw draw={0};draw.vs=&vs;draw.ps=&ps;h5r_device d={0};
 new_process();assert(h5pc.enabled && h5pc.entries==0);assert(kept(&driver)==0);
 assert(program_get(&d,&draw));assert(compiles==2 && links==1 && hints==1 && binary_stores==1 && h5pc.stores==1);assert(kept(&driver2)==1 && driver2==driver);
 gl_stage *v=stage_get(0,&vs,0,NULL,0,&draw,NULL),*p=stage_get(1,&ps,0,NULL,0,&draw,NULL);
 h5pc_hash key=h5pc_key(v->source,p->source);h5pc_path(key,path);assert(!_access(path,0));
 assert(program_get(&d,&draw));assert(compiles==2 && links==1);
 new_process();assert(h5pc.entries==1);assert(program_get(&d,&draw));
 assert(binary_loads==1 && compiles==2 && links==1 && h5pc.hits==1);assert(kept(&driver2)==1 && driver2==driver);
 // Anything else in the folder is not a program.
 snprintf(flag,sizeof flag,"%s/map-warmup.txt",h5pc.dir);write_file(flag,"x");
 snprintf(other,sizeof other,"%s/h5r-1.bin.77.tmp",h5pc.dir);write_file(other,"x");
 assert(kept(NULL)==1);assert(!_unlink(flag) && !_unlink(other));
 puts("PASS store after link; persistent hit skips shader compilation and linking");
 // Driver rejection deletes its file before compile fallback. Fail the compile
 // to keep the deletion visible rather than immediately replacing the file.
 new_process();reject_binary=1;fail_compile=1;assert(!program_get(&d,&draw));
 assert(_access(path,0) && deletes==1 && h5pc.failures==1);assert(kept(NULL)==-1);
 reject_binary=0;fail_compile=0;new_process();assert(program_get(&d,&draw));
 write_file(path,"corrupt");new_process();fail_compile=1;
 int loads=binary_loads;assert(!program_get(&d,&draw));assert(_access(path,0) && binary_loads==loads);
 fail_compile=0;new_process();assert(program_get(&d,&draw));
 // Valid header, corrupted payload: checksum rejects it before the driver.
 FILE *f=fopen(path,"r+b");assert(f);assert(!fseek(f,(long)sizeof(h5pc_header),SEEK_SET));fputc('X',f);fclose(f);
 new_process();assert(program_get(&d,&draw));assert(h5pc.failures==1 && h5pc.stores==1);assert(kept(NULL)==-1);
 puts("PASS rejected/truncated/corrupt binaries delete and fall back");
 h5pc_hash before=key;renderer="PowerVR-test";new_process();
 v=stage_get(0,&vs,0,NULL,0,&draw,NULL);p=stage_get(1,&ps,0,NULL,0,&draw,NULL);
 key=h5pc_key(v->source,p->source);assert(key.a!=before.a || key.b!=before.b);
 assert(program_get(&d,&draw));assert(h5pc.misses==1 && h5pc.stores==1);assert(kept(&driver2)==2 && driver2!=driver);
 h5pc_path(key,other);assert(!_unlink(other));
 puts("PASS renderer identity changes program key");
 // Sources and the simulate-black replacement also determine the key.
 h5pc_hash changed=h5pc_key("different vertex",p->source);assert(changed.a!=key.a || changed.b!=key.b);
 G.simulate_black=1;assert(strstr(program_source(GL_FRAGMENT_SHADER,"#version 310 es\noriginal"),"h5r_black"));G.simulate_black=0;
 snprintf(flag,sizeof flag,"%s/gl-program-cache-off",userdata);write_file(flag,"");new_process();assert(!h5pc.enabled);assert(kept(NULL)==-1);
 assert(!_unlink(flag));h5pc_init();assert(!h5pc.enabled); // once per process
 new_process();assert(h5pc.enabled);test_formats=0;new_process();assert(!h5pc.enabled);
 int stores=binary_stores;assert(program_get(&d,&draw));assert(binary_stores==stores);
 test_formats=1;new_process();
 // A sparse file fills the budget without allocating 32 MiB in the probe.
 snprintf(other,sizeof other,"%s/budget",h5pc.dir);f=fopen(other,"wb");assert(f);
 assert(!fseek(f,(long)H5PC_LIMIT-1,SEEK_SET));fputc(0,f);fclose(f);
 assert(program_get(&d,&draw));assert(h5pc.stores==0);assert(kept(NULL)==-1);assert(!_unlink(other));
 // Builtin programs share the same lookup; their callers still set uniforms.
 GLuint builtin=link_program("builtin-vs","builtin-ps");assert(builtin);
 int compiled=compiles;links=0;assert(link_program("builtin-vs","builtin-ps"));assert(compiles==compiled && !links);
 key=h5pc_key("builtin-vs","builtin-ps");h5pc_path(key,other);assert(!_unlink(other));
 h5pc_report();reset_programs();assert(!_unlink(path));
 assert(!_rmdir(h5pc.dir));assert(!_rmdir(test_root));assert(!_rmdir(userdata));assert(!_rmdir(base));
 puts("PASS opt-out, unsupported drivers, size cap and builtin hit path");
 return 0;
}
'''


class GlesProgramCacheTest(unittest.TestCase):
    def test_submit_routing(self):
        source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        cache = (ROOT / 'android/render/h5r_gl_program_cache.h').read_text(encoding='utf8')
        proxies = (ROOT / 'android/render/h5r_gles_submit.h').read_text(encoding='utf8')
        self.assertLess(source.index('#include "h5r_gles_submit.h"'),
                        source.index('#include "h5r_gl_program_cache.h"'))
        calls = set(re.findall(r'\b(gl[A-Z]\w*)\s*\(', cache))
        wrapped = set(re.findall(r'^#define (gl[A-Z]\w*) h5q_', proxies, re.M))
        self.assertFalse(calls - wrapped)
        # Both pointers must remain live until the worker replies; the normal
        # generator detects them as synchronous pointer-bearing operations.
        for name in ('glProgramBinary', 'glGetProgramBinary'):
            wrapper = function(proxies, 'static void h5q_' + name + '(')
            self.assertIn('h5q_end(p, 1);', wrapper)

    def test_program_cache(self):
        self.program_cache(False)

    def test_legacy_program_cache(self):
        self.program_cache(True)

    def program_cache(self, legacy):
        source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        if legacy:
            from port_patches import legacy_ui_branch
            source = legacy_ui_branch(source.encode(), True).decode()
        types = source[source.index('typedef struct gl_stage {'):source.index('typedef struct gl_query')]
        programs = source[source.index('static const char *program_source('):source.index('/* ------------------------------------------------------------- uniforms */')]
        harness = HARNESS.replace('/*TYPES*/', types).replace('/*PROGRAMS*/', programs)
        harness = harness.replace('/*LINK_PROGRAM*/', function(source, 'static GLuint link_program('))
        compile_probe('gles_program_cache_legacy' if legacy else 'gles_program_cache', harness, {
            'timing.h': (ROOT / 'android/render/h5r_gles_timing.h').read_text(encoding='utf8'),
            'cache.h': (ROOT / 'android/render/h5r_gl_program_cache.h').read_text(encoding='utf8'),
            'dirent.h': DIRENT,
            'unistd.h': '#include <io.h>\n#include <process.h>\n#define access _access\n#define unlink _unlink\n#define getpid _getpid\n#define F_OK 0\n',
        }, extra_flags=('/I' + str(ROOT / ('build/tests/gles_program_cache_legacy' if legacy else 'build/tests/gles_program_cache')),))


if __name__ == '__main__':
    unittest.main()
