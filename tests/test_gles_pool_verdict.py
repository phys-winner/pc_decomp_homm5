"""A menu's pool trial says nothing about the map behind it: the map's own last verdict (h5r_geometry.h) decides how the next
map begins, and it is kept for the next start (h5r_pool_verdict.h). The real policy functions, no GL driver."""
import unittest
from test_static_tls import ROOT, compile_probe

HARNESS = r'''
#include <stdio.h>
#include <stdlib.h>
#include "h5r_geometry.h"
static int rename_over(const char *from, const char *to) { remove(to); return rename(from, to); }
#define rename rename_over
#include "h5r_pool_verdict.h"
#undef rename
#define CHECK(name, x) do { if (!(x)) { printf("FAIL %s: line %d: %s\n", name, __LINE__, #x); exit(1); } } while (0)
static uint64_t now = UINT64_C(100000000000);
static unsigned loading;
static unsigned slow;     /* resident frames drawn on the map */

/* `seconds` of one screen: r and g ms a frame in resident and gather. As the backend: the hold, the result of an earlier frame, the next frame. */
static void screen(h5r_geometry_policy *p, double seconds, double r, double g, int between, int map)
{
    static h5r_geometry_frame last; static int have;
    uint64_t end = now + (uint64_t)(seconds * 1e9);
    if (between) { ++loading; have = 0; }
    while (now < end) {
        p->on_map = map;
        h5r_geometry_hold(p, now, loading, between, between ? 0 : 28);
        if (have) h5r_geometry_observe(p, &last, now);
        have = h5r_geometry_begin(p, now, 100000);
        int gather = h5r_geometry_gather(p);
        h5r_geometry_frame f = {0};
        f.generation = p->generation; f.gather = (unsigned)gather; f.workload = 100000; f.sparse_draws = 28;
        f.completed_ns = (uint64_t)((gather ? g : r) * 1e6); last = f;
        now += f.completed_ns; slow += map && !gather;
    }
}
static h5r_geometry_policy start(int verdicts, int map)
{
    h5r_geometry_policy p; h5r_geometry_init(&p, 0, 0); p.quick = 1; p.verdicts = verdicts; p.map = map; p.loading = loading; slow = 0;
    return p;
}
#define MENU(p, s) screen(p, s, 200, 250, 0, 0)       /* resident is the better one there */
#define LOAD(p) screen(p, 3, 50, 50, 1, 0)
#define MAP(p, s) screen(p, s, 150, 70, 0, 1)         /* Mali-T830 */

int main(void)
{
    /* The first map without any verdict: exactly as before. */
    h5r_geometry_policy p = start(1, 0), q = start(0, 0);
    uint64_t at = now;
    MENU(&p, 30); LOAD(&p); CHECK("menu", !p.map && !p.selected); slow = 0; MAP(&p, 20);
    unsigned first = slow, mali = slow; uint64_t used = now - at;
    now = at; MENU(&q, 30); LOAD(&q); slow = 0; MAP(&q, 20);
    CHECK("no verdict is as before", slow == first && now - at == used && first > 5);
    CHECK("a map's trial leaves a verdict", p.map == 2 && p.selected == 1);
    CHECK("the marker leaves none", !q.map);
    /* Another start, the menu says resident again: the map goes on with its own verdict and shows no resident frame. */
    p = start(1, 2); MENU(&p, 30); CHECK("the menu's trial", !p.selected && p.reason == 4);
    CHECK("the menu's trial does not count for the map", p.map == 2);
    LOAD(&p); slow = 0; MAP(&p, 20);
    CHECK("the map begins with its verdict", p.selected == 1 && slow == 0);
    CHECK("the next trial after the usual wait", p.next_ns > now + 35 * H5R_GEOMETRY_SECOND && p.next_ns < now + 64 * H5R_GEOMETRY_SECOND);
    q = start(0, 2); MENU(&q, 30); LOAD(&q); slow = 0; MAP(&q, 20); CHECK("the marker", slow == first);
    /* A battle is no map: it begins as before and leaves no verdict. */
    p = start(1, 2); MENU(&p, 30); LOAD(&p); screen(&p, 3, 150, 70, 0, 0); CHECK("a battle begins as before", p.phase || !p.selected);
    p = start(1, 0); MENU(&p, 30); LOAD(&p); screen(&p, 20, 150, 70, 0, 0); CHECK("a battle leaves no verdict", p.selected && !p.map);
    /* A trial that began before the map, or whose end is elsewhere, is not the map's. */
    p = start(1, 0); screen(&p, 5.5, 150, 70, 0, 0); CHECK("a trial runs", p.phase); MAP(&p, 6); CHECK("half a trial", p.selected && !p.map);
    p = start(1, 0); p.gap = 0; screen(&p, .5, 150, 70, 0, 1); CHECK("a trial runs", p.phase); screen(&p, 6, 150, 70, 0, 0); CHECK("half a trial", p.selected && !p.map);
    /* A GPU that reads wide spans for nothing (Adreno 610): resident, kept, and a wrong verdict is put right. */
    p = start(1, 0); MENU(&p, 30); LOAD(&p); screen(&p, 20, 28, 29, 0, 1); CHECK("a tie is resident", p.map == 1 && !p.selected);
    LOAD(&p); slow = 0; screen(&p, 20, 28, 29, 0, 1); CHECK("resident goes on", !p.selected && p.map == 1 && slow > 500);
    /* Its verdict promises nothing: the next map behind a short warm-up can be slow in it. It begins exactly as without a verdict. */
    at = now; p = start(1, 1); MENU(&p, 30); LOAD(&p); slow = 0; screen(&p, 12, 128, 45, 0, 1); first = slow; used = now - at;
    CHECK("the trial comes at once", p.map == 2 && p.selected == 1 && first < 30);
    now = at; q = start(1, 0); MENU(&q, 30); LOAD(&q); slow = 0; screen(&q, 12, 128, 45, 0, 1); CHECK("as without a verdict", slow == first && now - at == used && q.map == 2);
    p = start(1, 2); MENU(&p, 30); LOAD(&p); screen(&p, 120, 28, 29, 0, 1); CHECK("a wrong verdict is put right", p.map == 1 && !p.selected);
    /* No clear end: nothing to gather, unusable frames. */
    p = start(1, 2); p.on_map = p.map_trial = 1; p.phase = 1; h5r_geometry_finish(&p, now, 0); CHECK("nothing to gather", p.map == 2);
    p = start(1, 2); p.on_map = p.map_trial = 1; p.phase = 1; h5r_geometry_finish(&p, now, 2); CHECK("unusable frames", p.map == 2);
    p = start(1, 2); p.on_map = p.map_trial = 1; p.phase = 1; h5r_geometry_finish(&p, now, 3); CHECK("undecided", p.map == 2);
    /* The file. */
    remove("pool-verdict.txt");
    CHECK("no file", !h5r_pool_verdict_read(".", "b1", 7));
    CHECK("written", h5r_pool_verdict_write(".", "b1", 7, 2) && h5r_pool_verdict_read(".", "b1", 7) == 2);
    CHECK("written over", h5r_pool_verdict_write(".", "b1", 7, 1) && h5r_pool_verdict_read(".", "b1", 7) == 1);
    CHECK("another build", !h5r_pool_verdict_read(".", "b2", 7));
    CHECK("another driver", !h5r_pool_verdict_read(".", "b1", 8));
    CHECK("no folder", !h5r_pool_verdict_write("./no-such-folder", "b1", 7, 1) && !h5r_pool_verdict_read("./no-such-folder", "b1", 7));
    char text[200]; int n = h5r_pool_verdict_text(text, sizeof text, "b1", 7, 2);
    for (int cut = 0; cut < n; ++cut) { FILE *f = fopen("pool-verdict.txt", "wb"); fwrite(text, 1, (size_t)cut, f); fclose(f); CHECK("cut off", !h5r_pool_verdict_read(".", "b1", 7)); }
    for (int i = 0; i < n; ++i) { char bad[200]; memcpy(bad, text, sizeof bad); bad[i] ^= 1; FILE *f = fopen("pool-verdict.txt", "wb"); fwrite(bad, 1, (size_t)n, f); fclose(f); CHECK("damaged", !h5r_pool_verdict_read(".", "b1", 7)); }
    { FILE *f = fopen("pool-verdict.txt", "wb"); fwrite(text, 1, (size_t)n, f); fputs("more", f); fclose(f); CHECK("too long", !h5r_pool_verdict_read(".", "b1", 7)); }
    remove("pool-verdict.txt");
    printf("PASS pool verdict: resident frames in 20 s of the first map %u, with a verdict 0\n", mali);
    return 0;
}
'''

BROKEN = {
    'every trial counts for the map': (('p->map_trial = p->verdicts && p->on_map;', 'p->map_trial = p->verdicts;'), ('if (!p->on_map) p->map_trial = 0;', ''), ('p->map_trial && p->on_map && (reason', 'p->map_trial && (reason')),
    'a trial that began elsewhere counts': (('p->map_trial = p->verdicts && p->on_map;', 'p->map_trial = p->verdicts;'), ('if (!p->on_map) p->map_trial = 0;', '')),
    'a trial that ends elsewhere counts': (('if (!p->on_map) p->map_trial = 0;', ''), ('p->map_trial && p->on_map && (reason', 'p->map_trial && (reason')),
    'the verdict is not used': (('p->verdicts && p->on_map && p->map == 2)', 'p->verdicts && p->on_map && p->map > 2)'),),
    'the verdict resident counts too': (('p->on_map && p->map == 2) {\n        p->selected = 1;', 'p->on_map && p->map) {\n        p->selected = p->map - 1;'),),
    'a battle takes the verdict of the map': (('p->verdicts && p->on_map && p->map == 2)', 'p->verdicts && p->map == 2)'),),
    'the marker is ignored': (('p->verdicts && p->on_map && p->map == 2)', 'p->on_map && p->map == 2)'),),
    'a trial at once': (('        p->last_ns = now;\n        p->next_ns = now + h5r_geometry_wait(p->backoff);\n        return 1;', '        return 1;'),),
    'an unclear end counts': (('(reason == 1 || reason == 4)) p->map', '1) p->map'),),
}


class PoolVerdictTest(unittest.TestCase):
    def headers(self):
        return {name: (ROOT / 'android/render' / name).read_text(encoding='utf8') for name in ('h5r_geometry.h', 'h5r_pool_verdict.h')}

    def test_a_map_begins_with_the_verdict_of_a_map(self):
        compile_probe('gles_pool_verdict', HARNESS, self.headers(), extra_flags=('/O2',))

    def test_broken_policies_are_rejected(self):
        for n, (name, changes) in enumerate(BROKEN.items()):
            headers = self.headers()
            for old, new in changes:
                self.assertEqual(headers['h5r_geometry.h'].count(old), 1, (name, old))
                headers['h5r_geometry.h'] = headers['h5r_geometry.h'].replace(old, new)
            with self.subTest(name), self.assertRaises(AssertionError) as caught:
                compile_probe(f'gles_pool_verdict_broken_{n}', HARNESS, headers, extra_flags=('/O2',))
            self.assertIn('FAIL ', str(caught.exception), name)


if __name__ == '__main__':
    unittest.main()
