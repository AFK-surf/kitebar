"""Authenticode-sign Windows PE files with Certum SimplySign (CERTUMCLOUD) via Jsign 8.0+.

Usage:
  python scripts/sign_win.py [--require-signing] [--skip-signing] [--wait-totp-window] <file>...
  python scripts/sign_win.py --verify [--expected-publisher <name>] <file or dir>...
  python scripts/sign_win.py package-and-sign --stage-dir <dir> --output <setup.exe> \\
      --version <ver> [--require-signing] [--skip-signing]
"""
from __future__ import annotations

import argparse
import base64
from dataclasses import dataclass
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import time
from typing import Callable, Mapping, Sequence
from urllib.parse import parse_qs, urlparse

DEFAULT_TIMESTAMP_URL = "http://time.certum.pl,http://timestamp.digicert.com"
DEFAULT_PUBLISHER = "Open Source Developer Peng Xiao"
STOREPASS_ENV = "KITEBAR_JSIGN_STOREPASS"
CREDENTIAL_ENV_KEYS = frozenset({
    "CERTUM_SIMPLYSIGN_USER",
    "CERTUM_SIMPLYSIGN_TOTP_SECRET",
    "CERTUM_SIMPLYSIGN_CARD",
    "CERTUM_SIMPLYSIGN_ALIAS",
    STOREPASS_ENV,
})
# Certum accepts a 30 s TOTP code only once; retry across subsequent windows inside the 3m CI cap.
SIGN_ATTEMPT_WAITS_S = (0, 32, 35)
JSIGN_TIMEOUT_S = 90
SIGNING_TOTAL_BUDGET_S = 110.0
MIN_SIGN_ATTEMPT_S = 15.0
SECURITY_DIRECTORY_INDEX = 4
TOTP_STEP_S = 30

VERIFY_PS_SCRIPT = """
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Console]::OutputEncoding = [Text.Encoding]::UTF8
$rows = foreach ($f in ($env:KITEBAR_VERIFY_FILES | ConvertFrom-Json)) {
  $s = Get-AuthenticodeSignature -LiteralPath $f
  $publisher = $null
  if ($s.SignerCertificate) { $publisher = $s.SignerCertificate.GetNameInfo('SimpleName', $false) }
  [pscustomobject]@{
    status = [string]$s.Status
    message = $s.StatusMessage
    publisher = $publisher
    signer = $s.SignerCertificate.Subject
    thumbprint = $s.SignerCertificate.Thumbprint
    timestamper = $s.TimeStamperCertificate.Subject
  }
}
ConvertTo-Json -Compress -InputObject @($rows)
""".strip()


class SigningError(RuntimeError):
    """Raised when signing configuration, execution, or verification fails."""


@dataclass(frozen=True)
class SigningConfig:
    enabled: bool
    reason: str = ""
    user: str = ""
    seed: str = ""
    raw_secret: str = ""
    card: str = ""
    alias: str = ""
    publisher: str = DEFAULT_PUBLISHER
    timestamp_url: str = DEFAULT_TIMESTAMP_URL
    jsign_jar: str = ""
    java_home: str = ""

    @property
    def secrets(self) -> tuple[str, ...]:
        if not self.enabled:
            return ()
        items = [f"{self.user}|{self.seed}", self.raw_secret, self.seed, self.user]
        if self.card:
            items.append(self.card)
        if self.alias:
            items.append(self.alias)
        return tuple(items)


@dataclass(frozen=True)
class CommandResult:
    returncode: int
    stdout: str
    stderr: str
    failure: str = ""

    @property
    def output(self) -> str:
        return f"{self.stdout}{self.stderr}"


def kitebar_publisher(env: Mapping[str, str] | None = None) -> str:
    source = os.environ if env is None else env
    return (source.get("KITEBAR_WIN_SIGN_PUBLISHER") or "").strip() or DEFAULT_PUBLISHER


def without_signing_credentials(env: Mapping[str, str]) -> dict[str, str]:
    return {k: v for k, v in env.items() if k.upper() not in CREDENTIAL_ENV_KEYS}


def without_ps_module_path(env: Mapping[str, str]) -> dict[str, str]:
    return {k: v for k, v in env.items() if k.lower() != "psmodulepath"}


def parse_totp_seed(raw: str) -> str:
    """Extract and validate a base32 TOTP seed from raw base32 or an otpauth:// URI."""
    seed = raw.strip()
    if seed.lower().startswith("otpauth:"):
        try:
            parsed = urlparse(seed)
            values = parse_qs(parsed.query).get("secret", [])
            seed = values[0] if values else ""
        except ValueError:
            # Never include the URI (which contains the secret) in error text.
            seed = ""
    seed = re.sub(r"[\s-]", "", seed)
    if not seed or not re.fullmatch(r"[A-Za-z2-7]+=*", seed):
        raise SigningError(
            "CERTUM_SIMPLYSIGN_TOTP_SECRET is neither a base32 seed nor an otpauth:// URI with a secret (value not shown)."
        )
    return seed


def make_redactor(secrets: Sequence[str]) -> Callable[[str], str]:
    ordered = sorted({s for s in secrets if s}, key=len, reverse=True)

    def redact(text: str) -> str:
        out = str(text)
        for secret in ordered:
            out = out.replace(secret, "***")
        return out

    return redact


def without_stack_frames(text: str) -> str:
    lines = [line for line in text.splitlines() if not re.match(r"^\s+(at |\.\.\. \d+ more)", line)]
    return "\n".join(lines).strip()


def resolve_win_signing(
    env: Mapping[str, str] | None = None,
    *,
    require_signing: bool = False,
    skip_signing: bool = False,
) -> SigningConfig:
    if require_signing and skip_signing:
        raise SigningError("--require-signing and --skip-signing cannot be combined.")
    if skip_signing:
        return SigningConfig(enabled=False, reason="--skip-signing")
    source = os.environ if env is None else env
    user = (source.get("CERTUM_SIMPLYSIGN_USER") or "").strip()
    raw_secret = (source.get("CERTUM_SIMPLYSIGN_TOTP_SECRET") or "").strip()
    if not user and not raw_secret:
        if require_signing:
            raise SigningError(
                "--require-signing set, but CERTUM_SIMPLYSIGN_USER and CERTUM_SIMPLYSIGN_TOTP_SECRET "
                "are not configured (refusing an unsigned build)."
            )
        return SigningConfig(
            enabled=False,
            reason="CERTUM_SIMPLYSIGN_USER and CERTUM_SIMPLYSIGN_TOTP_SECRET are not configured",
        )
    if not user or not raw_secret:
        missing = "CERTUM_SIMPLYSIGN_TOTP_SECRET" if user else "CERTUM_SIMPLYSIGN_USER"
        raise SigningError(
            f"{missing} is not configured while the other half of the Certum credentials is "
            "(refusing a half-configured signing setup)."
        )
    if "|" in user:
        raise SigningError(
            "CERTUM_SIMPLYSIGN_USER must be the email of the Certum account (value not shown)."
        )
    seed = parse_totp_seed(raw_secret)
    return SigningConfig(
        enabled=True,
        user=user,
        seed=seed,
        raw_secret=raw_secret,
        card=(source.get("CERTUM_SIMPLYSIGN_CARD") or "").strip(),
        alias=(source.get("CERTUM_SIMPLYSIGN_ALIAS") or "").strip(),
        publisher=kitebar_publisher(source),
        timestamp_url=(source.get("KITEBAR_WIN_TIMESTAMP_URL") or "").strip() or DEFAULT_TIMESTAMP_URL,
        jsign_jar=(source.get("KITEBAR_JSIGN_JAR") or "").strip(),
        java_home=(source.get("JAVA_HOME") or "").strip(),
    )


def has_authenticode_signature(file_path: Path | str) -> bool:
    """Return True if the PE file has a valid in-bounds Security Directory (Authenticode table)."""
    path = Path(file_path)
    try:
        file_size = path.stat().st_size
        with path.open("rb") as fh:
            dos = fh.read(64)
            if len(dos) < 64 or dos[:2] != b"MZ":
                raise SigningError(f"{path} is not a Windows PE file")
            pe_offset = struct.unpack_from("<I", dos, 0x3C)[0]
            if pe_offset + 24 > file_size:
                raise SigningError(f"{path} has a truncated PE header")
            fh.seek(pe_offset)
            coff = fh.read(24)
            if len(coff) < 24 or coff[:4] != b"PE\0\0":
                raise SigningError(f"{path} is not a Windows PE file")
            opt_size = struct.unpack_from("<H", coff, 20)[0]
            if opt_size < 96 or pe_offset + 24 + opt_size > file_size:
                raise SigningError(f"{path} has a truncated PE optional header")
            opt = fh.read(opt_size)
            if len(opt) < opt_size:
                raise SigningError(f"{path} has a truncated PE optional header")
    except (OSError, struct.error) as exc:
        raise SigningError(f"Failed to inspect PE file {path}: {exc}") from None

    magic = struct.unpack_from("<H", opt, 0)[0]
    if magic not in (0x10B, 0x20B):
        raise SigningError(f"{path} has an unknown PE optional header (0x{magic:x})")
    directories = 112 if magic == 0x20B else 96
    if opt_size < directories:
        raise SigningError(f"{path} has a truncated PE optional header")
    num_rva_and_sizes = struct.unpack_from("<I", opt, directories - 4)[0]
    entry = directories + SECURITY_DIRECTORY_INDEX * 8
    if num_rva_and_sizes <= SECURITY_DIRECTORY_INDEX or opt_size < entry + 8:
        return False
    addr, size = struct.unpack_from("<II", opt, entry)
    if addr == 0 or size == 0:
        return False
    if addr + size > file_size:
        raise SigningError(f"{path} has an out-of-bounds PE Security Directory")
    return True


def collect_pe_files(paths: Sequence[Path]) -> list[Path]:
    found: set[Path] = set()
    for target in paths:
        if target.is_dir():
            for path in target.rglob("*"):
                if path.is_file() and path.suffix.lower() in (".exe", ".dll"):
                    found.add(path.resolve())
        else:
            found.add(target.resolve())
    return sorted(found)


def jsign_sign_args(config: SigningConfig, files: Sequence[Path | str]) -> list[str]:
    args = [
        "--storetype",
        "CERTUMCLOUD",
        "--storepass",
        f"env:{STOREPASS_ENV}",
    ]
    if config.card:
        args.extend(["--keystore", config.card])
    if config.alias:
        args.extend(["--alias", config.alias])
    args.extend([
        "--alg",
        "SHA-256",
        "--tsaurl",
        config.timestamp_url,
        "--tsmode",
        "RFC3161",
        "--tsretries",
        "3",
        "--tsretrywait",
        "10",
    ])
    args.extend(str(f) for f in files)
    return args


def _jsign_command(config: SigningConfig) -> tuple[str, list[str]]:
    if not config.jsign_jar:
        return "jsign", []
    jar = Path(config.jsign_jar)
    if not jar.is_file():
        raise SigningError(f"KITEBAR_JSIGN_JAR points at a missing file: {config.jsign_jar}")
    if config.java_home:
        java_name = "java.exe" if sys.platform == "win32" else "java"
        java_bin = Path(config.java_home) / "bin" / java_name
        return str(java_bin), ["-jar", str(jar)]
    return "java", ["-jar", str(jar)]


def _default_run(
    cmd: Sequence[str],
    *,
    env: Mapping[str, str],
    timeout_s: float = 60.0,
) -> CommandResult:
    try:
        completed = subprocess.run(
            list(cmd),
            env=dict(env),
            capture_output=True,
            text=True,
            errors="replace",
            timeout=timeout_s,
            check=False,
        )
        return CommandResult(completed.returncode, completed.stdout, completed.stderr)
    except subprocess.TimeoutExpired:
        # Never echo raw command lines or credentials in timeout errors.
        return CommandResult(1, "", "", failure=f"timed out after {timeout_s:.0f}s")
    except OSError as exc:
        return CommandResult(1, "", "", failure=exc.strerror or type(exc).__name__)


def verify_authenticode(
    files: Sequence[Path | str],
    *,
    publisher: str | None = None,
    run: Callable[..., CommandResult] = _default_run,
    env: Mapping[str, str] | None = None,
    log: Callable[[str], None] = print,
    timeout_s: float = 60.0,
) -> None:
    if not files:
        return
    expected = publisher or kitebar_publisher()
    str_files = [str(f) for f in files]
    encoded = base64.b64encode(VERIFY_PS_SCRIPT.encode("utf-16-le")).decode("ascii")
    # Remove pwsh 7's PSModulePath so Windows PowerShell 5.1 loads Microsoft.PowerShell.Security cleanly.
    clean_env = without_ps_module_path(without_signing_credentials(os.environ if env is None else env))
    clean_env["KITEBAR_VERIFY_FILES"] = json.dumps(str_files)
    res = run(
        [
            "powershell.exe",
            "-NoProfile",
            "-NonInteractive",
            "-ExecutionPolicy",
            "Bypass",
            "-EncodedCommand",
            encoded,
        ],
        env=clean_env,
        timeout_s=max(1.0, float(timeout_s)),
    )
    rows = None
    try:
        parsed = json.loads(res.stdout)
        if isinstance(parsed, list):
            rows = parsed
    except ValueError:
        rows = None
    if res.returncode != 0 or rows is None or len(rows) != len(str_files):
        raise SigningError(
            f"Get-AuthenticodeSignature did not report on {len(str_files)} file(s) "
            f"(exit {res.returncode}{', ' + res.failure if res.failure else ''}):\n{res.output.strip()}"
        )
    faults: list[str] = []
    for path, row in zip(str_files, rows):
        status = row.get("status") or ""
        message = (row.get("message") or "no message").split(". ")[0]
        timestamper = row.get("timestamper") or ""
        actual_pub = row.get("publisher")
        thumbprint = row.get("thumbprint") or ""
        signer = row.get("signer") or ""
        if status != "Valid":
            faults.append(f"{path}: signature status {status or '(none)'} ({message})")
        elif not timestamper:
            faults.append(
                f"{path}: signature has no timestamp (it would stop being valid when the certificate expires)"
            )
        elif actual_pub != expected:
            faults.append(
                f'{path}: signed by "{actual_pub or ""}" [{thumbprint}], expected "{expected}"'
            )
        else:
            log(f"Verified {Path(path).name}: {signer} [{thumbprint}], timestamped by {timestamper}")
    if faults:
        raise SigningError("Authenticode verification failed:\n" + "\n".join(faults))


def seconds_until_next_totp_window(now: float) -> float:
    remainder = now % TOTP_STEP_S
    return (TOTP_STEP_S - remainder) + 1.0


class WinSigner:
    def __init__(
        self,
        config: SigningConfig,
        *,
        platform: str | None = None,
        run: Callable[..., CommandResult] = _default_run,
        sleep: Callable[[float], None] = time.sleep,
        clock: Callable[[], float] = time.time,
        monotonic: Callable[[], float] = time.monotonic,
        deadline: float | None = None,
        log: Callable[[str], None] = print,
        attempt_waits_s: Sequence[float] = SIGN_ATTEMPT_WAITS_S,
        base_env: Mapping[str, str] | None = None,
    ) -> None:
        self.config = config
        self.enabled = config.enabled
        self.reason = config.reason
        self._platform = sys.platform if platform is None else platform
        self._run = run
        self._sleep = sleep
        self._clock = clock
        self._monotonic = monotonic
        self._log = log
        self._attempt_waits_s = tuple(attempt_waits_s)
        self._tool_env = without_signing_credentials(os.environ if base_env is None else base_env)
        self._redact = make_redactor(config.secrets)
        self._last_totp_slot: int | None = None
        self._jsign_cmd: tuple[str, list[str]] = ("", [])

        if not self.enabled:
            return
        if self._platform != "win32":
            raise SigningError(
                f"Authenticode signing requires Windows (running on {self._platform}); "
                "pass --skip-signing for an unsigned package."
            )
        self._jsign_cmd = _jsign_command(config)
        cmd, prefix = self._jsign_cmd
        help_timeout = 60.0
        if deadline is not None:
            remaining = deadline - self._monotonic()
            if remaining <= 0:
                raise SigningError("Signing time budget exhausted before Jsign --help.")
            help_timeout = min(help_timeout, remaining)
        help_res = self._run([cmd, *prefix, "--help"], env=self._tool_env, timeout_s=help_timeout)
        if deadline is not None and self._monotonic() > deadline:
            raise SigningError("Signing time budget exhausted during Jsign --help.")
        if help_res.returncode != 0:
            raise SigningError(
                f"Cannot run Jsign ({cmd} {' '.join(prefix)}): "
                f"{self._redact(help_res.failure) or f'exit {help_res.returncode}'}. "
                "Set KITEBAR_JSIGN_JAR to a Jsign 8.0+ jar or put `jsign` on PATH."
            )
        if not re.search(r"\bCERTUMCLOUD\b", help_res.output):
            raise SigningError(
                "This Jsign has no CERTUMCLOUD keystore: Certum SimplySign requires Jsign 8.0 or newer."
            )

    def wait_for_next_totp_window(self, *, force: bool = False, deadline: float | None = None) -> None:
        if not self.enabled:
            return
        wall_now = self._clock()
        slot = int(wall_now // TOTP_STEP_S)
        if force or (self._last_totp_slot is not None and slot <= self._last_totp_slot):
            wait_s = seconds_until_next_totp_window(wall_now)
            mono_now = self._monotonic()
            if deadline is not None and (deadline - mono_now - wait_s) < MIN_SIGN_ATTEMPT_S:
                raise SigningError(
                    f"Insufficient signing time budget remaining to wait {wait_s:.1f}s for next TOTP window."
                )
            self._log(f"Waiting {wait_s:.1f}s for the next Certum SimplySign TOTP window ...")
            self._sleep(wait_s)

    def sign_files(
        self,
        files: Sequence[Path | str],
        *,
        wait_totp_window: bool = False,
        deadline: float | None = None,
    ) -> None:
        if not self.enabled or not files:
            return
        paths = [Path(f) for f in files]
        if wait_totp_window:
            self.wait_for_next_totp_window(force=True, deadline=deadline)
        elif self._last_totp_slot is not None:
            self.wait_for_next_totp_window(force=False, deadline=deadline)

        cmd, prefix = self._jsign_cmd
        jsign_env = dict(self._tool_env)
        jsign_env[STOREPASS_ENV] = f"{self.config.user}|{self.config.seed}"

        for attempt, wait_s in enumerate(self._attempt_waits_s):
            pending = [p for p in paths if not has_authenticode_signature(p)]
            if not pending:
                break
            if wait_s > 0:
                mono_now = self._monotonic()
                if deadline is not None and (deadline - mono_now - wait_s) < MIN_SIGN_ATTEMPT_S:
                    raise SigningError(
                        f"Insufficient signing time budget remaining to retry after {int(round(wait_s))} s."
                    )
                self._log(f"Retrying Authenticode signing in {int(round(wait_s))} s ...")
                self._sleep(wait_s)
            timeout_s = float(JSIGN_TIMEOUT_S)
            if deadline is not None:
                remaining = deadline - self._monotonic()
                if remaining < MIN_SIGN_ATTEMPT_S:
                    raise SigningError(
                        f"Signing time budget exhausted ({max(0.0, remaining):.1f}s left < {MIN_SIGN_ATTEMPT_S:.0f}s minimum)."
                    )
                timeout_s = min(timeout_s, remaining)
            self._log(
                f"Signing {len(pending)} file(s) with Certum SimplySign "
                f"(attempt {attempt + 1}/{len(self._attempt_waits_s)}) ..."
            )
            res = self._run(
                [cmd, *prefix, *jsign_sign_args(self.config, pending)],
                env=jsign_env,
                timeout_s=timeout_s,
            )
            # Record TOTP slot AFTER Jsign returns so a call crossing a 30 s boundary waits properly.
            self._last_totp_slot = int(self._clock() // TOTP_STEP_S)
            output = without_stack_frames(self._redact(res.output))
            reason = self._redact(res.failure) if res.failure else f"exit {res.returncode}"
            if res.returncode == 0:
                if output:
                    self._log(output)
                break
            failure = f"Jsign failed ({reason}):\n{output}"
            misconfigured = bool(re.search(r"IllegalArgumentException|Unrecognized option", res.output))
            if misconfigured or attempt == len(self._attempt_waits_s) - 1:
                suffix = (
                    ""
                    if misconfigured
                    else f"\nAuthenticode signing still failing after {len(self._attempt_waits_s)} attempts."
                )
                raise SigningError(f"{failure}{suffix}")
            self._log(failure)

        verify_timeout = 60.0
        if deadline is not None:
            remaining = deadline - self._monotonic()
            if remaining <= 0:
                raise SigningError("Signing time budget exhausted before Authenticode verification.")
            verify_timeout = min(verify_timeout, remaining)
        verify_authenticode(
            paths,
            publisher=self.config.publisher,
            run=self._run,
            env=self._tool_env,
            log=self._log,
            timeout_s=verify_timeout,
        )
        if deadline is not None and self._monotonic() > deadline:
            raise SigningError("Signing time budget exhausted during final Authenticode verification.")


def _package_and_sign(
    stage_dir: Path,
    output_exe: Path,
    version: str,
    build: int | None,
    *,
    require_signing: bool,
    skip_signing: bool,
    icon: Path | None,
    budget_seconds: float | None = None,
    signer_cls=WinSigner,
    monotonic: Callable[[], float] = time.monotonic,
    clock: Callable[[], float] = time.time,
    run: Callable[..., CommandResult] = _default_run,
    sleep: Callable[[float], None] = time.sleep,
    platform: str | None = None,
) -> None:
    import win_installer

    win_installer.verify_stage_dir(stage_dir, require_uninstaller=True)
    config = resolve_win_signing(require_signing=require_signing, skip_signing=skip_signing)
    budget = SIGNING_TOTAL_BUDGET_S if budget_seconds is None else float(budget_seconds)
    deadline = monotonic() + budget if config.enabled else None
    signer = signer_cls(
        config,
        platform=platform,
        run=run,
        sleep=sleep,
        clock=clock,
        monotonic=monotonic,
        deadline=deadline,
    )
    if signer.enabled:
        batch1 = [
            stage_dir / "Kitebar.exe",
            stage_dir / win_installer.UPDATER_NAME,
            stage_dir / win_installer.UNINSTALLER_NAME,
        ]
        signer.sign_files(batch1, deadline=deadline)
    else:
        print(f"Authenticode signing skipped: {signer.reason}.", flush=True)

    nsis_timeout = 180
    if deadline is not None:
        remaining = deadline - monotonic()
        if remaining <= 0:
            raise SigningError("Signing time budget exhausted before packaging Setup.exe.")
        nsis_timeout = max(1, int(min(nsis_timeout, remaining)))
    win_installer.build_setup_exe(stage_dir, output_exe, version, build=build, icon=icon, timeout=nsis_timeout)

    if signer.enabled:
        signer.sign_files([output_exe], wait_totp_window=False, deadline=deadline)


def main(argv: Sequence[str] | None = None) -> int:
    raw_args = list(sys.argv[1:] if argv is None else argv)
    try:
        if raw_args and raw_args[0] == "package-and-sign":
            parser = argparse.ArgumentParser(description=__doc__)
            parser.add_argument("command")
            parser.add_argument("--stage-dir", type=Path, required=True)
            parser.add_argument("--output", type=Path, required=True)
            parser.add_argument("--version", required=True)
            parser.add_argument("--build", type=int)
            parser.add_argument("--icon", type=Path)
            parser.add_argument("--require-signing", action="store_true")
            parser.add_argument("--skip-signing", action="store_true")
            parser.add_argument("--budget-seconds", type=float)
            args = parser.parse_args(raw_args)
            _package_and_sign(
                args.stage_dir.resolve(),
                args.output.resolve(),
                args.version,
                args.build,
                require_signing=args.require_signing,
                skip_signing=args.skip_signing,
                icon=args.icon,
                budget_seconds=args.budget_seconds,
            )
            return 0

        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("--require-signing", action="store_true")
        parser.add_argument("--skip-signing", action="store_true")
        parser.add_argument("--verify", action="store_true")
        parser.add_argument("--expected-publisher")
        parser.add_argument("--wait-totp-window", action="store_true")
        parser.add_argument("paths", nargs="+", type=Path)
        args = parser.parse_args(raw_args)

        if args.verify:
            if sys.platform != "win32":
                raise SigningError(f"Get-AuthenticodeSignature needs Windows (running on {sys.platform}).")
            files = collect_pe_files(args.paths)
            verify_authenticode(files, publisher=args.expected_publisher)
            print(f"All {len(files)} file(s) carry a valid, timestamped signature of their expected publisher.")
            return 0

        config = resolve_win_signing(require_signing=args.require_signing, skip_signing=args.skip_signing)
        signer = WinSigner(config)
        if not signer.enabled:
            print(f"Authenticode signing skipped: {signer.reason}.")
            return 0
        signer.sign_files([p.resolve() for p in args.paths], wait_totp_window=args.wait_totp_window)
        return 0
    except SigningError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
