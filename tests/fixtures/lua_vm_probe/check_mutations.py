"""Opt-in regression sensitivity check; production sources are never edited."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[3]
MUTATIONS = {
    "add_to_sub": ("    if (op == 23) _st[0] += _st[1];", "    if (op == 23) _st[0] -= _st[1];"),
    "unordered_is_greater": ("if (cmp == 2) return 0x4500u;", "if (cmp == 2) return 0u;"),
    "drop_add_precision": (
        "    if (op == 23) _st[0] += _st[1];\n"
        "    else if (op == 25) _st[0] -= _st[1];\n"
        "    else if (op == 26) _st[0] *= _st[1];\n"
        "    else _st[0] /= _st[1];\n"
        "    _st[0] = fp_pc(_st[0]);",
        "    if (op == 23) _st[0] += _st[1];\n"
        "    else if (op == 25) _st[0] -= _st[1];\n"
        "    else if (op == 26) _st[0] *= _st[1];\n"
        "    else _st[0] /= _st[1];\n"
        "    _st[0] = _st[0];"),
    "drop_settable_pop": ("wr32(g_ebx, rd32(g_ebx) - ((instr >> 6) & MULT_RET));", ""),
}


def main():
    source = (ROOT / "android/host/lua_vm.c").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="homm5-lua-mutants-") as directory:
        for name, (old, new) in MUTATIONS.items():
            if source.count(old) != 1:
                raise AssertionError("mutation anchor changed: " + name)
            path = Path(directory) / (name + ".c")
            path.write_text(source.replace(old, new, 1), encoding="utf-8")
            env = dict(os.environ, HOMM5_LUA_VM_SOURCE=str(path))
            started = time.monotonic()
            result = subprocess.run([sys.executable, "-B", "-m", "unittest", "discover", "-s", "tests",
                                     "-p", "test_lua_vm_probe.py", "-v"], cwd=ROOT, env=env,
                                    capture_output=True, text=True, timeout=60)
            output = result.stdout + result.stderr
            # A build failure, missing input skip or count-only mismatch is not
            # evidence of sensitivity: require a named differential mismatch.
            mismatch = re.search(r"FAIL ([\w-]+) ed=(\d) opc=(\d+)", output)
            counts = re.search(r"PASS (\d+) FAIL (\d+)", output)
            failures = re.search(r"FAILED \(failures=[1-9]\d*\)", output)
            if result.returncode != 1 or not mismatch or not counts or not failures:
                raise AssertionError(name + " did not fail behaviorally:\n" + output)
            print(f"{name}: rejected, {counts[1]} PASS/{counts[2]} FAIL, "
                  f"first mismatch {mismatch[0]}, {time.monotonic()-started:.2f}s", flush=True)


if __name__ == "__main__":
    main()
