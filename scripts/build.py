"""Build and package the native app with the same pinned compiler on both hosts."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import hashlib
import os
from pathlib import Path
import platform
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zipfile

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "out"
HOST = ROOT.parent / "invar" / "packages" / "host"
UPDATER_CLI = ROOT.parent / "invar" / "packages" / "updater_cli"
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
            "windowscodecs.lib", "shlwapi.lib", "cabinet.lib", "advapi32.lib", "powrprof.lib"]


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


def collect_tools(jobs):
    results = {}
    errors = []
    for name, job in jobs.items():
        try:
            results[name] = job.result()
        except (Exception, SystemExit) as error:
            print(f"{name} setup failed: {error}", file=sys.stderr, flush=True)
            errors.append(error)
    if errors:
        raise errors[0]
    return results


def fresh_dir(stack, path):
    if path.exists() or path.is_symlink():
        if path.is_symlink() or path.is_file():
            path.unlink()
        else:
            shutil.rmtree(path)
    path.mkdir(parents=True)
    stack.callback(shutil.rmtree, path, ignore_errors=True)
    return path


def windows_pion_cache(work, base_env):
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
    # Keep objects beside the restored Pion cache so the workflow saves both.
    persistent = base_env.get("PION_CACHE_DIR")
    cache_dir = Path(persistent).resolve() if persistent else None
    objects = cache_dir / "ccache" if cache_dir else work / "objects"
    objects.mkdir(parents=True, exist_ok=True)
    print(f"ccache directory {objects} ({'persistent' if cache_dir else 'temporary'})", flush=True)
    env = dict(
        base_env,
        CC=str(tools / "clang.exe"),
        CXX=str(tools / "clang++.exe"),
        CCACHE_PATH=str(Path(base_env["CC"]).parent),
        CCACHE_DIR=str(objects),
        CCACHE_DEPEND="1",
        CCACHE_NOHASHDIR="1",
        CCACHE_BASEDIR=str(ROOT.parent),
        CCACHE_COMPILERCHECK="content",
        CCACHE_SLOPPINESS="include_file_mtime,include_file_ctime",
    )
    if cache_dir is not None:
        env["PION_CACHE_DIR"] = str(cache_dir)
    with ThreadPoolExecutor(max_workers=2) as pool:
        collect_tools({key: pool.submit(run, Path(env[key]), "--version", env=env)
                       for key in ("CC", "CXX")})
    run(ccache, "--zero-stats", env=env)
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


def windows_tools():
    # Use the SDK from the x64 VS developer environment. Leave PION_RT_LIB
    # unset so pionc builds the MSVC runtime object from share/pion/runtime.
    llvm = Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "LLVM/bin"
    if not (llvm / "clang.exe").is_file():
        raise SystemExit("Install LLVM in the standard Program Files directory.")
    os.environ.update(CC=str(llvm / "clang.exe"), CXX=str(llvm / "clang++.exe"), PION_WIN_ABI="msvc")
    # Windows' system bash.exe may be a WSL launcher. Use Git for Windows.
    return llvm, Path(os.environ["ProgramFiles"]) / "Git/bin/bash.exe"


VCVARS_MARK = "===KITEBAR_VCVARS_ENV==="


def vs_output(stage, args, **options):
    try:
        return subprocess.check_output(args, stderr=subprocess.PIPE, **options)
    except subprocess.CalledProcessError as error:
        # Keep stderr on the cause. Tool output may contain environment values.
        raise SystemExit(f"{stage} failed with exit code {error.returncode}") from error


def vcvars_split(data):
    # cmd /u writes the marker and set output as UTF-16. Find the marker in the
    # raw bytes, since helpers vcvars runs before it may write single-byte text.
    mark = VCVARS_MARK.encode("utf-16-le")
    index = data.find(mark)
    if index < 0:
        return data, None
    return data[:index], data[index + len(mark):].decode("utf-16-le")


def vcvars_diagnostics(stdout, stderr):
    # Only what vcvars printed before the marker. Drop anything shaped like a variable.
    for name, data in (("stdout", vcvars_split(stdout or b"")[0]), ("stderr", stderr or b"")):
        wide = len(data) >= 2 and data[1::2].count(0) * 2 >= len(data) // 2
        text = data.decode("utf-16-le" if wide else "utf-8", errors="replace").replace("\ufeff", "")
        lines = [line for line in text.splitlines() if line.strip() and "=" not in line]
        print(f"vcvars64.bat {name} before {VCVARS_MARK} ({len(lines)} lines):", file=sys.stderr)
        for line in lines[-40:]:
            print("  " + line, file=sys.stderr)
    sys.stderr.flush()


def visual_studio():
    vswhere = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
    roots = vs_output("vswhere", [
        vswhere, "-latest", "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
        "-property", "installationPath", "-utf8"]).decode("utf-8-sig").splitlines()
    if len(roots) != 1 or not Path(roots[0]).is_absolute():
        raise SystemExit("Expected one installation path from vswhere -latest.")
    # Keep paths out of cmd syntax. Only query tool variables after vcvars succeeds.
    # 'set LIB' also returns LIBPATH. Discard other prefix matches such as PATHEXT.
    # Print vcvars' own diagnostics, then a marker. Only lines after it are parsed.
    command = (r"call .\vcvars64.bat -vcvars_ver=14.44 && (echo " + VCVARS_MARK + "&set INCLUDE&set LIB&set PATH"
               "&if defined EXTERNAL_INCLUDE set EXTERNAL_INCLUDE"
               "&if defined VCToolsInstallDir set VCToolsInstallDir"
               "&if defined WindowsSdkDir set WindowsSdkDir"
               "&if defined WindowsSDKVersion set WindowsSDKVersion"
               "&if defined UniversalCRTSdkDir set UniversalCRTSdkDir"
               "&if defined UCRTVersion set UCRTVersion"
               "&set VCToolsVersion&set VSCMD_ARG_TGT_ARCH)")
    cmd = Path(os.environ["SystemRoot"]) / "System32/cmd.exe"
    result = subprocess.run([cmd, "/d", "/u", "/v:off", "/s", "/c", command], capture_output=True,
                            cwd=Path(roots[0]) / "VC/Auxiliary/Build")
    text = vcvars_split(result.stdout)[1]
    if result.returncode or text is None:
        vcvars_diagnostics(result.stdout, result.stderr)
        raise SystemExit(f"vcvars64.bat failed with exit code {result.returncode}")
    required = {"INCLUDE", "LIB", "PATH", "VCTOOLSVERSION", "VSCMD_ARG_TGT_ARCH"}
    allowed = required | {"LIBPATH", "EXTERNAL_INCLUDE", "VCTOOLSINSTALLDIR", "WINDOWSSDKDIR",
                          "WINDOWSSDKVERSION", "UNIVERSALCRTSDKDIR", "UCRTVERSION"}
    env = {}
    for line in text.splitlines():
        name, sep, value = line.partition("=")
        key = name.upper()
        if sep and key in allowed and value.strip():
            env[key] = value
    missing = sorted(required - env.keys())
    if missing:
        vcvars_diagnostics(result.stdout, result.stderr)
        raise SystemExit("Missing Visual Studio settings: " + ", ".join(missing))
    version = env["VCTOOLSVERSION"]
    if env["VSCMD_ARG_TGT_ARCH"].lower() != "x64" or not re.fullmatch(r"14\.44\.[0-9]+(\.[0-9]+)*", version):
        raise SystemExit("Expected the x64 MSVC 14.44 toolset.")
    print("VCToolsVersion=" + version, flush=True)
    return env


def fetch_webview2(git_bash):
    run(git_bash, (HOST / "tools/fetch-webview2.sh").as_posix())


def prepare_invar(git_bash):
    revision = os.environ.get("INVAR_REV", "")
    if not re.fullmatch("[0-9a-f]{40}", revision):
        raise SystemExit("Expected a full lowercase Invar revision.")
    source = ROOT.parent / "invar"
    source.mkdir(exist_ok=True)
    if source.is_symlink() or any(source.iterdir()):
        raise SystemExit("Expected an empty Invar directory.")
    git = ("git", "-C", source)
    run(*git, "init", "-q")
    run(*git, "fetch", "-q", "--no-tags", "--depth=1", "https://github.com/AFK-surf/invar.git", revision)
    fetched = subprocess.check_output([*git, "rev-parse", "--verify", "FETCH_HEAD"])
    if fetched.rstrip(b"\r\n") != revision.encode("ascii"):
        raise SystemExit("Unexpected Invar revision.")
    run(*git, "checkout", "-q", "--detach", "FETCH_HEAD")
    fetch_webview2(git_bash)


def reset_pion_env():
    for key in ("PION_RT_LIB", "PION_RT_SIMD_LIB", "PION_RT_EXTRA_CFLAGS", "PION_SRC", "PION_QBE"):
        os.environ.pop(key, None)


def prepare_windows_ci(folder, cache_work):
    reset_pion_env()
    llvm, git_bash = windows_tools()
    # Keep the process environment fixed until all four jobs finish.
    os.environ.pop("CPATH", None)
    base_env = os.environ.copy()
    start = time.monotonic()
    try:
        with ThreadPoolExecutor(max_workers=4) as pool:
            tools = collect_tools({
                "Visual Studio": pool.submit(visual_studio),
                "Pion": pool.submit(compiler, folder, sys.platform),
                "Invar/WebView2": pool.submit(prepare_invar, git_bash),
                "ccache": pool.submit(windows_pion_cache, cache_work, base_env),
            })
    finally:
        print(f"Windows parallel setup took {time.monotonic() - start:.2f}s", flush=True)
    home = tools["Pion"]
    ccache, env = tools["ccache"]
    sdk = tools["Visual Studio"]
    sdk.update(PATH=str(llvm) + os.pathsep + sdk["PATH"], CPATH=str(home / "share/pion/runtime"))
    os.environ.update(sdk)
    env.update(sdk)
    env.pop("KITEBAR_SHOTS", None)
    env.pop("MBUI_NO_SINGLE_INSTANCE", None)
    return home, ccache, env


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
                "-framework", "ServiceManagement", "-o", OUT / name)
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
    with tempfile.TemporaryDirectory(dir=OUT) as temp:
        shots = Path(temp) / "shots"
        shots.mkdir()
        run_pion(pionc, "test", "--package", "engine", "--package", "desktop",
                 "--package", "kitebar", "--package", "kitebar_shots", "shots",
                 env=dict(env, MBUI_NO_SINGLE_INSTANCE="1", KITEBAR_SHOTS=str(shots), PION_JOBS="2"))
        verify_windows_shots(shots)
        shots.rename(OUT / "windows-shots")


def windows_ci(pionc, env, release, updater_cmd):
    # Start everything at once. Release mode strips debug_assert, so the tests
    # keep their own development build. The two Pion commands share the cache
    # and split the runner's cores. No compiler output is read for scheduling.
    start = time.monotonic()
    def build_both():
        run_pion(*release, env=dict(env, PION_JOBS="2"))
        run_pion(*updater_cmd, env=dict(env, PION_JOBS="2"))
    with ThreadPoolExecutor(max_workers=3) as pool:
        collect_tools({"Native tests": pool.submit(native_tests, True),
                       "Pion test": pool.submit(windows_tests, pionc, env),
                       "Pion build": pool.submit(build_both)})
    print(f"Windows tests and release took {time.monotonic() - start:.2f}s", flush=True)


def verify_updater_helper(helper):
    result = subprocess.run([str(helper), "--version"], capture_output=True, text=True, check=False)
    if result.returncode != 0:
        raise SystemExit(f"invar-updater --version failed ({result.returncode}): {result.stderr}")
    print("Updater helper:", result.stdout.strip(), flush=True)


def verify_windows_zip(archive, expected_build):
    with zipfile.ZipFile(archive, "r") as zf:
        names = set(zf.namelist())
        required = {"Kitebar.exe", "invar-updater.exe", ".invar-build-id"}
        missing = sorted(required - names)
        if missing:
            raise SystemExit(f"Windows archive {archive} missing required files: {missing}")
        build_id = zf.read(".invar-build-id").decode("utf-8").strip()
        if build_id != str(expected_build):
            raise SystemExit(f"Unexpected .invar-build-id in {archive}: {build_id!r} != {expected_build!r}")


def temporary_windows_build_env(stack, build, version):
    if build == 1 and version == "0.1.0":
        return
    env_file = ROOT / "packaging" / "windows" / "Kitebar.env"
    rc_file = ROOT / "packaging" / "windows" / "Kitebar.rc"
    original = env_file.read_bytes()
    rc_stat = rc_file.stat()
    def restore():
        env_file.write_bytes(original)
        os.utime(rc_file, (rc_stat.st_atime, rc_stat.st_mtime))
    stack.callback(restore)
    lines = [line for line in original.decode("utf-8").splitlines()
             if not line.startswith("MBUI_BUILD=") and not line.startswith("MBUI_VERSION=")]
    lines.append(f"MBUI_VERSION={version}")
    lines.append(f"MBUI_BUILD={build}")
    env_file.write_text("\n".join(lines) + "\n", encoding="utf-8")
    # Touch Kitebar.rc so resource compilation never reuses a stale .res cached for build=1.
    os.utime(rc_file, None)


def run_sign_release_tests():
    run(sys.executable, "-m", "unittest", "scripts/test_sign_release.py")


def verify_launcher(exe):
    # A successful link can still select the standalone picture program.
    data = exe.read_bytes()
    if b"KITEBAR_SMOKE" not in data or b"KITEBAR_SHOTS" in data:
        raise SystemExit(f"Expected the Kitebar launcher entry point: {exe}")


def verify_windows(exe, expected_build, expected_version):
    data = exe.read_bytes()
    pe = struct.unpack_from("<I", data, 60)[0]
    if data[pe:pe + 6] != b"PE\0\0\x64\x86" or struct.unpack_from("<H", data, pe + 24 + 68)[0] != 2:
        raise SystemExit("Expected an x64 GUI executable")
    if b"MBUI_APP_ID=surf.afk.kitebar" not in data or "MBUI_ENV".encode("utf-16le") not in data:
        raise SystemExit("Missing application identity resource")
    expected_marker = f"MBUI_BUILD={expected_build}".encode("utf-8")
    if expected_marker not in data:
        raise SystemExit(f"Missing embedded {expected_marker.decode('utf-8')} in {exe}")
    expected_ver_marker = f"MBUI_VERSION={expected_version}".encode("utf-8")
    if expected_ver_marker not in data:
        raise SystemExit(f"Missing embedded {expected_ver_marker.decode('utf-8')} in {exe}")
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
    # A clean hosted runner only. The observer checks window geometry by PID,
    # never keystrokes, accessibility data, or clipboard contents.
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
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ci", action="store_true", help="test and smoke on a clean hosted CI runner")
    parser.add_argument("--test", action="store_true", help="run Pion and signing script tests before packaging")
    parser.add_argument("--release-windows", action="store_true",
                        help="use hosted VS+ccache setup on Windows without running shots/smoke")
    parser.add_argument("--version", default=os.environ.get("KITEBAR_VERSION", "0.1.0"),
                        help="marketing semver string (default: KITEBAR_VERSION or 0.1.0)")
    parser.add_argument("--build", type=int, default=int(os.environ.get("KITEBAR_BUILD", "1")),
                        help="positive monotonic build number (default: KITEBAR_BUILD or 1)")
    parsed = parser.parse_args()
    ci = parsed.ci
    run_tests = parsed.test
    release_windows = parsed.release_windows
    version = parsed.version.strip()
    build = parsed.build
    if not version or any(ch.isspace() for ch in version):
        raise SystemExit(f"Invalid --version: {version!r}")
    if build <= 0:
        raise SystemExit(f"--build must be positive, got {build}")
    windows = sys.platform == "win32"
    if (sys.platform, platform.machine().lower()) not in {("darwin", "arm64"), ("win32", "amd64")}:
        raise SystemExit("Supported build hosts: macOS Apple Silicon and Windows x64")
    if ci and os.environ.get("GITHUB_ACTIONS") != "true":
        raise SystemExit("--ci is for GitHub Actions only")
    if ci and os.environ.get("PION_REV") != PIN:
        raise SystemExit("The CI cache revision must match the pinned Pion compiler")
    os.chdir(ROOT)
    OUT.mkdir(exist_ok=True)
    with ExitStack() as stack:
        folder = fresh_dir(stack, OUT / f"pion-{PIN}")
        if (ci or release_windows) and windows:
            work = fresh_dir(stack, Path(os.environ["RUNNER_TEMP"]) / f"kitebar-{CCACHE}")
            if release_windows and (ROOT.parent / "invar").exists():
                reset_pion_env()
                llvm, git_bash = windows_tools()
                os.environ.pop("CPATH", None)
                base_env = os.environ.copy()
                with ThreadPoolExecutor(max_workers=4) as pool:
                    tools = collect_tools({
                        "Visual Studio": pool.submit(visual_studio),
                        "Pion": pool.submit(compiler, folder, sys.platform),
                        "WebView2": pool.submit(fetch_webview2, git_bash),
                        "ccache": pool.submit(windows_pion_cache, work, base_env),
                    })
                home = tools["Pion"]
                ccache, env = tools["ccache"]
                sdk = tools["Visual Studio"]
                sdk.update(PATH=str(llvm) + os.pathsep + sdk["PATH"], CPATH=str(home / "share/pion/runtime"))
                os.environ.update(sdk)
                env.update(sdk)
            else:
                home, ccache, env = prepare_windows_ci(folder, work)
        else:
            home = compiler(folder, sys.platform)
            reset_pion_env()
            if windows:
                llvm, git_bash = windows_tools()
                if not os.environ.get("INCLUDE"):
                    raise SystemExit("Use the VS 2022 x64 developer prompt with LLVM installed.")
                os.environ["PATH"] = str(llvm) + os.pathsep + os.environ["PATH"]
                os.environ["CPATH"] = str(home / "share/pion/runtime")
                fetch_webview2(git_bash)
            else:
                os.environ["MACOSX_DEPLOYMENT_TARGET"] = "15.0"
                mac_runtime(home)
            ccache, env = None, os.environ
        pionc = home / ("bin/pionc.exe" if windows else "bin/pionc")
        bundle = OUT / ("windows" if windows else "Kitebar.app")
        if bundle.exists():
            shutil.rmtree(bundle)
        exe = bundle / ("Kitebar.exe" if windows else "Contents/MacOS/Kitebar")
        exe.parent.mkdir(parents=True)
        helper = bundle / ("invar-updater.exe" if windows else "Contents/Helpers/invar-updater")
        helper.parent.mkdir(parents=True, exist_ok=True)
        if windows:
            temporary_windows_build_env(stack, build, version)
        release = (pionc, "build", "--release", ".", "-o", exe)
        updater_cmd = (pionc, "build", "--release", str(UPDATER_CLI), "-o", helper)
        if ci and windows:
            run_sign_release_tests()
            windows_ci(pionc, env, release, updater_cmd)
        else:
            if ci:
                run_sign_release_tests()
                with ThreadPoolExecutor(max_workers=1) as pool:
                    native = pool.submit(native_tests, windows)
                    run_pion(pionc, "test", ".",
                             env=dict(env, MBUI_NO_SINGLE_INSTANCE="1"))
                    native.result()
            elif run_tests:
                run_sign_release_tests()
                run_pion(pionc, "test", ".",
                         env=dict(env, MBUI_NO_SINGLE_INSTANCE="1"))
            run_pion(*release, env=env)
            run_pion(*updater_cmd, env=env)
        verify_launcher(exe)
        verify_updater_helper(helper)
        if ccache:
            run(ccache, "--show-stats", env=env)
        if windows:
            verify_windows(exe, build, version)
            (bundle / ".invar-build-id").write_text(f"{build}\n", encoding="utf-8")
            licenses(home, bundle / "Licenses")
            archive_name = os.environ.get("KITEBAR_ARCHIVE_NAME", "Kitebar-Windows-x64.zip")
            archive_stem = archive_name[:-4] if archive_name.endswith(".zip") else archive_name
            archive_path = Path(shutil.make_archive(str(OUT / archive_stem), "zip", bundle))
            verify_windows_zip(archive_path, build)
        else:
            licenses(home, bundle / "Contents/Resources/Licenses")
            mac_env = dict(os.environ, KITEBAR_VERSION=version, KITEBAR_BUILD=str(build))
            run("bash", "scripts/package-mac.sh", env=mac_env)
        if ci:
            if windows:
                # Both smoke and the later hosted hotkey test use this extraction.
                check = OUT / "launcher-test"
                check.mkdir()
                shutil.unpack_archive(OUT / "Kitebar-Windows-x64.zip", check)
                verify_updater_helper(check / "invar-updater.exe")
                if (check / ".invar-build-id").read_text(encoding="utf-8").strip() != str(build):
                    raise SystemExit("Extracted .invar-build-id mismatch")
                app = check / "Kitebar.exe"
            else:
                check = Path(stack.enter_context(tempfile.TemporaryDirectory(dir=OUT))) / "unpacked"
                run("ditto", "-x", "-k", OUT / "Kitebar-macOS-arm64.zip", check)
                run("codesign", "--verify", "--deep", "--strict", check / "Kitebar.app")
                verify_updater_helper(check / "Kitebar.app/Contents/Helpers/invar-updater")
                app = check / "Kitebar.app/Contents/MacOS/Kitebar"
            smoke(app, windows)


if __name__ == "__main__":
    main()
