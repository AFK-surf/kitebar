import json
from pathlib import Path
import struct
import tempfile
import unittest

import sign_win


def make_fake_pe(path: Path, *, signed: bool = False, magic: int = 0x20B) -> Path:
    """Create a minimal PE32/PE32+ binary header with an in-bounds optional Security Directory."""
    dos = bytearray(64)
    dos[0:2] = b"MZ"
    struct.pack_into("<I", dos, 0x3C, 64)
    head = bytearray(24 + 240)
    head[0:4] = b"PE\0\0"
    struct.pack_into("<H", head, 20, 240)  # SizeOfOptionalHeader
    struct.pack_into("<H", head, 24, magic)
    directories = 24 + (112 if magic == 0x20B else 96)
    struct.pack_into("<I", head, directories - 4, 16)
    cert_offset = len(dos) + len(head)
    cert_len = 128 if signed else 0
    if signed:
        entry = directories + sign_win.SECURITY_DIRECTORY_INDEX * 8
        struct.pack_into("<II", head, entry, cert_offset, cert_len)
    path.write_bytes(bytes(dos) + bytes(head) + (b"\x00" * cert_len))
    return path


class SignWinTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)

    def test_resolve_unconfigured_skips_unless_required(self):
        cfg = sign_win.resolve_win_signing({})
        self.assertFalse(cfg.enabled)
        self.assertIn("not configured", cfg.reason)
        with self.assertRaisesRegex(sign_win.SigningError, "refusing an unsigned build"):
            sign_win.resolve_win_signing({}, require_signing=True)

    def test_resolve_half_configured_rejected(self):
        with self.assertRaisesRegex(sign_win.SigningError, "CERTUM_SIMPLYSIGN_TOTP_SECRET"):
            sign_win.resolve_win_signing({"CERTUM_SIMPLYSIGN_USER": "dev@example.com"})
        with self.assertRaisesRegex(sign_win.SigningError, "CERTUM_SIMPLYSIGN_USER"):
            sign_win.resolve_win_signing({"CERTUM_SIMPLYSIGN_TOTP_SECRET": "JBSWY3DPEHPK3PXP"})

    def test_resolve_require_and_skip_conflict(self):
        with self.assertRaisesRegex(sign_win.SigningError, "cannot be combined"):
            sign_win.resolve_win_signing({}, require_signing=True, skip_signing=True)

    def test_parse_totp_seed_base32_and_otpauth(self):
        self.assertEqual(sign_win.parse_totp_seed("JBSW Y3DP-EHPK 3PXP"), "JBSWY3DPEHPK3PXP")
        uri = "otpauth://totp/Certum:dev@example.com?secret=JBSWY3DPEHPK3PXP&issuer=Certum"
        self.assertEqual(sign_win.parse_totp_seed(uri), "JBSWY3DPEHPK3PXP")
        with self.assertRaises(sign_win.SigningError) as ctx:
            sign_win.parse_totp_seed("otpauth://totp/Certum?issuer=Certum")
        self.assertNotIn("otpauth", str(ctx.exception).replace("otpauth:// URI", ""))
        with self.assertRaises(sign_win.SigningError) as ctx2:
            sign_win.parse_totp_seed("not-valid-base32-!@#")
        self.assertNotIn("!@#", str(ctx2.exception))

    def test_resolve_rejects_pipe_in_user_without_leaking(self):
        with self.assertRaises(sign_win.SigningError) as ctx:
            sign_win.resolve_win_signing({
                "CERTUM_SIMPLYSIGN_USER": "bad|user@example.com",
                "CERTUM_SIMPLYSIGN_TOTP_SECRET": "JBSWY3DPEHPK3PXP",
            })
        self.assertNotIn("bad|user", str(ctx.exception))

    def test_redactor_includes_card_alias_and_strips_env(self):
        cfg = sign_win.resolve_win_signing({
            "CERTUM_SIMPLYSIGN_USER": "dev@example.com",
            "CERTUM_SIMPLYSIGN_TOTP_SECRET": "otpauth://totp/X?secret=JBSWY3DPEHPK3PXP",
            "CERTUM_SIMPLYSIGN_CARD": "CARD-998877",
            "CERTUM_SIMPLYSIGN_ALIAS": "ALIAS-SECRET-01",
            "PATH": "/bin",
        })
        redact = sign_win.make_redactor(cfg.secrets)
        raw = (
            f"bad storepass={cfg.user}|{cfg.seed} user={cfg.user} seed={cfg.seed} "
            f"uri={cfg.raw_secret} card={cfg.card} alias={cfg.alias}"
        )
        cleaned = redact(raw)
        for secret in cfg.secrets:
            self.assertNotIn(secret, cleaned)
        env = {
            "CERTUM_SIMPLYSIGN_USER": "dev@example.com",
            "CERTUM_SIMPLYSIGN_TOTP_SECRET": "JBSWY3DPEHPK3PXP",
            "CERTUM_SIMPLYSIGN_CARD": "1",
            "CERTUM_SIMPLYSIGN_ALIAS": "a",
            "KITEBAR_JSIGN_STOREPASS": "secret",
            "PSModulePath": "C:\\pwsh",
            "PATH": "/bin",
        }
        stripped = sign_win.without_signing_credentials(env)
        self.assertEqual(set(stripped.keys()), {"PSModulePath", "PATH"})
        self.assertEqual(set(sign_win.without_ps_module_path(stripped).keys()), {"PATH"})

    def test_pe_signature_directory_detection_and_truncation(self):
        pe64_unsigned = make_fake_pe(self.tmp / "u64.exe", signed=False, magic=0x20B)
        pe64_signed = make_fake_pe(self.tmp / "s64.exe", signed=True, magic=0x20B)
        pe32_signed = make_fake_pe(self.tmp / "s32.exe", signed=True, magic=0x10B)
        self.assertFalse(sign_win.has_authenticode_signature(pe64_unsigned))
        self.assertTrue(sign_win.has_authenticode_signature(pe64_signed))
        self.assertTrue(sign_win.has_authenticode_signature(pe32_signed))

        bad = self.tmp / "notpe.bin"
        bad.write_bytes(b"hello world" * 10)
        with self.assertRaisesRegex(sign_win.SigningError, "not a Windows PE"):
            sign_win.has_authenticode_signature(bad)

        trunc_opt = self.tmp / "trunc_opt.exe"
        dos = bytearray(64)
        dos[0:2] = b"MZ"
        struct.pack_into("<I", dos, 0x3C, 64)
        coff = bytearray(24)
        coff[0:4] = b"PE\0\0"
        struct.pack_into("<H", coff, 20, 240)
        trunc_opt.write_bytes(bytes(dos) + bytes(coff) + b"\x00" * 10)
        with self.assertRaisesRegex(sign_win.SigningError, "truncated"):
            sign_win.has_authenticode_signature(trunc_opt)

        oob_cert = self.tmp / "oob_cert.exe"
        make_fake_pe(oob_cert, signed=True, magic=0x20B)
        oob_cert.write_bytes(oob_cert.read_bytes()[:-10])
        with self.assertRaisesRegex(sign_win.SigningError, "out-of-bounds"):
            sign_win.has_authenticode_signature(oob_cert)

    def test_sign_files_retries_skips_signed_and_cross_boundary_totp(self):
        f1 = make_fake_pe(self.tmp / "Kitebar.exe", signed=False)
        f2 = make_fake_pe(self.tmp / "kitebar-updater.exe", signed=False)
        f3 = make_fake_pe(self.tmp / "Setup.exe", signed=False)
        env = {
            "CERTUM_SIMPLYSIGN_USER": "dev@example.com",
            "CERTUM_SIMPLYSIGN_TOTP_SECRET": "JBSWY3DPEHPK3PXP",
            "CERTUM_SIMPLYSIGN_CARD": "CARD-42",
            "CERTUM_SIMPLYSIGN_ALIAS": "ALIAS-42",
            "KITEBAR_WIN_SIGN_PUBLISHER": "Open Source Developer Peng Xiao",
        }
        calls = []
        sleeps = []
        logs = []
        # Start at t=29.0s (slot 0); Jsign returns at t=31.0s (slot 1) to verify cross-boundary wait!
        now_box = [29.0]

        def fake_run(cmd, *, env, timeout_s=60.0):
            calls.append((cmd, dict(env)))
            if "--help" in cmd:
                return sign_win.CommandResult(0, "Keystore types: CERTUMCLOUD", "")
            if cmd[0] == "powershell.exe":
                files = json.loads(env["KITEBAR_VERIFY_FILES"])
                rows = [
                    {
                        "status": "Valid",
                        "message": "Signature verified.",
                        "publisher": "Open Source Developer Peng Xiao",
                        "signer": "CN=Open Source Developer Peng Xiao",
                        "thumbprint": "ABCD",
                        "timestamper": "CN=Certum Timestamp",
                    }
                    for _ in files
                ]
                return sign_win.CommandResult(0, json.dumps(rows), "")
            sign_calls = [c for c in calls if "CERTUMCLOUD" in c[0]]
            if len(sign_calls) == 1:
                now_box[0] = 31.0  # Crossed 30s boundary during attempt 1
                make_fake_pe(f1, signed=True)
                return sign_win.CommandResult(
                    1,
                    "",
                    "OTP rejected for dev@example.com|JBSWY3DPEHPK3PXP CARD-42 ALIAS-42",
                    failure="failure CARD-42 ALIAS-42",
                )
            for arg in cmd:
                if arg.endswith(".exe"):
                    make_fake_pe(Path(arg), signed=True)
            return sign_win.CommandResult(0, "signed ok", "")

        def fake_sleep(seconds):
            sleeps.append(seconds)
            now_box[0] += seconds

        cfg = sign_win.resolve_win_signing(env)
        signer = sign_win.WinSigner(
            cfg,
            platform="win32",
            run=fake_run,
            sleep=fake_sleep,
            clock=lambda: now_box[0],
            log=logs.append,
            base_env=env,
        )
        signer.sign_files([f1, f2])
        sign_cmds = [cmd for cmd, _ in calls if "CERTUMCLOUD" in cmd]
        self.assertEqual(len(sign_cmds), 2)
        self.assertNotIn(str(f1), sign_cmds[1])
        self.assertIn(str(f2), sign_cmds[1])
        joined_logs = "\n".join(logs)
        for leaked in ("dev@example.com", "JBSWY3DPEHPK3PXP", "CARD-42", "ALIAS-42"):
            self.assertNotIn(leaked, joined_logs)

        # Simulate batch 2 starting immediately at t=64.0s (same slot 2 as when attempt 2 returned at 63.0s)
        # Note: clock strictly moves forward (monotonic): 29 -> 31 -> 63 -> 64 -> 91.
        now_box[0] = 64.0
        sleeps_before = len(sleeps)
        signer.sign_files([f3])
        self.assertGreater(len(sleeps), sleeps_before)
        # Must wait until next 30s window (~27s from t=64s to t=91s).
        self.assertAlmostEqual(sleeps[sleeps_before], 27.0, places=1)

    def test_sign_files_total_budget_exhaustion_and_first_attempt_cross_boundary(self):
        f1 = make_fake_pe(self.tmp / "a.exe", signed=False)
        f2 = make_fake_pe(self.tmp / "b.exe", signed=False)
        env = {
            "CERTUM_SIMPLYSIGN_USER": "dev@example.com",
            "CERTUM_SIMPLYSIGN_TOTP_SECRET": "JBSWY3DPEHPK3PXP",
        }
        sleeps = []
        now_box = [29.0]

        def fake_run(cmd, *, env, timeout_s=60.0):
            if "--help" in cmd:
                return sign_win.CommandResult(0, "Keystore types: CERTUMCLOUD", "")
            if cmd[0] == "powershell.exe":
                files = json.loads(env["KITEBAR_VERIFY_FILES"])
                rows = [
                    {
                        "status": "Valid",
                        "message": "ok",
                        "publisher": sign_win.DEFAULT_PUBLISHER,
                        "signer": f"CN={sign_win.DEFAULT_PUBLISHER}",
                        "thumbprint": "ABCD",
                        "timestamper": "CN=Certum Timestamp",
                    }
                    for _ in files
                ]
                return sign_win.CommandResult(0, json.dumps(rows), "")
            # First attempt succeeds while crossing the 30s boundary (29 -> 31).
            now_box[0] = 31.0
            for arg in cmd:
                if arg.endswith(".exe"):
                    make_fake_pe(Path(arg), signed=True)
            return sign_win.CommandResult(0, "signed ok", "")

        def fake_sleep(seconds):
            sleeps.append(seconds)
            now_box[0] += seconds

        cfg = sign_win.resolve_win_signing(env)
        signer = sign_win.WinSigner(
            cfg,
            platform="win32",
            run=fake_run,
            sleep=fake_sleep,
            clock=lambda: now_box[0],
            monotonic=lambda: now_box[0],
            log=lambda _: None,
            base_env=env,
        )
        signer.sign_files([f1], deadline=now_box[0] + 110.0)
        # Immediately at t=32.0s (same slot 1 as return at 31.0s) with only 20s left -> budget exhausted!
        now_box[0] = 32.0
        with self.assertRaisesRegex(sign_win.SigningError, "Insufficient signing time budget"):
            signer.sign_files([f2], deadline=now_box[0] + 20.0)

    def test_package_and_sign_rejects_slow_help_and_slow_final_verify(self):
        import os
        from unittest import mock

        stage = self.tmp / "stage"
        (stage / "Licenses" / "Kitebar").mkdir(parents=True)
        for name in ("Kitebar.exe", "kitebar-updater.exe", "Uninstall-Kitebar.exe"):
            make_fake_pe(stage / name, signed=False)
        (stage / ".invar-build-id").write_text("1016\n", encoding="utf-8")
        out_exe = self.tmp / "Setup.exe"
        env = {
            "CERTUM_SIMPLYSIGN_USER": "dev@example.com",
            "CERTUM_SIMPLYSIGN_TOTP_SECRET": "JBSWY3DPEHPK3PXP",
        }

        # Case 1: slow jsign --help exceeds total monotonic budget.
        mono1 = [100.0]

        def slow_help_run(cmd, *, env, timeout_s=60.0):
            if "--help" in cmd:
                mono1[0] += 50.0
                return sign_win.CommandResult(0, "Keystore types: CERTUMCLOUD", "")
            return sign_win.CommandResult(0, "", "")

        with mock.patch.dict(os.environ, env, clear=False):
            with self.assertRaisesRegex(sign_win.SigningError, "Jsign --help"):
                sign_win._package_and_sign(
                    stage,
                    out_exe,
                    "0.1.16",
                    1016,
                    require_signing=True,
                    skip_signing=False,
                    icon=None,
                    budget_seconds=30.0,
                    monotonic=lambda: mono1[0],
                    clock=lambda: 1700000000.0,
                    run=slow_help_run,
                    sleep=lambda _: None,
                    platform="win32",
                )

        # Case 2: slow final verify_authenticode exceeds total monotonic budget.
        mono2 = [200.0]
        wall2 = [1700000000.0]
        verify_calls = [0]

        def slow_final_verify_run(cmd, *, env, timeout_s=60.0):
            if "--help" in cmd:
                return sign_win.CommandResult(0, "Keystore types: CERTUMCLOUD", "")
            if cmd[0] == "powershell.exe":
                verify_calls[0] += 1
                files = json.loads(env["KITEBAR_VERIFY_FILES"])
                if verify_calls[0] == 2:
                    mono2[0] += 90.0  # Final verification blows past budget
                rows = [
                    {
                        "status": "Valid",
                        "message": "ok",
                        "publisher": sign_win.DEFAULT_PUBLISHER,
                        "signer": f"CN={sign_win.DEFAULT_PUBLISHER}",
                        "thumbprint": "ABCD",
                        "timestamper": "CN=Certum Timestamp",
                    }
                    for _ in files
                ]
                return sign_win.CommandResult(0, json.dumps(rows), "")
            for arg in cmd:
                if arg.endswith(".exe"):
                    make_fake_pe(Path(arg), signed=True)
            wall2[0] += 35.0
            return sign_win.CommandResult(0, "signed ok", "")

        def fake_build(stage_dir, output_exe, version, **kwargs):
            make_fake_pe(output_exe, signed=False)
            return output_exe

        import win_installer

        with mock.patch.dict(os.environ, env, clear=False), mock.patch.object(
            win_installer, "build_setup_exe", side_effect=fake_build
        ):
            with self.assertRaisesRegex(sign_win.SigningError, "final Authenticode verification"):
                sign_win._package_and_sign(
                    stage,
                    out_exe,
                    "0.1.16",
                    1016,
                    require_signing=True,
                    skip_signing=False,
                    icon=None,
                    budget_seconds=60.0,
                    monotonic=lambda: mono2[0],
                    clock=lambda: wall2[0],
                    run=slow_final_verify_run,
                    sleep=lambda _: None,
                    platform="win32",
                )

    def test_verify_authenticode_rejects_bad_status_missing_tsa_and_wrong_publisher(self):
        cases = [
            ("unsigned status", {"status": "NotSigned", "message": "Not signed.", "publisher": None, "timestamper": None}, "NotSigned"),
            ("missing timestamp", {"status": "Valid", "message": "ok", "publisher": "Pub", "timestamper": ""}, "no timestamp"),
            ("wrong publisher", {"status": "Valid", "message": "ok", "publisher": "Other", "timestamper": "CN=TSA", "thumbprint": "1234"}, 'expected "Pub"'),
        ]
        for label, row, pattern in cases:
            with self.subTest(case=label):
                def fake_run(cmd, *, env, timeout_s=60.0):
                    self.assertNotIn("PSModulePath", env)
                    return sign_win.CommandResult(0, json.dumps([row]), "")

                with self.assertRaisesRegex(sign_win.SigningError, pattern):
                    sign_win.verify_authenticode(
                        ["C:\\app\\Kitebar.exe"],
                        publisher="Pub",
                        run=fake_run,
                        env={"PSModulePath": "C:\\pwsh"},
                        log=lambda _: None,
                    )

    def test_jsign_help_must_advertise_certumcloud(self):
        cfg = sign_win.resolve_win_signing({
            "CERTUM_SIMPLYSIGN_USER": "dev@example.com",
            "CERTUM_SIMPLYSIGN_TOTP_SECRET": "JBSWY3DPEHPK3PXP",
        })
        with self.assertRaisesRegex(sign_win.SigningError, "Jsign 8.0"):
            sign_win.WinSigner(
                cfg,
                platform="win32",
                run=lambda cmd, **_: sign_win.CommandResult(0, "Keystore types: PKCS11, JKS", ""),
            )


if __name__ == "__main__":
    unittest.main()
