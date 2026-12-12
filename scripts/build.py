"""Build and package the native app with the same pinned compiler on both hosts."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import hashlib
import os
from pathlib import Path
import platform
import shutil
import struct
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "out"
HOST = ROOT.parent / "invar" / "packages" / "host"
PIN = "413204a153e1511a0d34b83ef392b3a3889d9fbf"
RELEASE = "https://github.com/AFK-surf/pion/releases/download/ci-toolchains-4"
RUNTIME_SHA256 = "e79a5346dc62dc1487f84ca03766a3362d8dee3212c3b2073388ea8ca55884bd"
CCACHE = "ccache-4.14.4-windows-x86_64"
CCACHE_SHA256 = "e3084bd3660319dd27d561edb95e33a926b11ca1617985ea50ed8a2ec24fe80e"
ARCHIVES = {
    "darwin": ("darwin-arm64.tar.gz", "cbc940672266044da34f98d3a57e51038d9afed19806bb7959fb0e19840450af"),
    "win32": ("windows-x86_64.zip", "827db6df14fb1b73113f058de37ab925c4c98529f2c54c7b6faf56315b2f95a4"),
}
WIN_LIBS = ["user32.lib", "gdi32.lib", "shell32.lib", "ole32.lib", "uuid.lib",
            "windowscodecs.lib", "shlwapi.lib", "cabinet.lib"]


def run(*args, **options):
    print("+", *args, flush=True)
    subprocess.run(args, check=True, **options)


def verified_file(name, url, digest):
    path = OUT / name
    if not path.exists():
        with tempfile.TemporaryDirectory(dir=OUT) as temp:
            download = Path(temp) / name
            run("curl", "-fsSL", "--retry", "2", "-o", download, url)
            download.replace(path)
    if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
        path.unlink()
        raise SystemExit(f"Incorrect checksum for {name}")
    return path


def compiler(folder, system):
    suffix, digest = ARCHIVES[system]
    name = f"pion-{PIN}-{suffix}"
    archive = verified_file(name, f"{RELEASE}/{name}", digest)
    shutil.unpack_archive(archive, folder)
    home, = Path(folder).iterdir()
    return home


def windows_pion_cache(work):
    archive = verified_file(f"{CCACHE}.zip",
                            f"https://github.com/ccache/ccache/releases/download/v4.14.4/{CCACHE}.zip",
                            CCACHE_SHA256)
    shutil.unpack_archive(archive, work)
    tools = (work / CCACHE).resolve()
    ccache = tools / "ccache.exe"
    # Pion launches CC as a single executable when compiling the MSVC runtime.
    # Each ccache copy looks up its own name in the real LLVM directory.
    shutil.copyfile(ccache, tools / "clang.exe")
    shutil.copyfile(ccache, tools / "clang++.exe")
    env = dict(os.environ, CC=str(tools / "clang.exe"), CXX=str(tools / "clang++.exe"),
               CCACHE_PATH=str(Path(os.environ["CC"]).parent),
               CCACHE_DIR=str(work / "objects"), CCACHE_DEPEND="1")
    run(Path(env["CC"]), "--version", env=env)
    run(Path(env["CXX"]), "--version", env=env)
    return ccache, env


def run_pion(pionc, *args, env):
    start = time.monotonic()
    try:
        run(pionc, *args, env=env)
    finally:
        print(f"Pion {args[0]} took {time.monotonic() - start:.2f}s", flush=True)


def mac_runtime(home):
    # The shipped archives target macOS 15.8. Use the matching sources and
    # upstream builder in a sibling scratch directory, leaving Pion intact.
    builder = verified_file(f"pion-{PIN}-build-runtime.sh",
                            f"https://raw.githubusercontent.com/AFK-surf/pion/{PIN}/scripts/build-runtime.sh",
                            RUNTIME_SHA256)
    work = home.parent / "mac-runtime"
    script = work / "scripts/build-runtime.sh"
    script.parent.mkdir(parents=True)
    shutil.copyfile(builder, script)
    (work / "runtime").symlink_to(home / "share/pion/runtime", target_is_directory=True)
    lib = work / "lib"
    # Pion's size gate needs check-example-size.sh from its source tree.
    run("sh", script, "--out-dir", lib, "--simd", "--no-size-gate")
    os.environ.update(PION_RT_LIB=str(lib / "libpionrt.a"),
                      PION_RT_SIMD_LIB=str(lib / "libpionrt_simd.a"))


def configure(home, windows):
    for key in ("PION_RT_LIB", "PION_RT_SIMD_LIB", "PION_RT_EXTRA_CFLAGS", "PION_SRC", "PION_QBE"):
        os.environ.pop(key, None)
    if not windows:
        os.environ["MACOSX_DEPLOYMENT_TARGET"] = "15.0"
        mac_runtime(home)
        return home / "bin/pionc"

    # Use the SDK from the x64 VS developer environment. Leave PION_RT_LIB
    # unset so pionc builds the MSVC runtime object from share/pion/runtime.
    llvm = Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "LLVM/bin"
    os.environ.update(CC=str(llvm / "clang.exe"), CXX=str(llvm / "clang++.exe"),
                      PION_WIN_ABI="msvc", CPATH=str(home / "share/pion/runtime"),
                      PATH=str(llvm) + os.pathsep + os.environ["PATH"])
    if not (llvm / "clang.exe").is_file() or not os.environ.get("INCLUDE"):
        raise SystemExit("Use the VS 2022 x64 developer prompt with LLVM installed.")
    # Windows' system bash.exe may be a WSL launcher. Use Git for Windows.
    git_bash = Path(os.environ["ProgramFiles"]) / "Git/bin/bash.exe"
    run(git_bash, (HOST / "tools/fetch-webview2.sh").as_posix())
    return home / "bin/pionc.exe"


def licenses(home, destination):
    shutil.copytree("packaging/notices", destination)
    shutil.copy2("engine/LICENSE.unicode", destination)
    for name, src in [("invar", ROOT.parent / "invar"), ("pion", home)]:
        dst = destination / name
        dst.mkdir()
        for file in ["LICENSE", "THIRD_PARTY_NOTICES.md"]:
            shutil.copy2(src / file, dst)
        if (src / "LICENSES").exists():
            shutil.copytree(src / "LICENSES", dst / "LICENSES")


def windows_exe(source, output, *libraries):
    # Let lld-link search the SDK's LIB paths. Clang checks bare .lib inputs locally.
    linker_args = [arg for lib in libraries for arg in ("-Xlinker", lib)]
    run(os.environ["CC"], "--target=x86_64-pc-windows-msvc", "-fuse-ld=lld",
        "-D_CRT_SECURE_NO_WARNINGS", source, "-o", output, *linker_args)


def native_tests(windows):
    # Compile the hosted integration fixtures here too. Only the dedicated
    # workflow steps may run those binaries, after smoke has exited.
    if windows:
        windows_exe("desktop/tests/win_test.c", "out/win_test.exe", *WIN_LIBS)
        run(OUT / "win_test.exe")
        windows_exe("desktop/tests/win_integration.c", "out/win_integration.exe", *WIN_LIBS)
        windows_exe("desktop/tests/win_launcher.c", "out/win_launcher.exe", *WIN_LIBS, "dwmapi.lib")
        windows_exe("scripts/observe.c", OUT / "observe.exe", "user32.lib", "dwmapi.lib")
    else:
        for name in ("mac_test", "mac_focus_test"):
            run("clang", "-Wall", "-Wextra", "-Werror", "-fobjc-arc", f"desktop/tests/{name}.m",
                "-framework", "Cocoa", "-framework", "ApplicationServices", "-framework", "ImageIO",
                "-o", OUT / name)
        run(OUT / "mac_test")


def verify_windows_shots(shots):
    pages = ("01-suggestions", "03-link", "05-clips", "06-new-link", "10-keys", "11-actions",
             "15-favorites", "16-vsc", "17-clip-color", "18-clip-types", "19-action-filter", "20-links",
             "21-color-actions")
    expected = {f"{page}-{mode}.png" for page in pages for mode in ("light", "dark")}
    actual = {file.name for file in shots.iterdir()}
    if expected != actual:
        raise SystemExit(f"Missing pictures {sorted(expected - actual)}, unexpected {sorted(actual - expected)}")
    header = b"\x89PNG\r\n\x1a\n" + struct.pack(">I4sII", 13, b"IHDR", 2250, 1425)
    for name in sorted(expected):
        image = shots / name
        with image.open("rb") as stream:
            if stream.read(len(header)) != header:
                raise SystemExit(f"Expected a 2250 x 1425 panel PNG: {image}")
            stream.seek(-12, os.SEEK_END)
            if stream.read() != b"\0\0\0\0IEND\xae\x42\x60\x82":
                raise SystemExit(f"Incomplete panel PNG: {image}")


def windows_tests(pionc, env):
    fonts = Path(os.environ["SystemRoot"]) / "Fonts"
    for pattern in ("msyh*.ttc", "simsun.ttc", "simhei.ttf"):
        matches = sorted(f.name for f in fonts.glob(pattern) if f.is_file())
        print("Windows CJK font files", pattern, ", ".join(matches) or "none", flush=True)
    # Render in the same Pion test invocation. Publish only complete sets.
    with tempfile.TemporaryDirectory(dir=OUT) as temp:
        shots = Path(temp) / "shots"
        shots.mkdir()
        run_pion(pionc, "test", "--package", "engine", "--package", "desktop",
                 "--package", "kitebar", "--package", "kitebar_shots", "shots",
                 env=dict(env, MBUI_NO_SINGLE_INSTANCE="1", KITEBAR_SHOTS=str(shots)))
        verify_windows_shots(shots)
        shots.rename(OUT / "windows-shots")


def verify_launcher(exe):
    # A successful link can still select the standalone picture program.
    data = exe.read_bytes()
    if b"KITEBAR_SMOKE" not in data or b"KITEBAR_SHOTS" in data:
        raise SystemExit(f"Expected the Kitebar launcher entry point: {exe}")


def verify_windows(exe):
    data = exe.read_bytes()
    pe = struct.unpack_from("<I", data, 60)[0]
    if data[pe:pe + 6] != b"PE\0\0\x64\x86" or struct.unpack_from("<H", data, pe + 24 + 68)[0] != 2:
        raise SystemExit("Expected an x64 GUI executable")
    if b"MBUI_APP_ID=surf.afk.kitebar" not in data or "MBUI_ENV".encode("utf-16le") not in data:
        raise SystemExit("Missing application identity resource")
    imports = subprocess.check_output(["dumpbin", "/nologo", "/dependents", exe], text=True, errors="replace")
    libraries = [line.strip().lower() for line in imports.splitlines() if line.strip().lower().endswith(".dll")]
    if not libraries:
        raise SystemExit("No DLL imports reported by dumpbin")
    for dll in libraries:
        print("Import", dll)
        # SDK runners can have redistributables absent from a fresh Windows.
        if dll.startswith(("vcruntime", "msvcp1", "concrt", "libgcc", "libstdc++", "libwinpthread", "webview2loader")):
            raise SystemExit(f"Unexpected runtime DLL dependency: {dll}")
        if not dll.startswith(("api-ms-", "ext-ms-")) and not (Path(os.environ["SystemRoot"]) / "System32" / dll).is_file():
            raise SystemExit(f"Non-system DLL dependency: {dll}")


def smoke(exe, windows):
    # A clean hosted runner only. The observer sees window bounds and the
    # child PID, never keystrokes, accessibility data, or clipboard contents.
    observer = OUT / ("observe.exe" if windows else "observe")
    if not windows:
        run("clang", "scripts/observe.c", "-o", observer, "-framework", "CoreGraphics", "-framework", "CoreFoundation")
    child = subprocess.Popen([exe], env=dict(os.environ, KITEBAR_SMOKE="1"))
    try:
        run(observer, str(child.pid), timeout=18)
        if child.wait(timeout=6) != 0:
            raise SystemExit("Launcher exited unsuccessfully")
    finally:
        if child.pid > 0 and child.poll() is None:
            child.kill()
            child.wait(timeout=5)


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("--ci", action="store_true", help="test and smoke on a clean hosted CI runner")
    ci = args.parse_args().ci
    windows = sys.platform == "win32"
    if (sys.platform, platform.machine().lower()) not in {("darwin", "arm64"), ("win32", "amd64")}:
        raise SystemExit("Supported build hosts: macOS Apple Silicon and Windows x64")
    if ci and os.environ.get("GITHUB_ACTIONS") != "true":
        raise SystemExit("--ci is for GitHub Actions only")
    os.chdir(ROOT)
    OUT.mkdir(exist_ok=True)
    with ExitStack() as stack:
        folder = stack.enter_context(tempfile.TemporaryDirectory(dir=OUT))
        home = compiler(folder, sys.platform)
        pionc = configure(home, windows)
        env = os.environ
        ccache = None
        if ci and windows:
            work = stack.enter_context(tempfile.TemporaryDirectory(dir=os.environ["RUNNER_TEMP"]))
            ccache, env = windows_pion_cache(Path(work))
        bundle = OUT / ("windows" if windows else "Kitebar.app")
        if bundle.exists():
            shutil.rmtree(bundle)
        exe = bundle / ("Kitebar.exe" if windows else "Contents/MacOS/Kitebar")
        exe.parent.mkdir(parents=True)
        if ci:
            with ThreadPoolExecutor(max_workers=1) as pool:
                native = pool.submit(native_tests, windows)
                if windows:
                    windows_tests(pionc, env)
                else:
                    run_pion(pionc, "test", ".",
                             env=dict(env, MBUI_NO_SINGLE_INSTANCE="1"))
                native.result()
            if ccache:
                run(ccache, "--show-stats", env=env)
        run_pion(pionc, "build", "--release", ".", "-o", exe, env=env)
        verify_launcher(exe)
        if ccache:
            run(ccache, "--show-stats", env=env)
        if windows:
            verify_windows(exe)
            licenses(home, bundle / "Licenses")
            shutil.make_archive(str(OUT / "Kitebar-Windows-x64"), "zip", bundle)
        else:
            licenses(home, bundle / "Contents/Resources/Licenses")
            run("bash", "scripts/package-mac.sh")
        if ci:
            check = Path(folder) / "unpacked"
            if windows:
                # Both smoke and the later hosted hotkey test use this extraction.
                check = OUT / "launcher-test"
                check.mkdir()
                shutil.unpack_archive(OUT / "Kitebar-Windows-x64.zip", check)
                app = check / "Kitebar.exe"
            else:
                run("ditto", "-x", "-k", OUT / "Kitebar-macOS-arm64.zip", check)
                run("codesign", "--verify", "--strict", check / "Kitebar.app")
                app = check / "Kitebar.app/Contents/MacOS/Kitebar"
            smoke(app, windows)


if __name__ == "__main__":
    main()
