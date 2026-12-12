// Black-box test of the unpacked Windows executable. Only a disposable
// GitHub-hosted desktop is eligible. The marker never launches Kitebar.
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <dwmapi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#ifdef _MSC_VER
#pragma comment(lib, "dwmapi.lib")
#endif

static PROCESS_INFORMATION app;
static HWND fixture, panel;
static HANDLE marker;
static HWINEVENTHOOK show_hook;
static wchar_t shortcut[32768], query[17];
static int own_link, gestures, keys;
static LARGE_INTEGER frequency;
static const char *stage = "setup";

static int env_is(const char *name, const char *value) {
  const char *v = getenv(name);
  return v && !strcmp(v, value);
}

static void cleanup(void) {
  if (show_hook) UnhookWinEvent(show_hook);
  if (app.hProcess) {
    // The tray app keeps running on window close. Use only our original
    // process handle, never a PID from window enumeration.
    if (WaitForSingleObject(app.hProcess, 0) == WAIT_TIMEOUT) {
      TerminateProcess(app.hProcess, 0);
      if (WaitForSingleObject(app.hProcess, 3000) != WAIT_OBJECT_0)
        fputs("Kitebar did not stop within 3s\n", stderr);
    }
    CloseHandle(app.hProcess);
  }
  if (app.hThread) CloseHandle(app.hThread);
  if (marker) CloseHandle(marker);
  if (fixture) DestroyWindow(fixture);
  if (own_link && !DeleteFileW(shortcut)) fputs("Could not remove test shortcut\n", stderr);
}

static _Noreturn void fail(const char *what, int line) {
  fprintf(stderr, "Kitebar launcher: %s, line %d: %s (last error %lu)\n", stage, line, what, GetLastError());
  exit(1);
}
#define REQUIRE(x) do { if (!(x)) fail(#x, __LINE__); } while (0)

static void event_name(wchar_t *out, const wchar_t *id) {
  GUID guid;
  REQUIRE(wcslen(id) == 38 && SUCCEEDED(CLSIDFromString((LPOLESTR)id, &guid)));
  REQUIRE(swprintf(out, 80, L"Local\\KitebarMarker-%ls", id) > 0);
}

static int marker_main(const wchar_t *id) {
  wchar_t name[80];
  event_name(name, id);
  HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, name);
  REQUIRE(event && SetEvent(event));
  CloseHandle(event);
  return 0;
}

// Serialize to RAM first. CREATE_NEW makes the final write exclusive even
// if a shortcut appeared between generating the GUID and opening the file.
static void install_marker(void) {
  GUID guid;
  wchar_t id[40], name[80], args[80], self[32768];
  REQUIRE(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(&guid, id, 40));
  event_name(name, id);
  marker = CreateEventW(NULL, TRUE, FALSE, name);
  REQUIRE(marker && GetLastError() != ERROR_ALREADY_EXISTS);
  const unsigned char *bytes = (const unsigned char *)&guid;
  for (size_t i = 0; i < sizeof(guid); ++i) query[i] = L'a' + (bytes[i] % 26);
  REQUIRE(swprintf(args, 80, L"--kitebar-marker %ls", id) > 0);
  PWSTR programs = NULL;
  REQUIRE(SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_Programs, 0, NULL, &programs)));
  REQUIRE(swprintf(shortcut, 32768, L"%ls\\%ls.lnk", programs, query) > 0);
  CoTaskMemFree(programs);
  DWORD n = GetModuleFileNameW(NULL, self, 32768);
  REQUIRE(n && n < 32768);
  IShellLinkW *link = NULL;
  IPersistStream *persist = NULL;
  IStream *stream = NULL;
  REQUIRE(SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&link)));
  REQUIRE(SUCCEEDED(IShellLinkW_SetPath(link, self)));
  REQUIRE(SUCCEEDED(IShellLinkW_SetArguments(link, args)));
  REQUIRE(SUCCEEDED(IShellLinkW_QueryInterface(link, &IID_IPersistStream, (void **)&persist)));
  REQUIRE(SUCCEEDED(CreateStreamOnHGlobal(NULL, TRUE, &stream)));
  REQUIRE(SUCCEEDED(IPersistStream_Save(persist, stream, TRUE)));
  IPersistStream_Release(persist);
  IShellLinkW_Release(link);
  STATSTG stat;
  HGLOBAL data = NULL;
  REQUIRE(SUCCEEDED(IStream_Stat(stream, &stat, STATFLAG_NONAME)) && stat.cbSize.QuadPart &&
          stat.cbSize.QuadPart <= 1024 * 1024 && SUCCEEDED(GetHGlobalFromStream(stream, &data)));
  void *src = GlobalLock(data);
  REQUIRE(src);
  HANDLE f = CreateFileW(shortcut, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
  REQUIRE(f != INVALID_HANDLE_VALUE);
  own_link = 1;
  DWORD written = 0;
  BOOL ok = WriteFile(f, src, stat.cbSize.LowPart, &written, NULL);
  CloseHandle(f);
  GlobalUnlock(data);
  REQUIRE(ok && written == stat.cbSize.LowPart);
  IStream_Release(stream);
}

static DWORD owner(HWND w) {
  DWORD pid = 0;
  if (w) GetWindowThreadProcessId(w, &pid);
  return pid;
}

static int is_panel(HWND w) {
  if (!w || owner(w) != app.dwProcessId || !(GetWindowLongW(w, GWL_STYLE) & WS_POPUP)) return 0;
  wchar_t title[32];
  RECT r;
  return GetWindowTextW(w, title, 32) && !wcscmp(title, L"Kitebar") &&
         GetClientRect(w, &r) && r.right >= 500 && r.bottom >= 220;
}

static BOOL CALLBACK find_panel(HWND w, LPARAM unused) {
  (void)unused;
  if (!is_panel(w)) return TRUE;
  panel = w;
  return FALSE;
}

static int visible(void) {
  if (!panel) EnumWindows(find_panel, 0);
  if (!panel || !IsWindowVisible(panel) || IsIconic(panel)) return 0;
  REQUIRE(is_panel(panel));
  RECT bounds;
  if (!GetClientRect(panel, &bounds) || bounds.bottom < 300) return 0;
  DWORD cloaked = 0;
  return SUCCEEDED(DwmGetWindowAttribute(panel, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && !cloaked;
}

static int focused(HWND w) {
  if (!w || GetForegroundWindow() != w) return 0;
  DWORD pid = 0, tid = GetWindowThreadProcessId(w, &pid);
  if (w == fixture) {
    if (pid != GetCurrentProcessId()) return 0;
  } else if (w != panel || !is_panel(w) || WaitForSingleObject(app.hProcess, 0) != WAIT_TIMEOUT) return 0;
  GUITHREADINFO info = {0};
  info.cbSize = sizeof(info);
  return tid && GetGUIThreadInfo(tid, &info) && info.hwndActive == w && info.hwndFocus &&
         (info.hwndFocus == w || IsChild(w, info.hwndFocus)) && owner(info.hwndFocus) == pid;
}

static void pump(DWORD ms) {
  DWORD count = app.hProcess ? 1 : 0;
  DWORD r = MsgWaitForMultipleObjectsEx(count, &app.hProcess, ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
  REQUIRE(r != WAIT_FAILED && !(count && r == WAIT_OBJECT_0));
  MSG msg;
  while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
}

#define AWAIT(condition, ms) do { \
  ULONGLONG deadline = GetTickCount64() + (ms); \
  while (!(condition)) { \
    if (GetTickCount64() >= deadline) fail(#condition, __LINE__); \
    pump(5); \
  } \
} while (0)

// Wake the message wait on a show notification. The time endpoint always
// comes from observing the live HWND, not a queued notification timestamp.
static void CALLBACK shown(HWINEVENTHOOK hook, DWORD event, HWND w, LONG object, LONG child,
                           DWORD thread, DWORD timestamp) {
  (void)hook; (void)event; (void)w; (void)object; (void)child; (void)thread; (void)timestamp;
}

static LONGLONG ticks(void) {
  LARGE_INTEGER t;
  REQUIRE(QueryPerformanceCounter(&t));
  return t.QuadPart;
}

// One atomic SendInput call per chord or character. A focus transition
// between gestures always stops the test before sending the next one.
static LONGLONG press(HWND expected, WORD key, int ctrl, int alt, int unicode) {
  INPUT in[6] = {0};
  int count = 0;
  if (ctrl) in[count++].ki.wVk = VK_LCONTROL;
  if (alt) in[count++].ki.wVk = VK_LMENU;
  if (unicode) {
    in[count].ki.wScan = key;
    in[count].ki.dwFlags = KEYEVENTF_UNICODE;
  } else in[count].ki.wVk = key;
  ++count;
  for (int i = 0; i < count; ++i) {
    in[i].type = INPUT_KEYBOARD;
    in[2 * count - i - 1] = in[i];
    in[2 * count - i - 1].ki.dwFlags |= KEYEVENTF_KEYUP;
  }
  REQUIRE(focused(expected) && GetForegroundWindow() == expected);
  LONGLONG start = ticks();
  REQUIRE(SendInput(2 * count, in, sizeof(INPUT)) == (UINT)(2 * count));
  ++gestures;
  keys += count;
  return start;
}

static void dismiss(void) {
  press(panel, VK_ESCAPE, 0, 0, 0);
  AWAIT(IsWindow(panel) && !IsWindowVisible(panel) && focused(fixture), 4000);
}

static void summon(WORD key, int sample) {
  REQUIRE(!IsWindowVisible(panel) && focused(fixture));
  LONGLONG start = press(fixture, key, 1, 1, 0);
  AWAIT(visible(), 4000);
  LONGLONG elapsed = ticks() - start;
  AWAIT(focused(panel), 4000);
  if (sample >= 0) {
    printf("Ctrl+Alt+Space %s=%d ticks=%lld visible_ms=%.3f chords=1 keydowns=3\n",
           sample ? "sample" : "warmup", sample, elapsed, 1000.0 * elapsed / frequency.QuadPart);
  }
}

// Before Enter, verify that the tested search field actually received the
// unique query. A lost input must never launch an unrelated default result.
// Read only a fresh copy owned by the specific Kitebar child on this runner.
static int copied_query(DWORD old_seq) {
  DWORD now = GetClipboardSequenceNumber();
  if (!now || now == old_seq || owner(GetClipboardOwner()) != app.dwProcessId || !OpenClipboard(fixture))
    return 0;
  int match = 0;
  if (GetClipboardSequenceNumber() == now && owner(GetClipboardOwner()) == app.dwProcessId &&
      IsClipboardFormatAvailable(CF_UNICODETEXT)) {
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h && GlobalSize(h) >= sizeof(query)) {
      const void *p = GlobalLock(h);
      if (p) {
        match = !memcmp(p, query, sizeof(query));
        GlobalUnlock(h);
      }
    }
    if (match) match = EmptyClipboard();
  }
  CloseClipboard();
  return match;
}

static void exercise(void) {
  stage = "initial Kitebar panel";
  AWAIT(visible() && focused(panel), 12000);
  stage = "initial Esc and focus restoration";
  dismiss();
  puts("first show, Escape and external focus passed");
  stage = "launcher hotkey";
  for (int i = 0; i <= 11; ++i) {
    summon(VK_SPACE, i);
    dismiss();
  }
  stage = "clipboard hotkey, single Esc and focus restoration";
  summon('V', -1);
  dismiss();
  puts("Ctrl+Alt+V and one Escape returned focus to the fixture");
  stage = "search for newly installed shortcut";
  int start_keys = keys, start_gestures = gestures;
  summon(VK_SPACE, -1);
  for (size_t i = 0; query[i]; ++i) press(panel, query[i], 0, 0, 1);
  DWORD sequence = GetClipboardSequenceNumber();
  press(panel, 'A', 1, 0, 0);
  press(panel, 'C', 1, 0, 0);
  AWAIT(copied_query(sequence), 4000);
  stage = "first-result marker launch";
  REQUIRE(WaitForSingleObject(marker, 0) == WAIT_TIMEOUT);
  press(panel, VK_RETURN, 0, 0, 0);
  AWAIT(WaitForSingleObject(marker, 0) == WAIT_OBJECT_0 && !IsWindowVisible(panel), 8000);
  printf("first_result=marker query_chars=%zu task_gestures=%d task_keydowns=%d "
         "verification_gestures=2 verification_keydowns=4 total_gestures=%d total_keydowns=%d\n",
         wcslen(query), gestures - start_gestures - 2, keys - start_keys - 4, gestures, keys);
}

static void launch(const wchar_t *path) {
  wchar_t full[32768], line[32768];
  DWORD n = GetFullPathNameW(path, 32768, full, NULL);
  REQUIRE(n && n < 32768 && wcsrchr(full, L'\\') &&
          !_wcsicmp(wcsrchr(full, L'\\') + 1, L"Kitebar.exe"));
  DWORD attr = GetFileAttributesW(full);
  REQUIRE(attr != INVALID_FILE_ATTRIBUTES && !(attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)));
  REQUIRE(swprintf(line, 32768, L"\"%ls\"", full) > 0);
  REQUIRE(!getenv("KITEBAR_SMOKE"));
  STARTUPINFOW si = {0};
  si.cb = sizeof(si);
  REQUIRE(CreateProcessW(full, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &app));
  show_hook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, NULL, shown, app.dwProcessId, 0,
                             WINEVENT_OUTOFCONTEXT);
  REQUIRE(show_hook);
}

int main(void) {
  if (!env_is("GITHUB_ACTIONS", "true") || !env_is("RUNNER_KIND", "github-hosted") ||
      !env_is("RUNNER_OS", "Windows") || !env_is("KITEBAR_DISPOSABLE_WINDOWS", "1")) {
    fputs("Requires explicit opt-in on a disposable GitHub-hosted Windows runner\n", stderr);
    return 2;
  }
  HDESK desk = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
  if (!desk) {
    fputs("No interactive input desktop for the launcher fixture\n", stderr);
    return 3;
  }
  CloseDesktop(desk);
  int argc;
  wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  REQUIRE(argv);
  if (argc == 3 && !wcscmp(argv[1], L"--kitebar-marker")) {
    int result = marker_main(argv[2]);
    LocalFree(argv);
    return result;
  }
  REQUIRE(argc == 2);
  setvbuf(stdout, NULL, _IONBF, 0);
  REQUIRE(!atexit(cleanup) && SUCCEEDED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED)));
  REQUIRE(QueryPerformanceFrequency(&frequency));
  printf("QPC Hz=%lld, measured from SendInput to visible uncloaked panel HWND\n", frequency.QuadPart);
  install_marker();
  stage = "fixture foreground";
  WNDCLASSW cls = {0};
  cls.hInstance = GetModuleHandleW(NULL);
  cls.lpfnWndProc = DefWindowProcW;
  cls.lpszClassName = L"KitebarLauncherFixture";
  REQUIRE(RegisterClassW(&cls));
  fixture = CreateWindowExW(0, cls.lpszClassName, L"Kitebar CI destination", WS_OVERLAPPEDWINDOW,
                            80, 80, 300, 160, NULL, NULL, GetModuleHandleW(NULL), NULL);
  REQUIRE(fixture);
  ShowWindow(fixture, SW_SHOW);
  SetForegroundWindow(fixture);
  SetFocus(fixture);
  AWAIT(focused(fixture), 4000);
  stage = "launching unpacked Kitebar";
  launch(argv[1]);
  LocalFree(argv);
  exercise();
  CoUninitialize();
  return 0;
}
