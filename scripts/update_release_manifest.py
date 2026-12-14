#!/usr/bin/env python3

import argparse
import hashlib
import json
import os
import re
import shutil
import sys
import tomllib
from pathlib import Path
from urllib import error
from urllib import request


DEFAULT_REPO = "waywallen/open-wallpaper-engine"
PACKAGE_NAME = "open-wallpaper-engine"
DEFAULT_ARCHES = ("x86_64", "aarch64")
PLUGIN_TEMPLATE_DIR = Path("plugins") / "waywallen"
PLUGIN_TEMPLATE_NAMES = {"scene": "plugin.toml.in", "web": "plugin-web.toml.in"}


def repo_root() -> Path:
    return Path(__file__).resolve().parent.parent


def read_plugin_version(manifest_path: Path) -> str:
    try:
        document = tomllib.loads(manifest_path.read_text(encoding="utf-8"))
    except tomllib.TOMLDecodeError as exc:
        raise SystemExit(f"could not parse lito manifest {manifest_path}: {exc}") from exc
    version = document.get("workspace", {}).get("package", {}).get("version")
    if not isinstance(version, str) or not version:
        raise SystemExit(f"could not read workspace.package.version from {manifest_path}")
    return version


def read_toml_template(path: Path) -> dict:
    text = path.read_text(encoding="utf-8")
    text = "\n".join(
        "" if re.fullmatch(r"\s*@[A-Za-z0-9_]+@\s*", line) else line
        for line in text.splitlines()
    )
    try:
        return tomllib.loads(text)
    except tomllib.TOMLDecodeError as exc:
        raise SystemExit(f"could not parse TOML template {path}: {exc}") from exc


def require_version(value, field: str, path: Path) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or value <= 0:
        raise SystemExit(f"{field} in {path} must be a positive integer")
    return value


def read_protocol_versions(template_paths: list[Path]) -> tuple[int, int]:
    if not template_paths:
        raise SystemExit("no plugin TOML templates configured")

    templates = [(path, read_toml_template(path)) for path in template_paths]
    plugin_template, plugin_document = templates[0]
    plugin = plugin_document.get("plugin")
    if not isinstance(plugin, dict):
        raise SystemExit(f"missing [plugin] in {plugin_template}")
    # A renderer-only package has no Lua entry, and therefore no entry ABI to
    # agree on; the daemon reads 0 as "no entry". A package that does declare a
    # Lua entry must still state the ABI it needs.
    entry_version = 0
    if "entry_version" in plugin:
        entry_version = require_version(
            plugin.get("entry_version"), "plugin.entry_version", plugin_template
        )
    elif plugin.get("entry") is not None:
        raise SystemExit(
            f"{plugin_template} declares plugin.entry without plugin.entry_version"
        )

    spawn_versions: dict[int, list[str]] = {}
    for path, document in templates:
        renderers = document.get("renderers", {})
        if not isinstance(renderers, dict):
            raise SystemExit(f"[renderers] in {path} must be a table")
        for name, renderer in renderers.items():
            if not isinstance(renderer, dict):
                raise SystemExit(f"renderers.{name} in {path} must be a table")
            field = f"renderers.{name}.spawn_version"
            version = require_version(renderer.get("spawn_version"), field, path)
            spawn_versions.setdefault(version, []).append(f"{path}:{field}")

    if not spawn_versions:
        raise SystemExit("plugin TOML templates do not declare a renderer spawn_version")
    if len(spawn_versions) != 1:
        details = "; ".join(
            f"{version}: {', '.join(fields)}" for version, fields in sorted(spawn_versions.items())
        )
        raise SystemExit(f"renderer spawn_version values must match: {details}")

    return entry_version, next(iter(spawn_versions))


def github_request(url: str):
    req = request.Request(
        url,
        headers={
            "Accept": "application/vnd.github+json",
            "User-Agent": "owe-update-release-manifest",
            "X-GitHub-Api-Version": "2022-11-28",
        },
    )
    token = os.environ.get("GITHUB_TOKEN")
    if token:
        req.add_header("Authorization", f"Bearer {token}")
    try:
        return request.urlopen(req)
    except error.HTTPError as exc:
        body = exc.read().decode("utf-8", "replace")
        raise SystemExit(f"GitHub request failed: {exc.code} {exc.reason}\n{body}") from exc
    except error.URLError as exc:
        raise SystemExit(f"GitHub request failed: {exc.reason}") from exc


def github_json(url: str):
    with github_request(url) as response:
        return json.load(response)


def fetch_release(repo: str, tag: str, latest: bool):
    releases_url = f"https://api.github.com/repos/{repo}/releases"
    if latest:
        return github_json(f"{releases_url}/latest")
    return github_json(f"{releases_url}/tags/{tag}")


def download_sha256(url: str) -> str:
    digest = hashlib.sha256()
    with github_request(url) as response:
        while True:
            chunk = response.read(1024 * 1024)
            if not chunk:
                break
            digest.update(chunk)
    return digest.hexdigest()


def asset_sha256(asset: dict, download_missing_digest: bool) -> str:
    digest = asset.get("digest") or ""
    if digest.startswith("sha256:"):
        checksum = digest.split(":", 1)[1].lower()
        if not re.fullmatch(r"[0-9a-f]{64}", checksum) or checksum == "0" * 64:
            raise SystemExit(f"release asset {asset.get('name')} has an invalid sha256 digest")
        return checksum

    name = asset.get("name", "<unknown>")
    if not download_missing_digest:
        raise SystemExit(
            f"release asset {name} has no sha256 digest in the GitHub API; "
            "rerun with --download-missing-digest to compute it from the asset"
        )

    url = asset.get("browser_download_url")
    if not url:
        raise SystemExit(f"release asset {name} has no browser_download_url")
    return download_sha256(url)


def asset_name(version: str, arch: str, package: str = "scene") -> str:
    suffix = "" if package == "scene" else f"-{package}"
    return f"{PACKAGE_NAME}{suffix}-{version}-linux-{arch}.zip"


def update_manifest(
    existing: dict,
    release: dict,
    version: str,
    entry_version: int,
    spawn_version: int,
    arches: list[str],
    download_missing_digest: bool,
    package: str = "scene",
) -> dict:
    assets = {asset.get("name"): asset for asset in release.get("assets", [])}
    available = ", ".join(sorted(name for name in assets if name)) or "<none>"

    manifest = dict(existing)
    # A partial architecture refresh must never advertise a previous release's
    # zip under the new version and protocol metadata.
    if manifest.get("version") != version:
        for arch in DEFAULT_ARCHES:
            manifest.pop(arch, None)
    manifest["version"] = version
    manifest["entry_version"] = entry_version
    manifest["spawn_version"] = spawn_version
    manifest["types"] = [package]

    for arch in arches:
        name = asset_name(version, arch, package)
        asset = assets.get(name) or assets.get(f"org.waywallen.{name}")
        if not asset:
            raise SystemExit(f"release is missing asset {name}; available assets: {available}")

        url = asset.get("browser_download_url")
        if not url:
            raise SystemExit(f"release asset {name} has no browser_download_url")

        manifest[arch] = {
            "zip_url": url,
            "sha256": asset_sha256(asset, download_missing_digest),
        }

    return manifest


def parse_args() -> argparse.Namespace:
    root = repo_root()
    parser = argparse.ArgumentParser(description="Update update.json from GitHub release assets.")
    parser.add_argument("--repo", default=DEFAULT_REPO, help=f"GitHub repo, default: {DEFAULT_REPO}")
    parser.add_argument("--version", help="plugin version; defaults to workspace.package.version")
    parser.add_argument("--tag", help="release tag; defaults to v<version>")
    parser.add_argument("--latest", action="store_true", help="read the latest GitHub release instead of a tag")
    parser.add_argument("--arch", action="append", choices=DEFAULT_ARCHES, help="architecture to update; can be repeated")
    parser.add_argument(
        "--package",
        choices=("scene", "web", "both"),
        default="scene",
        help="which package to describe, or both from the same release response",
    )
    parser.add_argument("--update-json", type=Path, help="manifest path; defaults per package")
    parser.add_argument(
        "--lito-manifest", type=Path, default=root / "lito.toml", help="workspace lito.toml path"
    )
    parser.add_argument(
        "--plugin-toml",
        action="append",
        type=Path,
        help=(
            "plugin TOML template containing entry/spawn versions; can be repeated; "
            "defaults to bundled templates"
        ),
    )
    parser.add_argument("--download-missing-digest", action="store_true", help="download assets to compute sha256 if API digest is missing")
    parser.add_argument("--release-json", type=Path, help="use a saved GitHub release response offline")
    parser.add_argument("--dry-run", action="store_true", help="print the new manifest without writing it")
    args = parser.parse_args()
    if args.package == "both" and (args.update_json or args.plugin_toml):
        parser.error("--package both uses the standard manifest paths and package templates")
    if args.release_json and args.download_missing_digest:
        parser.error("--release-json runs offline and cannot download assets to compute missing digests")
    return args


def prepare_manifest(args, release: dict, version: str, package: str) -> tuple[Path, dict]:
    update_path = args.update_json or repo_root() / (
        "update.json" if package == "scene" else "update-web.json"
    )
    template_paths = args.plugin_toml or [
        repo_root() / PLUGIN_TEMPLATE_DIR / PLUGIN_TEMPLATE_NAMES[package]
    ]
    entry_version, spawn_version = read_protocol_versions(template_paths)
    existing = json.loads(update_path.read_text(encoding="utf-8")) if update_path.exists() else {}
    manifest = update_manifest(
        existing,
        release,
        version,
        entry_version,
        spawn_version,
        args.arch or list(DEFAULT_ARCHES),
        args.download_missing_digest,
        package,
    )
    return update_path, manifest


def hidden_temporary(path: Path, suffix: str) -> Path:
    """Return a hidden sibling name; the caller records it before creating it."""
    return path.parent / f".{path.name}.{os.getpid()}.{os.urandom(8).hex()}{suffix}"


def write_manifests(manifests: list[tuple[Path, dict]]) -> None:
    """Write every manifest, restoring the previous files if a replace fails."""
    staged: list[tuple[Path, Path]] = []
    # Each backup is (path, backup file, link target). An old symlink is
    # restored from its target instead of being copied as a regular file.
    backups: list[tuple[Path, Path | None, str | None]] = []
    replaced: set[Path] = set()
    kept_backups: set[Path] = set()
    # The hidden files are created 0600; a new manifest should follow the umask.
    mask = os.umask(0)
    os.umask(mask)
    default_mode = 0o666 & ~mask
    try:
        for path, manifest in manifests:
            temporary = hidden_temporary(path, ".new")
            # Record it before creating it: a signal in between must still
            # clean up the hidden file.
            staged.append((temporary, path))
            try:
                descriptor = os.open(temporary, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
            except FileExistsError:
                # The name was already taken; it is not ours to clean up.
                staged.pop()
                raise
            os.close(descriptor)
            temporary.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
            if path.is_symlink():
                # copymode follows links; a dangling link has no mode to copy.
                if path.exists():
                    shutil.copymode(path, temporary)
                else:
                    os.chmod(temporary, default_mode)
            elif os.path.lexists(path):
                shutil.copymode(path, temporary)
            else:
                os.chmod(temporary, default_mode)
        # Keep the old file beside the new one: replacing the manifests one by
        # one would otherwise leave the first new and the second old if a
        # later replace fails.
        for path, _ in manifests:
            if path.is_symlink():
                backups.append((path, None, os.readlink(path)))
            elif os.path.lexists(path):
                backup = hidden_temporary(path, ".bak")
                # Record it before creating it, for the same reason as above.
                backups.append((path, backup, None))
                try:
                    descriptor = os.open(backup, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
                except FileExistsError:
                    backups.pop()
                    raise
                os.close(descriptor)
                shutil.copy2(path, backup)
            else:
                backups.append((path, None, None))
        for temporary, path in staged:
            # Record the path before replacing: a SIGINT right after
            # os.replace must roll this file back too.
            replaced.add(path)
            try:
                os.replace(temporary, path)
            except OSError:
                # The replace definitely did not happen, so leave the old
                # file alone.
                replaced.discard(path)
                raise
    except BaseException:
        for path, backup, link_target in reversed(backups):
            if path not in replaced:
                continue
            try:
                if link_target is not None:
                    if path.is_symlink() and os.readlink(path) == link_target:
                        continue
                    path.unlink(missing_ok=True)
                    os.symlink(link_target, path)
                elif backup is None:
                    path.unlink(missing_ok=True)
                else:
                    os.replace(backup, path)
            except OSError:
                # Keep a backup that could not restore its manifest for a
                # manual recovery instead of deleting the only old copy.
                if backup is not None:
                    kept_backups.add(backup)
        raise
    finally:
        for temporary, _ in staged:
            temporary.unlink(missing_ok=True)
        for _, backup, _ in backups:
            if backup is not None and backup not in kept_backups:
                backup.unlink(missing_ok=True)


def main() -> int:
    args = parse_args()
    version = args.version or read_plugin_version(args.lito_manifest)
    tag = args.tag or f"v{version}"
    if args.release_json:
        release = json.loads(args.release_json.read_text(encoding="utf-8"))
    else:
        release = fetch_release(args.repo, tag, args.latest)
    if args.latest and not args.version:
        version = str(release.get("tag_name", "")).removeprefix("v")
        if not version:
            raise SystemExit("latest release response did not include tag_name")

    packages = ("scene", "web") if args.package == "both" else (args.package,)
    # Resolve and validate every asset before writing either manifest.
    manifests = {
        package: prepare_manifest(args, release, version, package)
        for package in packages
    }
    # The two packages spawn into the same daemon, so they have to agree on the
    # renderer protocol. Comparing the templates of one variant would miss a
    # mismatch introduced in the other.
    spawn_versions = {package: manifest["spawn_version"] for package, (_, manifest) in manifests.items()}
    if len(set(spawn_versions.values())) > 1:
        raise SystemExit(f"packages disagree on spawn_version: {spawn_versions}")
    # entry_version 0 means "no Lua entry". Daemons released before that
    # convention existed only accept 3-8 and would report the package as
    # unsupported instead of upgrading to it.
    zero_abi = [package for package, (_, manifest) in manifests.items() if manifest["entry_version"] == 0]
    if zero_abi:
        print(
            "warning: " + ", ".join(zero_abi) + " use entry_version 0 (no Lua entry); publish"
            " only after the Waywallen release whose daemon understands it",
            file=sys.stderr,
        )
    if args.dry_run:
        output = (
            {package: manifest for package, (_, manifest) in manifests.items()}
            if args.package == "both"
            else manifests[args.package][1]
        )
        sys.stdout.write(json.dumps(output, indent=2) + "\n")
    else:
        write_manifests(list(manifests.values()))
        for path, _ in manifests.values():
            print(f"updated {path} from {args.repo} {release.get('tag_name', tag)}", file=sys.stderr)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
