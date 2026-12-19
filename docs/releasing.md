# Releasing NiriCapture

This page documents the local release and package workflow. It intentionally
complements, rather than replaces, `README.md`, which is maintained separately.

## Versioning and tags

- The release version lives in `CMakeLists.txt` (`project(NiriCapture VERSION ...)`)
  and in the top release entry of `docs/changelog/releases.json`.
- NiriCapture tags use `v<version>`, for example `v0.8.0`. Upstream HyprCapture
  entries keep their historical `v<version>-v<hyprland>` tags and link to
  `gfhdhytghd/HyprCapture`.
- Keep the CMake version and the newest changelog `version` equal.

## Building the release archive

Use a fresh Release build against system packages. The launcher is only built
when `wayland-client` and `wayland-scanner` are found, so verify that
`niricapture-launch` is present before packaging.

```sh
umask 022
rm -rf build
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
  -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build -j"$(nproc)"
cmake --build build --target package
```

CPack writes the archive and its SHA-256 checksum to `build/package/`:

```text
build/package/niricapture-<version>-linux-<arch>.tar.gz
build/package/niricapture-<version>-linux-<arch>.tar.gz.sha256
```

The archive has a versioned top-level directory and contains:

```text
usr/bin/niricapture-launch
usr/bin/niricapture-ui
usr/bin/niricapture-ocr
usr/share/doc/niricapture/LICENSE
usr/share/doc/niricapture/config.ini
```

The three executables must stay together in the same `usr/bin` directory: the
launcher resolves `niricapture-ui` as its sibling. Binaries are stripped for the
archive and dynamically link against the host Qt 6, LayerShellQt, GLib/GIO,
OpenSSL, ICU, Wayland, and C++ runtime libraries; they are not a bundled
AppImage or portable static build.

## Verifying the archive

```sh
tar -tzvf build/package/niricapture-0.8.0-linux-x86_64.tar.gz
(cd build/package && sha256sum -c niricapture-0.8.0-linux-x86_64.tar.gz.sha256)
stage=$(mktemp -d)
tar -xzf build/package/niricapture-0.8.0-linux-x86_64.tar.gz -C "$stage"
root="$stage/niricapture-0.8.0-linux-x86_64"
"$root/usr/bin/niricapture-launch" --help
QT_QPA_PLATFORM=offscreen "$root/usr/bin/niricapture-ui" --help
"$root/usr/bin/niricapture-ocr" --help
if ldd "$root/usr/bin/niricapture-launch" "$root/usr/bin/niricapture-ui" \
    "$root/usr/bin/niricapture-ocr" | grep -q 'not found'; then
  exit 1
fi
python3 tests/launcher_discovery_test.py \
  "$root/usr/bin/niricapture-launch" "$root/usr/bin/niricapture-ui"
rm -rf "$stage"
```

The install rules normalize directory modes to `0755`; CPack uses the umask for
the archive file itself, so build packages with `umask 022`.

For a live package check, start the extracted `niricapture-launch` from the real
niri session and confirm the overlay, a saved PNG, the `niricapture-*` layer
namespaces, and that no overlay or launcher process remains after exit.

## Release checklist

1. Update `CMakeLists.txt` and `docs/changelog/releases.json` for the release
   version and notes.
2. Regenerate and check the changelog page:

   ```sh
   python3 docs/changelog/build.py
   python3 docs/changelog/build.py --check
   ```

3. Run a fresh Debug configure with `-DBUILD_TESTING=ON`, the full `ctest`, and
   record only the pre-existing baseline failures. Build and verify the Release
   package as above.
4. Commit the changed files explicitly (never `git add -A` or `git commit -a`),
   then create the local annotated tag, for example:

   ```sh
   git tag -a v0.8.0 -m "NiriCapture 0.8.0"
   ```

5. Publishing requires explicit approval. The changelog site is intentionally
   not deployed from `niri-port` yet: `.github/workflows/pages.yml` currently
   triggers on `master`. Switch that branch trigger back to `niri-port` when the
   release is published (the site deploys only for `docs/**` or workflow changes
   on that branch, or a manual dispatch; pushing a tag does not trigger it).
   Then push the branch and tag to `origin` only, create the GitHub release,
   copy its exact UTC `published_at` into `releases.json`, regenerate
   `docs/index.html`, and run `docs/changelog/build.py --verify-github -`
   against `ourseraphiel/NiriCapture`. Never force-push.
