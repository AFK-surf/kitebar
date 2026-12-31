"""Build and package the native app with the same pinned compiler on both hosts."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import hashlib
import json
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
PIN = "abc8f487b9f48c2c586b84617dd50d26076ce5fc"
# Every Invar package comes from this revision through Pion's git cache (pion.toml, engine/ and shots/).
INVAR_PIN = "275ea31a735149037f69bb780db36c84df288e36"
INVAR_GIT = "https://github.com/AFK-surf/invar.git"
RELEASE = f"https://github.com/AFK-surf/pion/releases/download/ci-toolchains-{PIN[0]}"
# Pion's runtime builder and the helper it runs, from the same revision.
RUNTIME_SCRIPTS = {
    "build-runtime.sh": "fb03a83d88ebf8a3349bfd47236b287744b6ca86ed45c68eff013530c097ba32",
    "macos-version.sh": "011074b3f6f9aee3d4e359db556fe36a4cfb6fed89b777612280def7d72fcbea",
}
CCACHE = "ccache-4.14.4-windows-x86_64"
CCACHE_SHA256 = "e3084bd3660319dd27d561edb95e33a926b11ca1617985ea50ed8a2ec24fe80e"
ARCHIVES = {
    "darwin": ("darwin-arm64.tar.gz", "a356ce9a40d665dbe017c41750fbfd114ee65a706d689458483460e9e4c81e08"),
    "win32": ("windows-x86_64.zip", "42129d90031c04b5362014d07e16b7a7109cc2dd7352fcb5d2f9d368edc8d6b2"),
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


def mac_runtime(home, env):
    cache = env.get("PION_CACHE_DIR")
    target = env["MACOSX_DEPLOYMENT_TARGET"]
    sdk = subprocess.check_output(["xcrun", "--show-sdk-version"], env=env, text=True).strip() if cache else None
    names = ("libpionrt.a", "libpionrt_simd.a")
    lib = Path(cache).resolve() / f"mac-runtime-{PIN}-{target}-{sdk}" if cache else None
    if lib is None:
        lib = build_mac_runtime(home, env)
    elif not all((lib / name).is_file() for name in names):
        built = build_mac_runtime(home, env)
        lib.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=lib.parent) as tmp:
            stage = Path(tmp) / "lib"
            stage.mkdir()
            for name in names:
                shutil.copyfile(built / name, stage / name)
            try:
                stage.rename(lib)
            except OSError:
                # A concurrent build can win publication. Ignore incomplete caches.
                if not all((lib / name).is_file() for name in names):
                    lib = built
    else:
        print("Reusing macOS runtime", lib, flush=True)
    env.update(PION_RT_LIB=str(lib / names[0]), PION_RT_SIMD_LIB=str(lib / names[1]))


def build_mac_runtime(home, env):
    # The shipped archives target macOS 15.8. Use the matching sources and
    # upstream builder in a sibling scratch directory, leaving Pion intact.
    work = home.parent / "mac-runtime"
    (work / "scripts").mkdir(parents=True)
    for name, digest in RUNTIME_SCRIPTS.items():
        source = verified_file(f"pion-{PIN}-{name}",
                               f"https://raw.githubusercontent.com/AFK-surf/pion/{PIN}/scripts/{name}", digest)
        shutil.copyfile(source, work / "scripts" / name)
    script = work / "scripts/build-runtime.sh"
    (work / "runtime").symlink_to(home / "share/pion/runtime", target_is_directory=True)
    lib = work / "lib"
    # Pion's size gate needs check-example-size.sh from its source tree.
    run("sh", script, "--out-dir", lib, "--simd", "--no-size-gate", env=env)
    return lib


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


MANIFESTS = ("pion.toml", "engine/pion.toml", "shots/pion.toml")


def check_invar_pins():
    # No manifest may reach outside the checkout, and every Invar package is the one pinned revision.
    for name in MANIFESTS:
        text = (ROOT / name).read_text(encoding="utf-8")
        if re.search(r'path\s*=\s*"(\.\./)+invar', text):
            raise SystemExit(f"{name} depends on a sibling Invar directory")
        for line in text.splitlines():
            if INVAR_GIT in line and f'rev = "{INVAR_PIN}"' not in line:
                raise SystemExit(f"{name} pins Invar elsewhere than {INVAR_PIN}: {line.strip()}")


def fetch_invar(pionc, env, *packages):
    # Resolve the locked dependencies into Pion's git cache and return Invar's checkout there. It holds the packages
    # the manifests name and, as the host links native code, all of the commit's files that are no Pion source.
    checkouts = set()
    for package in packages:
        start = time.monotonic()
        print("+", pionc, "fetch", "--locked", package, flush=True)
        out = subprocess.run([pionc, "fetch", "--locked", package], env=env, check=True,
                             stdout=subprocess.PIPE, text=True).stdout
        print(f"Pion fetch {package} took {time.monotonic() - start:.2f}s", flush=True)
        report = json.loads(out)
        hosts = [Path(dep["dir"]) for dep in report.get("packages", []) if dep["name"] == "host"]
        if report.get("ok") is not True or len(hosts) != 1:
            raise SystemExit(f"pionc fetch --locked {package} did not report where Invar's host is")
        checkouts.add(hosts[0].parents[1])
    if len(checkouts) != 1:
        raise SystemExit(f"Expected one Invar checkout, got {sorted(map(str, checkouts))}")
    checkout = checkouts.pop()
    if checkout.name != INVAR_PIN:
        raise SystemExit(f"Invar was fetched at another revision than {INVAR_PIN}: {checkout}")
    for need in ("packages/host/pion.toml", "packages/updater_cli/pion.toml", "scripts/invar", "LICENSE"):
        if not (checkout / need).is_file():
            raise SystemExit(f"Pinned Invar checkout lacks {need}: {checkout}")
    print("Invar checkout", checkout, flush=True)
    return checkout


def fetch_webview2(git_bash, invar):
    # The host links WebView2's static loader from native/webview2/ inside the checkout, which
    # PION_CACHE_DIR keeps between runs; fetch the SDK only when its loader is missing.
    host = invar / "packages/host"
    version = re.search(r"native/webview2/([^/]+)/build/native/", (host / "pion.toml").read_text(encoding="utf-8"))
    if not version:
        raise SystemExit("Cannot find the WebView2 SDK version in Invar's host package")
    loader = host / "native/webview2" / version.group(1) / "build/native/x64/WebView2LoaderStatic.lib"
    if loader.is_file():
        print("WebView2 SDK", version.group(1), "kept", flush=True)
        return
    run(git_bash, (host / "tools/fetch-webview2.sh").as_posix())
    if not loader.is_file():
        raise SystemExit(f"WebView2 SDK fetch did not produce {loader}")


def invar_audit(invar, pionc, env, ci):
    start = time.monotonic()
    print("+", sys.executable, invar / "scripts/invar", "audit", "--json", ".", flush=True)
    result = subprocess.run([sys.executable, invar / "scripts/invar", "audit", "--json", "."],
                            env=dict(env, PIONC=str(pionc)), stdout=subprocess.PIPE, text=True)
    print(f"Invar audit took {time.monotonic() - start:.2f}s", flush=True)
    try:
        report = json.loads(result.stdout)
    except ValueError:
        print(result.stdout, flush=True)
        raise SystemExit(f"invar audit printed no JSON (exit {result.returncode})")
    for item in report.get("diagnostics", []):
        print(f"invar audit {item.get('severity')} {item.get('code')}: {item.get('file')}:{item.get('line')} "
              f"{item.get('message')}", flush=True)
    warnings = [d for d in report.get("diagnostics", []) if d.get("severity") == "warning"]
    # Invar checks for Node even in desktop-only repositories without JavaScript.
    skip_node = (not ci and not (ROOT / "web").exists() and len(warnings) == 1
                 and warnings[0].get("code") == "INVAR_E003_JS_SYNTAX"
                 and warnings[0].get("file") == "web/"
                 and warnings[0].get("message") == "node not found; skipped JS syntax check")
    if (result.returncode or report.get("ok") is not True or report.get("error_count") != 0
            or report.get("warning_count") != len(warnings) or (warnings and not skip_node)):
        raise SystemExit(f"invar audit failed: ok={report.get('ok')} error_count={report.get('error_count')} "
                         f"warning_count={report.get('warning_count')}")
    print(f"Invar audit passed: 0 errors, {len(warnings)} warnings", flush=True)


def ensure_nsis():
    import win_installer

    start = time.monotonic()
    try:
        win_installer.find_makensis()
    except SystemExit:
        run("choco", "install", "nsis", "--no-progress", "-y")
        win_installer.find_makensis()
    print(f"NSIS setup took {time.monotonic() - start:.2f}s", flush=True)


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
    env.pop("INVAR_NO_SINGLE_INSTANCE", None)
    return home, ccache, env, git_bash


def licenses(home, invar, destination):
    shutil.copytree("packaging/notices", destination)
    shutil.copy2("engine/LICENSE.unicode", destination)
    for name, src in [("invar", invar), ("pion", home)]:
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
                "-framework", "Cocoa", "-framework", "ApplicationServices", "-framework", "ImageIO", "-framework", "Vision",
                "-framework", "AVFoundation", "-framework", "CoreMedia",
                "-o", OUT / name)
        run(OUT / "mac_test")


def verify_windows_shots(shots):
    pages = ("01-suggestions", "03-link", "05-clips", "06-new-link", "10-keys", "11-actions",
             "15-favorites", "16-vsc", "17-clip-color", "18-clip-types", "19-action-filter", "20-links",
             "21-color-actions", "22-clip-link-og", "23-clip-link-og-generic", "24-quicklink-favicons",
             "25-liquid-glass")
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
                 env=dict(env, INVAR_NO_SINGLE_INSTANCE="1", KITEBAR_SHOTS=str(shots), PION_JOBS="2"))
        verify_windows_shots(shots)
        shots.rename(OUT / "windows-shots")


def desktop_ci(pool, native, invar, pionc, env, release, updater_cmd, windows):
    # Tests need assertions, which release mode strips. Split the cores between
    # independent test and release builds, favoring the longer test on odd cores.
    cores = os.cpu_count() or 2
    jobs = 2 if windows else max(1, cores // 2)
    build_env = dict(env, PION_JOBS=str(jobs))
    audit = pool.submit(invar_audit, invar, pionc, env, True)
    if windows:
        tests = pool.submit(windows_tests, pionc, env)
    else:
        tests = pool.submit(run_pion, pionc, "test", ".",
                            env=dict(env, INVAR_NO_SINGLE_INSTANCE="1", PION_JOBS=str(cores - jobs or 1)))
    run_pion(*release, env=build_env)
    run_pion(*updater_cmd, env=build_env)
    collect_tools({"Native tests": native, "Invar audit": audit, "Pion test": tests})


def verify_updater_helper(helper):
    result = subprocess.run([str(helper), "--version"], capture_output=True, text=True, check=False)
    if result.returncode != 0:
        raise SystemExit(f"kitebar-updater --version failed ({result.returncode}): {result.stderr}")
    print("Updater helper:", result.stdout.strip(), flush=True)


def write_archive(archive, bundle, *, keep_parent):
    root = bundle.parent if keep_parent else bundle
    with zipfile.ZipFile(archive, "w") as zf:
        for path in sorted(bundle.rglob("*")):
            if path.is_file():
                # ZipInfo defaults to the ZIP epoch, regardless of local time or mtime.
                entry = zipfile.ZipInfo(path.relative_to(root).as_posix())
                entry.create_system = 3
                entry.external_attr = (0o100755 if path.stat().st_mode & 0o111 else 0o100644) << 16
                zf.writestr(entry, path.read_bytes(), zipfile.ZIP_DEFLATED)


def verify_windows_zip(archive, expected_build):
    with zipfile.ZipFile(archive, "r") as zf:
        names = set(zf.namelist())
        required = {"Kitebar.exe", "invar-updater.exe", ".invar-build-id"}
        if ".updater-fixed-layout" in names:
            raise SystemExit(f"Portable archive {archive} contains a fixed-layout marker")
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
             if not line.startswith("INVAR_BUILD=") and not line.startswith("INVAR_APP_VERSION=")]
    lines.append(f"INVAR_APP_VERSION={version}")
    lines.append(f"INVAR_BUILD={build}")
    env_file.write_text("\n".join(lines) + "\n", encoding="utf-8")
    # Touch Kitebar.rc so resource compilation never reuses a stale .res cached for build=1.
    os.utime(rc_file, None)


def verify_updater_sign_roundtrip(helper, windows):
    # Check the transition signer and the unified verifier with a throwaway seed.
    kind, other = ("windows-x64", "macos-arm64") if windows else ("macos-arm64", "windows-x64")
    env = dict(os.environ, KITEBAR_TEST_SIGN_SEED=os.urandom(32).hex())

    def helper_run(*args):
        return subprocess.run([str(helper), *args], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              text=True, check=False)

    printed = helper_run("sign-manifest", "--seed-env", "KITEBAR_TEST_SIGN_SEED", "--print-pubkey")
    if printed.returncode != 0:
        raise SystemExit(f"sign-manifest --print-pubkey failed ({printed.returncode}): {printed.stderr}")
    pubkey = json.loads(printed.stdout)["public_key"]
    with tempfile.TemporaryDirectory(dir=OUT) as temp:
        def sign(name, expires):
            payload = Path(temp) / f"{name}-payload.json"
            sample_file = (
                "Kitebar-Setup-9.8.7-9008007-x64-win.exe"
                if windows
                else f"Kitebar-9.8.7-9008007-{kind}.zip"
            )
            payload.write_text(json.dumps({
                "kind": kind, "version": "9.8.7", "build": 9008007, "file": sample_file,
                "sha256": "ab" * 32, "size": 4096, "expires": expires,
                "notes_url": "https://github.com/AFK-surf/kitebar/releases/tag/v9.8.7"}), encoding="utf-8")
            feed = Path(temp) / f"{name}.json"
            signed = helper_run("sign-manifest", "--in", payload, "--seed-env", "KITEBAR_TEST_SIGN_SEED", "--out", feed)
            if signed.returncode != 0:
                raise SystemExit(f"sign-manifest failed ({signed.returncode}): {signed.stderr}")
            return feed

        def verify(feed, kind_):
            return helper_run("verify-manifest", "--manifest", feed, "--kind", kind_, "--keys", pubkey,
                              "--current-build", "0", "--current-version", "0.0.0").returncode == 0

        feed = sign("fresh", int(time.time()) + 3600)
        if not verify(feed, kind):
            raise SystemExit("verify-manifest refused a feed sign-manifest just signed")
        data = json.loads(feed.read_text(encoding="utf-8"))
        if "versionCode" in data or data.get("build") != 9008007:
            raise SystemExit(f"Unexpected sign-manifest feed shape: {sorted(data)}")
        tampered = Path(temp) / "tampered.json"
        tampered.write_text(json.dumps(dict(data, size=4097)), encoding="utf-8")
        if verify(tampered, kind):
            raise SystemExit("verify-manifest took a tampered feed")
        if verify(feed, other):
            raise SystemExit("verify-manifest took a feed for the other platform")
    print("Updater signing round trip: signed feed verified; tampered and wrong kind refused", flush=True)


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
    if b"INVAR_APP_ID=surf.afk.kitebar" not in data or "INVAR_ENV".encode("utf-16le") not in data:
        raise SystemExit("Missing application identity resource")
    expected_marker = f"INVAR_BUILD={expected_build}".encode("utf-8")
    if expected_marker not in data:
        raise SystemExit(f"Missing embedded {expected_marker.decode('utf-8')} in {exe}")
    expected_ver_marker = f"INVAR_APP_VERSION={expected_version}".encode("utf-8")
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
    parser.add_argument("--test", action="store_true",
                        help="run the Invar audit, Pion tests and updater signing round trip before packaging")
    parser.add_argument("--release-windows", action="store_true",
                        help="use hosted VS+ccache setup on Windows without running shots/smoke")
    parser.add_argument("--stage-win-only", action="store_true",
                        help="stage out/windows/ (with Uninstall-Kitebar.exe) without building Setup.exe")
    parser.add_argument("--release-tools", type=Path, metavar="PION_NATIVE",
                        help="build only the publisher and manifest helper (macOS)")
    parser.add_argument("--version", default=os.environ.get("KITEBAR_VERSION", "0.1.0"),
                        help="marketing semver string (default: KITEBAR_VERSION or 0.1.0)")
    parser.add_argument("--build", type=int, default=int(os.environ.get("KITEBAR_BUILD", "1")),
                        help="positive monotonic build number (default: KITEBAR_BUILD or 1)")
    parsed = parser.parse_args()
    ci = parsed.ci
    run_tests = parsed.test
    release_windows = parsed.release_windows
    stage_win_only = parsed.stage_win_only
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
    if (ci or os.getenv("PION_REV")) and os.environ.get("PION_REV") != PIN:
        raise SystemExit("The CI cache revision must match the pinned Pion compiler")
    if (ci or os.getenv("INVAR_REV")) and os.environ.get("INVAR_REV") != INVAR_PIN:
        raise SystemExit("The CI cache revision must match the pinned Invar revision")
    release_tools = parsed.release_tools.resolve() if parsed.release_tools else None
    if release_tools and windows:
        parser.error("--release-tools requires macOS")
    os.chdir(ROOT)
    check_invar_pins()
    OUT.mkdir(exist_ok=True)
    with ExitStack() as stack:
        folder = fresh_dir(stack, OUT / f"pion-{PIN}")
        git_bash = None
        if (ci or release_windows) and windows:
            work = fresh_dir(stack, Path(os.environ["RUNNER_TEMP"]) / f"kitebar-{CCACHE}")
            home, ccache, env, git_bash = prepare_windows_ci(folder, work)
        else:
            home = compiler(folder, sys.platform)
            reset_pion_env()
            if windows:
                llvm, git_bash = windows_tools()
                if not os.environ.get("INCLUDE"):
                    raise SystemExit("Use the VS 2022 x64 developer prompt with LLVM installed.")
                os.environ["PATH"] = str(llvm) + os.pathsep + os.environ["PATH"]
                os.environ["CPATH"] = str(home / "share/pion/runtime")
            else:
                os.environ["MACOSX_DEPLOYMENT_TARGET"] = "15.0"
            ccache, env = None, dict(os.environ)
        pionc = home / ("bin/pionc.exe" if windows else "bin/pionc")
        if ci:
            pool = stack.enter_context(ThreadPoolExecutor(max_workers=4 if windows else 3))
            native = pool.submit(native_tests, windows)
            # Only packaging needs NSIS: install it while the app is fetched and built.
            nsis = pool.submit(ensure_nsis) if windows else None
            # Fetch needs only the compiler. Pass a snapshot before setting runtime paths.
            deps = pool.submit(fetch_invar, pionc, dict(env), ".", *(["shots"] if windows else []))
            if not windows:
                mac_runtime(home, env)
            invar = deps.result()
        else:
            if not windows:
                mac_runtime(home, env)
            invar = fetch_invar(pionc, env, ".")
        if release_tools:
            helper = OUT / "kitebar-update-sign"
            run_pion(pionc, "build", "--release", invar / "packages/updater_cli",
                     "-o", helper, env=env)
            run_pion(pionc, "build", "--release", release_tools / "packages/pion_release",
                     "-o", OUT / "pion-release", env=env)
            verify_updater_sign_roundtrip(helper, windows)
            return
        if windows:
            fetch_webview2(git_bash, invar)
        if run_tests and not ci:
            invar_audit(invar, pionc, env, False)
        bundle = OUT / ("windows" if windows else "Kitebar.app")
        if bundle.exists():
            shutil.rmtree(bundle)
        exe = bundle / ("Kitebar.exe" if windows else "Contents/MacOS/Kitebar")
        exe.parent.mkdir(parents=True)
        # Use product-specific helper name on Windows so shared directories never collide with other apps.
        helper = bundle / ("kitebar-updater.exe" if windows else "Contents/Helpers/kitebar-updater")
        helper.parent.mkdir(parents=True, exist_ok=True)
        if windows:
            temporary_windows_build_env(stack, build, version)
        release = (pionc, "build", "--release", ".", "-o", exe)
        updater_cmd = (pionc, "build", "--release", str(invar / "packages/updater_cli"), "-o", helper)
        if ci:
            desktop_ci(pool, native, invar, pionc, env, release, updater_cmd, windows)
            if nsis is not None:
                nsis.result()
        else:
            if run_tests:
                run_pion(pionc, "test", ".", env=dict(env, INVAR_NO_SINGLE_INSTANCE="1"))
            run_pion(*release, env=env)
            run_pion(*updater_cmd, env=env)
        verify_launcher(exe)
        verify_updater_helper(helper)
        if ci or run_tests:
            verify_updater_sign_roundtrip(helper, windows)
        if ccache:
            run(ccache, "--show-stats", env=env)
        if windows:
            import win_installer

            verify_windows(exe, build, version)
            (bundle / ".invar-build-id").write_text(f"{build}\n", encoding="utf-8")
            licenses(home, invar, bundle / "Licenses" / "Kitebar")
            icon = ROOT / "packaging" / "windows" / "Kitebar.ico"
            if stage_win_only:
                win_installer.generate_uninstaller(bundle, version, icon=icon)
                win_installer.verify_stage_dir(bundle, require_uninstaller=True)
                return
            makensis = None
            try:
                makensis = win_installer.find_makensis()
            except SystemExit:
                if ci:
                    raise
                print("WARNING: makensis not found; skipping NSIS Setup.exe packaging.", flush=True)
            if makensis is not None:
                win_installer.generate_uninstaller(bundle, version, makensis=makensis, icon=icon)
                default_name = win_installer.ci_installer_name() if ci else win_installer.release_installer_name(version, build)
                installer_name = os.environ.get("KITEBAR_ARCHIVE_NAME", default_name)
                if not installer_name.endswith(".exe"):
                    installer_name = default_name
                installer_path = OUT / installer_name
                win_installer.build_setup_exe(bundle, installer_path, version, build=build, makensis=makensis, icon=icon)
        else:
            licenses(home, invar, bundle / "Contents/Resources/Licenses")
            mac_env = dict(os.environ, KITEBAR_VERSION=version, KITEBAR_BUILD=str(build))
            run("bash", "scripts/package-mac.sh", env=mac_env)
            archive_name = os.environ.get("KITEBAR_ARCHIVE_NAME", "Kitebar-macOS-arm64.zip")
            write_archive(OUT / archive_name, bundle, keep_parent=True)
        if ci:
            if windows:
                import win_installer

                installer_path = OUT / win_installer.ci_installer_name()
                # E2E silent install (quoted /D=<dir with spaces>), smoke, upgrade, and safe uninstall.
                win_installer.verify_installer_e2e(
                    installer_path,
                    build,
                    expected_version=version,
                    stage_dir=bundle,
                    keep_installed_dir=OUT / "launcher-test",
                    smoke_fn=lambda installed_exe: smoke(installed_exe, True),
                )
            else:
                check = Path(stack.enter_context(tempfile.TemporaryDirectory(dir=OUT))) / "unpacked"
                run("ditto", "-x", "-k", OUT / "Kitebar-macOS-arm64.zip", check)
                run("codesign", "--verify", "--deep", "--strict", check / "Kitebar.app")
                verify_updater_helper(check / "Kitebar.app/Contents/Helpers/kitebar-updater")
                app = check / "Kitebar.app/Contents/MacOS/Kitebar"
                smoke(app, windows)


if __name__ == "__main__":
    main()
