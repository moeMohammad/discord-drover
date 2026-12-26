#!/usr/bin/env python3
"""
Discord Drover macOS shadow-sync launcher, updater-safe runtime, and status tool.

Design overview:
- NEVER modifies /Applications/Discord*.app or ~/Library/Application Support/discord/{app,phoenix}-*/Discord.app.
- Dynamically resolves the active official host bundle (Original Electron OR Phoenix) on every launch
  by reading launcher_settings.toml and install-state/{app,phoenix}.toml.
- Maintains an APFS copy-on-write shadow clone under ~/Library/Application Support/discord-drover/cache/
  re-signed with sanitized entitlements so libdrover.dylib injects cleanly under SIP without breaking
  Discord's delta updater or requiring re-patching after updates.
"""

from __future__ import annotations

import argparse
import configparser
import fcntl
import hashlib
import json
import os
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List, Optional, Tuple


SCHEMA_VERSION = 1

CHANNELS = {
    "stable": {
        "support_dir": "discord",
        "app_name": "Discord.app",
        "drover_app_name": "Discord Drover.app",
        "exe_name": "Discord",
        "bundle_id": "com.hnc.Discord",
        "drover_bundle_id": "com.drover.DiscordDrover",
    },
    "ptb": {
        "support_dir": "discordptb",
        "app_name": "Discord PTB.app",
        "alt_app_name": "DiscordPTB.app",
        "drover_app_name": "Discord PTB Drover.app",
        "exe_name": "Discord PTB",
        "bundle_id": "com.hnc.DiscordPTB",
        "drover_bundle_id": "com.drover.DiscordPTBDrover",
    },
    "canary": {
        "support_dir": "discordcanary",
        "app_name": "Discord Canary.app",
        "alt_app_name": "DiscordCanary.app",
        "drover_app_name": "Discord Canary Drover.app",
        "exe_name": "Discord Canary",
        "bundle_id": "com.hnc.DiscordCanary",
        "drover_bundle_id": "com.drover.DiscordCanaryDrover",
    },
    "development": {
        "support_dir": "discorddevelopment",
        "app_name": "Discord Development.app",
        "alt_app_name": "DiscordDevelopment.app",
        "drover_app_name": "Discord Development Drover.app",
        "exe_name": "Discord Development",
        "bundle_id": "com.hnc.DiscordDevelopment",
        "drover_bundle_id": "com.drover.DiscordDevelopmentDrover",
    },
}

# Entitlements tied to Discord's Team ID (53Q6R32WPB) / provisioning profile that AMFI rejects
# when signed by any non-Discord identity.
STRIP_ENTITLEMENTS = {
    "com.apple.application-identifier",
    "com.apple.developer.associated-domains",
    "com.apple.developer.team-identifier",
    "com.apple.developer.usernotifications.communication",
    "com.apple.developer.applesignin",
    "com.apple.security.application-groups",
    "keychain-access-groups",
}

# Functional entitlements to keep (if present on the binary) + injection allowances.
ADD_ENTITLEMENTS = {
    "com.apple.security.cs.disable-library-validation": True,
    "com.apple.security.cs.allow-dyld-environment-variables": True,
}


@dataclass
class HostTarget:
    channel: str
    kind: str  # "phoenix", "app", or "legacy"
    version: str
    version_dir: Path  # Parent dir containing Discord.app (or /Applications for legacy)
    bundle_path: Path  # Official untouched *.app bundle
    executable_rel: str  # Contents/MacOS/<CFBundleExecutable>


def home_dir() -> Path:
    return Path.home()


def drover_base_dir() -> Path:
    env_dir = os.environ.get("DROVER_DATA_DIR")
    if env_dir:
        return Path(env_dir)
    return home_dir() / "Library" / "Application Support" / "discord-drover"


def runtime_dir() -> Path:
    return drover_base_dir() / "runtime"


def cache_dir() -> Path:
    return drover_base_dir() / "cache"


def default_lib_path() -> Path:
    env_lib = os.environ.get("DROVER_LIB")
    if env_lib:
        return Path(env_lib)
    candidate = runtime_dir() / "libdrover.dylib"
    if candidate.is_file():
        return candidate
    local_candidate = Path(__file__).resolve().parent / "libdrover.dylib"
    if local_candidate.is_file():
        return local_candidate
    return candidate


def default_config_path() -> Path:
    env_cfg = os.environ.get("DROVER_CONFIG")
    if env_cfg:
        return Path(env_cfg)
    return drover_base_dir() / "drover.ini"


def read_simple_toml_key(path: Path, key: str) -> Optional[str]:
    if not path.is_file():
        return None
    pattern = re.compile(rf"^\s*{re.escape(key)}\s*=\s*['\"]?([^'\"#\r\n]+?)['\"]?\s*(?:#.*)?$")
    try:
        for line in path.read_text(encoding="utf-8", errors="ignore").splitlines():
            m = pattern.match(line)
            if m:
                return m.group(1).strip()
    except OSError:
        return None
    return None


def version_sort_key(name: str) -> Tuple[int, ...]:
    nums = [int(x) for x in re.findall(r"\d+", name)]
    return tuple(nums) if nums else (0,)


def read_bundle_executable(bundle: Path) -> Optional[str]:
    plist_path = bundle / "Contents" / "Info.plist"
    if not plist_path.is_file():
        return None
    try:
        with plist_path.open("rb") as f:
            info = plistlib.load(f)
        exe = info.get("CFBundleExecutable")
        if exe and (bundle / "Contents" / "MacOS" / exe).is_file():
            return f"Contents/MacOS/{exe}"
    except Exception:
        pass
    return None


def find_stock_applications_bundle(channel: str) -> Optional[Path]:
    meta = CHANNELS[channel]
    names = [meta["app_name"]]
    if "alt_app_name" in meta:
        names.append(meta["alt_app_name"])
    for root in (Path("/Applications"), home_dir() / "Applications"):
        for name in names:
            p = root / name
            if p.is_dir() and read_bundle_executable(p):
                return p
    return None


def is_thin_launcher_bundle(bundle: Path) -> bool:
    return (bundle / "Contents" / "Resources" / "launcher.conf").is_file() or (
        bundle / "Contents" / "Helpers" / "updater_bootstrap"
    ).is_file()


def find_host_bundle_in_version_dir(vdir: Path, channel: str) -> Optional[Tuple[Path, str]]:
    meta = CHANNELS[channel]
    candidates = [vdir / meta["app_name"]]
    if "alt_app_name" in meta:
        candidates.append(vdir / meta["alt_app_name"])
    candidates.append(vdir / "Discord.app")
    for b in candidates:
        if b.is_dir():
            rel = read_bundle_executable(b)
            if rel:
                return b, rel
    for b in sorted(vdir.glob("*.app")):
        rel = read_bundle_executable(b)
        if rel:
            return b, rel
    return None


def resolve_versioned_host(support_dir: Path, channel: str, kind: str) -> Optional[HostTarget]:
    prefix = "phoenix-" if kind == "phoenix" else "app-"
    state_file = support_dir / "install-state" / (f"{kind}.toml")
    next_ver = read_simple_toml_key(state_file, "next")
    if next_ver:
        vdir = support_dir / f"{prefix}{next_ver}"
        if vdir.is_dir():
            found = find_host_bundle_in_version_dir(vdir, channel)
            if found:
                return HostTarget(channel, kind, next_ver, vdir, found[0], found[1])

    candidates = [p for p in support_dir.glob(f"{prefix}*") if p.is_dir()]
    candidates.sort(key=lambda p: version_sort_key(p.name), reverse=True)
    for vdir in candidates:
        found = find_host_bundle_in_version_dir(vdir, channel)
        if found:
            ver = vdir.name[len(prefix) :]
            return HostTarget(channel, kind, ver, vdir, found[0], found[1])
    return None


def resolve_legacy_host(channel: str) -> Optional[HostTarget]:
    app = find_stock_applications_bundle(channel)
    if not app or is_thin_launcher_bundle(app):
        return None
    rel = read_bundle_executable(app)
    if not rel:
        return None
    ver = "legacy"
    try:
        with (app / "Contents" / "Info.plist").open("rb") as f:
            info = plistlib.load(f)
            ver = str(info.get("CFBundleShortVersionString") or info.get("CFBundleVersion") or "legacy")
    except Exception:
        pass
    return HostTarget(channel, "legacy", ver, app.parent, app, rel)


def support_dir_for_channel(channel: str) -> Path:
    meta = CHANNELS[channel]
    return home_dir() / "Library" / "Application Support" / meta["support_dir"]


def check_support_dir_access(support_dir: Path) -> bool:
    """Return False if macOS App Data Protection (TCC) denies reading support_dir."""
    if not support_dir.exists():
        return True
    try:
        with os.scandir(support_dir) as it:
            next(it, None)
        return True
    except PermissionError:
        return False
    except OSError:
        return True


def report_tcc_permission_denied(support_dir: Path, show_gui_alert: bool) -> None:
    launcher_bundle = os.environ.get("DROVER_LAUNCHER_BUNDLE", "")
    app_label = Path(launcher_bundle).name if launcher_bundle else "Discord Drover.app"
    print(
        f"discord-drover: macOS Privacy & Security blocked access to {support_dir}.\n"
        f"Grant Full Disk Access to '{app_label}' in:\n"
        "  System Settings -> Privacy & Security -> Full Disk Access\n"
        "Or launch from Terminal instead: discord-drover",
        file=sys.stderr,
    )
    if not show_gui_alert:
        return

    title = f"{app_label} Needs Permission"
    msg = (
        f"macOS blocked {app_label} from accessing Discord's data folder "
        f"({support_dir}).\n\n"
        f"To fix this, click Open Privacy Settings and add {app_label} "
        f"(from ~/Applications) to Full Disk Access, then reopen it.\n\n"
        "Alternatively, run 'discord-drover' from Terminal."
    )
    script = (
        "on run argv\n"
        "  set resp to display alert (item 1 of argv) message (item 2 of argv) as warning "
        'buttons {"Cancel", "Open Privacy Settings"} default button "Open Privacy Settings"\n'
        '  if button returned of resp is "Open Privacy Settings" then\n'
        '    do shell script "open \'x-apple.systempreferences:com.apple.preference.security?Privacy_AllFiles\'"\n'
        "  end if\n"
        "end run\n"
    )
    subprocess.run(["osascript", "-e", script, "--", title, msg], check=False)


def resolve_host_target(channel: str, client: str) -> Optional[HostTarget]:
    support_dir = support_dir_for_channel(channel)

    if client in ("original", "electron", "app"):
        return resolve_versioned_host(support_dir, channel, "app") or resolve_legacy_host(channel)

    if client == "phoenix":
        return resolve_versioned_host(support_dir, channel, "phoenix")

    # client == "auto": follow Discord's launcher_settings.toml (exact parity with Discord's thin launcher)
    dist = read_simple_toml_key(support_dir / "launcher_settings.toml", "distribution")
    order = ["phoenix", "app"] if dist == "phoenix" else ["app", "phoenix"]
    for kind in order:
        target = resolve_versioned_host(support_dir, channel, kind)
        if target:
            return target
    return resolve_legacy_host(channel)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(1 << 20)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def read_proxy_from_ini(ini_path: Path) -> str:
    if not ini_path.is_file():
        return ""
    cp = configparser.ConfigParser(interpolation=None)
    try:
        cp.read(ini_path, encoding="utf-8")
    except Exception:
        return ""
    for sec in cp.sections():
        if sec.lower() == "drover":
            for k, v in cp.items(sec):
                if k.lower() == "proxy":
                    val = re.sub(r"\s+[;#].*$", "", v).strip()
                    if len(val) >= 2 and val[0] == val[-1] and val[0] in ("'", '"'):
                        val = val[1:-1]
                    return val.strip()
    return ""


def format_chrome_proxy(raw: str) -> str:
    raw = raw.strip().rstrip("/")
    if not raw:
        return ""
    m = re.match(r"^(?:([a-zA-Z0-9]+)://)?(?:[^@]+@)?(\[[^\]]+\]|[^:/\s]+):(\d+)$", raw)
    if not m:
        return ""
    prot = (m.group(1) or "http").lower()
    if prot == "https":
        prot = "http"
    if prot not in ("http", "socks5"):
        return ""
    host, port = m.group(2), int(m.group(3))
    if not (1 <= port <= 65535):
        return ""
    return f"{prot}://{host}:{port}"


def extract_entitlements(target: Path) -> Dict[str, object]:
    proc = subprocess.run(
        ["codesign", "-d", "--entitlements", ":-", str(target)],
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        check=False,
    )
    if proc.returncode != 0 or not proc.stdout.strip():
        return {}
    try:
        data = plistlib.loads(proc.stdout)
        return dict(data) if isinstance(data, dict) else {}
    except Exception:
        return {}


def sanitize_entitlements(orig: Dict[str, object], is_executable_bundle: bool) -> Dict[str, object]:
    cleaned: Dict[str, object] = {}
    for k, v in orig.items():
        if k in STRIP_ENTITLEMENTS:
            continue
        cleaned[k] = v
    if is_executable_bundle:
        for k, v in ADD_ENTITLEMENTS.items():
            cleaned[k] = v
    return cleaned


def codesign_item(target: Path, identity: str, entitlements: Optional[Dict[str, object]],
                  hardened_runtime: bool) -> None:
    cmd = ["codesign", "--force", "--sign", identity]
    if hardened_runtime:
        cmd.extend(["--options", "runtime"])
    tmp_ent: Optional[str] = None
    try:
        if entitlements:
            fd, tmp_ent = tempfile.mkstemp(prefix="drover-ent-", suffix=".plist")
            with os.fdopen(fd, "wb") as f:
                plistlib.dump(entitlements, f, fmt=plistlib.FMT_XML)
            cmd.extend(["--entitlements", tmp_ent])
        cmd.append(str(target))
        res = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if res.returncode != 0:
            raise RuntimeError(f"codesign failed on {target}: {res.stderr.strip()}")
    finally:
        if tmp_ent and os.path.exists(tmp_ent):
            os.unlink(tmp_ent)


def is_macho_file(path: Path) -> bool:
    if not path.is_file() or path.is_symlink():
        return False
    try:
        with path.open("rb") as f:
            magic = f.read(4)
        return magic in (
            b"\xfe\xed\xfa\xce",
            b"\xce\xfa\xed\xfe",
            b"\xfe\xed\xfa\xcf",
            b"\xcf\xfa\xed\xfe",
            b"\xca\xfe\xba\xbe",
            b"\xbe\xba\xfe\xca",
            b"\xca\xfe\xba\xbf",
            b"\xbf\xba\xfe\xca",
        )
    except OSError:
        return False


def resign_shadow_bundle(bundle: Path, identity: str, hardened_runtime: bool) -> None:
    """Re-sign Mach-O libraries, frameworks, nested helper apps, and finally the root bundle
    bottom-up with sanitized entitlements so DYLD_INSERT_LIBRARIES works cleanly under SIP."""
    # Remove quarantine attribute if inherited
    subprocess.run(
        ["xattr", "-dr", "com.apple.quarantine", str(bundle)],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        check=False,
    )

    # Collect nested bundles (.app, .framework, .xpc) and standalone Mach-O binaries (.dylib/.so/.node/helpers)
    nested_bundles: List[Path] = []
    standalone_machos: List[Path] = []

    for root, dirs, files in os.walk(bundle):
        root_p = Path(root)
        # Collect nested bundles
        for d in list(dirs):
            dp = root_p / d
            if dp.is_symlink():
                dirs.remove(d)
                continue
            if d.endswith((".app", ".framework", ".xpc")):
                nested_bundles.append(dp)
        # Collect standalone Mach-O binaries (.dylib/.so/.node, helper binaries, ShipIt, etc.)
        # Skip main bundle executables in Contents/MacOS since signing the enclosing bundle signs them.
        in_bundle_macos = root_p.name == "MacOS" and root_p.parent.name == "Contents"
        for fname in files:
            fp = root_p / fname
            if fp.is_symlink() or in_bundle_macos:
                continue
            # Skip the main binary inside a .framework (signed when signing the .framework)
            if root_p.parent.suffix == ".framework" and fname == root_p.parent.stem:
                continue
            if root_p.suffix == ".framework" and fname == root_p.stem:
                continue
            if is_macho_file(fp):
                standalone_machos.append(fp)

    # 1. Sign standalone Mach-O files deepest-first
    standalone_machos.sort(key=lambda p: len(p.parts), reverse=True)
    for mp in standalone_machos:
        orig_ent = extract_entitlements(mp)
        ent = sanitize_entitlements(orig_ent, is_executable_bundle=False)
        codesign_item(mp, identity, ent if ent else None, hardened_runtime=False)

    # 2. Sign nested frameworks/helpers deepest-first
    nested_bundles.sort(key=lambda p: len(p.parts), reverse=True)
    for nb in nested_bundles:
        is_app = nb.suffix in (".app", ".xpc")
        orig_ent = extract_entitlements(nb) if is_app else {}
        ent = sanitize_entitlements(orig_ent, is_executable_bundle=is_app) if is_app else None
        codesign_item(nb, identity, ent, hardened_runtime=hardened_runtime if is_app else False)

    # 3. Sign top-level shadow .app bundle last
    orig_top_ent = extract_entitlements(bundle)
    top_ent = sanitize_entitlements(orig_top_ent, is_executable_bundle=True)
    codesign_item(bundle, identity, top_ent, hardened_runtime=hardened_runtime)


def compute_host_fingerprint(host: HostTarget, lib_path: Path, identity: str,
                             hardened_runtime: bool) -> Dict[str, object]:
    exe = host.bundle_path / host.executable_rel
    st = exe.stat()
    info_plist = host.bundle_path / "Contents" / "Info.plist"
    plist_st = info_plist.stat()
    return {
        "schema": SCHEMA_VERSION,
        "channel": host.channel,
        "kind": host.kind,
        "version": host.version,
        "source_bundle": str(host.bundle_path),
        "exe_rel": host.executable_rel,
        "exe_size": st.st_size,
        "exe_mtime_ns": st.st_mtime_ns,
        "plist_size": plist_st.st_size,
        "plist_mtime_ns": plist_st.st_mtime_ns,
        "lib_sha256": sha256_file(lib_path),
        "sign_identity": identity,
        "hardened_runtime": hardened_runtime,
    }


def clone_bundle_apfs(src: Path, dst: Path) -> None:
    """Clone bundle using APFS copy-on-write (`cp -cR`), falling back to `cp -a`."""
    res = subprocess.run(
        ["cp", "-cR", str(src), str(dst)],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.PIPE,
        text=True,
    )
    if res.returncode != 0:
        if dst.exists():
            shutil.rmtree(dst, ignore_errors=True)
        subprocess.run(["cp", "-a", str(src), str(dst)], check=True)


def sync_shadow_bundle(host: HostTarget, lib_path: Path, force: bool = False,
                       verbose: bool = False) -> Path:
    identity = os.environ.get("DROVER_CODESIGN_IDENTITY", "-")
    # Default ad-hoc signing without Hardened Runtime allows DYLD_INSERT_LIBRARIES + JIT cleanly;
    # set DROVER_HARDENED_RUNTIME=1 if signing with a real Developer certificate.
    hardened_runtime = os.environ.get("DROVER_HARDENED_RUNTIME", "0") == "1"

    chan_cache = cache_dir() / host.channel
    chan_cache.mkdir(parents=True, exist_ok=True)
    lock_path = chan_cache / ".sync.lock"

    target_dir = chan_cache / f"{host.kind}-{host.version}"
    shadow_bundle = target_dir / host.bundle_path.name
    stamp_path = target_dir / ".drover-stamp.json"

    desired = compute_host_fingerprint(host, lib_path, identity, hardened_runtime)

    # Fast unlocked check
    if not force and stamp_path.is_file() and (shadow_bundle / host.executable_rel).is_file():
        try:
            current = json.loads(stamp_path.read_text(encoding="utf-8"))
            if current == desired:
                return shadow_bundle
        except Exception:
            pass

    with lock_path.open("w") as lock_f:
        fcntl.flock(lock_f.fileno(), fcntl.LOCK_EX)

        # Re-check under lock
        if not force and stamp_path.is_file() and (shadow_bundle / host.executable_rel).is_file():
            try:
                current = json.loads(stamp_path.read_text(encoding="utf-8"))
                if current == desired:
                    return shadow_bundle
            except Exception:
                pass

        if verbose:
            print(
                f"[drover] Syncing macOS shadow bundle for {host.kind}-{host.version} ({host.channel})...",
                file=sys.stderr,
            )

        staging_dir = chan_cache / f".staging-{host.kind}-{host.version}-{os.getpid()}"
        if staging_dir.exists():
            shutil.rmtree(staging_dir, ignore_errors=True)
        staging_dir.mkdir(parents=True, exist_ok=True)

        try:
            staged_bundle = staging_dir / host.bundle_path.name
            clone_bundle_apfs(host.bundle_path, staged_bundle)

            # Symlink sibling files/dirs from the official version dir (e.g. modules/ for Electron,
            # discord-packaging.json for Phoenix) without copying or modifying originals.
            if host.kind != "legacy" and host.version_dir.is_dir():
                for entry in host.version_dir.iterdir():
                    if entry.name == host.bundle_path.name or entry.name.startswith("."):
                        continue
                    link_dst = staging_dir / entry.name
                    if not link_dst.exists():
                        os.symlink(entry, link_dst)

            resign_shadow_bundle(staged_bundle, identity, hardened_runtime)

            (staging_dir / ".drover-stamp.json").write_text(
                json.dumps(desired, indent=2, sort_keys=True), encoding="utf-8"
            )

            # Atomic swap
            old_dir: Optional[Path] = None
            if target_dir.exists():
                old_dir = chan_cache / f".old-{host.kind}-{host.version}-{os.getpid()}"
                target_dir.rename(old_dir)
            try:
                staging_dir.rename(target_dir)
            except Exception:
                if old_dir and old_dir.exists() and not target_dir.exists():
                    old_dir.rename(target_dir)
                raise
            finally:
                if old_dir and old_dir.exists():
                    shutil.rmtree(old_dir, ignore_errors=True)

            # Garbage-collect obsolete shadow versions of the same kind (keep active app & phoenix)
            prefix = f"{host.kind}-"
            for entry in chan_cache.iterdir():
                if entry.name.startswith(prefix) and entry != target_dir and entry.is_dir():
                    shutil.rmtree(entry, ignore_errors=True)
        except Exception:
            shutil.rmtree(staging_dir, ignore_errors=True)
            raise

    return shadow_bundle


def cmd_status(args: argparse.Namespace) -> int:
    channel = args.channel
    lib_path = default_lib_path()
    cfg_path = Path(args.config) if args.config else default_config_path()
    pkt_path = Path(args.packet) if args.packet else (drover_base_dir() / "drover-packet.bin")
    proxy = read_proxy_from_ini(cfg_path)

    support_dir = support_dir_for_channel(channel)
    if not check_support_dir_access(support_dir):
        report_tcc_permission_denied(support_dir, show_gui_alert=False)
        return 1
    app_host = resolve_host_target(channel, "original")
    phx_host = resolve_host_target(channel, "phoenix")
    auto_host = resolve_host_target(channel, "auto")
    dist = read_simple_toml_key(support_dir / "launcher_settings.toml", "distribution") or "(unset)"

    print("Discord Drover (macOS)")
    print(f"  Library:         {lib_path} [{'OK' if lib_path.is_file() else 'MISSING'}]")
    print(f"  Config:          {cfg_path} [{'OK' if cfg_path.is_file() else 'DEFAULT: direct'}]")
    print(f"  Mode:            {proxy if proxy else 'direct (UDP bypass only)'}")
    print(f"  Packet file:     {pkt_path} [{'PRESENT' if pkt_path.is_file() else 'optional/absent'}]")
    print(f"  Support dir:     {support_dir}")
    print(f"  Active dist:     {dist}")
    print(f"  Original client: {app_host.bundle_path if app_host else 'not found'}")
    print(f"  Phoenix client:  {phx_host.bundle_path if phx_host else 'not found'}")
    print(f"  Auto target:     {auto_host.bundle_path if auto_host else 'not found'}")
    print(f"  Shadow cache:    {cache_dir() / channel}")
    return 0


def cmd_sync(args: argparse.Namespace) -> int:
    lib_path = default_lib_path()
    if not lib_path.is_file():
        print(f"discord-drover: library not found at {lib_path}", file=sys.stderr)
        return 1

    support_dir = support_dir_for_channel(args.channel)
    if not check_support_dir_access(support_dir):
        report_tcc_permission_denied(support_dir, show_gui_alert=False)
        return 1

    clients = [args.client] if args.client != "all" else ["original", "phoenix"]
    synced = 0
    for c in clients:
        host = resolve_host_target(args.channel, c)
        if not host:
            if args.client != "all":
                print(f"discord-drover: no {c} host found for channel {args.channel}", file=sys.stderr)
                return 1
            continue
        bundle = sync_shadow_bundle(host, lib_path, force=args.force, verbose=True)
        print(f"Synced {host.kind}-{host.version} -> {bundle}")
        synced += 1

    if synced == 0:
        print(f"discord-drover: no Discord installation found for channel {args.channel}", file=sys.stderr)
        return 1
    return 0


def cmd_launch(args: argparse.Namespace) -> int:
    lib_path = default_lib_path()
    if not lib_path.is_file():
        print(f"discord-drover: library not found at {lib_path}", file=sys.stderr)
        print("Run ./install.sh --reinstall from your discord-drover repo.", file=sys.stderr)
        return 1

    support_dir = support_dir_for_channel(args.channel)
    if not check_support_dir_access(support_dir):
        report_tcc_permission_denied(
            support_dir,
            show_gui_alert=bool(os.environ.get("DROVER_LAUNCHER_BUNDLE") and not args.dry_run),
        )
        return 1

    host = resolve_host_target(args.channel, args.client)
    if not host:
        print(
            f"discord-drover: could not locate Discord ({args.client}/{args.channel}). "
            "Open stock /Applications/Discord.app once if it has not bootstrapped yet.",
            file=sys.stderr,
        )
        return 1

    shadow_bundle = sync_shadow_bundle(
        host, lib_path, force=args.force_sync, verbose=bool(args.debug or args.dry_run)
    )
    shadow_exe = shadow_bundle / host.executable_rel

    cfg_path = Path(args.config) if args.config else default_config_path()
    tmp_cfg: Optional[Path] = None
    if args.proxy:
        fd, tmp_name = tempfile.mkstemp(prefix="drover-override-", suffix=".ini")
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write("[drover]\n")
            f.write("proxy =\n" if args.proxy == "direct" else f"proxy = {args.proxy}\n")
        tmp_cfg = Path(tmp_name)
        cfg_path = tmp_cfg
        active_proxy = "" if args.proxy == "direct" else args.proxy
    else:
        active_proxy = read_proxy_from_ini(cfg_path)

    pass_args = list(args.discord_args)
    if pass_args and pass_args[0] == "--":
        pass_args = pass_args[1:]

    final_args: List[str] = []
    chrome_proxy = format_chrome_proxy(active_proxy) if host.kind in ("app", "legacy") else ""
    if chrome_proxy:
        inserted = False
        for a in pass_args:
            if not inserted and a == "--":
                final_args.append(f"--proxy-server={chrome_proxy}")
                inserted = True
            final_args.append(a)
        if not inserted:
            final_args.append(f"--proxy-server={chrome_proxy}")
    else:
        final_args = pass_args

    env = os.environ.copy()
    existing_dyld = env.get("DYLD_INSERT_LIBRARIES", "")
    lib_str = str(lib_path)
    if existing_dyld:
        parts = [p for p in existing_dyld.split(":") if p]
        if lib_str not in parts:
            parts.insert(0, lib_str)
        env["DYLD_INSERT_LIBRARIES"] = ":".join(parts)
    else:
        env["DYLD_INSERT_LIBRARIES"] = lib_str

    env["DROVER_CONFIG"] = str(cfg_path)
    if args.packet:
        env["DROVER_PACKET"] = args.packet
    elif (drover_base_dir() / "drover-packet.bin").is_file():
        env.setdefault("DROVER_PACKET", str(drover_base_dir() / "drover-packet.bin"))

    if args.debug:
        env["DROVER_LOG"] = "1"

    meta = CHANNELS[args.channel]
    primary_drover_app = home_dir() / "Applications" / meta["drover_app_name"]
    drover_app = (
        primary_drover_app
        if primary_drover_app.is_dir()
        else Path(env.get("DROVER_LAUNCHER_BUNDLE") or str(primary_drover_app))
    )
    if drover_app.is_dir():
        env["DISCORD_LAUNCHER_BUNDLE_PATH"] = str(drover_app)
        env["DROVER_LAUNCHER_BIN"] = str(drover_app / "Contents" / "MacOS" / "DiscordDrover")
    env["DISCORD_LAUNCHER_INVOKED_AT_MS"] = str(int(time.time() * 1000))

    if args.dry_run:
        print(f"HOST:   {host.kind}-{host.version} ({host.bundle_path})")
        print(f"SHADOW: {shadow_bundle}")
        print(f"DYLD_INSERT_LIBRARIES={env['DYLD_INSERT_LIBRARIES']}")
        print(f"DROVER_CONFIG={env['DROVER_CONFIG']}")
        if "DROVER_PACKET" in env:
            print(f"DROVER_PACKET={env['DROVER_PACKET']}")
        print(f"EXEC:   {shadow_exe} {' '.join(final_args)}")
        if tmp_cfg and tmp_cfg.exists():
            tmp_cfg.unlink()
        return 0

    os.execve(str(shadow_exe), [str(shadow_exe)] + final_args, env)
    return 1


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="discord-drover",
        description="Discord Drover for macOS (original Electron + Phoenix, update-safe shadow launcher)",
    )
    sub = p.add_subparsers(dest="command")

    def add_common(sp: argparse.ArgumentParser) -> None:
        sp.add_argument("--channel", choices=list(CHANNELS.keys()), default="stable")
        sp.add_argument("--config", help="Path to drover.ini")
        sp.add_argument("--packet", help="Path to optional drover-packet.bin")

    sp_launch = sub.add_parser("launch", help="Sync if needed and launch Discord with Drover")
    add_common(sp_launch)
    sp_launch.add_argument(
        "--client",
        choices=["auto", "original", "electron", "app", "phoenix"],
        default="auto",
        help="Which Discord client to launch (default: auto)",
    )
    sp_launch.add_argument("--proxy", help="Temporarily override proxy URL (or 'direct')")
    sp_launch.add_argument("--force-sync", action="store_true", help="Force shadow bundle rebuild")
    sp_launch.add_argument("--debug", action="store_true", help="Enable DROVER_LOG=1")
    sp_launch.add_argument("--dry-run", action="store_true", help="Print resolved launch command only")

    sp_sync = sub.add_parser("sync", help="Pre-sync shadow bundle cache without launching")
    add_common(sp_sync)
    sp_sync.add_argument(
        "--client",
        choices=["auto", "original", "electron", "app", "phoenix", "all"],
        default="all",
    )
    sp_sync.add_argument("--force", action="store_true", help="Force shadow bundle rebuild")

    sp_status = sub.add_parser("status", help="Show detected Discord clients and Drover state")
    add_common(sp_status)

    return p


def main(argv: List[str]) -> int:
    # Split on explicit `--` so arguments after `--` always pass verbatim to Discord.
    if "--" in argv:
        sep = argv.index("--")
        before_sep = argv[:sep]
        after_sep = argv[sep + 1 :]
    else:
        before_sep = list(argv)
        after_sep = []

    # Convenience: allow `discord-drover --client phoenix` / `--status` / `--dry-run` without subcommand
    known_cmds = {"launch", "sync", "status", "-h", "--help"}
    if not before_sep:
        cmd_argv = ["launch"]
    elif before_sep[0] == "--status":
        cmd_argv = ["status"] + before_sep[1:]
    elif before_sep[0] not in known_cmds:
        cmd_argv = ["launch"] + before_sep
    else:
        cmd_argv = before_sep

    parser = build_parser()
    if cmd_argv[0] == "launch":
        args, unknown = parser.parse_known_args(cmd_argv)
        args.discord_args = unknown + after_sep
    else:
        full_argv = cmd_argv + (["--"] + after_sep if after_sep else [])
        args = parser.parse_args(full_argv)

    if args.command == "status":
        return cmd_status(args)
    if args.command == "sync":
        return cmd_sync(args)
    return cmd_launch(args)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
