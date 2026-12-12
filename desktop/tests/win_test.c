#include "../native/win.c"
#include "history.h"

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

static void test_local_files(void) {
  GUID guid;
  wchar_t temp[MAX_PATH], name[40];
  assert(GetTempPathW(MAX_PATH, temp) && SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(&guid, name, 40));
  wchar_t *dir = join(temp, name);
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
  assert(DeleteFileW(path) && RemoveDirectoryW(dir));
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
  test_parts();
  test_local_files();
  CoUninitialize();
  return 0;
}
