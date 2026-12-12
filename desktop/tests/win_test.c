#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>

static BOOL fake_open(HWND w);
static void fake_wait(DWORD ms);
static DWORD fake_sequence;
static HWND fake_owner;
#define OpenClipboard fake_open
#define Sleep fake_wait
#define GetClipboardSequenceNumber() fake_sequence
#define GetClipboardOwner() fake_owner
#include "../native/win.c"
#undef OpenClipboard
#undef Sleep
#undef GetClipboardSequenceNumber
#undef GetClipboardOwner
#include "history.h"

static int opens, available, waited, change;
static BOOL fake_open(HWND w) {
  assert(!w);
  return ++opens == available;
}
static void fake_wait(DWORD ms) {
  assert(ms && ms <= 32);
  waited += ms;
  if (change == 1) reset_monitor(0, 0);
  if (change == 2) kb_clear();
  if (change == 3) ++fake_sequence;
}
static void test_read_lock(void) {
  subscribed = 1;
  fake_sequence = 42;
  fake_owner = listener = (HWND)(uintptr_t)1;
  assert(owns_write(42) && !owns_write(41) && !owns_write(0));
  fake_owner = NULL;
  assert(!owns_write(42));
  listener = NULL;
  reset_monitor(1, 41);
  available = 3;
  assert(open_for_read(ticket(), 42) && opens == 3 && waited == 6);
  opens = waited = available = 0;
  assert(!open_for_read(ticket(), 42) && opens == 6 && waited == 62 && seen == 41);
  for (change = 1; change <= 3; ++change) {
    opens = waited = 0;
    available = 2;
    reset_monitor(1, 41);
    assert(!open_for_read(ticket(), 42) && opens == 1 && waited == 2);
    if (change == 2) assert(!open_for_read(ticket(), 42) && opens == 1);
    if (change == 3) assert(open_for_read(ticket(), 43));
  }
  subscribed = 0;
  reset_monitor(0, 0);
  puts("worker lock retry, bounded wait, pause, clear and newer copy passed");
}

// Simulated WinEvent order and GUI thread snapshots only, with no hooks,
// real windows, clipboard access or input injection.
static void test_focus_transitions(void) {
  Target t = {(HWND)(uintptr_t)1, (HWND)(uintptr_t)2, 3, 4};
  HWND other = (HWND)(uintptr_t)5;
  original = t;
  attempt = begin_paste(7, 100);
  note_front(t.window, 0);
  enum FocusState parent = control_focus(t, t.window, t.window);
  assert(parent == KB_ARRIVING);
  note_focus(t.window, OBJID_CLIENT, CHILDID_SELF, parent);
  assert(attempt.reached && !field_confirmed);
  assert(paste_step(&attempt, 101, 7, 1, 1, 1, parent) == 3);
  enum FocusState ready = control_focus(t, t.window, t.field);
  note_focus(t.field, OBJID_CLIENT, CHILDID_SELF, ready);
  assert(field_confirmed && ready == KB_READY);
  note_focus(t.window, OBJID_CLIENT, 1, ready);
  note_focus(other, OBJID_CARET, CHILDID_SELF, ready);
  assert(paste_step(&attempt, 120, 7, 1, 1, 1, ready) == 2);
  cancel_paste();

  for (int conflict = 0; conflict < 6; ++conflict) {
    original = t;
    attempt = begin_paste(7, 100);
    note_front(t.window, 0);
    note_focus(t.window, OBJID_WINDOW, CHILDID_SELF, parent);
    assert(attempt.written);
    switch (conflict) {
      case 0: // Real focus changed, even though the event is a subobject.
        note_focus(t.window, OBJID_CLIENT, 2, control_focus(t, t.window, other));
        break;
      case 1: // An edit gained focus and lost it again before dispatch.
        note_focus(other, OBJID_CLIENT, CHILDID_SELF, ready);
        break;
      case 2: // Parent focus ceases to be transitional after confirmation.
        note_focus(t.field, OBJID_CLIENT, CHILDID_SELF, ready);
        assert(control_focus(t, t.window, t.window) == KB_OTHER);
        note_focus(t.window, OBJID_CLIENT, CHILDID_SELF, ready);
        break;
      case 3: note_front(other, 0); break;
      case 4: note_front(other, 1); break;
      case 5: assert(paste_step(&attempt, 275, 7, 1, 1, 1, parent) == 1); break;
    }
    assert(!attempt.written);
    assert(paste_step(&attempt, 276, 7, 1, 1, 1, ready) == 1);
    cancel_paste();
  }
  puts("parent-to-edit handoff, accessibility events, changed control, lost foreground and timeout passed");
}

static void test_labels(void) {
  Clip *c = new_clip(NULL);
  set_source(c, L"C:\\Fixture.EXE", L"Fixture Editor");
  assert(!strcmp(c->source, "Fixture Editor"));
  set_source(c, L"C:\\Fixture.EXE", NULL);
  assert(!strcmp(c->source, "Fixture"));
  drop(c);
  Rows *r = new_rows();
  add_app(r, L"Kitebar", L"own.lnk");
  add_app(r, L"Uninstall Fixture", L"remove.lnk");
  add_app(r, L"Fixture Uninstall", L"remove2.lnk");
  add_app(r, L"\x5378\x8f7d Fixture", L"remove3.lnk");
  assert(!kb_count(r));
  add_app(r, L"Editor", L"a.lnk");
  add_app(r, L"Editor", L"b.lnk");
  add_app(r, L"Editor", L"a.lnk");
  add_app(r, L"Uninstaller Pro", L"c.lnk");
  assert(kb_count(r) == 3);
  kb_release(r);
}

// No listener, real clipboard, foreground changes or keyboard input here.
static void test_parts(void) {
  Clip *c = new_clip("Fixture");
  wchar_t words[] = L"\x4e2d\x6587 \xd83c\xdf0f\0padding";
  assert(!copy_part(c, KB_FMT_TEXT, words, sizeof(wchar_t)));
  assert(copy_part(c, KB_FMT_TEXT, words, sizeof(words)));
  assert(c->parts[KB_FMT_TEXT]->size == (int)((wcslen(words) + 1) * sizeof(wchar_t)));
  assert(!strcmp(c->text, "\xe4\xb8\xad\xe6\x96\x87 \xf0\x9f\x8c\x8f"));
  assert(copy_part(c, KB_FMT_HTML, "<b>A</b>", 9));
  drop(c);
  c = new_clip("Fixture");
  const wchar_t url[] = L"https://example.com/path";
  assert(copy_part(c, KB_FMT_URL, url, sizeof(url)));
  assert(c->parts[KB_FMT_TEXT] && c->parts[KB_FMT_URL] && !strcmp(c->text, "https://example.com/path"));
  drop(c);
  struct { BITMAPINFOHEADER header; DWORD bits[4]; } pixels = {0};
  pixels.header.biSize = sizeof(BITMAPINFOHEADER);
  pixels.header.biWidth = 2;
  pixels.header.biHeight = 2;
  pixels.header.biBitCount = 32;
  pixels.header.biPlanes = 1;
  Blob *dib = blob(&pixels, sizeof(pixels));
  Blob *png = thumbnail(dib, 1);
  assert(kb_size(png) > 8 && !memcmp(png->bytes, "\x89PNG\r\n\x1a\n", 8));
  Blob *roundtrip = thumbnail(png, 0);
  assert(roundtrip);
  kb_free(roundtrip);
  c = new_clip(NULL);
  assert(copy_part(c, KB_FMT_PNG, png->bytes, png->size));
  assert(copy_part(c, KB_FMT_BITMAP, dib->bytes, dib->size));
  prepare_image(c);
  assert(c->thumb && c->parts[KB_FMT_PNG] && c->parts[KB_FMT_BITMAP]);
  assert(!memcmp(c->parts[KB_FMT_BITMAP]->bytes, dib->bytes, dib->size));
  drop(c);

  // Fill the last bytes with the compatibility format. The preview must
  // displace that format, never the entire PNG entry.
  c = new_clip(NULL);
  assert(copy_part(c, KB_FMT_PNG, png->bytes, png->size));
  size_t spare = KB_MAX_ENTRY - c->cost - sizeof(Blob);
  unsigned char *padded = calloc(1, spare);
  assert(padded);
  memcpy(padded, dib->bytes, dib->size);
  assert(copy_part(c, KB_FMT_BITMAP, padded, spare));
  free(padded);
  assert(c->cost == KB_MAX_ENTRY);
  prepare_image(c);
  assert(c->thumb && c->parts[KB_FMT_PNG] && !c->parts[KB_FMT_BITMAP]);
  insert(c);
  assert(length == 1 && used <= KB_MAX_ENTRY);
  kb_clear();

  c = new_clip(NULL);
  assert(copy_part(c, KB_FMT_PNG, "bad", 3));
  assert(copy_part(c, KB_FMT_BITMAP, dib->bytes, dib->size));
  prepare_image(c);
  assert(c->thumb && !c->parts[KB_FMT_PNG] && c->parts[KB_FMT_BITMAP]);
  drop(c);
  kb_free(png);
  kb_free(dib);
  pixels.header.biHeight = INT32_MAX;
  dib = blob(&pixels, sizeof(pixels));
  assert(!dib_stream(dib));
  kb_free(dib);

  Target window = {(HWND)(uintptr_t)1, (HWND)(uintptr_t)2, 3, 4};
  Target other = window;
  assert(same_target(window, other));
  other.pid++;
  assert(!same_target(window, other));
  other = window;
  other.field = NULL;
  assert(!same_target(window, other));
  other = window;
  other.window = NULL;
  assert(!same_target(window, other));
  puts("Win32 native Unicode, rich text, WIC clipboard images and focus identity passed");
}

static void test_join(void) {
  static const struct { const wchar_t *base, *file, *expected; } cases[] = {
    {L"C:\\Temp\\", L"Fixture", L"C:\\Temp\\Fixture"},
    {L"C:\\Apps", L"Test.lnk", L"C:\\Apps\\Test.lnk"},
    {L"C:\\", L"Test.lnk", L"C:\\Test.lnk"},
    {L"C:\\Apps\\\\", L"*", L"C:\\Apps\\*"},
    {L"C:\\Apps/", L"*", L"C:\\Apps\\*"},
    {L"\\\\server\\share\\", L"Test.lnk", L"\\\\server\\share\\Test.lnk"},
    {L"shell:AppsFolder", L"Fixture!App", L"shell:AppsFolder\\Fixture!App"}
  };
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
    wchar_t *path = join(cases[i].base, cases[i].file);
    assert(path && !wcscmp(path, cases[i].expected));
    free(path);
  }
  wchar_t *file = calloc(32765, sizeof(wchar_t));
  assert(file);
  wmemset(file, L'x', 32764);
  assert(!join(L"C:\\", file));
  file[32763] = 0;
  wchar_t *path = join(L"C:\\", file);
  assert(path && wcslen(path) == 32766 && !wcscmp(path + 3, file));
  free(path);
  free(file);
  puts("join: temp, directory, root, trailing separators, UNC, AppsFolder and NUL limit passed");
}

static void test_local_files(void) {
  GUID guid;
  wchar_t temp[MAX_PATH], name[40];
  DWORD n = GetTempPathW(MAX_PATH, temp);
  assert(n && n < MAX_PATH && temp[n - 1] == L'\\');
  assert(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(&guid, name, 40));
  wchar_t *dir = join(temp, name);
  assert(dir && !wcsncmp(dir, temp, n) && !wcscmp(dir + n, name));
  assert(dir && write_settings(dir, "{}", 2));
  assert(write_settings(dir, "{\"ok\":1}", 8));
  assert(!write_settings(dir, "", KB_MAX_SETTINGS + 1));
  Blob *b = read_settings(dir);
  assert(kb_size(b) == 8 && !memcmp(b->bytes, "{\"ok\":1}", 8));
  kb_free(b);
  wchar_t *path = join(dir, L"settings.json");
  assert(DeleteFileW(path));
  free(path);
  path = join(dir, L"Test & Mock.lnk");
  HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
  assert(f != INVALID_HANDLE_VALUE && CloseHandle(f));
  Rows *r = new_rows();
  shortcuts(r, dir, 0);
  assert(kb_count(r) == 1 && !strcmp(kb_first(r, 0), "Test & Mock"));
  kb_release(r);
  char *unlisted = utf8(path);
  assert(unlisted && !kb_icon(unlisted, (int)strlen(unlisted)));
  free(unlisted);
  IWICImagingFactory *wic = factory();
  assert(wic && !shortcut_icon(wic, path)); // empty shortcut
  assert(!shortcut_icon(wic, L"shell:AppsFolder\\Fixture!App"));
  assert(!shortcut_icon(wic, L"relative.lnk"));
  assert(DeleteFileW(path) && CreateDirectoryW(path, NULL));
  assert(!shortcut_icon(wic, path)); // directory named *.lnk
  IWICImagingFactory_Release(wic);
  assert(RemoveDirectoryW(path) && RemoveDirectoryW(dir));
  free(path);
  free(dir);
  puts("temporary settings and synthetic shortcut passed");
}
int main(void) {
  assert(SUCCEEDED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED)));
  test_history();
  assert(kb_retry_paste() == 1);
  assert(!kb_copy_text("", 0));
  attempt = begin_paste(17, GetTickCount64());
  assert(!kb_put(-1, 0, 1) && !attempt.written && kb_retry_paste() == 1);
  test_read_lock();
  test_focus_transitions();
  test_labels();
  test_parts();
  test_join();
  test_local_files();
  CoUninitialize();
  return 0;
}
