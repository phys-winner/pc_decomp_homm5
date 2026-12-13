"""Guard machine ownership across native inflateBack and its guest callbacks."""
from pathlib import Path
import unittest

from test_user32_startup import body

ROOT = Path(__file__).resolve().parents[1]


class ZlibReleaseTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.zlib = (ROOT / "android/host/zlib_native.c").read_text(encoding="utf-8")
        cls.threads = (ROOT / "android/host/threads.c").read_text(encoding="utf-8")

    def test_native_call_releases_only_after_stream_is_pinned(self):
        code = body(self.zlib, "static void native_back(void)")
        # The earlier replay-failure repair uses its own private decoder and
        # blocking pair; the final pair operates on the live native stream.
        before, released = code.rsplit("void_blocking_begin();", 1)
        released, after = released.split("void_blocking_end();")
        self.assertIn("s->busy = 1;", before)
        self.assertIn("s->busy", before)
        self.assertEqual(released.strip(),
                         "int result = inflateBack(&s->native, back_input, &c, back_output, &c);")
        self.assertTrue(after.lstrip().startswith("s->busy = 0;"))
        self.assertIn("MEM32(guest)", after)
        self.assertIn("back_return(result);", after)
        # A concurrent end/re-init cannot free the pinned native state/token.
        self.assertIn("s->busy ||", body(self.zlib, "static void native_back_end(void)"))
        self.assertIn("if (back_find(guest))", body(self.zlib, "static void native_back_init(void)"))

    def test_callbacks_reacquire_before_guest_work_and_always_release(self):
        for signature in ("static unsigned back_input(", "static int back_output("):
            with self.subTest(callback=signature):
                code = body(self.zlib, signature)
                before, owned = code.split("void_blocking_end();")
                owned, after = owned.split("void_blocking_begin();")
                self.assertNotIn("MEM32(", before)
                self.assertNotIn("void_call_guest(", before)
                self.assertIn("void_call_guest(", owned)
                self.assertNotIn("return ", owned)
                self.assertNotIn("MEM32(", after)
                self.assertNotIn("void_vm_", after)
                self.assertEqual(after.count("return "), 1)
        code = body(self.zlib, "static unsigned back_input(")
        self.assertLess(code.index("void_blocking_end();"), code.index("MEM32(cell) = 0;"))
        self.assertLess(code.index("void_vm_readable("), code.index("void_blocking_begin();"))

    def test_blocking_pair_restores_thread_registers_without_changing_depth(self):
        begin = body(self.threads, "void void_blocking_begin(void)")
        end = body(self.threads, "void void_blocking_end(void)")
        self.assertLess(begin.index("void_regs_save(&t->regs);"), begin.index("machine_release();"))
        self.assertLess(end.index("machine_acquire();"), end.index("void_regs_load(&t->regs);"))
        for code in (begin, end):
            self.assertNotIn("depth++", code)
            self.assertNotIn("--t->depth", code)
        # void_call_guest assumes ownership; it must not enter/release again.
        guest_call = body(self.threads, "uint32_t void_call_guest(")
        self.assertNotIn("void_machine_enter", guest_call)
        self.assertNotIn("void_blocking_", guest_call)

    def test_release_keeps_shared_native_registration_policy(self):
        # zlib DLL entry points are shared by all editions, as native deflate is.
        from test_static_tls import ROOT as project_root
        import sys
        sys.path.insert(0, str(project_root / "tools"))
        from port_patches import legacy_ui_branch
        # Since gen45 (TECHDEBT-LEGACY.md) ToE adds the inflateBack replay cache and [zlib-trace] under
        # #ifndef HOMM5_LEGACY_UI. Registration, fallback, validation and the released native inflate stay
        # shared: both branches keep them, and the legacy branch has none of the ToE-only additions.
        toe = legacy_ui_branch(self.zlib.encode(), False).decode()
        legacy = legacy_ui_branch(self.zlib.encode(), True).decode()
        released = ("    void_blocking_begin();\n"
                    "    int result = inflateBack(&s->native, back_input, &c, back_output, &c);\n"
                    "    void_blocking_end();\n")
        for name, text in (("toe", toe), ("legacy", legacy)):
            native = body(text, "static void native_back(void)")
            self.assertIn("void_dispatch_add(BACK_RUN, native_back);", text, name)
            self.assertIn("if (!s) { original_back(); return; }", native, name)
            self.assertIn("if (s->busy || !void_vm_writable(guest, 56) || MEM32(guest + 28) != s->token ||", native, name)
            self.assertIn(released, native, name)
            self.assertIn("    back_return(result);\n}", native, name)
            # Validation precedes any replay or inflate.
            self.assertLess(native.index("MEM32(guest + 28) != s->token"), native.index(released), name)
        legacy_back = body(legacy, "static void native_back(void)")
        for toe_only in ("back_cache", "back_trace", "c.hash", "c.bytes"):
            self.assertNotIn(toe_only, legacy_back)


if __name__ == "__main__":
    unittest.main()
