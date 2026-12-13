#!/usr/bin/env python3
"""Sign and verify Kitebar release manifests (`latest-<platform>.json`) with Ed25519.

Zero third-party dependencies: uses Python standard library + `openssl pkeyutl` with
RFC 8410 Ed25519 PKCS#8 / SubjectPublicKeyInfo DER framing.
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

# RFC 8410 Ed25519 DER prefixes
ED25519_PKCS8_PREFIX = bytes.fromhex("302e020100300506032b657004220420")
ED25519_SPKI_PREFIX = bytes.fromhex("302a300506032b6570032100")

VALID_KINDS = ("macos-arm64", "windows-x64")
DEFAULT_VALID_DAYS = 365


def _b64_decode_exact(text: str, expected_len: int, label: str) -> bytes:
    try:
        raw = base64.b64decode(text.strip(), validate=True)
    except Exception as exc:
        raise ValueError(f"invalid base64 for {label}: {exc}") from exc
    if len(raw) != expected_len:
        raise ValueError(f"{label} must be {expected_len} bytes, got {len(raw)}")
    return raw


_OPENSSL_BIN: str | None = None


def _find_openssl() -> str:
    """Locate an OpenSSL 3/1.1 binary that supports Ed25519 `pkeyutl -rawin` (skipping macOS LibreSSL)."""
    global _OPENSSL_BIN
    if _OPENSSL_BIN is not None:
        return _OPENSSL_BIN
    candidates: list[str] = []
    if env_bin := os.environ.get("OPENSSL_BIN", "").strip():
        candidates.append(env_bin)
    if sys.platform == "darwin":
        candidates.extend([
            "/opt/homebrew/opt/openssl@3/bin/openssl",
            "/usr/local/opt/openssl@3/bin/openssl",
            "/opt/homebrew/opt/openssl/bin/openssl",
            "/usr/local/opt/openssl/bin/openssl",
        ])
    elif sys.platform == "win32":
        prog = os.environ.get("ProgramFiles", r"C:\Program Files")
        candidates.append(str(Path(prog) / "Git" / "usr" / "bin" / "openssl.exe"))
    if found := shutil.which("openssl"):
        candidates.append(found)

    seen: set[str] = set()
    for cand in candidates:
        if not cand or cand in seen or not Path(cand).is_file():
            continue
        seen.add(cand)
        probe = subprocess.run([cand, "version"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if probe.returncode == 0 and "LibreSSL" not in probe.stdout:
            _OPENSSL_BIN = cand
            return cand
    raise RuntimeError("OpenSSL 1.1.1+ / 3.x with Ed25519 support is required (macOS LibreSSL does not support pkeyutl -rawin)")


def _run_openssl(args: list[str], input_bytes: bytes | None = None) -> bytes:
    proc = subprocess.run(
        [_find_openssl(), *args],
        input=input_bytes,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    if proc.returncode != 0:
        err = proc.stderr.decode("utf-8", errors="replace").strip()
        raise RuntimeError(f"openssl {' '.join(args)} failed: {err}")
    return proc.stdout


def derive_pubkey(seed32: bytes) -> bytes:
    if len(seed32) != 32:
        raise ValueError("Ed25519 seed must be 32 bytes")
    pkcs8_der = ED25519_PKCS8_PREFIX + seed32
    with tempfile.TemporaryDirectory(prefix="kitebar-sign-") as td:
        key_path = Path(td) / "priv.der"
        key_path.write_bytes(pkcs8_der)
        spki_der = _run_openssl(["pkey", "-inform", "DER", "-in", str(key_path), "-pubout", "-outform", "DER"])
    if not spki_der.startswith(ED25519_SPKI_PREFIX) or len(spki_der) != len(ED25519_SPKI_PREFIX) + 32:
        raise RuntimeError("unexpected Ed25519 SPKI DER length from openssl")
    return spki_der[len(ED25519_SPKI_PREFIX):]


def key_id_from_pubkey(pub32: bytes) -> str:
    if len(pub32) != 32:
        raise ValueError("Ed25519 public key must be 32 bytes")
    return hashlib.sha256(pub32).hexdigest()[:16]


def sign_bytes(seed32: bytes, message: bytes) -> bytes:
    if len(seed32) != 32:
        raise ValueError("Ed25519 seed must be 32 bytes")
    pkcs8_der = ED25519_PKCS8_PREFIX + seed32
    with tempfile.TemporaryDirectory(prefix="kitebar-sign-") as td:
        td_path = Path(td)
        key_path = td_path / "priv.der"
        msg_path = td_path / "msg.bin"
        sig_path = td_path / "sig.bin"
        key_path.write_bytes(pkcs8_der)
        msg_path.write_bytes(message)
        _run_openssl([
            "pkeyutl", "-sign",
            "-keyform", "DER", "-inkey", str(key_path),
            "-rawin", "-in", str(msg_path), "-out", str(sig_path),
        ])
        sig = sig_path.read_bytes()
    if len(sig) != 64:
        raise RuntimeError(f"expected 64-byte Ed25519 signature, got {len(sig)}")
    return sig


def verify_bytes(pub32: bytes, message: bytes, sig64: bytes) -> bool:
    if len(pub32) != 32 or len(sig64) != 64:
        return False
    spki_der = ED25519_SPKI_PREFIX + pub32
    with tempfile.TemporaryDirectory(prefix="kitebar-verify-") as td:
        td_path = Path(td)
        pub_path = td_path / "pub.der"
        msg_path = td_path / "msg.bin"
        sig_path = td_path / "sig.bin"
        pub_path.write_bytes(spki_der)
        msg_path.write_bytes(message)
        sig_path.write_bytes(sig64)
        proc = subprocess.run(
            [
                _find_openssl(), "pkeyutl", "-verify",
                "-pubin", "-keyform", "DER", "-inkey", str(pub_path),
                "-rawin", "-in", str(msg_path), "-sigfile", str(sig_path),
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        return proc.returncode == 0


def canonical_json(obj: dict) -> bytes:
    """RFC 8785-compatible compact sorted-key UTF-8 JSON for ASCII/standard metadata objects."""
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=False).encode("utf-8")


def sha256_file(path: Path) -> tuple[str, int]:
    h = hashlib.sha256()
    total = 0
    with path.open("rb") as fh:
        while True:
            chunk = fh.read(65536)
            if not chunk:
                break
            h.update(chunk)
            total += len(chunk)
    return h.hexdigest(), total


def build_signed_manifest(
    *,
    kind: str,
    version: str,
    build: int,
    file_name: str,
    sha256_hex: str,
    size: int,
    seed_b64: str,
    notes_url: str | None = None,
    expires: int | None = None,
    valid_days: int = DEFAULT_VALID_DAYS,
    include_notes_url: bool = True,
) -> dict:
    if kind not in VALID_KINDS:
        raise ValueError(f"unsupported kind {kind!r}; expected one of {VALID_KINDS}")
    if not version or any(ch.isspace() for ch in version):
        raise ValueError(f"invalid version {version!r}")
    if build <= 0:
        raise ValueError(f"build must be positive, got {build}")
    if not file_name or "/" in file_name or "\\" in file_name or ".." in file_name:
        raise ValueError(f"invalid artifact filename {file_name!r}")
    if len(sha256_hex) != 64 or any(c not in "0123456789abcdef" for c in sha256_hex):
        raise ValueError("sha256 must be 64 lowercase hex characters")
    if size <= 0:
        raise ValueError(f"size must be positive, got {size}")
    if valid_days <= 0:
        raise ValueError(f"valid_days must be positive, got {valid_days}")

    resolved_expires = int(time.time()) + valid_days * 86400 if expires is None else int(expires)
    if resolved_expires <= 0:
        raise ValueError(f"expires must be a positive unix timestamp, got {resolved_expires}")

    resolved_notes = notes_url or f"https://github.com/AFK-surf/kitebar/releases/tag/v{version}"
    if include_notes_url and not resolved_notes.startswith("https://"):
        raise ValueError("notes_url must start with https://")

    seed32 = _b64_decode_exact(seed_b64, 32, "KITEBAR_SIGN_KEY")
    pub32 = derive_pubkey(seed32)
    kid = key_id_from_pubkey(pub32)

    release_payload = {
        "build": build,
        "expires": resolved_expires,
        "file": file_name,
        "kind": kind,
        "sha256": sha256_hex,
        "size": size,
        "version": version,
    }
    if include_notes_url:
        release_payload["notes_url"] = resolved_notes
    release_bytes = canonical_json(release_payload)
    sig64 = sign_bytes(seed32, release_bytes)

    outer = {
        "file": file_name,
        "sha256": sha256_hex,
        "signed": {
            "key": kid,
            "release": base64.b64encode(release_bytes).decode("ascii"),
            "signature": base64.b64encode(sig64).decode("ascii"),
        },
        "size": size,
        "version": version,
        "versionCode": build,
    }
    if include_notes_url:
        outer["notes_url"] = resolved_notes
    return outer


def verify_manifest(
    manifest: dict,
    pubkey_b64: str,
    expected_kind: str | None = None,
    now_unix: int | None = None,
) -> dict:
    pub32 = _b64_decode_exact(pubkey_b64, 32, "pubkey")
    expected_kid = key_id_from_pubkey(pub32)

    if manifest.get("deltas"):
        raise ValueError("unsigned outer deltas are not allowed")

    signed = manifest.get("signed")
    if not isinstance(signed, dict):
        raise ValueError("manifest missing signed block")
    kid = signed.get("key")
    rel_b64 = signed.get("release")
    sig_b64 = signed.get("signature")
    if kid != expected_kid:
        raise ValueError(f"key id mismatch: got {kid!r}, expected {expected_kid!r}")
    if not isinstance(rel_b64, str) or not isinstance(sig_b64, str):
        raise ValueError("signed.release and signed.signature must be base64 strings")

    release_bytes = base64.b64decode(rel_b64, validate=True)
    sig64 = _b64_decode_exact(sig_b64, 64, "signature")
    if not verify_bytes(pub32, release_bytes, sig64):
        raise ValueError("Ed25519 signature verification failed")

    release = json.loads(release_bytes.decode("utf-8"))
    if expected_kind is not None and release.get("kind") != expected_kind:
        raise ValueError(f"kind mismatch: got {release.get('kind')!r}, expected {expected_kind!r}")
    expires = release.get("expires")
    if not isinstance(expires, int) or isinstance(expires, bool) or expires <= 0:
        raise ValueError("signed release missing valid positive expires timestamp")
    now = int(time.time()) if now_unix is None else int(now_unix)
    if now <= 0 or now > expires:
        raise ValueError(f"signed release manifest expired at {expires} (now={now})")
    if release.get("build") != manifest.get("versionCode"):
        raise ValueError("signed build does not match outer versionCode")
    if release.get("version") != manifest.get("version"):
        raise ValueError("signed version does not match outer version")
    if release.get("file") != manifest.get("file"):
        raise ValueError("signed file does not match outer file")
    if release.get("sha256") != manifest.get("sha256"):
        raise ValueError("signed sha256 does not match outer sha256")
    if release.get("size") != manifest.get("size"):
        raise ValueError("signed size does not match outer size")
    return release


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--verify", action="store_true", help="verify an existing manifest JSON file")
    parser.add_argument("--manifest", type=Path, help="manifest path (for --verify)")
    parser.add_argument("--pubkey", help="base64 32-byte Ed25519 public key (for --verify)")
    parser.add_argument("--now", type=int, help="override unix timestamp for --verify expiry check")
    parser.add_argument("--kind", choices=VALID_KINDS, help="platform kind")
    parser.add_argument("--version", help="semver string, e.g. 0.1.2")
    parser.add_argument("--build", type=int, help="positive monotonic build number")
    parser.add_argument("--artifact", type=Path, help="path to release zip artifact")
    parser.add_argument("--file", dest="file_name", help="artifact filename override (defaults to artifact basename)")
    parser.add_argument("--sha256", help="artifact SHA-256 hex override (when --artifact is omitted)")
    parser.add_argument("--size", type=int, help="artifact byte size override (when --artifact is omitted)")
    parser.add_argument("--notes-url", help="optional https:// release notes URL")
    parser.add_argument("--expires", type=int, help="explicit unix expiry timestamp (defaults to now + valid-days)")
    parser.add_argument("--valid-days", type=int, default=DEFAULT_VALID_DAYS,
                        help=f"manifest validity window in days (default: {DEFAULT_VALID_DAYS})")
    parser.add_argument("--out", type=Path, help="output path for signed manifest JSON (stdout if omitted)")
    args = parser.parse_args(argv)

    if args.verify:
        if not args.manifest or not args.pubkey:
            parser.error("--verify requires --manifest and --pubkey")
        data = json.loads(args.manifest.read_text(encoding="utf-8"))
        release = verify_manifest(data, args.pubkey, expected_kind=args.kind, now_unix=args.now)
        print(json.dumps({"ok": True, "release": release}, sort_keys=True, separators=(",", ":")))
        return 0

    if not args.kind or not args.version or args.build is None:
        parser.error("signing requires --kind, --version, and --build")
    seed_b64 = os.environ.get("KITEBAR_SIGN_KEY", "").strip()
    if not seed_b64:
        raise SystemExit("KITEBAR_SIGN_KEY environment variable is required")

    if args.artifact is not None:
        digest, size = sha256_file(args.artifact)
        file_name = args.file_name or args.artifact.name
    else:
        if not args.file_name or not args.sha256 or args.size is None:
            parser.error("either --artifact or all of --file, --sha256, --size are required")
        digest, size, file_name = args.sha256, args.size, args.file_name

    manifest = build_signed_manifest(
        kind=args.kind,
        version=args.version,
        build=args.build,
        file_name=file_name,
        sha256_hex=digest,
        size=size,
        seed_b64=seed_b64,
        notes_url=args.notes_url,
        expires=args.expires,
        valid_days=args.valid_days,
    )
    rendered = canonical_json(manifest).decode("utf-8") + "\n"
    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(rendered, encoding="utf-8")
    else:
        sys.stdout.write(rendered)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
