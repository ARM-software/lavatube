import ctypes as ct
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


SKIP = 77
CL_SUCCESS = 0
CL_DEVICE_NOT_FOUND = -1
CL_PLATFORM_NOT_FOUND_KHR = -1001
CL_DEVICE_TYPE_ALL = 0xFFFFFFFF
CL_MEM_READ_WRITE = 1
CL_TRUE = 1
OFFSET = 11
DATA = bytes((i * 43 + 17) % 256 for i in range(257))


def opencl_buffer_round_trip():
    try:
        cl = ct.CDLL("libOpenCL.so.1")
    except OSError as error:
        print(f"OpenCL loader unavailable: {error}")
        return SKIP

    handle = ct.c_void_p
    uint = ct.c_uint32
    bitfield = ct.c_uint64
    size = ct.c_size_t
    handles = ct.POINTER(handle)
    status_ptr = ct.POINTER(ct.c_int32)

    def bind(name, result, *arguments):
        function = getattr(cl, name)
        function.restype = result
        function.argtypes = arguments
        return function

    def check(result):
        if result != CL_SUCCESS:
            raise RuntimeError(f"OpenCL returned {result}")

    get_platforms = bind("clGetPlatformIDs", ct.c_int32, uint, handles, ct.POINTER(uint))
    get_devices = bind("clGetDeviceIDs", ct.c_int32, handle, bitfield, uint, handles, ct.POINTER(uint))
    count = uint()
    result = get_platforms(0, None, ct.byref(count))
    if result == CL_PLATFORM_NOT_FOUND_KHR or (result == CL_SUCCESS and not count.value):
        print("No OpenCL platform available")
        return SKIP
    check(result)
    platforms = (handle * count.value)()
    check(get_platforms(count.value, platforms, None))

    devices = (handle * 1)()
    for platform in platforms:
        result = get_devices(platform, CL_DEVICE_TYPE_ALL, 1, devices, None)
        if result != CL_DEVICE_NOT_FOUND:
            check(result)
            break
    else:
        print("No OpenCL device available")
        return SKIP

    create_context = bind("clCreateContext", handle, handle, uint, handles, handle, handle, status_ptr)
    release_context = bind("clReleaseContext", ct.c_int32, handle)
    create_queue = bind("clCreateCommandQueue", handle, handle, handle, bitfield, status_ptr)
    release_queue = bind("clReleaseCommandQueue", ct.c_int32, handle)
    create_buffer = bind("clCreateBuffer", handle, handle, bitfield, size, handle, status_ptr)
    release_buffer = bind("clReleaseMemObject", ct.c_int32, handle)
    transfer_args = (handle, handle, uint, size, size, handle, uint, handles, handles)
    write_buffer = bind("clEnqueueWriteBuffer", ct.c_int32, *transfer_args)
    read_buffer = bind("clEnqueueReadBuffer", ct.c_int32, *transfer_args)

    status = ct.c_int32()
    context = create_context(None, 1, devices, None, None, ct.byref(status))
    check(status.value)
    queue = create_queue(context, devices[0], 0, ct.byref(status))
    check(status.value)
    buffer = create_buffer(context, CL_MEM_READ_WRITE, OFFSET + len(DATA), None, ct.byref(status))
    check(status.value)

    source = ct.create_string_buffer(DATA, len(DATA))
    target = ct.create_string_buffer(len(DATA))
    check(write_buffer(queue, buffer, CL_TRUE, OFFSET, len(DATA), source, 0, None, None))
    check(read_buffer(queue, buffer, CL_TRUE, OFFSET, len(DATA), target, 0, None, None))
    if target.raw != DATA:
        raise RuntimeError("Captured OpenCL application read back incorrect bytes")

    check(release_buffer(buffer))
    check(release_queue(queue))
    check(release_context(context))
    return 0


def test(capture, layer_directory, printer, replay):
    with tempfile.TemporaryDirectory(prefix="opencl-buffer-", dir=Path.cwd()) as work:
        work = Path(work)
        trace = work / "buffer.api"
        env = os.environ.copy()
        env.pop("OPENCL_LAYERS", None)
        env["POCL_CACHE_DIR"] = str(work / "pocl-cache")
        env.setdefault("POCL_MAX_PTHREAD_COUNT", "2")
        result = subprocess.run(
            [sys.executable, capture, "--capture-layer", layer_directory, "-o", str(trace),
             sys.executable, str(Path(__file__).resolve()), "--workload"],
            cwd=work, env=env,
        )
        if result.returncode == SKIP:
            return SKIP
        result.check_returncode()

        printed = subprocess.run(
            [printer, "-s", "1", str(trace)], cwd=work, env=env, check=True, text=True,
            stdout=subprocess.PIPE,
        )
        packets = [json.loads(line) for line in printed.stdout.splitlines()]
        calls = [packet for packet in packets if packet["name"].startswith("cl")]
        expected = [
            "clCreateContext", "clCreateCommandQueue", "clCreateBuffer",
            "clEnqueueWriteBuffer", "clEnqueueReadBuffer",
            "clReleaseMemObject", "clReleaseCommandQueue", "clReleaseContext",
        ]
        if [packet["name"] for packet in calls[-len(expected):]] != expected:
            raise RuntimeError(f"Unexpected OpenCL packet sequence: {calls}")
        for packet in calls:
            if packet["name"] not in ("clEnqueueWriteBuffer", "clEnqueueReadBuffer"):
                continue
            params = packet["parameters"]
            if params["offset"] != OFFSET or params["size"] != len(DATA):
                raise RuntimeError(f"Incorrect OpenCL transfer parameters: {params}")

        result = subprocess.run(
            [replay, "-w", "none", "-d", "1", str(trace)], cwd=work, env=env, text=True,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        )
        print(result.stdout, end="")
        result.check_returncode()
        if f"OpenCL replay verified {len(DATA)} readback bytes" not in result.stdout:
            raise RuntimeError("Replay did not verify the OpenCL readback")
        return 0


if __name__ == "__main__":
    if sys.argv[1:] == ["--workload"]:
        sys.exit(opencl_buffer_round_trip())
    sys.exit(test(*sys.argv[1:]))
