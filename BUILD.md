# Building Kitebar

The desktop job and the local build use the same driver and targets. Use an Apple Silicon Mac with macOS 15 or later, or x64 Windows 10 or 11 with the Windows 10 SDK or later. Both builds need Git, Python 3.9 or later and curl.

## Source layout

Check out Invar next to this checkout. From the Kitebar root, with no existing sibling named `invar`, run

```sh
git clone --no-checkout https://github.com/AFK-surf/invar.git ../invar
git -C ../invar checkout --detach 7cfb7af6a08c2e5eca0b8dc009b2f81c37a0ff09
```

Pion resolves the package tags in the manifests, including the same `url-v0.1.3` that Invar uses. No separate pion-packages checkout is needed. The build downloads the official compiler archive for `413204a153e1511a0d34b83ef392b3a3889d9fbf` from `ci-toolchains-4` into `out/` and verifies its SHA-256 on every use. The operating system's installed compiler version is irrelevant.

The root package `kitebar` shares a workspace and a lockfile with `engine` and `desktop`. The `shots` program depends on the launcher and keeps its own `shots/pion.lock` outside the workspace. This keeps the launcher as the root build entry point. Before packaging on either platform, the driver checks that the executable contains `KITEBAR_SMOKE` and rejects one containing `KITEBAR_SHOTS`.

## macOS

Install the Xcode command line tools with the macOS 15 SDK or newer. Run `python3 scripts/build.py`. The deployment target and the bundle's minimum system version are both 15.0. The build verifies the architecture, signs locally with the ad hoc identity, checks the signature and writes `out/Kitebar-macOS-arm64.zip`. No certificate or notarization service is used.

Pion's prebuilt runtime targets macOS 15.8. Both local and CI builds fetch and SHA-256 verify the upstream `scripts/build-runtime.sh` at the compiler commit, then rebuild the core and SIMD libraries for 15.0 from the bundled sources in a temporary directory. The original compiler distribution stays intact. The builder skips Pion's size check because it requires a separate script from the Pion source tree.

## Windows

Use a Visual Studio 2022 **x64 Native Tools** prompt with the C++ desktop workload and Windows SDK. Install x64 LLVM (clang, clang++, lld, llvm-rc) in the standard Program Files directory, and Git for Windows including Bash in its default location. Run `python scripts/build.py`. Invar's fetch script downloads the WebView2 SDK and static loader. The driver sets `PION_WIN_ABI=msvc` and lets Pion compile the matching runtime from its distribution.

Invar supplies WinMain and the Windows GUI subsystem. The root manifest links resource 1 (the application icon) and `MBUI_ENV` (UTF-8 identity for pre-main single-instance handover). Both input files live beside the RC file. The build verifies x64, GUI subsystem, identity and DLL imports and writes `out/Kitebar-Windows-x64.zip`.

## Verification

The `Desktop` workflow runs on pull requests and main. On each hosted OS, `scripts/build.py --ci` runs the engine, desktop and app tests in one Pion invocation alongside native fixture compilation and unit tests. It then builds and unpacks the release archive. It starts that copy with `KITEBAR_SMOKE=1`, checks visible → hidden → visible via OS window geometry scoped to the child PID and requires a clean exit. The normal build does not start the app.

On Windows CI, the driver downloads ccache 4.14.4, verifies its SHA-256 and unpacks it under `RUNNER_TEMP`. Pion launches `CC` as a single executable when building the MSVC runtime. The driver copies ccache to `clang.exe` and `clang++.exe` and checks both copies with `--version`. Pion receives their absolute paths in `CC` and `CXX`. The copies find the real compilers through `CCACHE_PATH`, which contains only the LLVM bin directory. Native tests and the smoke observer still call LLVM directly.

Pion's test and release commands share the temporary cache. It reads Clang's dependency files to reuse matching C and C++ objects. The log shows each command's duration and cumulative cache statistics after tests and again after the release build. The driver removes the cache without uploading it. Local builds and macOS do not require ccache.

Further integration tests run only on disposable GitHub-hosted runners. The Mac fixture opens its own destination window and a separate panel, checks focus restoration and uses a private pasteboard. Windows tests exercise clipboard and foreground handover using synthetic data, then start the same unpacked copy of `Kitebar.exe` to check global hotkeys. **These Windows tests replace the clipboard and must never run on a workstation.**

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

Windows CI uses `shots` as the only test root so Pion resolves the shared dependencies once. It selects the four packages explicitly and points `KITEBAR_SHOTS` at an empty temporary directory.

```sh
pionc test --package engine --package desktop --package kitebar --package kitebar_shots shots
```

The picture test renders only on Windows with a nonempty destination. The driver checks the PNGs and publishes the complete set to `out/windows-shots` before building the release. It compiles the smoke observer alongside the tests. macOS CI runs `pionc test .` to skip the Windows picture test.

Use `pionc check shots` to check the picture program or `pionc run shots` to run it independently. On Windows, it renders the same panel with synthetic applications, shortcut paths and clipboard entries. Invar uses DirectWrite and a Direct3D 11 WARP offscreen device. The Windows path writes PNG files directly from the rendered pixels. The Mac film path stays separate.

On Windows, the renderer waits for asynchronous textures before reading back the pixels. The test fails if an embedded SVG fails to load. In both themes of scene `21-color-actions`, it checks the Enter glyph in the footer and the action menu for visible pixels, size and alignment.

The `Kitebar-Windows-x64-3x` artifact contains 26 native 2250 × 1425 PNGs, one per theme for each of 13 scenes. They cover suggestions, `gh invar`, a clipboard text preview, the quick link form, shortcut settings, clipboard actions, favorites, `vsc`, a color preview, the type picker, filtered actions, the quick links list and color actions. Scenes `17-clip-color` and `21-color-actions` share eight clips with `#f89038` from Comet selected in row seven. Scene 21 opens the menu with Ctrl+K. The other scenes and films keep the original samples. The Windows test always renders the full set. The driver rejects missing or extra filenames, incorrect dimensions and incomplete PNGs. The pictures are separate from the application archive. They show the panel only, without the Windows desktop.

## Assets and notices

- `python3 engine/tools/pinyin.py` rebuilds the checked-in table from the checksum-pinned Unicode 17.0 Unihan archive. It reads kMandarin, kTGHZ2013 and kXHC1983 for U+4E00–U+9FFF. The lookup retains alternate readings, removes tones and maps ü to v.
- Kitebar embeds a subset of Comma's Central Icons SVGs in `src/glyphs_made.pion`. Normal builds need no Cue checkout. To regenerate the interface icons, run `python3 scripts/glyphs.py /path/to/Cue` with a local Cue repository containing the pinned revision `faa55ef49f7bbdc13fa492048dfa49bd3db18db5`. Both archives include [the icon notice](packaging/notices/comma-icons.txt) in `Licenses/`.
- The application icon is independent of the interface icons. Render `packaging/Kitebar.svg` to a 1024 × 1024 RGBA `packaging/Kitebar.png` with `@resvg/resvg-js` 2.6.2, then run `python3 scripts/icons.py` with Pillow 11.3.0 to recreate the ICNS and ICO files. Normal builds need no image tools. The macOS menu bar uses the system SF Symbol `k.square.fill` as a template image.
- The archives include Unicode, Pion, pion-packages and Invar licenses and notices. The pion-packages notices are copied from `26eb28af4370a72f8cd065d2e42409527c8dd447`. Refresh them with dependency updates.
