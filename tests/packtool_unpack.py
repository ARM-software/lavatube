#!/usr/bin/env python3
"""Exercise unpack confinement through the actual packtool command."""

from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile


def main():
    packtool = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(prefix="packtool-unpack-") as temporary:
        root = Path(temporary)
        outside = root / "outside"
        outside.mkdir()
        victim = outside / "victim"
        victim.write_bytes(b"untouched")

        def unpack(name, entries, succeeds, prepare=None):
            archive = root / (name + ".zip")
            output = root / name
            with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_STORED) as packed:
                for entry, data in entries.items():
                    packed.writestr(entry, data)
            if prepare:
                prepare(output)
            result = subprocess.run(
                [packtool, "unpack", str(output), str(archive)],
                cwd=root, capture_output=True, text=True, timeout=30,
            )
            assert (result.returncode == 0) == succeeds, result.stdout + result.stderr
            assert victim.read_bytes() == b"untouched"
            return output

        output = unpack("normal", {"file": b"contents", "empty": b""}, True)
        assert (output / "file").read_bytes() == b"contents"
        assert (output / "empty").read_bytes() == b""
        unpack("normal", {"file": b"updated", "empty": b""}, True)
        assert (output / "file").read_bytes() == b"updated"
        unpack("traversal", {"../outside/victim": b"bad"}, False)
        unpack("absolute", {str(victim): b"bad"}, False)

        def parent_link(output):
            output.mkdir()
            (output / "link").symlink_to(outside, target_is_directory=True)

        unpack("parent", {"link/victim": b"bad"}, False, parent_link)

        def leaf_link(output):
            output.mkdir()
            (output / "victim").symlink_to(victim)

        output = unpack("leaf", {"victim": b"replacement"}, True, leaf_link)
        assert not (output / "victim").is_symlink()
        assert (output / "victim").read_bytes() == b"replacement"

        def root_link(output):
            output.symlink_to(outside, target_is_directory=True)

        unpack("root", {"victim": b"bad"}, False, root_link)
        def regular_file(output):
            output.write_bytes(b"existing file")

        unpack("not-directory", {"victim": b"bad"}, False, regular_file)


if __name__ == "__main__":
    main()
