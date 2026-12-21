# Screenshot metadata

Final color images are the primary output for GPU and driver verification. The
same trace can produce legitimate pixel differences across implementations or
between runs. Depth, stencil, and shader and render-pass information can help
explain whether a difference involves shading, geometry, or visibility. Capture
the same information for both Golden and Replay so comparison tools can measure
where those signals agree or differ before asking an image model to interpret
the result.

## 1. JSON sidecar (implemented in version 1)

`lava-replay --screenshots` writes `screenshot_frame_N.json` alongside
`screenshot_frame_N.png`. Both files use `--screenshot-prefix` when specified.
The sidecar uses existing replay state and requires no additional GPU readback.

## 2. Export available attachments on request (planned)

Add a `--screenshot-metadata` option to select additional outputs for the
requested screenshot frames. Start with stored, single-sample depth and stencil
attachments that are available for readback. Save raw values for numeric
comparisons and reference the files from the sidecar. Record the pass and
command position, attachment and image IDs, aspect, format, mip, layer, sample
count, render area, and the relation to screenshot coordinates where known.

List candidate attachments and record how each was selected. A final color pass
may apply tone mapping, upscaling, or UI after the scene depth was written. An
attachment with the same dimensions may be a shadow map. Record uncertainty
about the attachment's role or alignment. Distinguish a valid constant plane
from missing or discarded contents. For depth previews, use a shared display
range for Golden and Replay and record the mapping. Keep raw depth values in
their original representation, including when projection or reversed depth
conventions are unknown.

As tracking expands, record the passes that produce and consume intermediate
images, along with pipeline state such as blending and shader precision
declarations. A SPIR-V summary can report explicit float widths,
`RelaxedPrecision`, contraction, and floating-point controls. The driver's
actual arithmetic precision generally remains unknown. Per-pixel draw or
pipeline attribution is a later investigation. A final fullscreen pass can
write every pixel after geometry, lighting, and transparency have contributed.

## 3. Retain information that replay would otherwise discard (planned)

Snapshot attachments at a suitable pass boundary when their contents are valid
there but may be overwritten before screenshot readback. Extend this to
discarded or transient attachments only where the replay can legally preserve
or copy them. Track depth and stencil aspects separately. For multisampling,
record whether the output represents individual samples or a resolve, and the
resolve mode when applicable. Report why an attachment is unavailable when it
cannot be recovered.

Changes to attachment storage, resolves, or shader instrumentation can affect
rendering. Record any such changes in the manifest. Use color from an ordinary
replay as the verification reference and compare it with color from the
diagnostic replay. Take ordinary repeat-run variation into account when judging
how well the additional metadata represents the reference output.

## 4. Compare two bundles offline (planned)

Build a tool that reads the Golden and Replay manifests and produces comparison
artifacts without rerunning either GPU. Match the frame and attachment sources
using trace and pass information. Check coordinate alignment and depth or
stencil representation before making pixel-level comparisons. Report missing or
incompatible inputs alongside the comparisons that are possible.

Compute image differences and summarize affected regions with measured color,
depth, and stencil changes where available. Produce a structured report and
matching crops of Golden and Replay, with the same coordinates and scale. Add
color and attachment difference maps where they help explain a region.

## Version 1 example

This example shows a screenshot from a virtual swapchain with a replay surface.

```json
{
  "schema_version": 1,
  "provenance": {
    "replay_version": "0.0.2",
    "capture_version": "0.0.2",
    "file": "demo_triangle.api",
    "timestamp": "2026-12-21T16:26:01Z"
  },
  "frame": 0,
  "frame_end": { "thread": 0, "packet": 182 },
  "boundary_type": "vkQueuePresentKHR",
  "boundary_call": "vkQueuePresentKHR",
  "source": {
    "extent": [1280, 720],
    "format": "VK_FORMAT_B8G8R8A8_UNORM",
    "kind": "swapchain",
    "storage": "virtual_swapchain_image",
    "image_index": 0,
    "swapchain_index": 0,
    "captured_swapchain_slot": 0,
    "swapchain_slot": 0,
    "orientation": "image_coordinates",
    "mip_level": 0,
    "array_layer": 0
  },
  "swapchain": {
    "captured": {
      "extent": [1280, 720],
      "pre_transform": "VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR",
      "present_mode": "VK_PRESENT_MODE_IMMEDIATE_KHR"
    },
    "replay": {
      "extent": [1280, 720],
      "pre_transform": "VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR",
      "present_mode": "VK_PRESENT_MODE_FIFO_KHR"
    }
  }
}
```

`image_index` identifies the traced image object. For an offscreen present
copy, it identifies the traced image that was copied. `captured_swapchain_slot`
is the slot in the trace. `swapchain_slot` is the replay present slot and can
vary across replays with image acquisition order.

The attachment export can add references to extra files under `extras`.

```json
{
  "extras": {
    "depth": { "filename": "screenshot_frame_0_depth.bin" }
  }
}
```
