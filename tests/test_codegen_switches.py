"""--codegen-off (tools/build_android.py CODEGEN): every feature has a switch, and `all` gives the flags and the text of before."""
import contextlib
import importlib.util
import io
import os
from pathlib import Path
import sys
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))


class Stop(Exception):
    pass


def selected(*arguments, environment=None):
    """(generated flags, host flags, GUEST_ADDRESSING, common library record) that main() selects; stops before any file is read."""
    spec = importlib.util.spec_from_file_location("builder_under_test", ROOT / "tools/build_android.py")
    builder = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(builder)
    before = list(builder.GENERATED_FLAGS), list(builder.HOST_FLAGS)
    import common_lib
    with mock.patch.object(sys, "argv", ["build_android.py", "--shared", "--thinlto", "--no-pgo", "--monolithic", *arguments]), \
            mock.patch.dict(os.environ, environment or {}), mock.patch.object(builder, "generated_sources", side_effect=Stop):
        try:
            builder.main()
        except Stop:
            pass
    return builder, before, common_lib.codegen_flags(builder), common_lib.runtime_imports(builder)


class CodegenSwitchTest(unittest.TestCase):
    def test_default_is_on_and_all_turns_everything_off(self):
        builder, before, record, imports = selected()
        self.assertEqual(record, sorted(builder.CODEGEN))
        self.assertTrue(builder.GUEST_ADDRESSING)
        self.assertIn("recomp_state", imports)
        self.assertNotIn("g_eax", imports)
        for switch in (dict(arguments=("--codegen-off", "all")), dict(arguments=(), environment={"HOMM5_CODEGEN_OFF": "all"})):
            builder, before, record, imports = selected(*switch["arguments"], environment=switch.get("environment"))
            self.assertEqual(record, [])
            self.assertFalse(builder.GUEST_ADDRESSING)
            self.assertFalse(set(builder.CODEGEN.values()) & set(builder.GENERATED_FLAGS + builder.HOST_FLAGS))
            self.assertEqual(builder.HOST_FLAGS, before[1])
            self.assertIn("g_eax", imports)
            self.assertNotIn("recomp_state", imports)

    def test_one_feature_off(self):
        for name in ("state", "x87", "mmx", "stack"):
            builder, _, record, _ = selected("--codegen-off", name)
            self.assertEqual(record, sorted(set(builder.CODEGEN) - {name}))
            self.assertNotIn(builder.CODEGEN[name], builder.HOST_FLAGS)
        builder, _, record, _ = selected("--codegen-off", "disp")
        self.assertEqual(record, sorted(set(builder.CODEGEN) - {"disp", "stack"}))   # the 64-bit ESP needs the separate displacement

    def test_the_library_an_engine_build_starts_gets_the_same_switches(self):
        """engine_plan rebuilds a missing library with a new process: without the switch it would never match the engine."""
        import common_lib
        import types
        args = types.SimpleNamespace(no_pgo=True, jobs=4, thinlto_jobs=4, pgo_allow_mismatch=False, codegen_off="x87,mmx")
        builder, *_ = selected("--codegen-off", args.codegen_off)
        with mock.patch.object(common_lib, "load_receipt", side_effect=ValueError("missing")), contextlib.redirect_stdout(io.StringIO()), \
                mock.patch.object(common_lib.subprocess, "run", return_value=types.SimpleNamespace(returncode=1)) as started:
            with self.assertRaises(SystemExit):
                common_lib.engine_plan(builder, args, {"thinlto": True}, [])
        command = started.call_args.args[0]
        self.assertIn("--common", command)
        self.assertEqual(command[command.index("--codegen-off") + 1], "x87,mmx")

    def test_unknown_name_is_an_error(self):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            selected("--codegen-off", "dips")


if __name__ == "__main__":
    unittest.main()
