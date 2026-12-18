# Screenshot metadata

Final color images are the primary output for GPU and driver verification. The
same trace can produce legitimate pixel differences across implementations or
between runs. Depth, stencil, and shader and render-pass information can help
explain whether a difference involves shading, geometry, or visibility. Capture
the same information for both Golden and Replay so comparison tools can measure
where those signals agree or differ before asking an image model to interpret
the result.

## 1. Write a JSON sidecar with every screenshot

Have `lava-replay --screenshots` write `screenshot_frame_N.json` alongside
`screenshot_frame_N.png`, using the same configured prefix. Use a versioned
schema that can later reference additional files. Populate it from information
already available during replay.

- Record the zero-based global frame number, the kind of frame boundary, and
  the end packet as a trace thread ID and a thread-local packet number. Include
  a start packet when a recorded start boundary can be identified. If callers
  later need the whole frame's packet ranges, represent those per thread.
- Record the PNG dimensions and encoding, and separately record the Vulkan
  format, extent, and orientation of the image read back. Replay can read a
  virtual swapchain image or an image named by an explicit frame boundary.
- Include trace IDs for the swapchain and source image or attachment where
  available. Include swapchain extent, surface transform, present mode, and
  damage regions when applicable and available. Label captured settings and
  effective replay settings separately when both are available.

Present-specific fields are optional because explicit frame boundaries can
identify an image without a swapchain. A screenshot can have a sidecar as soon
as the PNG is available, without additional GPU readback. The existing entry
points are in [hardcode_read.cpp](../../src/hardcode_read.cpp) and
[replay_screenshot.cpp](../../src/replay_screenshot.cpp).

## 2. Export available attachments on request

Add a `--screenshot-metadata` option to select additional outputs for the
requested screenshot frames. Start with stored, single-sample depth and stencil
attachments that are available for readback. Save raw values for numeric
comparisons and reference the files from the sidecar. Record the pass and command
position, attachment and image IDs, aspect, format, mip, layer, sample count,
render area, and the relation to screenshot coordinates where known.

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

## 3. Retain information that replay would otherwise discard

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

## 4. Compare two bundles offline

Build a tool that reads the Golden and Replay manifests and produces comparison
artifacts without rerunning either GPU. Match the frame and attachment sources
using trace and pass information. Check coordinate alignment and depth or
stencil representation before making pixel-level comparisons. Report missing or
incompatible inputs alongside the comparisons that are possible.

Compute image differences and summarize affected regions with measured color,
depth, and stencil changes where available. Produce a structured report and
matching crops of Golden and Replay, with the same coordinates and scale. Add
color and attachment difference maps where they help explain a region.

## Example JSON

Minimal example (we may want to add a lot more info):

```json
{
  "schema_version": 1,
  "replay_provenance": {},
  "frame": 5,
  "end_position": { "thread": 1, "packet": 5125 },
  "boundary_type": "vkQueuePresentKHR",
  "source": {
    "extent": [ 1024, 768 ],
    "format": "VK_FORMAT_B8G8R8A8_UNORM",
    "kind": "swapchain",
    "image_index": 12,
    "swapchain_index": 3,
    "swapchain_slot": 1,
    "pre_transform": "VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR"
  }
}
```

`image_index` is our globally unique index for the image object (real, not
virtual), while `swapchain_slot` is the rotating index of the swapchain image
inside the swapchain (the slot can be legitimately non-deterministic between
replays, as the order in which swapchain images are given from the Vulkan
implementation can vary based on timing factors).

Later we can add:
```json
  "damage_regions": {},
  "extras": {
    "<filename>": {}
  }
```

to store damage regions (if used) and extra output files (if created) that
contain more information.
