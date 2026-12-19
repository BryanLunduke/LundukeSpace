#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Assemble Lunduke Space.app: Info.plist, the game binary, and every
# non-system dylib rewritten to @executable_path/../Frameworks.
#
#   packaging/macos/bundle.py --src SRC --binary BIN --app APP --version VER
import argparse
import os
import plistlib
import shutil
import stat
import subprocess
import sys
from pathlib import Path

FW_PREFIX = "@executable_path/../Frameworks"
BUNDLE_ID = "com.lunduke.LundukeSpace"


def run(cmd):
    # Homebrew dylibs are signed; rewriting install names always warns that
    # the old signature is now invalid. The bundle is re-signed afterwards.
    stderr = subprocess.DEVNULL if cmd[0] == "install_name_tool" else None
    subprocess.run(cmd, check=True, stderr=stderr)


def otool_libs(path):
    out = subprocess.check_output(["otool", "-L", str(path)], text=True)
    libs = []
    for i, line in enumerate(out.splitlines()):
        if i == 0:
            continue
        line = line.strip()
        if line:
            libs.append(line.split(" (", 1)[0])
    return libs


def otool_id(path):
    out = subprocess.check_output(["otool", "-D", str(path)], text=True)
    lines = [ln.strip() for ln in out.splitlines() if ln.strip()]
    return lines[1] if len(lines) >= 2 else None


def otool_rpaths(path):
    out = subprocess.check_output(["otool", "-l", str(path)], text=True)
    rpaths = []
    lines = out.splitlines()
    for i, line in enumerate(lines):
        if line.strip() != "cmd LC_RPATH":
            continue
        for follow in lines[i : i + 4]:
            follow = follow.strip()
            if follow.startswith("path "):
                rpaths.append(follow.split("path ", 1)[1].split(" (offset", 1)[0])
    return rpaths


def is_system(dep):
    return (
        dep.startswith("/usr/lib/")
        or dep.startswith("/System/")
        or dep.startswith("/Library/Apple/")
    )


def resolve_dep(dep, owner):
    if dep.startswith("@rpath/"):
        name = dep[len("@rpath/") :]
        search = otool_rpaths(owner) + [str(owner.parent), "/opt/homebrew/lib", "/usr/local/lib"]
        for rp in search:
            cand = Path(rp) / name
            if cand.exists():
                return cand.resolve()
        return None
    if dep.startswith("@loader_path/"):
        cand = owner.parent / dep[len("@loader_path/") :]
        return cand.resolve() if cand.exists() else None
    if dep.startswith("@executable_path/"):
        return None
    p = Path(dep)
    return p.resolve() if p.exists() else None


def make_writable(path):
    path.chmod(path.stat().st_mode | stat.S_IWUSR)


def write_info_plist(contents, version):
    info = {
        "CFBundleDevelopmentRegion": "en",
        "CFBundleDisplayName": "Lunduke Space",
        "CFBundleExecutable": "lunduke-space",
        "CFBundleIconFile": "AppIcon",
        "CFBundleIdentifier": BUNDLE_ID,
        "CFBundleInfoDictionaryVersion": "6.0",
        "CFBundleName": "Lunduke Space",
        "CFBundlePackageType": "APPL",
        "CFBundleShortVersionString": version,
        "CFBundleVersion": version,
        "LSApplicationCategoryType": "public.app-category.games",
        "LSMinimumSystemVersion": "11.0",
        "NSHighResolutionCapable": True,
        "NSPrincipalClass": "NSApplication",
        "NSSupportsAutomaticGraphicsSwitching": True,
    }
    with (contents / "Info.plist").open("wb") as fh:
        plistlib.dump(info, fh)


def collect_and_copy_dylibs(exe, frameworks):
    frameworks.mkdir(parents=True, exist_ok=True)
    copied = {}
    originals = {str(exe.resolve()): exe}
    queue = [exe]
    seen = set()

    while queue:
        macho = queue.pop()
        key = str(macho.resolve())
        if key in seen:
            continue
        seen.add(key)
        inspect = originals.get(key, macho)
        for dep in otool_libs(inspect):
            if is_system(dep):
                continue
            resolved = resolve_dep(dep, inspect)
            if resolved is None:
                raise SystemExit(f"unresolved non-system dependency {dep!r} in {inspect}")
            rkey = str(resolved)
            if rkey in copied and (frameworks / copied[rkey]).exists():
                copied[dep] = copied[rkey]
                continue
            base = resolved.name
            dest = frameworks / base
            if dest.exists():
                stem, suffix, n = resolved.stem, resolved.suffix, 2
                while dest.exists():
                    dest = frameworks / f"{stem}-{n}{suffix}"
                    n += 1
                base = dest.name
            shutil.copy2(resolved, dest)
            make_writable(dest)
            copied[rkey] = base
            copied[dep] = base
            originals[str(dest.resolve())] = resolved
            queue.append(dest)
            print(f"bundled {resolved} -> Frameworks/{base}")
    return copied


def rewrite_macho(path, copied, is_exe):
    make_writable(path)
    if not is_exe:
        ident = otool_id(path)
        new_id = f"{FW_PREFIX}/{path.name}"
        if ident != new_id:
            run(["install_name_tool", "-id", new_id, str(path)])
    for dep in otool_libs(path):
        if is_system(dep) or dep.startswith(FW_PREFIX + "/"):
            continue
        resolved = resolve_dep(dep, path)
        base = copied.get(dep)
        if base is None and resolved is not None:
            base = copied.get(str(resolved))
        if base is None:
            raise SystemExit(f"no bundled mapping for {dep!r} in {path}")
        new = f"{FW_PREFIX}/{base}"
        if dep != new:
            run(["install_name_tool", "-change", dep, new, str(path)])
    for rp in otool_rpaths(path):
        run(["install_name_tool", "-delete_rpath", rp, str(path)])


def verify_no_homebrew(app):
    leaks = []
    for dirpath, _, files in os.walk(app):
        for name in files:
            path = Path(dirpath) / name
            kind = subprocess.check_output(["file", "-b", str(path)], text=True)
            if "Mach-O" not in kind:
                continue
            blob = subprocess.check_output(["otool", "-L", str(path)], text=True)
            blob += subprocess.check_output(["otool", "-l", str(path)], text=True)
            if "/opt/homebrew" in blob or "/usr/local" in blob:
                leaks.append(str(path))
                print(blob, file=sys.stderr)
    if leaks:
        raise SystemExit(
            "packaging/macos/bundle.py: Homebrew or /usr/local references remain in: "
            + ", ".join(leaks)
        )
    print("otool check: zero /opt/homebrew and /usr/local references")


def main():
    parser = argparse.ArgumentParser(description="Build a self-contained Lunduke Space.app")
    parser.add_argument("--src", required=True)
    parser.add_argument("--binary", required=True)
    parser.add_argument("--app", required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--icon", required=True, help="AppIcon.icns generated from the SVG")
    args = parser.parse_args()

    src = Path(args.src)
    binary = Path(args.binary)
    app = Path(args.app)
    icon = Path(args.icon)
    if not binary.is_file():
        raise SystemExit(f"missing binary {binary}")
    if not icon.is_file():
        raise SystemExit(f"missing icon {icon}")

    if app.exists():
        shutil.rmtree(app)
    contents = app / "Contents"
    macos = contents / "MacOS"
    frameworks = contents / "Frameworks"
    resources = contents / "Resources"
    macos.mkdir(parents=True)
    resources.mkdir(parents=True)

    write_info_plist(contents, args.version)
    shutil.copy2(icon, resources / "AppIcon.icns")
    shutil.copy2(src / "COPYING", resources / "COPYING")
    shutil.copy2(src / "README.md", resources / "README.md")

    exe = macos / "lunduke-space"
    shutil.copy2(binary, exe)
    make_writable(exe)
    exe.chmod(exe.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)

    copied = collect_and_copy_dylibs(exe, frameworks)
    rewrite_macho(exe, copied, is_exe=True)
    for dylib in sorted(frameworks.iterdir()):
        rewrite_macho(dylib, copied, is_exe=False)
    verify_no_homebrew(app)
    print(f"assembled {app}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
