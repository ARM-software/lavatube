import json
import struct
import sys
from pathlib import Path


png_path, frame, boundary, kind = sys.argv[1:]
png_path = Path(png_path)
metadata = json.loads(png_path.with_suffix(".json").read_text())
with png_path.open("rb") as png:
	header = png.read(26)
assert header[:8] == b"\x89PNG\r\n\x1a\n"
assert header[12:16] == b"IHDR"
width, height, bits, color_type = struct.unpack(">IIBB", header[16:])

assert metadata["schema_version"] == 1
assert metadata["frame"] == int(frame)
assert metadata["boundary_type"] == boundary
assert bits == 8 and color_type == 6
assert metadata["source"]["extent"] == [width, height]
assert metadata["source"]["kind"] == kind
assert metadata["source"]["format"].startswith("VK_FORMAT_")
assert metadata["source"]["image_index"] >= 0
assert metadata["frame_end"]["thread"] >= 0
assert metadata["frame_end"]["packet"] >= 0
if int(frame) > 0:
	assert metadata["frame_start"]["thread"] >= 0
	assert metadata["frame_start"]["packet"] >= 0
else:
	assert "frame_start" not in metadata
if kind == "swapchain":
	assert metadata["source"]["swapchain_index"] >= 0
	assert metadata["source"]["swapchain_slot"] >= 0
	assert metadata["swapchain"]["captured"]["extent"] == [width, height]
else:
	assert "swapchain" not in metadata
