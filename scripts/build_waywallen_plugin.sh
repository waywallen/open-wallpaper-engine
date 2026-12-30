#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ENV_FILE="$PROJECT_DIR/environment.yml"
ENV_NAME="${OWE_CONDA_ENV:-owe-plugin}"
ENV_PREFIX="${OWE_CONDA_PREFIX:-$PROJECT_DIR/build/conda-envs/$ENV_NAME}"
WAYWALLEN_REF="${WAYWALLEN_REF:-main}"
WAYWALLEN_SRC="${WAYWALLEN_SRC:-$PROJECT_DIR/build/waywallen-src}"
BRIDGE_INSTALL_DIR="${BRIDGE_INSTALL_DIR:-$PROJECT_DIR/build/waywallen-bridge-install}"
SCENE_DIR="$PROJECT_DIR/build/waywallen-plugin-scene"
WEB_DIR="$PROJECT_DIR/build/waywallen-plugin-web"
SYMBOLS_DIR="$PROJECT_DIR/build/waywallen-plugin-symbols"
DIST_DIR="${DIST_DIR:-$PROJECT_DIR/dist}"
PACKAGE_NAME="open-wallpaper-engine"

info() { printf '\n\033[1;36m==> %s\033[0m\n' "$*"; }
fail() { printf '\033[1;31mERROR:\033[0m %s\n' "$*" >&2; exit 1; }

profile="${LITO_PROFILE:-appimage}"
bridge_profile="$profile"
if [[ "$profile" == appimage ]]; then
    # Older Waywallen refs only provide the built-in profiles.
    bridge_profile=release
fi

host_arch="$(uname -m)"
case "$host_arch" in
    x86_64)
        CONDA_TARGET="linux-64"
        CONDA_GBM_ARCH="x86_64"
        ;;
    aarch64|arm64)
        CONDA_TARGET="linux-aarch64"
        CONDA_GBM_ARCH="aarch64"
        ;;
    *) fail "unsupported host architecture for conda target packages: $host_arch" ;;
esac
ENV_MERGED_FILE="$PROJECT_DIR/build/environment-${CONDA_TARGET}.yml"
CONDA_TARGET_PACKAGES=(
    "clang_${CONDA_TARGET}=22"
    "clangxx_${CONDA_TARGET}=22"
    # Vui's plugin needs std::quoted stream operators from import std.
    "libstdcxx-devel_${CONDA_TARGET}=16"
    "libstdcxx=16"
    "sysroot_${CONDA_TARGET}=2.28"
    "mesa-libgbm-devel-conda-${CONDA_GBM_ARCH}=23.1.4"
)

command -v conda >/dev/null || fail "conda not found"
command -v curl >/dev/null || fail "curl not found"
command -v git >/dev/null || fail "git not found"
command -v python3 >/dev/null || fail "python3 not found"
[[ -f "$ENV_FILE" ]] || fail "missing $ENV_FILE"

if [[ -n "${LITO_BIN:-}" ]] && "$LITO_BIN" --help >/dev/null 2>&1; then
    info "Using lito: $LITO_BIN"
else
    info "Installing lito"
    curl -fsSL https://raw.githubusercontent.com/litocpp/lito/main/install.sh | bash
    LITO_BIN="$HOME/.local/bin/lito"
    [[ -x "$LITO_BIN" ]] || fail "lito installer did not create $LITO_BIN"
fi

export XDG_CACHE_HOME="${XDG_CACHE_HOME:-$PROJECT_DIR/build/.cache}"
export CONDARC="${CONDARC:-$PROJECT_DIR/build/condarc}"
if [[ ! -f "$CONDARC" ]]; then
    mkdir -p "$(dirname "$CONDARC")"
    {
        printf 'channels:\n'
        printf '  - conda-forge\n'
        printf '  - nodefaults\n'
        printf 'channel_priority: strict\n'
        printf 'default_channels: []\n'
        printf 'auto_activate_base: false\n'
    } > "$CONDARC"
fi

case "$BRIDGE_INSTALL_DIR" in
    "$PROJECT_DIR"/build/*) ;;
    *) fail "BRIDGE_INSTALL_DIR must stay under $PROJECT_DIR/build" ;;
esac
info "Writing merged conda env: $ENV_MERGED_FILE"
mkdir -p "$(dirname "$ENV_MERGED_FILE")"
python3 - "$ENV_FILE" "$ENV_MERGED_FILE" "${CONDA_TARGET_PACKAGES[@]}" <<'PY'
import sys
from pathlib import Path

src = Path(sys.argv[1])
dst = Path(sys.argv[2])
extras = sys.argv[3:]

lines = src.read_text().splitlines()
existing = set()
in_dependencies = False
for raw in lines:
    line = raw.split("#", 1)[0].rstrip()
    if line.strip() == "dependencies:":
        in_dependencies = True
        continue
    if not in_dependencies:
        continue
    stripped = line.strip()
    if stripped.startswith("- "):
        existing.add(stripped[2:].strip())

extras = [pkg for pkg in extras if pkg not in existing]
if extras:
    insert_at = len(lines)
    for idx, raw in enumerate(lines):
        if raw.strip() == "- llvm-tools=22":
            insert_at = idx + 1
            break

    additions = [f"  - {pkg}" for pkg in extras]
    if insert_at < len(lines) and lines[insert_at].strip():
        additions.append("")
    lines[insert_at:insert_at] = additions

dst.write_text("\n".join(lines) + "\n")
PY

info "Preparing conda env: $ENV_PREFIX"
set +u
# shellcheck disable=SC1091
source "$(conda info --base)/etc/profile.d/conda.sh"
set -u

if [[ -d "$ENV_PREFIX/conda-meta" ]]; then
    conda env update -p "$ENV_PREFIX" -f "$ENV_MERGED_FILE" --prune
else
    conda env create -p "$ENV_PREFIX" -f "$ENV_MERGED_FILE"
fi

set +u
conda activate "$ENV_PREFIX"
set -u

command -v patchelf >/dev/null || fail "patchelf not found; install it before building the package"
command -v llvm-objcopy >/dev/null || fail "llvm-objcopy not found"
command -v patchelf >/dev/null || fail "patchelf not found"
command -v wayland-scanner >/dev/null || fail "wayland-scanner not found"

if [[ ! -d "$WAYWALLEN_SRC/.git" ]]; then
    if [[ -e "$WAYWALLEN_SRC" ]]; then
        fail "$WAYWALLEN_SRC exists but is not a git checkout"
    fi
    info "Fetching waywallen"
    git clone https://github.com/waywallen/waywallen.git "$WAYWALLEN_SRC"
fi

info "Selecting waywallen bridge ref: $WAYWALLEN_REF"
if git -C "$WAYWALLEN_SRC" fetch --quiet origin "$WAYWALLEN_REF" 2>/dev/null; then
    git -C "$WAYWALLEN_SRC" -c advice.detachedHead=false checkout --force FETCH_HEAD
else
    git -C "$WAYWALLEN_SRC" fetch --quiet origin
    git -C "$WAYWALLEN_SRC" -c advice.detachedHead=false checkout --force "$WAYWALLEN_REF"
fi

info "Preparing shared waywallen build dependencies"
FFMPEG_VERSION="${FFMPEG_VERSION:-n7.1.6}" bash "$WAYWALLEN_SRC/scripts/build_ffmpeg.sh"
bash "$WAYWALLEN_SRC/scripts/copy_syslibs.sh"

info "Cleaning install prefixes"
rm -rf "$BRIDGE_INSTALL_DIR" "$SCENE_DIR" "$WEB_DIR"
mkdir -p "$BRIDGE_INSTALL_DIR" "$SCENE_DIR" "$WEB_DIR" "$DIST_DIR"

info "Building waywallen bridge ($bridge_profile)"
"$LITO_BIN" -C "$WAYWALLEN_SRC" install -p waywallen-bridge \
    --no-config \
    --profile "$bridge_profile" \
    --prefix "$BRIDGE_INSTALL_DIR" \
    --config "tools.pkg-config.search-path=[\"$CONDA_PREFIX/lib/pkgconfig\"]"

# The scene renderer and the CEF web renderer ship as separate packages: CEF is
# 372 MB extracted and a scene-only install should not pay for it. Both build
# from the same tree, so the second install reuses the compiled objects.
info "Building open-wallpaper-engine scene package"
OWE_WAYWALLEN_VARIANT=scene OWE_WAYWALLEN_PLUGIN_BUNDLE_LAYOUT=ON "$LITO_BIN" install \
    -p owe-waywallen-plugin \
    --no-config \
    --no-default-features \
    --features scene \
    --profile "$profile" \
    --prefix "$SCENE_DIR" \
    --config "tools.pkg-config.search-path=[\"$BRIDGE_INSTALL_DIR/lib/pkgconfig\",\"$CONDA_PREFIX/lib/pkgconfig\"]"

info "Building open-wallpaper-engine web package"
OWE_WAYWALLEN_VARIANT=web OWE_WAYWALLEN_PLUGIN_BUNDLE_LAYOUT=ON "$LITO_BIN" install \
    -p owe-waywallen-plugin \
    --no-config \
    --no-default-features \
    --features web \
    --profile "$profile" \
    --prefix "$WEB_DIR" \
    --config "tools.pkg-config.search-path=[\"$BRIDGE_INSTALL_DIR/lib/pkgconfig\",\"$CONDA_PREFIX/lib/pkgconfig\"]"

info "Packaging Open Wallpaper Engine packages"
rm -f "$DIST_DIR"/*.zip
plugin_version="$(sed -n 's/^version = "\([^"]*\)"$/\1/p' "$SCENE_DIR/plugin.toml")"
[[ -n "$plugin_version" ]] || fail "plugin version not found in $SCENE_DIR/plugin.toml"
system_name="$(uname -s | tr '[:upper:]' '[:lower:]')"
scene_path="$DIST_DIR/$PACKAGE_NAME-$plugin_version-$system_name-$host_arch.zip"
web_path="$DIST_DIR/$PACKAGE_NAME-web-$plugin_version-$system_name-$host_arch.zip"

info "Packaging renderer debug symbols"
rm -rf "$SYMBOLS_DIR"
scene_bin="bin/owe-scene"
web_bin="bin/weweb/owe-web"
for entry in "$SCENE_DIR:$scene_bin" "$WEB_DIR:$web_bin"; do
    package_dir="${entry%%:*}"
    binary="${entry#*:}"
    [[ -f "$package_dir/$binary" ]] || fail "missing renderer binary: $package_dir/$binary"
    mkdir -p "$SYMBOLS_DIR/$(dirname "$binary")"
    llvm-objcopy --only-keep-debug "$package_dir/$binary" "$SYMBOLS_DIR/$binary.debug"
    llvm-objcopy --strip-unneeded "$package_dir/$binary"
    llvm-objcopy --add-gnu-debuglink="$SYMBOLS_DIR/$binary.debug" "$package_dir/$binary"
done

info "Bundling runtime libraries"
# The renderers link FFmpeg and libjxl out of the conda environment. The
# dynamic loader matches library names exactly (libavcodec.so.61 is not
# libavcodec.so.63) and every distribution ships a different FFmpeg major, so
# a package without its own copies only starts on the distribution it was
# built on. Carry whatever the binaries resolved against in the build
# environment rather than listing versions that go stale.
max_glibc() {
    # Highest glibc symbol version a file needs; empty when it needs none.
    readelf --version-info "$1" 2>/dev/null \
        | grep -oE 'GLIBC_[0-9]+(\.[0-9]+)+' | sed 's/^GLIBC_//' | sort -V | tail -1
}

# What this machine's Waywallen already requires: the bridge it installs plus
# the FFmpeg/libjxl it builds. A plugin package may carry that same FFmpeg, so
# comparing a bundled library against the renderer binary alone rejects the
# very libraries the host already ships. What must not happen is a host-copied
# library dragging the requirement above what Waywallen itself needs.
host_glibc_floor() {
    local floor="" value candidate
    for candidate in "$BRIDGE_INSTALL_DIR"/lib/lib*.so*; do
        [[ -e "$candidate" ]] || continue
        value="$(max_glibc "$candidate")"
        [[ -n "$value" ]] || continue
        if [[ -z "$floor" ]] \
            || [[ "$(printf '%s\n%s\n' "$floor" "$value" | sort -V | tail -1)" == "$value" \
                && "$value" != "$floor" ]]; then
            floor="$value"
        fi
    done
    # Only the conda build tree is ours; a system toolchain has nothing to
    # compare against and the bridge is the only reference left.
    if [[ -n "${CONDA_PREFIX:-}" ]]; then
        for candidate in "$CONDA_PREFIX"/lib/libav*.so.* \
            "$CONDA_PREFIX"/lib/libsw*.so.* \
            "$CONDA_PREFIX"/lib/libjxl*.so.*; do
            [[ -e "$candidate" ]] || continue
            value="$(max_glibc "$candidate")"
            [[ -n "$value" ]] || continue
            if [[ -z "$floor" ]] \
                || [[ "$(printf '%s\n%s\n' "$floor" "$value" | sort -V | tail -1)" == "$value" \
                    && "$value" != "$floor" ]]; then
                floor="$value"
            fi
        done
    fi
    printf '%s' "$floor"
}
HOST_GLIBC_FLOOR="$(host_glibc_floor)"

bundle_runtime_libraries() {
    local package_dir="$1" binary="$2" name
    local ceiling
    ceiling="$(max_glibc "$package_dir/$binary")"
    [[ -n "$ceiling" ]] || fail "cannot read the glibc requirement of $binary"
    if [[ -n "$HOST_GLIBC_FLOOR" ]] \
        && [[ "$(printf '%s\n%s\n' "$ceiling" "$HOST_GLIBC_FLOOR" | sort -V | tail -1)" == "$HOST_GLIBC_FLOOR" ]]; then
        ceiling="$HOST_GLIBC_FLOOR"
    fi
    mkdir -p "$package_dir/bin/lib"
    while read -r name; do
        [[ -n "$name" ]] || continue
        case "$name" in
            # The rule for this list: a library belongs here when it has to
            # agree with something on the user's machine rather than with the
            # code in this package.

            # glibc is a loader plus a libc that have to agree with each other
            # and with the kernel.
            libc.so.*|libm.so.*|libpthread.so.*|libdl.so.*|librt.so.*|libresolv.so.*|libnsl.so.*|libutil.so.*|ld-linux*)
                continue ;;
            # The GPU stack has to match the user's driver.
            libdrm.so.*|libgbm.so.*|libva.so.*|libva-drm.so.*|libva-x11.so.*)
                continue ;;
            libGL.so.*|libEGL.so.*|libGLX.so.*|libGLdispatch.so.*|libvulkan.so.*)
                continue ;;
            # The desktop stack has to match the user's running session. NSS in
            # particular loads its PKCS#11 modules through dlopen, which ldd
            # never sees, so a bundled libnss3 with host modules fails only at
            # run time -- exactly the silent breakage this patch exists to end.
            libX11.so.*|libXext.so.*|libXrender.so.*|libXi.so.*|libXcursor.so.*)
                continue ;;
            libXrandr.so.*|libXfixes.so.*|libXcomposite.so.*|libXdamage.so.*|libXau.so.*|libXdmcp.so.*|libxcb*.so.*)
                continue ;;
            libwayland-*.so.*|libxkbcommon.so.*)
                continue ;;
            libgtk-*.so.*|libgdk-*.so.*|libglib-*.so.*|libgobject-*.so.*|libgio-*.so.*|libgmodule-*.so.*)
                continue ;;
            libpango*.so.*|libcairo*.so.*|libatk*.so.*|libatspi.so.*)
                continue ;;
            # NSS and NSPR ship without a version suffix in the name.
            libnss*|libnspr*|libsmime*|libplc*|libplds*|libsoftokn*|libfreebl*)
                continue ;;
            # Conda shims that call into the host's X11 / Wayland / font stack.
            # They are not covered by the patterns above because the name says
            # -x11 or the library family has no version suffix.
            libX11-xcb.so.*|libxkbcommon-x11.so.*|libXss.so.*)
                continue ;;
            libgdk_pixbuf-2.0.so.*|libfontconfig.so.*|libfreetype.so.*|libharfbuzz.so.*|libexpat.so.*)
                continue ;;
            # Audio backends talk to the user's sound server.
            libasound.so.*|libpulse*.so.*|libopenal.so.*|libpipewire*.so.*|libspa-*.so.*|libdbus-1.so.*)
                continue ;;
        esac
        if [[ -e "$CONDA_PREFIX/lib/$name" ]]; then
            # A library copied from the host (waywallen's copy_syslibs.sh seeds
            # the prefix with a few) can require a newer glibc than the
            # renderer was built against. That fails at load time on every
            # distribution older than the build machine -- the exact symptom
            # this bundling exists to prevent.
            local needed
            needed="$(max_glibc "$CONDA_PREFIX/lib/$name")"
            if [[ -n "$needed" && -n "$ceiling" ]] \
                && [[ "$(printf '%s\n%s\n' "$ceiling" "$needed" | sort -V | tail -1)" == "$needed" \
                     && "$needed" != "$ceiling" ]]; then
                fail "$name needs GLIBC_$needed but this Waywallen only requires GLIBC_$ceiling"
            fi
            # Dereference: the SONAME in a conda environment is usually a
            # symlink to the versioned file, and copying the link alone would
            # ship a dangling entry.
            cp -fLp "$CONDA_PREFIX/lib/$name" "$package_dir/bin/lib/"
        fi
    done < <(LC_ALL=C LD_LIBRARY_PATH="$CONDA_PREFIX/lib" ldd "$package_dir/$binary" 2>/dev/null | awk '/=> \// { print $1 }')

    # The conda build bakes absolute search paths into the libraries it
    # produces. Copied as-is they point at a directory that only exists on the
    # build machine, so every dependency of libavcodec would be missing on a
    # user's system. They all live in bin/lib together, so $ORIGIN is enough.
    local library
    for library in "$package_dir"/bin/lib/*.so*; do
        [[ -e "$library" ]] || continue
        patchelf --force-rpath --set-rpath '$ORIGIN' "$library"
    done
}

finish_package() {
    local package_dir="$1" binary="$2" rpath="$3"
    bundle_runtime_libraries "$package_dir" "$binary"
    [[ -n "$(ls -A "$package_dir/bin/lib")" ]] || fail "no runtime libraries were bundled for $binary"
    # DT_RPATH is inherited by the whole dependency tree while DT_RUNPATH is
    # only consulted for the object declaring it. Without the inherited form the
    # bundled libavcodec cannot find the bundled libiconv sitting beside it.
    patchelf --force-rpath --set-rpath "$rpath" "$package_dir/$binary"
    # Supply only the separately installed bridge, as the daemon does at
    # runtime. Inherited and conda library lookup paths would hide missing
    # bundled libraries. Keep the loader diagnostic and its exit status.
    local dependencies
    if ! dependencies="$(LC_ALL=C LD_LIBRARY_PATH="$BRIDGE_INSTALL_DIR/lib" ldd "$package_dir/$binary" 2>&1)"; then
        fail "ldd failed for $binary: $dependencies"
    fi
    if grep -Fq 'not found' <<< "$dependencies"; then
        fail "$binary has unresolved libraries: $dependencies"
    fi
    if grep -Fq "$CONDA_PREFIX/" <<< "$dependencies"; then
        # The bridge is built against the same conda environment and keeps its
        # search path, so libraries only it needs (libgbm on this machine) still
        # show up under conda. That is the host's contract, not the package's.
        # Only a dependency the package declares itself may not leak.
        local declared leaked=""
        declared="$( { readelf -d "$package_dir/$binary"
                       for library in "$package_dir"/bin/lib/*.so*; do
                           [[ -e "$library" ]] && readelf -d "$library"
                       done; } 2>/dev/null \
            | awk '/NEEDED/ { sub(/.*\[/, ""); sub(/\].*/, ""); print }' | sort -u )"
        while read -r name rest; do
            [[ -n "$name" ]] || continue
            [[ "$rest" == *"$CONDA_PREFIX/"* ]] || continue
            if grep -Fxq "$name" <<< "$declared"; then
                leaked="$leaked $name"
            fi
        done <<< "$dependencies"
        [[ -z "$leaked" ]] || fail "$binary needs conda-only libraries:$leaked"
    fi
    if ! LD_LIBRARY_PATH="$BRIDGE_INSTALL_DIR/lib" timeout 20s "$package_dir/$binary" --help >/dev/null; then
        fail "$binary could not start with the bundled libraries and the host bridge"
    fi
    # files.txt is the package inventory the host reads. The install recipe
    # only knows about its own files, so record what is actually in the package:
    # the renderer and the libraries were added afterwards.
    (cd "$package_dir" && find . -type f ! -path './files.txt' -printf '%P\n' | sort > files.txt)
    [[ -s "$package_dir/files.txt" ]] || fail "empty files.txt for $(basename "$package_dir")"
    info "Bundled $(ls -1 "$package_dir/bin/lib" | wc -l) runtime libraries into $(basename "$package_dir")"
}

finish_package "$SCENE_DIR" "$scene_bin" '$ORIGIN/lib'
# The web renderer keeps its CEF runtime beside itself, so it needs both its own
# directory and the bundled library directory.
finish_package "$WEB_DIR" "$web_bin" '$ORIGIN:$ORIGIN/../lib'

symbols_path="$DIST_DIR/debug-symbols-$system_name-$host_arch.zip"
cmake -E chdir "$SCENE_DIR" cmake -E tar cf "$scene_path" --format=zip .
cmake -E chdir "$WEB_DIR" cmake -E tar cf "$web_path" --format=zip .
python3 "$PROJECT_DIR/scripts/check_waywallen_plugin_zips.py" "$scene_path" "$web_path"
cmake -E chdir "$SYMBOLS_DIR" cmake -E tar cf "$symbols_path" --format=zip .

if [[ -n "${GITHUB_OUTPUT:-}" ]]; then
    scene_output="$scene_path"
    web_output="$web_path"
    symbols_output_path="$symbols_path"
    if [[ "$scene_output" == "$PROJECT_DIR/"* ]]; then
        scene_output="${scene_output#$PROJECT_DIR/}"
    fi
    if [[ "$web_output" == "$PROJECT_DIR/"* ]]; then
        web_output="${web_output#$PROJECT_DIR/}"
    fi
    if [[ "$symbols_output_path" == "$PROJECT_DIR/"* ]]; then
        symbols_output_path="${symbols_output_path#$PROJECT_DIR/}"
    fi
    printf 'zip=%s\n' "$scene_output" >> "$GITHUB_OUTPUT"
    printf 'web_zip=%s\n' "$web_output" >> "$GITHUB_OUTPUT"
    printf 'symbols=%s\n' "$symbols_output_path" >> "$GITHUB_OUTPUT"
fi

printf '%s\n' "$scene_path"
printf '%s\n' "$web_path"
printf '%s\n' "$symbols_path"