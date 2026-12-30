#!/usr/bin/env python3
"""Check the two release archives against Waywallen's plugin layout."""

import argparse
from pathlib import Path
import stat
import tomllib
from zipfile import ZipFile


PLUGIN_ID = "org.waywallen.open-wallpaper-engine"
SCENE_BIN = "bin/owe-scene"
WEB_BIN = "bin/weweb/owe-web"


def check_archive(path: Path, variant: str) -> str:
    def require(condition: bool, message: str) -> None:
        if not condition:
            raise SystemExit(f"{path}: {message}")

    with ZipFile(path) as archive:
        files = [entry for entry in archive.infolist() if not entry.is_dir()]
        entries = {entry.filename: entry for entry in files}
        require(len(entries) == len(files), "archive contains duplicate paths")
        require(not any(stat.S_ISLNK(entry.external_attr >> 16) for entry in files),
                "plugin archives must contain regular files in place of symlinks")
        # Waywallen refuses these on extraction, but a package that cannot be
        # extracted should never be published in the first place.
        for name in entries:
            parts = name.split("/")
            require(not name.startswith("/") and ".." not in parts and "" not in parts,
                    f"unsafe path in archive: {name}")
        require("plugin.toml" in entries and "files.txt" in entries, "missing root manifest or inventory")
        manifest = tomllib.loads(archive.read("plugin.toml").decode())
        plugin = manifest["plugin"]
        renderers = manifest["renderers"]
        expected_id = PLUGIN_ID if variant == "scene" else f"{PLUGIN_ID}.web"
        expected_renderer = "wescene-renderer" if variant == "scene" else "weweb-renderer"
        binary = SCENE_BIN if variant == "scene" else WEB_BIN
        update_name = "update.json" if variant == "scene" else "update-web.json"

        require(plugin["id"] == expected_id, f"expected plugin id {expected_id}")
        require(plugin["update"].rsplit("/", 1)[-1] == update_name, f"expected {update_name}")
        require("entry" not in plugin and "entry_version" not in plugin, "renderer package declares a Lua entry")
        require(list(renderers) == [expected_renderer], f"expected only {expected_renderer}")
        require(renderers[expected_renderer]["types"] == [variant], f"expected only type {variant}")
        require(renderers[expected_renderer]["bin"] == binary, "renderer manifest points to the wrong path")
        require(binary in entries, f"missing {binary}")
        require(bool(entries[binary].external_attr >> 16 & stat.S_IXUSR), f"{binary} is not executable")
        if variant == "scene":
            require(not any(name.startswith("bin/weweb/") for name in entries), "contains the web runtime")
        else:
            require(SCENE_BIN not in entries, "contains the scene renderer")
            # Files CEF opens while starting, plus the software fallbacks it
            # picks on a machine without a usable GPU. A missing one only
            # shows up as a wallpaper that never paints on a user's system.
            cef_required = {
                "bin/weweb/libcef.so",
                "bin/weweb/icudtl.dat",
                "bin/weweb/resources.pak",
                "bin/weweb/v8_context_snapshot.bin",
                "bin/weweb/chrome_100_percent.pak",
                "bin/weweb/chrome_200_percent.pak",
                "bin/weweb/libvk_swiftshader.so",
                "bin/weweb/libvulkan.so.1",
                "bin/weweb/vk_swiftshader_icd.json",
            }
            missing = sorted(cef_required - entries.keys())
            require(not missing, f"missing CEF runtime files: {missing}")
            require(any(name.startswith("bin/weweb/locales/") for name in entries), "missing CEF locales")
            require(manifest["web_helpers"]["chromium"]["bin"] == binary, "web helper points to the wrong path")

        inventory = archive.read("files.txt").decode().splitlines()
        require(len(inventory) == len(set(inventory)), "duplicate paths in inventory")
        require(set(inventory) == entries.keys() - {"files.txt"}, "inventory differs from archive contents")
        require(any(name.startswith("bin/lib/") for name in entries), "missing bundled runtime libraries")
        return plugin["version"]


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scene", type=Path)
    parser.add_argument("web", type=Path)
    args = parser.parse_args()
    if check_archive(args.scene, "scene") != check_archive(args.web, "web"):
        raise SystemExit("scene and web archives have different versions")


if __name__ == "__main__":
    main()
