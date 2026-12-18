# Release checklist

- [ ] **Choose the candidate.** Record the commit, version, artifacts, and supported platforms. Start from a clean
  checkout with pinned recursive submodules.
- [ ] **Check versions.** CMake checks that the project version matches `LAVATUBE_VERSION_*` in
  [lavatube.h](../src/lavatube.h). Use the same version for the `vX.Y.Z` tag. If shipping the APK, verify its
  `versionName` matches the release, `versionCode` exceeds any previously distributed APK for the same app ID, and
  release signing is correct. [Gradle settings](../android/replay/build.gradle)
- [ ] **Review the docs.** Check the [README](../README.md) against what ships. Refresh or date the metrics in
  [Goals.md](Goals.md) and verify the status and impact of [known issues](KNOWN_ISSUES.md). Approve a versioned entry in
  `RELEASE_NOTES.md` covering highlights, compatibility, and limitations.
- [ ] **Test the artifacts.** Build from the extracted source tarball. Run the selected Release tests and smoke-test
  capture and replay from the extracted binary tarball. For an APK, verify install and replay on each advertised ABI.
  Record the tested platforms, drivers, and any skips.
- [ ] **Publish.** Tag the tested commit, then publish the approved notes, artifacts, license notices, and SHA-256
  checksums. Download the published artifacts and verify their checksums.
