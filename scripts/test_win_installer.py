from pathlib import Path
import re
import tempfile
import unittest

import win_installer

REG_PATTERN = re.compile(r"\$([0-9]|R[0-9])\b")


def parse_nsis_functions(script: str) -> dict[str, str]:
    funcs: dict[str, str] = {}
    current_name: str | None = None
    lines: list[str] = []
    for raw in script.splitlines():
        stripped = raw.strip()
        m_start = re.match(r"^Function\s+([^\s;]+)$", stripped)
        if m_start:
            current_name = m_start.group(1)
            lines = []
            continue
        if stripped == "FunctionEnd" and current_name is not None:
            funcs[current_name] = "\n".join(lines)
            current_name = None
            lines = []
            continue
        if current_name is not None:
            lines.append(raw)
    return funcs


def written_registers(body: str) -> set[str]:
    """Conservatively find every $0..$9 / $R0..$R9 written inside an NSIS function body."""
    written: set[str] = set()
    for raw in body.splitlines():
        line = raw.split(";", 1)[0].strip()
        if not line:
            continue
        if line.startswith("Push ") or line.startswith("Pop "):
            # Pop writes into a register; handle Push/Pop pairing separately.
            if line.startswith("Pop "):
                m = re.match(r"^Pop\s+\$([0-9]|R[0-9])\b", line)
                if m:
                    written.add(m.group(1))
            continue
        m_op = re.match(
            r"^(?:StrCpy|StrLen|IntOp|ReadINIStr|ReadRegStr|ReadRegDWORD|EnumRegKey|FileOpen)\s+\$([0-9]|R[0-9])\b",
            line,
        )
        if m_op:
            written.add(m_op.group(1))
        if line.startswith("System::Call "):
            for m_out in re.finditer(r"\.([rR][0-9])\b", line):
                tok = m_out.group(1)
                written.add(tok[1] if tok[0] == "r" else tok)
    return written


def pushed_and_popped(body: str) -> tuple[list[str], list[str]]:
    """Return saved entry pushes and exit pops (ignoring System::Alloc / ?e stack slots)."""
    entry_pushes: list[str] = []
    exit_pops: list[str] = []
    lines = [raw.split(";", 1)[0].strip() for raw in body.splitlines()]
    lines = [ln for ln in lines if ln]
    # Collect contiguous Push block at start of function.
    for ln in lines:
        m = re.match(r"^Push\s+\$([0-9]|R[0-9])\b", ln)
        if m:
            entry_pushes.append(m.group(1))
        else:
            break
    # Collect contiguous Pop block at end of function.
    for ln in reversed(lines):
        m = re.match(r"^Pop\s+\$([0-9]|R[0-9])\b", ln)
        if m:
            exit_pops.append(m.group(1))
        else:
            break
    exit_pops.reverse()
    return entry_pushes, exit_pops


class WinInstallerScriptTests(unittest.TestCase):
    def _render_both(self) -> tuple[str, str]:
        with tempfile.TemporaryDirectory() as tmp:
            stage = Path(tmp)
            for name in win_installer.MANAGED_TOP_FILES:
                (stage / name).write_bytes(name.encode("utf-8"))
            (stage / "Licenses" / "Kitebar").mkdir(parents=True)
            (stage / "Licenses" / "Kitebar" / "LICENSE.unicode").write_text("u", encoding="utf-8")
            setup_script = win_installer.render_setup_nsi(
                stage,
                Path("C:/out/Kitebar-Setup-0.1.16-1016-x64-win.exe"),
                "0.1.16",
                1016,
                Path("C:/repo/Kitebar.ico"),
            )
            uninst_script = win_installer.render_uninstaller_helper_nsi(
                Path("C:/tmp/make-uninstaller.exe"),
                Path("C:/stage/Uninstall-Kitebar.exe"),
                "0.1.16",
                Path("C:/repo/Kitebar.ico"),
                managed_files=[
                    "Kitebar.exe",
                    "kitebar-updater.exe",
                    ".invar-build-id",
                    "Uninstall-Kitebar.exe",
                    "Licenses\\Kitebar\\LICENSE.unicode",
                ],
                license_dirs=["Licenses\\Kitebar", "Licenses"],
            )
        return setup_script, uninst_script

    def test_naming_and_vi_product_version(self):
        self.assertEqual(
            win_installer.release_installer_name("0.1.16", 1016),
            "Kitebar-Setup-0.1.16-1016-x64-win.exe",
        )
        self.assertEqual(win_installer.ci_installer_name(), "Kitebar-Setup-Windows-x64.exe")
        self.assertEqual(win_installer.vi_product_version("0.1.16"), "0.1.16.0")
        self.assertEqual(win_installer.vi_product_version("invalid"), "0.0.0.0")
        self.assertEqual(
            win_installer.directory_mutex_name(r"C:\Program Files\Kitebar\\"),
            win_installer.directory_mutex_name(r"c:\program files\kitebar"),
        )
        self.assertEqual(len(win_installer.LEGACY_KITEBAR_UPDATER_SHA256S), 8)
        for digest in win_installer.LEGACY_KITEBAR_UPDATER_SHA256S:
            self.assertRegex(digest, r"^[0-9a-f]{64}$")

    def test_collect_managed_entries_uses_product_specific_license_dir(self):
        with tempfile.TemporaryDirectory() as tmp:
            stage = Path(tmp)
            for name in win_installer.MANAGED_TOP_FILES:
                (stage / name).write_bytes(name.encode("utf-8"))
            (stage / "Licenses" / "Kitebar" / "invar").mkdir(parents=True)
            (stage / "Licenses" / "Kitebar" / "LICENSE.unicode").write_text("u", encoding="utf-8")
            (stage / "Licenses" / "Kitebar" / "invar" / "LICENSE").write_text("i", encoding="utf-8")
            entries, dirs = win_installer.collect_managed_entries(stage)
            rels = [rel for rel, _ in entries]
            self.assertIn("kitebar-updater.exe", rels)
            self.assertIn("Uninstall-Kitebar.exe", rels)
            self.assertIn("Licenses\\Kitebar\\LICENSE.unicode", rels)
            self.assertIn("Licenses\\Kitebar\\invar\\LICENSE", rels)
            self.assertNotIn("invar-updater.exe", rels)
            self.assertEqual(dirs, ["Licenses\\Kitebar\\invar", "Licenses\\Kitebar", "Licenses"])
            for _, digest in entries:
                self.assertEqual(len(digest), 64)

    def test_nsis_register_hygiene(self):
        """Static gate: every NSIS helper preserves written registers, has zero early Return, zero unreferenced funcs, zero RMDir /r."""
        setup_script, uninst_script = self._render_both()
        for label, script in (("setup", setup_script), ("uninstaller", uninst_script)):
            with self.subTest(script=label):
                self.assertNotIn("RMDir /r", script)
                self.assertNotIn("${EndIf}}", script)
                self.assertNotIn("${ExitDo}}", script)
                self.assertNotIn("${DoWhile}}", script)
                self.assertNotIn("${If}}", script)
                # Ban unquoted `t $Var` inside System::Call (breaks on spaces/Unicode paths).
                for lineno, raw in enumerate(script.splitlines(), 1):
                    st = raw.split(";", 1)[0].strip()
                    if st.startswith("System::Call "):
                        self.assertIsNone(
                            re.search(r"\bt\s+\$[A-Za-z_]", st),
                            f"{label} line {lineno} uses unquoted t $Var in System::Call: {st}",
                        )
                # Ensure LogicLib directives are one per line and If/EndIf are balanced.
                if_depth = 0
                for lineno, raw in enumerate(script.splitlines(), 1):
                    st = raw.split(";", 1)[0].strip()
                    self.assertLessEqual(
                        st.count("${If}") + st.count("${IfNot}") + st.count("${EndIf}"),
                        1,
                        f"{label} line {lineno} has multiple LogicLib If/EndIf directives: {st[:120]}",
                    )
                    if st.startswith("${If}") or st.startswith("${IfNot}"):
                        if_depth += 1
                    elif st == "${EndIf}":
                        if_depth -= 1
                        self.assertGreaterEqual(if_depth, 0, f"{label} line {lineno}: unmatched EndIf")
                self.assertEqual(if_depth, 0, f"{label}: unclosed If/IfNot count={if_depth}")
                funcs = parse_nsis_functions(script)
                self.assertGreater(len(funcs), 0)
                calls = set(re.findall(r"\bCall\s+([^\s;]+)", script))
                for name, body in funcs.items():
                    if name != ".onInit":
                        self.assertIn(name, calls, f"{label}: unreferenced function {name}")
                    # Forbid early Return inside helper functions.
                    for raw in body.splitlines():
                        code = raw.split(";", 1)[0].strip()
                        self.assertNotEqual(code, "Return", f"{label}: early Return in {name}")
                    if name == ".onInit":
                        continue
                    pushes, pops = pushed_and_popped(body)
                    written = written_registers(body)
                    # Balance: entry Push list must be exact reverse of exit Pop list.
                    self.assertEqual(
                        pushes,
                        list(reversed(pops)),
                        f"{label}:{name}: unbalanced entry Push {pushes} vs exit Pop {pops}",
                    )
                    # Every written register must be saved by Push at entry.
                    unsaved = written - set(pushes)
                    # Only StringSha256/FileSha256/ReadLegacyBuildId use `Pop $8` right after `?e`,
                    # which is still covered because `$8` is saved at entry.
                    self.assertEqual(
                        unsaved,
                        set(),
                        f"{label}:{name}: unsaved written registers {sorted(unsaved)}",
                    )
                    if name.endswith("EnsureUtf16File"):
                        self.assertNotIn(
                            "WriteFile(p r1, p R5, i 2, p R8, p 0) i .r0",
                            body,
                            f"{label}:{name}: WriteFile must not clobber $0 path before DeleteFileW(t r0)",
                        )

    def test_uninstaller_verifies_manifest_self_hash_and_err_abort(self):
        _, script = self._render_both()
        self.assertNotIn("RMDir /r", script)
        self.assertNotIn("invar-updater.exe", script)
        self.assertIn(".kitebar-manifest.ini", script)
        self.assertIn("Call un.AcquireDirMutex", script)
        self.assertIn("Call un.EnsureUtf16File", script)
        self.assertIn("Call un.FileSha256", script)
        self.assertIn("Call un.ShortcutMatchesTarget", script)
        self.assertIn('$RetStatus == "ERR"', script)
        # Uninstall-Kitebar.exe must be verified against manifest and deleted before manifest itself.
        uninst_del_idx = script.index('DeleteFileW(t "$INSTDIR\\Uninstall-Kitebar.exe")')
        manifest_del_idx = script.index('DeleteFileW(t "$INSTDIR\\.kitebar-manifest.ini")')
        self.assertLess(uninst_del_idx, manifest_del_idx)
        self.assertIn("IShellLinkW", script)
        self.assertIn("kernel32::DeleteFileW", script)
        self.assertIn('RMDir "$INSTDIR\\Licenses\\Kitebar"', script)
        self.assertIn('RMDir "$INSTDIR"', script)

    def test_setup_script_stages_payload_checks_ownership_mutex_and_rollback(self):
        script, _ = self._render_both()
        self.assertNotIn("RMDir /r", script)
        self.assertNotIn("MUI_PAGE_DIRECTORY", script)
        self.assertIn("AutoCloseWindow true", script)
        self.assertIn("ShowInstDetails nevershow", script)
        self.assertIn("Page instfiles", script)
        self.assertIn('$PLUGINSDIR\\payload', script)
        self.assertIn("Call AcquireDirMutex", script)
        self.assertIn("Call EnsureUtf16File", script)
        self.assertIn("Call ReadKitebarBinaryBuild", script)
        self.assertIn("Call ReadLegacyBuildId", script)
        self.assertIn("Call CheckManifestOwned", script)
        self.assertIn("Call ShortcutMatchesTarget", script)
        self.assertIn("Call FileSha256", script)
        self.assertIn('WriteINIStr "$INSTDIR\\.kitebar-manifest.ini" "install" "product" "surf.afk.kitebar"', script)
        self.assertIn("GetPrivateProfileSectionNamesW", script)
        self.assertIn("lstrlenW", script)
        self.assertIn("SetOutPath \"$INSTDIR\"", script)
        self.assertIn("unexpected colon", script)
        self.assertIn("unexpected trailing text after closing quote", script)
        self.assertIn("unclosed quote", script)
        self.assertIn("Goto Rollback", script)
        self.assertIn("SetErrorLevel 3", script)
        self.assertIn("SetErrorLevel 4", script)
        self.assertIn("SetErrorLevel 5", script)
        self.assertIn("SetErrorLevel 6", script)
        for digest in win_installer.LEGACY_KITEBAR_UPDATER_SHA256S:
            self.assertIn(digest, script)


if __name__ == "__main__":
    unittest.main()
