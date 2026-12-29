"""Publish the stable updater feed, then expose the legacy feed on a versioned release."""

import argparse
import base64
import binascii
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen

CHANNEL = "stable"
STABLE_TAG = "latest-stable"
PUBLIC_BASE = "https://github.com"
USER_AGENT = "kitebar-release/1.0"
MANIFEST_LIMIT = 256 * 1024


def get_manifest(url):
    request = Request(url, headers={"User-Agent": USER_AGENT, "Cache-Control": "no-cache"}, method="GET")
    try:
        with urlopen(request, timeout=15) as response:
            data = response.read(MANIFEST_LIMIT + 1)
            if len(data) > MANIFEST_LIMIT:
                raise ValueError(f"{url}: manifest exceeds {MANIFEST_LIMIT} bytes")
            return data
    except HTTPError as error:
        with error:
            if error.code == 404:
                return None
            summary = error.read(160).decode("utf-8", errors="replace")
            raise ValueError(f"{url}: HTTP {error.code}: {summary!r}") from None
    except URLError as error:
        raise ValueError(f"{url}: {error.reason}") from None


def signing_seed(secret, pubkey):
    if not secret or not pubkey:
        raise ValueError("Publishing requires both KITEBAR_SIGN_KEY and KITEBAR_UPDATE_PUBKEY")
    try:
        raw = binascii.unhexlify(secret) if len(secret) == 64 else base64.b64decode(secret, validate=True)
        key = base64.b64decode(pubkey, validate=True)
    except ValueError:
        raise ValueError("Invalid Kitebar signing seed or public key encoding") from None
    if len(raw) != 32 or len(key) != 32:
        raise ValueError("Kitebar signing seed and public key must each encode 32 bytes")
    return base64.b64encode(raw).decode("ascii")


def run(*args, env=None):
    return subprocess.run(args, check=True, stdout=subprocess.PIPE, text=True, env=env).stdout


def file_metadata(archive):
    digest = hashlib.sha256()
    with archive.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    size = archive.stat().st_size
    if size == 0:
        raise ValueError(f"{archive}: empty release archive")
    return {"file": archive.name, "sha256": digest.hexdigest(), "size": size}


def write_json(path, data):
    path.write_text(json.dumps(data), encoding="utf-8")
    return path


def verified_manifest(helper, path, pubkey, target, channel=""):
    command = [helper, "verify-manifest", "--manifest", path, "--kind", target,
               "--keys", pubkey, "--current-build", "0", "--current-version", "0.0.0"]
    if channel:
        command.extend(["--channel", channel])
    verified = json.loads(run(*command))
    # Expiry is a legacy release requirement. Read it only after native signature verification.
    payload = json.loads(base64.b64decode(json.loads(path.read_bytes())["signed"]["release"], validate=True))
    return verified, payload


def plan_update(url, target, expected, helper, pubkey, scratch, *, unified):
    data = get_manifest(url)
    if data is None:
        return ["--initial"]
    manifest = scratch / f"live-{target}.json"
    manifest.write_bytes(data)
    live, payload = verified_manifest(helper, manifest, pubkey, target, CHANNEL if unified else "")
    build = live["build"]
    if unified:
        if "expires" in payload or "expires_at" in payload:
            raise ValueError(f"{url}: unified manifest contains expiry")
        if not live["file"].startswith(f"{target}-{build}-"):
            raise ValueError(f"{url}: unexpected archive name for {target}")
    if build > expected["build"]:
        raise ValueError(f"{url}: proposed build {expected['build']} is older than signed build {build}")
    if build < expected["build"]:
        return []
    if any(live[name] != expected[name] for name in ("version", "file", "sha256", "size")):
        raise ValueError(f"{url}: build {build} already refers to a different signed archive")
    if not unified and payload.get("expires", 0) <= int(time.time()):
        raise ValueError(f"{url}: legacy manifest for build {build} has expired")
    print(f"{url}: build {build} already has the same verified archive", flush=True)
    return None


def gh_release(repo, tag):
    result = subprocess.run(["gh", "release", "view", tag, "--repo", repo,
                             "--json", "isDraft"], capture_output=True, text=True)
    if result.returncode == 0:
        return json.loads(result.stdout)
    if "release not found" in result.stderr.lower() or "(http 404)" in result.stderr.lower():
        return None
    raise ValueError(f"{repo} release {tag}: {result.stderr.strip()}")


def publish(repo, sha, version, build, archives, helper, publisher, seed, pubkey, scratch):
    prefix = f"{PUBLIC_BASE}/{repo}/releases"
    tag = f"v{version}"
    notes_url = f"{prefix}/tag/{tag}"
    owner, name = repo.split("/")
    clean_env = {key: value for key, value in os.environ.items() if key != "KITEBAR_SIGN_KEY"}
    signer_env = dict(clean_env, KITEBAR_SIGN_KEY=seed)
    derived = json.loads(run(helper, "sign-manifest", "--seed-env", "KITEBAR_SIGN_KEY",
                             "--print-pubkey", env=signer_env))
    if derived["public_key"] != pubkey:
        raise ValueError("KITEBAR_SIGN_KEY does not match KITEBAR_UPDATE_PUBKEY")

    prepared = []
    for target, archive in archives.items():
        legacy = dict(file_metadata(archive), version=version, build=build)
        unified = dict(legacy, file=f"{target}-{build}-{archive.name}")
        # The legacy feed still enforces the production build watermark at the cutover.
        legacy_plan = plan_update(f"{prefix}/latest/download/latest-{target}.json", target,
                                  legacy, helper, pubkey, scratch, unified=False)
        flags = plan_update(f"{prefix}/download/{STABLE_TAG}/latest-{target}.json", target,
                            unified, helper, pubkey, scratch, unified=True)
        prepared.append((target, archive, legacy, legacy_plan, flags))

    existing = gh_release(repo, tag)
    published = existing is not None and not existing["isDraft"]
    if published and not all(legacy_plan is None for _, _, _, legacy_plan, _ in prepared):
        raise ValueError(f"{tag} is already published without matching legacy feeds for the selected platforms")

    if gh_release(repo, STABLE_TAG) is None:
        run("gh", "release", "create", STABLE_TAG, "--repo", repo, "--target", sha,
            "--title", "Kitebar Stable Update Feed", "--notes", "Signed Kitebar update assets.",
            "--prerelease", "--latest=false", env=clean_env)

    for target, archive, legacy, _, flags in prepared:
        if flags is None:
            continue
        os_name, arch = target.split("-")
        config = write_json(scratch / f"release-{target}.json", {
            "backend": "github", "owner": owner, "repo": name, "channel": CHANNEL, "kind": target,
        })
        metadata = write_json(scratch / f"build-{target}.json", {
            "version": version, "build": build, "file": archive.name, "notes_url": notes_url,
        })
        delta_flags = (["--delta-mode", "mac-zip", "--delta-deadline-sec", "15"]
                       if target == "macos-arm64" and "--initial" not in flags else [])
        print(run(publisher, "publish", config, os_name, arch, metadata, "--expected-pubkey", pubkey,
                  "--archive", archive, *flags, *delta_flags,
                  env=dict(clean_env, PION_RELEASE_ED25519_SEED=seed)), end="")

    # The publisher verifies each public readback before returning. A skipped platform was
    # verified above. Only now may the versioned release expose the legacy updater feeds.
    if published:
        print(f"{tag} already serves the selected verified legacy feeds", flush=True)
        return

    assets = []
    expires = int(time.time()) + 365 * 86400
    for target, archive, legacy, _, _ in prepared:
        payload = write_json(scratch / f"legacy-{target}.json",
                             dict(legacy, kind=target, expires=expires, notes_url=notes_url))
        manifest = scratch / f"latest-{target}.json"
        run(helper, "sign-manifest", "--in", payload, "--seed-env", "KITEBAR_SIGN_KEY",
            "--out", manifest, env=signer_env)
        # Early Kitebar versions expect versionCode outside the signed envelope.
        envelope = json.loads(manifest.read_bytes())
        envelope["versionCode"] = build
        write_json(manifest, envelope)
        verified, signed = verified_manifest(helper, manifest, pubkey, target)
        if any(verified[name] != value for name, value in legacy.items()) or signed.get("expires") != expires:
            raise ValueError(f"{manifest.name}: signed legacy payload does not match the release")
        assets.extend([archive, manifest])

    if existing is None:
        run("gh", "release", "create", tag, "--repo", repo, "--target", sha, "--draft",
            "--title", f"Kitebar {tag}", "--generate-notes", env=clean_env)
    run("gh", "release", "upload", tag, "--repo", repo, "--clobber", *assets, env=clean_env)
    run("gh", "release", "edit", tag, "--repo", repo, "--draft=false", "--latest", env=clean_env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--publisher", required=True, type=Path)
    parser.add_argument("--helper", required=True, type=Path)
    parser.add_argument("--mac", type=Path)
    parser.add_argument("--win", required=True, type=Path)
    args = parser.parse_args()
    pubkey = os.environ.get("KITEBAR_UPDATE_PUBKEY", "").strip()
    try:
        seed = signing_seed(os.environ.pop("KITEBAR_SIGN_KEY", "").strip(), pubkey)
        archives = {}
        if args.mac is not None:
            archives["macos-arm64"] = args.mac
        archives["windows-x64"] = args.win
        with tempfile.TemporaryDirectory() as folder:
            publish(os.environ["GITHUB_REPOSITORY"], os.environ["GITHUB_SHA"], os.environ["VERSION"],
                    int(os.environ["BUILD"]), archives,
                    args.helper.resolve(), args.publisher.resolve(), seed, pubkey, Path(folder))
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        raise SystemExit(str(error)) from None


if __name__ == "__main__":
    main()
