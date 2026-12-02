# Releasing

Releases are built from a Git tag. The tag triggers `.github/workflows/release.yml`,
which builds both packages and publishes a GitHub release with stable download
names.

## One command

Make sure `main` is green in Actions and the working tree is clean, then:

```
./scripts/release.sh 0.2.0
```

The script:

1. Refuses to run off `main`, with uncommitted changes, behind `origin/main`,
   or with an existing tag.
2. Updates the `project(jocasta VERSION ...)` line in `CMakeLists.txt` and
   commits it as `Release v0.2.0` when the version changes.
3. Creates an annotated tag `v0.2.0`.
4. Pushes `main` and the tag.

The release workflow then builds:

- `Jocasta-0.2.0-x86_64.AppImage` and a stable copy `Jocasta-x86_64.AppImage`
- `Jocasta-0.2.0-Setup.exe` and a stable copy `Jocasta-Setup.exe`
- `SHA256SUMS` for both stable downloads

and attaches them to the GitHub release for the tag.

## Stable download links

These always point at the newest published release:

- https://github.com/QuantaMath/jocasta/releases/latest/download/Jocasta-x86_64.AppImage
- https://github.com/QuantaMath/jocasta/releases/latest/download/Jocasta-Setup.exe
- https://github.com/QuantaMath/jocasta/releases/latest/download/SHA256SUMS

## Watching the build

```
gh run watch
gh release view v0.2.0
```

The release appears after both the Linux AppImage and Windows installer jobs
finish. The publish job runs only for `v*` tags; `workflow_dispatch` on the
Release workflow builds the artifacts without creating a release.

## Manual fallback

```
# with the CMake version already updated and committed
git tag -a v0.2.0 -m "Jocasta 0.2.0"
git push origin main v0.2.0
```

## Notes

- The AppImage builds MuPDF and SQLite from source so it runs with glibc 2.35
  or newer. MuPDF is AGPL-3.0; the source for the released binaries is this
  repository, and `THIRD_PARTY.md` lists the licenses.
- The Windows installer bundles the MSYS2 runtime DLLs and the license files.
  The workflow installs NSIS from the MSYS2 UCRT64 repository.
- A failed build can be retried from the Actions run page. The tag and release
  stay in place; rerunning does not create a duplicate release.
