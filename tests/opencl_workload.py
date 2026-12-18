"""Run the capture and replay fixtures for an OpenCL workload."""

from pathlib import Path
import shutil
import subprocess
import sys


SKIP = 77


def capture(trace, command):
    trace.unlink(missing_ok=True)
    temporary_trace = trace.with_name(trace.name + "_tmp")
    if temporary_trace.is_dir():
        shutil.rmtree(temporary_trace)
    result = subprocess.run(command).returncode
    if result == SKIP:
        # The layer can record enumeration even when the app finds no device.
        trace.unlink(missing_ok=True)
    elif result == 0 and not trace.is_file():
        sys.exit(f"OpenCL workload succeeded without capturing {trace}")
    return result


def replay(trace, executable, readback_bytes=""):
    if not trace.is_file():
        print(f"Skipping replay without a captured trace at {trace}")
        return SKIP
    result = subprocess.run(
        [executable, "-w", "none", "-d", "1", str(trace)],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
    )
    print(result.stdout, end="")
    if result.returncode == 0 and readback_bytes:
        if f"OpenCL replay verified {readback_bytes} readback bytes" not in result.stdout:
            sys.exit(f"Replay did not verify the expected {readback_bytes} OpenCL readback bytes")
    return result.returncode


if __name__ == "__main__":
    mode, trace, *args = sys.argv[1:]
    sys.exit(capture(Path(trace), args) if mode == "capture" else replay(Path(trace), *args))
