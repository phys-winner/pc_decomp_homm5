"""Small NDK/adb runner for ARM64-only C test probes."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import unittest
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from android_tools import ADB, CLANG  # noqa: E402

SERIAL = os.environ.get("HOMM5_SERIAL")
NO_WINDOW = 0x08000000 if os.name == "nt" else 0


def require_serial():
    if not SERIAL:
        raise unittest.SkipTest("set HOMM5_SERIAL to a connected Android device")


def compile_probe(source, executable, flags=(), timeout=90):
    executable.parent.mkdir(parents=True, exist_ok=True)
    command = [str(CLANG), "--target=aarch64-linux-android30", "-std=gnu11", "-O1", "-g",
               "-pthread", "-Wall", "-Wextra", "-Werror", *flags, str(source), "-static",
               "-o", str(executable)]
    return subprocess.run(command, capture_output=True, text=True, timeout=timeout,
                          creationflags=NO_WINDOW)


def compile_host_probe(source, executable, flags=(), timeout=60):
    compiler = shutil.which("clang") or shutil.which("cc")
    if not compiler:
        raise AssertionError("ThreadSanitizer test requires clang or cc on PATH")
    command = [compiler, "-std=gnu11", "-O1", "-g", "-pthread", "-Wall", "-Wextra", "-Werror",
               *flags, str(source), "-o", str(executable)]
    return subprocess.run(command, capture_output=True, text=True, timeout=timeout,
                          creationflags=NO_WINDOW)


def parse_program_result(stdout, stderr=""):
    """Extract the remote program's exit status, rejecting adb/shell failures."""
    lines = stdout.splitlines(keepends=True)
    markers = [(i, re.fullmatch(r"HOMM5_EXIT=(\d+)", line.rstrip("\r\n")))
               for i, line in enumerate(lines)]
    markers = [(i, match) for i, match in markers if match]
    if len(markers) != 1:
        raise AssertionError("missing or invalid HOMM5_EXIT marker; adb output:\\n" + stdout + stderr)
    index, match = markers[0]
    output = "".join(line for i, line in enumerate(lines) if i != index)
    return output, int(match.group(1))


class DeviceProbe:
    def __init__(self, executable):
        require_serial()
        self.adb = str(ADB) if ADB.is_file() else "adb"
        state = subprocess.run([self.adb, "-s", SERIAL, "get-state"], capture_output=True, text=True,
                               timeout=10, creationflags=NO_WINDOW)
        if state.returncode or state.stdout.strip() != "device":
            raise unittest.SkipTest("HOMM5_SERIAL is not a connected Android device")
        self.remote_dir = "/data/local/tmp/homm5-tests/" + uuid.uuid4().hex
        self.remote_exe = self.remote_dir + "/probe"
        made = subprocess.run([self.adb, "-s", SERIAL, "shell", "mkdir -p " + self.remote_dir],
                              capture_output=True, text=True, timeout=10, creationflags=NO_WINDOW)
        if made.returncode:
            raise AssertionError(made.stdout + made.stderr)
        pushed = subprocess.run([self.adb, "-s", SERIAL, "push", str(executable), self.remote_exe],
                               capture_output=True, text=True, timeout=30, creationflags=NO_WINDOW)
        if pushed.returncode:
            self.close()
            raise AssertionError(pushed.stdout + pushed.stderr)

    def run(self, args=(), timeout=30):
        invocation = " ".join(["timeout", str(timeout) + "s", self.remote_exe,
                               *(str(arg) for arg in args)])
        shell = ("chmod 700 " + self.remote_exe + " && { " + invocation +
                 "; result=$?; echo HOMM5_EXIT=$result; }")
        command = [self.adb, "-s", SERIAL, "shell", shell]
        result = subprocess.run(command, capture_output=True, text=True, timeout=timeout + 10,
                               creationflags=NO_WINDOW)
        output, code = parse_program_result(result.stdout, result.stderr)
        return subprocess.CompletedProcess(result.args, code, output, result.stderr)

    def close(self):
        subprocess.run([self.adb, "-s", SERIAL, "shell", "rm -rf " + self.remote_dir],
                       capture_output=True, text=True, timeout=10, creationflags=NO_WINDOW)

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()


def run_probe(executable, args=(), timeout=30):
    with DeviceProbe(executable) as device:
        return device.run(args, timeout)
