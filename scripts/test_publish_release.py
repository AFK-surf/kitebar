import base64
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from threading import Thread
import unittest
from unittest.mock import patch

import publish_release as release


class ReleaseProbes(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        class Handler(BaseHTTPRequestHandler):
            def do_GET(self):
                self.server.requests.append((self.path, self.headers["User-Agent"]))
                code, body = self.server.responses.get(self.path, (404, b"missing"))
                self.send_response(code)
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *_):
                pass

        cls.server = HTTPServer(("127.0.0.1", 0), Handler)
        cls.thread = Thread(target=cls.server.serve_forever, kwargs={"poll_interval": 0.02})
        cls.thread.start()
        cls.base = f"http://127.0.0.1:{cls.server.server_port}"

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.thread.join()
        cls.server.server_close()

    def setUp(self):
        self.server.requests = []
        self.server.responses = {}
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.scratch = Path(folder.name)
        self.target = "windows-x64"
        self.file = "Kitebar-Setup-0.1.14-1014-x64-win.exe"
        self.expected = {"build": 1014, "version": "0.1.14", "size": 17, "sha256": "ab" * 32,
                         "file": f"{self.target}-1014-{self.file}"}
        self.path = "/latest-windows-x64.json"

    def plan(self):
        return release.plan_update(self.base + self.path, self.target, self.expected,
                                   "helper", "public", self.scratch, unified=True)

    def test_get_404_enables_initial_with_explicit_user_agent(self):
        self.assertEqual(self.plan(), ["--initial"])
        self.assertEqual(self.server.requests, [(self.path, "kitebar-release/1.0")])

    def test_non_404_prints_url_status_and_first_160_bytes(self):
        self.server.responses[self.path] = 403, b"x" * 160 + b"excluded"
        with self.assertRaises(ValueError) as ctx:
            self.plan()
        self.assertEqual(str(ctx.exception), f"{self.base}{self.path}: HTTP 403: {'x' * 160!r}")

    def test_same_build_skips_only_after_verification_and_identity_check(self):
        self.server.responses[self.path] = 200, b"signed manifest"
        with patch.object(release, "verified_manifest", return_value=(self.expected, {})) as verify:
            self.assertIsNone(self.plan())
        verify.assert_called_once()
        self.assertEqual(verify.call_args.args[1].read_bytes(), b"signed manifest")
        self.assertEqual(verify.call_args.args[-1], "stable")
        with patch.object(release, "verified_manifest",
                          return_value=(dict(self.expected, sha256="cd" * 32), {})):
            with self.assertRaisesRegex(ValueError, "different signed archive"):
                self.plan()
        with patch.object(release, "verified_manifest",
                          side_effect=subprocess.CalledProcessError(1, "helper")):
            with self.assertRaises(subprocess.CalledProcessError):
                self.plan()

    def test_half_configured_key_fails(self):
        key = base64.b64encode(bytes(32)).decode()
        for seed, public in [(key, ""), ("", key)]:
            with self.subTest(seed_present=bool(seed)), self.assertRaisesRegex(ValueError, "requires both"):
                release.signing_seed(seed, public)

    def exercise_publish(self, fail_windows=False, windows_only=False):
        mac = self.scratch / "Kitebar-0.1.14-1014-arm64-mac.zip"
        win = self.scratch / self.file
        win.write_bytes(b"windows")
        commands = []
        prefix = "/example/kitebar/releases/download/latest-stable"
        if not windows_only:
            mac.write_bytes(b"mac")
            live_mac = dict(release.file_metadata(mac), version="0.1.14", build=1014,
                            file=f"macos-arm64-1014-{mac.name}")
            self.server.responses[f"{prefix}/latest-macos-arm64.json"] = 200, b"signed mac"

        def command(*args, **kwargs):
            commands.append(args)
            if "--print-pubkey" in args:
                return '{"public_key":"public"}'
            if "--out" in args:
                output = args[args.index("--out") + 1]
                output.write_text('{"build":1014}', encoding="utf-8")
            if Path(args[0]).name == "publisher" and fail_windows:
                raise subprocess.CalledProcessError(1, args[0])
            return ""

        def verify(helper, path, pubkey, target, channel=""):
            if channel:
                self.assertEqual(path.read_bytes(), b"signed mac")
                commands.append(("verified", target))
                return live_mac, {}
            payload = json.loads((path.parent / f"legacy-{target}.json").read_text())
            self.assertGreater(payload["expires"], 0)
            outer = json.loads(path.read_bytes())
            self.assertEqual(outer["versionCode"], outer["build"])
            self.assertEqual(outer["versionCode"], payload["build"])
            return payload, payload

        with patch.object(release, "PUBLIC_BASE", self.base), \
             patch.object(release, "run", side_effect=command), \
             patch.object(release, "gh_release", return_value=None), \
             patch.object(release, "verified_manifest", side_effect=verify):
            args = ("example/kitebar", "sha", "0.1.14", 1014,
                    {"macos-arm64": mac, "windows-x64": win}, "helper", "publisher", "seed",
                    "public", self.scratch)
            if windows_only:
                argv = ["publish_release.py", "--helper", "helper", "--publisher", "publisher",
                        "--win", str(win)]
                env = {"GITHUB_REPOSITORY": "example/kitebar", "GITHUB_SHA": "sha",
                       "VERSION": "0.1.14", "BUILD": "1014", "KITEBAR_UPDATE_PUBKEY": "public",
                       "KITEBAR_SIGN_KEY": "secret"}
                with patch.object(sys, "argv", argv), patch.dict(os.environ, env), \
                     patch.object(release, "signing_seed", return_value="seed"):
                    release.main()
            elif fail_windows:
                with self.assertRaises(subprocess.CalledProcessError):
                    release.publish(*args)
            else:
                release.publish(*args)
        return commands

    def test_each_platform_probes_independently_and_legacy_is_last(self):
        commands = self.exercise_publish()
        stable = [i for i, args in enumerate(commands) if Path(args[0]).name == "publisher"]
        legacy = [i for i, args in enumerate(commands) if "--out" in args]
        self.assertEqual(len(stable), 1)
        self.assertEqual(commands[stable[0]][3:5], ("windows", "x64"))
        self.assertIn("--initial", commands[stable[0]])
        self.assertIn(("verified", "macos-arm64"), commands[:stable[0]])
        self.assertEqual(len(legacy), 2)
        self.assertLess(stable[0], min(legacy))
        self.assertEqual(commands[-1][:4], ("gh", "release", "edit", "v0.1.14"))
        self.assertTrue(all(agent == "kitebar-release/1.0" for _, agent in self.server.requests))

    def test_stable_failure_never_signs_or_publishes_legacy(self):
        commands = self.exercise_publish(fail_windows=True)
        self.assertEqual(commands[-1][0], "publisher")
        self.assertFalse(any("--out" in args or "v0.1.14" in args for args in commands))


    def test_windows_only_cli_publishes_both_windows_feeds(self):
        commands = self.exercise_publish(windows_only=True)
        self.assertEqual([path for path, _ in self.server.requests], [
            "/example/kitebar/releases/latest/download/latest-windows-x64.json",
            "/example/kitebar/releases/download/latest-stable/latest-windows-x64.json",
        ])
        stable, = [args for args in commands if Path(args[0]).name == "publisher"]
        self.assertEqual(stable[3:5], ("windows", "x64"))
        self.assertIn("--initial", stable)
        legacy, = [args for args in commands if "--out" in args]
        self.assertEqual(legacy[-1].name, "latest-windows-x64.json")
        self.assertLess(commands.index(stable), commands.index(legacy))
        upload, = [args for args in commands if args[:3] == ("gh", "release", "upload")]
        self.assertEqual([path.name for path in upload[-2:]], [self.file, "latest-windows-x64.json"])
        self.assertEqual(commands[-1][:4], ("gh", "release", "edit", "v0.1.14"))

    def test_delta_flags_only_for_non_initial_macos_publish(self):
        mac = self.scratch / "Kitebar-0.1.14-1014-arm64-mac.zip"
        win = self.scratch / self.file
        mac.write_bytes(b"mac")
        win.write_bytes(b"windows")
        prefix = "/example/kitebar/releases/download/latest-stable"

        def run_case(mac_live_build, win_live_build):
            self.server.responses = {}
            self.server.requests = []
            live_manifests = {}
            for target, archive, live_build in [
                ("macos-arm64", mac, mac_live_build),
                ("windows-x64", win, win_live_build),
            ]:
                if live_build is None:
                    continue
                self.server.responses[f"{prefix}/latest-{target}.json"] = 200, target.encode()
                live_manifests[target] = dict(
                    release.file_metadata(archive),
                    version="0.1.13",
                    build=live_build,
                    file=f"{target}-{live_build}-prev.zip",
                    deltas=[{"from_build": live_build - 1, "file": "delta.bin"}],
                )
            commands = []

            def command(*args, **kwargs):
                commands.append(args)
                if "--print-pubkey" in args:
                    return '{"public_key":"public"}'
                if "--out" in args:
                    output = args[args.index("--out") + 1]
                    output.write_text('{"build":1014}', encoding="utf-8")
                return ""

            def verify(helper, path, pubkey, target, channel=""):
                if channel:
                    return live_manifests[target], {"raw": {}, "deltas": live_manifests[target]["deltas"]}
                payload = json.loads((path.parent / f"legacy-{target}.json").read_text())
                return payload, payload

            with patch.object(release, "PUBLIC_BASE", self.base), \
                 patch.object(release, "run", side_effect=command), \
                 patch.object(release, "gh_release", return_value=None), \
                 patch.object(release, "verified_manifest", side_effect=verify):
                release.publish("example/kitebar", "sha", "0.1.14", 1014,
                                {"macos-arm64": mac, "windows-x64": win},
                                "helper", "publisher", "seed", "public", self.scratch)
            return {args[3] + "-" + args[4]: args for args in commands if Path(args[0]).name == "publisher"}

        with self.subTest(case="incremental"):
            pub = run_case(1013, 1013)
            self.assertNotIn("--initial", pub["macos-arm64"])
            self.assertEqual(pub["macos-arm64"][-4:], ("--delta-mode", "mac-zip", "--delta-deadline-sec", "15"))
            self.assertNotIn("--initial", pub["windows-x64"])
            self.assertNotIn("--delta-mode", pub["windows-x64"])
            self.assertNotIn("--delta-deadline-sec", pub["windows-x64"])

        with self.subTest(case="initial"):
            pub = run_case(None, None)
            self.assertIn("--initial", pub["macos-arm64"])
            self.assertNotIn("--delta-mode", pub["macos-arm64"])
            self.assertNotIn("--delta-deadline-sec", pub["macos-arm64"])
            self.assertIn("--initial", pub["windows-x64"])
            self.assertNotIn("--delta-mode", pub["windows-x64"])
            self.assertNotIn("--delta-deadline-sec", pub["windows-x64"])
