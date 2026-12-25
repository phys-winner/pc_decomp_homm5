"""Exercise the real GLES ownership check and outlined context migration."""
import unittest
from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe


class ContextOwnerTest(unittest.TestCase):
    def test_owner_surface_pbuffer_and_failed_migration(self):
        source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        compile_probe('h5r_context_owner', r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
typedef int pid_t;
#define __attribute__(x)
#define EGL_NO_SURFACE 0
static struct {pid_t thread; int display,surface,pbuffer,context;} G;
static int tid,tid_calls,moves,success=1;
static unsigned logs;
#define LOGGL(...) (++logs)
static pid_t gettid(void) {++tid_calls;return tid;}
static int eglMakeCurrent(int display,int read,int draw,int context) {
    assert(display==G.display && context==G.context && read==draw);
    assert(draw==(G.surface?G.surface:G.pbuffer));++moves;return success;
}
#include "owner.h"
int main(void) {
    G.thread=tid=10;G.display=1;G.context=2;G.surface=3;G.pbuffer=4;
    for(int i=0;i<100;++i)own_thread();
    assert(tid_calls==100 && !moves && !logs);
    tid=11;own_thread();assert(moves==1 && logs==1 && G.thread==11);
    own_thread();assert(moves==1);
    G.surface=EGL_NO_SURFACE;tid=12;own_thread();assert(moves==2 && G.thread==12);
    tid=13;success=0;own_thread();assert(moves==3 && G.thread==12);
    own_thread();assert(moves==4 && G.thread==12);
    success=1;own_thread();assert(moves==5 && G.thread==13);
    tid=14;own_thread();assert(moves==6 && logs==5 && G.thread==14);
    puts("PASS context owner: stable thread, migration, pbuffer, retry after failed migration, log cap");
    return 0;
}
''', {'owner.h': function(source, 'static void __attribute__((noinline, cold)) move_context(')
                + '\n' + function(source, 'static void own_thread(')})


if __name__ == '__main__':
    unittest.main()
