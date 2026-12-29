"""Build and verify the single-file Windows NSIS installer (Setup.exe) for Kitebar."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request
import zipfile

DEFAULT_INSTALL_SUBDIR = r"Programs\Kitebar"
APP_DISPLAY_NAME = "Kitebar"
APP_PUBLISHER = "AFK.surf"
APP_ID = "surf.afk.kitebar"
UNINSTALL_REG_KEY = r"Software\Microsoft\Windows\CurrentVersion\Uninstall\Kitebar"
RUN_REG_KEY = r"Software\Microsoft\Windows\CurrentVersion\Run"
SHORTCUT_NAME = "Kitebar.lnk"
UPDATER_NAME = "kitebar-updater.exe"
LEGACY_UPDATER_NAME = "invar-updater.exe"
UNINSTALLER_NAME = "Uninstall-Kitebar.exe"
MANIFEST_NAME = ".kitebar-manifest.ini"
LICENSE_SUBDIR = r"Licenses\Kitebar"
MANAGED_CORE_FILES = ("Kitebar.exe", UPDATER_NAME, ".invar-build-id")
MANAGED_TOP_FILES = ("Kitebar.exe", UPDATER_NAME, ".invar-build-id", UNINSTALLER_NAME)
REQUIRED_STAGE_FILES = ("Kitebar.exe", UPDATER_NAME, ".invar-build-id")
SETUP_WAIT_TIMEOUT_S = 40
WAIT_PID_TIMEOUT_MS = 30000
WAIT_TERMINATE_TIMEOUT_MS = 10000
RESIDUAL_HELPER_DELAY_S = 5
POLL_INTERVAL_MS = 500
MAX_RAW_CMDLINE_LEN = 900

DEFAULT_ICON = Path(__file__).resolve().parents[1] / "packaging" / "windows" / "Kitebar.ico"

# Exact deduplicated SHA-256 hashes of official invar-updater.exe shipped in AFK-surf/kitebar v0.1.0 - v0.1.15.
LEGACY_KITEBAR_UPDATER_SHA256S: tuple[str, ...] = (
    "cf9a8d455e50b8ddd2fe608b2060f0678d2054c0691ff923bb0b25c2cc95c556",  # v0.1.0
    "a93534b0f380d3c7a73fa9d2c7ffc2079c83926424caf6619a68db29577f2549",  # v0.1.1
    "69752407d3129882e3efe8dd7d185d02d6412bdaa5e0f4b16f0c0cf37d0dd739",  # v0.1.2
    "85d684806f330d4fa875d53b136668d62e1d76774afc16d9b478ba681eed3a77",  # v0.1.3
    "638eac77e39a7f5e6cee574ec7fcf892e79463ebeea330dbb7902dc27dac4d7c",  # v0.1.4
    "e226ffbed157467482e3e5f8694e3135e5d204f3e3efec1e6b3271be85373fa0",  # v0.1.5-v0.1.10
    "9dade56f891673303dcd6597ced86c291d5dc1eeff823ca3fb9f9a6fa4b288e3",  # v0.1.11-v0.1.13
    "c4160b3980b7ad2ec45b75fe7eae78438a7423043f9936e7324bfc7cc56ed68b",  # v0.1.14-v0.1.15
)

LEGACY_V012_URL = "https://github.com/AFK-surf/kitebar/releases/download/v0.1.2/Kitebar-0.1.2-1002-x64-win.zip"
LEGACY_V012_ZIP_SHA256 = "c631a270c3ba1eb1b5ee53e16aff1a52b775de7121ebd5c6b1db2215fc06af78"
LEGACY_V012_EXE_SHA256 = "bb9ebd9232e2c7bba3785f85b67e06ce953e135c63a31ec6e84b224277d9af38"
LEGACY_V012_UPDATER_SHA256 = "69752407d3129882e3efe8dd7d185d02d6412bdaa5e0f4b16f0c0cf37d0dd739"

UNINSTALL_REG_STR_VALUES = (
    "DisplayName",
    "DisplayIcon",
    "DisplayVersion",
    "Publisher",
    "InstallLocation",
    "UninstallString",
)
UNINSTALL_REG_DWORD_VALUES = (
    "NoModify",
    "NoRepair",
)


def release_installer_name(version: str, build: int) -> str:
    # End with -<build>-x64-win.exe so Invar's update_build_from_filename() extracts the build number.
    return f"Kitebar-Setup-{version}-{build}-x64-win.exe"


def ci_installer_name() -> str:
    return "Kitebar-Setup-Windows-x64.exe"


def vi_product_version(version: str) -> str:
    match = re.fullmatch(r"(\d+)\.(\d+)\.(\d+)", version.strip())
    if not match:
        return "0.0.0.0"
    parts = [min(65535, int(part)) for part in match.groups()]
    return f"{parts[0]}.{parts[1]}.{parts[2]}.0"


def nsis_escape(value: str | Path) -> str:
    text = str(value)
    return text.replace("$", "$$").replace('"', '$\\"')


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(65536), b""):
            digest.update(chunk)
    return digest.hexdigest()


def directory_mutex_name(install_dir: str) -> str:
    normalized = install_dir.rstrip("\\/").lower() if len(install_dir) > 3 else install_dir.lower()
    digest = hashlib.sha256(normalized.encode("utf-16-le")).hexdigest()[:16]
    return f"Local\\KitebarInstall_{digest}"


def collect_license_entries(stage_dir: Path) -> tuple[list[str], list[str]]:
    """Return sorted relative Windows file paths and bottom-up relative dirs under stage_dir/Licenses/Kitebar."""
    licenses_root = stage_dir / "Licenses" / "Kitebar"
    if not licenses_root.is_dir():
        return [], []
    files: list[str] = []
    dirs: list[str] = []
    for path in sorted(licenses_root.rglob("*")):
        rel = path.relative_to(licenses_root).as_posix().replace("/", "\\")
        if path.is_file():
            files.append(rel)
        elif path.is_dir():
            dirs.append(rel)
    dirs.sort(key=lambda p: (p.count("\\"), len(p), p), reverse=True)
    return files, dirs


def collect_managed_entries(stage_dir: Path) -> tuple[list[tuple[str, str]], list[str]]:
    """Return ([(rel_win_path, sha256_hex), ...], bottom_up_subdirs) for all managed payload files."""
    files: list[tuple[str, str]] = []
    for name in MANAGED_TOP_FILES:
        path = stage_dir / name
        if path.is_file():
            files.append((name, sha256_file(path)))
    lic_files, lic_dirs = collect_license_entries(stage_dir)
    for rel in lic_files:
        full_rel = f"{LICENSE_SUBDIR}\\{rel}"
        disk_path = stage_dir / "Licenses" / "Kitebar" / Path(*rel.split("\\"))
        files.append((full_rel, sha256_file(disk_path)))
    dirs: list[str] = [f"{LICENSE_SUBDIR}\\{d}" for d in lic_dirs]
    dirs.append(LICENSE_SUBDIR)
    dirs.append("Licenses")
    return files, dirs


def find_makensis(explicit: str | Path | None = None) -> Path:
    candidates: list[Path] = []
    if explicit:
        candidates.append(Path(explicit))
    env_override = os.environ.get("MAKENSIS", "").strip()
    if env_override:
        candidates.append(Path(env_override))
    on_path = shutil.which("makensis")
    if on_path:
        candidates.append(Path(on_path))
    if sys.platform == "win32":
        for root_env in ("ProgramFiles(x86)", "ProgramFiles"):
            root = os.environ.get(root_env, "")
            if root:
                candidates.append(Path(root) / "NSIS" / "makensis.exe")
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    raise SystemExit(
        "makensis not found. Install NSIS 3.x (e.g. choco install nsis) or set MAKENSIS."
    )


def _nsis_abi_vars(*, include_setup_only: bool = True) -> str:
    """Dedicated named variables for helper ABI (zero cross-call register pollution)."""
    extra = ""
    if include_setup_only:
        extra = "Var ArgNeedle\nVar RetBuild\n"
    return f"""
Var ArgPath
Var ArgName
Var ArgExpected
Var ArgFlag
Var ArgHandle
Var ArgText
Var RetStatus
Var RetHash
Var RetCount
Var RetPath
Var RetMatch
Var RetErr
Var MutexHandle
{extra}"""


def _nsis_common_helpers(prefix: str = "", *, include_is_dir: bool = False) -> str:
    """Emit shared pure-NSIS Win32 helpers with strict Push/Pop ABI and single done label."""
    is_dir_fn = ""
    if include_is_dir:
        is_dir_fn = f"""
Function {prefix}CheckIsDirectory
  ; Input: $ArgPath = path
  ; Output: $RetMatch = "1" if directory, "0" otherwise
  Push $0
  Push $1
  Push $2
  StrCpy $RetMatch "0"
  StrCpy $0 $ArgPath
  System::Call 'kernel32::GetFileAttributesW(t r0) i .r1'
  ${{If}} $1 != -1
    IntOp $2 $1 & 0x10
    ${{If}} $2 != 0
      StrCpy $RetMatch "1"
    ${{EndIf}}
  ${{EndIf}}
  Pop $2
  Pop $1
  Pop $0
FunctionEnd
"""
    return f"""
Function {prefix}TrimTrailingSlash
  ; Input: $ArgPath = path
  ; Output: $RetPath = path with trailing separators removed unless drive root (e.g. "C:\\")
  Push $R0
  Push $R2
  Push $R9
  StrCpy $R0 $ArgPath
  ${{Do}}
    StrLen $R2 $R0
    ${{If}} $R2 <= 3
      ${{ExitDo}}
    ${{EndIf}}
    StrCpy $R9 $R0 1 -1
    ${{If}} $R9 == "\\"
    ${{OrIf}} $R9 == "/"
      IntOp $R2 $R2 - 1
      StrCpy $R0 $R0 $R2
    ${{Else}}
      ${{ExitDo}}
    ${{EndIf}}
  ${{Loop}}
  StrCpy $RetPath $R0
  Pop $R9
  Pop $R2
  Pop $R0
FunctionEnd

Function {prefix}NormalizeLongPath
  ; Input: $ArgPath = path
  ; Output: $RetPath = path converted via GetLongPathNameW; expands longest existing ancestor when tail is absent.
  Push $7
  Push $R0
  Push $R2
  Push $R3
  Push $R4
  Push $R5
  Push $R6
  Push $R8
  Push $R9
  Call {prefix}TrimTrailingSlash
  StrCpy $R0 $RetPath
  System::Alloc 2048
  Pop $R5
  ${{If}} $R5 == 0
    StrCpy $RetPath $R0
    Goto {prefix}NormalizeLongPath_done
  ${{EndIf}}
  System::Call 'kernel32::GetLongPathNameW(t R0, p R5, i 1024) i .r7'
  ${{If}} $7 > 0
  ${{AndIf}} $7 < 1024
    System::Call '*$R5(&t1023 .R0)'
    System::Free $R5
    StrCpy $ArgPath $R0
    Call {prefix}TrimTrailingSlash
    Goto {prefix}NormalizeLongPath_done
  ${{EndIf}}
  ; Walk backward to longest existing ancestor directory.
  StrCpy $R3 $R0
  StrCpy $R4 ""
  ${{Do}}
    StrLen $R2 $R3
    ${{If}} $R2 <= 3
      ${{ExitDo}}
    ${{EndIf}}
    StrCpy $R6 -1
    StrCpy $R8 0
    ${{DoWhile}} $R8 < $R2
      StrCpy $R9 $R3 1 $R8
      ${{If}} $R9 == "\\"
        StrCpy $R6 $R8
      ${{EndIf}}
      IntOp $R8 $R8 + 1
    ${{Loop}}
    ${{If}} $R6 <= 0
      ${{ExitDo}}
    ${{EndIf}}
    IntOp $R8 $R6 + 1
    StrCpy $R9 $R3 "" $R8
    ${{If}} $R4 == ""
      StrCpy $R4 $R9
    ${{Else}}
      StrCpy $R4 "$R9\\$R4"
    ${{EndIf}}
    ${{If}} $R6 == 2
      StrCpy $R3 $R3 3 0
    ${{Else}}
      StrCpy $R3 $R3 $R6 0
    ${{EndIf}}
    System::Call 'kernel32::GetLongPathNameW(t R3, p R5, i 1024) i .r7'
    ${{If}} $7 > 0
    ${{AndIf}} $7 < 1024
      System::Call '*$R5(&t1023 .R3)'
      StrCpy $ArgPath $R3
      Call {prefix}TrimTrailingSlash
      StrCpy $R0 $RetPath
      ${{If}} $R4 != ""
        StrLen $R2 $R0
        ${{If}} $R2 == 3
          StrCpy $R0 "$R0$R4"
        ${{Else}}
          StrCpy $R0 "$R0\\$R4"
        ${{EndIf}}
      ${{EndIf}}
      ${{ExitDo}}
    ${{EndIf}}
  ${{Loop}}
  System::Free $R5
  StrCpy $ArgPath $R0
  Call {prefix}TrimTrailingSlash
{prefix}NormalizeLongPath_done:
  Pop $R9
  Pop $R8
  Pop $R6
  Pop $R5
  Pop $R4
  Pop $R3
  Pop $R2
  Pop $R0
  Pop $7
FunctionEnd

Function {prefix}EnsureUtf16File
  ; Input: $ArgPath = file path to create with UTF-16LE BOM (CREATE_NEW)
  ; Output: $RetStatus = "OK" (created with BOM), "EXISTS", or "ERR"
  Push $0
  Push $1
  Push $2
  Push $3
  Push $R5
  Push $R8
  StrCpy $RetStatus "ERR"
  StrCpy $0 $ArgPath
  ; GENERIC_WRITE=0x40000000, share=0, CREATE_NEW=1, FILE_ATTRIBUTE_NORMAL=0x80
  System::Call 'kernel32::CreateFileW(t r0, i 0x40000000, i 0, p 0, i 1, i 0x80, p 0) p .r1 ?e'
  Pop $2
  ${{If}} $1 == -1
    ; ERROR_FILE_EXISTS = 80, ERROR_ALREADY_EXISTS = 183
    ${{If}} $2 == 80
    ${{OrIf}} $2 == 183
      StrCpy $RetStatus "EXISTS"
    ${{Else}}
      StrCpy $RetStatus "ERR"
    ${{EndIf}}
    Goto {prefix}EnsureUtf16File_done
  ${{EndIf}}
  System::Alloc 4
  Pop $R5
  System::Alloc 4
  Pop $R8
  ${{If}} $R5 != 0
  ${{AndIf}} $R8 != 0
    ; UTF-16LE BOM bytes: 0xFF 0xFE
    System::Call '*$R5(i 65279)'
    System::Call '*$R8(i 0)'
    System::Call 'kernel32::WriteFile(p r1, p R5, i 2, p R8, p 0) i .r2'
    System::Call '*$R8(i .r3)'
    ${{If}} $2 != 0
    ${{AndIf}} $3 == 2
      StrCpy $RetStatus "OK"
    ${{EndIf}}
  ${{EndIf}}
  ${{If}} $R5 != 0
    System::Free $R5
  ${{EndIf}}
  ${{If}} $R8 != 0
    System::Free $R8
  ${{EndIf}}
  System::Call 'kernel32::CloseHandle(p r1)'
  ${{If}} $RetStatus != "OK"
    System::Call 'kernel32::DeleteFileW(t r0)'
  ${{EndIf}}
{prefix}EnsureUtf16File_done:
  Pop $R8
  Pop $R5
  Pop $3
  Pop $2
  Pop $1
  Pop $0
FunctionEnd

Function {prefix}StringSha256
  ; Input: $ArgText = string (hashed as UTF-16LE bytes without trailing NUL)
  ; Output: $RetHash = 64-char lowercase hex SHA-256, or "" on failure; $RetErr = short diagnostic
  Push $0
  Push $1
  Push $2
  Push $8
  Push $R0
  Push $R5
  Push $R6
  Push $R7
  Push $R8
  StrCpy $RetHash ""
  StrCpy $RetErr ""
  StrCpy $R0 $ArgText
  System::Alloc 4
  Pop $R8
  System::Call '*$R8(i 0)'
  System::Call 'advapi32::CryptAcquireContextW(p R8, p 0, p 0, i 24, i 0xF0000000) i .r0 ?e'
  Pop $8
  System::Call '*$R8(p .r1)'
  System::Free $R8
  ${{If}} $0 == 0
  ${{OrIf}} $1 == 0
    StrCpy $RetErr "CryptAcquireContextW err=$8 hProv=$1"
    Goto {prefix}StringSha256_done
  ${{EndIf}}
  System::Alloc 4
  Pop $R8
  System::Call '*$R8(i 0)'
  ; CALG_SHA_256 = 0x800C = 32780
  System::Call 'advapi32::CryptCreateHash(p r1, i 32780, p 0, i 0, p R8) i .r0 ?e'
  Pop $8
  System::Call '*$R8(p .r2)'
  System::Free $R8
  ${{If}} $0 == 0
  ${{OrIf}} $2 == 0
    StrCpy $RetErr "CryptCreateHash err=$8 hProv=$1"
    System::Call 'advapi32::CryptReleaseContext(p r1, i 0)'
    Goto {prefix}StringSha256_done
  ${{EndIf}}
  StrLen $R6 $R0
  IntOp $R6 $R6 * 2
  IntOp $R7 $R6 + 2
  System::Alloc $R7
  Pop $R5
  ${{If}} $R5 == 0
    StrCpy $RetErr "Alloc input failed"
  ${{Else}}
    System::Call 'kernel32::lstrcpyW(p R5, t R0)'
    System::Call 'advapi32::CryptHashData(p r2, p R5, i R6, i 0) i .r0 ?e'
    Pop $8
    System::Free $R5
    ${{If}} $0 == 0
      StrCpy $RetErr "CryptHashData err=$8"
    ${{Else}}
      System::Alloc 32
      Pop $R5
      ${{If}} $R5 == 0
        StrCpy $RetErr "Alloc digest failed"
      ${{Else}}
        System::Alloc 4
        Pop $R8
        System::Call '*$R8(i 32)'
        System::Call 'advapi32::CryptGetHashParam(p r2, i 2, p R5, p R8, i 0) i .r0 ?e'
        Pop $8
        System::Free $R8
        ${{If}} $0 == 0
          StrCpy $RetErr "CryptGetHashParam err=$8"
        ${{Else}}
          System::Alloc 256
          Pop $R7
          ${{If}} $R7 == 0
            StrCpy $RetErr "Alloc hex failed"
          ${{Else}}
            ; CRYPT_STRING_HEXRAW | CRYPT_STRING_NOCRLF = 0x4000000C = 1073741836
            System::Alloc 4
            Pop $R8
            System::Call '*$R8(i 128)'
            System::Call 'crypt32::CryptBinaryToStringW(p R5, i 32, i 1073741836, p R7, p R8) i .r0 ?e'
            Pop $8
            System::Free $R8
            ${{If}} $0 == 0
              StrCpy $RetErr "CryptBinaryToStringW err=$8"
            ${{Else}}
              System::Call '*$R7(&t128 .r0)'
              StrCpy $RetHash $0
            ${{EndIf}}
            System::Free $R7
          ${{EndIf}}
        ${{EndIf}}
        System::Free $R5
      ${{EndIf}}
    ${{EndIf}}
  ${{EndIf}}
  System::Call 'advapi32::CryptDestroyHash(p r2)'
  System::Call 'advapi32::CryptReleaseContext(p r1, i 0)'
{prefix}StringSha256_done:
  Pop $R8
  Pop $R7
  Pop $R6
  Pop $R5
  Pop $R0
  Pop $8
  Pop $2
  Pop $1
  Pop $0
FunctionEnd

Function {prefix}FileSha256
  ; Input: $ArgPath = file path
  ; Output: $RetStatus = "OK" / "MISSING" / "ERR", $RetHash = 64-char lowercase hex SHA-256 (or "")
  Push $0
  Push $1
  Push $2
  Push $3
  Push $4
  Push $8
  Push $R5
  Push $R6
  Push $R7
  Push $R8
  StrCpy $RetStatus "ERR"
  StrCpy $RetHash ""
  StrCpy $0 $ArgPath
  ; GENERIC_READ=0x80000000, share=READ|WRITE|DELETE=7, OPEN_EXISTING=3
  System::Call 'kernel32::CreateFileW(t r0, i 0x80000000, i 7, p 0, i 3, i 0, p 0) p .r3 ?e'
  Pop $8
  ${{If}} $3 == -1
    ; ERROR_FILE_NOT_FOUND = 2, ERROR_PATH_NOT_FOUND = 3
    ${{If}} $8 == 2
    ${{OrIf}} $8 == 3
      StrCpy $RetStatus "MISSING"
    ${{Else}}
      StrCpy $RetStatus "ERR"
    ${{EndIf}}
    Goto {prefix}FileSha256_done
  ${{EndIf}}
  System::Alloc 4
  Pop $R8
  System::Call '*$R8(i 0)'
  System::Call 'advapi32::CryptAcquireContextW(p R8, p 0, p 0, i 24, i 0xF0000000) i .r0'
  System::Call '*$R8(p .r1)'
  System::Free $R8
  ${{If}} $0 == 0
  ${{OrIf}} $1 == 0
    System::Call 'kernel32::CloseHandle(p r3)'
    Goto {prefix}FileSha256_done
  ${{EndIf}}
  System::Alloc 4
  Pop $R8
  System::Call '*$R8(i 0)'
  ; CALG_SHA_256 = 0x800C = 32780
  System::Call 'advapi32::CryptCreateHash(p r1, i 32780, p 0, i 0, p R8) i .r0'
  System::Call '*$R8(p .r2)'
  System::Free $R8
  ${{If}} $0 == 0
  ${{OrIf}} $2 == 0
    System::Call 'advapi32::CryptReleaseContext(p r1, i 0)'
    System::Call 'kernel32::CloseHandle(p r3)'
    Goto {prefix}FileSha256_done
  ${{EndIf}}
  System::Alloc 65536
  Pop $R5
  System::Alloc 4
  Pop $R8
  StrCpy $R6 "1"
  ${{If}} $R5 == 0
  ${{OrIf}} $R8 == 0
    StrCpy $R6 "0"
  ${{Else}}
    ${{Do}}
      System::Call '*$R8(i 0)'
      System::Call 'kernel32::ReadFile(p r3, p R5, i 65536, p R8, p 0) i .r0'
      System::Call '*$R8(i .r4)'
      ${{If}} $0 == 0
        StrCpy $R6 "0"
        ${{ExitDo}}
      ${{EndIf}}
      ${{If}} $4 == 0
        ${{ExitDo}}
      ${{EndIf}}
      System::Call 'advapi32::CryptHashData(p r2, p R5, i r4, i 0) i .r0'
      ${{If}} $0 == 0
        StrCpy $R6 "0"
        ${{ExitDo}}
      ${{EndIf}}
    ${{Loop}}
  ${{EndIf}}
  ${{If}} $R5 != 0
    System::Free $R5
  ${{EndIf}}
  ${{If}} $R8 != 0
    System::Free $R8
  ${{EndIf}}
  System::Call 'kernel32::CloseHandle(p r3)'
  ${{If}} $R6 == "1"
    System::Alloc 32
    Pop $R5
    ${{If}} $R5 != 0
      System::Alloc 4
      Pop $R8
      System::Call '*$R8(i 32)'
      System::Call 'advapi32::CryptGetHashParam(p r2, i 2, p R5, p R8, i 0) i .r0'
      System::Free $R8
      ${{If}} $0 != 0
        System::Alloc 256
        Pop $R7
        ${{If}} $R7 != 0
          System::Alloc 4
          Pop $R8
          System::Call '*$R8(i 128)'
          ; CRYPT_STRING_HEXRAW | CRYPT_STRING_NOCRLF = 0x4000000C = 1073741836
          System::Call 'crypt32::CryptBinaryToStringW(p R5, i 32, i 1073741836, p R7, p R8) i .r0'
          System::Free $R8
          ${{If}} $0 != 0
            System::Call '*$R7(&t128 .r0)'
            StrCpy $RetHash $0
            StrCpy $RetStatus "OK"
          ${{EndIf}}
          System::Free $R7
        ${{EndIf}}
      ${{EndIf}}
      System::Free $R5
    ${{EndIf}}
  ${{EndIf}}
  System::Call 'advapi32::CryptDestroyHash(p r2)'
  System::Call 'advapi32::CryptReleaseContext(p r1, i 0)'
{prefix}FileSha256_done:
  Pop $R8
  Pop $R7
  Pop $R6
  Pop $R5
  Pop $8
  Pop $4
  Pop $3
  Pop $2
  Pop $1
  Pop $0
FunctionEnd

Function {prefix}WriteDiagErr
  ; Input: $ArgText = short failure reason string (no secrets)
  Push $0
  FileOpen $0 "$TEMP\\kitebar-nsis-err.txt" w
  ${{If}} $0 != ""
    FileWrite $0 "$ArgText$\\r$\\n"
    FileClose $0
  ${{EndIf}}
  Pop $0
FunctionEnd

Function {prefix}AcquireDirMutex
  ; Input: $ArgPath = normalized $INSTDIR
  ; Output: $MutexHandle set, or aborts with exit code 6 if another op holds this dir mutex.
  Push $1
  Push $2
  Push $3
  Push $R0
  Push $R2
  Push $R5
  StrCpy $MutexHandle 0
  System::Alloc 2048
  Pop $R5
  ${{If}} $R5 == 0
    StrCpy $ArgText "AcquireDirMutex: Alloc failed"
    Call {prefix}WriteDiagErr
    SetErrorLevel 6
    Abort "Failed to allocate mutex buffer."
  ${{EndIf}}
  StrCpy $R0 $ArgPath
  System::Call 'kernel32::lstrcpyW(p R5, t R0)'
  System::Call 'user32::CharLowerW(p R5)'
  System::Call '*$R5(&t1023 .R0)'
  System::Free $R5
  StrCpy $ArgText $R0
  Call {prefix}StringSha256
  ${{If}} $RetHash == ""
    StrCpy $ArgText "AcquireDirMutex: StringSha256 returned empty ($RetErr)"
    Call {prefix}WriteDiagErr
    SetErrorLevel 6
    Abort "Failed to compute directory mutex name."
  ${{EndIf}}
  StrCpy $R0 $RetHash 16 0
  StrCpy $R2 "Local\\KitebarInstall_$R0"
  System::Call 'kernel32::CreateMutexW(p 0, i 0, t R2) p .r1 ?e'
  Pop $3
  ${{If}} $1 == 0
    StrCpy $ArgText "AcquireDirMutex: CreateMutexW failed err=$3 name=$R2"
    Call {prefix}WriteDiagErr
    SetErrorLevel 6
    Abort "Failed to create directory mutex."
  ${{EndIf}}
  System::Call 'kernel32::WaitForSingleObject(p r1, i 0) i .r2'
  ; WAIT_OBJECT_0 (0) or WAIT_ABANDONED (0x80 = 128)
  ${{If}} $2 != 0
  ${{AndIf}} $2 != 128
    System::Call 'kernel32::CloseHandle(p r1)'
    StrCpy $ArgText "AcquireDirMutex: mutex busy wait=$2 name=$R2"
    Call {prefix}WriteDiagErr
    SetErrorLevel 6
    Abort "Another Kitebar install or uninstall is already running for this directory."
  ${{EndIf}}
  StrCpy $MutexHandle $1
  Pop $R5
  Pop $R2
  Pop $R0
  Pop $3
  Pop $2
  Pop $1
FunctionEnd

Function {prefix}ReleaseDirMutex
  ${{If}} $MutexHandle != 0
    System::Call 'kernel32::ReleaseMutex(p $MutexHandle)'
    System::Call 'kernel32::CloseHandle(p $MutexHandle)'
    StrCpy $MutexHandle 0
  ${{EndIf}}
FunctionEnd

Function {prefix}QueryImageMatches
  ; Input: $ArgHandle = process handle, $ArgExpected = normalized long expected exe path
  ; Output: $RetMatch = "1" if matching, "0" if mismatch, "-1" if query failed
  Push $7
  Push $8
  Push $R5
  Push $R8
  StrCpy $RetMatch "-1"
  System::Alloc 2048
  Pop $R5
  ${{If}} $R5 != 0
    System::Alloc 4
    Pop $R8
    System::Call '*$R8(i 1024)'
    System::Call 'kernel32::QueryFullProcessImageNameW(p $ArgHandle, i 0, p R5, p R8) i .r7'
    System::Free $R8
    ${{If}} $7 != 0
      System::Call '*$R5(&t1023 .r8)'
      System::Free $R5
      StrCpy $R5 0
      StrCpy $ArgPath $8
      Call {prefix}NormalizeLongPath
      ${{If}} $RetPath == $ArgExpected
        StrCpy $RetMatch "1"
      ${{Else}}
        StrCpy $RetMatch "0"
      ${{EndIf}}
    ${{EndIf}}
    ${{If}} $R5 != 0
      System::Free $R5
    ${{EndIf}}
  ${{EndIf}}
  Pop $R8
  Pop $R5
  Pop $8
  Pop $7
FunctionEnd

Function {prefix}CountOrTerminateAtPath
  ; Input: $ArgName = expected basename, $ArgExpected = normalized long full exe path, $ArgFlag = "1" to terminate
  ; Output: $RetCount = count of matching processes, or "-1" on snapshot/enum/query/termination failure
  Push $0
  Push $1
  Push $2
  Push $3
  Push $4
  Push $5
  Push $6
  Push $R0
  Push $R1
  Push $R7
  Push $R8
  StrCpy $R8 "0"
  System::Call 'kernel32::GetCurrentProcessId() i .r0'
  System::Call 'kernel32::CreateToolhelp32Snapshot(i 2, i 0) p .r1'
  ${{If}} $1 == -1
    StrCpy $R8 "-1"
    Goto {prefix}CountOrTerminateAtPath_done
  ${{EndIf}}
  System::Call '*(i 556, i, i, i, i, i, i, i, i, &t260) p .r2'
  ${{If}} $2 == 0
    System::Call 'kernel32::CloseHandle(p r1)'
    StrCpy $R8 "-1"
    Goto {prefix}CountOrTerminateAtPath_done
  ${{EndIf}}
  System::Call 'kernel32::Process32FirstW(p r1, p r2) i .r3 ?e'
  Pop $R1
  ${{If}} $3 == 0
    ; ERROR_NO_MORE_FILES = 18
    ${{If}} $R1 != 18
      StrCpy $R8 "-1"
    ${{EndIf}}
  ${{Else}}
    ${{DoWhile}} $3 != 0
      System::Call '*$2(i, i, i .r4, i, i, i, i, i, i, &t260 .r5)'
      ${{If}} $4 != 0
      ${{AndIf}} $4 != 4
      ${{AndIf}} $4 != $0
      ${{AndIf}} $5 == $ArgName
        StrCpy $R7 "0x1000"
        ${{If}} $ArgFlag == "1"
          StrCpy $R7 "0x00101001"
        ${{EndIf}}
        System::Call 'kernel32::OpenProcess(i R7, i 0, i r4) p .R0'
        ${{If}} $R0 == 0
          StrCpy $R8 "-1"
        ${{Else}}
          StrCpy $ArgHandle $R0
          Call {prefix}QueryImageMatches
          ${{If}} $RetMatch == "-1"
            StrCpy $R8 "-1"
          ${{ElseIf}} $RetMatch == "1"
            ${{If}} $R8 != "-1"
              IntOp $R8 $R8 + 1
            ${{EndIf}}
            ${{If}} $ArgFlag == "1"
              System::Call 'kernel32::TerminateProcess(p R0, i 1) i .r6'
              ${{If}} $6 == 0
                StrCpy $R8 "-1"
              ${{Else}}
                System::Call 'kernel32::WaitForSingleObject(p R0, i {WAIT_TERMINATE_TIMEOUT_MS}) i .r6'
                ${{If}} $6 != 0
                  StrCpy $R8 "-1"
                ${{EndIf}}
              ${{EndIf}}
            ${{EndIf}}
          ${{EndIf}}
          System::Call 'kernel32::CloseHandle(p R0)'
        ${{EndIf}}
      ${{EndIf}}
      System::Call 'kernel32::Process32NextW(p r1, p r2) i .r3 ?e'
      Pop $R1
      ${{If}} $3 == 0
      ${{AndIf}} $R1 != 18
        StrCpy $R8 "-1"
      ${{EndIf}}
    ${{Loop}}
  ${{EndIf}}
  System::Free $2
  System::Call 'kernel32::CloseHandle(p r1)'
{prefix}CountOrTerminateAtPath_done:
  StrCpy $RetCount $R8
  Pop $R8
  Pop $R7
  Pop $R1
  Pop $R0
  Pop $6
  Pop $5
  Pop $4
  Pop $3
  Pop $2
  Pop $1
  Pop $0
FunctionEnd

Function {prefix}CheckFileLocked
  ; Input: $ArgPath = full path to file
  ; Output: $RetMatch = "1" if locked/unwritable/is-dir, "0" if absent or writable
  Push $0
  Push $1
  Push $2
  StrCpy $RetMatch "0"
  StrCpy $0 $ArgPath
  System::Call 'kernel32::GetFileAttributesW(t r0) i .r1'
  ${{If}} $1 != -1
    ; FILE_ATTRIBUTE_DIRECTORY = 0x10
    IntOp $2 $1 & 0x10
    ${{If}} $2 != 0
      StrCpy $RetMatch "1"
      Goto {prefix}CheckFileLocked_done
    ${{EndIf}}
  ${{EndIf}}
  ; GENERIC_WRITE | DELETE = 0x40010000
  System::Call 'kernel32::CreateFileW(t r0, i 0x40010000, i 0, p 0, i 3, i 0x80, p 0) p .r1 ?e'
  Pop $2
  ${{If}} $1 != -1
    System::Call 'kernel32::CloseHandle(p r1)'
    StrCpy $RetMatch "0"
  ${{Else}}
    ${{If}} $2 != 2
    ${{AndIf}} $2 != 3
      StrCpy $RetMatch "1"
    ${{EndIf}}
  ${{EndIf}}
{prefix}CheckFileLocked_done:
  Pop $2
  Pop $1
  Pop $0
FunctionEnd

Function {prefix}ShortcutMatchesTarget
  ; Input: $ArgPath = .lnk path, $ArgExpected = normalized expected exe path
  ; Output: $RetMatch = "1" if shortcut resolves to $ArgExpected, "0" otherwise
  Push $0
  Push $1
  Push $2
  Push $3
  Push $6
  Push $R5
  Push $R8
  StrCpy $RetMatch "0"
  StrCpy $3 -1
  System::Call 'ole32::CoInitialize(p 0) i .r3'
  ; CLSID_ShellLink = {{00021401-0000-0000-C000-000000000046}}
  ; IID_IShellLinkW = {{000214F9-0000-0000-C000-000000000046}}
  System::Alloc 4
  Pop $R8
  System::Call '*$R8(i 0)'
  System::Call 'ole32::CoCreateInstance(g "{{00021401-0000-0000-C000-000000000046}}", p 0, i 1, g "{{000214F9-0000-0000-C000-000000000046}}", p R8) i .r0'
  System::Call '*$R8(p .r1)'
  System::Free $R8
  ${{If}} $0 != 0
  ${{OrIf}} $1 == 0
    Goto {prefix}ShortcutMatchesTarget_uninit
  ${{EndIf}}
  ; QueryInterface IID_IPersistFile = {{0000010b-0000-0000-C000-000000000046}}
  System::Alloc 4
  Pop $R8
  System::Call '*$R8(i 0)'
  System::Call '$1->0(g "{{0000010b-0000-0000-C000-000000000046}}", p R8) i .r0'
  System::Call '*$R8(p .r2)'
  System::Free $R8
  ${{If}} $0 == 0
  ${{AndIf}} $2 != 0
    ; IPersistFile::Load(path, STGM_READ=0)
    StrCpy $6 $ArgPath
    System::Call '$2->5(t r6, i 0) i .r0'
    ${{If}} $0 == 0
      System::Alloc 2048
      Pop $R5
      ${{If}} $R5 != 0
        ; IShellLinkW::GetPath(buf, cch=1024, pfd=0, flags=0)
        System::Call '$1->3(p R5, i 1024, p 0, i 0) i .r0'
        ${{If}} $0 == 0
          System::Call '*$R5(&t1023 .r6)'
          ; Free buffer BEFORE calling NormalizeLongPath to prevent any double-free.
          System::Free $R5
          StrCpy $R5 0
          StrCpy $ArgPath $6
          Call {prefix}NormalizeLongPath
          ${{If}} $RetPath == $ArgExpected
            StrCpy $RetMatch "1"
          ${{EndIf}}
        ${{EndIf}}
        ${{If}} $R5 != 0
          System::Free $R5
        ${{EndIf}}
      ${{EndIf}}
    ${{EndIf}}
    ; IPersistFile::Release()
    System::Call '$2->2()'
  ${{EndIf}}
  ; IShellLinkW::Release()
  System::Call '$1->2()'
{prefix}ShortcutMatchesTarget_uninit:
  ; Call CoUninitialize only when CoInitialize returned S_OK (0) or S_FALSE (1).
  ${{If}} $3 == 0
  ${{OrIf}} $3 == 1
    System::Call 'ole32::CoUninitialize()'
  ${{EndIf}}
  Pop $R8
  Pop $R5
  Pop $6
  Pop $3
  Pop $2
  Pop $1
  Pop $0
FunctionEnd
{is_dir_fn}

Function {prefix}CheckManifestOwned
  ; Input: $ArgPath = manifest path, $ArgExpected = normalized $INSTDIR
  ; Output: $RetMatch = "1" only if product==surf.afk.kitebar, normalized dir==$ArgExpected,
  ;         and sections are strictly only [install], [files], and optional [dirs].
  Push $0
  Push $1
  Push $2
  Push $3
  Push $4
  Push $5
  Push $6
  Push $R0
  Push $R5
  StrCpy $RetMatch "0"
  ReadINIStr $0 $ArgPath "install" "product"
  ${{If}} $0 != "surf.afk.kitebar"
    Goto {prefix}CheckManifestOwned_done
  ${{EndIf}}
  ReadINIStr $0 $ArgPath "install" "dir"
  ${{If}} $0 == ""
    Goto {prefix}CheckManifestOwned_done
  ${{EndIf}}
  StrCpy $R0 $ArgPath
  StrCpy $ArgPath $0
  Call {prefix}NormalizeLongPath
  StrCpy $ArgPath $R0
  ${{If}} $RetPath != $ArgExpected
    Goto {prefix}CheckManifestOwned_done
  ${{EndIf}}
  ; Enumerate all INI section names; reject any section other than install/files/dirs or truncation.
  System::Alloc 4096
  Pop $R5
  ${{If}} $R5 == 0
    Goto {prefix}CheckManifestOwned_done
  ${{EndIf}}
  System::Call 'kernel32::GetPrivateProfileSectionNamesW(p R5, i 2048, t R0) i .r1'
  ${{If}} $1 <= 0
  ${{OrIf}} $1 >= 2046
    System::Free $R5
    Goto {prefix}CheckManifestOwned_done
  ${{EndIf}}
  StrCpy $2 $R5
  StrCpy $4 0
  StrCpy $5 0
  StrCpy $6 1
  ${{Do}}
    System::Call 'kernel32::lstrlenW(p r2) i .r3'
    ${{If}} $3 == 0
      ${{ExitDo}}
    ${{EndIf}}
    ${{If}} $3 > 64
      StrCpy $6 0
      ${{ExitDo}}
    ${{EndIf}}
    System::Call '*$2(&t64 .r0)'
    ${{If}} $0 == "install"
      StrCpy $4 1
    ${{ElseIf}} $0 == "files"
      StrCpy $5 1
    ${{ElseIf}} $0 == "dirs"
      ; optional directory ownership table
    ${{Else}}
      StrCpy $6 0
      ${{ExitDo}}
    ${{EndIf}}
    IntOp $3 $3 + 1
    IntOp $3 $3 * 2
    IntOp $2 $2 + $3
  ${{Loop}}
  System::Free $R5
  ${{If}} $6 == 1
  ${{AndIf}} $4 == 1
  ${{AndIf}} $5 == 1
    StrCpy $RetMatch "1"
  ${{EndIf}}
{prefix}CheckManifestOwned_done:
  Pop $R5
  Pop $R0
  Pop $6
  Pop $5
  Pop $4
  Pop $3
  Pop $2
  Pop $1
  Pop $0
FunctionEnd
"""


def _nsis_kitebar_identity_helpers() -> str:
    """Emit strict line-by-line RCDATA parser, legacy build-id validator, and manifest ownership check."""
    return r"""
Function ValidatePositiveDecimal
  ; Input: $ArgText = candidate string (ASCII)
  ; Output: $RetMatch = "1" if positive decimal uint32 (no leading zero, <=10 digits), "0" otherwise
  Push $0
  Push $1
  Push $2
  Push $3
  Push $4
  StrCpy $RetMatch "0"
  StrLen $1 $ArgText
  ${If} $1 == 0
  ${OrIf} $1 > 10
    Goto ValidatePositiveDecimal_done
  ${EndIf}
  StrCpy $3 $ArgText 1 0
  ${If} $3 == "0"
    Goto ValidatePositiveDecimal_done
  ${EndIf}
  StrCpy $2 0
  ${DoWhile} $2 < $1
    StrCpy $3 $ArgText 1 $2
    ${If} $3 != "0"
    ${AndIf} $3 != "1"
    ${AndIf} $3 != "2"
    ${AndIf} $3 != "3"
    ${AndIf} $3 != "4"
    ${AndIf} $3 != "5"
    ${AndIf} $3 != "6"
    ${AndIf} $3 != "7"
    ${AndIf} $3 != "8"
    ${AndIf} $3 != "9"
      Goto ValidatePositiveDecimal_done
    ${EndIf}
    IntOp $2 $2 + 1
  ${Loop}
  ${If} $1 == 10
    StrCpy $2 $ArgText
    System::Call 'shlwapi::StrCmpW(t r2, t "2147483647") i .r0'
    ${If} $0 > 0
      Goto ValidatePositiveDecimal_done
    ${EndIf}
  ${EndIf}
  StrCpy $RetMatch "1"
ValidatePositiveDecimal_done:
  Pop $4
  Pop $3
  Pop $2
  Pop $1
  Pop $0
FunctionEnd

Function ParseEnvResourceBuild
  ; Input: $ArgHandle = HMODULE, $ArgName = resource name, $ArgNeedle = exact app id line, $ArgText = build prefix (e.g. "INVAR_BUILD=")
  ; Output: $RetMatch = "1" if exact app id line AND valid positive decimal build line found, $RetBuild = decimal build
  Push $0
  Push $1
  Push $2
  Push $3
  Push $4
  Push $5
  Push $6
  Push $7
  Push $8
  Push $9
  Push $R0
  Push $R1
  Push $R2
  Push $R3
  Push $R4
  Push $R5
  Push $R6
  StrCpy $RetMatch "0"
  StrCpy $RetBuild ""
  ; RT_RCDATA = 10
  StrCpy $R0 $ArgName
  System::Call 'kernel32::FindResourceW(p $ArgHandle, t R0, i 10) p .r1'
  ${If} $1 == 0
    Goto ParseEnvResourceBuild_done
  ${EndIf}
  System::Call 'kernel32::SizeofResource(p $ArgHandle, p r1) i .r2'
  ${If} $2 <= 0
  ${OrIf} $2 > 4096
    Goto ParseEnvResourceBuild_done
  ${EndIf}
  System::Call 'kernel32::LoadResource(p $ArgHandle, p r1) p .r3'
  ${If} $3 == 0
    Goto ParseEnvResourceBuild_done
  ${EndIf}
  System::Call 'kernel32::LockResource(p r3) p .r4'
  ${If} $4 == 0
    Goto ParseEnvResourceBuild_done
  ${EndIf}
  System::Alloc 2048
  Pop $R5
  ${If} $R5 == 0
    Goto ParseEnvResourceBuild_done
  ${EndIf}
  ; Keep within NSIS_MAX_STRLEN (1024 WCHARs) to avoid buffer overflow.
  System::Call 'kernel32::MultiByteToWideChar(i 65001, i 0, p r4, i r2, p R5, i 1023) i .r5'
  ${If}} $5 > 0
    System::Call '*$R5(&t1023 .r6)'
    StrLen $7 $6
    StrCpy $8 0
    StrCpy $R0 "0"
    StrCpy $R1 ""
    StrLen $R4 $ArgText
    ${DoWhile} $8 <= $7
      StrCpy $9 ""
      ${DoWhile} $8 < $7
        StrCpy $0 $6 1 $8
        IntOp $8 $8 + 1
        ${If} $0 == "$\n"
          ${ExitDo}
        ${EndIf}
        StrCpy $9 "$9$0"
      ${Loop}
      ; Strip trailing \r if present
      StrLen $R2 $9
      ${If} $R2 > 0
        StrCpy $0 $9 1 -1
        ${If} $0 == "$\r"
          IntOp $R2 $R2 - 1
          StrCpy $9 $9 $R2
        ${EndIf}
      ${EndIf}
      StrCpy $R3 $ArgNeedle
      System::Call 'shlwapi::StrCmpW(t r9, t R3) i .r0'
      ${If} $0 == 0
        StrCpy $R0 "1"
      ${EndIf}
      ${If} $R2 > $R4
        StrCpy $R3 $9 $R4 0
        StrCpy $R6 $ArgText
        System::Call 'shlwapi::StrCmpW(t R3, t R6) i .r0'
        ${If} $0 == 0
          StrCpy $R6 $9 "" $R4
          StrCpy $R1 $R6
        ${EndIf}
      ${EndIf}
      ${If} $8 >= $7
        ${ExitDo}
      ${EndIf}
    ${Loop}
    ${If} $R0 == "1"
    ${AndIf} $R1 != ""
      StrCpy $ArgText $R1
      Call ValidatePositiveDecimal
      ${If} $RetMatch == "1"
        StrCpy $RetBuild $R1
      ${EndIf}
    ${EndIf}
  ${EndIf}
  System::Free $R5
ParseEnvResourceBuild_done:
  Pop $R6
  Pop $R5
  Pop $R4
  Pop $R3
  Pop $R2
  Pop $R1
  Pop $R0
  Pop $9
  Pop $8
  Pop $7
  Pop $6
  Pop $5
  Pop $4
  Pop $3
  Pop $2
  Pop $1
  Pop $0
FunctionEnd

Function ReadKitebarBinaryBuild
  ; Input: $ArgPath = exe path
  ; Output: $RetMatch = "1" if exact INVAR_APP_ID/MBUI_APP_ID=surf.afk.kitebar + valid build found, $RetBuild = decimal build
  Push $R0
  Push $R1
  StrCpy $RetMatch "0"
  StrCpy $RetBuild ""
  StrCpy $R0 $ArgPath
  ; LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE = 0x22
  System::Call 'kernel32::LoadLibraryExW(t R0, p 0, i 0x22) p .R1'
  ${If} $R1 == 0
    Goto ReadKitebarBinaryBuild_done
  ${EndIf}
  StrCpy $ArgHandle $R1
  StrCpy $ArgName "INVAR_ENV"
  StrCpy $ArgNeedle "INVAR_APP_ID=surf.afk.kitebar"
  StrCpy $ArgText "INVAR_BUILD="
  Call ParseEnvResourceBuild
  ${If} $RetMatch == "0"
    StrCpy $ArgHandle $R1
    StrCpy $ArgName "MBUI_ENV"
    StrCpy $ArgNeedle "MBUI_APP_ID=surf.afk.kitebar"
    StrCpy $ArgText "MBUI_BUILD="
    Call ParseEnvResourceBuild
  ${EndIf}
  System::Call 'kernel32::FreeLibrary(p R1)'
ReadKitebarBinaryBuild_done:
  Pop $R1
  Pop $R0
FunctionEnd

Function ReadLegacyBuildId
  ; Input: $ArgPath = path to .invar-build-id
  ; Output: $RetStatus = "MISSING" | "OK" | "ERR", $RetBuild = trimmed positive decimal integer
  Push $0
  Push $1
  Push $2
  Push $3
  Push $4
  Push $5
  Push $8
  Push $R5
  Push $R6
  Push $R8
  Push $R9
  StrCpy $RetStatus "ERR"
  StrCpy $RetBuild ""
  StrCpy $0 $ArgPath
  System::Call 'kernel32::CreateFileW(t r0, i 0x80000000, i 7, p 0, i 3, i 0, p 0) p .r1 ?e'
  Pop $8
  ${If} $1 == -1
    ${If} $8 == 2
    ${OrIf} $8 == 3
      StrCpy $RetStatus "MISSING"
    ${EndIf}}
    Goto ReadLegacyBuildId_done
  ${EndIf}
  System::Call 'kernel32::GetFileSize(p r1, p 0) i .r2'
  ${If} $2 <= 0
  ${OrIf} $2 > 16
    System::Call 'kernel32::CloseHandle(p r1)'
    Goto ReadLegacyBuildId_done
  ${EndIf}
  System::Alloc 32
  Pop $R5
  ${If} $R5 == 0
    System::Call 'kernel32::CloseHandle(p r1)'
    Goto ReadLegacyBuildId_done
  ${EndIf}
  System::Alloc 4
  Pop $R8
  System::Call '*$R8(i 0)'
  System::Call 'kernel32::ReadFile(p r1, p R5, i r2, p R8, p 0) i .r0'
  System::Call '*$R8(i .r3)'
  System::Free $R8
  System::Call 'kernel32::CloseHandle(p r1)'
  ${If} $0 != 0
  ${AndIf} $3 == $2
    System::Alloc 64
    Pop $R6
    ${If} $R6 != 0
      System::Call 'kernel32::MultiByteToWideChar(i 20127, i 0, p R5, i r3, p R6, i 31) i .r4'
      ${If} $4 == $3
        System::Call '*$R6(&t31 .r5)'
        StrLen $8 $5
        ${If} $8 == $4
        ; Trim leading ASCII whitespace
        ${Do}
          StrLen $8 $5
          ${If} $8 == 0
            ${ExitDo}
          ${EndIf}
          StrCpy $R9 $5 1 0
          ${If} $R9 == " "
          ${OrIf} $R9 == "$\r"
          ${OrIf} $R9 == "$\n"
          ${OrIf} $R9 == "$\t"
            StrCpy $5 $5 "" 1
          ${Else}
            ${ExitDo}
          ${EndIf}
        ${Loop}
        ; Trim trailing ASCII whitespace
        ${Do}
          StrLen $8 $5
          ${If} $8 == 0
            ${ExitDo}
          ${EndIf}
          StrCpy $R9 $5 1 -1
          ${If} $R9 == " "
          ${OrIf} $R9 == "$\r"
          ${OrIf} $R9 == "$\n"
          ${OrIf} $R9 == "$\t"
            IntOp $8 $8 - 1
            StrCpy $5 $5 $8
          ${Else}
            ${ExitDo}
          ${EndIf}
        ${Loop}
        StrCpy $ArgText $5
        Call ValidatePositiveDecimal
        ${If} $RetMatch == "1"
          StrCpy $RetBuild $5
          StrCpy $RetStatus "OK"
        ${EndIf}
        ${EndIf}
      ${EndIf}
      System::Free $R6
    ${EndIf}
  ${EndIf}
  System::Free $R5
ReadLegacyBuildId_done:
  Pop $R9
  Pop $R8
  Pop $R6
  Pop $R5
  Pop $8
  Pop $5
  Pop $4
  Pop $3
  Pop $2
  Pop $1
  Pop $0
FunctionEnd
""".replace("${If}} $5 > 0", "${If} $5 > 0").replace("${EndIf}}", "${EndIf}")


def _nsis_cmdline_parser() -> str:
    """Parse raw Win32 GetCommandLineW() strictly into $FlagsPart and validated explicit /D=<dir>."""
    return r"""
Function HasFlagInFlags
  ; Input: $ArgNeedle = flag string (e.g. "--updated")
  ; Output: $RetMatch = "1" if found as standalone flag in $FlagsPart, "0" otherwise
  Push $R1
  Push $R2
  Push $R3
  Push $R5
  Push $R6
  Push $R7
  Push $R8
  Push $R9
  StrCpy $RetMatch "0"
  StrLen $R1 $ArgNeedle
  StrLen $R2 $FlagsPart
  StrCpy $R3 0
  ${DoWhile} $R3 <= $R2
    IntOp $R5 $R3 + $R1
    ${If} $R5 > $R2
      ${ExitDo}
    ${EndIf}
    StrCpy $R6 $FlagsPart $R1 $R3
    ${If} $R6 == $ArgNeedle
      StrCpy $R7 " "
      ${If} $R3 > 0
        IntOp $R8 $R3 - 1
        StrCpy $R7 $FlagsPart 1 $R8
      ${EndIf}
      StrCpy $R9 " "
      ${If} $R5 < $R2
        StrCpy $R9 $FlagsPart 1 $R5
      ${EndIf}
      ${If} $R7 == " "
      ${OrIf} $R7 == '"'
        ${If} $R9 == " "
        ${OrIf} $R9 == '"'
          StrCpy $RetMatch "1"
          ${ExitDo}
        ${EndIf}
      ${EndIf}
    ${EndIf}
    IntOp $R3 $R3 + 1
  ${Loop}
  Pop $R9
  Pop $R8
  Pop $R7
  Pop $R6
  Pop $R5
  Pop $R3
  Pop $R2
  Pop $R1
FunctionEnd

Function ParseWaitPidInFlags
  ; Strictly validates standalone `--wait-pid <pid>` or `--wait-pid=<pid>` with closed quote, no leading zeros or trailing junk.
  Push $0
  Push $R0
  Push $R1
  Push $R2
  Push $R3
  Push $R4
  Push $R5
  Push $R6
  Push $R7
  Push $R8
  Push $R9
  StrCpy $WaitPid ""
  StrLen $R2 $FlagsPart
  StrCpy $R3 0
  ${DoWhile} $R3 <= $R2
    IntOp $R5 $R3 + 10
    ${If} $R5 > $R2
      ${ExitDo}
    ${EndIf}
    StrCpy $R6 $FlagsPart 10 $R3
    ${If} $R6 == "--wait-pid"
      StrCpy $R7 " "
      ${If} $R3 > 0
        IntOp $R8 $R3 - 1
        StrCpy $R7 $FlagsPart 1 $R8
      ${EndIf}
      ${If} $R7 == " "
      ${OrIf} $R7 == '"'
        StrCpy $R9 " "
        ${If} $R5 < $R2
          StrCpy $R9 $FlagsPart 1 $R5
        ${EndIf}
        ${If} $R9 == " "
        ${OrIf} $R9 == "="
          IntOp $R3 $R5 + 1
          ${DoWhile} $R3 < $R2
            StrCpy $R9 $FlagsPart 1 $R3
            ${If} $R9 != " "
              ${ExitDo}
            ${EndIf}
            IntOp $R3 $R3 + 1
          ${Loop}
          StrCpy $R1 "0"
          StrCpy $R8 "0"
          ${If} $R3 < $R2
            StrCpy $R9 $FlagsPart 1 $R3
            ${If} $R9 == '"'
              StrCpy $R1 "1"
              IntOp $R3 $R3 + 1
            ${EndIf}
          ${EndIf}
          StrCpy $R4 ""
          ${DoWhile} $R3 < $R2
            StrCpy $R9 $FlagsPart 1 $R3
            ${If} $R1 == "1"
              ${If} $R9 == '"'
                StrCpy $R8 "1"
                IntOp $R3 $R3 + 1
                ; Closing quote must be followed by whitespace or end of flags.
                ${If} $R3 < $R2
                  StrCpy $R0 $FlagsPart 1 $R3
                  ${If} $R0 != " "
                    SetErrorLevel 3
                    Abort "Invalid --wait-pid argument (unexpected trailing text)."
                  ${EndIf}
                ${EndIf}
                ${ExitDo}
              ${EndIf}
            ${Else}
              ${If} $R9 == " "
                ${ExitDo}
              ${EndIf}
              ${If} $R9 == '"'
                SetErrorLevel 3
                Abort "Invalid --wait-pid argument."
              ${EndIf}
            ${EndIf}
            StrCpy $R4 "$R4$R9"
            IntOp $R3 $R3 + 1
          ${Loop}
          ${If} $R1 == "1"
          ${AndIf} $R8 != "1"
            SetErrorLevel 3
            Abort "Invalid --wait-pid argument (unclosed quote)."
          ${EndIf}
          StrCpy $ArgText $R4
          Call ValidatePositiveDecimal
          ${If} $RetMatch != "1"
            SetErrorLevel 3
            Abort "Invalid --wait-pid argument."
          ${EndIf}
          StrCpy $WaitPid $R4
          ${ExitDo}
        ${EndIf}
      ${EndIf}
    ${EndIf}
    IntOp $R3 $R3 + 1
  ${Loop}
  Pop $R9
  Pop $R8
  Pop $R7
  Pop $R6
  Pop $R5
  Pop $R4
  Pop $R3
  Pop $R2
  Pop $R1
  Pop $R0
  Pop $0
FunctionEnd

Function ValidateInstallDir
  ; Input: $ArgPath = raw /D= directory
  ; Output: $RetPath = validated normalized directory (aborts with exit 3 if invalid)
  Push $1
  Push $2
  Push $7
  Push $R0
  Push $R1
  Push $R2
  Push $R3
  Push $R4
  Push $R5
  Push $R6
  Push $R7
  Push $R8
  Push $R9
  StrCpy $R0 $ArgPath
  ; Trim whitespace
  ${Do}
    StrCpy $R9 $R0 1 0
    ${If} $R9 == " "
      StrCpy $R0 $R0 "" 1
    ${Else}
      ${ExitDo}
    ${EndIf}
  ${Loop}
  ${Do}
    StrLen $R2 $R0
    ${If} $R2 == 0
      ${ExitDo}
    ${EndIf}
    StrCpy $R9 $R0 1 -1
    ${If} $R9 == " "
      IntOp $R2 $R2 - 1
      StrCpy $R0 $R0 $R2
    ${Else}
      ${ExitDo}
    ${EndIf}
  ${Loop}

  ; Normalize forward slashes to backslashes
  StrLen $R2 $R0
  StrCpy $R4 ""
  StrCpy $R3 0
  ${DoWhile} $R3 < $R2
    StrCpy $R9 $R0 1 $R3
    ${If} $R9 == "/"
      StrCpy $R4 "$R4\"
    ${Else}
      StrCpy $R4 "$R4$R9"
    ${EndIf}
    IntOp $R3 $R3 + 1
  ${Loop}
  StrCpy $R0 $R4

  StrLen $R2 $R0
  ${If} $R2 < 3
    SetErrorLevel 3
    Abort "Invalid /D= installation directory."
  ${EndIf}
  StrCpy $R7 $R0 1 1
  StrCpy $R8 $R0 1 2
  ${If} $R7 != ":"
  ${OrIf} $R8 != "\"
    SetErrorLevel 3
    Abort "Invalid /D= installation directory (must be absolute drive path)."
  ${EndIf}

  ; Reject forbidden characters, any colon outside index 1 (ADS), and control characters.
  StrCpy $R3 0
  ${DoWhile} $R3 < $R2
    StrCpy $R9 $R0 1 $R3
    ${If} $R9 == ":"
    ${AndIf} $R3 != 1
      SetErrorLevel 3
      Abort "Invalid /D= installation directory (unexpected colon)."
    ${EndIf}
    ${If} $R9 == "*"
    ${OrIf} $R9 == "?"
    ${OrIf} $R9 == '"'
    ${OrIf} $R9 == "<"
    ${OrIf} $R9 == ">"
    ${OrIf} $R9 == "|"
      SetErrorLevel 3
      Abort "Invalid /D= installation directory (forbidden character)."
    ${EndIf}
    System::Alloc 4
    Pop $R8
    System::Call '*$R8(i 0)'
    System::Call 'kernel32::GetStringTypeW(i 1, t R9, i 1, p R8) i .r1'
    System::Call '*$R8(i .r2)'
    System::Free $R8
    ${If} $1 != 0
      IntOp $2 $2 & 0x0020
      ${If} $2 != 0
        SetErrorLevel 3
        Abort "Invalid /D= installation directory (control character)."
      ${EndIf}
    ${EndIf}
    IntOp $R3 $R3 + 1
  ${Loop}

  ; Normalize via GetFullPathNameW (reject truncation).
  System::Alloc 2048
  Pop $R5
  ${If} $R5 == 0
    SetErrorLevel 3
    Abort "Out of memory validating /D= path."
  ${EndIf}
  System::Call 'kernel32::GetFullPathNameW(t R0, i 1024, p R5, p 0) i .r7'
  ${If} $7 == 0
  ${OrIf} $7 >= 1024
    System::Free $R5
    SetErrorLevel 3
    Abort "Invalid /D= installation directory."
  ${EndIf}
  System::Call '*$R5(&t1023 .R0)'
  System::Free $R5

  StrCpy $ArgPath $R0
  Call TrimTrailingSlash
  StrCpy $R0 $RetPath

  StrLen $R2 $R0
  ${If} $R2 < 4
    SetErrorLevel 3
    Abort "Invalid /D= installation directory (drive root is not allowed)."
  ${EndIf}
  StrCpy $R9 $R0 1 0
  StrCpy $R6 0
  StrCpy $R1 "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
  StrCpy $R3 0
  ${DoWhile} $R3 < 26
    StrCpy $R4 $R1 1 $R3
    ${If} $R4 == $R9
      StrCpy $R6 1
      ${ExitDo}
    ${EndIf}
    IntOp $R3 $R3 + 1
  ${Loop}
  StrCpy $R7 $R0 1 1
  StrCpy $R8 $R0 1 2
  ${If} $R6 != 1
  ${OrIf} $R7 != ":"
  ${OrIf} $R8 != "\"
    SetErrorLevel 3
    Abort "Invalid /D= installation directory."
  ${EndIf}
  StrCpy $RetPath $R0
  Pop $R9
  Pop $R8
  Pop $R7
  Pop $R6
  Pop $R5
  Pop $R4
  Pop $R3
  Pop $R2
  Pop $R1
  Pop $R0
  Pop $7
  Pop $2
  Pop $1
FunctionEnd

Function ParseRawCommandLine
  Push $0
  Push $1
  Push $R0
  Push $R1
  Push $R2
  Push $R3
  Push $R5
  Push $R6
  Push $R7
  Push $R8
  Push $R9
  ; Guard against NSIS_MAX_STRLEN truncation using raw pointer length.
  System::Call 'kernel32::GetCommandLineW() p .r0'
  System::Call 'kernel32::lstrlenW(p r0) i .r1'
  ${If} $1 >= 900
    SetErrorLevel 3
    Abort "Command line too long."
  ${EndIf}
  System::Call '*$0(&t900 .r0)'
  StrLen $R2 $0
  StrCpy $R3 0
  ${DoWhile} $R3 < $R2
    StrCpy $R9 $0 1 $R3
    ${If} $R9 != " "
      ${ExitDo}
    ${EndIf}
    IntOp $R3 $R3 + 1
  ${Loop}
  ${If} $R3 < $R2
    StrCpy $R9 $0 1 $R3
    ${If} $R9 == '"'
      IntOp $R3 $R3 + 1
      ${DoWhile} $R3 < $R2
        StrCpy $R9 $0 1 $R3
        IntOp $R3 $R3 + 1
        ${If} $R9 == '"'
          ${ExitDo}
        ${EndIf}
      ${Loop}
    ${Else}
      ${DoWhile} $R3 < $R2
        StrCpy $R9 $0 1 $R3
        ${If} $R9 == " "
          ${ExitDo}
        ${EndIf}
        IntOp $R3 $R3 + 1
      ${Loop}
    ${EndIf}
  ${EndIf}
  StrCpy $R1 $0 "" $R3
  StrCpy $FlagsPart $R1
  StrCpy $RawDir ""
  StrCpy $ExplicitDir "0"

  StrLen $R2 $R1
  StrCpy $R3 0
  ${DoWhile} $R3 < $R2
    ; Check quoted `"/D=...`
    IntOp $R5 $R3 + 4
    ${If} $R5 <= $R2
      StrCpy $R6 $R1 4 $R3
      ${If} $R6 == '"/D='
        StrCpy $R7 " "
        ${If} $R3 > 0
          IntOp $R8 $R3 - 1
          StrCpy $R7 $R1 1 $R8
        ${EndIf}
        ${If} $R7 == " "
          StrCpy $ExplicitDir "1"
          StrCpy $FlagsPart $R1 $R3 0
          StrCpy $R3 $R5
          StrCpy $R8 "0"
          ${DoWhile} $R3 < $R2
            StrCpy $R9 $R1 1 $R3
            ${If} $R9 == '"'
              StrCpy $R8 "1"
              IntOp $R3 $R3 + 1
              ; Reject trailing non-whitespace characters after closing quote.
              ${DoWhile} $R3 < $R2
                StrCpy $R0 $R1 1 $R3
                ${If} $R0 != " "
                  SetErrorLevel 3
                  Abort "Invalid /D= argument (unexpected trailing text after closing quote)."
                ${EndIf}
                IntOp $R3 $R3 + 1
              ${Loop}
              ${ExitDo}
            ${EndIf}
            StrCpy $RawDir "$RawDir$R9"
            IntOp $R3 $R3 + 1
          ${Loop}
          ${If} $R8 != "1"
            SetErrorLevel 3
            Abort "Invalid /D= argument (unclosed quote)."
          ${EndIf}
          ${ExitDo}
        ${EndIf}
      ${EndIf}
    ${EndIf}
    ; Check bare `/D=...`
    IntOp $R5 $R3 + 3
    ${If} $R5 <= $R2
      StrCpy $R6 $R1 3 $R3
      ${If} $R6 == "/D="
        StrCpy $R7 " "
        ${If} $R3 > 0
          IntOp $R8 $R3 - 1
          StrCpy $R7 $R1 1 $R8
        ${EndIf}
        ${If} $R7 == " "
          StrCpy $ExplicitDir "1"
          StrCpy $FlagsPart $R1 $R3 0
          StrCpy $RawDir $R1 "" $R5
          ${ExitDo}
        ${EndIf}
      ${EndIf}
    ${EndIf}
    IntOp $R3 $R3 + 1
  ${Loop}

  ${If} $ExplicitDir == "1"
    StrCpy $ArgPath $RawDir
    Call ValidateInstallDir
    StrCpy $R1 $RetPath
    StrCpy $INSTDIR $RetPath
    ; Verify NSIS did not silently rewrite $INSTDIR.
    ${If} $INSTDIR != $R1
      SetErrorLevel 3
      Abort "Invalid /D= installation directory (rejected by NSIS)."
    ${EndIf}
  ${EndIf}
  Pop $R9
  Pop $R8
  Pop $R7
  Pop $R6
  Pop $R5
  Pop $R3
  Pop $R2
  Pop $R1
  Pop $R0
  Pop $1
  Pop $0
FunctionEnd
"""


def _version_info_block(version: str, description: str) -> str:
    vi_ver = vi_product_version(version)
    esc_ver = nsis_escape(version)
    esc_desc = nsis_escape(description)
    return f"""
VIProductVersion "{vi_ver}"
VIAddVersionKey /LANG=1033 "ProductName" "{APP_DISPLAY_NAME}"
VIAddVersionKey /LANG=1033 "CompanyName" "{APP_PUBLISHER}"
VIAddVersionKey /LANG=1033 "FileDescription" "{esc_desc}"
VIAddVersionKey /LANG=1033 "FileVersion" "{esc_ver}"
VIAddVersionKey /LANG=1033 "ProductVersion" "{esc_ver}"
VIAddVersionKey /LANG=1033 "LegalCopyright" "Copyright (c) {APP_PUBLISHER}"
"""


def _uninstall_section_block(managed_files: list[str], license_dirs: list[str]) -> str:
    # Include ALL managed files including Uninstall-Kitebar.exe in SHA-256 verification.
    non_uninst = [rel for rel in managed_files if rel != UNINSTALLER_NAME]
    verify_lines = []
    lock_lines = []
    delete_lines = []
    reverify_critical_lines = []
    for rel in managed_files:
        key = nsis_escape(rel)
        verify_lines.append(f"""
  StrCpy $R5 "0"
  StrCpy $ArgPath "$INSTDIR\\{rel}"
  Call un.FileSha256
  ${{If}} $RetStatus == "ERR"
    Call un.ReleaseDirMutex
    SetErrorLevel 2
    Abort "Cannot read managed file for verification: {key}"
  ${{EndIf}}
  ${{If}} $RetStatus == "OK"
    ReadINIStr $R6 "$INSTDIR\\{MANIFEST_NAME}" "files" "{key}"
    ${{If}} $R6 != ""
    ${{AndIf}} $RetHash == $R6
      StrCpy $R5 "1"
    ${{EndIf}}
  ${{EndIf}}
  ClearErrors
  WriteINIStr "$PLUGINSDIR\\uninst.ini" "delete" "{key}" "$R5"
  ${{If}} ${{Errors}}
    Call un.ReleaseDirMutex
    SetErrorLevel 2
    Abort "Failed to record uninstall state: {key}"
  ${{EndIf}}""")
        if rel in ("Kitebar.exe", UPDATER_NAME, UNINSTALLER_NAME):
            reverify_critical_lines.append(f"""
  ClearErrors
  ReadINIStr $R6 "$PLUGINSDIR\\uninst.ini" "delete" "{key}"
  ${{If}} ${{Errors}}
    Call un.ReleaseDirMutex
    SetErrorLevel 2
    Abort "Failed to read uninstall state: {key}"
  ${{EndIf}}
  ${{If}} $R6 == "1"
    StrCpy $ArgPath "$INSTDIR\\{rel}"
    Call un.FileSha256
    ${{If}} $RetStatus != "OK"
      Call un.ReleaseDirMutex
      SetErrorLevel 2
      Abort "Managed file changed or unreadable after stopping processes: {key}"
    ${{EndIf}}
    ReadINIStr $R7 "$INSTDIR\\{MANIFEST_NAME}" "files" "{key}"
    ${{If}} $R7 == ""
    ${{OrIf}} $RetHash != $R7
      Call un.ReleaseDirMutex
      SetErrorLevel 2
      Abort "Managed file hash changed after stopping processes: {key}"
    ${{EndIf}}
  ${{EndIf}}""")
        lock_lines.append(f"""
  ClearErrors
  ReadINIStr $R6 "$PLUGINSDIR\\uninst.ini" "delete" "{key}"
  ${{If}} ${{Errors}}
    Call un.ReleaseDirMutex
    SetErrorLevel 2
    Abort "Failed to read uninstall state: {key}"
  ${{EndIf}}
  ${{If}} $R6 == "1"
    StrCpy $ArgPath "$INSTDIR\\{rel}"
    Call un.CheckFileLocked
    ${{If}} $RetMatch == "1"
      Call un.ReleaseDirMutex
      SetErrorLevel 2
      Abort "Managed file is still in use: {key}"
    ${{EndIf}}
  ${{EndIf}}""")

    # Also precheck manifest deletability (blocks readonly or non-shared lock before first delete).
    lock_lines.append(f"""
  StrCpy $ArgPath "$INSTDIR\\{MANIFEST_NAME}"
  Call un.CheckFileLocked
  ${{If}} $RetMatch == "1"
    Call un.ReleaseDirMutex
    SetErrorLevel 2
    Abort "Manifest file is read-only or in use: {MANIFEST_NAME}"
  ${{EndIf}}""")

    for rel in non_uninst:
        key = nsis_escape(rel)
        delete_lines.append(f"""
  ClearErrors
  ReadINIStr $R6 "$PLUGINSDIR\\uninst.ini" "delete" "{key}"
  ${{If}} ${{Errors}}
    Call un.ReleaseDirMutex
    SetErrorLevel 2
    Abort "Failed to read uninstall state: {key}"
  ${{EndIf}}
  ${{If}} $R6 == "1"
    System::Call 'kernel32::DeleteFileW(t "$INSTDIR\\{rel}") i .r0'
    ${{If}} $0 == 0
      Call un.ReleaseDirMutex
      SetErrorLevel 2
      Abort "Failed to delete managed file: {key}"
    ${{EndIf}}
  ${{EndIf}}""")

    rmdir_capture_lines = []
    dir_rmdirs_lines = []
    for d in license_dirs:
        dkey = nsis_escape(d)
        rmdir_capture_lines.append(f"""
  StrCpy $R5 "0"
  ReadINIStr $R6 "$INSTDIR\\{MANIFEST_NAME}" "dirs" "{dkey}"
  ${{If}} $R6 == "1"
    StrCpy $R5 "1"
  ${{EndIf}}
  ClearErrors
  WriteINIStr "$PLUGINSDIR\\uninst.ini" "rmdir" "{dkey}" "$R5"
  ${{If}} ${{Errors}}
    Call un.ReleaseDirMutex
    SetErrorLevel 2
    Abort "Failed to record uninstall directory state: {dkey}"
  ${{EndIf}}""")
        dir_rmdirs_lines.append(f"""
  ClearErrors
  ReadINIStr $R6 "$PLUGINSDIR\\uninst.ini" "rmdir" "{dkey}"
  ${{If}} ${{Errors}}
    Call un.ReleaseDirMutex
    SetErrorLevel 2
    Abort "Failed to read uninstall directory state: {dkey}"
  ${{EndIf}}
  ${{If}} $R6 == "1"
    RMDir "$INSTDIR\\{d}"
  ${{EndIf}}""")
    dir_rmdirs = "".join(dir_rmdirs_lines)
    return f"""
Section "Uninstall"
  InitPluginsDir

  StrCpy $ArgPath "$INSTDIR"
  Call un.NormalizeLongPath
  StrCpy $INSTDIR $RetPath
  StrCpy $ArgPath "$INSTDIR"
  Call un.AcquireDirMutex

  ; 1. Verify .kitebar-manifest.ini exists and passes shared CheckManifestOwned BEFORE touching anything.
  ${{IfNot}} ${{FileExists}} "$INSTDIR\\{MANIFEST_NAME}"
    Call un.ReleaseDirMutex
    SetErrorLevel 5
    Abort "Missing {MANIFEST_NAME}; refusing to uninstall from unverified directory."
  ${{EndIf}}
  StrCpy $ArgPath "$INSTDIR\\{MANIFEST_NAME}"
  StrCpy $ArgExpected "$INSTDIR"
  Call un.CheckManifestOwned
  ${{If}} $RetMatch != "1"
    Call un.ReleaseDirMutex
    SetErrorLevel 5
    Abort "Invalid or unowned {MANIFEST_NAME}; refusing to uninstall."
  ${{EndIf}}

  ; 2. Stop running Kitebar processes ONLY when their binary SHA-256 matches manifest.
  StrCpy $ArgPath "$INSTDIR\\Kitebar.exe"
  Call un.FileSha256
  ${{If}} $RetStatus == "ERR"
    Call un.ReleaseDirMutex
    SetErrorLevel 2
    Abort "Cannot read Kitebar.exe for verification."
  ${{EndIf}}
  ${{If}} $RetStatus == "OK"
    ReadINIStr $R6 "$INSTDIR\\{MANIFEST_NAME}" "files" "Kitebar.exe"
    ${{If}} $R6 != ""
    ${{AndIf}} $RetHash == $R6
      StrCpy $ArgName "Kitebar.exe"
      StrCpy $ArgExpected "$INSTDIR\\Kitebar.exe"
      StrCpy $ArgFlag "1"
      Call un.CountOrTerminateAtPath
      ${{If}} $RetCount < 0
        Call un.ReleaseDirMutex
        SetErrorLevel 2
        Abort "Failed to stop running Kitebar.exe."
      ${{EndIf}}
    ${{EndIf}}
  ${{EndIf}}
  StrCpy $ArgPath "$INSTDIR\\{UPDATER_NAME}"
  Call un.FileSha256
  ${{If}} $RetStatus == "ERR"
    Call un.ReleaseDirMutex
    SetErrorLevel 2
    Abort "Cannot read {UPDATER_NAME} for verification."
  ${{EndIf}}
  ${{If}} $RetStatus == "OK"
    ReadINIStr $R6 "$INSTDIR\\{MANIFEST_NAME}" "files" "{UPDATER_NAME}"
    ${{If}} $R6 != ""
    ${{AndIf}} $RetHash == $R6
      StrCpy $ArgName "{UPDATER_NAME}"
      StrCpy $ArgExpected "$INSTDIR\\{UPDATER_NAME}"
      StrCpy $ArgFlag "1"
      Call un.CountOrTerminateAtPath
      ${{If}} $RetCount < 0
        Call un.ReleaseDirMutex
        SetErrorLevel 2
        Abort "Failed to stop running {UPDATER_NAME}."
      ${{EndIf}}
    ${{EndIf}}
  ${{EndIf}}
  Sleep 200

  ; 3. After stopping processes, re-verify manifest ownership AND ALL managed file hashes.
  ${{IfNot}} ${{FileExists}} "$INSTDIR\\{MANIFEST_NAME}"
    Call un.ReleaseDirMutex
    SetErrorLevel 5
    Abort "Missing {MANIFEST_NAME} after stopping processes."
  ${{EndIf}}
  StrCpy $ArgPath "$INSTDIR\\{MANIFEST_NAME}"
  StrCpy $ArgExpected "$INSTDIR"
  Call un.CheckManifestOwned
  ${{If}} $RetMatch != "1"
    Call un.ReleaseDirMutex
    SetErrorLevel 5
    Abort "Manifest ownership changed after stopping processes."
  ${{EndIf}}
  Delete "$PLUGINSDIR\\uninst.ini"
  StrCpy $ArgPath "$PLUGINSDIR\\uninst.ini"
  Call un.EnsureUtf16File
  ${{If}} $RetStatus == "ERR"
    Call un.ReleaseDirMutex
    SetErrorLevel 2
    Abort "Failed to create uninstall state file."
  ${{EndIf}}
{"".join(verify_lines)}
{"".join(rmdir_capture_lines)}

  ; 4. Pre-check EVERY file scheduled for deletion (plus manifest) is unlocked/writable/deletable (all-or-nothing before first delete).
{"".join(lock_lines)}

  ; 5. Delete verified managed files (fail cleanly keeping manifest and uninstall entry if any delete fails).
{"".join(delete_lines)}

  ; 6. Delete {UNINSTALLER_NAME} synchronously ONLY if its SHA-256 matched manifest.
  ClearErrors
  ReadINIStr $R6 "$PLUGINSDIR\\uninst.ini" "delete" "{UNINSTALLER_NAME}"
  ${{If}} ${{Errors}}
    Call un.ReleaseDirMutex
    SetErrorLevel 2
    Abort "Failed to read uninstall state: {UNINSTALLER_NAME}"
  ${{EndIf}}
  ${{If}} $R6 == "1"
    System::Call 'kernel32::DeleteFileW(t "$INSTDIR\\{UNINSTALLER_NAME}") i .r0'
    ${{If}} $0 == 0
      Call un.ReleaseDirMutex
      SetErrorLevel 2
      Abort "Failed to delete {UNINSTALLER_NAME}; keeping manifest and uninstall entry for retry."
    ${{EndIf}}
  ${{EndIf}}

  ; 7. Delete manifest LAST after all managed file deletions succeeded.
  System::Call 'kernel32::DeleteFileW(t "$INSTDIR\\{MANIFEST_NAME}") i .r0'
  ${{If}} $0 == 0
    Call un.ReleaseDirMutex
    SetErrorLevel 2
    Abort "Failed to delete {MANIFEST_NAME}; keeping uninstall entry for retry."
  ${{EndIf}}
  SetOutPath "$TEMP"
{dir_rmdirs}

  ; 8. Remove Run entries only when pointing at this exact Kitebar.exe.
  StrCpy $R3 "$INSTDIR\\Kitebar.exe"
  ReadRegStr $R0 HKCU "{RUN_REG_KEY}" "{APP_ID}"
  ${{If}} $R0 != ""
    StrCpy $R4 $R0 1 0
    ${{If}} $R4 == '"'
      StrCpy $R0 $R0 "" 1
      StrCpy $R4 $R0 1 -1
      ${{If}} $R4 == '"'
        StrLen $R2 $R0
        IntOp $R2 $R2 - 1
        StrCpy $R0 $R0 $R2
      ${{EndIf}}
    ${{EndIf}}
    StrCpy $ArgPath $R0
    Call un.NormalizeLongPath
    ${{If}} $RetPath == $R3
      ClearErrors
      DeleteRegValue HKCU "{RUN_REG_KEY}" "{APP_ID}"
      ${{If}} ${{Errors}}
        Call un.ReleaseDirMutex
        SetErrorLevel 2
        Abort "Failed to remove Run registry entry."
      ${{EndIf}}
    ${{EndIf}}
  ${{EndIf}}

  ReadRegStr $R0 HKCU "{RUN_REG_KEY}" "{APP_DISPLAY_NAME}"
  ${{If}} $R0 != ""
    StrCpy $R4 $R0 1 0
    ${{If}} $R4 == '"'
      StrCpy $R0 $R0 "" 1
      StrCpy $R4 $R0 1 -1
      ${{If}} $R4 == '"'
        StrLen $R2 $R0
        IntOp $R2 $R2 - 1
        StrCpy $R0 $R0 $R2
      ${{EndIf}}
    ${{EndIf}}
    StrCpy $ArgPath $R0
    Call un.NormalizeLongPath
    ${{If}} $RetPath == $R3
      ClearErrors
      DeleteRegValue HKCU "{RUN_REG_KEY}" "{APP_DISPLAY_NAME}"
      ${{If}} ${{Errors}}
        Call un.ReleaseDirMutex
        SetErrorLevel 2
        Abort "Failed to remove Run registry entry."
      ${{EndIf}}
    ${{EndIf}}
  ${{EndIf}}

  ; 9. Remove Start Menu shortcut only if IShellLinkW target resolves to this exact Kitebar.exe.
  ${{If}} ${{FileExists}} "$SMPROGRAMS\\{SHORTCUT_NAME}"
    StrCpy $ArgPath "$SMPROGRAMS\\{SHORTCUT_NAME}"
    StrCpy $ArgExpected "$INSTDIR\\Kitebar.exe"
    Call un.ShortcutMatchesTarget
    ${{If}} $RetMatch == "1"
      Delete "$SMPROGRAMS\\{SHORTCUT_NAME}"
    ${{EndIf}}
  ${{EndIf}}

  ; 10. Remove Uninstall registry entry only when InstallLocation matches normalized $INSTDIR.
  ReadRegStr $R0 HKCU "{UNINSTALL_REG_KEY}" "InstallLocation"
  ${{If}} $R0 != ""
    StrCpy $ArgPath $R0
    Call un.NormalizeLongPath
    ${{If}} $RetPath == $INSTDIR
      ClearErrors
      DeleteRegKey HKCU "{UNINSTALL_REG_KEY}"
      ${{If}} ${{Errors}}
        Call un.ReleaseDirMutex
        SetErrorLevel 2
        Abort "Failed to remove Uninstall registry entry."
      ${{EndIf}}
    ${{EndIf}}
  ${{EndIf}}

  ; Non-recursive: only removes $INSTDIR if completely empty.
  RMDir "$INSTDIR"
  Call un.ReleaseDirMutex
SectionEnd
"""


def render_uninstaller_helper_nsi(
    helper_exe: Path,
    uninstaller_out: Path,
    version: str,
    icon: Path | None = None,
    *,
    managed_files: list[str] | None = None,
    license_dirs: list[str] | None = None,
) -> str:
    icon_line = f'Icon "{nsis_escape(icon)}"' if icon else ""
    uninstall_icon_line = f'UninstallIcon "{nsis_escape(icon)}"' if icon else ""
    return f"""Unicode true
RequestExecutionLevel user
SilentInstall silent
Name "{APP_DISPLAY_NAME}"
OutFile "{nsis_escape(helper_exe)}"
{icon_line}
{uninstall_icon_line}
!include "LogicLib.nsh"
{_nsis_abi_vars(include_setup_only=False)}
{_version_info_block(version, "Kitebar Uninstaller")}
{_nsis_common_helpers(prefix="un.", include_is_dir=False)}
Section "EmitUninstaller"
  WriteUninstaller "{nsis_escape(uninstaller_out)}"
SectionEnd
{_uninstall_section_block(managed_files or list(MANAGED_TOP_FILES), license_dirs or [])}
"""


def render_setup_nsi(
    stage_dir: Path,
    output_exe: Path,
    version: str,
    build: int,
    icon: Path | None = None,
) -> str:
    icon_line = f'Icon "{nsis_escape(icon)}"' if icon else ""
    esc_stage = nsis_escape(stage_dir)
    esc_ver = nsis_escape(version)
    max_iters = int((SETUP_WAIT_TIMEOUT_S * 1000) / POLL_INTERVAL_MS)
    helper_iter = int((RESIDUAL_HELPER_DELAY_S * 1000) / POLL_INTERVAL_MS)
    managed_entries, subdirs = collect_managed_entries(stage_dir) if stage_dir.is_dir() else (
        [(name, "0" * 64) for name in MANAGED_TOP_FILES],
        [LICENSE_SUBDIR, "Licenses"],
    )
    # Write order: binaries + licenses first, .invar-build-id last.
    ordered_entries = [e for e in managed_entries if e[0] != ".invar-build-id"] + [
        e for e in managed_entries if e[0] == ".invar-build-id"
    ]

    # Stage 1: unpack payload ONLY into $PLUGINSDIR\payload\ (never straight into $INSTDIR).
    unpack_lines = []
    for rel, _ in ordered_entries:
        parent = rel.rsplit("\\", 1)[0] if "\\" in rel else ""
        if parent:
            unpack_lines.append(f'  SetOutPath "$PLUGINSDIR\\payload\\{parent}"')
        else:
            unpack_lines.append('  SetOutPath "$PLUGINSDIR\\payload"')
        unpack_lines.append(f'  File "{esc_stage}\\{rel}"')

    # Precheck ownership BEFORE touching any process or file.
    ownership_lines = []
    for rel, _digest in ordered_entries:
        key = nsis_escape(rel)
        if rel == "Kitebar.exe":
            legacy_check = """
      StrCpy $ArgPath "$INSTDIR\\Kitebar.exe"
      Call ReadKitebarBinaryBuild
      ${If} $RetMatch == "1"
        StrCpy $R7 "1"
      ${EndIf}"""
        elif rel == ".invar-build-id":
            legacy_check = """
      ${If} ${FileExists} "$INSTDIR\\Kitebar.exe"
        StrCpy $ArgPath "$INSTDIR\\Kitebar.exe"
        Call ReadKitebarBinaryBuild
        ${If} $RetMatch == "1"
          StrCpy $R5 $RetBuild
          StrCpy $ArgPath "$INSTDIR\\.invar-build-id"
          Call ReadLegacyBuildId
          ${If} $RetStatus == "MISSING"
            StrCpy $R7 "1"
          ${ElseIf} $RetStatus == "OK"
          ${AndIf} $RetBuild == $R5
            StrCpy $R7 "1"
          ${EndIf}
        ${EndIf}
      ${EndIf}"""
        else:
            legacy_check = ""
        ownership_lines.append(f"""
  StrCpy $ArgPath "$INSTDIR\\{rel}"
  Call CheckIsDirectory
  ${{If}} $RetMatch == "1"
    Call ReleaseDirMutex
    SetErrorLevel 5
    Abort "Target path is a directory: {key}"
  ${{EndIf}}
  ${{If}} ${{FileExists}} "$INSTDIR\\{rel}"
    ClearErrors
    WriteINIStr "$PLUGINSDIR\\tx.ini" "existed" "{key}" "1"
    ${{If}} ${{Errors}}
      Call ReleaseDirMutex
      SetErrorLevel 2
      Abort "Failed to record transaction state."
    ${{EndIf}}
    StrCpy $R7 "0"
    ${{If}} $ManifestValid == "1"
      ReadINIStr $R6 "$INSTDIR\\{MANIFEST_NAME}" "files" "{key}"
      ${{If}} $R6 != ""
        StrCpy $ArgPath "$INSTDIR\\{rel}"
        Call FileSha256
        ${{If}} $RetStatus == "OK"
        ${{AndIf}} $RetHash == $R6
          StrCpy $R7 "1"
        ${{EndIf}}
      ${{EndIf}}
    ${{Else}}{legacy_check}
    ${{EndIf}}
    ${{If}} $R7 != "1"
      Call ReleaseDirMutex
      SetErrorLevel 5
      Abort "Refusing to overwrite unrecognized existing file: {key}"
    ${{EndIf}}
  ${{EndIf}}""")

    # Legacy official invar-updater.exe whitelist check (P2-4).
    legacy_updater_checks = "\n".join(
        f'          ${{OrIf}} $RetHash == "{h}"' for h in LEGACY_KITEBAR_UPDATER_SHA256S[1:]
    )

    # Recheck existed=0 paths are still absent AND existed=1 ownership still holds after waiting for PID / file locks.
    recheck_absent_lines = []
    for rel, _ in ordered_entries:
        key = nsis_escape(rel)
        if rel == "Kitebar.exe":
            recheck_legacy = """
        StrCpy $ArgPath "$INSTDIR\\Kitebar.exe"
        Call ReadKitebarBinaryBuild
        ${If} $RetMatch == "1"
          StrCpy $R7 "1"
        ${EndIf}"""
        elif rel == ".invar-build-id":
            recheck_legacy = """
        ${If} ${FileExists} "$INSTDIR\\Kitebar.exe"
          StrCpy $ArgPath "$INSTDIR\\Kitebar.exe"
          Call ReadKitebarBinaryBuild
          ${If} $RetMatch == "1"
            StrCpy $R5 $RetBuild
            StrCpy $ArgPath "$INSTDIR\\.invar-build-id"
            Call ReadLegacyBuildId
            ${If} $RetStatus == "MISSING"
              StrCpy $R7 "1"
            ${ElseIf} $RetStatus == "OK"
            ${AndIf} $RetBuild == $R5
              StrCpy $R7 "1"
            ${EndIf}
          ${EndIf}
        ${EndIf}"""
        else:
            recheck_legacy = ""
        recheck_absent_lines.append(f"""
  ReadINIStr $R6 "$PLUGINSDIR\\tx.ini" "existed" "{key}"
  ${{If}} $R6 != "1"
    ${{If}} ${{FileExists}} "$INSTDIR\\{rel}"
      Call ReleaseDirMutex
      SetErrorLevel 5
      Abort "Unexpected file appeared during update wait: {key}"
    ${{EndIf}}
  ${{Else}}
    StrCpy $R7 "0"
    ${{If}} $ManifestValid == "1"
      ReadINIStr $R6 "$INSTDIR\\{MANIFEST_NAME}" "files" "{key}"
      ${{If}} $R6 != ""
        StrCpy $ArgPath "$INSTDIR\\{rel}"
        Call FileSha256
        ${{If}} $RetStatus == "OK"
        ${{AndIf}} $RetHash == $R6
          StrCpy $R7 "1"
        ${{EndIf}}
      ${{EndIf}}
    ${{Else}}{recheck_legacy}
    ${{EndIf}}
    ${{If}} $R7 != "1"
      Call ReleaseDirMutex
      SetErrorLevel 5
      Abort "Existing file ownership changed during update wait: {key}"
    ${{EndIf}}
  ${{EndIf}}""")
    # Re-verify manifest, legacy updater, and shortcut ownership after wait.
    recheck_absent_lines.append(f"""
  ${{If}} $ManifestValid == "1"
    StrCpy $ArgPath "$INSTDIR\\{MANIFEST_NAME}"
    StrCpy $ArgExpected "$INSTDIR"
    Call CheckManifestOwned
    ${{If}} $RetMatch != "1"
      Call ReleaseDirMutex
      SetErrorLevel 5
      Abort "Manifest ownership changed during update wait."
    ${{EndIf}}
  ${{Else}}
    ${{If}} ${{FileExists}} "$INSTDIR\\{MANIFEST_NAME}"
      Call ReleaseDirMutex
      SetErrorLevel 5
      Abort "Unexpected {MANIFEST_NAME} appeared during update wait."
    ${{EndIf}}
  ${{EndIf}}
  ${{If}} $RetireLegacyUpdater == "1"
    StrCpy $R7 "0"
    ${{If}} ${{FileExists}} "$INSTDIR\\Kitebar.exe"
    ${{AndIf}} ${{FileExists}} "$INSTDIR\\{LEGACY_UPDATER_NAME}"
      StrCpy $ArgPath "$INSTDIR\\Kitebar.exe"
      Call ReadKitebarBinaryBuild
      ${{If}} $RetMatch == "1"
        StrCpy $ArgPath "$INSTDIR\\{LEGACY_UPDATER_NAME}"
        Call FileSha256
        ${{If}} $RetStatus == "OK"
          ${{If}} $RetHash == "{LEGACY_KITEBAR_UPDATER_SHA256S[0]}"
{legacy_updater_checks}
            StrCpy $R7 "1"
          ${{EndIf}}
        ${{EndIf}}
      ${{EndIf}}
    ${{EndIf}}
    ${{If}} $R7 != "1"
      Call ReleaseDirMutex
      SetErrorLevel 5
      Abort "Legacy {LEGACY_UPDATER_NAME} changed during update wait."
    ${{EndIf}}
  ${{EndIf}}
  ${{If}} $ShortcutAction == "overwrite"
    StrCpy $R7 "0"
    ${{If}} ${{FileExists}} "$SMPROGRAMS\\{SHORTCUT_NAME}"
      StrCpy $ArgPath "$SMPROGRAMS\\{SHORTCUT_NAME}"
      StrCpy $ArgExpected "$INSTDIR\\Kitebar.exe"
      Call ShortcutMatchesTarget
      ${{If}} $RetMatch == "1"
        StrCpy $R7 "1"
      ${{Else}}
        ReadRegStr $R0 HKCU "{UNINSTALL_REG_KEY}" "InstallLocation"
        ${{If}} $R0 != ""
          StrCpy $ArgPath $R0
          Call NormalizeLongPath
          StrCpy $ArgPath "$SMPROGRAMS\\{SHORTCUT_NAME}"
          StrCpy $ArgExpected "$RetPath\\Kitebar.exe"
          Call ShortcutMatchesTarget
          ${{If}} $RetMatch == "1"
            StrCpy $R7 "1"
          ${{EndIf}}
        ${{EndIf}}
      ${{EndIf}}
    ${{EndIf}}
    ${{If}} $R7 != "1"
      Call ReleaseDirMutex
      SetErrorLevel 5
      Abort "Shortcut ownership changed during update wait."
    ${{EndIf}}
  ${{EndIf}}""")

    # Lock check on ALL existing managed files + manifest + legacy official updater if retiring.
    lock_check_lines = []
    for rel, _ in ordered_entries:
        lock_check_lines.append(f"""
  StrCpy $ArgPath "$INSTDIR\\{rel}"
  Call CheckFileLocked
  ${{If}} $RetMatch == "1"
    StrCpy $AnyLocked "1"
    Goto CheckAnyInstallFileLocked_done
  ${{EndIf}}""")
    lock_check_lines.append(f"""
  StrCpy $ArgPath "$INSTDIR\\{MANIFEST_NAME}"
  Call CheckFileLocked
  ${{If}} $RetMatch == "1"
    StrCpy $AnyLocked "1"
    Goto CheckAnyInstallFileLocked_done
  ${{EndIf}}
  ${{If}} $RetireLegacyUpdater == "1"
    StrCpy $ArgPath "$INSTDIR\\{LEGACY_UPDATER_NAME}"
    Call CheckFileLocked
    ${{If}} $RetMatch == "1"
      StrCpy $AnyLocked "1"
    ${{EndIf}}
  ${{EndIf}}""")

    legacy_updater_block = f"""
  StrCpy $RetireLegacyUpdater "0"
  ${{If}} $ManifestValid == "0"
  ${{AndIf}} ${{FileExists}} "$INSTDIR\\Kitebar.exe"
  ${{AndIf}} ${{FileExists}} "$INSTDIR\\{LEGACY_UPDATER_NAME}"
    StrCpy $ArgPath "$INSTDIR\\Kitebar.exe"
    Call ReadKitebarBinaryBuild
    ${{If}} $RetMatch == "1"
      StrCpy $ArgPath "$INSTDIR\\{LEGACY_UPDATER_NAME}"
      Call FileSha256
      ${{If}} $RetStatus == "OK"
        ${{If}} $RetHash == "{LEGACY_KITEBAR_UPDATER_SHA256S[0]}"
{legacy_updater_checks}
          StrCpy $RetireLegacyUpdater "1"
        ${{EndIf}}
      ${{EndIf}}
    ${{EndIf}}
  ${{EndIf}}"""

    # Stage 4: backup existed=1 files, manifest, legacy updater, shortcut, and Uninstall registry.
    backup_lines = []
    for idx, (rel, _) in enumerate(ordered_entries):
        key = nsis_escape(rel)
        backup_lines.append(f"""
  ReadINIStr $R6 "$PLUGINSDIR\\tx.ini" "existed" "{key}"
  ${{If}} $R6 == "1"
    System::Call 'kernel32::CopyFileW(t "$INSTDIR\\{rel}", t "$BackupDir\\f{idx}.bak", i 1) i .r0'
    ${{If}} $0 == 0
      Goto BackupFailed
    ${{EndIf}}
    ClearErrors
    WriteINIStr "$PLUGINSDIR\\tx.ini" "backed" "{key}" "f{idx}.bak"
    ${{If}} ${{Errors}}
      Goto BackupFailed
    ${{EndIf}}
  ${{EndIf}}""")
    backup_lines.append(f"""
  ${{If}} ${{FileExists}} "$INSTDIR\\{MANIFEST_NAME}"
    System::Call 'kernel32::CopyFileW(t "$INSTDIR\\{MANIFEST_NAME}", t "$BackupDir\\manifest.bak", i 1) i .r0'
    ${{If}} $0 == 0
      Goto BackupFailed
    ${{EndIf}}
    ClearErrors
    WriteINIStr "$PLUGINSDIR\\tx.ini" "backed" "manifest" "manifest.bak"
    ${{If}} ${{Errors}}
      Goto BackupFailed
    ${{EndIf}}
  ${{EndIf}}
  ${{If}} $RetireLegacyUpdater == "1"
    System::Call 'kernel32::CopyFileW(t "$INSTDIR\\{LEGACY_UPDATER_NAME}", t "$BackupDir\\legacy-updater.bak", i 1) i .r0'
    ${{If}} $0 == 0
      Goto BackupFailed
    ${{EndIf}}
    ClearErrors
    WriteINIStr "$PLUGINSDIR\\tx.ini" "backed" "legacy_updater" "legacy-updater.bak"
    ${{If}} ${{Errors}}
      Goto BackupFailed
    ${{EndIf}}
  ${{EndIf}}""")

    # Backup Uninstall registry values into $BackupDir\regbak.ini (UTF-16LE, retained on failed rollback).
    reg_backup_lines = [
        '  StrCpy $ArgPath "$BackupDir\\regbak.ini"',
        '  Call EnsureUtf16File',
        '  ${If} $RetStatus == "ERR"',
        '    Goto BackupFailed',
        '  ${EndIf}',
        '  StrCpy $RegExisted "0"',
        f'  System::Call \'advapi32::RegOpenKeyExW(p 0x80000001, t "{UNINSTALL_REG_KEY}", i 0, i 0x20019, *p 0 .r1) i .r0\'',
        '  ${If} $0 == 0',
        '    StrCpy $RegExisted "1"',
        '    System::Call \'advapi32::RegCloseKey(p r1)\'',
        '    ClearErrors',
        '    WriteINIStr "$BackupDir\\regbak.ini" "meta" "existed" "1"',
        '    ${If} ${Errors}',
        '      Goto BackupFailed',
        '    ${EndIf}',
    ]
    for name in UNINSTALL_REG_STR_VALUES:
        reg_backup_lines.extend([
            '    ClearErrors',
            f'    ReadRegStr $R0 HKCU "{UNINSTALL_REG_KEY}" "{name}"',
            '    ${IfNot} ${Errors}',
            '      ClearErrors',
            # Prefix with ':' so GetPrivateProfileStringW never strips outer quotes or whitespace.
            f'      WriteINIStr "$BackupDir\\regbak.ini" "str" "{name}" ":$R0"',
            '      ${If} ${Errors}',
            '        Goto BackupFailed',
            '      ${EndIf}',
            '    ${EndIf}',
        ])
    for name in UNINSTALL_REG_DWORD_VALUES:
        reg_backup_lines.extend([
            '    ClearErrors',
            f'    ReadRegDWORD $R0 HKCU "{UNINSTALL_REG_KEY}" "{name}"',
            '    ${IfNot} ${Errors}',
            '      ClearErrors',
            f'      WriteINIStr "$BackupDir\\regbak.ini" "dword" "{name}" "$R0"',
            '      ${If} ${Errors}',
            '        Goto BackupFailed',
            '      ${EndIf}',
            '    ${EndIf}',
        ])
    reg_backup_lines.append('  ${EndIf}')

    # Stage 5: create dirs and write via explicit CopyFileW checking every return code.
    create_dirs_lines = []
    for d in reversed(subdirs):
        dkey = nsis_escape(d)
        create_dirs_lines.append(f"""
  StrCpy $R5 "0"
  ${{If}} $ManifestValid == "1"
    ReadINIStr $R6 "$INSTDIR\\{MANIFEST_NAME}" "dirs" "{dkey}"
    ${{If}} $R6 == "1"
      StrCpy $R5 "1"
    ${{EndIf}}
  ${{EndIf}}
  ${{IfNot}} ${{FileExists}} "$INSTDIR\\{d}\\*.*"
    CreateDirectory "$INSTDIR\\{d}"
    ClearErrors
    WriteINIStr "$PLUGINSDIR\\tx.ini" "newdir" "{dkey}" "1"
    ${{If}} ${{Errors}}
      Goto Rollback
    ${{EndIf}}
    StrCpy $R5 "1"
  ${{EndIf}}
  ClearErrors
  WriteINIStr "$PLUGINSDIR\\tx.ini" "owndir" "{dkey}" "$R5"
  ${{If}} ${{Errors}}
    Goto Rollback
  ${{EndIf}}""")

    copy_lines = []
    for rel, _ in ordered_entries:
        key = nsis_escape(rel)
        copy_lines.append(f"""
  ReadINIStr $R6 "$PLUGINSDIR\\tx.ini" "existed" "{key}"
  ${{If}} $R6 == "1"
    ClearErrors
    WriteINIStr "$PLUGINSDIR\\tx.ini" "touched" "{key}" "1"
    ${{If}} ${{Errors}}
      Goto Rollback
    ${{EndIf}}
    System::Call 'kernel32::CopyFileW(t "$PLUGINSDIR\\payload\\{rel}", t "$INSTDIR\\{rel}", i 0) i .r0'
    ${{If}} $0 == 0
      Goto Rollback
    ${{EndIf}}
  ${{Else}}
    System::Call 'kernel32::CopyFileW(t "$PLUGINSDIR\\payload\\{rel}", t "$INSTDIR\\{rel}", i 1) i .r0'
    ${{If}} $0 == 0
      Goto Rollback
    ${{EndIf}}
    ClearErrors
    WriteINIStr "$PLUGINSDIR\\tx.ini" "created" "{key}" "1"
    ${{If}} ${{Errors}}
      System::Call 'kernel32::DeleteFileW(t "$INSTDIR\\{rel}")'
      Goto Rollback
    ${{EndIf}}
  ${{EndIf}}""")

    manifest_write_lines = [
        f'  WriteINIStr "$INSTDIR\\{MANIFEST_NAME}" "install" "product" "{APP_ID}"',
        f'  WriteINIStr "$INSTDIR\\{MANIFEST_NAME}" "install" "dir" "$INSTDIR"',
        f'  WriteINIStr "$INSTDIR\\{MANIFEST_NAME}" "install" "build" "{build}"',
    ]
    for rel, digest in ordered_entries:
        manifest_write_lines.append(
            f'  WriteINIStr "$INSTDIR\\{MANIFEST_NAME}" "files" "{nsis_escape(rel)}" "{digest}"'
        )
    for d in subdirs:
        dkey = nsis_escape(d)
        manifest_write_lines.extend([
            f'  ReadINIStr $R5 "$PLUGINSDIR\\tx.ini" "owndir" "{dkey}"',
            f'  WriteINIStr "$INSTDIR\\{MANIFEST_NAME}" "dirs" "{dkey}" "$R5"',
        ])

    # Pre-initialize tx.ini keys with explicit sentinels so ReadINIStr never sets Errors for normal absent states.
    init_tx_lines = []
    for rel, _ in ordered_entries:
        key = nsis_escape(rel)
        init_tx_lines.extend([
            f'  WriteINIStr "$PLUGINSDIR\\tx.ini" "backed" "{key}" "-"',
            f'  WriteINIStr "$PLUGINSDIR\\tx.ini" "created" "{key}" "0"',
            f'  WriteINIStr "$PLUGINSDIR\\tx.ini" "touched" "{key}" "0"',
        ])
    for extra in ("manifest", "shortcut"):
        init_tx_lines.extend([
            f'  WriteINIStr "$PLUGINSDIR\\tx.ini" "backed" "{extra}" "-"',
            f'  WriteINIStr "$PLUGINSDIR\\tx.ini" "created" "{extra}" "0"',
            f'  WriteINIStr "$PLUGINSDIR\\tx.ini" "touched" "{extra}" "0"',
        ])
    init_tx_lines.extend([
        '  WriteINIStr "$PLUGINSDIR\\tx.ini" "backed" "legacy_updater" "-"',
        '  WriteINIStr "$PLUGINSDIR\\tx.ini" "touched" "legacy_updater" "0"',
    ])

    rollback_lines = []
    for rel, _ in reversed(ordered_entries):
        key = nsis_escape(rel)
        rollback_lines.append(f"""
  ClearErrors
  ReadINIStr $R7 "$PLUGINSDIR\\tx.ini" "backed" "{key}"
  ${{If}} ${{Errors}}
    StrCpy $RollbackFailed "1"
  ${{ElseIf}} $R7 != ""
  ${{AndIf}} $R7 != "-"
    ClearErrors
    ReadINIStr $R6 "$PLUGINSDIR\\tx.ini" "touched" "{key}"
    ${{If}} ${{Errors}}
      StrCpy $RollbackFailed "1"
    ${{ElseIf}} $R6 == "1"
      System::Call 'kernel32::CopyFileW(t "$BackupDir\\$R7", t "$INSTDIR\\{rel}", i 0) i .r0'
      ${{If}} $0 == 0
        StrCpy $RollbackFailed "1"
      ${{EndIf}}
    ${{EndIf}}
  ${{Else}}
    ClearErrors
    ReadINIStr $R6 "$PLUGINSDIR\\tx.ini" "created" "{key}"
    ${{If}} ${{Errors}}
      StrCpy $RollbackFailed "1"
    ${{ElseIf}} $R6 == "1"
      System::Call 'kernel32::DeleteFileW(t "$INSTDIR\\{rel}") i .r0'
      ${{If}} $0 == 0
        StrCpy $RollbackFailed "1"
      ${{EndIf}}
    ${{EndIf}}
  ${{EndIf}}""")

    rollback_lines.append(f"""
  ClearErrors
  ReadINIStr $R6 "$PLUGINSDIR\\tx.ini" "touched" "legacy_updater"
  ${{If}} ${{Errors}}
    StrCpy $RollbackFailed "1"
  ${{ElseIf}} $R6 == "1"
    ClearErrors
    ReadINIStr $R7 "$PLUGINSDIR\\tx.ini" "backed" "legacy_updater"
    ${{If}} ${{Errors}}
      StrCpy $RollbackFailed "1"
    ${{ElseIf}} $R7 != ""
    ${{AndIf}} $R7 != "-"
      System::Call 'kernel32::CopyFileW(t "$BackupDir\\$R7", t "$INSTDIR\\{LEGACY_UPDATER_NAME}", i 0) i .r0'
      ${{If}} $0 == 0
        StrCpy $RollbackFailed "1"
      ${{EndIf}}
    ${{EndIf}}
  ${{EndIf}}
  ClearErrors
  ReadINIStr $R7 "$PLUGINSDIR\\tx.ini" "backed" "manifest"
  ${{If}} ${{Errors}}
    StrCpy $RollbackFailed "1"
  ${{ElseIf}} $R7 != ""
  ${{AndIf}} $R7 != "-"
    ClearErrors
    ReadINIStr $R6 "$PLUGINSDIR\\tx.ini" "touched" "manifest"
    ${{If}} ${{Errors}}
      StrCpy $RollbackFailed "1"
    ${{ElseIf}} $R6 == "1"
      System::Call 'kernel32::CopyFileW(t "$BackupDir\\$R7", t "$INSTDIR\\{MANIFEST_NAME}", i 0) i .r0'
      ${{If}} $0 == 0
        StrCpy $RollbackFailed "1"
      ${{EndIf}}
    ${{EndIf}}
  ${{Else}}
    ClearErrors
    ReadINIStr $R6 "$PLUGINSDIR\\tx.ini" "created" "manifest"
    ${{If}} ${{Errors}}
      StrCpy $RollbackFailed "1"
    ${{ElseIf}} $R6 == "1"
      System::Call 'kernel32::DeleteFileW(t "$INSTDIR\\{MANIFEST_NAME}") i .r0'
      ${{If}} $0 == 0
        StrCpy $RollbackFailed "1"
      ${{EndIf}}
    ${{EndIf}}
  ${{EndIf}}
  ClearErrors
  ReadINIStr $R7 "$PLUGINSDIR\\tx.ini" "backed" "shortcut"
  ${{If}} ${{Errors}}
    StrCpy $RollbackFailed "1"
  ${{ElseIf}} $R7 != ""
  ${{AndIf}} $R7 != "-"
    ClearErrors
    ReadINIStr $R6 "$PLUGINSDIR\\tx.ini" "touched" "shortcut"
    ${{If}} ${{Errors}}
      StrCpy $RollbackFailed "1"
    ${{ElseIf}} $R6 == "1"
      System::Call 'kernel32::CopyFileW(t "$BackupDir\\$R7", t "$SMPROGRAMS\\{SHORTCUT_NAME}", i 0) i .r0'
      ${{If}} $0 == 0
        StrCpy $RollbackFailed "1"
      ${{EndIf}}
    ${{EndIf}}
  ${{Else}}
    ClearErrors
    ReadINIStr $R6 "$PLUGINSDIR\\tx.ini" "created" "shortcut"
    ${{If}} ${{Errors}}
      StrCpy $RollbackFailed "1"
    ${{ElseIf}} $R6 == "1"
      System::Call 'kernel32::DeleteFileW(t "$SMPROGRAMS\\{SHORTCUT_NAME}") i .r0'
      ${{If}} $0 == 0
        StrCpy $RollbackFailed "1"
      ${{EndIf}}
    ${{EndIf}}
  ${{EndIf}}""")

    # Rollback Uninstall registry using pure in-memory $RegWrittenCount (1..8).
    reg_restore_lines = [
        '  ${If} $RegWrittenCount > 0',
        '    ${If} $RegExisted == "1"',
    ]
    for idx, name in enumerate(UNINSTALL_REG_STR_VALUES, start=1):
        reg_restore_lines.extend([
            f'      ${{If}} $RegWrittenCount >= {idx}',
            f'        ReadINIStr $R7 "$BackupDir\\regbak.ini" "str" "{name}"',
            '        ${If} $R7 != ""',
            '          StrCpy $R7 $R7 "" 1',
            '          ClearErrors',
            f'          WriteRegStr HKCU "{UNINSTALL_REG_KEY}" "{name}" "$R7"',
            '          ${If} ${Errors}',
            '            StrCpy $RollbackFailed "1"',
            '          ${EndIf}',
            '        ${Else}',
            '          ClearErrors',
            f'          DeleteRegValue HKCU "{UNINSTALL_REG_KEY}" "{name}"',
            '          ${If} ${Errors}',
            '            StrCpy $RollbackFailed "1"',
            '          ${EndIf}',
            '        ${EndIf}',
            '      ${EndIf}',
        ])
    for idx, name in enumerate(UNINSTALL_REG_DWORD_VALUES, start=len(UNINSTALL_REG_STR_VALUES) + 1):
        reg_restore_lines.extend([
            f'      ${{If}} $RegWrittenCount >= {idx}',
            f'        ReadINIStr $R7 "$BackupDir\\regbak.ini" "dword" "{name}"',
            '        ${If} $R7 != ""',
            '          ClearErrors',
            f'          WriteRegDWORD HKCU "{UNINSTALL_REG_KEY}" "{name}" "$R7"',
            '          ${If} ${Errors}',
            '            StrCpy $RollbackFailed "1"',
            '          ${EndIf}',
            '        ${Else}',
            '          ClearErrors',
            f'          DeleteRegValue HKCU "{UNINSTALL_REG_KEY}" "{name}"',
            '          ${If} ${Errors}',
            '            StrCpy $RollbackFailed "1"',
            '          ${EndIf}',
            '        ${EndIf}',
            '      ${EndIf}',
        ])
    reg_restore_lines.extend([
        '    ${Else}',
    ])
    for idx, name in enumerate(UNINSTALL_REG_STR_VALUES + UNINSTALL_REG_DWORD_VALUES, start=1):
        reg_restore_lines.extend([
            f'      ${{If}} $RegWrittenCount >= {idx}',
            '        ClearErrors',
            f'        DeleteRegValue HKCU "{UNINSTALL_REG_KEY}" "{name}"',
            '        ${If} ${Errors}',
            '          StrCpy $RollbackFailed "1"',
            '        ${EndIf}',
            '      ${EndIf}',
        ])
    reg_restore_lines.extend([
        '      ClearErrors',
        f'      DeleteRegKey /ifempty HKCU "{UNINSTALL_REG_KEY}"',
        '      ${If} ${Errors}',
        '        StrCpy $RollbackFailed "1"',
        '      ${EndIf}',
        '    ${EndIf}',
        '  ${EndIf}',
    ])

    rollback_lines.append("\n" + "\n".join(reg_restore_lines))
    rollback_lines.append('\n  SetOutPath "$TEMP"')
    for d in subdirs:
        rollback_lines.append(f"""
  ReadINIStr $R6 "$PLUGINSDIR\\tx.ini" "newdir" "{nsis_escape(d)}"
  ${{If}} $R6 == "1"
    RMDir "$INSTDIR\\{d}"
  ${{EndIf}}""")

    cleanup_bak_lines = []
    for rel, _ in ordered_entries:
        key = nsis_escape(rel)
        cleanup_bak_lines.append(f"""
  ReadINIStr $R7 "$PLUGINSDIR\\tx.ini" "backed" "{key}"
  ${{If}} $R7 != ""
  ${{AndIf}} $R7 != "-"
    System::Call 'kernel32::DeleteFileW(t "$BackupDir\\$R7")'
  ${{EndIf}}""")
    for extra in ("manifest", "legacy_updater", "shortcut"):
        cleanup_bak_lines.append(f"""
  ReadINIStr $R7 "$PLUGINSDIR\\tx.ini" "backed" "{extra}"
  ${{If}} $R7 != ""
  ${{AndIf}} $R7 != "-"
    System::Call 'kernel32::DeleteFileW(t "$BackupDir\\$R7")'
  ${{EndIf}}""")
    cleanup_bak_lines.append('\n  System::Call \'kernel32::DeleteFileW(t "$BackupDir\\regbak.ini")\'')
    cleanup_bak_lines.append('\n  RMDir "$BackupDir"')

    return f"""Unicode true
SetCompressor /SOLID lzma
RequestExecutionLevel user
AllowSkipFiles off
SetOverwrite on
AutoCloseWindow true
ShowInstDetails nevershow
Name "{APP_DISPLAY_NAME}"
OutFile "{nsis_escape(output_exe)}"
InstallDir "$LOCALAPPDATA\\{DEFAULT_INSTALL_SUBDIR}"
InstallDirRegKey HKCU "{UNINSTALL_REG_KEY}" "InstallLocation"
{icon_line}
!include "LogicLib.nsh"
{_version_info_block(version, "Kitebar Setup")}

Var FlagsPart
Var RawDir
Var ExplicitDir
Var IsUpdated
Var ForceRun
Var WaitPid
Var LockIter
Var AnyLocked
Var BackupDir
Var ManifestValid
Var RollbackFailed
Var RetireLegacyUpdater
Var ShortcutAction
Var RegExisted
Var RegWrittenCount
Var OriginalTrustedExe
{_nsis_abi_vars()}

; One-click interactive install (no directory wizard page).
Page instfiles

{_nsis_common_helpers(prefix="", include_is_dir=True)}
{_nsis_kitebar_identity_helpers()}
{_nsis_cmdline_parser()}

Function WaitForTargetPid
  ; Open with minimal PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE (0x00101000) first.
  Push $1
  Push $2
  Push $R0
  ${{If}} $WaitPid == ""
    Goto WaitForTargetPid_done
  ${{EndIf}}
  System::Call 'kernel32::OpenProcess(i 0x00101000, i 0, i $WaitPid) p .R0'
  ${{If}} $R0 == 0
    Goto WaitForTargetPid_done
  ${{EndIf}}
  StrCpy $ArgHandle $R0
  StrCpy $ArgExpected "$INSTDIR\\Kitebar.exe"
  Call QueryImageMatches
  ${{If}} $RetMatch == "1"
    System::Call 'kernel32::WaitForSingleObject(p R0, i {WAIT_PID_TIMEOUT_MS}) i .r1'
    System::Call 'kernel32::CloseHandle(p R0)'
    ${{If}} $1 == 0
      Goto WaitForTargetPid_done
    ${{EndIf}}
    ${{If}} $1 == 258
      ; WAIT_TIMEOUT: reopen with TERMINATE and re-verify image path (defend against PID reuse).
      System::Call 'kernel32::OpenProcess(i 0x00101001, i 0, i $WaitPid) p .R0'
      ${{If}} $R0 == 0
        Call ReleaseDirMutex
        SetErrorLevel 2
        Abort "Timed out waiting for Kitebar.exe to exit."
      ${{EndIf}}
      StrCpy $ArgHandle $R0
      StrCpy $ArgExpected "$INSTDIR\\Kitebar.exe"
      Call QueryImageMatches
      ${{If}} $RetMatch == "1"
        System::Call 'kernel32::TerminateProcess(p R0, i 1) i .r2'
        ${{If}} $2 == 0
          System::Call 'kernel32::CloseHandle(p R0)'
          Call ReleaseDirMutex
          SetErrorLevel 2
          Abort "Failed to terminate timed-out Kitebar.exe."
        ${{EndIf}}
        System::Call 'kernel32::WaitForSingleObject(p R0, i {WAIT_TERMINATE_TIMEOUT_MS}) i .r2'
        ${{If}} $2 != 0
          System::Call 'kernel32::CloseHandle(p R0)'
          Call ReleaseDirMutex
          SetErrorLevel 2
          Abort "Kitebar.exe did not exit after termination."
        ${{EndIf}}
      ${{EndIf}}
      System::Call 'kernel32::CloseHandle(p R0)'
      Goto WaitForTargetPid_done
    ${{EndIf}}
    Call ReleaseDirMutex
    SetErrorLevel 2
    Abort "Failed waiting for target Kitebar.exe PID."
  ${{EndIf}}
  System::Call 'kernel32::CloseHandle(p R0)'
WaitForTargetPid_done:
  Pop $R0
  Pop $2
  Pop $1
FunctionEnd

Function CheckAnyInstallFileLocked
  StrCpy $AnyLocked "0"
{"".join(lock_check_lines)}
CheckAnyInstallFileLocked_done:
FunctionEnd

Function .onInit
  StrCpy $IsUpdated "0"
  StrCpy $ForceRun "0"
  StrCpy $WaitPid ""
  StrCpy $MutexHandle 0
  Call ParseRawCommandLine

  StrCpy $ArgNeedle "--updated"
  Call HasFlagInFlags
  ${{If}} $RetMatch == "1"
    StrCpy $IsUpdated "1"
  ${{EndIf}}

  StrCpy $ArgNeedle "--force-run"
  Call HasFlagInFlags
  ${{If}} $RetMatch == "1"
    StrCpy $ForceRun "1"
  ${{EndIf}}

  Call ParseWaitPidInFlags
FunctionEnd

Function CleanupBackupFiles
  Push $R7
{"".join(cleanup_bak_lines)}
  Pop $R7
FunctionEnd

Section "Install"
  ; Stage 1: unpack all payload files ONLY into $PLUGINSDIR\payload (never touch $INSTDIR yet).
  InitPluginsDir
{chr(10).join(unpack_lines)}
  Delete "$PLUGINSDIR\\tx.ini"
  StrCpy $ArgPath "$PLUGINSDIR\\tx.ini"
  Call EnsureUtf16File
  ${{If}} $RetStatus == "ERR"
    SetErrorLevel 2
    Abort "Failed to create transaction log."
  ${{EndIf}}
  ClearErrors
{chr(10).join(init_tx_lines)}
  ${{If}} ${{Errors}}
    SetErrorLevel 2
    Abort "Failed to initialize transaction log."
  ${{EndIf}}

  ; Normalize $INSTDIR to long path and acquire per-directory mutex.
  StrCpy $ArgPath "$INSTDIR"
  Call NormalizeLongPath
  StrCpy $INSTDIR $RetPath
  StrCpy $ArgPath "$INSTDIR"
  Call AcquireDirMutex

  ; Validate existing install manifest if present; NEVER downgrade an unowned manifest to legacy!
  StrCpy $ManifestValid "0"
  ${{If}} ${{FileExists}} "$INSTDIR\\{MANIFEST_NAME}"
    StrCpy $ArgPath "$INSTDIR\\{MANIFEST_NAME}"
    StrCpy $ArgExpected "$INSTDIR"
    Call CheckManifestOwned
    ${{If}} $RetMatch != "1"
      Call ReleaseDirMutex
      SetErrorLevel 5
      Abort "Existing {MANIFEST_NAME} is not owned by this Kitebar installation."
    ${{EndIf}}
    StrCpy $ManifestValid "1"
  ${{EndIf}}

  ; Track whether original trusted Kitebar.exe exists for safe relaunch on BackupFailed/Rollback.
  StrCpy $OriginalTrustedExe "0"
  ${{If}} ${{FileExists}} "$INSTDIR\\Kitebar.exe"
    StrCpy $ArgPath "$INSTDIR\\Kitebar.exe"
    Call ReadKitebarBinaryBuild
    ${{If}} $RetMatch == "1"
      StrCpy $OriginalTrustedExe "1"
    ${{EndIf}}
  ${{EndIf}}

  ; Ownership precheck BEFORE touching any running process or writing a single byte.
{"".join(ownership_lines)}

  ; Check whether legacy official invar-updater.exe should be cleanly retired (P2-4).
{legacy_updater_block}

  ; Determine shortcut ownership before modifying anything: "create", "overwrite", or "skip".
  StrCpy $ShortcutAction "create"
  ${{If}} ${{FileExists}} "$SMPROGRAMS\\{SHORTCUT_NAME}"
    StrCpy $ShortcutAction "skip"
    StrCpy $ArgPath "$SMPROGRAMS\\{SHORTCUT_NAME}"
    StrCpy $ArgExpected "$INSTDIR\\Kitebar.exe"
    Call ShortcutMatchesTarget
    ${{If}} $RetMatch == "1"
      StrCpy $ShortcutAction "overwrite"
    ${{Else}}
      ReadRegStr $R0 HKCU "{UNINSTALL_REG_KEY}" "InstallLocation"
      ${{If}} $R0 != ""
        StrCpy $ArgPath $R0
        Call NormalizeLongPath
        StrCpy $ArgPath "$SMPROGRAMS\\{SHORTCUT_NAME}"
        StrCpy $ArgExpected "$RetPath\\Kitebar.exe"
        Call ShortcutMatchesTarget
        ${{If}} $RetMatch == "1"
          StrCpy $ShortcutAction "overwrite"
        ${{EndIf}}
      ${{EndIf}}
    ${{EndIf}}
  ${{EndIf}}

  ; Stage 3: wait for target PID and release file locks.
  Call WaitForTargetPid

  ${{If}} $IsUpdated == "1"
    StrCpy $LockIter "0"
    ${{Do}}
      Call CheckAnyInstallFileLocked
      ${{If}} $AnyLocked == "0"
        ${{ExitDo}}
      ${{EndIf}}
      ${{If}} $LockIter >= {helper_iter}
        StrCpy $ArgName "Kitebar.exe"
        StrCpy $ArgExpected "$INSTDIR\\Kitebar.exe"
        StrCpy $ArgFlag "0"
        Call CountOrTerminateAtPath
        ${{If}} $RetCount == "0"
          StrCpy $ArgName "{UPDATER_NAME}"
          StrCpy $ArgExpected "$INSTDIR\\{UPDATER_NAME}"
          StrCpy $ArgFlag "1"
          Call CountOrTerminateAtPath
        ${{EndIf}}
      ${{EndIf}}
      IntOp $LockIter $LockIter + 1
      ${{If}} $LockIter >= {max_iters}
        Call ReleaseDirMutex
        ${{If}} $ForceRun == "1"
        ${{AndIf}} $OriginalTrustedExe == "1"
          SetOutPath "$INSTDIR"
          ClearErrors
          Exec '"$INSTDIR\\Kitebar.exe"'
        ${{EndIf}}
        SetErrorLevel 2
        Abort "Kitebar files are still in use after {SETUP_WAIT_TIMEOUT_S} seconds."
      ${{EndIf}}
      Sleep {POLL_INTERVAL_MS}
    ${{Loop}}
  ${{Else}}
    StrCpy $ArgName "Kitebar.exe"
    StrCpy $ArgExpected "$INSTDIR\\Kitebar.exe"
    StrCpy $ArgFlag "1"
    Call CountOrTerminateAtPath
    ${{If}} $RetCount < 0
      Call ReleaseDirMutex
      SetErrorLevel 2
      Abort "Failed to stop running Kitebar.exe."
    ${{EndIf}}
    StrCpy $ArgName "{UPDATER_NAME}"
    StrCpy $ArgExpected "$INSTDIR\\{UPDATER_NAME}"
    StrCpy $ArgFlag "1"
    Call CountOrTerminateAtPath
    ${{If}} $RetCount < 0
      Call ReleaseDirMutex
      SetErrorLevel 2
      Abort "Failed to stop running {UPDATER_NAME}."
    ${{EndIf}}
    Call CheckAnyInstallFileLocked
    ${{If}} $AnyLocked == "1"
      Call ReleaseDirMutex
      SetErrorLevel 2
      Abort "Kitebar files are still in use."
    ${{EndIf}}
  ${{EndIf}}

  ; Re-verify all originally absent targets are still absent after waiting for locks.
{"".join(recheck_absent_lines)}

  ; Stage 4: create exclusive temp backup directory and back up every existed=1 file, shortcut, and registry.
  System::Alloc 2048
  Pop $R5
  System::Call 'kernel32::GetTempPathW(i 1024, p R5) i .r0'
  ${{If}} $0 == 0
  ${{OrIf}} $0 >= 1024
    System::Free $R5
    Call ReleaseDirMutex
    SetErrorLevel 2
    Abort "Failed to resolve temp directory."
  ${{EndIf}}
  System::Call '*$R5(&t1023 .r1)'
  System::Call 'kernel32::GetTempFileNameW(t r1, t "kbk", i 0, p R5) i .r0'
  ${{If}} $0 == 0
    System::Free $R5
    Call ReleaseDirMutex
    SetErrorLevel 2
    Abort "Failed to allocate backup directory."
  ${{EndIf}}
  System::Call '*$R5(&t1023 .R0)'
  System::Free $R5
  StrCpy $BackupDir $R0
  System::Call 'kernel32::DeleteFileW(t "$BackupDir")'
  System::Call 'kernel32::CreateDirectoryW(t "$BackupDir", p 0) i .r0'
  ${{If}} $0 == 0
    Call ReleaseDirMutex
    SetErrorLevel 2
    Abort "Failed to create backup directory."
  ${{EndIf}}
{"".join(backup_lines)}
  ${{If}} $ShortcutAction == "overwrite"
    System::Call 'kernel32::CopyFileW(t "$SMPROGRAMS\\{SHORTCUT_NAME}", t "$BackupDir\\shortcut.bak", i 1) i .r0'
    ${{If}} $0 == 0
      Goto BackupFailed
    ${{EndIf}}
    ClearErrors
    WriteINIStr "$PLUGINSDIR\\tx.ini" "backed" "shortcut" "shortcut.bak"
    ${{If}} ${{Errors}}
      Goto BackupFailed
    ${{EndIf}}
  ${{EndIf}}
{chr(10).join(reg_backup_lines)}

  ; Stage 5: write all payload files via explicit CopyFileW, retire legacy official updater,
  ;          write UTF-16LE manifest (with readback check), shortcut, and registry.
  StrCpy $RollbackFailed "0"
  StrCpy $RegWrittenCount 0
  CreateDirectory "$INSTDIR"
{"".join(create_dirs_lines)}
{"".join(copy_lines)}

  ${{If}} $RetireLegacyUpdater == "1"
    ClearErrors
    WriteINIStr "$PLUGINSDIR\\tx.ini" "touched" "legacy_updater" "1"
    ${{If}} ${{Errors}}
      Goto Rollback
    ${{EndIf}}
    System::Call 'kernel32::DeleteFileW(t "$INSTDIR\\{LEGACY_UPDATER_NAME}") i .r0'
    ${{If}} $0 == 0
      Goto Rollback
    ${{EndIf}}
  ${{EndIf}}

  ${{If}} $ManifestValid == "0"
    StrCpy $ArgPath "$INSTDIR\\{MANIFEST_NAME}"
    Call EnsureUtf16File
    ${{If}} $RetStatus != "OK"
      Goto Rollback
    ${{EndIf}}
    ClearErrors
    WriteINIStr "$PLUGINSDIR\\tx.ini" "created" "manifest" "1"
    ${{If}} ${{Errors}}
      System::Call 'kernel32::DeleteFileW(t "$INSTDIR\\{MANIFEST_NAME}") i .r0'
      ${{If}} $0 == 0
        StrCpy $RollbackFailed "1"
      ${{EndIf}}
      Goto Rollback
    ${{EndIf}}
  ${{Else}}
    ClearErrors
    WriteINIStr "$PLUGINSDIR\\tx.ini" "touched" "manifest" "1"
    ${{If}} ${{Errors}}
      Goto Rollback
    ${{EndIf}}
  ${{EndIf}}
  ClearErrors
{chr(10).join(manifest_write_lines)}
  ${{If}} ${{Errors}}
    Goto Rollback
  ${{EndIf}}
  ; Verify manifest round-trips normalized $INSTDIR and product cleanly (Unicode/Chinese path safety).
  ReadINIStr $R0 "$INSTDIR\\{MANIFEST_NAME}" "install" "product"
  ReadINIStr $R1 "$INSTDIR\\{MANIFEST_NAME}" "install" "dir"
  ${{If}} $R0 != "{APP_ID}"
  ${{OrIf}} $R1 != $INSTDIR
    Goto Rollback
  ${{EndIf}}

  ${{If}} $ShortcutAction == "create"
    SetOutPath "$INSTDIR"
    ClearErrors
    CreateShortCut "$PLUGINSDIR\\shortcut.lnk" "$INSTDIR\\Kitebar.exe"
    ${{If}} ${{Errors}}
      Goto Rollback
    ${{EndIf}}
    System::Call 'kernel32::CopyFileW(t "$PLUGINSDIR\\shortcut.lnk", t "$SMPROGRAMS\\{SHORTCUT_NAME}", i 1) i .r0'
    ${{If}} $0 == 0
      Goto Rollback
    ${{EndIf}}
    ClearErrors
    WriteINIStr "$PLUGINSDIR\\tx.ini" "created" "shortcut" "1"
    ${{If}} ${{Errors}}
      System::Call 'kernel32::DeleteFileW(t "$SMPROGRAMS\\{SHORTCUT_NAME}")'
      Goto Rollback
    ${{EndIf}}
  ${{ElseIf}} $ShortcutAction == "overwrite"
    ClearErrors
    WriteINIStr "$PLUGINSDIR\\tx.ini" "touched" "shortcut" "1"
    ${{If}} ${{Errors}}
      Goto Rollback
    ${{EndIf}}
    SetOutPath "$INSTDIR"
    ClearErrors
    CreateShortCut "$SMPROGRAMS\\{SHORTCUT_NAME}" "$INSTDIR\\Kitebar.exe"
    ${{If}} ${{Errors}}
      Goto Rollback
    ${{EndIf}}
  ${{EndIf}}

  ClearErrors
  WriteRegStr HKCU "{UNINSTALL_REG_KEY}" "DisplayName" "{APP_DISPLAY_NAME}"
  ${{If}} ${{Errors}}
    Goto Rollback
  ${{EndIf}}
  StrCpy $RegWrittenCount 1
  ClearErrors
  WriteRegStr HKCU "{UNINSTALL_REG_KEY}" "DisplayIcon" "$INSTDIR\\Kitebar.exe"
  ${{If}} ${{Errors}}
    Goto Rollback
  ${{EndIf}}
  StrCpy $RegWrittenCount 2
  ClearErrors
  WriteRegStr HKCU "{UNINSTALL_REG_KEY}" "DisplayVersion" "{esc_ver}"
  ${{If}} ${{Errors}}
    Goto Rollback
  ${{EndIf}}
  StrCpy $RegWrittenCount 3
  ClearErrors
  WriteRegStr HKCU "{UNINSTALL_REG_KEY}" "Publisher" "{APP_PUBLISHER}"
  ${{If}} ${{Errors}}
    Goto Rollback
  ${{EndIf}}
  StrCpy $RegWrittenCount 4
  ClearErrors
  WriteRegStr HKCU "{UNINSTALL_REG_KEY}" "InstallLocation" "$INSTDIR"
  ${{If}} ${{Errors}}
    Goto Rollback
  ${{EndIf}}
  StrCpy $RegWrittenCount 5
  ClearErrors
  WriteRegStr HKCU "{UNINSTALL_REG_KEY}" "UninstallString" '"$INSTDIR\\{UNINSTALLER_NAME}"'
  ${{If}} ${{Errors}}
    Goto Rollback
  ${{EndIf}}
  StrCpy $RegWrittenCount 6
  ClearErrors
  WriteRegDWORD HKCU "{UNINSTALL_REG_KEY}" "NoModify" 1
  ${{If}} ${{Errors}}
    Goto Rollback
  ${{EndIf}}
  StrCpy $RegWrittenCount 7
  ClearErrors
  WriteRegDWORD HKCU "{UNINSTALL_REG_KEY}" "NoRepair" 1
  ${{If}} ${{Errors}}
    Goto Rollback
  ${{EndIf}}
  StrCpy $RegWrittenCount 8

  ; Commit succeeded: clean up our backup files and release mutex before launch.
  Call CleanupBackupFiles
  Call ReleaseDirMutex

  ${{If}} $ForceRun == "1"
    SetOutPath "$INSTDIR"
    ClearErrors
    Exec '"$INSTDIR\\Kitebar.exe"'
    ${{If}} ${{Errors}}
      SetErrorLevel 4
      Abort "Failed to launch Kitebar.exe after install."
    ${{EndIf}}
  ${{ElseIfNot}} ${{Silent}}
    SetOutPath "$INSTDIR"
    ClearErrors
    Exec '"$INSTDIR\\Kitebar.exe"'
    ${{If}} ${{Errors}}
      SetErrorLevel 4
      Abort "Failed to launch Kitebar.exe after install."
    ${{EndIf}}
  ${{EndIf}}
  Return

BackupFailed:
  Call CleanupBackupFiles
  Call ReleaseDirMutex
  ${{If}} $ForceRun == "1"
  ${{AndIf}} $OriginalTrustedExe == "1"
    SetOutPath "$INSTDIR"
    ClearErrors
    Exec '"$INSTDIR\\Kitebar.exe"'
  ${{EndIf}}
  SetErrorLevel 2
  Abort "Failed to back up existing Kitebar files; nothing was modified."

Rollback:
{"".join(rollback_lines)}
  ${{If}} $RollbackFailed == "0"
    Call CleanupBackupFiles
    Call ReleaseDirMutex
    ${{If}} $ForceRun == "1"
    ${{AndIf}} $OriginalTrustedExe == "1"
      SetOutPath "$INSTDIR"
      ClearErrors
      Exec '"$INSTDIR\\Kitebar.exe"'
    ${{EndIf}}
    SetErrorLevel 2
    Abort "Failed to install Kitebar files; previous installation restored."
  ${{Else}}
    Call ReleaseDirMutex
    SetErrorLevel 2
    Abort "Failed to install Kitebar files AND rollback incomplete; backup retained at $BackupDir."
  ${{EndIf}}
SectionEnd
"""


def _sanitized_env() -> dict[str, str]:
    """Strip any signing secrets before running makensis or helper executables."""
    return {
        k: v
        for k, v in os.environ.items()
        if not k.upper().startswith("CERTUM_SIMPLYSIGN_") and k.upper() != "KITEBAR_JSIGN_STOREPASS"
    }


def _run(cmd: list[str | Path], *, env: dict[str, str] | None = None, timeout: int = 120) -> None:
    str_cmd = [str(part) for part in cmd]
    print("+", *str_cmd, flush=True)
    subprocess.run(str_cmd, check=True, env=env if env is not None else _sanitized_env(), timeout=timeout)


def generate_uninstaller(
    stage_dir: Path,
    version: str,
    *,
    makensis: Path | None = None,
    icon: Path | None = None,
) -> Path:
    stage_dir = stage_dir.resolve()
    compiler = find_makensis(makensis)
    resolved_icon = icon.resolve() if icon else (DEFAULT_ICON if DEFAULT_ICON.is_file() else None)
    uninstaller_out = stage_dir / UNINSTALLER_NAME
    if uninstaller_out.exists():
        uninstaller_out.unlink()
    managed_entries, dirs = collect_managed_entries(stage_dir)
    managed_files = [rel for rel, _ in managed_entries]
    if UNINSTALLER_NAME not in managed_files:
        managed_files.append(UNINSTALLER_NAME)

    with tempfile.TemporaryDirectory(prefix="kitebar-uninst-") as tmp:
        tmp_dir = Path(tmp)
        helper_exe = tmp_dir / "make-uninstaller.exe"
        nsi_file = tmp_dir / "make-uninstaller.nsi"
        nsi_file.write_text(
            render_uninstaller_helper_nsi(
                helper_exe,
                uninstaller_out,
                version,
                resolved_icon,
                managed_files=managed_files,
                license_dirs=dirs,
            ),
            encoding="utf-8",
        )
        _run([compiler, "/V2", nsi_file])
        if not helper_exe.is_file():
            raise SystemExit(f"makensis did not produce uninstaller helper: {helper_exe}")
        _run([helper_exe, "/S"])

    if not uninstaller_out.is_file() or uninstaller_out.stat().st_size == 0:
        raise SystemExit(f"Uninstaller helper did not produce {uninstaller_out}")
    print(f"Generated {uninstaller_out} ({uninstaller_out.stat().st_size} bytes)", flush=True)
    return uninstaller_out


def verify_stage_dir(stage_dir: Path, *, require_uninstaller: bool = True) -> None:
    required = list(REQUIRED_STAGE_FILES)
    if require_uninstaller:
        required.append(UNINSTALLER_NAME)
    missing = [name for name in required if not (stage_dir / name).is_file()]
    if not (stage_dir / "Licenses" / "Kitebar").is_dir():
        missing.append("Licenses/Kitebar/")
    if missing:
        raise SystemExit(f"Windows stage directory {stage_dir} is missing: {missing}")


def build_setup_exe(
    stage_dir: Path,
    output_exe: Path,
    version: str,
    *,
    build: int | None = None,
    makensis: Path | None = None,
    icon: Path | None = None,
    timeout: int = 180,
) -> Path:
    stage_dir = stage_dir.resolve()
    output_exe = output_exe.resolve()
    verify_stage_dir(stage_dir, require_uninstaller=True)
    resolved_build = build
    if resolved_build is None:
        raw_build = (stage_dir / ".invar-build-id").read_text(encoding="utf-8").strip()
        resolved_build = int(raw_build)
    compiler = find_makensis(makensis)
    resolved_icon = icon.resolve() if icon else (DEFAULT_ICON if DEFAULT_ICON.is_file() else None)
    output_exe.parent.mkdir(parents=True, exist_ok=True)
    if output_exe.exists():
        output_exe.unlink()

    with tempfile.TemporaryDirectory(prefix="kitebar-setup-") as tmp:
        nsi_file = Path(tmp) / "setup.nsi"
        nsi_file.write_text(
            render_setup_nsi(stage_dir, output_exe, version, resolved_build, resolved_icon),
            encoding="utf-8",
        )
        _run([compiler, "/V2", nsi_file], timeout=timeout)

    if not output_exe.is_file() or output_exe.stat().st_size == 0:
        raise SystemExit(f"makensis did not produce installer: {output_exe}")
    print(f"Built {output_exe} ({output_exe.stat().st_size} bytes)", flush=True)
    return output_exe


def _query_uninstall_reg() -> dict[str, str]:
    import winreg  # type: ignore[import-not-found]

    values: dict[str, str] = {}
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, UNINSTALL_REG_KEY) as key:
        for name in (*UNINSTALL_REG_STR_VALUES, *UNINSTALL_REG_DWORD_VALUES):
            val, _ = winreg.QueryValueEx(key, name)
            values[name] = str(val)
    return values


def _uninstall_reg_exists() -> bool:
    import winreg  # type: ignore[import-not-found]

    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, UNINSTALL_REG_KEY):
            return True
    except FileNotFoundError:
        return False


def _start_menu_shortcut() -> Path:
    appdata = os.environ.get("APPDATA", "")
    if not appdata:
        raise SystemExit("APPDATA is not set")
    return Path(appdata) / "Microsoft" / "Windows" / "Start Menu" / "Programs" / SHORTCUT_NAME


_SHORTCUT_CS = r"""
using System;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.ComTypes;
using System.Text;

[ComImport, Guid("00021401-0000-0000-C000-000000000046")]
public class ShellLinkCom {}

[ComImport, InterfaceType(ComInterfaceType.InterfaceIsIUnknown), Guid("000214F9-0000-0000-C000-000000000046")]
public interface IShellLinkW {
    void GetPath([Out, MarshalAs(UnmanagedType.LPWStr)] StringBuilder pszFile, int cch, IntPtr pfd, int fFlags);
    void GetIDList(out IntPtr ppidl);
    void SetIDList(IntPtr pidl);
    void GetDescription([Out, MarshalAs(UnmanagedType.LPWStr)] StringBuilder pszName, int cch);
    void SetDescription([MarshalAs(UnmanagedType.LPWStr)] string pszName);
    void GetWorkingDirectory([Out, MarshalAs(UnmanagedType.LPWStr)] StringBuilder pszDir, int cch);
    void SetWorkingDirectory([MarshalAs(UnmanagedType.LPWStr)] string pszDir);
    void GetArguments([Out, MarshalAs(UnmanagedType.LPWStr)] StringBuilder pszArgs, int cch);
    void SetArguments([MarshalAs(UnmanagedType.LPWStr)] string pszArgs);
    void GetHotkey(out short pwHotkey);
    void SetHotkey(short wHotkey);
    void GetShowCmd(out int piShowCmd);
    void SetShowCmd(int iShowCmd);
    void GetIconLocation([Out, MarshalAs(UnmanagedType.LPWStr)] StringBuilder pszIconPath, int cch, out int piIcon);
    void SetIconLocation([MarshalAs(UnmanagedType.LPWStr)] string pszIconPath, int iIcon);
    void SetRelativePath([MarshalAs(UnmanagedType.LPWStr)] string pszPathRel, int dwReserved);
    void Resolve(IntPtr hwnd, int fFlags);
    void SetPath([MarshalAs(UnmanagedType.LPWStr)] string pszFile);
}

public static class KitebarLnk {
    public static string[] Read(string lnk) {
        var sl = (IShellLinkW)new ShellLinkCom();
        ((IPersistFile)sl).Load(lnk, 0);
        var target = new StringBuilder(1024);
        var workdir = new StringBuilder(1024);
        sl.GetPath(target, target.Capacity, IntPtr.Zero, 0);
        sl.GetWorkingDirectory(workdir, workdir.Capacity);
        return new string[] { target.ToString(), workdir.ToString() };
    }
    public static void Write(string lnk, string target, string workdir) {
        var sl = (IShellLinkW)new ShellLinkCom();
        sl.SetPath(target);
        sl.SetWorkingDirectory(workdir);
        ((IPersistFile)sl).Save(lnk, true);
    }
}
"""


_SHORTCUT_DLL_PATH: Path | None = None


def _shortcut_add_type_ps() -> str:
    global _SHORTCUT_DLL_PATH
    if _SHORTCUT_DLL_PATH is None:
        import atexit

        dll_dir = Path(tempfile.mkdtemp(prefix="kitebar-lnk-"))
        atexit.register(shutil.rmtree, dll_dir, True)
        _SHORTCUT_DLL_PATH = dll_dir / "KitebarLnk.dll"
    dll_esc = str(_SHORTCUT_DLL_PATH).replace("'", "''")
    return (
        f"if (-not (Test-Path -LiteralPath '{dll_esc}')) {{ "
        f"Add-Type -OutputAssembly '{dll_esc}' -TypeDefinition @'\n{_SHORTCUT_CS}\n'@ "
        "}; "
        f"Add-Type -Path '{dll_esc}'; "
    )


def _read_shortcut_props(lnk_path: Path) -> dict[str, str]:
    import base64

    escaped = str(lnk_path).replace("'", "''")
    ps = (
        "$ErrorActionPreference = 'Stop'; "
        + _shortcut_add_type_ps()
        + f"$r = [KitebarLnk]::Read('{escaped}'); "
        "$json = [pscustomobject]@{ target = [string]$r[0]; workdir = [string]$r[1] } | "
        "ConvertTo-Json -Compress; "
        "[Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($json))"
    )
    encoded = base64.b64encode(ps.encode("utf-16-le")).decode("ascii")
    completed = subprocess.run(
        ["powershell.exe", "-NoProfile", "-NonInteractive", "-EncodedCommand", encoded],
        env=_sanitized_env(),
        capture_output=True,
        text=True,
        encoding="ascii",
        errors="replace",
        check=False,
        timeout=30,
    )
    if completed.returncode != 0:
        raise SystemExit(
            f"Failed to read shortcut {lnk_path}: {completed.stderr.strip() or completed.stdout.strip()}"
        )
    raw = completed.stdout.strip()
    return json.loads(base64.b64decode(raw).decode("utf-8"))


def _create_shortcut(lnk_path: Path, target_path: Path, workdir: Path) -> None:
    import base64

    esc_lnk = str(lnk_path).replace("'", "''")
    esc_target = str(target_path).replace("'", "''")
    esc_wd = str(workdir).replace("'", "''")
    ps = (
        "$ErrorActionPreference = 'Stop'; "
        + _shortcut_add_type_ps()
        + f"[KitebarLnk]::Write('{esc_lnk}', '{esc_target}', '{esc_wd}')"
    )
    encoded = base64.b64encode(ps.encode("utf-16-le")).decode("ascii")
    completed = subprocess.run(
        ["powershell.exe", "-NoProfile", "-NonInteractive", "-EncodedCommand", encoded],
        env=_sanitized_env(),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
        timeout=30,
    )
    if completed.returncode != 0:
        raise SystemExit(
            f"Failed to create shortcut {lnk_path}: {completed.stderr.strip() or completed.stdout.strip()}"
        )


def _set_uninstall_reg_deny_setvalue(deny: bool) -> None:
    """Temporarily add/remove a Deny SetValue ACE for the current user on the Uninstall key."""
    import base64

    subkey = UNINSTALL_REG_KEY.replace("'", "''")
    action = (
        "$rule = New-Object System.Security.AccessControl.RegistryAccessRule("
        "$me, [System.Security.AccessControl.RegistryRights]::SetValue, 'Deny'); "
        "$acl.AddAccessRule($rule)"
        if deny
        else "$rules = @($acl.GetAccessRules($true, $false, [System.Security.Principal.NTAccount]) | "
        "Where-Object { $_.AccessControlType -eq 'Deny' -and $_.IdentityReference -eq $me }); "
        "foreach ($r in $rules) { [void]$acl.RemoveAccessRule($r) }"
    )
    ps = (
        "$ErrorActionPreference = 'Stop'; "
        "$me = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name; "
        "$perm = [Microsoft.Win32.RegistryKeyPermissionCheck]::ReadWriteSubTree; "
        "$rights = [System.Security.AccessControl.RegistryRights]::ReadPermissions -bor "
        "[System.Security.AccessControl.RegistryRights]::ChangePermissions; "
        f"$k = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('{subkey}', $perm, $rights); "
        f"if ($null -eq $k) {{ throw 'OpenSubKey returned null for {subkey}' }}; "
        "try { "
        "$acl = $k.GetAccessControl(); "
        f"{action}; "
        "$k.SetAccessControl($acl) "
        "} finally { $k.Close() }"
    )
    encoded = base64.b64encode(ps.encode("utf-16-le")).decode("ascii")
    completed = subprocess.run(
        ["powershell.exe", "-NoProfile", "-NonInteractive", "-EncodedCommand", encoded],
        env=_sanitized_env(),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
        timeout=20,
    )
    if completed.returncode != 0:
        raise SystemExit(
            f"Failed to update Uninstall key ACL (deny={deny}): "
            f"{completed.stderr.strip() or completed.stdout.strip()}"
        )


def _has_uninstall_reg_deny_setvalue() -> bool:
    """Return True if the current user has a Deny SetValue ACE on the Uninstall key."""
    import base64

    subkey = UNINSTALL_REG_KEY.replace("'", "''")
    ps = (
        "$ErrorActionPreference = 'Stop'; "
        "$me = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name; "
        "$perm = [Microsoft.Win32.RegistryKeyPermissionCheck]::ReadSubTree; "
        "$rights = [System.Security.AccessControl.RegistryRights]::ReadPermissions; "
        f"$k = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('{subkey}', $perm, $rights); "
        "if ($null -eq $k) { Write-Output 'MISSING'; exit 0 }; "
        "try { "
        "$acl = $k.GetAccessControl(); "
        "$has = @($acl.GetAccessRules($true, $false, [System.Security.Principal.NTAccount]) | "
        "Where-Object { $_.AccessControlType -eq 'Deny' -and $_.IdentityReference -eq $me -and "
        "(($_.RegistryRights -band [System.Security.AccessControl.RegistryRights]::SetValue) -ne 0) }).Count -gt 0; "
        "Write-Output $(if ($has) { 'DENY' } else { 'ALLOW' }) "
        "} finally { $k.Close() }"
    )
    encoded = base64.b64encode(ps.encode("utf-16-le")).decode("ascii")
    completed = subprocess.run(
        ["powershell.exe", "-NoProfile", "-NonInteractive", "-EncodedCommand", encoded],
        env=_sanitized_env(),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
        timeout=20,
    )
    if completed.returncode != 0:
        raise SystemExit(
            f"Failed to inspect Uninstall key ACL: {completed.stderr.strip() or completed.stdout.strip()}"
        )
    return completed.stdout.strip() == "DENY"


def _set_file_readonly(path: Path, readonly: bool) -> None:
    import ctypes

    FILE_ATTRIBUTE_READONLY = 0x1
    FILE_ATTRIBUTE_NORMAL = 0x80
    k32 = ctypes.windll.kernel32
    k32.GetFileAttributesW.argtypes = [ctypes.c_wchar_p]
    k32.GetFileAttributesW.restype = ctypes.c_uint32
    k32.SetFileAttributesW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32]
    k32.SetFileAttributesW.restype = ctypes.c_int
    attrs = k32.GetFileAttributesW(str(path))
    if attrs == 0xFFFFFFFF:
        raise SystemExit(f"GetFileAttributesW failed for {path}")
    new_attrs = (attrs | FILE_ATTRIBUTE_READONLY) if readonly else (attrs & ~FILE_ATTRIBUTE_READONLY)
    if new_attrs == 0:
        new_attrs = FILE_ATTRIBUTE_NORMAL
    if k32.SetFileAttributesW(str(path), new_attrs) == 0:
        raise SystemExit(f"SetFileAttributesW failed for {path}")


def _verify_v012_post_write_rollback(
    installer: Path,
    base_tmp: Path,
    old_exe_bytes: bytes,
    old_updater_bytes: bytes,
) -> None:
    """Verify cross-version rollback restores v0.1.2 files AND preserves extra reg values/subkeys/ACL."""
    import winreg

    rb_dir = base_tmp / "Kitebar Legacy Rollback"
    rb_dir.mkdir(parents=True, exist_ok=True)
    (rb_dir / "Kitebar.exe").write_bytes(old_exe_bytes)
    (rb_dir / LEGACY_UPDATER_NAME).write_bytes(old_updater_bytes)
    (rb_dir / ".invar-build-id").write_text("1002\n", encoding="utf-8")
    old_exe_sha = sha256_file(rb_dir / "Kitebar.exe")
    old_upd_sha = sha256_file(rb_dir / LEGACY_UPDATER_NAME)
    old_bid = (rb_dir / ".invar-build-id").read_bytes()

    with winreg.CreateKeyEx(winreg.HKEY_CURRENT_USER, UNINSTALL_REG_KEY, 0, winreg.KEY_SET_VALUE) as key:
        winreg.SetValueEx(key, "CustomNote", 0, winreg.REG_SZ, "keep-me")
    with winreg.CreateKeyEx(
        winreg.HKEY_CURRENT_USER, f"{UNINSTALL_REG_KEY}\\CustomSub", 0, winreg.KEY_SET_VALUE
    ) as sub:
        winreg.SetValueEx(sub, "SubVal", 0, winreg.REG_SZ, "ok")

    before_kbk = {p.name for p in Path(tempfile.gettempdir()).glob("kbk*")}
    _set_uninstall_reg_deny_setvalue(True)
    try:
        cmd = f'"{installer}" --updated /S "/D={rb_dir}"'
        print("+", cmd, flush=True)
        res_rb = subprocess.run(cmd, executable=str(installer), env=_sanitized_env(), timeout=60, check=False)
        if res_rb.returncode != 2:
            raise SystemExit(f"Expected exit code 2 on v0.1.2 post-write rollback, got {res_rb.returncode}")
        # Verify BEFORE removing Deny SetValue ACL that ACL, extra value, and subkey are untouched.
        if not _has_uninstall_reg_deny_setvalue():
            raise SystemExit("Post-write rollback wiped the Deny SetValue ACL on Uninstall key!")
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, UNINSTALL_REG_KEY, 0, winreg.KEY_QUERY_VALUE) as key:
            note, _ = winreg.QueryValueEx(key, "CustomNote")
            if note != "keep-me":
                raise SystemExit(f"Post-write rollback lost CustomNote value: {note!r}")
        with winreg.OpenKey(
            winreg.HKEY_CURRENT_USER, f"{UNINSTALL_REG_KEY}\\CustomSub", 0, winreg.KEY_QUERY_VALUE
        ) as sub:
            sval, _ = winreg.QueryValueEx(sub, "SubVal")
            if sval != "ok":
                raise SystemExit(f"Post-write rollback lost CustomSub\\SubVal: {sval!r}")
    finally:
        _set_uninstall_reg_deny_setvalue(False)
        try:
            winreg.DeleteKey(winreg.HKEY_CURRENT_USER, f"{UNINSTALL_REG_KEY}\\CustomSub")
        except OSError:
            pass
        try:
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, UNINSTALL_REG_KEY, 0, winreg.KEY_SET_VALUE) as key:
                winreg.DeleteValue(key, "CustomNote")
        except OSError:
            pass

    if sha256_file(rb_dir / "Kitebar.exe") != old_exe_sha:
        raise SystemExit("Cross-version rollback did not restore v0.1.2 Kitebar.exe SHA-256!")
    if sha256_file(rb_dir / LEGACY_UPDATER_NAME) != old_upd_sha:
        raise SystemExit(f"Cross-version rollback did not restore official {LEGACY_UPDATER_NAME} SHA-256!")
    if (rb_dir / ".invar-build-id").read_bytes() != old_bid:
        raise SystemExit("Cross-version rollback did not restore .invar-build-id!")
    for added in (UPDATER_NAME, UNINSTALLER_NAME, MANIFEST_NAME, "Licenses\\Kitebar", "Licenses"):
        if (rb_dir / added).exists():
            raise SystemExit(f"Cross-version rollback left newly created path behind: {added}")
    after_kbk = {p.name for p in Path(tempfile.gettempdir()).glob("kbk*")}
    leftover_kbk = after_kbk - before_kbk
    if leftover_kbk:
        raise SystemExit(f"Cross-version rollback did not clean up backup dir (RollbackFailed!=0): {leftover_kbk}")


def _list_kitebar_procs_at(exe_path: Path) -> list[dict]:
    import base64

    escaped = str(exe_path).replace("'", "''")
    ps = (
        "$ErrorActionPreference = 'Stop'; "
        f"$target = (Get-Item -LiteralPath '{escaped}').FullName; "
        "$rows = @(Get-CimInstance Win32_Process -Filter \"Name='Kitebar.exe'\" | "
        "Where-Object { $_.ExecutablePath -and ($_.ExecutablePath -ieq $target) } | "
        "ForEach-Object { [pscustomobject]@{ pid = [int]$_.ProcessId; "
        "created_ms = [int64](([DateTimeOffset]$_.CreationDate.ToUniversalTime()).ToUnixTimeMilliseconds()) } }); "
        "$json = ConvertTo-Json -Compress -InputObject $rows; "
        "[Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($json))"
    )
    encoded = base64.b64encode(ps.encode("utf-16-le")).decode("ascii")
    completed = subprocess.run(
        ["powershell.exe", "-NoProfile", "-NonInteractive", "-EncodedCommand", encoded],
        env=_sanitized_env(),
        capture_output=True,
        text=True,
        encoding="ascii",
        errors="replace",
        check=False,
        timeout=30,
    )
    if completed.returncode != 0:
        raise SystemExit(
            f"Failed to query running Kitebar.exe via PowerShell (exit {completed.returncode}): "
            f"{completed.stderr.strip() or completed.stdout.strip()}"
        )
    raw = completed.stdout.strip()
    return json.loads(base64.b64decode(raw).decode("utf-8") if raw else "[]")


def _require_disposable_runner(explicit_flag: bool) -> None:
    if not (explicit_flag or os.environ.get("KITEBAR_ALLOW_DISPOSABLE_E2E") == "1"):
        raise SystemExit(
            "verify-e2e modifies HKCU uninstall registry and Start Menu shortcut; "
            "set KITEBAR_ALLOW_DISPOSABLE_E2E=1 or pass --disposable-runner on a disposable runner."
        )
    if _uninstall_reg_exists():
        raise SystemExit(
            f"Refusing to run verify-e2e: HKCU\\{UNINSTALL_REG_KEY} already exists."
        )
    shortcut = _start_menu_shortcut()
    if shortcut.exists():
        raise SystemExit(f"Refusing to run verify-e2e: {shortcut} already exists.")


def _wait_for_uninstall_cleanup(install_dir: Path, shortcut: Path, timeout_s: float = 20.0) -> None:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        leftovers = [name for name in MANAGED_TOP_FILES if (install_dir / name).exists()]
        if (install_dir / MANIFEST_NAME).exists():
            leftovers.append(MANIFEST_NAME)
        if shortcut.exists():
            leftovers.append(str(shortcut))
        if _uninstall_reg_exists():
            leftovers.append(f"HKCU\\{UNINSTALL_REG_KEY}")
        if not leftovers:
            return
        time.sleep(0.25)
    raise SystemExit(f"Uninstall left behind: {leftovers}")


def _verify_sentinels(sentinels: dict[Path, str], stage: str) -> None:
    for path, expected in sentinels.items():
        if not path.is_file() or path.read_text(encoding="utf-8") != expected:
            raise SystemExit(f"{stage} deleted or corrupted unrelated file: {path}")


def _verify_invalid_args_rejected(installer: Path, expected_location: Path) -> None:
    bad_cmds = [
        f'"{installer}" /S "/D=C:\\"',
        f'"{installer}" /S "/D=C:\\Apps\\.."',
        f'"{installer}" /S "/D=C:\\Apps\\Kitebar"extra',
        f'"{installer}" /S "/D=C:\\Apps\\a:b"',
        f'"{installer}" /S /D=',
        f'"{installer}" --updated /S --wait-pid "123"extra "/D={expected_location}"',
        f'"{installer}" --updated /S --wait-pid "123 "/D={expected_location}"',
        f'"{installer}" --updated /S --wait-pid 0123 "/D={expected_location}"',
    ]
    for cmd in bad_cmds:
        print("+", cmd, flush=True)
        res = subprocess.run(cmd, executable=str(installer), env=_sanitized_env(), timeout=60, check=False)
        if res.returncode != 3:
            raise SystemExit(f"Expected exit code 3 for invalid cmd {cmd!r}, got {res.returncode}")
        reg = _query_uninstall_reg()
        if Path(reg["InstallLocation"]).resolve() != expected_location.resolve():
            raise SystemExit(
                f"Invalid cmd {cmd!r} mutated Uninstall InstallLocation: {reg['InstallLocation']!r}"
            )


def _hold_exclusive_file_handle(path: Path):
    import ctypes
    from ctypes import wintypes

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateFileW.restype = wintypes.HANDLE
    handle = kernel32.CreateFileW(str(path), 0x80000000 | 0x40000000, 0, None, 3, 0x80, None)
    if handle in (None, ctypes.c_void_p(-1).value, -1):
        raise SystemExit(f"Failed to acquire exclusive lock on {path} (err={ctypes.get_last_error()})")
    return kernel32, handle


def _acquire_dir_mutex_ctypes(install_dir: Path):
    import ctypes
    from ctypes import wintypes

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateMutexW.restype = wintypes.HANDLE
    name = directory_mutex_name(str(install_dir.resolve()))
    handle = kernel32.CreateMutexW(None, False, name)
    if not handle:
        raise SystemExit(f"Failed to create test mutex {name}")
    wait_res = kernel32.WaitForSingleObject(handle, 0)
    if wait_res not in (0, 128):
        kernel32.CloseHandle(handle)
        raise SystemExit(f"Failed to acquire test mutex {name}: {wait_res}")
    return kernel32, handle


def _kill_pid(pid: int) -> None:
    subprocess.run(["taskkill", "/F", "/PID", str(pid)], capture_output=True, check=False, timeout=15)


def _snapshot_tree_hashes(root: Path) -> dict[str, str]:
    return {
        p.relative_to(root).as_posix(): sha256_file(p)
        for p in sorted(root.rglob("*"))
        if p.is_file()
    }


def _fetch_official_v012_zip() -> Path:
    cache_root = Path(
        os.environ.get("PION_CACHE_DIR")
        or os.environ.get("RUNNER_TEMP")
        or tempfile.gettempdir()
    ) / "kitebar-e2e-cache"
    cache_root.mkdir(parents=True, exist_ok=True)
    zip_path = cache_root / "Kitebar-0.1.2-1002-x64-win.zip"
    if not zip_path.is_file() or sha256_file(zip_path) != LEGACY_V012_ZIP_SHA256:
        req = urllib.request.Request(LEGACY_V012_URL, headers={"User-Agent": "kitebar-e2e"})
        with urllib.request.urlopen(req, timeout=60) as resp:
            data = resp.read()
        tmp_zip = zip_path.with_suffix(".tmp")
        tmp_zip.write_bytes(data)
        actual = sha256_file(tmp_zip)
        if actual != LEGACY_V012_ZIP_SHA256:
            tmp_zip.unlink(missing_ok=True)
            raise SystemExit(f"v0.1.2 ZIP SHA-256 mismatch: got {actual}, expected {LEGACY_V012_ZIP_SHA256}")
        tmp_zip.replace(zip_path)
    return zip_path


def _verify_legacy_v012_updates(
    installer: Path,
    expected_build: int,
    stage_exe: Path,
    base_tmp: Path,
) -> list[str]:
    """Real official v0.1.2 (build 1002, MBUI_ENV) migration, updater retirement, and .invar-build-id boundaries."""
    checks: list[str] = []
    new_exe_sha = sha256_file(stage_exe)
    zip_path = _fetch_official_v012_zip()
    with zipfile.ZipFile(zip_path) as zf:
        old_exe_bytes = zf.read("Kitebar.exe")
        old_updater_bytes = zf.read(LEGACY_UPDATER_NAME)
    if hashlib.sha256(old_exe_bytes).hexdigest() != LEGACY_V012_EXE_SHA256:
        raise SystemExit("v0.1.2 Kitebar.exe SHA-256 mismatch")
    if hashlib.sha256(old_updater_bytes).hexdigest() != LEGACY_V012_UPDATER_SHA256:
        raise SystemExit("v0.1.2 invar-updater.exe SHA-256 mismatch")

    # 1. Invalid .invar-build-id boundaries against real v0.1.2 binary (exit 5, 0 bytes changed).
    for label, bad_bytes in (
        ("suffix", b"1002-note\n"),
        ("mismatch", b"9999\n"),
        ("embedded-nul", b"1002\x00junk"),
    ):
        bdir = base_tmp / f"Legacy BadId {label}"
        bdir.mkdir(parents=True)
        (bdir / "Kitebar.exe").write_bytes(old_exe_bytes)
        (bdir / ".invar-build-id").write_bytes(bad_bytes)
        before = _snapshot_tree_hashes(bdir)
        res = subprocess.run(
            f'"{installer}" /S "/D={bdir}"',
            executable=str(installer),
            env=_sanitized_env(),
            timeout=60,
            check=False,
        )
        if res.returncode != 5 or _snapshot_tree_hashes(bdir) != before:
            raise SystemExit(f"v0.1.2 bad .invar-build-id {bad_bytes!r} not refused cleanly (exit {res.returncode})")
        if (bdir / ".invar-build-id").read_bytes() != bad_bytes:
            raise SystemExit(f"v0.1.2 bad .invar-build-id {bad_bytes!r} bytes were modified!")
    checks.append("legacy-build-id-boundaries")

    # 1b. Cross-version v0.1.2 -> new post-write rollback preserving extra reg value, subkey, and ACL.
    _verify_v012_post_write_rollback(installer, base_tmp, old_exe_bytes, old_updater_bytes)
    checks.append("legacy-v012-post-write-rollback")

    # 2. Immediate update: missing .invar-build-id + missing updater + running real v0.1.2 + control copy.
    legacy_dir = base_tmp / "Kitebar Legacy Immediate"
    legacy_dir.mkdir(parents=True)
    control_dir = base_tmp / "Kitebar Control Copy"
    control_dir.mkdir(parents=True)
    legacy_exe = legacy_dir / "Kitebar.exe"
    control_exe = control_dir / "Kitebar.exe"
    legacy_exe.write_bytes(old_exe_bytes)
    # Use the new Kitebar.exe for the control copy so INVAR_NO_SINGLE_INSTANCE=1 keeps it alive
    # alongside the legacy v0.1.2 process (v0.1.2 predates that env var).
    control_exe.write_bytes(stage_exe.read_bytes())
    control_sha_before = sha256_file(control_exe)

    legacy_localappdata = base_tmp / "legacy-localappdata"
    legacy_localappdata.mkdir(parents=True, exist_ok=True)
    legacy_env = dict(_sanitized_env(), INVAR_NO_SINGLE_INSTANCE="1", LOCALAPPDATA=str(legacy_localappdata))
    old_proc = subprocess.Popen([str(legacy_exe)], env=legacy_env)
    control_proc = subprocess.Popen([str(control_exe)], env=legacy_env)
    new_pids_to_clean: list[int] = []
    try:
        time.sleep(0.5)
        if control_proc.poll() is not None:
            raise SystemExit(f"Control Kitebar.exe exited before update started (rc={control_proc.returncode})")
        cmd = f'"{installer}" --updated /S --force-run --wait-pid {old_proc.pid} "/D={legacy_dir}"'
        print("+", cmd, flush=True)
        setup_env = dict(_sanitized_env(), LOCALAPPDATA=str(legacy_localappdata))
        setup_proc = subprocess.Popen(cmd, executable=str(installer), env=setup_env)
        try:
            time.sleep(1.5)
            if old_proc.poll() is not None:
                raise SystemExit("Legacy v0.1.2 Kitebar.exe exited before wait-pid overlap check")
            if setup_proc.poll() is not None:
                raise SystemExit(f"Setup.exe exited early ({setup_proc.returncode}) instead of waiting for --wait-pid")
            t_exit_ms = int(time.time() * 1000)
            old_proc.terminate()
            old_proc.wait(timeout=5)
            rc = setup_proc.wait(timeout=15)
            if rc != 0:
                raise SystemExit(f"Legacy immediate update failed with exit code {rc}")
        finally:
            if setup_proc.poll() is None:
                setup_proc.kill()
                setup_proc.wait(timeout=5)

        if sha256_file(legacy_dir / "Kitebar.exe") != new_exe_sha:
            raise SystemExit("Legacy immediate update did not replace Kitebar.exe with new binary")
        if (legacy_dir / ".invar-build-id").read_text(encoding="utf-8").strip() != str(expected_build):
            raise SystemExit("Legacy immediate update did not update .invar-build-id")
        if not (legacy_dir / UPDATER_NAME).is_file():
            raise SystemExit(f"Legacy immediate update did not restore {UPDATER_NAME}")
        if not (legacy_dir / MANIFEST_NAME).is_file():
            raise SystemExit(f"Legacy immediate update did not write {MANIFEST_NAME}")
        subprocess.run([str(legacy_dir / UPDATER_NAME), "--version"], check=True, env=_sanitized_env(), timeout=15)
        if control_proc.poll() is not None:
            raise SystemExit("Control Kitebar.exe process was terminated!")
        if sha256_file(control_exe) != control_sha_before:
            raise SystemExit("Control Kitebar.exe copy was unexpectedly modified!")

        time.sleep(1.5)
        running = _list_kitebar_procs_at(legacy_dir / "Kitebar.exe")
        if len(running) != 1:
            raise SystemExit(f"Expected exactly 1 relaunched Kitebar.exe at {legacy_dir}, got {running}")
        if running[0]["pid"] == old_proc.pid:
            raise SystemExit("Relaunched PID matched exited old_pid")
        if running[0]["created_ms"] + 1000 < t_exit_ms:
            raise SystemExit(f"Relaunched process started before old PID exited: {running[0]} vs {t_exit_ms}")
        new_pids_to_clean.append(running[0]["pid"])
    finally:
        if old_proc.poll() is None:
            old_proc.kill()
            old_proc.wait(timeout=5)
        if control_proc.poll() is None:
            control_proc.kill()
            control_proc.wait(timeout=5)
        for pid in new_pids_to_clean:
            _kill_pid(pid)
        for proc in _list_kitebar_procs_at(legacy_dir / "Kitebar.exe"):
            _kill_pid(proc["pid"])

    shortcut = _start_menu_shortcut()
    subprocess.run(
        f'"{legacy_dir / UNINSTALLER_NAME}" /S',
        executable=str(legacy_dir / UNINSTALLER_NAME),
        check=True,
        env=_sanitized_env(),
        timeout=60,
    )
    _wait_for_uninstall_cleanup(legacy_dir, shortcut)
    checks.append("legacy-v012-immediate")

    # 3. Quit-time update with official v0.1.2 invar-updater.exe -> cleanly retired!
    legacy_dir2 = base_tmp / "Kitebar Legacy Official Updater"
    legacy_dir2.mkdir(parents=True)
    (legacy_dir2 / "Kitebar.exe").write_bytes(old_exe_bytes)
    (legacy_dir2 / ".invar-build-id").write_text("1002\n", encoding="utf-8")
    (legacy_dir2 / LEGACY_UPDATER_NAME).write_bytes(old_updater_bytes)
    cmd2 = f'"{installer}" --updated /S "/D={legacy_dir2}"'
    print("+", cmd2, flush=True)
    subprocess.run(cmd2, executable=str(installer), check=True, env=_sanitized_env(), timeout=60)
    time.sleep(0.8)
    if _list_kitebar_procs_at(legacy_dir2 / "Kitebar.exe"):
        raise SystemExit("Quit-time --updated without --force-run unexpectedly launched Kitebar.exe")
    if sha256_file(legacy_dir2 / "Kitebar.exe") != new_exe_sha:
        raise SystemExit("Quit-time update did not replace Kitebar.exe")
    if (legacy_dir2 / LEGACY_UPDATER_NAME).exists():
        raise SystemExit(f"Official legacy {LEGACY_UPDATER_NAME} was not retired during upgrade!")
    subprocess.run(
        f'"{legacy_dir2 / UNINSTALLER_NAME}" /S',
        executable=str(legacy_dir2 / UNINSTALLER_NAME),
        check=True,
        env=_sanitized_env(),
        timeout=60,
    )
    _wait_for_uninstall_cleanup(legacy_dir2, shortcut)
    checks.append("legacy-v012-quit-and-retire-official-updater")

    # 4. Legacy dir with FOREIGN invar-updater.exe -> must survive completely untouched!
    legacy_dir3 = base_tmp / "Kitebar Legacy Foreign Updater"
    legacy_dir3.mkdir(parents=True)
    (legacy_dir3 / "Kitebar.exe").write_bytes(old_exe_bytes)
    (legacy_dir3 / ".invar-build-id").write_text("1002\n", encoding="utf-8")
    foreign_updater = legacy_dir3 / LEGACY_UPDATER_NAME
    foreign_updater_bytes = b"FOREIGN_APP_UPDATER_DO_NOT_DELETE"
    foreign_updater.write_bytes(foreign_updater_bytes)
    subprocess.run(
        f'"{installer}" --updated /S "/D={legacy_dir3}"',
        executable=str(installer),
        check=True,
        env=_sanitized_env(),
        timeout=60,
    )
    if not foreign_updater.is_file() or foreign_updater.read_bytes() != foreign_updater_bytes:
        raise SystemExit(f"Foreign {LEGACY_UPDATER_NAME} was deleted or modified during legacy upgrade!")
    subprocess.run(
        f'"{legacy_dir3 / UNINSTALLER_NAME}" /S',
        executable=str(legacy_dir3 / UNINSTALLER_NAME),
        check=True,
        env=_sanitized_env(),
        timeout=60,
    )
    _wait_for_uninstall_cleanup(legacy_dir3, shortcut)
    checks.append("legacy-foreign-updater-preserved")
    return checks


def verify_installer_e2e(
    installer: Path,
    expected_build: int,
    *,
    expected_version: str | None = None,
    stage_dir: Path | None = None,
    keep_installed_dir: Path | None = None,
    smoke_fn=None,
    verify_signing: bool = False,
    expected_publisher: str | None = None,
    disposable_runner: bool = False,
) -> None:
    """Run full real Windows E2E covering Unicode path, mutex, ownership, real rollback, legacy v0.1.2, and safe uninstall."""
    if sys.platform != "win32":
        raise SystemExit("verify-e2e requires Windows")
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    if hasattr(sys.stderr, "reconfigure"):
        sys.stderr.reconfigure(encoding="utf-8", errors="replace")
    _require_disposable_runner(disposable_runner)
    installer = installer.resolve()
    if not installer.is_file():
        raise SystemExit(f"Installer not found: {installer}")

    executed_checks: list[str] = []
    # SHGetKnownFolderPath(FOLDERID_LocalAppData) ignores LOCALAPPDATA; clean up %LOCALAPPDATA%\surf.afk.kitebar
    # after E2E only if it did not exist before we started (keeps subsequent win_launcher.exe clean).
    real_prefs_dir = Path(os.environ.get("LOCALAPPDATA", "")) / APP_ID if os.environ.get("LOCALAPPDATA") else None
    had_real_prefs_dir = bool(real_prefs_dir and real_prefs_dir.exists())
    before_prefs_files = (
        {p.relative_to(real_prefs_dir) for p in real_prefs_dir.rglob("*") if p.is_file()}
        if had_real_prefs_dir and real_prefs_dir is not None
        else set()
    )

    with tempfile.TemporaryDirectory(prefix="kitebar-e2e-") as tmp:
        base_tmp = Path(tmp)
        install_dir = base_tmp / "中文 测试目录 Kitebar"
        shortcut = _start_menu_shortcut()

        # 1. Clean silent install with quoted Chinese+space "/D=<dir>" (also verifies forward/trailing slash).
        diag_path = Path(os.environ.get("TEMP", str(base_tmp))) / "kitebar-nsis-err.txt"
        if diag_path.exists():
            diag_path.unlink()
        slash_dir = str(install_dir).replace("\\", "/") + "/"
        cmd_install = f'"{installer}" /S "/D={slash_dir}"'
        print("+", cmd_install, flush=True)
        res = subprocess.run(cmd_install, executable=str(installer), env=_sanitized_env(), timeout=60, check=False)
        if res.returncode != 0:
            diag = diag_path.read_text(encoding="utf-8", errors="replace").strip() if diag_path.exists() else "(no diag)"
            raise SystemExit(f"Silent install failed (exit {res.returncode}): {diag}")

        for name in (*MANAGED_TOP_FILES, MANIFEST_NAME):
            target = install_dir / name
            if not target.is_file():
                raise SystemExit(f"Installed file missing: {target}")
        if not (install_dir / "Licenses" / "Kitebar").is_dir():
            raise SystemExit(f"Installed Licenses\\Kitebar directory missing under {install_dir}")
        if (install_dir / ".invar-build-id").read_text(encoding="utf-8").strip() != str(expected_build):
            raise SystemExit("Installed .invar-build-id mismatch")
        manifest_raw = (install_dir / MANIFEST_NAME).read_bytes()
        if not manifest_raw.startswith(b"\xff\xfe"):
            raise SystemExit(f"{MANIFEST_NAME} is missing UTF-16LE BOM")
        if not shortcut.is_file():
            raise SystemExit(f"Start Menu shortcut missing: {shortcut}")
        lnk_props = _read_shortcut_props(shortcut)
        if Path(lnk_props["target"]).resolve() != (install_dir / "Kitebar.exe").resolve():
            raise SystemExit(f"Unexpected shortcut TargetPath: {lnk_props}")
        if Path(lnk_props["workdir"]).resolve() != install_dir.resolve():
            raise SystemExit(f"Unexpected shortcut WorkingDirectory: {lnk_props}")

        reg = _query_uninstall_reg()
        if Path(reg["InstallLocation"]).resolve() != install_dir.resolve():
            raise SystemExit(f"Unexpected InstallLocation: {reg['InstallLocation']!r}")
        if expected_version and reg["DisplayVersion"] != expected_version:
            raise SystemExit(f"Unexpected DisplayVersion: {reg['DisplayVersion']!r}")
        if UNINSTALLER_NAME not in reg["UninstallString"]:
            raise SystemExit(f"Unexpected UninstallString: {reg['UninstallString']!r}")

        time.sleep(0.5)
        if _list_kitebar_procs_at(install_dir / "Kitebar.exe"):
            raise SystemExit("Silent install without --force-run unexpectedly launched Kitebar.exe")
        executed_checks.append("clean-unicode-install")

        # 1b. Overwrite upgrade in the same Chinese+space directory.
        res_up = subprocess.run(cmd_install, executable=str(installer), env=_sanitized_env(), timeout=60, check=False)
        if res_up.returncode != 0:
            raise SystemExit(f"Overwrite upgrade in Chinese path failed (exit {res_up.returncode})")
        executed_checks.append("unicode-overwrite-upgrade")

        if verify_signing:
            import sign_win

            sign_win.verify_authenticode(
                [
                    str(install_dir / "Kitebar.exe"),
                    str(install_dir / UPDATER_NAME),
                    str(install_dir / UNINSTALLER_NAME),
                ],
                publisher=expected_publisher or sign_win.kitebar_publisher(),
            )
            executed_checks.append("verify-authenticode")

        if keep_installed_dir is not None:
            if keep_installed_dir.exists():
                shutil.rmtree(keep_installed_dir)
            shutil.copytree(install_dir, keep_installed_dir)

        if smoke_fn is not None:
            smoke_fn(install_dir / "Kitebar.exe")
            executed_checks.append("smoke")

        # 2. Invalid explicit /D= and --wait-pid regressions (must exit 3 without mutating reg).
        _verify_invalid_args_rejected(installer, install_dir)
        executed_checks.append("invalid-args")

        # 3. Mutex busy regression (must exit 6 leaving directory untouched).
        before_mutex = _snapshot_tree_hashes(install_dir)
        k32m, h_mutex = _acquire_dir_mutex_ctypes(install_dir)
        try:
            res = subprocess.run(cmd_install, executable=str(installer), env=_sanitized_env(), timeout=60, check=False)
            if res.returncode != 6:
                raise SystemExit(f"Expected exit code 6 when directory mutex is held, got {res.returncode}")
        finally:
            k32m.ReleaseMutex(h_mutex)
            k32m.CloseHandle(h_mutex)
        if _snapshot_tree_hashes(install_dir) != before_mutex:
            raise SystemExit("Mutex-blocked install modified files!")
        executed_checks.append("mutex-busy")

        # 5. Locked license file regression (must exit non-zero leaving ALL files & reg unchanged).
        lic_file = install_dir / "Licenses" / "Kitebar" / "LICENSE.unicode"
        hashes_before = _snapshot_tree_hashes(install_dir)
        reg_before = _query_uninstall_reg()
        k32f, h_lock = _hold_exclusive_file_handle(lic_file)
        try:
            res = subprocess.run(cmd_install, executable=str(installer), env=_sanitized_env(), timeout=60, check=False)
            if res.returncode == 0:
                raise SystemExit("Install unexpectedly succeeded while LICENSE.unicode was exclusively locked!")
        finally:
            k32f.CloseHandle(h_lock)
        if _snapshot_tree_hashes(install_dir) != hashes_before or _query_uninstall_reg() != reg_before:
            raise SystemExit("Locked-file install failure mutated files or registry!")
        executed_checks.append("locked-license-precheck")

        # 6. Foreign conflicts: exe, license, and foreign manifest (must exit 5 without touching bytes).
        foreign_dir = base_tmp / "Foreign Conflict Dir"
        foreign_dir.mkdir(parents=True)
        foreign_exe = foreign_dir / "Kitebar.exe"
        foreign_exe.write_bytes(b"FOREIGN_BINARY_DO_NOT_OVERWRITE")
        res = subprocess.run(
            f'"{installer}" /S "/D={foreign_dir}"',
            executable=str(installer),
            env=_sanitized_env(),
            timeout=60,
            check=False,
        )
        if res.returncode != 5 or foreign_exe.read_bytes() != b"FOREIGN_BINARY_DO_NOT_OVERWRITE":
            raise SystemExit(f"Foreign Kitebar.exe conflict not refused (exit {res.returncode})")

        foreign_lic_dir = base_tmp / "Foreign Lic Dir"
        (foreign_lic_dir / "Licenses" / "Kitebar").mkdir(parents=True)
        foreign_lic = foreign_lic_dir / "Licenses" / "Kitebar" / "LICENSE.unicode"
        foreign_lic.write_text("FOREIGN_LICENSE", encoding="utf-8")
        res = subprocess.run(
            f'"{installer}" /S "/D={foreign_lic_dir}"',
            executable=str(installer),
            env=_sanitized_env(),
            timeout=60,
            check=False,
        )
        if res.returncode != 5 or foreign_lic.read_text(encoding="utf-8") != "FOREIGN_LICENSE":
            raise SystemExit(f"Foreign LICENSE.unicode conflict not refused (exit {res.returncode})")

        foreign_mf_dir = base_tmp / "Foreign Manifest Dir"
        foreign_mf_dir.mkdir(parents=True)
        foreign_mf = foreign_mf_dir / MANIFEST_NAME
        foreign_mf_bytes = b"\xff\xfe" + "[install]\r\nproduct=other.app\r\n".encode("utf-16-le")
        foreign_mf.write_bytes(foreign_mf_bytes)
        res = subprocess.run(
            f'"{installer}" /S "/D={foreign_mf_dir}"',
            executable=str(installer),
            env=_sanitized_env(),
            timeout=60,
            check=False,
        )
        if res.returncode != 5 or foreign_mf.read_bytes() != foreign_mf_bytes:
            raise SystemExit(f"Foreign manifest conflict not refused (exit {res.returncode})")
        executed_checks.append("foreign-conflicts")

        # 7. Foreign shortcut target regression (install must NOT overwrite unrelated Kitebar.lnk).
        other_target = base_tmp / "OtherApp.exe"
        other_target.write_bytes(b"OTHER_APP")
        orig_lnk_target = Path(lnk_props["target"])
        orig_lnk_wd = Path(lnk_props["workdir"])
        _create_shortcut(shortcut, other_target, base_tmp)
        res_lnk = subprocess.run(cmd_install, executable=str(installer), env=_sanitized_env(), timeout=60, check=False)
        if res_lnk.returncode != 0:
            raise SystemExit(f"Install failed with foreign shortcut present (exit {res_lnk.returncode})")
        after_foreign_lnk = _read_shortcut_props(shortcut)
        if Path(after_foreign_lnk["target"]).resolve() != other_target.resolve():
            raise SystemExit(f"Install overwrote foreign shortcut! {after_foreign_lnk}")
        # Restore legitimate shortcut for subsequent uninstall tests.
        _create_shortcut(shortcut, orig_lnk_target, orig_lnk_wd)
        executed_checks.append("foreign-shortcut-preserved")

        # 8. Moved uninstaller regression (must exit 5 without touching decoy files or real install).
        decoy_dir = base_tmp / "Decoy Moved Uninst"
        (decoy_dir / "Licenses" / "Kitebar").mkdir(parents=True)
        decoy_exe = decoy_dir / "Kitebar.exe"
        decoy_lic = decoy_dir / "Licenses" / "Kitebar" / "LICENSE.unicode"
        decoy_exe.write_bytes(b"DECOY_EXE")
        decoy_lic.write_text("DECOY_LIC", encoding="utf-8")
        moved_uninst = decoy_dir / UNINSTALLER_NAME
        shutil.copy2(install_dir / UNINSTALLER_NAME, moved_uninst)
        res = subprocess.run(
            f'"{moved_uninst}" /S _?={decoy_dir}',
            executable=str(moved_uninst),
            env=_sanitized_env(),
            timeout=60,
            check=False,
        )
        if res.returncode != 5 or not decoy_exe.is_file() or not decoy_lic.is_file():
            raise SystemExit(f"Moved uninstaller did not refuse with exit 5 (got {res.returncode})")
        if not _uninstall_reg_exists() or not shortcut.is_file():
            raise SystemExit("Moved uninstaller touched original installation registration/shortcut!")
        executed_checks.append("moved-uninstaller")

        # 9. External copy paired uninstall: lock ONLY Kitebar.exe (uninstaller unlocked!).
        ext_uninst = base_tmp / "external-uninst.exe"
        shutil.copy2(install_dir / UNINSTALLER_NAME, ext_uninst)
        k32u, h_ulock = _hold_exclusive_file_handle(install_dir / "Kitebar.exe")
        try:
            res = subprocess.run(
                f'"{ext_uninst}" /S _?={install_dir}',
                executable=str(ext_uninst),
                env=_sanitized_env(),
                timeout=60,
                check=False,
            )
            if res.returncode != 2:
                raise SystemExit(f"Expected exit code 2 on external uninstall with locked Kitebar.exe, got {res.returncode}")
        finally:
            k32u.CloseHandle(h_ulock)
        for keep in (*MANAGED_TOP_FILES, MANIFEST_NAME):
            if not (install_dir / keep).is_file():
                raise SystemExit(f"Locked external uninstall deleted {keep}!")
        if not _uninstall_reg_exists() or not shortcut.is_file():
            raise SystemExit("Locked external uninstall removed registry/shortcut!")
        executed_checks.append("external-uninst-locked")

        # 9b. Manifest with extra user section [user] must be refused with exit 5 and 0 bytes changed.
        mf_path = install_dir / MANIFEST_NAME
        orig_mf_bytes = mf_path.read_bytes()
        extra_mf_bytes = orig_mf_bytes + "[user]\r\nkeep=1\r\n".encode("utf-16-le")
        mf_path.write_bytes(extra_mf_bytes)
        before_extra = _snapshot_tree_hashes(install_dir)
        res_extra = subprocess.run(
            f'"{ext_uninst}" /S _?={install_dir}',
            executable=str(ext_uninst),
            env=_sanitized_env(),
            timeout=60,
            check=False,
        )
        if res_extra.returncode != 5 or _snapshot_tree_hashes(install_dir) != before_extra:
            raise SystemExit(f"Uninstall did not refuse manifest with [user] section (exit {res_extra.returncode})")
        if mf_path.read_bytes() != extra_mf_bytes:
            raise SystemExit("Uninstall modified manifest with [user] section!")
        mf_path.write_bytes(orig_mf_bytes)
        executed_checks.append("manifest-extra-section-refused")

        # 9c. Read-only manifest must fail precheck with exit 2 leaving all files & registry intact.
        _set_file_readonly(mf_path, True)
        try:
            res_ro = subprocess.run(
                f'"{ext_uninst}" /S _?={install_dir}',
                executable=str(ext_uninst),
                env=_sanitized_env(),
                timeout=60,
                check=False,
            )
            if res_ro.returncode != 2:
                raise SystemExit(f"Expected exit code 2 on uninstall with read-only manifest, got {res_ro.returncode}")
            for keep in (*MANAGED_TOP_FILES, MANIFEST_NAME):
                if not (install_dir / keep).is_file():
                    raise SystemExit(f"Read-only manifest uninstall deleted {keep}!")
            if not _uninstall_reg_exists() or not shortcut.is_file():
                raise SystemExit("Read-only manifest uninstall removed registry/shortcut!")
        finally:
            _set_file_readonly(mf_path, False)
        executed_checks.append("manifest-readonly-refused")

        # 10. User-modified license AND replaced uninstaller MUST survive uninstall.
        orig_uninst_bytes = (install_dir / UNINSTALLER_NAME).read_bytes()
        modified_lic = lic_file
        modified_text = "USER_REPLACED_LICENSE_CONTENT\n"
        modified_lic.write_text(modified_text, encoding="utf-8")
        replaced_uninst = install_dir / UNINSTALLER_NAME
        replaced_uninst_bytes = orig_uninst_bytes + b"USER_REPLACED_UNINST"
        replaced_uninst.write_bytes(replaced_uninst_bytes)
        sentinels = {
            modified_lic: modified_text,
            install_dir / "user-keep.txt": "keep-me\n",
            install_dir / "Uninstall.exe": "foreign-uninstaller\n",
            install_dir / "Licenses" / "user-other.txt": "foreign-license\n",
        }
        for path, content in sentinels.items():
            path.write_text(content, encoding="utf-8")
        res_ext = subprocess.run(
            f'"{ext_uninst}" /S _?={install_dir}',
            executable=str(ext_uninst),
            env=_sanitized_env(),
            timeout=60,
            check=False,
        )
        if res_ext.returncode != 0:
            raise SystemExit(f"External uninstall failed (exit {res_ext.returncode})")
        if not replaced_uninst.is_file() or replaced_uninst.read_bytes() != replaced_uninst_bytes:
            raise SystemExit("Uninstall deleted a user-replaced Uninstall-Kitebar.exe!")
        for name in (*MANAGED_CORE_FILES, MANIFEST_NAME):
            if (install_dir / name).exists():
                raise SystemExit(f"Uninstall left behind {name}")
        if shortcut.exists() or _uninstall_reg_exists():
            raise SystemExit("Uninstall left behind shortcut or registry key")
        _verify_sentinels(sentinels, "Uninstall")
        executed_checks.append("external-uninst-and-modified-kept")

        # 10b. Pre-existing empty Licenses directory must NOT be deleted on uninstall (P2-2).
        pre_dir = base_tmp / "Preexisting Empty Dir"
        (pre_dir / "Licenses").mkdir(parents=True)
        res_pre = subprocess.run(
            f'"{installer}" /S "/D={pre_dir}"',
            executable=str(installer),
            env=_sanitized_env(),
            timeout=60,
            check=False,
        )
        if res_pre.returncode != 0:
            raise SystemExit(f"Install into pre-existing Licenses dir failed (exit {res_pre.returncode})")
        subprocess.run(
            f'"{pre_dir / UNINSTALLER_NAME}" /S',
            executable=str(pre_dir / UNINSTALLER_NAME),
            check=True,
            env=_sanitized_env(),
            timeout=60,
        )
        _wait_for_uninstall_cleanup(pre_dir, shortcut)
        if not (pre_dir / "Licenses").is_dir():
            raise SystemExit("Uninstall deleted a pre-existing empty Licenses directory!")
        executed_checks.append("preexisting-empty-dir-preserved")

        # 11. Real official v0.1.2 (build 1002) migration + updater retirement + boundaries.
        if stage_dir is not None and (stage_dir / "Kitebar.exe").is_file():
            executed_checks.extend(
                _verify_legacy_v012_updates(installer, expected_build, stage_dir / "Kitebar.exe", base_tmp)
            )

        print(
            f"Windows NSIS E2E passed ({len(executed_checks)} checks): "
            + ", ".join(executed_checks),
            flush=True,
        )
    if real_prefs_dir is not None and real_prefs_dir.exists():
        after_prefs_files = [p for p in real_prefs_dir.rglob("*") if p.is_file()]
        for path in after_prefs_files:
            if path.relative_to(real_prefs_dir) in before_prefs_files:
                continue
            for _ in range(12):
                try:
                    path.unlink(missing_ok=True)
                    break
                except OSError:
                    time.sleep(0.25)
        if not had_real_prefs_dir:
            for _ in range(8):
                try:
                    shutil.rmtree(real_prefs_dir)
                    break
                except OSError:
                    time.sleep(0.25)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_uninst = sub.add_parser("generate-uninstaller", help=f"Generate {UNINSTALLER_NAME} into stage dir")
    p_uninst.add_argument("--stage-dir", type=Path, required=True)
    p_uninst.add_argument("--version", required=True)
    p_uninst.add_argument("--icon", type=Path)

    p_build = sub.add_parser("build", help="Pack staged files into single-file Setup.exe")
    p_build.add_argument("--stage-dir", type=Path, required=True)
    p_build.add_argument("--output", type=Path, required=True)
    p_build.add_argument("--version", required=True)
    p_build.add_argument("--build", type=int)
    p_build.add_argument("--icon", type=Path)

    p_verify = sub.add_parser("verify-e2e", help="Run full Windows E2E on a disposable runner")
    p_verify.add_argument("--installer", type=Path, required=True)
    p_verify.add_argument("--expected-build", type=int, required=True)
    p_verify.add_argument("--expected-version")
    p_verify.add_argument("--stage-dir", type=Path)
    p_verify.add_argument("--verify-signing", action="store_true")
    p_verify.add_argument("--expected-publisher")
    p_verify.add_argument("--disposable-runner", action="store_true")

    args = parser.parse_args(argv)
    if args.command == "generate-uninstaller":
        generate_uninstaller(args.stage_dir, args.version, icon=args.icon)
    elif args.command == "build":
        build_setup_exe(args.stage_dir, args.output, args.version, build=args.build, icon=args.icon)
    elif args.command == "verify-e2e":
        verify_installer_e2e(
            args.installer,
            args.expected_build,
            expected_version=args.expected_version,
            stage_dir=args.stage_dir,
            verify_signing=args.verify_signing,
            expected_publisher=args.expected_publisher,
            disposable_runner=args.disposable_runner,
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
