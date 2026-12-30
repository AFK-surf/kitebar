#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <compressapi.h>
#include <assert.h>

static int fail_compress;
static double decompress_ms;
static BOOL timed_decompress(DECOMPRESSOR_HANDLE d, void *src, SIZE_T n, void *out, SIZE_T cap, SIZE_T *used) {
  LARGE_INTEGER start, end, freq;
  assert(QueryPerformanceFrequency(&freq) && QueryPerformanceCounter(&start));
  BOOL ok = Decompress(d, src, n, out, cap, used);
  assert(QueryPerformanceCounter(&end));
  decompress_ms = 1000.0 * (end.QuadPart - start.QuadPart) / freq.QuadPart;
  return ok;
}
#define Compress(...) (!fail_compress && Compress(__VA_ARGS__))
#define Decompress timed_decompress
static BOOL fake_open(HWND w);
static void fake_wait(DWORD ms);
static DWORD fake_sequence;
static HWND fake_owner;
static HGLOBAL board[32];
static BOOL empty_board(void);
static BOOL fake_close(void) { return TRUE; }
#define CloseClipboard fake_close
#define EmptyClipboard empty_board
#define GetClipboardData(i) board[i]
#define IsClipboardFormatAvailable(i) (board[i] != NULL)
#define SetClipboardData(i, h) (board[i] = (h))
#define OpenClipboard fake_open
#define Sleep fake_wait
#define GetClipboardSequenceNumber() fake_sequence
#define GetClipboardOwner() fake_owner
#include "../native/win.c"
#undef Compress
#undef Decompress
#undef CloseClipboard
#undef EmptyClipboard
#undef GetClipboardData
#undef IsClipboardFormatAvailable
#undef SetClipboardData
#undef OpenClipboard
#undef Sleep
#undef GetClipboardSequenceNumber
#undef GetClipboardOwner
#include "history.h"

static int opens, available, waited, change;
static BOOL empty_board(void) {
  for (size_t i = 0; i < sizeof(board) / sizeof(board[0]); ++i)
    if (board[i]) board[i] = GlobalFree(board[i]);
  return TRUE;
}
static BOOL fake_open(HWND w) {
  if (w) {
    assert(w == listener);
    fake_owner = w;
    ++fake_sequence;
    return TRUE;
  }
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
  AppScan scan = {0};
  scan.rows = r;
  add_app(&scan, L"Kitebar", L"own.lnk");
  add_app(&scan, L"Uninstall Fixture", L"remove.lnk");
  add_app(&scan, L"Fixture Uninstall", L"remove2.lnk");
  add_app(&scan, L"\x5378\x8f7d Fixture", L"remove3.lnk");
  assert(!kb_count(r));
  add_app(&scan, L"Editor", L"a.lnk");
  add_app(&scan, L"Editor", L"b.lnk");
  add_app(&scan, L"Editor", L"a.lnk");
  add_app(&scan, L"Uninstaller Pro", L"c.lnk");
  assert(kb_count(r) == 3);
  for (int pass = 0; pass < 2; ++pass) {
    for (int i = 0; i < 4096; ++i) {
      wchar_t path[32];
      swprintf(path, 32, L"fixture-%d.lnk", i);
      add_app(&scan, pass ? L"Alias" : L"First", path);
    }
    assert(kb_count(r) == 4099 && !strcmp(kb_first(r, 4098), "First"));
  }
  free_app_scan(&scan);
  kb_release(r);
}

static void write_shortcut(const wchar_t *lnk, const wchar_t *target, const wchar_t *args) {
  IShellLinkW *link = NULL;
  IPersistFile *file = NULL;
  assert(SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                    &IID_IShellLinkW, (void **)&link)) && link);
  assert(SUCCEEDED(IShellLinkW_SetPath(link, target)));
  assert(SUCCEEDED(IShellLinkW_SetArguments(link, args)));
  assert(SUCCEEDED(IShellLinkW_QueryInterface(link, &IID_IPersistFile, (void **)&file)) && file);
  assert(SUCCEEDED(IPersistFile_Save(file, lnk, TRUE)));
  IPersistFile_Release(file);
  IShellLinkW_Release(link);
}

static void test_identical_shortcut_dedup(void) {
  GUID guid;
  wchar_t temp[MAX_PATH], name[40], target[MAX_PATH];
  DWORD n = GetTempPathW(MAX_PATH, temp);
  assert(n && n < MAX_PATH && temp[n - 1] == L'\\');
  assert(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(&guid, name, 40));
  assert(GetModuleFileNameW(NULL, target, MAX_PATH));
  wchar_t *dir = join(temp, name);
  wchar_t *d1 = join(dir, L"user"), *d2 = join(dir, L"common");
  assert(dir && d1 && d2 && CreateDirectoryW(dir, NULL) && CreateDirectoryW(d1, NULL) && CreateDirectoryW(d2, NULL));
  wchar_t *l1 = join(d1, L"Zen.lnk"), *l2 = join(d2, L"Zen.lnk"), *l3 = join(d2, L"Zen Private.lnk");
  assert(l1 && l2 && l3);
  write_shortcut(l1, target, L"");
  write_shortcut(l2, target, L"  ");
  write_shortcut(l3, target, L"--private");
  Rows *r = new_rows();
  AppScan scan = {0};
  scan.rows = r;
  add_app(&scan, L"Zen", l1);
  add_app(&scan, L"zen", l2);
  add_app(&scan, L"Zen", l3);
  assert(kb_count(r) == 2);
  free_app_scan(&scan);
  kb_release(r);
  assert(DeleteFileW(l1) && DeleteFileW(l2) && DeleteFileW(l3));
  assert(RemoveDirectoryW(d1) && RemoveDirectoryW(d2) && RemoveDirectoryW(dir));
  free(l1);
  free(l2);
  free(l3);
  free(d1);
  free(d2);
  free(dir);
  puts("identical shortcut dedup passed");

  // Verify subtree directory watcher bumps app_generation on new shortcut folder/file.
  assert(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(&guid, name, 40));
  wchar_t *wdir = join(temp, name);
  assert(wdir && CreateDirectoryW(wdir, NULL));
  LONG before_gen = InterlockedCompareExchange(&app_generation, 0, 0);
  const wchar_t *watch_dirs[1] = {wdir};
  assert(start_app_watcher(watch_dirs, 1));
  wchar_t *wsub = join(wdir, L"Zan");
  wchar_t *wlnk = join(wsub, L"Zan.lnk");
  assert(wsub && wlnk && CreateDirectoryW(wsub, NULL));
  HANDLE wf = CreateFileW(wlnk, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
  assert(wf != INVALID_HANDLE_VALUE && CloseHandle(wf));
  for (int i = 0; i < 60 && InterlockedCompareExchange(&app_generation, 0, 0) == before_gen; ++i)
    Sleep(50);
  assert(InterlockedCompareExchange(&app_generation, 0, 0) > before_gen);
  kb_stop_app_watcher();
  assert(DeleteFileW(wlnk) && RemoveDirectoryW(wsub) && RemoveDirectoryW(wdir));
  free(wlnk);
  free(wsub);
  free(wdir);
  puts("app directory watcher passed");

  // Verify PNG clip image export writes the full bytes to %TEMP% cleanly.
  {
    Clip *c = new_clip(NULL);
    c->id = 4242;
    const char png_bytes[] = "\x89PNG\r\n\x1a\nfake";
    assert(add_part(c, KB_FMT_PNG, png_bytes, sizeof(png_bytes) - 1));
    wchar_t exported[MAX_PATH] = {0};
    assert(write_clip_image(c, exported, MAX_PATH));
    assert(wcsstr(exported, L"kitebar-clip-4242.png") != NULL);
    HANDLE rf = CreateFileW(exported, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    assert(rf != INVALID_HANDLE_VALUE);
    char buf[32] = {0};
    DWORD got = 0;
    assert(ReadFile(rf, buf, sizeof(buf), &got, NULL) && got == sizeof(png_bytes) - 1 && !memcmp(buf, png_bytes, got));
    CloseHandle(rf);
    assert(DeleteFileW(exported));
    drop(c);
    assert(kb_open_clip_image(-1) == 0);
    puts("clip image export passed");
  }
  {
    assert(is_excluded_exe(L"C:\\Program Files\\1Password\\1Password.exe"));
    assert(is_excluded_exe(L"C:\\Program Files\\KeePassXC\\keepassxc.exe"));
    assert(!is_excluded_exe(L"C:\\Windows\\System32\\notepad.exe"));
    const char *pem = "-----BEGIN RSA PRIVATE KEY-----\nMIIEowIBAAKCAQEA\n-----END RSA PRIVATE KEY-----\r\n";
    assert(is_private_key_block(pem, strlen(pem)));
    const char *pub = "-----BEGIN PUBLIC KEY-----\nMIIBIjANBgkq\n-----END PUBLIC KEY-----";
    assert(!is_private_key_block(pub, strlen(pub)));
    puts("sensitive filtering passed");
  }
}

static Blob *fixture_png(Blob *dib, UINT side) {
  IWICImagingFactory *wic = factory();
  assert(wic);
  IWICBitmapFrameDecode *frame = decode(wic, dib, 1);
  assert(frame);
  Blob *png = encode(wic, (IWICBitmapSource *)frame, side);
  IWICBitmapFrameDecode_Release(frame);
  IWICImagingFactory_Release(wic);
  assert(png && complete_png(png));
  return png;
}

// Capture and restore through the actual format loop, with memory handles
// standing in for every clipboard read and write. Never create a window.
static void restore_fixture(UINT format, const void *bytes, size_t size) {
  empty_board();
  board[format] = transferable(bytes, size);
  assert(board[format]);
  listener = (HWND)(uintptr_t)1;
  fake_owner = NULL;
  change = opens = 0;
  available = 1;
  reset_monitor(1, fake_sequence++);
  observe();
  size_t total = 0;
  for (int i = 0; i < length; ++i) total += history[i]->cost;
  assert(length && used == total && used <= KB_MAX_HISTORY);
  assert(history[0]->thumb && kb_put(history[0]->id, 0, 0) == 1);
  assert(board[own] && board[CF_DIB] && GlobalSize(board[format]) >= size);
  void *restored = GlobalLock(board[format]);
  assert(restored && !memcmp(restored, bytes, size));
  GlobalUnlock(board[format]);
  listener = fake_owner = NULL;
  reset_monitor(0, 0);
}

static void check_cost(Clip *c, int w, int h) {
  Blob *packed = c->parts[KB_FMT_BITMAP];
  assert(c->dib_bytes > kb_size(packed) && packed && c->cost <= KB_MAX_BITMAP_ENTRY);
  size_t before = c->cost - packed->size + c->dib_bytes;
  printf("%dx%d png=%d cost_before=%zu cost_after=%zu saved=%.1f%% decompress_ms=%.3f\n",
         w, h, !!c->parts[KB_FMT_PNG], before, c->cost, 100.0 * (before - c->cost) / before, decompress_ms);
}

static void test_bitmap_limits(BITMAPINFOHEADER *raw, size_t size, Blob *png) {
  fail_compress = 1;
  Clip *c = new_clip(NULL);
  assert(copy_part(c, KB_FMT_TEXT, L"keep", sizeof(L"keep")));
  assert(copy_part(c, KB_FMT_PNG, png->bytes, png->size));
  assert(copy_part(c, KB_FMT_BITMAP, raw, size));
  prepare_image(c);
  assert(c->thumb && c->parts[KB_FMT_TEXT] && c->parts[KB_FMT_PNG] && !c->parts[KB_FMT_BITMAP] && !c->dib_bytes);
  drop(c);

  // A valid uncompressed 3840 x 1200 image fits with almost 7 MiB of HTML.
  raw->biHeight = -1200;
  size = sizeof(*raw) + raw->biWidth * 1200 * 4;
  c = new_clip(NULL);
  assert(copy_part(c, KB_FMT_BITMAP, raw, size));
  prepare_image(c);
  assert(c->thumb && !c->dib_bytes && c->parts[KB_FMT_BITMAP]);
  size_t preview = sizeof(Blob) + c->thumb->size;
  drop(c);
  for (int over = 0; over <= 1; ++over) {
    Clip *mixed = new_clip(NULL);
    assert(copy_part(mixed, KB_FMT_TEXT, L"keep", sizeof(L"keep")));
    size_t fill = KB_MAX_BITMAP_ENTRY - mixed->cost - size - 2 * sizeof(Blob) - preview + over;
    Blob *html = reserve_part(mixed, KB_FMT_HTML, fill);
    assert(html);
    memset(html->bytes, 'A', fill);
    assert(copy_part(mixed, KB_FMT_BITMAP, raw, size));
    assert(!part_room(mixed, KB_FMT_URL));
    prepare_image(mixed);
    insert(mixed);
    assert(length == 1 && history[0] == mixed && !strcmp(mixed->text, "keep"));
    assert(mixed->parts[KB_FMT_TEXT] && mixed->parts[KB_FMT_HTML] == html);
    if (over) assert(!mixed->thumb && !mixed->parts[KB_FMT_BITMAP] && used <= KB_MAX_ENTRY);
    else assert(mixed->thumb && mixed->parts[KB_FMT_BITMAP] && used == KB_MAX_BITMAP_ENTRY);
    kb_clear();
  }
  fail_compress = 0;

  // High entropy pixels exercise real XPRESS with no useful size reduction.
  DWORD *pixels = (DWORD *)(raw + 1);
  uint32_t x = 1234567;
  for (int i = 0; i < raw->biWidth * 1200; ++i) {
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    pixels[i] = x;
  }
  restore_fixture(CF_DIB, raw, size);
  assert(!history[0]->dib_bytes && history[0]->cost <= KB_MAX_BITMAP_ENTRY);
  empty_board();
  kb_clear();
}

static void test_compact_bitmap(BITMAPINFOHEADER *raw, size_t size) {
  Clip *c = new_clip(NULL);
  assert(copy_part(c, KB_FMT_BITMAP, raw, size));
  Blob *png = fixture_png(c->parts[KB_FMT_BITMAP], raw->biWidth);
  drop(c);
  c = new_clip(NULL);
  size_t room = part_room(c, KB_FMT_PNG) - sizeof(Blob);
  assert(!copy_part(c, KB_FMT_PNG, png->bytes, room + 1));
  Blob *part = reserve_part(c, KB_FMT_PNG, room);
  assert(part && c->cost == KB_MAX_ENTRY);
  memcpy(part->bytes, png->bytes, png->size);
  memset(part->bytes + png->size, 0, room - png->size);
  assert(!copy_part(c, KB_FMT_BITMAP, raw, size));
  prepare_image(c);
  assert(c->thumb && c->parts[KB_FMT_PNG] == part && c->dib_bytes == (int)sizeof(*raw) + 3 * 3840 * 2160);
  insert(c);
  assert(length == 1 && used <= KB_MAX_BITMAP_ENTRY);
  listener = (HWND)(uintptr_t)1;
  assert(kb_put(c->id, 0, 0) == 1 && board[formats[KB_FMT_PNG]] && board[CF_DIB]);
  check_cost(c, 3840, 2160);
  void *restored = GlobalLock(board[formats[KB_FMT_PNG]]);
  assert(restored && GlobalSize(board[formats[KB_FMT_PNG]]) >= room && !memcmp(restored, part->bytes, room));
  GlobalUnlock(board[formats[KB_FMT_PNG]]);
  BYTE *compact = GlobalLock(board[CF_DIB]);
  assert(compact && GlobalSize(board[CF_DIB]) >= (size_t)c->dib_bytes);
  assert(!memcmp(compact + sizeof(*raw), "\x33\x22\x11", 3));
  assert(!memcmp(compact + c->dib_bytes - 3, "\xef\xcd\xab", 3));
  GlobalUnlock(board[CF_DIB]);
  listener = fake_owner = NULL;
  empty_board();
  kb_clear();
  test_bitmap_limits(raw, size, png);
  free(png);
}

static void test_large_images(void) {
  formats[KB_FMT_TEXT] = CF_UNICODETEXT;
  formats[KB_FMT_PNG] = 20;
  formats[KB_FMT_BITMAP] = CF_DIB;
  own = 21; exclude = 22; history_flag = 23; cloud_flag = 24;
  Clip *a = new_clip(NULL);
  Blob *text = reserve_part(a, KB_FMT_TEXT, 1 << 20);
  assert(text);
  wmemset((wchar_t *)text->bytes, L'A', text->size / sizeof(wchar_t) - 1);
  ((wchar_t *)text->bytes)[text->size / sizeof(wchar_t) - 1] = 0;
  insert(a);
  int first = a->id;
  for (int i = 0; i < 2; ++i) {
    int w = i ? 3840 : 2560, h = i ? 2160 : 1440;
    size_t size = sizeof(BITMAPINFOHEADER) + 4 * w * h;
    BITMAPINFOHEADER *raw = calloc(1, size);
    assert(raw);
    raw->biSize = sizeof(*raw);
    raw->biWidth = w;
    raw->biHeight = i ? -h : h;
    raw->biPlanes = 1;
    raw->biBitCount = 32;
    DWORD *pixels = (DWORD *)(raw + 1);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x)
        pixels[y * w + x] = x < 320 ? 0xffdfeeff : y % 40 < 2 ? 0xff888888 : 0xffffffff;
    pixels[0] = 0xff112233;
    pixels[w * h - 1] = 0xffabcdef;
    restore_fixture(CF_DIB, raw, size);
    assert(length == i + 2 && history[i + 1]->id == first);
    Clip *saved = history[0];
    assert(!saved->parts[KB_FMT_PNG] && saved->dib_bytes >= (int)size);
    assert(saved->img_w == (uint32_t)w && saved->img_h == (uint32_t)h);
    {
      Blob *env = serialize_captured_clip(saved);
      assert(env && env->size > 36 && (get_u32_le(env->bytes + 8) & 3u) == 3u);
      assert(get_u32_le(env->bytes + env->size - 8) == (uint32_t)w &&
             get_u32_le(env->bytes + env->size - 4) == (uint32_t)h);
      kb_free(env);
      Blob *pay = serialize_payload(saved);
      assert(pay && kb_payload_image_dims(pay->bytes, pay->size) == (((int64_t)w << 32) | (int64_t)h));
      kb_free(pay);
    }
    check_cost(saved, w, h);
    IWICImagingFactory *wic = factory();
    assert(wic);
    IWICBitmapFrameDecode *preview = decode(wic, saved->thumb, 0);
    UINT pw, ph;
    assert(preview && SUCCEEDED(IWICBitmapFrameDecode_GetSize(preview, &pw, &ph)));
    assert(pw == 256 && ph == 144);
    IWICBitmapFrameDecode_Release(preview);
    IWICImagingFactory_Release(wic);
    if (!i) {
      int id = saved->id;
      restore_fixture(CF_DIB, raw, size);
      assert(length == 2 && history[0]->id == id);
    } else {
      listener = (HWND)(uintptr_t)1;
      assert(kb_put(history[1]->id, 0, 0) == 1);
      BITMAPINFOHEADER *previous = GlobalLock(board[CF_DIB]);
      assert(previous && previous->biWidth == 2560 && previous->biHeight == 1440);
      GlobalUnlock(board[CF_DIB]);
      assert(kb_put(first, 1, 0) == 1);
      void *restored = GlobalLock(board[CF_UNICODETEXT]);
      assert(restored && !memcmp(restored, text->bytes, text->size));
      GlobalUnlock(board[CF_UNICODETEXT]);
      DWORD sequence = fake_sequence;
      Clip different = *saved;
      different.dib_bytes = 0;
      assert(!duplicate(saved, &different));
      ++saved->dib_bytes; // decoder must reject a short result before opening
      assert(!kb_put(saved->id, 0, 0) && fake_sequence == sequence && board[CF_UNICODETEXT]);
      saved->dib_bytes = KB_MAX_HISTORY + 1;
      assert(!kb_put(saved->id, 0, 0) && fake_sequence == sequence && board[CF_UNICODETEXT]);
      listener = fake_owner = NULL;
      kb_clear();
      empty_board();
      test_compact_bitmap(raw, size);
    }
    free(raw);
  }
  puts("1440p and 4K DIB restore, 1 MiB text retention, 4K PNG plus compact bitmap passed");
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
  pixels.bits[0] = 0xff112233;
  pixels.bits[3] = 0xffaabbcc;
  Blob *dib = blob(&pixels, sizeof(pixels));
  Blob *png = fixture_png(dib, 256);
  assert(kb_size(png) > 8 && !memcmp(png->bytes, "\x89PNG\r\n\x1a\n", 8));
  restore_fixture(formats[KB_FMT_PNG], png->bytes, png->size);
  BITMAPINFOHEADER *result = GlobalLock(board[CF_DIB]);
  assert(result && result->biSize == sizeof(*result) && result->biWidth == 2 && result->biHeight == -2);
  assert(result->biBitCount == 24 && result->biCompression == BI_RGB && result->biSizeImage == 16);
  const BYTE expected[] = {0,0,0, 0xcc,0xbb,0xaa, 0,0, 0x33,0x22,0x11, 0,0,0, 0,0};
  assert(!memcmp(result + 1, expected, sizeof(expected)));
  GlobalUnlock(board[CF_DIB]);
  empty_board();
  kb_clear();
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
  size_t spare = part_room(c, KB_FMT_BITMAP) - sizeof(Blob);
  unsigned char *padded = calloc(1, spare);
  assert(padded);
  memcpy(padded, dib->bytes, dib->size);
  assert(copy_part(c, KB_FMT_BITMAP, padded, spare));
  free(padded);
  assert(c->cost == KB_MAX_HISTORY);
  prepare_image(c);
  assert(c->thumb && c->parts[KB_FMT_PNG] && kb_size(c->parts[KB_FMT_BITMAP]) == (int)sizeof(pixels));
  insert(c);
  assert(length == 1 && used <= KB_MAX_ENTRY);
  kb_clear();

  c = new_clip(NULL);
  assert(copy_part(c, KB_FMT_PNG, "bad", 3));
  assert(copy_part(c, KB_FMT_BITMAP, dib->bytes, dib->size));
  prepare_image(c);
  assert(c->thumb && !c->parts[KB_FMT_PNG] && c->parts[KB_FMT_BITMAP]);
  drop(c);
  for (int mismatch = 0; mismatch < 2; ++mismatch) {
    c = new_clip(NULL);
    pixels.header.biWidth = mismatch ? 1 : 2;
    assert(copy_part(c, KB_FMT_PNG, png->bytes, png->size));
    assert(copy_part(c, KB_FMT_BITMAP, &pixels, sizeof(pixels) - 1));
    prepare_image(c);
    BITMAPINFOHEADER header;
    assert(c->thumb && c->parts[KB_FMT_BITMAP] && dib_offset(c->parts[KB_FMT_BITMAP], &header));
    assert(header.biWidth == 2 && header.biBitCount == 24);
    drop(c);
  }
  c = new_clip(NULL);
  assert(copy_part(c, KB_FMT_TEXT, words, sizeof(words)));
  assert(copy_part(c, KB_FMT_PNG, png->bytes, png->size - 1));
  assert(!copy_part(c, KB_FMT_BITMAP, dib->bytes, SIZE_MAX));
  assert(copy_part(c, KB_FMT_BITMAP, dib->bytes, dib->size - 1));
  prepare_image(c);
  insert(c);
  assert(length == 1 && history[0] == c && c->parts[KB_FMT_TEXT] && !c->thumb);
  assert(!c->parts[KB_FMT_BITMAP] && !c->parts[KB_FMT_PNG]);
  kb_clear();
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

static HGLOBAL make_wide_hdrop(const wchar_t *const *paths, int n) {
  size_t wchars = 1;
  for (int i = 0; i < n; ++i) wchars += wcslen(paths[i]) + 1;
  HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + wchars * sizeof(wchar_t));
  assert(mem);
  BYTE *dst = GlobalLock(mem);
  assert(dst);
  DROPFILES *df = (DROPFILES *)dst;
  df->pFiles = sizeof(DROPFILES);
  df->fWide = TRUE;
  wchar_t *out = (wchar_t *)(dst + sizeof(DROPFILES));
  for (int i = 0; i < n; ++i) {
    size_t l = wcslen(paths[i]);
    memcpy(out, paths[i], (l + 1) * sizeof(wchar_t));
    out += l + 1;
  }
  *out = 0;
  GlobalUnlock(mem);
  return mem;
}

static HGLOBAL make_ansi_hdrop(const char *const *paths, int n) {
  size_t chars = 1;
  for (int i = 0; i < n; ++i) chars += strlen(paths[i]) + 1;
  HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + chars);
  assert(mem);
  BYTE *dst = GlobalLock(mem);
  assert(dst);
  DROPFILES *df = (DROPFILES *)dst;
  df->pFiles = sizeof(DROPFILES);
  df->fWide = FALSE;
  char *out = (char *)(dst + sizeof(DROPFILES));
  for (int i = 0; i < n; ++i) {
    size_t l = strlen(paths[i]);
    memcpy(out, paths[i], l + 1);
    out += l + 1;
  }
  *out = 0;
  GlobalUnlock(mem);
  return mem;
}

static void test_file_refs(void) {
  formats[KB_FMT_TEXT] = CF_UNICODETEXT;
  formats[KB_FMT_FILES] = CF_HDROP;
  own = 21; exclude = 22; history_flag = 23; cloud_flag = 24;
  assert(file_thumb_eligible(L"C:\\Videos\\clip.MP4"));
  assert(file_thumb_eligible(L"C:\\Photos\\shot.png"));
  assert(!file_thumb_eligible(L"C:\\Docs\\readme.txt"));

  GUID guid;
  wchar_t temp[MAX_PATH], name[40];
  DWORD tn = GetTempPathW(MAX_PATH, temp);
  assert(tn && tn < MAX_PATH && temp[tn - 1] == L'\\');
  assert(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(&guid, name, 40));
  wchar_t *dir = join(temp, name);
  assert(dir && CreateDirectoryW(dir, NULL));
  wchar_t *png_w = join(dir, L"clip_demo.png");
  wchar_t *vid_w = join(dir, L"demo.mp4");
  assert(png_w && vid_w);

  struct { BITMAPINFOHEADER h; DWORD bits[16]; } px = {0};
  px.h.biSize = sizeof(BITMAPINFOHEADER);
  px.h.biWidth = 4;
  px.h.biHeight = -4;
  px.h.biPlanes = 1;
  px.h.biBitCount = 32;
  for (int i = 0; i < 16; ++i) px.bits[i] = 0xff336699u;
  Blob *dib = blob(&px, sizeof(px));
  Blob *png = fixture_png(dib, 64);
  HANDLE f1 = CreateFileW(png_w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  DWORD wrote = 0;
  assert(f1 != INVALID_HANDLE_VALUE && WriteFile(f1, png->bytes, (DWORD)png->size, &wrote, NULL) && wrote == (DWORD)png->size);
  CloseHandle(f1);
  kb_free(png);
  kb_free(dib);

  HANDLE f2 = CreateFileW(vid_w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  const char mp4_stub[] = "ftypmp42";
  assert(f2 != INVALID_HANDLE_VALUE && WriteFile(f2, mp4_stub, sizeof(mp4_stub) - 1, &wrote, NULL));
  CloseHandle(f2);

  char *png_u8 = utf8(png_w);
  char *vid_u8 = utf8(vid_w);
  assert(png_u8 && vid_u8);

  // Single wide CF_HDROP capture + KBPF v2 / KBCP bit 2 + restore (file drop and plain path).
  empty_board();
  kb_clear();
  const wchar_t *one[1] = {png_w};
  board[CF_HDROP] = make_wide_hdrop(one, 1);
  listener = (HWND)(uintptr_t)1;
  fake_owner = NULL;
  change = opens = 0;
  available = 1;
  reset_monitor(1, fake_sequence++);
  observe();
  assert(length == 1 && history[0]->parts[KB_FMT_FILES] && !history[0]->parts[KB_FMT_TEXT]);
  assert(!strcmp(history[0]->text, png_u8));
  if (history[0]->thumb) assert(complete_png(history[0]->thumb));
  Rows *rows = kb_clips();
  assert(kb_count(rows) == 1 && !kb_image(rows, 0));
  kb_release(rows);
  {
    Blob *env = serialize_captured_clip(history[0]);
    assert(env && env->size > 28 && (get_u32_le(env->bytes + 8) & 4u) == 4u);
    kb_free(env);
    Blob *pay = serialize_payload(history[0]);
    assert(pay && pay->size > 44 && !memcmp(pay->bytes, "KBPF", 4) && get_u32_le(pay->bytes + 4) == 2u);
    Clip *rt = deserialize_payload(pay->bytes, pay->size,
                                   history[0]->thumb ? history[0]->thumb->bytes : NULL,
                                   history[0]->thumb ? (size_t)history[0]->thumb->size : 0);
    assert(rt && rt->parts[KB_FMT_FILES] && duplicate(rt, history[0]));
    drop(rt);
    kb_free(pay);
  }
  assert(kb_put(history[0]->id, 0, 0) == 1 && board[own] && board[CF_HDROP] && !board[CF_UNICODETEXT]);
  {
    DROPFILES *df = GlobalLock(board[CF_HDROP]);
    assert(df && df->fWide && df->pFiles == sizeof(DROPFILES));
    const wchar_t *p = (const wchar_t *)((const BYTE *)df + df->pFiles);
    assert(!wcscmp(p, png_w) && p[wcslen(p) + 1] == 0);
    GlobalUnlock(board[CF_HDROP]);
  }
  assert(kb_put(history[0]->id, 1, 0) == 1 && board[own] && board[CF_UNICODETEXT] && !board[CF_HDROP]);
  {
    const wchar_t *txt = GlobalLock(board[CF_UNICODETEXT]);
    assert(txt && !wcscmp(txt, png_w));
    GlobalUnlock(board[CF_UNICODETEXT]);
  }

  // Multi-file ANSI CF_HDROP capture + partial survival + all-deleted fallback.
  empty_board();
  kb_clear();
  const char *two[2] = {vid_u8, png_u8};
  board[CF_HDROP] = make_ansi_hdrop(two, 2);
  fake_owner = NULL;
  change = opens = 0;
  available = 1;
  reset_monitor(1, fake_sequence++);
  observe();
  assert(length == 1 && history[0]->parts[KB_FMT_FILES] && !history[0]->thumb);
  size_t expect_len = strlen(vid_u8) + 1 + strlen(png_u8);
  char *expect_preview = malloc(expect_len + 1);
  assert(expect_preview);
  snprintf(expect_preview, expect_len + 1, "%s\n%s", vid_u8, png_u8);
  assert(!strcmp(history[0]->text, expect_preview));
  free(expect_preview);

  assert(kb_put(history[0]->id, 1, 0) == 1 && board[CF_UNICODETEXT]);
  {
    size_t wl = wcslen(vid_w) + 2 + wcslen(png_w);
    wchar_t *ew = calloc(wl + 1, sizeof(wchar_t));
    assert(ew);
    swprintf(ew, wl + 1, L"%ls\r\n%ls", vid_w, png_w);
    const wchar_t *txt = GlobalLock(board[CF_UNICODETEXT]);
    assert(txt && !wcscmp(txt, ew));
    GlobalUnlock(board[CF_UNICODETEXT]);
    free(ew);
  }
  assert(DeleteFileW(vid_w));
  assert(kb_put(history[0]->id, 0, 0) == 1 && board[CF_HDROP]);
  {
    DROPFILES *df = GlobalLock(board[CF_HDROP]);
    assert(df && df->fWide);
    const wchar_t *p = (const wchar_t *)((const BYTE *)df + df->pFiles);
    assert(!wcscmp(p, png_w) && p[wcslen(p) + 1] == 0);
    GlobalUnlock(board[CF_HDROP]);
  }
  assert(DeleteFileW(png_w));
  assert(kb_put(history[0]->id, 0, 0) == 0);
  assert(kb_put(history[0]->id, 1, 0) == 1 && board[CF_UNICODETEXT]);

  listener = fake_owner = NULL;
  reset_monitor(0, 0);
  empty_board();
  kb_clear();
  assert(RemoveDirectoryW(dir));
  free(png_u8);
  free(vid_u8);
  free(png_w);
  free(vid_w);
  free(dir);
  puts("Win32 CF_HDROP single/multi file capture, KBPF v2 roundtrip, restore and missing-file guard passed");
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
  assert(dir && CreateDirectoryW(dir, NULL));
  wchar_t *path = join(dir, L"Test & Mock.lnk");
  HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
  assert(f != INVALID_HANDLE_VALUE && CloseHandle(f));
  Rows *r = new_rows();
  AppScan scan = {0};
  scan.rows = r;
  shortcuts(&scan, dir, 0);
  assert(kb_count(r) == 1 && !strcmp(kb_first(r, 0), "Test & Mock"));
  free_app_scan(&scan);
  kb_release(r);
  test_identical_shortcut_dedup();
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
  puts("synthetic shortcut passed");
}
static void set_run_value(const wchar_t *subkey, const wchar_t *value) {
  HKEY key = NULL;
  assert(RegCreateKeyExW(HKEY_CURRENT_USER, subkey, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL) == ERROR_SUCCESS);
  assert(RegSetValueExW(key, L"Kitebar", 0, REG_SZ, (const BYTE *)value, (DWORD)((wcslen(value) + 1) * sizeof(wchar_t))) ==
         ERROR_SUCCESS);
  assert(RegSetValueExW(key, L"Other", 0, REG_SZ, (const BYTE *)L"x", 2 * sizeof(wchar_t)) == ERROR_SUCCESS);
  RegCloseKey(key);
}

static int has_value(const wchar_t *subkey, const wchar_t *name) {
  return RegGetValueW(HKEY_CURRENT_USER, subkey, name, RRF_RT_REG_SZ, NULL, NULL, NULL) == ERROR_SUCCESS;
}

static void test_legacy_run_entry(void) {
  wchar_t subkey[128];
  _snwprintf(subkey, sizeof(subkey) / sizeof(subkey[0]), L"Software\\KitebarTest\\Run-%lu",
             (unsigned long)GetCurrentProcessId());
  RegDeleteTreeW(HKEY_CURRENT_USER, subkey);
  assert(take_run_value(subkey) == 0); // no key
  set_run_value(subkey, L"\"C:\\Program Files\\Kitebar\\Kitebar.exe\"");
  assert(take_run_value(subkey) == 1);
  assert(!has_value(subkey, L"Kitebar") && has_value(subkey, L"Other"));
  assert(take_run_value(subkey) == 0); // taken once
  set_run_value(subkey, L"");
  assert(take_run_value(subkey) == 0 && !has_value(subkey, L"Kitebar")); // an empty value is dropped, not migrated
  RegDeleteTreeW(HKEY_CURRENT_USER, subkey);
  RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\KitebarTest");
  puts("isolated registry: legacy Kitebar Run value taken once, others kept");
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
  test_large_images();
  test_parts();
  test_file_refs();
  test_join();
  test_local_files();
  test_legacy_run_entry();
  {
    Blob *ts = kb_format_unix_local(1700000000LL);
    assert(kb_size(ts) >= 29 && memcmp(ts->bytes + 19, " (UTC", 5) == 0);
    kb_free(ts);
    assert(kb_format_unix_local(-1LL) == NULL);
    assert(kb_system_action("unknown-action", 14) == 0);
    assert(kb_system_action("", 0) == 0);
    assert(can_admin_ext(L"C:\\Windows\\System32\\cmd.exe"));
    assert(can_admin_ext(L"C:\\tool\\run.BAT"));
    assert(can_admin_ext(L"C:\\tool\\run.cmd"));
    assert(can_admin_ext(L"C:\\Windows\\System32\\compmgmt.msc"));
    assert(can_admin_ext(L"C:\\Windows\\System32\\ncpa.cpl"));
    assert(!can_admin_ext(L"C:\\doc\\Localization reference.pdf"));
    assert(!can_admin_ext(L"C:\\doc\\help.chm"));
    assert(!can_admin_ext(L"C:\\doc\\site.url"));
    assert(!can_admin_ext(L"C:\\doc\\setup.msi"));
    assert(!can_admin_ext(L""));
    assert(kb_launch_admin("unknown", 7) == 0);
    {
      Rows *probe = new_rows();
      const char *calc = "shell:AppsFolder\\FakeCalc!App";
      assert(add_row(probe, "Calculator", calc, 0, 0));
      publish(probe);
      assert(kb_launch_admin(calc, (int)strlen(calc)) == 3);
      publish(NULL);
      kb_release(probe);
    }
    wchar_t *dl = kb_known_folder_path(0);
    wchar_t *dk = kb_known_folder_path(1);
    assert(dl && *dl);
    assert(dk && *dk);
    free(dl);
    free(dk);
    assert(kb_put_text("", 0, 0) == 0);
    // Stateless handoff queue + KBPF payload encode + one-shot restore ticket roundtrip.
    kb_clear();
    kb_set_handoff(1);
    Clip *hc = new_clip("Notepad");
    const wchar_t wmsg[] = L"handoff-win";
    prefix(hc->text, "handoff-win", KB_MAX_TEXT);
    assert(add_part(hc, KB_FMT_TEXT, wmsg, sizeof(wmsg)));
    insert(hc);
    assert(length == 0);
    Blob *env = kb_take_captured_clip();
    assert(env && env->size > 28 && memcmp(env->bytes, "KBCP", 4) == 0);
    kb_free(env);
    assert(kb_take_captured_clip() == NULL);
    Blob *encoded = kb_encode_text_payload("migrated-win", 12);
    assert(encoded && encoded->size > 16 && memcmp(encoded->bytes, "KBPF", 4) == 0);
    Blob *decoded = kb_decode_text_payload(encoded->bytes, encoded->size);
    assert(decoded && decoded->size == 12 && !memcmp(decoded->bytes, "migrated-win", 12));
    kb_free(decoded);
    assert(kb_resolve_target("unknown", 7) == NULL);
    assert(kb_open_path("C:\\definitely-missing-kitebar-path-99999", 39) == 0);
    int tid = kb_prepare_clip(encoded->bytes, encoded->size, NULL, 0);
    assert(tid > 0);
    kb_discard_ticket(tid);
    assert(kb_put_ticket(tid, 0, 0) == 0);
    kb_free(encoded);
    kb_set_handoff(0);
    kb_clear();
    {
      // CJK space compaction for Windows.Media.Ocr + token staging/OCR smoke test.
      wchar_t compacted[128];
      const wchar_t cjk_in[] = L"\x526a \x8d34 \x677f \x5386 \x53f2";
      assert(compact_cjk_spaces(cjk_in, wcslen(cjk_in), compacted, 128) == 5);
      assert(!wcscmp(compacted, L"\x526a\x8d34\x677f\x5386\x53f2"));
      const wchar_t mixed_in[] = L"hello world \x526a \x8d34 \x677f 123";
      compact_cjk_spaces(mixed_in, wcslen(mixed_in), compacted, 128);
      assert(!wcscmp(compacted, L"hello world \x526a\x8d34\x677f 123"));
      assert(cjk_lang_group(L"zh-Hans-CN") == 1 && cjk_lang_group(L"zh-CN") == 1);
      assert(cjk_lang_group(L"zh-Hant-TW") == 2 && cjk_lang_group(L"zh-HK") == 2);
      assert(cjk_lang_group(L"ja") == 3 && cjk_lang_group(L"ja-JP") == 3);
      assert(cjk_lang_group(L"ko-KR") == 4 && cjk_lang_group(L"en-US") == 0);

      // Render a crisp 480x120 GDI DIB with "KITEBAR 2026" and exercise WinRT OcrEngine path safely.
      BITMAPINFO bmi = {0};
      bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
      bmi.bmiHeader.biWidth = 480;
      bmi.bmiHeader.biHeight = -120;
      bmi.bmiHeader.biPlanes = 1;
      bmi.bmiHeader.biBitCount = 32;
      bmi.bmiHeader.biCompression = BI_RGB;
      void *bits = NULL;
      HDC dc = CreateCompatibleDC(NULL);
      HBITMAP hbmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
      assert(dc && hbmp && bits);
      HGDIOBJ old_bmp = SelectObject(dc, hbmp);
      RECT rc = {0, 0, 480, 120};
      FillRect(dc, &rc, (HBRUSH)GetStockObject(WHITE_BRUSH));
      HFONT font = CreateFontW(-56, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
      HGDIOBJ old_font = font ? SelectObject(dc, font) : NULL;
      SetBkMode(dc, TRANSPARENT);
      SetTextColor(dc, RGB(0, 0, 0));
      DrawTextW(dc, L"KITEBAR 2026", -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      GdiFlush();
      size_t dib_sz = sizeof(BITMAPINFOHEADER) + 480u * 120u * 4u;
      unsigned char *dib_buf = malloc(dib_sz);
      assert(dib_buf);
      memcpy(dib_buf, &bmi.bmiHeader, sizeof(BITMAPINFOHEADER));
      memcpy(dib_buf + sizeof(BITMAPINFOHEADER), bits, 480u * 120u * 4u);
      if (old_font) SelectObject(dc, old_font);
      if (font) DeleteObject(font);
      SelectObject(dc, old_bmp);
      DeleteObject(hbmp);
      DeleteDC(dc);

      Clip *ic = new_clip("Paint");
      assert(add_part(ic, KB_FMT_BITMAP, dib_buf, dib_sz));
      free(dib_buf);
      Blob *pay = serialize_payload(ic);
      drop(ic);
      assert(pay && pay->size > 16);
      int tok = kb_stage_ocr_payload(pay->bytes, pay->size, NULL, 0);
      assert(tok > 0);
      Blob *ocr = kb_ocr_token(tok);
      kb_free(pay);
      assert(kb_ocr_token(tok) == NULL); // consumed once
      if (ocr) {
        fprintf(stderr, "Windows WinRT OCR recognized: %.*s\n", ocr->size, (const char *)ocr->bytes);
        assert(strstr((const char *)ocr->bytes, "2026") != NULL);
        kb_free(ocr);
      } else {
        fprintf(stderr, "Windows WinRT OCR returned empty (step=%d status=%d hr=0x%08lx)\n",
                ocr_diag_step, (int)ocr_diag_status, (unsigned long)ocr_diag_hr);
        assert(ocr_diag_step == 4);
      }
    }
    {
      // Exercise kb_normalize_image (WIC downscale, JPEG cover, PNG favicon + dark_glyph detection).
      IWICImagingFactory *wic = factory();
      assert(wic);
      // 1. 640x320 solid blue image -> JPEG 320x160, dark_glyph=0
      size_t sz1 = 640u * 320u * 4u;
      unsigned char *b1 = malloc(sz1);
      assert(b1);
      for (size_t i = 0; i < sz1; i += 4) { b1[i] = 220; b1[i + 1] = 110; b1[i + 2] = 40; b1[i + 3] = 255; }
      IWICBitmap *bmp1 = NULL;
      assert(SUCCEEDED(IWICImagingFactory_CreateBitmapFromMemory(wic, 640, 320, &GUID_WICPixelFormat32bppBGRA, 640 * 4, (UINT)sz1, b1, &bmp1)));
      Blob *png1 = encode(wic, (IWICBitmapSource *)bmp1, 640);
      IWICBitmap_Release(bmp1);
      free(b1);
      assert(png1);
      Blob *n1 = kb_normalize_image(png1->bytes, png1->size, 320, 1);
      assert(n1 && n1->size > 11);
      assert(get_u32_le(n1->bytes) == 320u && get_u32_le(n1->bytes + 4) == 160u && n1->bytes[8] == 0u);
      assert(n1->bytes[9] == 0xFFu && n1->bytes[10] == 0xD8u);
      kb_free(n1); kb_free(png1);

      // 2. 32x32 transparent black monochrome glyph -> PNG 32x32, dark_glyph=1
      unsigned char b2[32 * 32 * 4] = {0};
      for (int y = 8; y < 24; ++y)
        for (int x = 8; x < 24; ++x) {
          size_t o = (size_t)(y * 32 + x) * 4u;
          b2[o] = 12; b2[o + 1] = 12; b2[o + 2] = 12; b2[o + 3] = 255;
        }
      IWICBitmap *bmp2 = NULL;
      assert(SUCCEEDED(IWICImagingFactory_CreateBitmapFromMemory(wic, 32, 32, &GUID_WICPixelFormat32bppBGRA, 32 * 4, sizeof(b2), b2, &bmp2)));
      Blob *png2 = encode(wic, (IWICBitmapSource *)bmp2, 48);
      IWICBitmap_Release(bmp2);
      assert(png2);
      Blob *n2 = kb_normalize_image(png2->bytes, png2->size, 48, 0);
      assert(n2 && n2->size > 17);
      assert(get_u32_le(n2->bytes) == 32u && get_u32_le(n2->bytes + 4) == 32u && n2->bytes[8] == 1u);
      assert(!memcmp(n2->bytes + 9, "\x89PNG\r\n\x1a\n", 8));
      kb_free(n2); kb_free(png2);

      // 3. 32x32 transparent red icon -> PNG 32x32, dark_glyph=0
      unsigned char b3[32 * 32 * 4] = {0};
      for (int y = 6; y < 26; ++y)
        for (int x = 4; x < 28; ++x) {
          size_t o = (size_t)(y * 32 + x) * 4u;
          b3[o] = 35; b3[o + 1] = 30; b3[o + 2] = 240; b3[o + 3] = 255;
        }
      IWICBitmap *bmp3 = NULL;
      assert(SUCCEEDED(IWICImagingFactory_CreateBitmapFromMemory(wic, 32, 32, &GUID_WICPixelFormat32bppBGRA, 32 * 4, sizeof(b3), b3, &bmp3)));
      Blob *png3 = encode(wic, (IWICBitmapSource *)bmp3, 48);
      IWICBitmap_Release(bmp3);
      assert(png3);
      Blob *n3 = kb_normalize_image(png3->bytes, png3->size, 48, 0);
      assert(n3 && n3->size > 17 && n3->bytes[8] == 0u);
      kb_free(n3); kb_free(png3);
      IWICImagingFactory_Release(wic);

      assert(kb_normalize_image((const unsigned char *)"not-an-image", 12, 48, 0) == NULL);
      assert(kb_normalize_image(NULL, 0, 48, 0) == NULL);
      assert(kb_panel_backdrop_geom(50, 38, 750, 475) == NULL);
    }
    puts("timestamp formatter, known folder paths, put_text guard, handoff ticket, OCR and unknown system action passed");
  }
  CoUninitialize();
  return 0;
}
