"""Generate the GLES driver-call proxies from the NDK prototypes; --check verifies drift."""
from pathlib import Path
import re, argparse
from android_tools import NDK as ANDROID_NDK
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--check", action="store_true")
cli_args = parser.parse_args()

WT = Path(__file__).resolve().parents[1]
NDK = ANDROID_NDK / 'toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include'
source = (WT/'android/render/h5r_gles.c').read_text()
names = sorted(set(re.findall(r'\b((?:gl|egl)[A-Z]\w*)\s*\(', source)))
headers = '\n'.join((NDK/p).read_text() for p in ('GLES3/gl32.h','EGL/egl.h'))
protos = {m[1]:(m[0].strip(),m[2].strip()) for m in re.findall(r'(?:GL_APICALL|EGLAPI)\s+(.+?)\s*(?:GL_APIENTRY|EGLAPIENTRY)\s+(\w+)\s*\(([^;]*?)\);',headers)}
core = r'''/* Single-producer driver command ring. The guest owns all renderer/guest state;
 * only GL/EGL calls execute on the worker. Pointer arguments either live until a
 * synchronous reply or are copied into the command. Persistent mapped geometry
 * is populated before Draw returns and protected by the renderer's existing fences.
 * EGL swap replies synchronously: at most the current frame is in flight. */
#include <pthread.h>
#include <stdatomic.h>
#include <assert.h>
extern int void_machine_is_owned(void);
#define H5Q_BYTES (8u << 20)
typedef struct h5q_record { uint32_t size, unused; void (*run)(void *); } h5q_record;
static uint8_t *h5q_ring;
static _Atomic uint64_t h5q_head __attribute__((aligned(128)));
static _Atomic uint64_t h5q_tail __attribute__((aligned(128)));
static uint64_t h5q_written __attribute__((aligned(128)));
static unsigned h5q_unpublished;
static _Atomic int h5q_sleeping __attribute__((aligned(128)));
static _Atomic int h5q_waiting __attribute__((aligned(128)));
static _Atomic int h5q_quit;
static int h5q_active;
static pthread_t h5q_thread;
static cpu_set_t h5q_creator_mask; /* stable until h5q_stop joins the worker */
static pthread_mutex_t h5q_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t h5q_to_worker = PTHREAD_COND_INITIALIZER;
static pthread_cond_t h5q_to_game = PTHREAD_COND_INITIALIZER;

static void h5q_wake(_Atomic int *flag, pthread_cond_t *condition)
{
    if (!atomic_load_explicit(flag, memory_order_acquire)) return;
    pthread_mutex_lock(&h5q_lock);
    pthread_cond_broadcast(condition);
    pthread_mutex_unlock(&h5q_lock);
}
static void h5q_publish(void)
{
    atomic_store_explicit(&h5q_head, h5q_written, memory_order_release);
    h5q_unpublished = 0;
    h5q_wake(&h5q_sleeping, &h5q_to_worker);
}
static void h5q_wait(uint64_t target)
{
    h5q_publish();
    if (atomic_load_explicit(&h5q_tail, memory_order_acquire) >= target) return;
    for (int n = 0; n < 2000; ++n) {
        if (atomic_load_explicit(&h5q_tail, memory_order_acquire) >= target) return;
#if defined(__aarch64__)
        __asm__ volatile("yield" ::: "memory");
#endif
    }
    int release = void_machine_is_owned();
    if (release) void_blocking_begin();
    pthread_mutex_lock(&h5q_lock);
    atomic_store(&h5q_waiting, 1);
    while (atomic_load_explicit(&h5q_tail, memory_order_acquire) < target)
        pthread_cond_wait(&h5q_to_game, &h5q_lock);
    atomic_store(&h5q_waiting, 0);
    pthread_mutex_unlock(&h5q_lock);
    if (release) void_blocking_end();
}
static void *h5q_worker(void *creator_mask)
{
    gles_pin_submit(creator_mask);
    pthread_setname_np(pthread_self(), "h5r-submit");
    uint64_t done = 0;
    for (;;) {
        if (done == atomic_load_explicit(&h5q_head, memory_order_acquire)) {
            pthread_mutex_lock(&h5q_lock);
            atomic_store(&h5q_sleeping, 1);
            while (done == atomic_load_explicit(&h5q_head, memory_order_acquire) && !atomic_load(&h5q_quit))
                pthread_cond_wait(&h5q_to_worker, &h5q_lock);
            atomic_store(&h5q_sleeping, 0);
            int quit = atomic_load(&h5q_quit);
            pthread_mutex_unlock(&h5q_lock);
            if (quit) break;
        }
        h5q_record *r = (h5q_record *)(h5q_ring + done % H5Q_BYTES);
        if (r->run) r->run(r + 1);
        done += r->size;
        atomic_store_explicit(&h5q_tail, done, memory_order_release);
        h5q_wake(&h5q_waiting, &h5q_to_game);
    }
    return NULL;
}
static void *h5q_begin(void (*run)(void *), size_t bytes)
{
    uint32_t size = (uint32_t)((sizeof(h5q_record) + bytes + 15u) & ~(size_t)15u);
    assert(size <= H5Q_BYTES);
    uint32_t offset = (uint32_t)(h5q_written % H5Q_BYTES);
    uint32_t pad = offset + size > H5Q_BYTES ? H5Q_BYTES - offset : 0;
    uint64_t end = h5q_written + pad + size;
    if (end - atomic_load_explicit(&h5q_tail, memory_order_acquire) > H5Q_BYTES)
        h5q_wait(end - H5Q_BYTES);
    if (pad) {
        h5q_record *wrap = (h5q_record *)(h5q_ring + offset);
        wrap->size = pad; wrap->run = NULL;
        h5q_written += pad; offset = 0;
    }
    h5q_record *r = (h5q_record *)(h5q_ring + offset);
    r->size = size; r->run = run;
    return r + 1;
}
static void h5q_end(void *payload, int reply)
{
    h5q_record *r = (h5q_record *)payload - 1;
    h5q_written += r->size;
    if (reply) h5q_wait(h5q_written);
    else if (++h5q_unpublished >= 48) h5q_publish();
}
static int h5q_start(void)
{
    if (h5q_active) return 1;
    h5q_ring = (uint8_t *)malloc(H5Q_BYTES);
    if (!h5q_ring) return 0;
    h5q_written = 0; h5q_unpublished = 0;
    atomic_store(&h5q_head, 0); atomic_store(&h5q_tail, 0); atomic_store(&h5q_quit, 0);
    if (sched_getaffinity(0, sizeof h5q_creator_mask, &h5q_creator_mask))
        CPU_ZERO(&h5q_creator_mask);
    if (pthread_create(&h5q_thread, NULL, h5q_worker, &h5q_creator_mask)) { free(h5q_ring); h5q_ring = NULL; return 0; }
    h5q_active = 1;
    return 1;
}
static void h5q_stop(void)
{
    if (!h5q_active) return;
    h5q_wait(h5q_written);
    atomic_store(&h5q_quit, 1);
    h5q_wake(&h5q_sleeping, &h5q_to_worker);
    pthread_join(h5q_thread, NULL);
    h5q_active = 0;
    free(h5q_ring); h5q_ring = NULL;
}
'''
extensions = {
    'h5q_buffer_storage': ('void','h5r_buffer_storage_fn fn, GLenum target, GLsizeiptr size, const void *data, GLbitfield flags'),
    'h5q_fb_tex_ms': ('void','h5r_fb_tex_ms_fn fn, GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level, GLsizei samples'),
    'h5q_rb_ms': ('void','h5r_rb_ms_fn fn, GLenum target, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height'),
}
protos.update(extensions)
copy_inputs = {'glInvalidateFramebuffer':('attachments','numAttachments * sizeof(GLenum)'),
               'glDrawBuffers':('bufs','n * sizeof(GLenum)'),
               'glDeleteBuffers':('buffers','n * sizeof(GLuint)'),
               'glDeleteTextures':('textures','n * sizeof(GLuint)'),
               'glDeleteFramebuffers':('framebuffers','n * sizeof(GLuint)'),
               'glDeleteRenderbuffers':('renderbuffers','n * sizeof(GLuint)'),
               'glDeleteQueries':('ids','n * sizeof(GLuint)')}
wrappers=[]; defines=[]
for name in names + list(extensions):
    ret,args = protos[name]
    declarations=[]; fields=[]
    if args != 'void':
        for arg in args.split(','):
            arg=arg.strip(); m=re.search(r'(\w+)$',arg); assert m,(name,arg)
            declarations.append(arg);fields.append(m[1])
    call_args=', '.join('p->'+f for f in fields)
    real_name='p->fn' if name in extensions else name
    actual_args=', '.join('p->'+f for f in fields if not (name in extensions and f=='fn'))
    inline_args=', '.join(f for f in fields if not (name in extensions and f=='fn'))
    inline_name='fn' if name in extensions else name
    callback = f'{real_name}({actual_args})'
    reply=name == 'glFinish' or ret != 'void' or (any('*' in arg for arg in declarations) and name not in copy_inputs and name not in ('glDrawElements','glDrawElementsBaseVertex','glVertexAttribPointer'))
    wrapper_name=name if name in extensions else 'h5q_'+name
    body=[f'typedef struct {{ {"; ".join(declarations) + ";" if declarations else "int unused;"} {ret+" result;" if ret != "void" else ""} }} h5q_args_{name};',
          f'static void h5q_run_{name}(void *data) {{ h5q_args_{name} *p = data; {"p->result = " if ret != "void" else ""}{callback}; }}',
          f'static {ret} {wrapper_name}({args})', '{',
          f'    if (!h5q_active) {{ {"return " if ret != "void" else ""}{inline_name}({inline_args}); {"return;" if ret == "void" else ""} }}']
    extra = copy_inputs.get(name)
    if extra: body += [f'    size_t extra = (size_t)({extra[1]});']
    body += [f'    h5q_args_{name} *p = h5q_begin(h5q_run_{name}, sizeof *p'+(' + extra' if extra else '')+');']
    body += [f'    p->{f} = {f};' for f in fields]
    if extra: body += [f'    if (extra) memcpy(p + 1, {extra[0]}, extra);', f'    p->{extra[0]} = (const void *)(p + 1);']
    body += [f'    h5q_end(p, {int(reply)});']
    if name == 'glFlush': body += ['    h5q_publish();']
    if ret != 'void': body += ['    return p->result;']
    body += ['}']
    wrappers.append('\n'.join(body))
    if name not in extensions: defines.append(f'#define {name} {wrapper_name}')
extra_functions = r'''
/* Diagnostic reads have no caller-visible result. Check them in command order
 * without making each render pass wait for another CPU thread's reply. */
static void h5q_run_error(void *data)
{
    GLenum e = glGetError();
    static unsigned logged;
    if (e && logged++ < 40) void_log("[h5r-gl] GL error %04X at %s", e, (const char *)data);
}
static void h5q_check_error(const char *where)
{
    size_t bytes = strlen(where) + 1;
    void *p = h5q_begin(h5q_run_error, bytes);
    memcpy(p, where, bytes);
    h5q_end(p, 0);
}
/* Texture rows are owned by the caller only through Unlock. Copy before returning,
 * then let the worker upload beside the guest. Oversize uploads keep the sync path. */
typedef struct h5q_texture {
    GLenum target, format, type;
    GLint level, x, y;
    GLsizei w, h, depth;
    uint32_t compressed, bytes;
} h5q_texture;
static void h5q_run_texture(void *data)
{
    h5q_texture *p = data;
    if (p->compressed)
        glCompressedTexSubImage2D(p->target,p->level,p->x,p->y,p->w,p->h,p->format,(GLsizei)p->bytes,p+1);
    else if (p->target == GL_TEXTURE_3D)
        glTexSubImage3D(p->target,p->level,p->x,p->y,0,p->w,p->h,p->depth,p->format,p->type,p+1);
    else glTexSubImage2D(p->target,p->level,p->x,p->y,p->w,p->h,p->format,p->type,p+1);
    GLenum e = glGetError();
    static unsigned logged;
    if (e && logged++ < 24)
        void_log("[h5r-gl] GL error %04X uploading target %04X level %d at %d,%d %dx%dx%d, format %04X type %04X, %u bytes",
            e,p->target,p->level,p->x,p->y,p->w,p->h,p->depth,p->format,p->type,p->bytes);
}
static int h5q_upload(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLsizei depth,
    GLenum format, GLenum type, int compressed, uint64_t bytes, const void *data)
{
    if (!h5q_active || !data || bytes > H5Q_BYTES - 1024u) return 0;
    h5q_texture *p = h5q_begin(h5q_run_texture, sizeof *p + (size_t)bytes);
    *p = (h5q_texture){target,format,type,level,x,y,w,h,depth,(uint32_t)compressed,(uint32_t)bytes};
    memcpy(p+1,data,(size_t)bytes);
    h5q_end(p,0);
    return 1;
}
'''
out=WT/'android/render/h5r_gles_submit.h'
text=core+'\n\n'+'\n\n'.join(wrappers)+'\n\n'+extra_functions+'\n\n'+'\n'.join(defines)+'\n'
if cli_args.check:
    if out.read_text(encoding='utf8')!=text:raise SystemExit('GLES submit proxies are stale')
    print('GLES submit proxies match',len(names),'GL/EGL calls')
else:
    out.write_text(text,encoding='utf8',newline='\n')
    print(out,len(names),'GL/EGL wrappers')
