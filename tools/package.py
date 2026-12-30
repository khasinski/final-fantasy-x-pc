#!/usr/bin/env python3
"""Package Final Fantasy X PC port builds for macOS arm64, Linux arm64/x86-64, and Windows x86-64.

Usage:
  python3 tools/package.py --target macos-arm64 --build build --out dist
  python3 tools/package.py --target linux-x86_64 --build build/linux-x86_64 --out dist [--appdir]
  python3 tools/package.py --target linux-arm64 --build build/linux-arm64 --out dist [--appdir]
  python3 tools/package.py --target windows-x86_64 --build build/windows-x86_64 --out dist [--sdl3-dll PATH]

--editor PATH adds the save editor (cargo build --release in save-editor), which the Escape menu opens.
"""
import argparse, os, re, shutil, stat, subprocess, sys, tarfile, zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

INFO_PLIST = """<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>en</string>
    <key>CFBundleDisplayName</key>
    <string>{name}</string>
    <key>CFBundleExecutable</key>
    <string>{executable}</string>
    <key>CFBundleIconFile</key>
    <string>icon</string>
    <key>CFBundleIdentifier</key>
    <string>org.ffx-pc.{executable}</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>{name}</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>{version}</string>
    <key>CFBundleVersion</key>
    <string>{version}</string>
    <key>LSMinimumSystemVersion</key>
    <string>13.0</string>
    <key>NSHighResolutionCapable</key>
    <true/>
</dict>
</plist>
"""

LINUX_DESKTOP = """[Desktop Entry]
Type=Application
Name=Final Fantasy X
Exec=ffx
Icon=ffx
Categories=Game;RolePlaying;
Terminal=false
"""

EDITOR_DESKTOP = """[Desktop Entry]
Type=Application
Name=FFX Save Editor
Exec=ffx-save-editor
Icon=ffx
Categories=Game;Utility;
Terminal=false
"""

APPIMAGE_APPRUN = """#!/bin/sh
HERE="$(dirname "$(readlink -f "${0}")")"
export LD_LIBRARY_PATH="${HERE}/usr/lib:${LD_LIBRARY_PATH}"
exec "${HERE}/usr/bin/ffx" "$@"
"""


def copy_docs(dest_dir):
    for name in ("README.md", "LICENSE"):
        src = os.path.join(ROOT, name)
        if os.path.isfile(src):
            shutil.copy2(src, os.path.join(dest_dir, name))


def copy_icon(name, dest):
    shutil.copy2(os.path.join(ROOT, "packaging", "icon", name), dest)


def write_desktop_entry(share, editor=None):
    """The menu entry and its icon below a share directory."""
    applications = os.path.join(share, "applications")
    icons = os.path.join(share, "icons", "hicolor", "512x512", "apps")
    os.makedirs(applications)
    os.makedirs(icons)
    with open(os.path.join(applications, "ffx.desktop"), "w") as f:
        f.write(LINUX_DESKTOP)
    if editor:
        with open(os.path.join(applications, "ffx-save-editor.desktop"), "w") as f:
            f.write(EDITOR_DESKTOP)
    copy_icon("icon.png", os.path.join(icons, "ffx.png"))


def find_macos_sdl3(binary):
    res = subprocess.run(["otool", "-L", binary], capture_output=True, text=True)
    if res.returncode != 0:
        return None
    for line in res.stdout.splitlines()[1:]:
        dep = line.strip().split(" ", 1)[0]
        if "libSDL3" in os.path.basename(dep) and os.path.isfile(dep):
            return dep
    return None


START_HERE_MACOS = """Final Fantasy X, native PC port (unofficial, {version}).
This archive contains no game data — you need your own PS2 ISO image of Final Fantasy X
(PAL, USA, Japan, or International).

Open "Final Fantasy X.app" and choose your disc image when prompted (or on the Disc & Saves
page of the Escape menu). The same page opens the save editor. "FFX Save Editor.app" is the same editor on its own, for example
for the memory cards of PCSX2.

Keyboard shortcuts:
  Esc        Open / close options menu
  F2         Cycle renderer (Native GPU / GS Accurate / Software)
  F3 / Tab   Cycle game speed / hold for fast-forward
  F4         Toggle live performance HUD
  F5         Toggle cutscene & dialogue skip
  F6 / F9    Quick Save / Quick Load
  F7         Toggle Auto-Battle
  F8         Toggle Free Camera (WASD / Q / E / Arrows / + / -)
  F10        Save Sphere Anywhere (full heal + Save menu)
  F11        Toggle Fullscreen
"""


def check_macos_version(binary):
    """A release must start on the oldest system that its Info.plist names, not only on the one it was built on."""
    promised = re.search(r"LSMinimumSystemVersion</key>\s*<string>([\d.]+)", INFO_PLIST)[1]
    needed = re.search(r"minos ([\d.]+)", subprocess.run(["otool", "-l", binary], capture_output=True, text=True).stdout)[1]
    if [int(n) for n in needed.split(".")] > [int(n) for n in promised.split(".")]:
        sys.exit(f"{binary} needs macOS {needed}, the package promises {promised}: "
                 f"build it, and SDL3, with -DCMAKE_OSX_DEPLOYMENT_TARGET={promised}")


def write_app(app, executable, name, version):
    """An application bundle without libraries. Returns its Contents."""
    contents = os.path.join(app, "Contents")
    os.makedirs(os.path.join(contents, "MacOS"))
    os.makedirs(os.path.join(contents, "Resources"))
    shutil.copy2(executable, os.path.join(contents, "MacOS", os.path.basename(executable)))
    with open(os.path.join(contents, "Info.plist"), "w") as f:
        f.write(INFO_PLIST.format(version=version, name=name, executable=os.path.basename(executable)))
    copy_icon("icon.icns", os.path.join(contents, "Resources", "icon.icns"))
    return contents


def package_macos(build_dir, out_dir, version, archive, sign_identity=None, editor=None):
    exe = os.path.join(build_dir, "ffx")
    if not os.path.isfile(exe):
        sys.exit(f"missing executable: {exe}")

    stage_name = f"ffx-macos-arm64-{version}"
    stage = os.path.join(out_dir, stage_name)
    if os.path.exists(stage):
        shutil.rmtree(stage)
    app = os.path.join(stage, "Final Fantasy X.app")
    contents = write_app(app, exe, "Final Fantasy X", version)
    fw_dir = os.path.join(contents, "Frameworks")
    os.makedirs(fw_dir)
    dst_exe = os.path.join(contents, "MacOS", "ffx")
    copy_docs(os.path.join(contents, "Resources"))
    editors = []
    if editor:      # inside the game for its Escape menu, where moving the game cannot separate them, and on its own
        editors = [os.path.join(folder, "FFX Save Editor.app") for folder in (os.path.join(contents, "Applications"), stage)]
        for place in editors:
            write_app(place, editor, "FFX Save Editor", version)
    copy_docs(stage)
    with open(os.path.join(stage, "START-HERE.txt"), "w") as f:
        f.write(START_HERE_MACOS.format(version=version))

    entitlements = os.path.join(ROOT, "packaging", "macos", "entitlements.plist")
    sdl3 = find_macos_sdl3(dst_exe)
    dst_sdl = None
    if sdl3:
        sdl_name = os.path.basename(sdl3)
        dst_sdl = os.path.join(fw_dir, sdl_name)
        shutil.copy2(sdl3, dst_sdl)
        os.chmod(dst_sdl, 0o755)
        subprocess.run(["install_name_tool", "-id", f"@executable_path/../Frameworks/{sdl_name}", dst_sdl], check=True)
        subprocess.run(["install_name_tool", "-change", sdl3, f"@executable_path/../Frameworks/{sdl_name}", dst_exe], check=True)

    if sign_identity:
        for binary in filter(None, (dst_exe, dst_sdl, editor)):
            check_macos_version(binary)
        if dst_sdl:
            subprocess.run(["codesign", "--force", "--options", "runtime", "--timestamp",
                            "--sign", sign_identity, dst_sdl], check=True)
        for place in editors:       # what is inside must be signed before the game
            subprocess.run(["codesign", "--force", "--options", "runtime", "--timestamp",
                            "--sign", sign_identity, place], check=True)
        sign_cmd = ["codesign", "--force", "--options", "runtime", "--timestamp", "--sign", sign_identity]
        if os.path.isfile(entitlements):
            sign_cmd += ["--entitlements", entitlements]
        sign_cmd.append(app)
        subprocess.run(sign_cmd, check=True)
        subprocess.run(["codesign", "--verify", "--strict", "--verbose=2", app], check=True)
    else:
        if dst_sdl:
            subprocess.run(["codesign", "--force", "--sign", "-", dst_sdl], check=False)
        subprocess.run(["codesign", "--force", "--deep", "--sign", "-", app], check=False)
        if editors:
            subprocess.run(["codesign", "--force", "--sign", "-", editors[1]], check=False)

    print(f"Created macOS app bundle: {app}")
    if archive:
        zip_path = os.path.join(out_dir, f"{stage_name}.zip")
        if os.path.exists(zip_path):
            os.remove(zip_path)
        subprocess.run(["ditto", "-c", "-k", "--sequesterRsrc", "--keepParent", stage, zip_path], check=True)
        print(f"Created archive: {zip_path}")


def package_linux(target, build_dir, out_dir, version, appdir, archive, editor=None):
    exe = os.path.join(build_dir, "ffx")
    if not os.path.isfile(exe):
        sys.exit(f"missing executable: {exe}")

    stage = os.path.join(out_dir, f"ffx-{target}-{version}")
    if os.path.exists(stage):
        shutil.rmtree(stage)
    os.makedirs(os.path.join(stage, "bin"))
    shutil.copy2(exe, os.path.join(stage, "bin", "ffx"))
    if editor:
        shutil.copy2(editor, os.path.join(stage, "bin", "ffx-save-editor"))
    write_desktop_entry(os.path.join(stage, "share"), editor)
    copy_docs(stage)
    print(f"Created Linux layout: {stage}")

    if appdir:
        ad = os.path.join(out_dir, f"ffx-{target}.AppDir")
        if os.path.exists(ad):
            shutil.rmtree(ad)
        os.makedirs(os.path.join(ad, "usr", "bin"))
        os.makedirs(os.path.join(ad, "usr", "lib"))
        shutil.copy2(exe, os.path.join(ad, "usr", "bin", "ffx"))
        if editor:
            shutil.copy2(editor, os.path.join(ad, "usr", "bin", "ffx-save-editor"))
        with open(os.path.join(ad, "ffx.desktop"), "w") as f:
            f.write(LINUX_DESKTOP)
        copy_icon("icon.png", os.path.join(ad, "ffx.png"))
        copy_icon("icon.png", os.path.join(ad, ".DirIcon"))
        write_desktop_entry(os.path.join(ad, "usr", "share"), editor)
        apprun = os.path.join(ad, "AppRun")
        with open(apprun, "w") as f:
            f.write(APPIMAGE_APPRUN)
        os.chmod(apprun, os.stat(apprun).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
        copy_docs(ad)
        print(f"Created AppImage AppDir: {ad}")

    if archive:
        tar_path = os.path.join(out_dir, f"ffx-{target}-{version}.tar.gz")
        with tarfile.open(tar_path, "w:gz") as tf:
            tf.add(stage, arcname=os.path.basename(stage))
        print(f"Created archive: {tar_path}")


def package_windows(build_dir, out_dir, version, sdl3_dll, archive, editor=None):
    exe = os.path.join(build_dir, "ffx.exe")
    if not os.path.isfile(exe):
        sys.exit(f"missing executable: {exe}")

    stage = os.path.join(out_dir, f"ffx-windows-x86_64-{version}")
    if os.path.exists(stage):
        shutil.rmtree(stage)
    os.makedirs(stage)
    shutil.copy2(exe, os.path.join(stage, "ffx.exe"))
    if editor:
        shutil.copy2(editor, os.path.join(stage, "ffx-save-editor.exe"))
    if sdl3_dll:
        if not os.path.isfile(sdl3_dll):
            sys.exit(f"missing SDL3.dll: {sdl3_dll}")
        shutil.copy2(sdl3_dll, os.path.join(stage, "SDL3.dll"))
    else:
        candidate = os.path.join(build_dir, "SDL3.dll")
        if os.path.isfile(candidate):
            shutil.copy2(candidate, os.path.join(stage, "SDL3.dll"))
    copy_docs(stage)
    print(f"Created Windows layout: {stage}")

    if archive:
        zip_path = os.path.join(out_dir, f"ffx-windows-x86_64-{version}.zip")
        with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED) as zf:
            for root, _, files in os.walk(stage):
                for name in sorted(files):
                    full = os.path.join(root, name)
                    zf.write(full, os.path.relpath(full, out_dir))
        print(f"Created archive: {zip_path}")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--target", required=True, choices=("macos-arm64", "linux-x86_64", "linux-arm64", "windows-x86_64"))
    p.add_argument("--build", required=True, help="CMake build directory containing ffx / ffx.exe")
    p.add_argument("--out", default="dist", help="output directory for bundles and archives")
    p.add_argument("--version", default="0.1.0", help="package version string")
    p.add_argument("--sign-identity", help="macOS Developer ID Application signing identity")
    p.add_argument("--sdl3-dll", help="path to SDL3.dll for Windows packaging")
    p.add_argument("--editor", help="ffx-save-editor to put next to the game")
    p.add_argument("--appdir", action="store_true", help="also create Linux AppImage AppDir layout")
    p.add_argument("--no-archive", action="store_true", help="skip creating .tar.gz / .zip archive")
    a = p.parse_args()

    if a.editor and not os.path.isfile(a.editor):
        sys.exit(f"missing save editor: {a.editor}")
    os.makedirs(a.out, exist_ok=True)
    if a.target == "macos-arm64":
        package_macos(a.build, a.out, a.version, not a.no_archive, a.sign_identity, a.editor)
    elif a.target in ("linux-x86_64", "linux-arm64"):
        package_linux(a.target, a.build, a.out, a.version, a.appdir, not a.no_archive, a.editor)
    else:
        package_windows(a.build, a.out, a.version, a.sdl3_dll, not a.no_archive, a.editor)


if __name__ == "__main__":
    main()
