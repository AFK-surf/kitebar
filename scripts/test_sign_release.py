import base64
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sign_release  # noqa: E402


# RFC 8032 Section 7.1 Test Vector 1 seed -> pubkey d75a980182b10ab7...
RFC8032_SEED_HEX = "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"
RFC8032_PUB_HEX = "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"


class SignReleaseTests(unittest.TestCase):
    def test_derive_pubkey_matches_rfc8032(self) -> None:
        seed = bytes.fromhex(RFC8032_SEED_HEX)
        pub = sign_release.derive_pubkey(seed)
        self.assertEqual(pub.hex(), RFC8032_PUB_HEX)

    def test_sign_verify_expiry_and_adversarial_outer_fields(self) -> None:
        seed_b64 = base64.b64encode(bytes.fromhex(RFC8032_SEED_HEX)).decode("ascii")
        pub_b64 = base64.b64encode(bytes.fromhex(RFC8032_PUB_HEX)).decode("ascii")
        manifest = sign_release.build_signed_manifest(
            kind="macos-arm64",
            version="0.1.12",
            build=1012,
            file_name="Kitebar-0.1.12-1012-arm64-mac.zip",
            sha256_hex="a" * 64,
            size=1048576,
            seed_b64=seed_b64,
            expires=2000000000,
        )
        release = sign_release.verify_manifest(
            manifest, pub_b64, expected_kind="macos-arm64", now_unix=1900000000
        )
        self.assertEqual(release["build"], 1012)
        self.assertEqual(release["expires"], 2000000000)
        self.assertEqual(release["kind"], "macos-arm64")
        self.assertEqual(release["notes_url"], "https://github.com/AFK-surf/kitebar/releases/tag/v0.1.12")

        # Expired manifest must be rejected
        with self.assertRaises(ValueError):
            sign_release.verify_manifest(
                manifest, pub_b64, expected_kind="macos-arm64", now_unix=2000000001
            )

        # Injected unsigned outer deltas must be rejected
        with_deltas = json.loads(json.dumps(manifest))
        with_deltas["deltas"] = [{
            "from": 1000,
            "file": "evil.zip",
            "sha256": "b" * 64,
            "size": 123,
        }]
        with self.assertRaises(ValueError):
            sign_release.verify_manifest(
                with_deltas, pub_b64, expected_kind="macos-arm64", now_unix=1900000000
            )

        # Tampered outer version must be rejected
        bad_ver = json.loads(json.dumps(manifest))
        bad_ver["version"] = "9.9.9"
        with self.assertRaises(ValueError):
            sign_release.verify_manifest(
                bad_ver, pub_b64, expected_kind="macos-arm64", now_unix=1900000000
            )

        # Tamper 1 bit in signature -> must fail
        sig_bytes = bytearray(base64.b64decode(manifest["signed"]["signature"]))
        sig_bytes[0] ^= 1
        tampered = json.loads(json.dumps(manifest))
        tampered["signed"]["signature"] = base64.b64encode(bytes(sig_bytes)).decode("ascii")
        with self.assertRaises(ValueError):
            sign_release.verify_manifest(
                tampered, pub_b64, expected_kind="macos-arm64", now_unix=1900000000
            )

        # Cross-platform kind mismatch -> must fail
        with self.assertRaises(ValueError):
            sign_release.verify_manifest(
                manifest, pub_b64, expected_kind="windows-x64", now_unix=1900000000
            )

    def test_cli_artifact_sign_and_verify(self) -> None:
        seed_b64 = base64.b64encode(bytes.fromhex(RFC8032_SEED_HEX)).decode("ascii")
        pub_b64 = base64.b64encode(bytes.fromhex(RFC8032_PUB_HEX)).decode("ascii")
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            artifact = td_path / "Kitebar-0.1.15-1015-x64-win.zip"
            artifact.write_bytes(b"kitebar-windows-payload")
            out = td_path / "latest-windows-x64.json"
            prev = os.environ.get("KITEBAR_SIGN_KEY")
            os.environ["KITEBAR_SIGN_KEY"] = seed_b64
            try:
                rc = sign_release.main([
                    "--kind", "windows-x64",
                    "--version", "0.1.15",
                    "--build", "1015",
                    "--artifact", str(artifact),
                    "--valid-days", "90",
                    "--out", str(out),
                ])
                self.assertEqual(rc, 0)
            finally:
                if prev is None:
                    os.environ.pop("KITEBAR_SIGN_KEY", None)
                else:
                    os.environ["KITEBAR_SIGN_KEY"] = prev
            rc_verify = sign_release.main([
                "--verify",
                "--manifest", str(out),
                "--pubkey", pub_b64,
                "--kind", "windows-x64",
            ])
            self.assertEqual(rc_verify, 0)


if __name__ == "__main__":
    unittest.main()
