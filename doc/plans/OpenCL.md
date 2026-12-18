# OpenCL support

## Goals

- The purpose is mostly experimentation for now. OpenCL has many challenges, especially
  in regards to portability, that we probably need to figure out as we go.
- We want to support OpenCL and Vulkan inter-operability, and save their calls to one
  trace container with thread synchronization and resource sharing working between the
  two.
- We have no users so we can afford to break trace compatibility later if we make poor
  decisions now.

## Done

- tracetooltests and chameleon support OpenCL already.
- `external/tracetooltests/scripts/opencl_spec.py` as basis for code generation
- Initial OpenCL ICD capture code has landed
- `lava-replay` can replay a single-threaded OpenCL buffer round trip. It
  selects the captured platform and device by enumeration order, recreates the
  context, queue and buffer, and checks blocking readback against the trace.

## Organization

- We need tracking types similar to `trackable` for Vulkan (or reuse this as our
  base class for OpenCL as well)
- We need to generate OpenCL commands from XMl similar to how we do for Vulkan

## Capture

- We want to store both APIs in the same trace container.
- Use OpenCL loader layers as the primary capture mechanism for now. Layer support is
  still experimental and loader-dependent. High uncertainty for Android which we can
  figure out later.
- We should store OpenCL calls intermixed with Vulkan calls if they come from the same thread.
- Both Vulkan and OpenCL should be served from the same DLL so they share one singleton.
- clCreateContext must initialize capture the same way that vkCreateInstance does (if not
  already initialized)

## Replay

- We want to replay both APIs with a single replayer binary.
- Replay searches all available OpenCL platforms for the captured device
  model. It can use a different device when there is a single compatible
  candidate with the same device type and byte order and the required
  compiler support. Regenerate traces captured without device identity.
- `--gpu` and `--cpu` select the replay device class, including when it
  differs from capture. `-D` selects a zero-based index in the replay host's
  list of OpenCL devices, in platform and device enumeration order. When
  combined with `--gpu` or `--cpu`, the indexed device must match that class.
- The buffer round trip uses explicit device selection, a default in-order
  queue and blocking transfers without event dependencies.
- `opencl_basic_1` also exercises source-program builds and kernel dispatch.
  Capture needs driver-provided kernel argument metadata to distinguish
  buffers from scalar data. Replay sends context notifications to its log.
- On PoCL, the default replay sandbox can reuse the cache populated during
  capture. When replaying the `opencl_basic_1` CTest trace manually, point
  `POCL_CACHE_DIR` at the `pocl-cache` directory beside the trace.
  A cold kernel cache needs an external linker on the tested PoCL build.
  For trusted local traces,
  `lava-replay --sandbox 1` allows that linker to run.

## Multi-threading

- We want to re-use the same thread-model as we use with Vulkan now, but most OpenCL calls
  are explicitly thread-safe.

## Documentation

- https://github.com/Kerilk/OpenCL-Layers-Tutorial
- https://github.com/KhronosGroup/OpenCL-Layers
