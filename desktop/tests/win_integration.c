// Destructive clipboard fixture. CI must opt into a disposable, hosted runner.
// Never run on a workstation. No pre-existing clipboard data is requested.
#define KB_ICON_DIAGNOSTICS
#include "../native/win.c"

#define CHECK(x) do { if (!(x)) { \
  fprintf(stderr, "Windows fixture line %d failed: %s (last error %lu)\n", __LINE__, #x, GetLastError()); \
  if (handoff || (editor && GetWindowThreadProcessId(coordinator, NULL) == GetCurrentThreadId())) report_handoff(); \
  exit(1); } } while (0)
#define CHECK_HR(call) do { if (FAILED(ICON_HR(call))) exit(1); } while (0)
enum { READY = WM_APP + 1, WRITE_SAMPLE, PASTED, CHANGE_FIELD, ALLOW_PANEL };
static const wchar_t sample[] = L"\x4e2d\x6587\r\nKitebar \xd83c\xdf0f";
static HWND coordinator, editor, field, other, selected;
static DWORD coordinator_pid;
static int pasted, handoff, result = -1;
static wchar_t self_path[32768];

static void report_handoff(void) {
  HWND front = GetForegroundWindow(), focus = NULL;
  if (front && (front == editor || front == coordinator)) {
    GUITHREADINFO info = {0};
    info.cbSize = sizeof(info);
    DWORD tid = GetWindowThreadProcessId(front, NULL);
    if (tid && GetGUIThreadInfo(tid, &info)) focus = info.hwndFocus;
  }
  // The fixture editor has exactly two child controls.
  fprintf(stderr, "handoff=%d foreground=%s focus=%s result=%d pasted=%d\n", handoff,
          !front ? "none" : front == editor ? "editor" : front == coordinator ? "coordinator" : "external",
          !focus ? "unknown" : focus == field ? "field" : focus == front ? "window" :
          IsChild(editor, focus) ? "other" : "unknown", result, pasted);
}

static int env_is(const char *name, const char *value) {
  const char *v = getenv(name);
  return v && !strcmp(v, value);
}
static int same_executable(HWND w) {
  DWORD pid = 0;
  if (!GetWindowThreadProcessId(w, &pid) || pid == GetCurrentProcessId()) return 0;
  HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!p) return 0;
  wchar_t path[32768];
  DWORD n = 32768;
  int match = QueryFullProcessImageNameW(p, 0, path, &n) && !_wcsicmp(path, self_path);
  CloseHandle(p);
  return match;
}
static void copy_sample(HWND w, const wchar_t *text) {
  HGLOBAL data = transferable(text, (wcslen(text) + 1) * sizeof(wchar_t));
  CHECK(data && OpenClipboard(w));
  CHECK(EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data) && CloseClipboard());
}
static LRESULT CALLBACK fixture(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == READY && w == coordinator) {
    CHECK(!editor && same_executable((HWND)wp));
    editor = (HWND)wp;
    field = (HWND)lp;
    CHECK(IsChild(editor, field));
    return 1;
  }
  if (msg == PASTED && w == coordinator && (HWND)wp == editor) { ++pasted; return 1; }
  if (msg == ALLOW_PANEL && w == editor && (HWND)lp == coordinator) {
    DWORD pid = 0;
    return GetWindowThreadProcessId(coordinator, &pid) && pid && pid != (DWORD)-1 &&
           pid == coordinator_pid && same_executable(coordinator) &&
           GetForegroundWindow() == editor && GetFocus() == field &&
           AllowSetForegroundWindow(pid);
  }
  if (msg == WRITE_SAMPLE && w == editor && (HWND)lp == coordinator) {
    copy_sample(w, wp ? sample : L"before monitoring");
    return 1;
  }
  if (msg == WM_SETFOCUS && w == editor && selected) {
    SetFocus(selected);
    return 0;
  }
  if (msg == CHANGE_FIELD && w == editor && (HWND)lp == coordinator) {
    selected = other;
    SetFocus(selected);
    return GetFocus() == other;
  }
  if (msg == WM_COMMAND && w == editor && (HWND)lp == field && HIWORD(wp) == EN_CHANGE) {
    wchar_t received[128];
    GetWindowTextW(field, received, 128);
    CHECK(!wcscmp(received, sample));
    PostMessageW(coordinator, PASTED, (WPARAM)editor, 0);
    return 0;
  }
  if (msg == WM_DESTROY && w == editor) PostQuitMessage(0);
  if (msg == WM_TIMER && w == editor) {
    if (!IsWindow(coordinator)) DestroyWindow(w);
    return 0;
  }
  return DefWindowProcW(w, msg, wp, lp);
}

static void pump(DWORD ms) {
  MsgWaitForMultipleObjects(0, NULL, FALSE, ms, QS_ALLINPUT);
  MSG m;
  while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
    TranslateMessage(&m);
    DispatchMessageW(&m);
  }
}
#define AWAIT(x) do { ULONGLONG end = GetTickCount64() + 5000; \
  while (!(x) && GetTickCount64() < end) pump(20); CHECK(x); } while (0)

static int run_editor(HWND parent, HWND window) {
  CHECK(same_executable(parent));
  CHECK(GetWindowThreadProcessId(parent, &coordinator_pid) && coordinator_pid && coordinator_pid != (DWORD)-1);
  coordinator = parent;
  editor = window;
  field = CreateWindowW(L"EDIT", L"", WS_VISIBLE | WS_CHILD | ES_MULTILINE, 0, 0, 240, 70,
                        editor, NULL, GetModuleHandleW(NULL), NULL);
  other = CreateWindowW(L"EDIT", L"", WS_VISIBLE | WS_CHILD, 0, 78, 240, 22,
                        editor, NULL, GetModuleHandleW(NULL), NULL);
  CHECK(field && other);
  selected = field;
  ShowWindow(editor, SW_SHOW);
  SetForegroundWindow(editor);
  SetFocus(field);
  CHECK(SetTimer(editor, 1, 250, NULL));
  CHECK(PostMessageW(coordinator, READY, (WPARAM)editor, (LPARAM)field));
  MSG msg;
  while (GetMessageW(&msg, NULL, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return 0;
}

static void make_link(const wchar_t *path) {
  IShellLinkW *link = NULL;
  IPersistFile *file = NULL;
  wchar_t args[128], icon_path[32768];
  DWORD n = GetFullPathNameW(L"out\\launcher-test\\Kitebar.exe", 32768, icon_path, NULL);
  CHECK(n && n < 32768);
  DWORD attrs = GetFileAttributesW(icon_path);
  CHECK(attrs != INVALID_FILE_ATTRIBUTES && !(attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)));
  HICON icon = NULL;
  CHECK(ExtractIconExW(icon_path, 0, &icon, NULL, 1) == 1 && icon);
  CHECK(DestroyIcon(icon));
  swprintf(args, 128, L"--editor %llu", (unsigned long long)(uintptr_t)coordinator);
  CHECK_HR(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&link));
  CHECK_HR(IShellLinkW_SetPath(link, self_path));
  CHECK_HR(IShellLinkW_SetArguments(link, args));
  CHECK_HR(IShellLinkW_SetIconLocation(link, icon_path, 0));
  CHECK_HR(IShellLinkW_QueryInterface(link, &IID_IPersistFile, (void **)&file));
  CHECK_HR(IPersistFile_Save(file, path, TRUE));
  IPersistFile_Release(file);
  IShellLinkW_Release(link);
}

static void check_png(IWICImagingFactory *wic, Blob *icon, const char *operation) {
  IWICBitmapFrameDecode *frame = icon ? decode(wic, icon, 0) : NULL;
  if (!frame) {
    fprintf(stderr, "%s returned no valid PNG\n", operation);
    exit(1);
  }
  UINT w, h, visible = 0;
  CHECK_HR(IWICBitmapFrameDecode_GetSize(frame, &w, &h));
  CHECK(w && h && w <= 96 && h <= 96);
  IWICBitmapSource *bgra = NULL;
  CHECK_HR(WICConvertBitmapSource(&GUID_WICPixelFormat32bppBGRA, (IWICBitmapSource *)frame, &bgra));
  DWORD pixels[96 * 96], first = 0;
  CHECK_HR(IWICBitmapSource_CopyPixels(bgra, NULL, 4 * w, 4 * w * h, (BYTE *)pixels));
  int varied = 0;
  for (UINT i = 0; i < w * h; ++i) {
    if (!(pixels[i] >> 24)) continue;
    DWORD rgb = pixels[i] & 0xffffff;
    if (!visible) first = rgb;
    else if (rgb != first) varied = 1;
    ++visible;
  }
  fprintf(stderr, "%s size=%ux%u visible=%u varied=%d\n", operation, w, h, visible, varied);
  CHECK(visible && varied);
  IWICBitmapSource_Release(bgra);
  IWICBitmapFrameDecode_Release(frame);
  kb_free(icon);
}

static int entries(void) {
  Rows *r = kb_clips();
  int count = kb_count(r);
  kb_release(r);
  return count;
}
static void open_panel(void) {
  // There is no user hotkey in this fixture. The foreground editor grants
  // its coordinator permission for each simulated panel opening.
  ++handoff;
  result = -1;
  CHECK(SendMessageW(editor, ALLOW_PANEL, 0, (LPARAM)coordinator));
  ShowWindow(coordinator, SW_SHOWNOACTIVATE);
  if (!SetForegroundWindow(coordinator)) {
    fputs("SetForegroundWindow returned false\n", stderr);
    report_handoff();
  }
  AWAIT(GetForegroundWindow() == coordinator);
}

static int editor_focused(void) {
  Target active = foreground();
  return active.window == editor && active.field == field;
}

// Setup only. The handoffs below must restore focus without assistance.
static void prepare_editor(void) {
  CHECK(same_executable(editor));
  CHECK(IsChild(editor, field) && GetWindowThreadProcessId(field, NULL) == GetWindowThreadProcessId(editor, NULL));
  if (GetForegroundWindow() != editor) SetForegroundWindow(editor);
  AWAIT(editor_focused());
}

static void check_clipboard(void) {
  prepare_editor();
  CHECK(SendMessageW(editor, WRITE_SAMPLE, 0, (LPARAM)coordinator));
  CHECK(kb_monitor(1) && kb_monitor(1));
  CHECK(!entries());
  CHECK(SendMessageW(editor, WRITE_SAMPLE, 1, (LPARAM)coordinator));
  AWAIT(entries() == 1);
  Rows *r = kb_clips();
  char *expected = utf8(sample);
  CHECK(expected && !strcmp(expected, kb_first(r, 0)));
  free(expected);
  const char *source = kb_second(r, 0);
  CHECK(*source && (strlen(source) < 4 || _stricmp(source + strlen(source) - 4, ".exe")));
  int id = kb_id(r, 0);
  kb_release(r);
  prepare_editor();
  kb_capture();
  CHECK(target.window == editor);
  CHECK(target.field == field);
  CHECK(same_executable(target.window));
  open_panel();
  // Hold our own foreground through the write to force the asynchronous
  // branch. A fresh external copy invalidates it permanently, even once
  // focus returns. Retries must never put our old data back.
  result = kb_put(id, 0, 1);
  CHECK(result == 3);
  CHECK(SendMessageW(editor, WRITE_SAMPLE, 0, (LPARAM)coordinator));
  DWORD changed = GetClipboardSequenceNumber();
  CHECK(kb_retry_paste() == 1 && kb_retry_paste() == 1 && GetClipboardSequenceNumber() == changed);
  ShowWindow(coordinator, SW_HIDE);
  AWAIT(foreground().field == field);
  CHECK(!pasted && same_executable(editor));
  kb_capture();
  CHECK(target.field == field);
  open_panel();
  ShowWindow(coordinator, SW_HIDE);
  // No helper focus call or pre-wait: exercise the actual panel transition.
  result = kb_put(id, 0, 1);
  DWORD written = GetClipboardSequenceNumber();
  ULONGLONG end = GetTickCount64() + 500;
  while (result == 3 && GetTickCount64() < end) {
    pump(5);
    result = kb_retry_paste();
    CHECK(GetClipboardSequenceNumber() == written);
  }
  CHECK(result == 2 && kb_retry_paste() == 1);
  AWAIT(pasted == 1);
  CHECK(GetClipboardSequenceNumber() == written);
  kb_capture();
  CHECK(target.field == field && SendMessageW(editor, CHANGE_FIELD, 0, (LPARAM)coordinator));
  CHECK(foreground().field != field && kb_put(id, 0, 1) == 1);
  CHECK(kb_retry_paste() == 1 && kb_copy_text("fixture path", 12));
  CHECK(GetClipboardOwner() == listener && IsClipboardFormatAvailable(own));
  CHECK(kb_monitor(0) && pasted == 1);
  kb_clear();
  CHECK(OpenClipboard(coordinator) && EmptyClipboard() && CloseClipboard());
  puts("external editor received exact Unicode and CRLF; changed field stopped paste");
}

int main(int argc, char **argv) {
  if (!env_is("GITHUB_ACTIONS", "true") || !env_is("RUNNER_KIND", "github-hosted") ||
      !env_is("RUNNER_OS", "Windows") || !env_is("KITEBAR_DISPOSABLE_WINDOWS", "1")) {
    fputs("Requires explicit opt-in on a disposable GitHub-hosted Windows runner\n", stderr);
    return 2;
  }
  HDESK desk = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
  if (!desk) {
    fputs("No interactive Windows desktop for the foreground fixture\n", stderr);
    return 3;
  }
  CloseDesktop(desk);
  CHECK(GetModuleFileNameW(NULL, self_path, 32768));
  CHECK_HR(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED));
  WNDCLASSW cls = {0};
  cls.hInstance = GetModuleHandleW(NULL);
  cls.lpfnWndProc = fixture;
  cls.lpszClassName = L"KitebarDisposableFixture";
  CHECK(RegisterClassW(&cls));
  HWND w = CreateWindowW(cls.lpszClassName, L"Kitebar CI", WS_OVERLAPPEDWINDOW, 64, 64, 300, 180,
                         NULL, NULL, cls.hInstance, NULL);
  CHECK(w);
  if (argc == 3 && !strcmp(argv[1], "--editor"))
    return run_editor((HWND)(uintptr_t)strtoull(argv[2], NULL, 10), w);
  CHECK(argc == 1);
  coordinator = w;
  GUID guid;
  wchar_t temp[MAX_PATH], name[40];
  CHECK_HR(CoCreateGuid(&guid));
  DWORD n = GetTempPathW(MAX_PATH, temp);
  CHECK(n && n < MAX_PATH && temp[n - 1] == L'\\');
  CHECK(StringFromGUID2(&guid, name, 40));
  wchar_t *dir = join(temp, name);
  CHECK(dir && CreateDirectoryW(dir, NULL));
  wchar_t *path = join(dir, L"Kitebar & Fixture.lnk");
  CHECK(path);
  wchar_t full[32768];
  n = GetFullPathNameW(path, 32768, full, NULL);
  CHECK(n && n < 32768 && !wcscmp(path, full));
  make_link(path);
  PIDLIST_ABSOLUTE pidl = NULL;
  CHECK_HR(SHParseDisplayName(path, NULL, &pidl, 0, NULL));
  CHECK(pidl);
  ILFree(pidl);
  Rows *rows = new_rows();
  AppScan scan = {0};
  scan.rows = rows;
  shortcuts(&scan, dir, 0);
  publish(rows);
  char *s = utf8(path);
  CHECK(s && kb_count(rows) == 1 && !strcmp(kb_second(rows, 0), s));
  IWICImagingFactory *wic = factory();
  CHECK(wic);
  check_png(wic, kb_icon(s, (int)strlen(s)), "kb_icon");
  // Exercise the same real shell link even when GetImage succeeded.
  check_png(wic, shortcut_icon(wic, path), "shortcut_icon");
  IWICImagingFactory_Release(wic);
  puts("packaged icon resource, kb_icon and direct shortcut HICON passed");
  CHECK(kb_launch(s, (int)strlen(s)));
  AWAIT(editor != NULL);
  puts("temporary shortcut indexed, icon decoded and fixture process launched");
  check_clipboard();
  CHECK(PostMessageW(editor, WM_CLOSE, 0, 0));
  AWAIT(!IsWindow(editor));
  CHECK(DeleteFileW(path) && RemoveDirectoryW(dir));
  kb_release(rows);
  publish(NULL);
  free(path);
  free(s);
  free(dir);
  DestroyWindow(coordinator);
  CoUninitialize();
  return 0;
}
