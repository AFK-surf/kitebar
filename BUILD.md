# Building Kitebar

The desktop job and the local build use the same driver and targets. Use an Apple Silicon Mac with macOS 15 or later, or x64 Windows 10 or 11 with the Windows 11 SDK or later. Both builds need Git, Python 3.9 or later and curl.

## Source layout

No sibling checkout is needed. Every Invar package is a git dependency pinned to `275ea31a735149037f69bb780db36c84df288e36` (`INVAR_PIN` in `scripts/build.py`, `INVAR_REV` in the workflows) in `pion.toml`, `engine/pion.toml` and `shots/pion.toml`, and `pion.lock` / `shots/pion.lock` lock it with the pion-packages tags. The driver first checks that no manifest points at a `../invar` directory and that every Invar entry uses that revision, then runs `pionc fetch --locked .` (Windows CI also `shots`) and takes the Invar checkout from where `pionc fetch` reports the `host` package (in Pion's git cache, under `PION_CACHE_DIR` when set). It holds the packages the manifests name, `updater_cli` among them for this alone, and the commit's files that are no Pion source. That checkout supplies the updater helper (`packages/updater_cli`), Invar's licenses and the `invar audit` script. The build downloads the official compiler archive for `abc8f487b9f48c2c586b84617dd50d26076ce5fc` from `ci-toolchains-a` into `out/` and verifies its SHA-256 on every use. The operating system's installed compiler version is irrelevant.

The root package `kitebar` shares a workspace and a lockfile with `engine` and `desktop`. The `shots` program depends on the launcher and keeps its own `shots/pion.lock` outside the workspace. This keeps the launcher as the root build entry point. Before packaging on either platform, the driver checks that the executable contains `KITEBAR_SMOKE` and rejects one containing `KITEBAR_SHOTS`.

## macOS

Install the Xcode command line tools with the macOS 15 SDK or newer. Run `python3 scripts/build.py` (optionally `--version <semver> --build <int>`). The deployment target and the bundle's minimum system version are both 15.0. The build compiles both `Kitebar` and the bundled `Contents/Helpers/kitebar-updater` helper, writes `CFBundleShortVersionString` / `CFBundleVersion` and `InvarUpdaterHelper` into `Info.plist`, verifies both `arm64` binaries, signs inside-out with the ad hoc identity, checks `codesign --verify --deep --strict --verbose=2` and writes `out/Kitebar-macOS-arm64.zip`. Developer ID signing, notarization and Ed25519 manifest generation run in `.github/workflows/release.yml`. `build-mac` signs the app; for publishing runs `notarize-mac` submits that archive to Apple's notary service, staples and repackages it (the one job allowed past 3 minutes, `allow-notarize-timeouts` in `ci-policy.yml`).

The publish job runs `pion_release-v0.1.1` with the GitHub backend and the existing `ios-testflight` signing key. It publishes and verifies the selected platform manifests (`latest-windows-x64.json` and optionally `latest-macos-arm64.json`) on the `latest-stable` release. Only then does it sign and publish the corresponding compatibility manifests on `v$VERSION`, with a one-year expiry for clients through 0.1.13. Tag pushes and default manual releases publish Windows only. Select `all` in a manual dispatch to add a signed and notarized macOS build. Each versioned release exposes the legacy feeds for its selected platforms. The macOS runner that builds the two publish tools uses no Apple signing credentials.

Pion's prebuilt runtime targets macOS 15.8. Both local and CI builds fetch and SHA-256 verify the upstream `scripts/build-runtime.sh` and the `scripts/macos-version.sh` it runs at the compiler commit, then rebuild the core and SIMD libraries for 15.0 from the bundled sources in a temporary directory. With `PION_CACHE_DIR` set, the driver caches both libraries together by compiler revision, deployment target and macOS SDK version. The original compiler distribution stays intact. The builder skips Pion's size check because it requires a separate script from the Pion source tree.

## Windows

Use a Visual Studio 2022 **x64 Native Tools** prompt with the C++ desktop workload and the Windows 11 SDK. Install x64 LLVM (clang, clang++, lld, llvm-rc) in the standard Program Files directory, and Git for Windows including Bash in its default location. Run `python scripts/build.py`. When the pinned checkout lacks `WebView2LoaderStatic.lib`, the driver runs Invar's `packages/host/tools/fetch-webview2.sh` there to download the WebView2 SDK and static loader; the checkout lives in `PION_CACHE_DIR`, so CI keeps the SDK with the Pion cache. The driver sets `PION_WIN_ABI=msvc` and lets Pion compile the matching runtime from its distribution.

Windows CI selects the x64 v143 toolset with `vcvars64.bat -vcvars_ver=14.44` and verifies `VCToolsVersion`. The runner ships LLVM 20. The MSVC 14.52 standard library requires Clang 22 or newer (`STL1000`), so use 14.44 to reproduce this build with LLVM 20.

Invar supplies WinMain and the Windows GUI subsystem. The root manifest links resource 1 (the application icon) and `INVAR_ENV` (UTF-8 identity for pre-main single-instance handover, and `INVAR_APP_VERSION`, the version `hostapi::app_version_string()` reads on Windows). Both input files live beside the RC file. The build verifies x64, GUI subsystem, identity and DLL imports, places the product-specific updater helper at `kitebar-updater.exe` and licenses under `Licenses/Kitebar/`, generates `Uninstall-Kitebar.exe` into `out/windows/` via NSIS 3.x (`scripts/win_installer.py`), and records SHA-256 ownership metadata in `.kitebar-manifest.ini` on install. Three Windows installer names are used: local builds emit `out/Kitebar-Setup-<version>-<build>-x64-win.exe` (or warn and skip packaging when `makensis` is absent), `--ci` emits `out/Kitebar-Setup-Windows-x64.exe` and runs the full disposable E2E suite, and releases emit `Kitebar-Setup-<version>-<build>-x64-win.exe` (ending with `-<build>-x64-win.exe` so Invar's `update_build_from_filename` parses the build number).

Release builds split Windows packaging into three jobs in `.github/workflows/release.yml`: `build-win` (no secrets) compiles and stages `out/windows/` with `--stage-win-only` (uploading with `include-hidden-files: true` so `.invar-build-id` is preserved), `build-jsign` (no secrets, `publish=true` only) builds pinned Jsign 8.0+ (`ebourg/jsign@60d95025dcafe1e7450c66d3128992951cac93d5`), and `package-win` (`environment: ios-testflight`) verifies `out/windows/.invar-build-id`, runs `scripts/sign_win.py package-and-sign` (passing `--skip-signing` without credentials when `publish != true`, or `--require-signing` when `publish == true`) to Authenticode-sign `Kitebar.exe`, `kitebar-updater.exe`, and `Uninstall-Kitebar.exe` via Certum SimplySign (`CERTUMCLOUD` + RFC 3161 timestamp), pack `Setup.exe`, wait for the next 30 s TOTP window, sign `Setup.exe`, and verify both silent installation and `Get-AuthenticodeSignature` status/timestamp/publisher. Configure `CERTUM_SIMPLYSIGN_USER`, `CERTUM_SIMPLYSIGN_TOTP_SECRET` (base32 seed or `otpauth://` URI), and optionally `CERTUM_SIMPLYSIGN_CARD`, `CERTUM_SIMPLYSIGN_ALIAS`, and `KITEBAR_WIN_SIGN_PUBLISHER` (default `Open Source Developer Peng Xiao`).

The panel is a borderless floating window that Invar opens with a transparent canvas padded around the 750 × 475 card for its dual-layer outer drop shadow and `"keepWarm":true`. Kitebar has no native panel code of its own. The card casts its shadows strictly outside its 12-point rounded outline (`shadow_outside(true)`), and `ui::window_set_hit_rects` keeps input inside the rounded card so clicks in both the shadow halo and outside the corner arcs pass through to the window underneath. `keepWarm` keeps the panel's drawing surfaces and clipped backdrop target while hidden, so a hotkey reopen shows the retained frame at once instead of rebuilding the swap chain.

On the panel's first frame, Windows attaches a clipped lower-target host backdrop matching the 750 × 475 12-point card rect via `hostapi::set_window_backdrop_rect` when `hostapi::window_backdrop_supported()` is true, so Acrylic never spills into the shadow halo. If the request succeeds, the panel draws a light or dark tint over it. Otherwise it keeps its own opaque light or dark ground inside the same rounded card. Invar refuses the material on a basic or software adapter, over remote desktop, in battery saver and with transparency effects off. It takes the material off while it cannot show and puts it back later, so the panel rechecks support on each of its frames and switches between the tint and the opaque ground without asking again. The panel also uses the opaque ground when high contrast is on or Invar requires solid glass.

## Verification

The `Desktop` workflow runs on pull requests and main. On each hosted OS, `scripts/build.py --ci` runs the engine, desktop and app tests in one Pion invocation alongside native fixture compilation and unit tests. It then builds and unpacks the release archive. It starts that copy with `KITEBAR_SMOKE=1`, checks visible → hidden → visible via OS window geometry scoped to the child PID and requires a clean exit. The normal build does not start the app.

On Windows with `--ci`, the driver locates LLVM and runs three setup jobs in parallel. It initializes the x64 Visual Studio toolset, prepares the pinned Pion compiler and prepares ccache 4.14.4. It checks both tool archives against their SHA-256 digests before unpacking Pion under `out` and ccache under `RUNNER_TEMP`. It logs the elapsed setup time and collects all failures before cleanup. Tests and the release build require all three jobs to succeed. The driver then fetches the locked dependencies and, when missing, the WebView2 SDK into the pinned Invar checkout.

With `--ci` or `--test` on either platform the driver runs the full `invar audit --json .` (static rules, downstream red lines and the reactive-capture rules) from the pinned checkout and requires `ok` with zero errors and zero warnings. Outside `--ci`, the only exception is a missing Node.js warning for the JavaScript check when there is no `web/` directory. After building the updater helper it signs a payload with a throwaway seed and checks that the native verifier accepts the signed feed and refuses a tampered copy or the other platform's kind. Run the release probes separately with `python3 -B -m unittest discover -s scripts -p test_publish_release.py`. With the pinned compiler on PATH, run `pionc test --filter updater .` for the focused app checks.

The driver uses `vswhere -latest` to select one Visual Studio installation with x64 C++ tools. It runs `vcvars64.bat` with its output intact, then prints `===KITEBAR_VCVARS_ENV===` and the selected compiler and SDK variables. Only lines after the marker are parsed. If `vcvars64.bat` fails or a required variable is missing, the driver prints what `vcvars64.bat` wrote before the marker, without lines containing `=`, so the cause is visible without exposing environment values. It checks that `INCLUDE`, `LIB` and `PATH` are populated and verifies the architecture and toolset version. Once all jobs finish, native tools and Pion receive the same SDK paths and LLVM goes first on `PATH`.

Pion launches `CC` as a single executable when building the MSVC runtime. The driver copies ccache to `clang.exe` and `clang++.exe` and checks both copies in parallel with `--version`. Pion receives their absolute paths in `CC` and `CXX`. The copies find the real compilers through `CCACHE_PATH`, which contains only the LLVM bin directory. Native tests and the smoke observer still call LLVM directly.

CI starts native fixtures alongside dependency resolution, overlapping the macOS runtime build on a cache miss. Audit, tests and release compilation run concurrently. On macOS the tests get the extra core when the core count is odd.

On Windows CI, the two Pion commands each use two jobs. The tests stay in development mode because release mode strips `debug_assert`. No compiler output is read to schedule anything. To keep cache keys deterministic across runs, the driver unpacks Pion into the fixed path `out/pion-<PIN>` and ccache into `RUNNER_TEMP/kitebar-<ccache>` (removing both on exit) and runs ccache with `CCACHE_BASEDIR`, `CCACHE_NOHASHDIR=1`, `CCACHE_COMPILERCHECK=content` and `CCACHE_SLOPPINESS=include_file_mtime,include_file_ctime`. ccache keeps its objects in `ccache` under the resolved `PION_CACHE_DIR`, the directory the workflow restores and saves, so Invar's C and C++ objects are reused across runs as well. Pion reads Clang's dependency files to reuse matching objects. Pion tests still run in development mode with assertions enabled. The driver zeroes ccache counters before building, so the log shows each command's duration and the per-run cache statistics after the release build. Local builds and macOS do not require ccache.

The workflow keys the Pion cache (including Pion's git cache and the Invar checkout in it) by runner image, pinned Pion and Invar revisions, the digest of both lockfiles and the source commit. It restores earlier entries only for the same runner image and Pion revision. On `main` the workflow saves the cache right after `scripts/build.py --ci`, before uploading pictures and running the hosted fixtures, so a run that later reaches the job timeout still warms it. The driver checks `PION_REV` and `INVAR_REV` against its pins before downloading the toolchain.

Further integration tests run only on disposable GitHub-hosted runners. The Mac fixture opens its own destination window and a separate panel, checks focus restoration and uses a private pasteboard. Windows tests exercise clipboard and foreground handover using synthetic data, then start the same unpacked copy of `Kitebar.exe` to check global hotkeys. **These Windows tests replace the clipboard and must never run on a workstation.**

On Windows Server 2025 the launcher fixture checks the packaged panel three times: on initial display and on the first reopen with each of Ctrl+Alt+Space and Ctrl+Alt+V. The hotkey checks run after recording visibility and focus times for the existing warmup gestures. Each check

- requires `GetWindowRgn` to return `ERROR` (no window region) and `WS_EX_NOREDIRECTIONBITMAP`,
- places a fixture patch below the panel's top-left corner extending outside the shadow halo, fills it black and then white, waits two DWM frames after each fill and copies the square around the corner with one `BitBlt`,
- requires a control point outside the window to change by at least 200 luma, a point in the shadow halo beside the card to show visible darkening from the drop shadow while remaining translucent, a point inside the arc to change by 0 to 99 and at least one pixel on the arc to lie strictly between the inside and the outer corner (the antialiased edge),
- moves the pointer to the shadow halo and to the corner pixel and clicks each. Both clicks must reach the fixture's patch in the fixture's own process while the panel keeps the foreground. The pointer then moves inside the arc, where the panel must take the hit, and is parked away from the panel.

A just revealed panel may still be composing, so the pixel check retries for up to two seconds. Every read checks that the panel kept its bounds and the foreground and that the Kitebar process is still running. The log records luma differences, the number of partial arc pixels and the DPI, never desktop images. After both sets of 12 trials the fixture prints the median and maximum visible time of the 11 reopens per hotkey, which `keepWarm` keeps short.

The hosted runner has a software adapter, where Invar refuses the material, so these checks see the opaque ground inside the clip. Only the smoke launch uses `KITEBAR_SMOKE`. The observer checks visible, hidden and visible by window geometry scoped to the child PID.

For isolated search checks, with the verified compiler on PATH, use

```sh
pionc check engine
pionc test engine
pionc run --release engine/workload
```

The workload constructs 4,096 synthetic apps once, then calls the production search with a limit of 60, three warmups and 101 timed samples per query. It reports median and p95 in microseconds, verifies the first hit on every repetition and includes an expected miss. It does not time UI presentation, app discovery or launch.

## Offscreen pictures and video

From the Kitebar root on a Mac, use the pinned compiler on PATH and an empty output directory.

```sh
mkdir -p out/shots
KITEBAR_SHOTS="$PWD/out/shots" pionc run shots
```

The separate `shots/` program uses Invar's offscreen renderer to draw the app's panel with synthetic data in light and dark modes at 3×. Set `KITEBAR_FILM=1` in the same command to also write a 60 fps interaction recording to `Kitebar.mp4`, or `KITEBAR_FILM=only` for video alone. The packaged app does not run this program.

On a Mac, set `KITEBAR_WINDOWS=1` to preview the Windows catalogue and Ctrl shortcuts on Metal. The Tester uses platform 3. These pictures still use the Mac text renderer. For a shorter run, set `KITEBAR_SHOT_PAGES` to a comma-separated list of scene names. For example, to draw just the favorites page and its search result in both themes, run

```sh
KITEBAR_WINDOWS=1 KITEBAR_SHOT_PAGES=15-favorites,16-vsc KITEBAR_SHOTS="$PWD/out/shots" pionc run shots
```

Use the scene names in `shots/src/windows.pion` for Windows previews, including `10-windows-simulated-keys` and `11-windows-simulated-actions`. The Windows filenames omit `-windows-simulated`. For the default Mac set, use the names in `demo_pages()` or the toast names in `shots/src/main.pion`. Set `KITEBAR_COMPARE=1` with the Windows preview to center pictures on the same 768 × 492 canvas as the films. At 3× this gives H.264 an even 2304 × 1476 frame. Use `KITEBAR_FILM=filters` with the Windows preview for a separate recording of clipboard type selection and action search in `Kitebar-filters.mp4`.

For scenes 15 and 16 only, the picture program can read seven local PNGs from `KITEBAR_DEMO_ICONS` before mounting the panel. The directory must contain `slack.png`, `cursor.png`, `spotify.png`, `claude.png`, `comet.png`, `vscode.png` and `onedrive.png`. Without this optional directory the synthetic Windows apps use the launcher's fallback icons. The files are neither downloaded nor bundled with the app.

Windows CI uses `shots` as the only test root so Pion resolves the shared dependencies once. It selects the four packages explicitly and sets `PION_JOBS=2`, `INVAR_NO_SINGLE_INSTANCE=1` and a fresh `KITEBAR_SHOTS` directory for the development test command only.

```sh
pionc test --package engine --package desktop --package kitebar --package kitebar_shots shots
```

The picture test renders only on Windows with a nonempty destination. The driver publishes only complete PNG sets to `out/windows-shots`. The workflow uses compression level 1 for the 26-picture artifact and leaves the PNG files unchanged. Packaging and smoke require successful Pion and native tests, picture validation and a successful release build. The driver compiles the smoke observer alongside the tests. macOS CI runs `pionc test .` to skip the Windows picture test.

Use `pionc check shots` to check the picture program or `pionc run shots` to run it independently. On Windows, it renders the same panel with synthetic applications, shortcut paths and clipboard entries. Invar uses DirectWrite and a Direct3D 11 WARP offscreen device. The Windows path writes PNG files directly from the rendered pixels. These pictures show the opaque ground. Only the packaged launcher test exercises the rounded clip, its antialiased edge and click-through corners on a live desktop. The Mac film path stays separate.

On Windows, the renderer waits for asynchronous textures before reading back the pixels. The test fails if an embedded SVG fails to load. In both themes of scene `21-color-actions`, it checks the Enter glyph in the footer and the action menu for visible pixels, size and alignment. After saving each `15-favorites` PNG, the test hovers over the second row and checks an in-memory 3× D3D11 readback for exactly six background pixels (2 DIP) between the selected and hovered highlights.

The `Kitebar-Windows-x64-3x` artifact contains 26 native 2250 × 1425 PNGs, one per theme for each of 13 scenes. They cover suggestions, `gh invar`, a clipboard text preview, the quick link form, shortcut settings, clipboard actions, favorites, `vsc`, a color preview, the type picker, filtered actions, the quick links list and color actions. Scenes `17-clip-color` and `21-color-actions` share eight clips with `#f89038` from Comet selected in row seven. Scene 21 opens the menu with Ctrl+K. The other scenes and films keep the original samples. The Windows test always renders the full set. The driver rejects missing or extra filenames, incorrect dimensions and incomplete PNGs. The pictures are separate from the application archive. They show the panel only, without the Windows desktop.

## Assets and notices

- `python3 engine/tools/pinyin.py` rebuilds the checked-in table from the checksum-pinned Unicode 17.0 Unihan archive. It reads kMandarin, kTGHZ2013 and kXHC1983 for U+4E00–U+9FFF. The lookup retains alternate readings, removes tones and maps ü to v.
- Interface icons are pure MIT vector contours from `invar/packages/icons` (plus one MIT return-key contour in `src/glyphs.pion`), rendered directly as GPU shapes without SVG rasterization.
- The application icon is independent of the interface icons. Render `packaging/Kitebar.svg` to a 1024 × 1024 RGBA `packaging/Kitebar.png` with `@resvg/resvg-js` 2.6.2, then run `python3 scripts/icons.py` with Pillow 11.3.0 to recreate the ICNS and ICO files. Normal builds need no image tools. The macOS menu bar uses the system SF Symbol `k.square.fill` as a template image.
- The archives include Unicode, Pion, pion-packages and Invar licenses and notices. The pion-packages notices are copied from `53bb09d384790250b92402417c60c071ca4672d8`. Refresh them with dependency updates.
