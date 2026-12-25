# Building open-wallpaper-engine

OWE is built with [lito](https://github.com/litocpp/lito).  

## Requirements

| Dependency | Version | Notes |
|------------|---------|-------|
| Clang | 22+ | C++20 modules toolchain |
| lito | 0.8.10+ | C++ builder |
| CMake | 4.0+ | used for CMake dependencies |
| Ninja | recent | CMake dependency builds |
| pkg-config | - | system dependency discovery |
| Vulkan SDK | 1.1+ | loader and headers |
| Wayland client, wayland-scanner, X11, XCB, XCB RandR, xkbcommon | - | Linux window backends |
| liblz4 | - | `.pkg` decompression |
| OpenAL Soft | - | Headers and `openal.pc` for builds; optional shared library at runtime for Scene spatial audio |

The complete release environment is declared in `environment.yml`.

## Build

The default workspace members build both standalone CLIs:

```bash
lito build --profile release
```

Build an individual binary when only one surface is needed:

```bash
lito build -p owe-cli-scene --profile release
lito build -p owe-cli-web --profile release
```

Release binaries are written under:

```text
build/release/bin/owe-cli-scene/owe-scene
build/release/bin/owe-cli-web/owe-web
```

On Linux, use `OWE_WINDOW_BACKEND=x11` or `OWE_WINDOW_BACKEND=wayland` to select
a window backend. `WP_HEADLESS=1` and `--screenshot` run the Scene CLI without
opening a window. To install both previews with the same executable paths as
the prebuilt ZIP and stage the Web CLI's CEF runtime, run:

```bash
lito install -p owe-cli-scene -p owe-cli-web --profile release --prefix "$PWD/build/preview"
```

Run the [preview examples](README.md#standalone-viewer) from `build/preview`.

## Plugin bundle

The release helper builds and installs `waywallen-bridge`, invokes lito for the OWE
plugin, and packages:

```bash
./scripts/build_waywallen_plugin.sh
```

The script uses the `appimage` profile for OWE by default. It enables ThinLTO and
keeps line tables for the separate debug symbols archive. Set `LITO_PROFILE` to
override it. The bridge uses `release` when building with `appimage` so older
Waywallen revisions can still build.

The script writes two packages to `dist/`:

```text
open-wallpaper-engine-<version>-linux-<arch>.zip       scene renderer
open-wallpaper-engine-web-<version>-linux-<arch>.zip   web renderer (CEF)
```

They are built from one tree: the scene and web CLIs are separate lito
features, so each package only carries its own renderer and its own runtime
libraries. The script also writes `debug-symbols-linux-<arch>.zip` to `dist/`.

With the bridge already installed, build and install the local plugin with:

```bash
lito install -p owe-waywallen-plugin --prefix ../install --profile debug
```

The command above installs the scene variant. To install the web variant beside
it, select both its runtime dependency and its plugin manifest:

```bash
OWE_WAYWALLEN_VARIANT=web lito install -p owe-waywallen-plugin \
  --no-default-features --features web --prefix ../install --profile debug
```

The daemon's `--ipc` argument selects the bridge without opening a preview window.

The scene bundle contains:

```text
plugin.toml
files.txt
i18n/
bin/owe-scene
bin/lib/            FFmpeg, libjxl and friends
```

The web bundle is the same shape with `bin/weweb/owe-web` and the CEF runtime
(`libcef.so`, `locales/`, `resources.pak`) instead. Neither bundle carries the
Workshop source any more: browsing ships with Waywallen itself.

### Publishing the split packages

Release a Waywallen build that contains both the built-in Workshop source and
the daemon change that accepts `entry_version: 0` first. This is a hard
prerequisite, not advice: the update manifests carry `entry_version: 0` (the
packages themselves have no Lua entry, so they must not declare one), and a
daemon without that change rejects the package as unsupported instead of
upgrading to it. Publishing first would strand every existing installation on
0.4.2.

Then run the OWE package workflow for both Linux architectures. It checks loader startup before zipping and checks the manifests,
inventories and renderer layout of both ZIPs before upload.

Once all four renderer assets are published, generate both live update manifests
from the same release response and publish them together:

```bash
python3 scripts/update_release_manifest.py --package both --tag v0.5.0 --dry-run
python3 scripts/update_release_manifest.py --package both --tag v0.5.0
```

For a local rehearsal, add `--release-json path/to/release.json` with a saved
release response containing asset digests. `--dry-run` prints the result without
writing the manifests. Until both manifests are ready, keep the existing
0.4.2 manifest intact so existing installations still resolve the combined
package. After publishing both manifests, test fresh scene and web installs and
the 0.4.2-to-0.5.0 in-place scene update followed by on-demand web installation.
