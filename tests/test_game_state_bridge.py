"""Run the production JNI state sender through dropped callbacks and reattachment."""
import sys
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe

sys.path.insert(0, str(ROOT / "tools"))
from android_tools import TOOLCHAIN


HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#define JNIEXPORT
#define JNICALL
#define JNI_VERSION_1_6 0x10006
#define JNI_EDETACHED -2
#define JNI_OK 0
#define JNI_TRUE 1
#define JNI_FALSE 0
typedef int jint;
typedef unsigned char jboolean;
typedef void *jobject, *jclass, *jstring, *jmethodID;
typedef const struct EnvFunctions *JNIEnv;
typedef const struct VMFunctions *JavaVM;
struct EnvFunctions {
    jmethodID (*GetStaticMethodID)(JNIEnv *, jclass, const char *, const char *);
    void (*CallStaticVoidMethod)(JNIEnv *, jclass, jmethodID, ...);
    int (*ExceptionCheck)(JNIEnv *);
    void (*ExceptionClear)(JNIEnv *);
};
struct VMFunctions {
    int (*GetEnv)(JavaVM *, void **, jint);
    int (*AttachCurrentThread)(JavaVM *, JNIEnv **, void *);
    int (*DetachCurrentThread)(JavaVM *);
};
static JavaVM *jvm;
static jobject activity;
/*GENERATION*/
static int game_started=1, recipient=1, posted_to, callbacks, attach_during_callback;
static int applied, detached, attaches, detaches, fail_attach, missing_method, exception;
static int last_loading, last_mode;
static JNIEnv *test_env;
static void reattach(void);
static jmethodID get_method(JNIEnv *env, jclass type, const char *name, const char *sig) {
    (void)env; (void)type; (void)name; (void)sig;
    return missing_method ? NULL : (jmethodID)(uintptr_t)1;
}
static void call_method(JNIEnv *env, jclass type, jmethodID method, ...) {
    (void)env; (void)type;
    va_list ap; va_start(ap,method); last_loading=va_arg(ap,int); last_mode=va_arg(ap,int); va_end(ap);
    ++callbacks; posted_to=recipient;
    if (attach_during_callback) { attach_during_callback=0; reattach(); }
}
static int exception_check(JNIEnv *env) { (void)env; return exception; }
static void exception_clear(JNIEnv *env) { (void)env; exception=0; }
static int get_env(JavaVM *vm, void **env, jint version) {
    (void)vm; (void)version;
    *env=detached ? NULL : test_env; return detached ? JNI_EDETACHED : JNI_OK;
}
static int attach(JavaVM *vm, JNIEnv **env, void *unused) {
    (void)vm; (void)unused; ++attaches; if (fail_attach) return -1;
    *env=test_env; return JNI_OK;
}
static int detach(JavaVM *vm) { (void)vm; ++detaches; return 0; }
/*SENDER*/
static void native_attach(void) {
/*ATTACH*/
    assert(!"running game must return before creating another thread");
}
static void reattach(void) { ++recipient; native_attach(); }
static void drain(void) { if (posted_to==recipient) ++applied; posted_to=0; }
int main(void) {
    static const struct EnvFunctions env_functions={get_method,call_method,exception_check,exception_clear};
    static JNIEnv env=&env_functions;
    static const struct VMFunctions vm_functions={get_env,attach,detach};
    static JavaVM vm=&vm_functions;
    test_env=&env; jvm=&vm; activity=(jobject)(uintptr_t)1;
    void_android_firmware_game_state(0,2); assert(callbacks==1 && !last_loading && last_mode==2);
    drain(); assert(applied==1);
    void_android_firmware_game_state(0,2); assert(callbacks==1);
    reattach(); void_android_firmware_game_state(0,2); assert(callbacks==2);
    /* Destroy clears the old queue before the unchanged state can reach Java. */
    reattach(); drain(); assert(applied==1);
    void_android_firmware_game_state(0,2); assert(callbacks==3); drain(); assert(applied==2);
    /* Reattach while CallStaticVoidMethod is still returning: no invalidation lost. */
    attach_during_callback=1;
    void_android_firmware_game_state(1,3); assert(callbacks==4); drain(); assert(applied==2);
    void_android_firmware_game_state(1,3); assert(callbacks==5 && last_loading && last_mode==3);
    drain(); assert(applied==3);
    void_android_firmware_game_state(1,3); assert(callbacks==5);
    /* Java failures must not mark the attachment as sent. */
    reattach(); missing_method=1; void_android_firmware_game_state(1,3); assert(callbacks==5);
    missing_method=0; exception=1; void_android_firmware_game_state(1,3); assert(callbacks==6);
    void_android_firmware_game_state(1,3); assert(callbacks==7);
    reattach(); detached=fail_attach=1; void_android_firmware_game_state(1,3);
    assert(callbacks==7 && attaches==1 && !detaches);
    fail_attach=0; void_android_firmware_game_state(1,3); assert(callbacks==8 && attaches==2 && detaches==1);
    puts("PASS GameState: unchanged-state resend, dropped queue, in-flight reattach, deduplication, JNI failure retries");
}
'''


class GameStateBridgeTest(unittest.TestCase):
    def test_reattachment_retries_unchanged_state(self):
        source = (ROOT / "android/host/android_main.c").read_text()
        sender = function(source, "void void_android_firmware_game_state(")
        start = function(source, "JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeStart(")
        # Execute the real attach prefix; the rest starts the game and is out of scope.
        prefix = start[start.index("{") + 1:start.index("    const char *g =")]
        declaration = next(line for line in source.splitlines()
                           if line.startswith("static uint64_t firmware_activity_generation"))
        harness = HARNESS.replace("/*GENERATION*/", declaration).replace("/*SENDER*/", sender)
        harness = harness.replace("/*ATTACH*/", prefix)
        for edition in ("toe", "vanilla", "hof"):
            with self.subTest(edition=edition):
                flags = () if edition == "toe" else ("/DHOMM5_LEGACY_UI",)
                compile_probe("game_state_bridge_" + edition, harness, {}, extra_flags=flags,
                              compiler_override=TOOLCHAIN / "bin/clang-cl.exe")


if __name__ == "__main__":
    unittest.main()
