"""The local back-edge counter of android/host/particle_native.c (pn_be, pn_be_in, pn_be_out, pn_edge_l)
against the original's RECOMP_BACKEDGE, with the audio urgency's pokes at every point of random schedules.

The particle loops 1 and 2 and the samplers they run count their back edges in a local and write it back to
g_backedges at every guest call and at the loop's end. The audio urgency thread (audio_native.c, poker_main)
sets g_backedges to 0xFFFF at any time, so that the thread holding the machine hands it over at its next back
edge. A schedule is a list of events on one guest thread: an edge of a particle loop (on the local counter),
a poke, a guest call (pn_be_out, the callee's own edges on the global counter, pn_be_in), and the machine's
hand-overs (recomp_yield_hook, which may come back with a poke made while the thread waited). The reference
runs the same schedule with every edge on the global, as RECOMP_BACKEDGE does. Both must hand the machine over
at the same edges and end with the same counter, with and without a hand-over hook. Pokes come only with the
hook: the urgency thread pokes while a producer waits for the machine. (Without a hook the counter runs past
the threshold, and a second poke could write the 0xFFFF the local counter last read, which it cannot tell
from no poke; with the hook that value hands over at the very next edge.)

The race inside pn_be_out (a poke between its load and its store) is the same as the original's own `++`
on the global and is not modelled."""
import re
import subprocess
import unittest

from test_mmx_packed import CLANG, command, environment
from test_static_tls import ROOT

HERE = ROOT / "build/tests/particle-backedges"
SOURCE = ROOT / "android/host/particle_native.c"

HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define RECOMP_YIELD_EVERY 0x10000u
uint32_t g_backedges, g_esp;
uint64_t g_fp_round_mask = ~0x1FFFFFFFull, g_fp_store_mask = ~0x1FFFFFFFull;
uint16_t g_fpu_cw = 0x0C7F;
static void (*recomp_yield_hook)(void);

/* particle_native.c */
/*EXTRACT*/

static uint32_t rng;
static uint32_t rnd(uint32_t n) { rng = rng * 1103515245u + 12345u; return (rng >> 8) % n; }

enum { EDGE, POKE, CALL };
typedef struct { int kind, count, poke_in_hook; } event;
#define MAX_EVENTS 400
#define MAX_HOOKS 4096
static uint64_t edge_index, hook_at[MAX_HOOKS];
static int hooks, poke_next_hook;

static void hook(void)
{
    if (hooks < MAX_HOOKS) hook_at[hooks] = edge_index;
    ++hooks;
    if (poke_next_hook) { g_backedges = 0xFFFFu; poke_next_hook = 0; }
}
/* RECOMP_BACKEDGE on the global */
static void global_edge(void)
{
    ++edge_index;
    if (++g_backedges >= RECOMP_YIELD_EVERY && recomp_yield_hook) {
        g_backedges = 0;
        g_esp = 0x1000u;
        recomp_yield_hook();
    }
}

typedef struct { uint32_t final; int hooks; uint64_t at[MAX_HOOKS]; } outcome;

static void run(const event *ev, int n, uint32_t start, int local, int with_hook, outcome *out)
{
    edge_index = 0;
    hooks = 0;
    poke_next_hook = 0;
    g_backedges = start;
    recomp_yield_hook = with_hook ? hook : 0;
    pn_be b;
    if (local) pn_be_in(&b);
    for (int i = 0; i < n; ++i) {
        switch (ev[i].kind) {
        case EDGE:
            for (int k = 0; k < ev[i].count; ++k) {
                poke_next_hook = ev[i].poke_in_hook;
                if (local) { ++edge_index; pn_edge_l(&b, 0x1000u); }
                else global_edge();
            }
            break;
        case POKE:              /* only a thread waiting for the machine pokes: the hook is installed */
            if (with_hook) g_backedges = 0xFFFFu;
            break;
        case CALL:
            if (local) pn_be_out(&b);
            for (int k = 0; k < ev[i].count; ++k) global_edge();
            if (local) pn_be_in(&b);
            break;
        }
    }
    if (local) pn_be_out(&b);
    out->final = g_backedges;
    out->hooks = hooks;
    memcpy(out->at, hook_at, sizeof hook_at);
}

int main(void)
{
    static event ev[MAX_EVENTS];
    static outcome a, b;
    int failures = 0;
    long total_hooks = 0, total_pokes = 0;
    for (uint32_t seed = 1; seed <= 20000u; ++seed) {
        rng = seed;
        int n = 1 + (int)rnd(MAX_EVENTS);
        for (int i = 0; i < n; ++i) {
            const uint32_t r = rnd(100);
            ev[i].kind = r < 70 ? EDGE : r < 85 ? POKE : CALL;
            ev[i].count = ev[i].kind == POKE ? 0 : (int)rnd(r & 1 ? 4 : 300);
            ev[i].poke_in_hook = rnd(8) == 0;
            total_pokes += ev[i].kind == POKE;
        }
        const uint32_t starts[] = {0u, 0xFF00u + rnd(0x100u), 0xFFFFu, 0x10000u + rnd(16u), rnd(0x10000u)};
        for (int s = 0; s < 5; ++s) {
            for (int with_hook = 0; with_hook < 2; ++with_hook) {
                run(ev, n, starts[s], 1, with_hook, &a);
                run(ev, n, starts[s], 0, with_hook, &b);
                int same = a.final == b.final && a.hooks == b.hooks;
                for (int h = 0; same && h < a.hooks && h < MAX_HOOKS; ++h) same = a.at[h] == b.at[h];
                total_hooks += b.hooks;
                if (!same) {
                    if (++failures <= 5)
                        printf("MISMATCH seed %u start %u hook %d: local final %u, %d hand-overs; global final %u, %d hand-overs\n",
                               seed, starts[s], with_hook, a.final, a.hooks, b.final, b.hooks);
                }
            }
        }
    }
    printf("%s 200000 schedules, %ld hand-overs, %ld pokes between edges, %d mismatches\n",
           failures ? "FAIL" : "PASS", total_hooks, total_pokes, failures);
    return failures != 0;
}
"""


def extract():
    text = SOURCE.read_text(encoding="utf-8")
    start = text.index("typedef struct pn_be ")
    end = text.index("\n}\n", text.index("static inline void pn_edge_l(")) + 3
    return text[start:end]


def build_and_run(name, extracted, werror=False):
    HERE.mkdir(parents=True, exist_ok=True)
    (HERE / f"{name}.c").write_text(HARNESS.replace("/*EXTRACT*/", extracted), encoding="utf-8")
    env, linker = environment("x64")
    flags = [CLANG, "/nologo", "/O2", "/std:c11", "/clang:--target=x86_64-pc-windows-msvc"]
    flags += ["/W3", "/clang:-Werror"] if werror else ["/W0"]
    command([*flags, "/c", f"{name}.c", f"/Fo{name}.obj"], HERE, env)
    command([linker, "/nologo", f"{name}.obj", f"/OUT:{name}.exe"], HERE, env)
    return subprocess.run([str(HERE / f"{name}.exe")], cwd=HERE, capture_output=True, text=True, timeout=120,
                          creationflags=subprocess.CREATE_NO_WINDOW)


class ParticleBackedgesTest(unittest.TestCase):
    def test_local_counter_matches_the_global_with_pokes(self):
        result = build_and_run("probe", extract(), werror=True)
        print(result.stdout.strip())
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("PASS", result.stdout)
        self.assertRegex(result.stdout, r"PASS 200000 schedules, [1-9]\d* hand-overs, [1-9]\d* pokes")

    def test_a_dropped_poke_check_is_caught(self):
        """The mutant pn_edge_l without the comparison with the last synchronization must fail."""
        mutant = extract().replace("if (__builtin_expect(now != b->seen, 0)) b->n = b->seen = now;", "(void)now;")
        self.assertNotEqual(mutant, extract())
        result = build_and_run("mutant", mutant)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("MISMATCH", result.stdout)

    def test_a_poke_overwritten_at_the_write_back_is_caught(self):
        """The mutant pn_be_out that always writes the local count back must fail."""
        mutant = extract().replace("if (__atomic_load_n(&g_backedges, __ATOMIC_RELAXED) == b->seen) g_backedges = b->n;",
                                   "g_backedges = b->n;")
        self.assertNotEqual(mutant, extract())
        result = build_and_run("mutant2", mutant)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("MISMATCH", result.stdout)


if __name__ == "__main__":
    unittest.main()
