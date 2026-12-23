# Release procedure

The version in the top-level `project(llama-cpp-tools VERSION X.Y.Z ...)` declaration is the source of truth for CMake, the shared library version, the installed CMake package version and pkg-config metadata.

## Version policy

Use stable SemVer tags of the exact form `vMAJOR.MINOR.PATCH`. The next planned release is v0.2.0 (the repository already has v0.1.0).

- Patch: bug fixes that preserve the public API and ABI.
- Minor: new functionality, or incompatible API changes while the library is pre-1.0. Document incompatible changes.
- Major: incompatible changes after 1.0.0, including ABI changes.

The existing shared library SONAME uses the major version (currently 0). Keep the SONAME unchanged only while maintaining shared-library ABI compatibility; if a future pre-1.0 minor release breaks ABI, bump the SONAME deliberately and document the migration. The installed CMake package uses same-minor compatibility while pre-1.0.

Do not move, delete or reuse published tags. Create annotated tags for releases; the old lightweight v0.1.0 tag is left unchanged.

## GitHub gates

Configure GitHub's repository settings (not something a workflow can enforce by itself):

1. Protect `main` with pull requests, required reviews as appropriate, and required status checks `Build and test (GCC)` and `Build and test (Clang)`. Disallow force pushes and deletion.
2. Add a tag ruleset for `v*` so only release maintainers can create tags; restrict updates and deletions.
3. Keep the GitHub Actions default token read-only where possible. The publish job alone requests `contents: write`.

The CI workflow builds and runs the tests with GCC and Clang, then installs the library and builds/runs independent CMake and pkg-config consumers. The release workflow only runs on tags, verifies the tag format and annotated status, checks that the tagged commit is reachable from `origin/main`, checks that the tag matches the CMake project version, and reruns CI for that exact commit. Any failed gate blocks publication.

## Cut a release

1. Update the project version and CHANGELOG.md through a normal pull request.
2. Merge only when both CI checks pass.
3. Update your local main, confirm you're on the intended commit, create an annotated tag, and push only that tag:

   ```sh
   git switch main
   git pull --ff-only origin main
   git tag -a v0.2.0 -m "Release v0.2.0"
   git push origin v0.2.0
   ```

4. Verify the Release workflow completes. It creates a GitHub release with generated release notes, a versioned source tarball and SHA-256 checksum. The tarball is built from the tagged commit, not the working tree.

   ```sh
   sha256sum -c llama-cpp-tools-0.2.0.tar.gz.sha256
   ```

This workflow intentionally stops at source releases. Existing DEB, Arch and RPM packaging recipes are left untouched until distro packaging is addressed; do not treat those recipes as ready for 0.2.0. Official package builds should use the tagged source, version and verified checksum.
