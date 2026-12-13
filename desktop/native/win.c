#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <compressapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlguid.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <oleacc.h>
// Instantiate the SDK property keys here so no additional import library
// is needed for PKEY_FileDescription.
#include <initguid.h>
#include <propkey.h>
#include <powrprof.h>
#include <stdio.h>
#include <time.h>
#include <wchar.h>
#include "desktop.h"

static wchar_t *wide(const char *s, int n) {
  if (!s || n <= 0) return NULL;
  int m = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, n, NULL, 0);
  if (!m) return NULL;
  wchar_t *out = calloc((size_t)m + 1, sizeof(wchar_t));
  if (out) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, n, out, m);
  return out;
}
static char *utf8(const wchar_t *s) {
  if (!s) return NULL;
  int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, -1, NULL, 0, NULL, NULL);
  if (!n) return NULL;
  char *out = malloc(n);
  if (out) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, -1, out, n, NULL, NULL);
  return out;
}
// Ignore only explicit uninstall actions. A display name is not an ID:
// two different shortcuts (including different arguments) can share it.
static int skip_title(const wchar_t *title) {
  size_t n = wcslen(title);
  return !_wcsicmp(title, L"Kitebar") || !_wcsicmp(title, L"Kitebar.exe") ||
         !_wcsicmp(title, L"Uninstall") || !_wcsnicmp(title, L"Uninstall ", 10) ||
         (n > 10 && !_wcsicmp(title + n - 10, L" Uninstall")) ||
         !wcsncmp(title, L"\x5378\x8f7d", 2);
}
static void add_app(Rows *r, const wchar_t *title, const wchar_t *path) {
  if (!title || !*title || !path || !*path || skip_title(title)) return;
  char *name = utf8(title), *target = utf8(path);
  if (name && target) {
    for (int i = 0; i < kb_count(r); ++i) {
      if (!strcmp(kb_second(r, i), target)) goto done;
    }
    add_row(r, name, target, 0, 0);
  }
done:
  free(name);
  free(target);
}

static wchar_t *join(const wchar_t *base, const wchar_t *file) {
  size_t n = wcslen(base), m = wcslen(file);
  // GetTempPathW includes a separator. Trim only at the join boundary.
  while (n && (base[n - 1] == L'\\' || base[n - 1] == L'/')) --n;
  if (n + m + 2 > 32767) return NULL;
  wchar_t *path = malloc((n + m + 2) * sizeof(wchar_t));
  if (!path) return NULL;
  memcpy(path, base, n * sizeof(wchar_t));
  path[n] = L'\\';
  memcpy(path + n + 1, file, (m + 1) * sizeof(wchar_t));
  return path;
}

static void shortcuts(Rows *r, const wchar_t *dir, int depth) {
  if (depth > 12 || kb_count(r) >= KB_MAX_APPS) return;
  WIN32_FIND_DATAW fd;
  wchar_t *mask = join(dir, L"*");
  if (!mask) return;
  HANDLE search = FindFirstFileW(mask, &fd);
  free(mask);
  if (search == INVALID_HANDLE_VALUE) return;
  do {
    if (fd.cFileName[0] == L'.' || (fd.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_HIDDEN)))
      continue;
    wchar_t *path = join(dir, fd.cFileName);
    if (!path) continue;
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      shortcuts(r, path, depth + 1);
    } else if (!_wcsicmp(PathFindExtensionW(path), L".lnk")) {
      SHFILEINFOW info = {0};
      wchar_t *name = SHGetFileInfoW(path, 0, &info, sizeof(info), SHGFI_DISPLAYNAME) ?
                      info.szDisplayName : fd.cFileName;
      wchar_t *ext = PathFindExtensionW(name);
      if (!_wcsicmp(ext, L".lnk")) *ext = 0;
      add_app(r, name, path);
    }
    free(path);
  } while (kb_count(r) < KB_MAX_APPS && FindNextFileW(search, &fd));
  FindClose(search);
}

// The AppsFolder namespace also contains classic Start menu items. Only
// packaged IDs ("package-family!app-id") complement the two shortcut trees.
static void store_apps(Rows *r) {
  IShellItem *root = NULL;
  HRESULT hr = SHGetKnownFolderItem(&FOLDERID_AppsFolder, KF_FLAG_DEFAULT, NULL,
                                    &IID_IShellItem, (void **)&root);
  if (FAILED(hr) || !root) return;
  IEnumShellItems *list = NULL;
  hr = IShellItem_BindToHandler(root, NULL, &BHID_EnumItems, &IID_IEnumShellItems, (void **)&list);
  if (SUCCEEDED(hr) && list) {
    IShellItem *item = NULL;
    while (kb_count(r) < KB_MAX_APPS && IEnumShellItems_Next(list, 1, &item, NULL) == S_OK) {
      PWSTR id = NULL, name = NULL;
      if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_PARENTRELATIVEPARSING, &id)) &&
          wcschr(id, L'!') && !wcspbrk(id, L"\\/:") &&
          SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_NORMALDISPLAY, &name))) {
        wchar_t *path = join(L"shell:AppsFolder", id);
        add_app(r, name, path);
        free(path);
      }
      CoTaskMemFree(id);
      CoTaskMemFree(name);
      IShellItem_Release(item);
    }
    IEnumShellItems_Release(list);
  }
  IShellItem_Release(root);
}

Rows *kb_apps(void) {
  HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
  Rows *rows = new_rows();
  const KNOWNFOLDERID *roots[] = {&FOLDERID_Programs, &FOLDERID_CommonPrograms};
  for (int i = 0; i < 2; ++i) {
    PWSTR dir = NULL;
    if (SUCCEEDED(SHGetKnownFolderPath(roots[i], 0, NULL, &dir))) shortcuts(rows, dir, 0);
    CoTaskMemFree(dir);
  }
  store_apps(rows);
  if (SUCCEEDED(hr)) CoUninitialize();
  return publish(rows);
}

int kb_launch(const char *s, int n) {
  if (!known(s, n)) return 0;
  wchar_t *path = wide(s, n);
  if (!path) return 0;
  HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
  PIDLIST_ABSOLUTE pidl = NULL;
  int ok = 0;
  if (SUCCEEDED(SHParseDisplayName(path, NULL, &pidl, 0, NULL))) {
    SHELLEXECUTEINFOW op = {0};
    op.cbSize = sizeof(op);
    op.fMask = SEE_MASK_IDLIST | SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
    op.lpIDList = (void *)pidl;
    op.nShow = SW_SHOWNORMAL;
    ok = ShellExecuteExW(&op);
    ILFree(pidl);
  }
  if (SUCCEEDED(hr)) CoUninitialize();
  free(path);
  return ok;
}

#ifdef KB_ICON_DIAGNOSTICS
static HRESULT icon_status(const char *operation, HRESULT hr) {
  if (FAILED(hr)) fprintf(stderr, "icon %s HRESULT=0x%08lx\n", operation, (unsigned long)hr);
  return hr;
}
#define ICON_HR(call) icon_status(#call, (call))
#else
#define ICON_HR(call) (call)
#endif

static IWICImagingFactory *factory(void) {
  IWICImagingFactory *wic = NULL;
  ICON_HR(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                           &IID_IWICImagingFactory, (void **)&wic));
  return wic;
}

#define WIC_FAILED(call) FAILED(ICON_HR(call))
// Scale on the worker before PNG encoding. The output stream is in memory.
static Blob *encode(IWICImagingFactory *wic, IWICBitmapSource *source, UINT limit) {
  IWICBitmapScaler *scaled = NULL;
  IWICBitmapEncoder *encoder = NULL;
  IWICBitmapFrameEncode *frame = NULL;
  IStream *stream = NULL;
  Blob *out = NULL;
  UINT w, h;
  if (WIC_FAILED(IWICBitmapSource_GetSize(source, &w, &h)) || !w || !h || w > KB_MAX_PIXELS / h)
    return NULL;
  UINT side = w > h ? w : h;
  if (side > limit) {
    w = (UINT)(((uint64_t)w * limit + side - 1) / side);
    h = (UINT)(((uint64_t)h * limit + side - 1) / side);
    if (WIC_FAILED(IWICImagingFactory_CreateBitmapScaler(wic, &scaled)) ||
        WIC_FAILED(IWICBitmapScaler_Initialize(scaled, source, w, h, WICBitmapInterpolationModeFant))) goto done;
    source = (IWICBitmapSource *)scaled;
  }
  if (WIC_FAILED(CreateStreamOnHGlobal(NULL, TRUE, &stream)) ||
      WIC_FAILED(IWICImagingFactory_CreateEncoder(wic, &GUID_ContainerFormatPng, NULL, &encoder)) ||
      WIC_FAILED(IWICBitmapEncoder_Initialize(encoder, stream, WICBitmapEncoderNoCache)) ||
      WIC_FAILED(IWICBitmapEncoder_CreateNewFrame(encoder, &frame, NULL)) ||
      WIC_FAILED(IWICBitmapFrameEncode_Initialize(frame, NULL)) ||
      WIC_FAILED(IWICBitmapFrameEncode_SetSize(frame, w, h)) ||
      WIC_FAILED(IWICBitmapFrameEncode_WriteSource(frame, source, NULL)) ||
      WIC_FAILED(IWICBitmapFrameEncode_Commit(frame)) || WIC_FAILED(IWICBitmapEncoder_Commit(encoder))) goto done;
  HGLOBAL mem;
  STATSTG info;
  if (SUCCEEDED(IStream_Stat(stream, &info, STATFLAG_NONAME)) && info.cbSize.QuadPart <= KB_MAX_PREVIEW &&
      SUCCEEDED(GetHGlobalFromStream(stream, &mem))) {
    void *bytes = GlobalLock(mem);
    out = blob(bytes, info.cbSize.LowPart);
    if (bytes) GlobalUnlock(mem);
  }
done:
  if (frame) IWICBitmapFrameEncode_Release(frame);
  if (encoder) IWICBitmapEncoder_Release(encoder);
  if (stream) IStream_Release(stream);
  if (scaled) IWICBitmapScaler_Release(scaled);
  return out;
}

#undef WIC_FAILED

// Only the indexed local shortcut itself goes to the shell. Never resolve
// its target or ask the shell to fabricate an icon from file attributes.
static Blob *shortcut_icon(IWICImagingFactory *wic, const wchar_t *path) {
  if (!wic || PathGetDriveNumberW(path) < 0 || path[2] != L'\\' ||
      _wcsicmp(PathFindExtensionW(path), L".lnk") || PathIsNetworkPathW(path)) return NULL;
  WIN32_FILE_ATTRIBUTE_DATA attrs;
  if (!GetFileAttributesExW(path, GetFileExInfoStandard, &attrs) ||
      (attrs.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
      (!attrs.nFileSizeLow && !attrs.nFileSizeHigh)) return NULL;
  SHFILEINFOW info = {0};
  IWICBitmap *source = NULL;
  Blob *result = NULL;
  if (SHGetFileInfoW(path, 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON) && info.hIcon &&
      SUCCEEDED(ICON_HR(IWICImagingFactory_CreateBitmapFromHICON(wic, info.hIcon, &source))) && source)
    result = encode(wic, (IWICBitmapSource *)source, 96);
  if (source) IWICBitmap_Release(source);
#ifdef KB_ICON_DIAGNOSTICS
  fprintf(stderr, "shortcut HICON=%d png=%d\n", !!info.hIcon, kb_size(result));
#endif
  if (info.hIcon) DestroyIcon(info.hIcon);
  return result;
}

Blob *kb_icon(const char *s, int n) {
  if (!known(s, n)) return NULL;
  wchar_t *path = wide(s, n);
  if (!path) return NULL;
  HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
  IShellItemImageFactory *item = NULL;
  IWICImagingFactory *wic = factory();
  IWICBitmap *source = NULL;
  HBITMAP bitmap = NULL;
  Blob *result = NULL;
  SIZE size = {96, 96};
  if (wic && SUCCEEDED(ICON_HR(SHCreateItemFromParsingName(path, NULL, &IID_IShellItemImageFactory,
                                                          (void **)&item))) && item &&
      SUCCEEDED(ICON_HR(IShellItemImageFactory_GetImage(item, size, SIIGBF_ICONONLY, &bitmap))) && bitmap &&
      SUCCEEDED(ICON_HR(IWICImagingFactory_CreateBitmapFromHBITMAP(wic, bitmap, NULL, WICBitmapUseAlpha,
                                                                  &source))) && source)
    result = encode(wic, (IWICBitmapSource *)source, 96);
  if (source) IWICBitmap_Release(source);
  if (bitmap) DeleteObject(bitmap);
  if (item) IShellItemImageFactory_Release(item);
#ifdef KB_ICON_DIAGNOSTICS
  fprintf(stderr, "kb_icon primary_png=%d fallback=%d\n", kb_size(result), wic && !result);
#endif
  if (wic && !result) result = shortcut_icon(wic, path);
  if (wic) IWICImagingFactory_Release(wic);
  if (SUCCEEDED(hr)) CoUninitialize();
  free(path);
  return result;
}

static wchar_t *settings_dir(void) {
  PWSTR base = NULL;
  HRESULT hr = SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &base);
  wchar_t *dir = SUCCEEDED(hr) ? join(base, L"Kitebar") : NULL;
  CoTaskMemFree(base);
  return dir;
}
static int private_dir(const wchar_t *dir) {
  DWORD a = GetFileAttributesW(dir);
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT);
}
static Blob *read_settings(const wchar_t *dir) {
  if (!dir || !private_dir(dir)) return NULL;
  wchar_t *path = join(dir, L"settings.json");
  if (!path) return NULL;
  HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                         FILE_FLAG_OPEN_REPARSE_POINT, NULL);
  free(path);
  if (f == INVALID_HANDLE_VALUE) return NULL;
  Blob *b = NULL;
  LARGE_INTEGER size;
  if (GetFileType(f) == FILE_TYPE_DISK && GetFileSizeEx(f, &size) &&
      size.QuadPart > 0 && size.QuadPart <= KB_MAX_SETTINGS) {
    DWORD n = size.LowPart, got = 0;
    char *bytes = malloc(n);
    if (bytes && ReadFile(f, bytes, n, &got, NULL) && got == n &&
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, n, NULL, 0)) b = blob(bytes, n);
    free(bytes);
  }
  CloseHandle(f);
  return b;
}
static int write_settings(const wchar_t *dir, const char *s, int n) {
  if (!dir || n <= 0 || n > KB_MAX_SETTINGS ||
      !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, n, NULL, 0)) return 0;
  if (!CreateDirectoryW(dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return 0;
  if (!private_dir(dir)) return 0;
  GUID guid;
  wchar_t name[40];
  if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(&guid, name, 40)) return 0;
  wchar_t *path = join(dir, L"settings.json"), *tmp = join(dir, name);
  int ok = 0;
  if (tmp && path) {
    HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE) {
      DWORD done = 0;
      ok = WriteFile(f, s, n, &done, NULL) && done == (DWORD)n && FlushFileBuffers(f);
      if (!CloseHandle(f)) ok = 0;
      if (ok) ok = MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
      if (!ok) DeleteFileW(tmp);
    }
  }
  free(path);
  free(tmp);
  return ok;
}
Blob *kb_load(void) {
  wchar_t *dir = settings_dir();
  Blob *b = read_settings(dir);
  free(dir);
  return b;
}
int kb_save(const char *s, int n) {
  wchar_t *dir = settings_dir();
  int ok = write_settings(dir, s, n);
  free(dir);
  return ok;
}

// WIC expects a BMP file header for a packed CF_DIB. Keep the original
// clipboard bytes unchanged, constructing the header only for the preview.
static DWORD dib_offset(Blob *dib, BITMAPINFOHEADER *header) {
  if (dib->size < (int)sizeof(BITMAPINFOHEADER)) return 0;
  BITMAPINFOHEADER info;
  memcpy(&info, dib->bytes, sizeof(info));
  WORD bits = info.biBitCount;
  if ((info.biSize != sizeof(info) && info.biSize != sizeof(BITMAPV4HEADER) &&
       info.biSize != sizeof(BITMAPV5HEADER)) || info.biSize > (DWORD)dib->size || info.biPlanes != 1 ||
      (bits != 1 && bits != 4 && bits != 8 && bits != 16 && bits != 24 && bits != 32) ||
      (info.biCompression == BI_BITFIELDS && bits != 16 && bits != 32) ||
      info.biWidth <= 0 || info.biHeight == 0 ||
      (int64_t)info.biWidth * llabs((int64_t)info.biHeight) > KB_MAX_PIXELS ||
      (info.biCompression != BI_RGB && info.biCompression != BI_BITFIELDS)) return 0;
  DWORD colors = info.biClrUsed;
  if (!colors && info.biBitCount <= 8) colors = 1u << info.biBitCount;
  if (colors > 65536 || (bits <= 8 && colors > (1u << bits))) return 0;
  DWORD offset = info.biSize + colors * sizeof(RGBQUAD);
  if (info.biSize == sizeof(info) && info.biCompression == BI_BITFIELDS) offset += 12;
  if (offset >= (DWORD)dib->size) return 0;
  uint64_t stride = (((uint64_t)info.biWidth * info.biBitCount + 31) / 32) * 4;
  uint64_t required = stride * llabs((int64_t)info.biHeight);
  if (required > (DWORD)dib->size - offset || (info.biSizeImage &&
      (info.biSizeImage < required || info.biSizeImage > (DWORD)dib->size - offset))) return 0;
  if (header) *header = info;
  return offset;
}
static IStream *dib_stream(Blob *dib) {
  DWORD offset = dib_offset(dib, NULL);
  if (!offset) return NULL;
  BITMAPFILEHEADER header = {0};
  header.bfType = 0x4d42;
  header.bfSize = sizeof(header) + dib->size;
  header.bfOffBits = sizeof(header) + offset;
  IStream *stream = SHCreateMemStream(NULL, 0);
  LARGE_INTEGER zero = {0};
  if (stream && (FAILED(stream->lpVtbl->Write(stream, &header, (ULONG)sizeof(header), NULL)) ||
                 FAILED(stream->lpVtbl->Write(stream, dib->bytes, (ULONG)dib->size, NULL)) ||
                 FAILED(IStream_Seek(stream, zero, STREAM_SEEK_SET, NULL)))) {
    IStream_Release(stream);
    return NULL;
  }
  return stream;
}
// WIC may decode the pixels even when the last PNG chunk was cut off.
// Allow HGLOBAL padding after IEND, never a partial chunk.
static int complete_png(Blob *png) {
  if (png->size < 8 || memcmp(png->bytes, "\x89PNG\r\n\x1a\n", 8)) return 0;
  size_t left = png->size - 8;
  const BYTE *p = png->bytes + 8;
  while (left >= 12) {
    DWORD n = ((DWORD)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
    if (n > left - 12) return 0;
    if (!memcmp(p + 4, "IEND", 4)) return !n && !memcmp(p + 8, "\xae\x42\x60\x82", 4);
    p += 12 + n;
    left -= 12 + n;
  }
  return 0;
}
static IWICBitmapFrameDecode *decode(IWICImagingFactory *wic, Blob *image, int dib) {
  IStream *stream = NULL;
  if (dib) stream = dib_stream(image);
  else if (complete_png(image)) {
    IWICStream *png = NULL;
    if (SUCCEEDED(IWICImagingFactory_CreateStream(wic, &png))) {
      if (SUCCEEDED(IWICStream_InitializeFromMemory(png, image->bytes, image->size))) stream = (IStream *)png;
      else IWICStream_Release(png);
    }
  }
  if (!stream) return NULL;
  IWICBitmapDecoder *decoder = NULL;
  IWICBitmapFrameDecode *frame = NULL;
  if (SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(wic, stream, NULL,
                       WICDecodeMetadataCacheOnDemand, &decoder))) {
    IWICBitmapDecoder_GetFrame(decoder, 0, &frame);
    IWICBitmapDecoder_Release(decoder);
  }
  IStream_Release(stream);
  return frame;
}

static UINT formats[KB_FMT_FORMATS], own, exclude, history_flag, cloud_flag;
static int init_formats(void) {
  formats[KB_FMT_TEXT] = CF_UNICODETEXT;
  formats[KB_FMT_RTF] = RegisterClipboardFormatW(L"Rich Text Format");
  formats[KB_FMT_HTML] = RegisterClipboardFormatW(L"HTML Format");
  formats[KB_FMT_URL] = RegisterClipboardFormatW(L"UniformResourceLocatorW");
  formats[KB_FMT_PNG] = RegisterClipboardFormatW(L"PNG");
  formats[KB_FMT_BITMAP] = CF_DIB;
  own = RegisterClipboardFormatW(L"surf.afk.kitebar.restored");
  exclude = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
  history_flag = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
  cloud_flag = RegisterClipboardFormatW(L"CanUploadToCloudClipboard");
  return own && exclude && history_flag && cloud_flag && formats[KB_FMT_PNG] &&
         formats[KB_FMT_RTF] && formats[KB_FMT_HTML];
}
static int allowed_flag(UINT flag) {
  if (!IsClipboardFormatAvailable(flag)) return 1;
  HANDLE h = GetClipboardData(flag);
  if (!h || GlobalSize(h) < sizeof(DWORD)) return 0;
  const DWORD *value = GlobalLock(h);
  int ok = value && *value == 1;
  if (value) GlobalUnlock(h);
  return ok;
}
static int allowed_content(void) {
  return !IsClipboardFormatAvailable(own) && !IsClipboardFormatAvailable(exclude) &&
         !IsClipboardFormatAvailable(CF_HDROP) && allowed_flag(history_flag) && allowed_flag(cloud_flag);
}
static int copy_part(Clip *c, int format, const void *bytes, size_t n) {
  if (!bytes || !n || n > part_room(c, format)) return 0;
  if (format == KB_FMT_TEXT || format == KB_FMT_URL) {
    const wchar_t *s = bytes;
    size_t bound = n / sizeof(wchar_t);
    size_t len = wcsnlen(s, bound);
    if (!len || len == bound || !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, (int)len,
                                                      NULL, 0, NULL, NULL)) return 0;
    n = (len + 1) * sizeof(wchar_t); // don't retain padding after the terminator
    if (format == KB_FMT_URL) {
      if (!c->parts[KB_FMT_TEXT] && !copy_part(c, KB_FMT_TEXT, bytes, n)) return 0;
      return add_part(c, KB_FMT_URL, bytes, n);
    }
    size_t m = len > KB_MAX_TEXT ? KB_MAX_TEXT : len;
    if (s[m - 1] >= 0xd800 && s[m - 1] <= 0xdbff) --m;
    char preview[KB_MAX_TEXT * 3 + 1] = {0};
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, (int)m, preview, sizeof(preview)-1, NULL, NULL);
    prefix(c->text, preview, KB_MAX_TEXT);
  }
  return add_part(c, format, bytes, n);
}

static void discard_part(Clip *c, int i) {
  c->cost -= sizeof(Blob) + c->parts[i]->size;
  free(c->parts[i]);
  c->parts[i] = NULL;
  if (i == KB_FMT_BITMAP) c->dib_bytes = 0;
}

// Keep a matching original unchanged. Otherwise write top-down BGR directly
// into the final packed DIB, including zeroed DWORD padding on every row.
static void compatibility_dib(Clip *c, IWICBitmapSource *source, size_t preview) {
  UINT w, h;
  if (FAILED(IWICBitmapSource_GetSize(source, &w, &h)) || !w || !h || w > KB_MAX_PIXELS / h) {
    if (c->parts[KB_FMT_BITMAP]) discard_part(c, KB_FMT_BITMAP);
    return;
  }
  BITMAPINFOHEADER info;
  Blob *dib = c->parts[KB_FMT_BITMAP];
  if (dib) {
    if (c->cost + preview <= KB_MAX_HISTORY && dib_offset(dib, &info) &&
        (UINT)info.biWidth == w && llabs((int64_t)info.biHeight) == h) return;
    discard_part(c, KB_FMT_BITMAP);
  }
  UINT stride = (3 * w + 3) & ~3u, bytes = stride * h;
  if (sizeof(Blob) + sizeof(info) + bytes + preview > part_room(c, KB_FMT_BITMAP)) return;
  IWICBitmapSource *bgr = NULL;
  if (FAILED(WICConvertBitmapSource(&GUID_WICPixelFormat24bppBGR, source, &bgr))) return;
  dib = reserve_part(c, KB_FMT_BITMAP, sizeof(info) + bytes);
  if (dib) {
    info = (BITMAPINFOHEADER){0};
    info.biSize = sizeof(info);
    info.biWidth = (LONG)w;
    info.biHeight = -(LONG)h;
    info.biPlanes = 1;
    info.biBitCount = 24;
    info.biSizeImage = bytes;
    memcpy(dib->bytes, &info, sizeof(info));
    BYTE *pixels = dib->bytes + sizeof(info);
    if (FAILED(IWICBitmapSource_CopyPixels(bgr, NULL, stride, bytes, pixels)))
      discard_part(c, KB_FMT_BITMAP);
    else if (stride > 3 * w)
      for (UINT y = 0; y < h; ++y) memset(pixels + y * stride + 3 * w, 0, stride - 3 * w);
  }
  IWICBitmapSource_Release(bgr);
}

// Buffer mode preserves every byte, including header, row padding and alpha.
// Try once. A failed compression or shrink leaves the original intact.
static void pack_dib(Clip *c, size_t preview) {
  Blob *dib = c->parts[KB_FMT_BITMAP];
  if (!dib || dib->size <= (1 << 20)) return;
  size_t base = c->cost - dib->size + preview;
  if (base >= KB_MAX_BITMAP_ENTRY) return;
  size_t cap = KB_MAX_BITMAP_ENTRY - base;
  if (cap >= (size_t)dib->size) cap = dib->size - 1;
  COMPRESSOR_HANDLE compressor;
  if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS, NULL, &compressor)) return;
  Blob *work = malloc(sizeof(Blob) + cap);
  SIZE_T n = 0;
  int ok = work && Compress(compressor, dib->bytes, dib->size, work->bytes, cap, &n);
  CloseCompressor(compressor);
  Blob *packed = ok && n && n <= cap ? realloc(work, sizeof(Blob) + n) : NULL;
  if (!packed) { free(work); return; }
  packed->size = (int)n;
  c->dib_bytes = dib->size;
  c->cost -= dib->size - n;
  c->parts[KB_FMT_BITMAP] = packed;
  free(dib);
}

// Called on the capture worker after CloseClipboard. Never retain an image
// without its own preview or sacrifice another representation to fit one.
static void prepare_image(Clip *c) {
  if (!c->parts[KB_FMT_PNG] && !c->parts[KB_FMT_BITMAP]) return;
  IWICImagingFactory *wic = factory();
  for (int i = KB_FMT_PNG; i <= KB_FMT_BITMAP; ++i) {
    Blob *part = c->parts[i];
    if (!part) continue;
    IWICBitmapFrameDecode *frame = wic ? decode(wic, part, i == KB_FMT_BITMAP) : NULL;
    if (frame) {
      IWICBitmapSource *source = (IWICBitmapSource *)frame;
      Blob *thumb = encode(wic, source, 256);
      if (thumb) {
        size_t extra = sizeof(Blob) + thumb->size;
        if (i == KB_FMT_PNG) compatibility_dib(c, source, extra);
        pack_dib(c, extra);
        if (i == KB_FMT_PNG && c->parts[KB_FMT_BITMAP] && c->cost + extra > KB_MAX_BITMAP_ENTRY)
          discard_part(c, KB_FMT_BITMAP);
        size_t limit = c->parts[KB_FMT_BITMAP] ? KB_MAX_BITMAP_ENTRY : KB_MAX_ENTRY;
        if (c->cost + extra <= limit) c->thumb = thumb;
        else free(thumb);
      }
      IWICBitmapFrameDecode_Release(frame);
    }
    if (c->thumb) break;
    discard_part(c, i);
  }
  if (wic) IWICImagingFactory_Release(wic);
}

static void set_source(Clip *c, const wchar_t *path, const wchar_t *description) {
  const wchar_t *name = description && *description ? description : PathFindFileNameW(path);
  char *label = utf8(name);
  if (!label) return;
  size_t n = strlen(label);
  if (n > 4 && !_stricmp(label + n - 4, ".exe")) label[n - 4] = 0;
  prefix(c->source, label, sizeof(c->source) - 1);
  free(label);
}

static void source_from_path(Clip *c, const wchar_t *path) {
  IShellItem2 *item = NULL;
  PWSTR value = NULL;
  if (SUCCEEDED(SHCreateItemFromParsingName(path, NULL, &IID_IShellItem2, (void **)&item))) {
    IShellItem2_GetString(item, &PKEY_FileDescription, &value);
    IShellItem2_Release(item);
  }
  set_source(c, path, value);
  CoTaskMemFree(value);
}

// WM_CLIPBOARDUPDATE can be the last notification even if another reader
// still holds the lock. Only this worker waits, never the UI write path.
static int open_for_read(uint64_t g, DWORD seq) {
  static const DWORD delay[] = {0, 2, 4, 8, 16, 32};
  if (!g || !seq) return 0;
  for (size_t i = 0; i < sizeof(delay) / sizeof(delay[0]); ++i) {
    if (delay[i]) Sleep(delay[i]);
    lock_state();
    int fresh = enabled && generation == g && seq != seen;
    unlock_state();
    if (!fresh || GetClipboardSequenceNumber() != seq) return 0;
    if (OpenClipboard(NULL)) return 1;
  }
  return 0;
}
static void observe(void) {
  uint64_t g = ticket();
  if (!g) return;
  DWORD seq = GetClipboardSequenceNumber();
  if (!open_for_read(g, seq)) return;
  if (seq != GetClipboardSequenceNumber() || !begin_read(g, seq) || !allowed_content()) {
    CloseClipboard();
    return;
  }
  DWORD pid = 0;
  HWND owner = GetClipboardOwner();
  if (owner) GetWindowThreadProcessId(owner, &pid);
  Clip *c = pid == GetCurrentProcessId() ? NULL : new_clip(NULL);
  for (int i = 0; c && i < KB_FMT_FORMATS; ++i) {
    if (!formats[i] || !IsClipboardFormatAvailable(formats[i]) || seq != GetClipboardSequenceNumber()) continue;
    HANDLE h = GetClipboardData(formats[i]);
    SIZE_T size = h ? GlobalSize(h) : 0;
    if (!size || size > part_room(c, i)) continue;
    void *bytes = GlobalLock(h);
    if (bytes) {
      copy_part(c, i, bytes, size);
      GlobalUnlock(h);
    }
  }
  CloseClipboard();
  if (!c) return;
  HANDLE process = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : NULL;
  if (process) {
    wchar_t path[32768];
    DWORD size = 32768;
    if (QueryFullProcessImageNameW(process, 0, path, &size)) source_from_path(c, path);
    CloseHandle(process);
  }
  prepare_image(c);
  finish_read(g, seq, GetClipboardSequenceNumber(), c);
}

// Only the message-only window and subscription live on the UI thread.
// Coalesce bursts onto a single worker without losing a racing last update.
static HWND listener;
static int subscribed;
void kb_clear(void) {
  // A queued notification may not yet have reached the worker. Suppress
  // that sequence too, even if the next worker gets a fresh generation.
  clear_history(subscribed ? GetClipboardSequenceNumber() : 0);
}
static volatile LONG pending, busy;
static DWORD WINAPI read_worker(void *arg) {
  (void)arg;
  HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  for (;;) {
    InterlockedExchange(&pending, 0);
    observe();
    InterlockedExchange(&busy, 0);
    if (!InterlockedCompareExchange(&pending, 0, 0) || InterlockedExchange(&busy, 1)) break;
  }
  if (SUCCEEDED(hr)) CoUninitialize();
  return 0;
}
static LRESULT CALLBACK listen_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_CLIPBOARDUPDATE && subscribed) {
    InterlockedExchange(&pending, 1);
    if (!InterlockedExchange(&busy, 1) && !QueueUserWorkItem(read_worker, NULL, WT_EXECUTEDEFAULT))
      InterlockedExchange(&busy, 0);
    return 0;
  }
  return DefWindowProcW(w, msg, wp, lp);
}
static int ensure_listener(void) {
  if (listener) return 1;
  if (!init_formats()) return 0;
  WNDCLASSW cls = {0};
  cls.hInstance = GetModuleHandleW(NULL);
  cls.lpfnWndProc = listen_proc;
  cls.lpszClassName = L"KitebarClipboard";
  if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return 0;
  listener = CreateWindowExW(0, cls.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                           NULL, cls.hInstance, NULL);
  return listener != NULL;
}
int kb_monitor(int on) {
  if (!!on == subscribed) return 1;
  if (!on) {
    subscribed = 0;
    reset_monitor(0, 0);
    RemoveClipboardFormatListener(listener);
    return 1;
  }
  if (!ensure_listener() || !AddClipboardFormatListener(listener)) return 0;
  DWORD initial = GetClipboardSequenceNumber();
  if (!initial) {
    RemoveClipboardFormatListener(listener);
    return 0;
  }
  reset_monitor(1, initial);
  subscribed = 1;
  return 1;
}

typedef struct { HWND window, field; DWORD pid, tid; } Target;
static Target target;
static Target foreground(void) {
  Target t = {0};
  HWND w = GetForegroundWindow();
  if (!w) return t;
  t.tid = GetWindowThreadProcessId(w, &t.pid);
  GUITHREADINFO info = {0};
  info.cbSize = sizeof(info);
  if (t.tid && t.pid != GetCurrentProcessId() && GetGUIThreadInfo(t.tid, &info) &&
      info.hwndActive == w && info.hwndFocus && (info.hwndFocus == w || IsChild(w, info.hwndFocus))) {
    t.window = w;
    t.field = info.hwndFocus;
  }
  return t;
}
static Target original;
// EVENT_SYSTEM_FOREGROUND confirms the window, not its input control.
static int field_confirmed;
static HWINEVENTHOOK focus_hook, front_hook;
static UINT_PTR expiry_timer;

static void cancel_paste(void) {
  attempt = (PasteAttempt){0};
  target = original = (Target){0};
  field_confirmed = 0;
  if (expiry_timer) KillTimer(listener, expiry_timer);
  if (focus_hook) UnhookWinEvent(focus_hook);
  if (front_hook) UnhookWinEvent(front_hook);
  expiry_timer = 0;
  focus_hook = front_hook = NULL;
}
void kb_capture(void) {
  cancel_paste();
  target = foreground();
}
static int same_target(Target a, Target b) {
  return a.window && a.field && a.window == b.window && a.field == b.field && a.tid == b.tid && a.pid == b.pid;
}
static int clear_modifiers(void) {
  return !((GetAsyncKeyState(VK_MENU) | GetAsyncKeyState(VK_SHIFT) | GetAsyncKeyState(VK_CONTROL) |
            GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000);
}
static enum FocusState control_focus(Target t, HWND active, HWND field) {
  if (active && active != t.window) return KB_OTHER;
  if (field && field != t.field) {
    // WM_SETFOCUS can reach the top-level window just before it forwards
    // focus to its edit. That window is never a substitute for the edit.
    if (field == t.window && !field_confirmed) return KB_ARRIVING;
    return KB_OTHER;
  }
  if (!active || !field) return KB_ARRIVING;
  return KB_READY;
}
static enum FocusState focus_state(Target t, HWND w) {
  DWORD pid = 0;
  if (!t.window || !t.field || !IsWindow(t.field) || !IsWindowVisible(t.window) || IsIconic(t.window) ||
      GetWindowThreadProcessId(t.window, &pid) != t.tid || pid != t.pid) return KB_OTHER;
  if (!w) return KB_RETURNING;
  if (w != t.window) {
    if (GetWindowThreadProcessId(w, &pid) && pid == GetCurrentProcessId()) return KB_RETURNING;
    return KB_OTHER;
  }
  GUITHREADINFO info = {0};
  info.cbSize = sizeof(info);
  if (!GetGUIThreadInfo(t.tid, &info)) return KB_OTHER;
  return control_focus(t, info.hwndActive, info.hwndFocus);
}

static void note_focus(HWND w, LONG object, LONG child, enum FocusState live) {
  // An accessibility subobject (e.g. a list item) is not a new HWND.
  // A concrete control transition still counts even if it has already
  // switched back by the time the asynchronous notification arrives.
  int self = child == CHILDID_SELF && (object == OBJID_CLIENT || object == OBJID_WINDOW);
  if (live == KB_OTHER || (live == KB_RETURNING && attempt.reached) ||
      (self && w != original.field &&
       (w != original.window || field_confirmed || live == KB_RETURNING))) {
    cancel_paste();
    return;
  }
  if (live == KB_READY || live == KB_ARRIVING) attempt.reached = 1;
  if (live == KB_READY || (self && w == original.field)) field_confirmed = 1;
}

static void note_front(HWND w, int ours) {
  if (w == original.window) attempt.reached = 1;
  else if (attempt.reached || !ours) cancel_paste();
}

// Between worker ticks a user may move away and back. Observe transitions
// only for the lifetime of the write. Never send input from either callback.
static void CALLBACK changed_focus(HWINEVENTHOOK hook, DWORD event, HWND w, LONG object, LONG child,
                                   DWORD thread, DWORD time) {
  (void)thread; (void)time;
  if (!attempt.written || !w) return;
  if (hook == focus_hook && event == EVENT_OBJECT_FOCUS) {
    note_focus(w, object, child, focus_state(original, GetForegroundWindow()));
  } else if (hook == front_hook && event == EVENT_SYSTEM_FOREGROUND) {
    DWORD pid = 0;
    note_front(w, GetWindowThreadProcessId(w, &pid) && pid == GetCurrentProcessId());
  }
}
static void CALLBACK expire_attempt(HWND w, UINT msg, UINT_PTR id, DWORD now) {
  (void)w; (void)msg; (void)now;
  if (id == expiry_timer && GetTickCount64() >= attempt.expires_ms) cancel_paste();
}
static int observe_transition(void) {
  if (front_hook) return 1;
  front_hook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, NULL, changed_focus,
                               0, 0, WINEVENT_OUTOFCONTEXT);
  focus_hook = SetWinEventHook(EVENT_OBJECT_FOCUS, EVENT_OBJECT_FOCUS, NULL, changed_focus,
                               original.pid, original.tid, WINEVENT_OUTOFCONTEXT);
  expiry_timer = SetTimer(listener, 1, 175, expire_attempt);
  return front_hook && focus_hook && expiry_timer;
}
static int try_paste(int initial) {
  if (!attempt.written) return 1;
  DWORD written = (DWORD)attempt.written;
  HWND front = GetForegroundWindow();
  enum FocusState focus = focus_state(original, front);
  int result = paste_step(&attempt, GetTickCount64(), GetClipboardSequenceNumber(),
                          GetClipboardOwner() == listener, 1, clear_modifiers(), focus);
  if (result == 3) {
    if (!observe_transition()) { cancel_paste(); return 1; }
    if (initial && focus == KB_RETURNING && front && GetForegroundWindow() == front) {
      // Ask at most once. A subsequent tick may only observe the result.
      if (!SetForegroundWindow(original.window)) { cancel_paste(); return 1; }
    }
    if (attempt.written && GetTickCount64() < attempt.expires_ms) return 3;
    cancel_paste();
    return 1;
  }
  Target before = original;
  uint64_t expires = attempt.expires_ms;
  cancel_paste();
  if (result != 2) return 1;
  INPUT keys[4] = {0};
  for (int i = 0; i < 4; ++i) {
    keys[i].type = INPUT_KEYBOARD;
    keys[i].ki.wVk = (i == 0 || i == 3) ? VK_CONTROL : 'V';
    keys[i].ki.dwFlags = i >= 2 ? KEYEVENTF_KEYUP : 0;
  }
  if (!same_target(before, foreground()) || !clear_modifiers() || GetForegroundWindow() != before.window ||
      GetClipboardOwner() != listener || written != GetClipboardSequenceNumber() ||
      GetTickCount64() >= expires) return 1;
  return SendInput(4, keys, sizeof(INPUT)) == 4 ? 2 : 1;
}
int kb_retry_paste(void) { return try_paste(0); }

// Expand directly into the final clipboard allocation before opening the
// clipboard. Only the capture worker sets the expected length, never input.
static HGLOBAL transfer_data(const void *bytes, size_t n, size_t expanded) {
  if (expanded && (expanded <= n || expanded > KB_MAX_HISTORY)) return NULL;
  HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, expanded ? expanded : n);
  if (!mem) return NULL;
  void *dst = GlobalLock(mem);
  if (!dst) { GlobalFree(mem); return NULL; }
  int ok = 1;
  if (expanded) {
    DECOMPRESSOR_HANDLE decoder;
    SIZE_T written = 0;
    ok = CreateDecompressor(COMPRESS_ALGORITHM_XPRESS, NULL, &decoder);
    if (ok) {
      ok = Decompress(decoder, (void *)bytes, n, dst, expanded, &written) && written == expanded;
      CloseDecompressor(decoder);
    }
  } else memcpy(dst, bytes, n);
  GlobalUnlock(mem);
  if (!ok) { GlobalFree(mem); return NULL; }
  return mem;
}
static HGLOBAL transferable(const void *bytes, size_t n) {
  return transfer_data(bytes, n, 0);
}
static int owns_write(DWORD sequence) {
  return sequence && GetClipboardOwner() == listener && sequence == GetClipboardSequenceNumber();
}
static int restore(Clip *c, int plain, int paste, Target before) {
  if (!c || (plain && !c->parts[KB_FMT_TEXT]) || !ensure_listener()) return 0;
  HGLOBAL copies[KB_FMT_FORMATS] = {0};
  HGLOBAL marker = transferable("1", 2);
  int ok = 0;
  if (!marker) return 0;
  for (int i = 0; i < KB_FMT_FORMATS; ++i) {
    Blob *part = c->parts[i];
    if (!part || (plain && i != KB_FMT_TEXT)) continue;
    copies[i] = transfer_data(part->bytes, part->size, i == KB_FMT_BITMAP ? c->dib_bytes : 0);
    if (!copies[i]) goto done;
  }
  if (!OpenClipboard(listener)) goto done;
  if (EmptyClipboard() && SetClipboardData(own, marker)) {
    marker = NULL;
    ok = 1;
    for (int i = 0; i < KB_FMT_FORMATS; ++i) {
      if (!copies[i]) continue;
      if (SetClipboardData(formats[i], copies[i])) copies[i] = NULL;
      else ok = 0;
    }
  }
  if (!CloseClipboard()) ok = 0;
done:
  if (marker) GlobalFree(marker);
  for (int i = 0; i < KB_FMT_FORMATS; ++i) if (copies[i]) GlobalFree(copies[i]);
  if (!ok) return 0;
  DWORD written = GetClipboardSequenceNumber();
  if (!owns_write(written)) return 0;
  reset_monitor(subscribed, written);
  int result = 1;
  if (paste && before.window) {
    original = before;
    attempt = begin_paste(written, GetTickCount64());
    result = try_paste(1);
  }
  // Only the initial copy promises that a manual paste is still possible.
  // Retry callers already know the earlier write may have been replaced.
  return result == 1 && !owns_write(written) ? 0 : result;
}
int kb_put(int id, int plain, int paste) {
  Target before = target;
  cancel_paste();
  Clip *c = acquire_clip(id);
  int result = restore(c, plain, paste, before);
  release_clip(c);
  return result;
}

int kb_copy_text(const char *s, int n) {
  cancel_paste();
  if (!s || n <= 0 || n > KB_MAX_ENTRY || memchr(s, 0, n)) return 0;
  wchar_t *text = wide(s, n);
  if (!text) return 0;
  Clip *c = new_clip(NULL);
  int result = add_part(c, KB_FMT_TEXT, text, (wcslen(text) + 1) * sizeof(wchar_t)) &&
               restore(c, 1, 0, (Target){0});
  free(text);
  drop(c);
  return result;
}

int kb_put_text(const char *s, int n, int paste) {
  Target before = target;
  cancel_paste();
  if (!s || n <= 0 || n > KB_MAX_ENTRY || memchr(s, 0, n)) return 0;
  wchar_t *text = wide(s, n);
  if (!text) return 0;
  Clip *c = new_clip(NULL);
  int result = c && add_part(c, KB_FMT_TEXT, text, (wcslen(text) + 1) * sizeof(wchar_t))
                   ? restore(c, 1, paste, before)
                   : 0;
  free(text);
  drop(c);
  return result;
}

Blob *kb_format_unix_local(int64_t secs) {
  if (secs < 0 || secs > 253402300799LL) return NULL;
  __time64_t t = (__time64_t)secs;
  struct tm lt, gt;
  if (_localtime64_s(&lt, &t) != 0 || _gmtime64_s(&gt, &t) != 0) return NULL;
  long days_diff = 0;
  if (lt.tm_year != gt.tm_year) {
    days_diff = lt.tm_year > gt.tm_year ? 1 : -1;
  } else if (lt.tm_yday != gt.tm_yday) {
    days_diff = lt.tm_yday > gt.tm_yday ? 1 : -1;
  }
  long off_min = days_diff * 1440 + (lt.tm_hour - gt.tm_hour) * 60 + (lt.tm_min - gt.tm_min);
  char sign = off_min < 0 ? '-' : '+';
  long aoff = off_min < 0 ? -off_min : off_min;
  long oh = aoff / 60;
  long om = aoff % 60;
  char buf[64];
  int n = snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d (UTC%c%02ld:%02ld)",
                   lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                   lt.tm_hour, lt.tm_min, lt.tm_sec, sign, oh, om);
  return (n > 0 && n < (int)sizeof(buf)) ? blob(buf, (size_t)n) : NULL;
}

static wchar_t *kb_known_folder_path(int which) {
  const KNOWNFOLDERID *fid = which == 0 ? &FOLDERID_Downloads : &FOLDERID_Desktop;
  PWSTR path = NULL;
  if (FAILED(SHGetKnownFolderPath(fid, 0, NULL, &path)) || !path) return NULL;
  wchar_t *copy = _wcsdup(path);
  CoTaskMemFree(path);
  return copy;
}

static DWORD WINAPI empty_trash_worker(void *arg) {
  (void)arg;
  HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
  SHEmptyRecycleBinW(NULL, NULL, 0);
  if (SUCCEEDED(hr)) CoUninitialize();
  return 0;
}

int kb_system_action(const char *action, int n) {
  if (!action || n <= 0 || n > 64 || memchr(action, 0, n)) return 0;
  if (n == 4 && !memcmp(action, "lock", 4)) {
    return LockWorkStation() ? 1 : 0;
  }
  if (n == 5 && !memcmp(action, "sleep", 5)) {
    return SetSuspendState(FALSE, FALSE, FALSE) ? 1 : 0;
  }
  if (n == 11 && !memcmp(action, "empty-trash", 11)) {
    return QueueUserWorkItem(empty_trash_worker, NULL, WT_EXECUTEDEFAULT) ? 1 : 0;
  }
  if (n == 14 && !memcmp(action, "open-downloads", 14)) {
    wchar_t *p = kb_known_folder_path(0);
    if (!p) return 0;
    INT_PTR r = (INT_PTR)ShellExecuteW(NULL, L"open", p, NULL, NULL, SW_SHOWNORMAL);
    free(p);
    return r > 32 ? 1 : 0;
  }
  if (n == 12 && !memcmp(action, "open-desktop", 12)) {
    wchar_t *p = kb_known_folder_path(1);
    if (!p) return 0;
    INT_PTR r = (INT_PTR)ShellExecuteW(NULL, L"open", p, NULL, NULL, SW_SHOWNORMAL);
    free(p);
    return r > 32 ? 1 : 0;
  }
  return 0;
}

static const wchar_t *const KB_RUN_SUBKEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t *const KB_RUN_VALUE = L"Kitebar";

static wchar_t *current_exe_path(void) {
  DWORD cap = 512;
  while (cap <= 32768) {
    wchar_t *buf = malloc(cap * sizeof(wchar_t));
    if (!buf) return NULL;
    DWORD n = GetModuleFileNameW(NULL, buf, cap);
    if (!n) { free(buf); return NULL; }
    if (n < cap) {
      buf[n] = 0;
      return buf;
    }
    free(buf);
    cap *= 2;
  }
  return NULL;
}

static wchar_t *quote_exe_path(const wchar_t *exe_path) {
  if (!exe_path || !*exe_path) return NULL;
  size_t len = wcslen(exe_path);
  wchar_t *quoted = malloc((len + 3) * sizeof(wchar_t));
  if (!quoted) return NULL;
  quoted[0] = L'"';
  memcpy(quoted + 1, exe_path, len * sizeof(wchar_t));
  quoted[len + 1] = L'"';
  quoted[len + 2] = 0;
  return quoted;
}

static wchar_t *launch_at_login_read_key(const wchar_t *subkey) {
  if (!subkey || !*subkey) return NULL;
  HKEY key = NULL;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return NULL;
  DWORD type = 0, bytes = 0;
  LONG rc = RegQueryValueExW(key, KB_RUN_VALUE, NULL, &type, NULL, &bytes);
  wchar_t *out = NULL;
  if (rc == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && bytes >= sizeof(wchar_t) && bytes <= 65536) {
    size_t chars = bytes / sizeof(wchar_t);
    out = calloc(chars + 1, sizeof(wchar_t));
    if (out) {
      DWORD read_bytes = bytes;
      if (RegQueryValueExW(key, KB_RUN_VALUE, NULL, &type, (LPBYTE)out, &read_bytes) != ERROR_SUCCESS) {
        free(out);
        out = NULL;
      } else {
        out[chars] = 0;
      }
    }
  }
  RegCloseKey(key);
  return out;
}

static int launch_at_login_get_key(const wchar_t *subkey) {
  wchar_t *val = launch_at_login_read_key(subkey);
  if (!val) return 0;
  const wchar_t *p = val;
  while (*p == L' ' || *p == L'\t') ++p;
  int non_empty = *p != 0;
  free(val);
  return non_empty;
}

static int launch_at_login_set_key(const wchar_t *subkey, const wchar_t *exe_path, int on) {
  if (!subkey || !*subkey) return 0;
  HKEY key = NULL;
  if (on) {
    wchar_t *quoted = quote_exe_path(exe_path);
    if (!quoted) return 0;
    LONG rc = RegCreateKeyExW(HKEY_CURRENT_USER, subkey, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL);
    if (rc != ERROR_SUCCESS) {
      free(quoted);
      return 0;
    }
    DWORD bytes = (DWORD)((wcslen(quoted) + 1) * sizeof(wchar_t));
    rc = RegSetValueExW(key, KB_RUN_VALUE, 0, REG_SZ, (const BYTE *)quoted, bytes);
    RegCloseKey(key);
    free(quoted);
    return rc == ERROR_SUCCESS ? 1 : 0;
  }
  LONG rc = RegOpenKeyExW(HKEY_CURRENT_USER, subkey, 0, KEY_SET_VALUE, &key);
  if (rc == ERROR_FILE_NOT_FOUND) return 1;
  if (rc != ERROR_SUCCESS) return 0;
  rc = RegDeleteValueW(key, KB_RUN_VALUE);
  RegCloseKey(key);
  return (rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND) ? 1 : 0;
}

static int launch_at_login_sync_key(const wchar_t *subkey, const wchar_t *exe_path) {
  wchar_t *current = launch_at_login_read_key(subkey);
  if (!current) return 0;
  const wchar_t *p = current;
  while (*p == L' ' || *p == L'\t') ++p;
  if (!*p) {
    free(current);
    return 0;
  }
  wchar_t *expected = quote_exe_path(exe_path);
  if (expected && _wcsicmp(current, expected) != 0) {
    launch_at_login_set_key(subkey, exe_path, 1);
  }
  free(expected);
  free(current);
  return 1;
}

int kb_launch_at_login_get(void) {
  if (!launch_at_login_get_key(KB_RUN_SUBKEY)) return 0;
  wchar_t *exe = current_exe_path();
  if (exe) {
    launch_at_login_sync_key(KB_RUN_SUBKEY, exe);
    free(exe);
  }
  return 1;
}

int kb_launch_at_login_set(int on) {
  if (!on) return launch_at_login_set_key(KB_RUN_SUBKEY, NULL, 0);
  wchar_t *exe = current_exe_path();
  if (!exe) return 0;
  int ok = launch_at_login_set_key(KB_RUN_SUBKEY, exe, 1);
  free(exe);
  return ok;
}

static Blob *parse_env_value(const char *data, size_t n, const char *key) {
  if (!data || !n || !key || !*key) return NULL;
  size_t klen = strlen(key);
  size_t i = 0;
  while (i < n) {
    size_t start = i;
    while (i < n && data[i] != '\n') ++i;
    size_t end = i;
    if (i < n && data[i] == '\n') ++i;
    while (end > start && (data[end - 1] == '\r' || data[end - 1] == ' ' || data[end - 1] == '\t')) --end;
    while (start < end && (data[start] == ' ' || data[start] == '\t')) ++start;
    if (end - start > klen + 1 && !memcmp(data + start, key, klen) && data[start + klen] == '=') {
      size_t vstart = start + klen + 1;
      while (vstart < end && (data[vstart] == ' ' || data[vstart] == '\t')) ++vstart;
      if (end > vstart) return blob(data + vstart, end - vstart);
    }
  }
  return NULL;
}

Blob *kb_app_version_string(void) {
  HMODULE mod = GetModuleHandleW(NULL);
  HRSRC res = FindResourceW(mod, L"MBUI_ENV", MAKEINTRESOURCEW(10));
  if (!res) return NULL;
  DWORD sz = SizeofResource(mod, res);
  if (!sz || sz > 65536) return NULL;
  HGLOBAL loaded = LoadResource(mod, res);
  if (!loaded) return NULL;
  const char *data = (const char *)LockResource(loaded);
  return data ? parse_env_value(data, sz, "MBUI_VERSION") : NULL;
}
