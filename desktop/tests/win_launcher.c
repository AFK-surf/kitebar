// Black-box test of the unpacked Windows executable. Only a disposable
// GitHub-hosted desktop is eligible. The marker never launches Kitebar.
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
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
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "gdi32.lib")
#endif

static PROCESS_INFORMATION app;
static HWND fixture, panel, edit, patch;
static int patch_clicks;
static int accepting, changes;
static const wchar_t previous[] = L"Kitebar fixture A";
static const wchar_t *expected_paste = previous;
static int expected_changes = 1;
static wchar_t preferences[32768];
static ULONGLONG run_deadline;
static HANDLE marker;
static HWINEVENTHOOK show_hook;
static wchar_t shortcut[32768], query[17];
static int own_link, gestures, keys;
static LARGE_INTEGER frequency;
static const char *stage = "setup";
static double reopen_ms[2][12];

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

static DWORD owner(HWND w);

static void report_window(const char *name, HWND w, DWORD expected) {
  if (!w || !expected || owner(w) != expected) {
    fprintf(stderr, "%s unavailable\n", name);
    return;
  }
  RECT r = {0};
  GetClientRect(w, &r);
  GUITHREADINFO info = {0};
  info.cbSize = sizeof(info);
  DWORD tid = GetWindowThreadProcessId(w, NULL);
  int valid = tid && GetGUIThreadInfo(tid, &info);
  fprintf(stderr, "%s visible=%d iconic=%d client=%ldx%ld foreground=%d active=%d focus=%d\n",
          name, !!IsWindowVisible(w), !!IsIconic(w), r.right, r.bottom, GetForegroundWindow() == w,
          valid && info.hwndActive == w, valid && owner(info.hwndFocus) == expected &&
          (info.hwndFocus == w || IsChild(w, info.hwndFocus)));
}

static _Noreturn void fail(const char *what, int line) {
  fprintf(stderr, "Kitebar launcher: %s, line %d: %s (last error %lu)\n", stage, line, what, GetLastError());
  report_window("fixture", fixture, GetCurrentProcessId());
  if (app.hProcess && WaitForSingleObject(app.hProcess, 0) == WAIT_TIMEOUT)
    report_window("panel", panel, app.dwProcessId);
  exit(1);
}
#define REQUIRE(x) do { if (!(x)) fail(#x, __LINE__); } while (0)

// This edit is the same control before and after every panel transition.
// A duplicate paste or any change other than the older fixture is fatal.
static LRESULT CALLBACK destination(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
  if (patch && w == patch) {
    // The background patch never takes the foreground. It only counts clicks
    // that passed through the panel's transparent corner.
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_LBUTTONDOWN) ++patch_clicks;
    return DefWindowProcW(w, msg, wp, lp);
  }
  if (msg == WM_SETFOCUS && edit) {
    SetFocus(edit);
    return 0;
  }
  if (msg == WM_COMMAND && edit && (HWND)lp == edit && HIWORD(wp) == EN_CHANGE) {
    if (!accepting && GetWindowTextLengthW(edit) == 0) return 0;
    REQUIRE(accepting && GetFocus() == edit && GetForegroundWindow() == w);
    REQUIRE(owner(GetClipboardOwner()) == app.dwProcessId);
    wchar_t received[128];
    REQUIRE(GetWindowTextW(edit, received, 128) && !wcscmp(received, expected_paste));
    REQUIRE(++changes == expected_changes);
    return 0;
  }
  return DefWindowProcW(w, msg, wp, lp);
}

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

static int visible(DWORD *seen) {
  if (!panel) EnumWindows(find_panel, 0);
  if (!panel || !IsWindowVisible(panel) || IsIconic(panel)) return 0;
  REQUIRE(is_panel(panel));
  RECT bounds;
  if (!GetClientRect(panel, &bounds) || bounds.bottom < 300) return 0;
  DWORD cloaked = 0;
  if (FAILED(DwmGetWindowAttribute(panel, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)))) return 0;
  if (seen) *seen |= cloaked; // A brief cloak can fall between samples.
  return !cloaked;
}

static int focused(HWND w) {
  if (!w || GetForegroundWindow() != w) return 0;
  DWORD pid = 0, tid = GetWindowThreadProcessId(w, &pid);
  if (w == fixture) {
    if (pid != GetCurrentProcessId() || GetFocus() != edit) return 0;
  } else if (w != panel || !is_panel(w) || WaitForSingleObject(app.hProcess, 0) != WAIT_TIMEOUT) return 0;
  GUITHREADINFO info = {0};
  info.cbSize = sizeof(info);
  return tid && GetGUIThreadInfo(tid, &info) && info.hwndActive == w && info.hwndFocus &&
         (info.hwndFocus == w || IsChild(w, info.hwndFocus)) && owner(info.hwndFocus) == pid;
}

static void pump(DWORD ms) {
  REQUIRE(GetTickCount64() < run_deadline);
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
  AWAIT(owner(panel) == app.dwProcessId && !IsWindowVisible(panel) && focused(fixture), 4000);
}

static void summon(WORD key, int sample) {
  REQUIRE(owner(panel) == app.dwProcessId && !IsWindowVisible(panel) && focused(fixture));
  DWORD seen = 0;
  LONGLONG start = press(fixture, key, 1, 1, 0);
  AWAIT(visible(&seen), 4000);
  LONGLONG elapsed = ticks() - start;
  AWAIT(focused(panel), 4000);
  if (sample >= 0) {
    LONGLONG ready = ticks() - start;
    printf("Ctrl+Alt+%s %s=%d ticks=%lld visible_ms=%.3f focus_ms=%.3f chords=1 keydowns=3\n",
           key == VK_SPACE ? "Space" : "V", sample ? "sample" : "warmup", sample, elapsed,
           1000.0 * elapsed / frequency.QuadPart, 1000.0 * ready / frequency.QuadPart);
    printf("reopen %s index=%d cloak_mask=%lu\n", key == VK_SPACE ? "Space" : "V", sample, (unsigned long)seen);
    if (sample < 12) reopen_ms[key != VK_SPACE][sample] = 1000.0 * elapsed / frequency.QuadPart;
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

// Created by the UI thread when settings_came registers the first shortcut.
// Wait for that thread to pump messages as well as for the panel to appear.
// Never probe a shortcut by registering it and racing the app.
static int hotkeys_ready(void) {
  HWND w = NULL;
  while ((w = FindWindowExW(HWND_MESSAGE, w, L"InvarHotkeys", NULL))) {
    if (owner(w) != app.dwProcessId) continue;
    return SendMessageTimeoutW(w, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 200, NULL) != 0;
  }
  return 0;
}

static void fresh_preferences(void) {
  PWSTR base = NULL;
  REQUIRE(SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &base)));
  REQUIRE(swprintf(preferences, 32768, L"%ls\\surf.afk.kitebar\\kitebar.db", base) > 0);
  CoTaskMemFree(base);
  REQUIRE(GetFileAttributesW(preferences) == INVALID_FILE_ATTRIBUTES &&
          (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND));
}

static int recording_enabled(void) {
  HANDLE f = CreateFileW(preferences, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                         OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
  if (f == INVALID_HANDLE_VALUE) return 0;
  char data[65536];
  DWORD n = 0;
  BOOL ok = ReadFile(f, data, sizeof(data), &n, NULL);
  CloseHandle(f);
  if (!ok || n < 11) return 0;
  for (DWORD i = 0; i + 11 <= n; ++i) {
    if (!memcmp(data + i, "clip_ontrue", 11)) return 1;
  }
  return 0;
}

// Keep processing activation and edit messages through a human-scale copy
// interval. The success condition below is an actual edit notification.
static void settle(DWORD ms) {
  ULONGLONG until = GetTickCount64() + ms;
  while (GetTickCount64() < until) pump(10);
}

// Seen from outside the process: Invar clips the panel with DirectComposition
// and never with a window region.
static void require_no_region(HWND hwnd) {
  HRGN region = CreateRectRgn(0, 0, 0, 0);
  REQUIRE(region);
  int kind = GetWindowRgn(hwnd, region);
  REQUIRE(DeleteObject(region));
  REQUIRE(kind == ERROR);
}

static int luma(COLORREF c) {
  return (299 * GetRValue(c) + 587 * GetGValue(c) + 114 * GetBValue(c)) / 1000;
}

struct corner_probe {
  RECT bounds;   // panel window rect when sampling began
  RECT area;     // screen rect of the patch and the capture
  int pad_l;     // left shadow halo in device pixels
  int pad_t;     // top shadow halo in device pixels
  int margin;    // patch extension outside the panel window in device pixels
  int radius;    // panel radius in device pixels
  int shadow_dx; // sample distance left of card edge in device pixels
  int shadow_dy; // sample distance below top corner arc in device pixels
  int size;      // side of the captured square
  int *delta;    // white minus black luma for each captured pixel
};

static int probe_stable(const struct corner_probe *probe) {
  RECT now;
  return WaitForSingleObject(app.hProcess, 0) == WAIT_TIMEOUT && focused(panel) &&
         GetWindowRect(panel, &now) && EqualRect(&now, &probe->bounds) &&
         owner(patch) == GetCurrentProcessId() && IsWindowVisible(patch);
}

// Fill the patch, let DWM compose twice and copy the square in one BitBlt.
static const char *capture_fill(struct corner_probe *probe, int white) {
  RECT client;
  HDC dc = GetDC(patch);
  if (!dc || !GetClientRect(patch, &client)) {
    if (dc) ReleaseDC(patch, dc);
    return "patch unavailable";
  }
  int painted = FillRect(dc, &client, (HBRUSH)GetStockObject(white ? WHITE_BRUSH : BLACK_BRUSH));
  ReleaseDC(patch, dc);
  if (!painted || !GdiFlush() || !UpdateWindow(patch) || FAILED(DwmFlush()) || FAILED(DwmFlush()))
    return "patch paint or flush failed";
  if (!probe_stable(probe)) return "panel moved, closed or lost focus";
  int n = probe->size;
  BITMAPINFO info = {0};
  info.bmiHeader.biSize = sizeof info.bmiHeader;
  info.bmiHeader.biWidth = n;
  info.bmiHeader.biHeight = -n;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  void *bits = NULL;
  HDC screen = GetDC(NULL);
  HDC memory = screen ? CreateCompatibleDC(screen) : NULL;
  HBITMAP bitmap = memory ? CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, NULL, 0) : NULL;
  HGDIOBJ old = bitmap ? SelectObject(memory, bitmap) : NULL;
  int copied = old && BitBlt(memory, 0, 0, n, n, screen, probe->area.left, probe->area.top, SRCCOPY) && GdiFlush();
  if (copied) {
    const uint32_t *px = bits;
    for (int i = 0; i < n * n; ++i) {
      uint32_t v = px[i];  // BGRA
      int y = luma(RGB((v >> 16) & 255, (v >> 8) & 255, v & 255));
      probe->delta[i] += white ? y : -y;
    }
  }
  if (old) SelectObject(memory, old);
  if (bitmap) DeleteObject(bitmap);
  if (memory) DeleteDC(memory);
  if (screen) ReleaseDC(NULL, screen);
  if (!copied) return "screen capture failed";
  return probe_stable(probe) ? NULL : "panel moved, closed or lost focus during capture";
}

static void cursor_to(POINT p) {
  INPUT in = {0};
  in.type = INPUT_MOUSE;
  in.mi.dwFlags = MOUSEEVENTF_MOVE;  // An empty move reaches the panel's raw input sink.
  REQUIRE(SetCursorPos(p.x, p.y) && SendInput(1, &in, sizeof in) == 1);
  POINT now;
  AWAIT(GetCursorPos(&now) && now.x == p.x && now.y == p.y, 1000);
}

static void click(void) {
  INPUT in[2] = {0};
  in[0].type = in[1].type = INPUT_MOUSE;
  in[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
  in[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
  REQUIRE(SendInput(2, in, sizeof(INPUT)) == 2);
}

// Pixels outside the panel window follow the patch exactly, pixels in the
// shadow halo beside the card are visibly darkened by the drop shadow, the
// rounded arc keeps antialiased pixels between shadow and card interior, and
// clicks in both the shadow halo and outside the rounded corner pass through.
static const char *probe_corner(struct corner_probe *probe, int *corner, int *shadow, int *control, int *inside, int *partial) {
  ZeroMemory(probe->delta, sizeof(int) * probe->size * probe->size);
  for (int white = 0; white <= 1; ++white) {
    const char *reason = capture_fill(probe, white);
    if (reason) return reason;
  }
  int n = probe->size, r = probe->radius;
  int cx = probe->margin + probe->pad_l;
  int cy = probe->margin + probe->pad_t;
  *control = probe->delta[(cy + r) * n + (probe->margin / 2)];
  *shadow = probe->delta[(cy + r + probe->shadow_dy) * n + (cx - probe->shadow_dx)];
  *corner = probe->delta[cy * n + cx];
  *inside = probe->delta[(cy + r + 2) * n + (cx + r + 2)];
  *partial = 0;
  int low = (*inside > 0 ? *inside : 0) + 16, high = *corner - 16;
  for (int y = 0; y <= r; ++y)
    for (int x = 0; x <= r; ++x) {
      int d = probe->delta[(cy + y) * n + cx + x];
      if (d > low && d < high) ++*partial;
    }
  if (*control < 200) return "inconclusive control";
  if (*inside < 0 || *inside >= 100) return "inside follows the background";
  if (*shadow <= *inside + 60) return "shadow halo unexpectedly opaque";
  if (*control - *shadow < 10) return "panel drop shadow not visible in halo";
  if (*corner <= *inside + 60) return "corner pixel unexpectedly opaque";
  if (!*partial) return "no antialiased pixel on the arc";
  return NULL;
}

static void check_panel(const char *label) {
  REQUIRE(owner(panel) == app.dwProcessId && focused(panel));
  require_no_region(panel);
  REQUIRE(GetWindowLongW(panel, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP);
  DPI_AWARENESS_CONTEXT previous_context = SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(panel));
  REQUIRE(previous_context);
  int dpi = (int)GetDpiForWindow(panel);
  REQUIRE(dpi > 0);
  struct corner_probe probe = {0};
  REQUIRE(GetWindowRect(panel, &probe.bounds));
  probe.pad_l = MulDiv(50, dpi, 96);
  probe.pad_t = MulDiv(38, dpi, 96);
  probe.margin = MulDiv(16, dpi, 96);
  probe.radius = MulDiv(12, dpi, 96);
  probe.shadow_dx = MulDiv(2, dpi, 96);
  if (probe.shadow_dx < 2) probe.shadow_dx = 2;
  probe.shadow_dy = MulDiv(16, dpi, 96);
  probe.size = probe.margin + probe.pad_l + probe.radius + probe.margin;
  POINT corner = {probe.bounds.left + probe.pad_l, probe.bounds.top + probe.pad_t};
  SetRect(&probe.area, probe.bounds.left - probe.margin, probe.bounds.top - probe.margin,
          probe.bounds.left - probe.margin + probe.size, probe.bounds.top - probe.margin + probe.size);
  POINT far_corner = {probe.area.right - 1, probe.area.bottom - 1};
  POINT near_corner = {probe.area.left, probe.area.top};
  REQUIRE(MonitorFromPoint(near_corner, MONITOR_DEFAULTTONULL) && MonitorFromPoint(far_corner, MONITOR_DEFAULTTONULL));
  probe.delta = calloc((size_t)probe.size * probe.size, sizeof(int));
  REQUIRE(probe.delta);
  patch = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"KitebarLauncherFixture", L"", WS_POPUP,
                          probe.area.left, probe.area.top, probe.size, probe.size,
                          NULL, NULL, GetModuleHandleW(NULL), NULL);
  REQUIRE(patch && SetWindowPos(patch, panel, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_SHOWWINDOW | SWP_NOACTIVATE));

  // A just revealed panel may still be composing: retry until it settles.
  int c = 0, sh = 0, control = 0, inside = 0, partial = 0, tries = 0;
  const char *reason = "not sampled";
  ULONGLONG until = GetTickCount64() + 2000;
  do {
    if (tries++) pump(16);
    reason = probe_corner(&probe, &c, &sh, &control, &inside, &partial);
  } while (reason && GetTickCount64() < until);
  printf("%s panel dpi=%d radius_px=%d region=none luma_delta corner=%d shadow=%d control=%d inside=%d "
         "arc_partial_pixels=%d tries=%d\n", label, dpi, probe.radius, c, sh, control, inside, partial, tries);
  if (reason) fail(reason, __LINE__);

  // Click in the shadow halo and outside the rounded corner. Invar lets both through to the window underneath.
  int before = patch_clicks;
  POINT halo_pt = {corner.x - probe.shadow_dx, corner.y + probe.radius + probe.shadow_dy};
  cursor_to(halo_pt);
  AWAIT(WindowFromPoint(halo_pt) == patch, 2000);
  click();
  AWAIT(patch_clicks == before + 1, 2000);
  settle(50);
  REQUIRE(patch_clicks == before + 1 && focused(panel));
  cursor_to(corner);
  AWAIT(WindowFromPoint(corner) == patch, 2000);
  click();
  AWAIT(patch_clicks == before + 2, 2000);
  settle(50);
  REQUIRE(patch_clicks == before + 2 && focused(panel));
  POINT within = {corner.x + probe.radius + 2, corner.y + probe.radius + 2};
  cursor_to(within);
  AWAIT(WindowFromPoint(within) == panel, 2000);
  printf("%s panel halo+corner clicks passed through to fixture pid=%lu, inside hit panel pid=%lu\n",
         label, GetCurrentProcessId(), app.dwProcessId);
  // Park the pointer away from the panel so hover never changes its rows.
  POINT park = {GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN) +
                GetSystemMetrics(SM_CYVIRTUALSCREEN) - 1};
  REQUIRE(!PtInRect(&probe.bounds, park));
  cursor_to(park);

  REQUIRE(DestroyWindow(patch));
  patch = NULL;
  free(probe.delta);
  require_no_region(panel);
  REQUIRE(focused(panel) && SetThreadDpiAwarenessContext(previous_context));
}

static void seed(const wchar_t *s) {
  REQUIRE(focused(fixture));
  size_t bytes = (wcslen(s) + 1) * sizeof(wchar_t);
  HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
  REQUIRE(h);
  void *p = GlobalLock(h);
  REQUIRE(p);
  memcpy(p, s, bytes);
  GlobalUnlock(h);
  AWAIT(OpenClipboard(fixture), 2000);
  REQUIRE(EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, h) && CloseClipboard());
  settle(650);
  REQUIRE(GetClipboardOwner() == fixture && focused(fixture));
}

static void paste_previous(void) {
  stage = "explicit clipboard consent";
  summon('V', -1);
  press(panel, VK_TAB, 0, 0, 0);
  settle(80);
  press(panel, VK_RETURN, 0, 0, 0);
  AWAIT(recording_enabled(), 12000);
  dismiss();

  stage = "two synthetic copies";
  seed(previous);
  seed(L"Kitebar fixture B");
  REQUIRE(!changes && !GetWindowTextLengthW(edit));
  stage = "paste previous into original edit";
  int start_keys = keys, start_gestures = gestures;
  summon('V', -1);
  press(panel, VK_DOWN, 0, 0, 0);
  accepting = 1;
  press(panel, VK_RETURN, 0, 0, 0);
  AWAIT(changes == 1 && !IsWindowVisible(panel) && focused(fixture), 4000);
  accepting = 0;
  settle(250);
  REQUIRE(changes == 1 && focused(fixture));
  printf("paste_previous=passed changes=%d focus=restored task_gestures=%d task_keydowns=%d\n",
         changes, gestures - start_gestures, keys - start_keys);
}

// Match Invar's read-only checks, including the default on a failed query.
static void report_glass_preferences(void) {
  DWORD value = 1, size = sizeof value;
  int reduced = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                             L"EnableTransparency", RRF_RT_REG_DWORD, NULL, &value, &size) == ERROR_SUCCESS && !value;
  HIGHCONTRASTW hc = {0};
  hc.cbSize = sizeof hc;
  int contrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0) &&
                 (hc.dwFlags & HCF_HIGHCONTRASTON);
  printf("reduce_transparency=%d high_contrast=%d\n", reduced, contrast);
}

static int by_value(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

// Samples 1 to 11 reopen a panel that was shown before, so keepWarm holds its surfaces.
static void report_reopen(int which) {
  double sorted[11];
  memcpy(sorted, reopen_ms[which] + 1, sizeof sorted);
  qsort(sorted, 11, sizeof(double), by_value);
  printf("reopen summary Ctrl+Alt+%s samples=11 warmup_ms=%.3f median_visible_ms=%.3f max_visible_ms=%.3f\n",
         which ? "V" : "Space", reopen_ms[which][0], sorted[5], sorted[10]);
}

static int db_contains_ascii(const char *needle) {
  size_t nlen = strlen(needle);
  HANDLE f = CreateFileW(preferences, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                         OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
  if (f == INVALID_HANDLE_VALUE) return 0;
  LARGE_INTEGER sz = {0};
  int found = 0;
  if (GetFileSizeEx(f, &sz) && sz.QuadPart > 0 && sz.QuadPart <= (16LL << 20)) {
    size_t len = (size_t)sz.QuadPart;
    char *buf = malloc(len);
    if (buf) {
      DWORD got = 0;
      if (ReadFile(f, buf, (DWORD)len, &got, NULL) && got >= nlen) {
        for (DWORD i = 0; i + nlen <= got; ++i) {
          if (!memcmp(buf + i, needle, nlen)) { found = 1; break; }
        }
      }
      free(buf);
    }
  }
  CloseHandle(f);
  return found;
}

static void launch(const wchar_t *path);

static void stop_app(void) {
  if (show_hook) {
    UnhookWinEvent(show_hook);
    show_hook = NULL;
  }
  if (app.hProcess) {
    if (WaitForSingleObject(app.hProcess, 0) == WAIT_TIMEOUT) {
      TerminateProcess(app.hProcess, 0);
      REQUIRE(WaitForSingleObject(app.hProcess, 5000) == WAIT_OBJECT_0);
    }
    CloseHandle(app.hProcess);
  }
  if (app.hThread) CloseHandle(app.hThread);
  memset(&app, 0, sizeof(app));
  panel = NULL;
}

static void chaos_restart_persistence(const wchar_t *exe_path) {
  stage = "chaos burst copy before hard kill";
  const wchar_t *sentinel = L"Kitebar CHAOS_SENTINEL_9042";
  seed(sentinel);
  seed(L"Chaos line 1\r\nChaos line 2");
  seed(L"https://example.com/chaos");
  seed(L"#ff8800");
  seed(L"-----BEGIN OPENSSH PRIVATE KEY-----\nchaos-secret-key-block\n-----END OPENSSH PRIVATE KEY-----\n");
  seed(L"Kitebar final before kill");
  settle(350);

  stage = "verify zero plaintext leakage in kitebar.db";
  REQUIRE(!db_contains_ascii("CHAOS_SENTINEL_9042"));
  REQUIRE(!db_contains_ascii("chaos-secret-key-block"));

  stage = "hard-kill and relaunch Kitebar";
  stop_app();
  settle(200);
  launch(exe_path);
  AWAIT(visible(NULL) && focused(panel) && hotkeys_ready(), 12000);
  dismiss();
  settle(300);

  stage = "search and paste pre-kill clip after relaunch";
  accepting = 0;
  REQUIRE(SetWindowTextW(edit, L""));
  expected_paste = sentinel;
  expected_changes = 2;
  summon('V', -1);
  for (const char *q = "9042"; *q; ++q) press(panel, *q, 0, 0, 1);
  settle(120);
  accepting = 1;
  press(panel, VK_RETURN, 0, 0, 0);
  AWAIT(changes == 2 && !IsWindowVisible(panel) && focused(fixture), 4000);
  accepting = 0;
  settle(200);
  REQUIRE(changes == 2 && focused(fixture));

  stage = "verify private key block was filtered out";
  summon('V', -1);
  for (const char *q = "chaos-secret"; *q; ++q) press(panel, *q, 0, 0, 1);
  settle(100);
  press(panel, VK_RETURN, 0, 0, 0);
  settle(200);
  REQUIRE(IsWindowVisible(panel) && changes == 2);
  // First Escape clears the non-empty search query; second Escape dismisses the panel.
  press(panel, VK_ESCAPE, 0, 0, 0);
  settle(80);
  dismiss();
  puts("chaos_restart_persistence=passed encrypted_on_disk=true private_key_filtered=true");
}

static void exercise(const wchar_t *exe_path) {
  stage = "initial Kitebar panel";
  AWAIT(visible(NULL) && focused(panel) && hotkeys_ready(), 12000);
  check_panel("initial");
  stage = "initial Esc and focus restoration";
  dismiss();
  puts("first show, Escape and external focus passed");
  stage = "launcher hotkey";
  for (int i = 0; i <= 11; ++i) {
    summon(VK_SPACE, i);
    if (!i) check_panel("Ctrl+Alt+Space reopen");
    dismiss();
  }
  stage = "clipboard hotkey, single Esc and focus restoration";
  for (int i = 0; i <= 11; ++i) {
    summon('V', i);
    if (!i) check_panel("Ctrl+Alt+V reopen");
    dismiss();
  }
  puts("Both hotkeys returned focus to the fixture after one Escape on every trial");
  report_reopen(0);
  report_reopen(1);
  paste_previous();
  chaos_restart_persistence(exe_path);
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
  run_deadline = GetTickCount64() + 180000;
  fresh_preferences();
  install_marker();
  WNDCLASSW cls = {0};
  cls.hInstance = GetModuleHandleW(NULL);
  cls.lpfnWndProc = destination;
  cls.lpszClassName = L"KitebarLauncherFixture";
  REQUIRE(RegisterClassW(&cls));
  stage = "fixture foreground";
  fixture = CreateWindowExW(0, cls.lpszClassName, L"Kitebar CI destination", WS_OVERLAPPEDWINDOW,
                            80, 80, 300, 160, NULL, NULL, GetModuleHandleW(NULL), NULL);
  REQUIRE(fixture);
  edit = CreateWindowW(L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                       10, 10, 245, 30, fixture, NULL, cls.hInstance, NULL);
  REQUIRE(edit);
  ShowWindow(fixture, SW_SHOW);
  SetForegroundWindow(fixture);
  SetFocus(edit);
  AWAIT(focused(fixture), 4000);
  stage = "launching unpacked Kitebar";
  report_glass_preferences();
  wchar_t exe_copy[32768];
  REQUIRE(wcslen(argv[1]) < 32768);
  wcscpy(exe_copy, argv[1]);
  launch(exe_copy);
  LocalFree(argv);
  exercise(exe_copy);
  CoUninitialize();
  return 0;
}
