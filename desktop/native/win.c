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
// One scan owns half-full-at-most tables of 1-based row indices (by path)
// and optional shortcut identities (lowercased display name + target + args).
// Reallocating Rows.items does not invalidate an index.
typedef struct {
  Rows *rows;
  uint16_t slots[2 * KB_MAX_APPS];
  char *ident_keys[2 * KB_MAX_APPS];
} AppScan;

static uint32_t fnv1a(const char *s) {
  uint32_t hash = 2166136261u;
  for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
    hash = (hash ^ *p) * 16777619u;
  return hash;
}

static void free_app_scan(AppScan *scan) {
  for (unsigned i = 0; i < 2 * KB_MAX_APPS; ++i) {
    free(scan->ident_keys[i]);
    scan->ident_keys[i] = NULL;
  }
}

static wchar_t *trim_wide(wchar_t *s) {
  while (*s == L' ' || *s == L'\t' || *s == L'\r' || *s == L'\n') ++s;
  size_t n = wcslen(s);
  while (n && (s[n - 1] == L' ' || s[n - 1] == L'\t' || s[n - 1] == L'\r' || s[n - 1] == L'\n'))
    s[--n] = 0;
  return s;
}

static int can_admin_ext(const wchar_t *target) {
  if (!target || !*target) return 0;
  const wchar_t *ext = PathFindExtensionW(target);
  return !_wcsicmp(ext, L".exe") || !_wcsicmp(ext, L".bat") || !_wcsicmp(ext, L".cmd") ||
         !_wcsicmp(ext, L".msc") || !_wcsicmp(ext, L".cpl");
}

static char *shortcut_identity(const wchar_t *title, const wchar_t *path, int *can_admin) {
  if (can_admin) *can_admin = 0;
  if (!title || !*title || !path || _wcsicmp(PathFindExtensionW(path), L".lnk")) return NULL;
  IShellLinkW *link = NULL;
  IPersistFile *file = NULL;
  wchar_t target[MAX_PATH] = {0};
  wchar_t args[1024] = {0};
  char *key = NULL;
  if (SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                 &IID_IShellLinkW, (void **)&link)) && link &&
      SUCCEEDED(IShellLinkW_QueryInterface(link, &IID_IPersistFile, (void **)&file)) && file &&
      SUCCEEDED(IPersistFile_Load(file, path, STGM_READ)) &&
      SUCCEEDED(IShellLinkW_GetPath(link, target, MAX_PATH, NULL, 0)) && target[0]) {
    if (can_admin) *can_admin = can_admin_ext(target);
    if (FAILED(IShellLinkW_GetArguments(link, args, 1024))) args[0] = 0;
    wchar_t *clean_args = trim_wide(args);
    wchar_t *low_title = _wcsdup(title);
    wchar_t *low_target = _wcsdup(target);
    if (low_title && low_target) {
      CharLowerW(low_title);
      CharLowerW(low_target);
      char *t_utf8 = utf8(low_title);
      char *p_utf8 = utf8(low_target);
      char *a_utf8 = utf8(clean_args);
      if (t_utf8 && p_utf8 && a_utf8) {
        size_t len = strlen(t_utf8) + 1 + strlen(p_utf8) + 1 + strlen(a_utf8) + 1;
        key = malloc(len);
        if (key) snprintf(key, len, "%s\n%s\n%s", t_utf8, p_utf8, a_utf8);
      }
      free(t_utf8);
      free(p_utf8);
      free(a_utf8);
    }
    free(low_title);
    free(low_target);
  }
  if (file) IPersistFile_Release(file);
  if (link) IShellLinkW_Release(link);
  return key;
}

static void add_app_flags(AppScan *scan, const wchar_t *title, const wchar_t *path, int can_admin) {
  if (!title || !*title || !path || !*path || skip_title(title)) return;
  char *name = utf8(title), *target = utf8(path), *ident = NULL;
  if (name && target) {
    unsigned slot = fnv1a(target) % (2 * KB_MAX_APPS);
    while (scan->slots[slot]) {
      if (!strcmp(kb_second(scan->rows, scan->slots[slot] - 1), target)) goto done;
      slot = (slot + 1) % (2 * KB_MAX_APPS);
    }
    int lnk_admin = 0;
    ident = shortcut_identity(title, path, &lnk_admin);
    if (!_wcsicmp(PathFindExtensionW(path), L".lnk")) can_admin = lnk_admin;
    unsigned ident_slot = 0;
    if (ident) {
      ident_slot = fnv1a(ident) % (2 * KB_MAX_APPS);
      while (scan->ident_keys[ident_slot]) {
        if (!strcmp(scan->ident_keys[ident_slot], ident)) goto done;
        ident_slot = (ident_slot + 1) % (2 * KB_MAX_APPS);
      }
    }
    if (add_row(scan->rows, name, target, can_admin ? 1 : 0, 0)) {
      scan->slots[slot] = (uint16_t)kb_count(scan->rows);
      if (ident) {
        scan->ident_keys[ident_slot] = ident;
        ident = NULL;
      }
    }
  }
done:
  free(ident);
  free(name);
  free(target);
}

static void add_app(AppScan *scan, const wchar_t *title, const wchar_t *path) {
  add_app_flags(scan, title, path, 0);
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

static void shortcuts(AppScan *r, const wchar_t *dir, int depth) {
  if (depth > 12 || kb_count(r->rows) >= KB_MAX_APPS) return;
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
  } while (kb_count(r->rows) < KB_MAX_APPS && FindNextFileW(search, &fd));
  FindClose(search);
}

static int store_item_can_admin(IShellItem *item) {
  static const PROPERTYKEY pkey_host_env = {
      {0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}},
      14,
  };
  IShellItem2 *item2 = NULL;
  ULONG host_env = 0;
  int ok = 0;
  if (SUCCEEDED(IShellItem_QueryInterface(item, &IID_IShellItem2, (void **)&item2)) && item2) {
    if (SUCCEEDED(IShellItem2_GetUInt32(item2, &pkey_host_env, &host_env)) && host_env == 2) ok = 1;
    IShellItem2_Release(item2);
  }
  return ok;
}

// The AppsFolder namespace also contains classic Start menu items. Only
// packaged IDs ("package-family!app-id") complement the two shortcut trees.
static void store_apps(AppScan *r) {
  IShellItem *root = NULL;
  HRESULT hr = SHGetKnownFolderItem(&FOLDERID_AppsFolder, KF_FLAG_DEFAULT, NULL,
                                    &IID_IShellItem, (void **)&root);
  if (FAILED(hr) || !root) return;
  IEnumShellItems *list = NULL;
  hr = IShellItem_BindToHandler(root, NULL, &BHID_EnumItems, &IID_IEnumShellItems, (void **)&list);
  if (SUCCEEDED(hr) && list) {
    IShellItem *item = NULL;
    while (kb_count(r->rows) < KB_MAX_APPS && IEnumShellItems_Next(list, 1, &item, NULL) == S_OK) {
      PWSTR id = NULL, name = NULL;
      if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_PARENTRELATIVEPARSING, &id)) &&
          wcschr(id, L'!') && !wcspbrk(id, L"\\/:") &&
          SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_NORMALDISPLAY, &name))) {
        wchar_t *path = join(L"shell:AppsFolder", id);
        add_app_flags(r, name, path, store_item_can_admin(item));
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
  AppScan scan = {0};
  scan.rows = new_rows();
  const KNOWNFOLDERID *roots[] = {&FOLDERID_Programs, &FOLDERID_CommonPrograms};
  for (int i = 0; i < 2; ++i) {
    PWSTR dir = NULL;
    if (SUCCEEDED(SHGetKnownFolderPath(roots[i], 0, NULL, &dir))) shortcuts(&scan, dir, 0);
    CoTaskMemFree(dir);
  }
  store_apps(&scan);
  free_app_scan(&scan);
  if (SUCCEEDED(hr)) CoUninitialize();
  return publish(scan.rows);
}

static volatile LONG app_generation;
static HANDLE app_watch_stop, app_watch_thread;
static HANDLE app_watch_handles[2];
static DWORD app_watch_count;
static int app_watch_started;

static DWORD WINAPI app_watch_proc(void *arg) {
  (void)arg;
  HANDLE handles[3];
  handles[0] = app_watch_stop;
  DWORD n = 1;
  for (DWORD i = 0; i < app_watch_count; ++i) handles[n++] = app_watch_handles[i];
  while (n > 1) {
    DWORD wait = WaitForMultipleObjects(n, handles, FALSE, INFINITE);
    if (wait == WAIT_OBJECT_0 || wait == WAIT_FAILED) break;
    if (wait > WAIT_OBJECT_0 && wait < WAIT_OBJECT_0 + n) {
      DWORD idx = wait - WAIT_OBJECT_0;
      if (!FindNextChangeNotification(handles[idx])) {
        FindCloseChangeNotification(handles[idx]);
        handles[idx] = handles[--n];
        continue;
      }
      InterlockedIncrement(&app_generation);
      if (WaitForSingleObject(handles[0], 100) == WAIT_OBJECT_0) break;
    }
  }
  for (DWORD i = 1; i < n; ++i) FindCloseChangeNotification(handles[i]);
  return 0;
}

void kb_stop_app_watcher(void) {
  HANDLE thread = NULL, stop = NULL;
  lock_state();
  thread = app_watch_thread;
  stop = app_watch_stop;
  app_watch_thread = NULL;
  app_watch_stop = NULL;
  app_watch_count = 0;
  app_watch_started = 0;
  unlock_state();
  if (stop) SetEvent(stop);
  if (thread) {
    WaitForSingleObject(thread, 5000);
    CloseHandle(thread);
  }
  if (stop) CloseHandle(stop);
}

static int start_app_watcher(const wchar_t * const *dirs, int count) {
  if (count <= 0) return 0;
  if (count > 2) count = 2;
  HANDLE stop = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (!stop) return 0;
  HANDLE watch[2];
  DWORD n = 0;
  DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE;
  for (int i = 0; i < count; ++i) {
    if (!dirs[i] || !*dirs[i]) continue;
    HANDLE h = FindFirstChangeNotificationW(dirs[i], TRUE, filter);
    if (h != INVALID_HANDLE_VALUE) watch[n++] = h;
  }
  if (!n) {
    CloseHandle(stop);
    return 0;
  }
  lock_state();
  if (app_watch_thread) {
    unlock_state();
    for (DWORD i = 0; i < n; ++i) FindCloseChangeNotification(watch[i]);
    CloseHandle(stop);
    return 1;
  }
  app_watch_stop = stop;
  app_watch_count = n;
  for (DWORD i = 0; i < n; ++i) app_watch_handles[i] = watch[i];
  app_watch_thread = CreateThread(NULL, 0, app_watch_proc, NULL, 0, NULL);
  if (!app_watch_thread) {
    app_watch_stop = NULL;
    app_watch_count = 0;
    unlock_state();
    for (DWORD i = 0; i < n; ++i) FindCloseChangeNotification(watch[i]);
    CloseHandle(stop);
    return 0;
  }
  unlock_state();
  return 1;
}

static void ensure_app_watcher(void) {
  lock_state();
  int started = app_watch_started;
  if (!started) app_watch_started = 1;
  unlock_state();
  if (started) return;
  PWSTR dirs[2] = {NULL, NULL};
  const KNOWNFOLDERID *roots[] = {&FOLDERID_Programs, &FOLDERID_CommonPrograms};
  const wchar_t *valid[2];
  int count = 0;
  for (int i = 0; i < 2; ++i) {
    if (SUCCEEDED(SHGetKnownFolderPath(roots[i], 0, NULL, &dirs[i])) && dirs[i])
      valid[count++] = dirs[i];
  }
  start_app_watcher(valid, count);
  for (int i = 0; i < 2; ++i) CoTaskMemFree(dirs[i]);
}

int kb_apps_generation(void) {
  ensure_app_watcher();
  return (int)InterlockedCompareExchange(&app_generation, 0, 0);
}

static int launch_path(const char *s, int n, int admin) {
  if (!known(s, n)) return 0;
  if (admin && !known_admin(s, n)) return 3;
  wchar_t *path = wide(s, n);
  if (!path) return 0;
  HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
  PIDLIST_ABSOLUTE pidl = NULL;
  int result = 0;
  if (SUCCEEDED(SHParseDisplayName(path, NULL, &pidl, 0, NULL))) {
    SHELLEXECUTEINFOW op = {0};
    op.cbSize = sizeof(op);
    op.fMask = (admin ? SEE_MASK_INVOKEIDLIST : SEE_MASK_IDLIST) | SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
    op.lpVerb = admin ? L"runas" : NULL;
    op.lpIDList = (void *)pidl;
    op.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&op)) result = 1;
    else if (admin && GetLastError() == ERROR_CANCELLED) result = 2;
    ILFree(pidl);
  }
  if (SUCCEEDED(hr)) CoUninitialize();
  free(path);
  return result;
}

int kb_launch(const char *s, int n) { return launch_path(s, n, 0) == 1; }

int kb_launch_admin(const char *s, int n) { return launch_path(s, n, 1); }

Blob *kb_resolve_target(const char *s, int n) {
  if (!known(s, n)) return NULL;
  wchar_t *path = wide(s, n);
  if (!path) return NULL;
  Blob *out = NULL;
  if (!_wcsicmp(PathFindExtensionW(path), L".lnk")) {
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IShellLinkW *link = NULL;
    IPersistFile *file = NULL;
    wchar_t target[MAX_PATH] = {0};
    if (SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                   &IID_IShellLinkW, (void **)&link)) && link &&
        SUCCEEDED(IShellLinkW_QueryInterface(link, &IID_IPersistFile, (void **)&file)) && file &&
        SUCCEEDED(IPersistFile_Load(file, path, STGM_READ)) &&
        SUCCEEDED(IShellLinkW_GetPath(link, target, MAX_PATH, NULL, 0)) && target[0] &&
        GetFileAttributesW(target) != INVALID_FILE_ATTRIBUTES) {
      char *u = utf8(target);
      if (u) {
        size_t len = strlen(u);
        if (len > 0) out = blob(u, len);
        free(u);
      }
    }
    if (file) IPersistFile_Release(file);
    if (link) IShellLinkW_Release(link);
    if (SUCCEEDED(hr)) CoUninitialize();
  }
  free(path);
  return out;
}

int kb_open_path(const char *s, int n) {
  if (!s || n <= 0 || n > 32767 || memchr(s, 0, n)) return 0;
  wchar_t *path = wide(s, n);
  if (!path) return 0;
  int ok = 0;
  if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) {
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    SHELLEXECUTEINFOW op = {0};
    op.cbSize = sizeof(op);
    op.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
    op.lpVerb = L"open";
    op.lpFile = path;
    op.nShow = SW_SHOWNORMAL;
    ok = ShellExecuteExW(&op);
    if (SUCCEEDED(hr)) CoUninitialize();
  }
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

static UINT formats[KB_FMT_FORMATS], own, exclude, history_flag, cloud_flag, viewer_ignore;
static int init_formats(void) {
  formats[KB_FMT_TEXT] = CF_UNICODETEXT;
  formats[KB_FMT_RTF] = RegisterClipboardFormatW(L"Rich Text Format");
  formats[KB_FMT_HTML] = RegisterClipboardFormatW(L"HTML Format");
  formats[KB_FMT_URL] = RegisterClipboardFormatW(L"UniformResourceLocatorW");
  formats[KB_FMT_PNG] = RegisterClipboardFormatW(L"PNG");
  formats[KB_FMT_BITMAP] = CF_DIB;
  formats[KB_FMT_FILES] = CF_HDROP;
  own = RegisterClipboardFormatW(L"surf.afk.kitebar.restored");
  exclude = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
  history_flag = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
  cloud_flag = RegisterClipboardFormatW(L"CanUploadToCloudClipboard");
  viewer_ignore = RegisterClipboardFormatW(L"Clipboard Viewer Ignore");
  return own && exclude && history_flag && cloud_flag && viewer_ignore && formats[KB_FMT_PNG] &&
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
         !IsClipboardFormatAvailable(viewer_ignore) &&
         allowed_flag(history_flag) && allowed_flag(cloud_flag);
}
static int is_excluded_exe(const wchar_t *path) {
  if (!path || !*path) return 0;
  const wchar_t *base = PathFindFileNameW(path);
  static const wchar_t *const blocked[] = {
      L"1Password.exe", L"Bitwarden.exe", L"KeePass.exe", L"KeePassXC.exe",
      L"LastPass.exe", L"Dashlane.exe", L"Enpass.exe", L"Proton Pass.exe",
  };
  for (size_t i = 0; i < sizeof(blocked) / sizeof(blocked[0]); ++i) {
    if (!_wcsicmp(base, blocked[i])) return 1;
  }
  return 0;
}
static int clip_has_private_key(Clip *c) {
  if (!c || !c->parts[KB_FMT_TEXT]) return 0;
  const char *p = c->text;
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
  if (strncmp(p, "-----BEGIN ", 11) != 0) return 0;
  char *full = utf8((const wchar_t *)c->parts[KB_FMT_TEXT]->bytes);
  int hit = full ? is_private_key_block(full, strlen(full)) : 0;
  free(full);
  return hit;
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

static int copy_hdrop(Clip *c, const void *bytes, size_t n) {
  if (!c || !bytes || n < sizeof(DROPFILES)) return 0;
  DROPFILES df;
  memcpy(&df, bytes, sizeof(df));
  if (df.pFiles < sizeof(DROPFILES) || df.pFiles >= n) return 0;
  size_t room = part_room(c, KB_FMT_FILES);
  if (room <= sizeof(Blob) + 2) return 0;
  size_t max_bytes = room - sizeof(Blob);
  size_t cap = 4096;
  if (cap > max_bytes) cap = max_bytes;
  char *buf = malloc(cap);
  if (!buf) return 0;
  size_t used_len = 0;
  char preview[KB_MAX_TEXT + 1] = {0};
  size_t prev_len = 0;
  int count = 0;
  const BYTE *base = (const BYTE *)bytes + df.pFiles;
  size_t rem = n - df.pFiles;
  if (df.fWide) {
    size_t wrem = rem / sizeof(wchar_t);
    const wchar_t *p = (const wchar_t *)base;
    while (wrem > 0 && *p && count < KB_MAX_FILES) {
      size_t wlen = wcsnlen(p, wrem);
      if (wlen == wrem) break;
      if (wlen > 0) {
        char *u = utf8(p);
        if (u) {
          size_t ulen = strlen(u);
          if (ulen > 0 && used_len + ulen + 1 <= max_bytes) {
            if (used_len + ulen + 1 > cap) {
              size_t next_cap = cap * 2;
              while (next_cap < used_len + ulen + 1) next_cap *= 2;
              if (next_cap > max_bytes) next_cap = max_bytes;
              char *grown = realloc(buf, next_cap);
              if (!grown) { free(u); break; }
              buf = grown;
              cap = next_cap;
            }
            memcpy(buf + used_len, u, ulen + 1);
            used_len += ulen + 1;
            if (prev_len < KB_MAX_TEXT) {
              if (prev_len > 0 && prev_len + 1 < KB_MAX_TEXT) preview[prev_len++] = '\n';
              size_t avail = KB_MAX_TEXT - prev_len;
              if (avail > 0) {
                char chunk[KB_MAX_TEXT + 1];
                prefix(chunk, u, avail);
                size_t clen = strlen(chunk);
                memcpy(preview + prev_len, chunk, clen);
                prev_len += clen;
                preview[prev_len] = 0;
              }
            }
            ++count;
          }
          free(u);
        }
      }
      p += wlen + 1;
      wrem -= wlen + 1;
    }
  } else {
    const char *p = (const char *)base;
    while (rem > 0 && *p && count < KB_MAX_FILES) {
      size_t alen = strnlen(p, rem);
      if (alen == rem) break;
      if (alen > 0) {
        int wm = MultiByteToWideChar(CP_ACP, 0, p, (int)alen, NULL, 0);
        if (wm > 0) {
          wchar_t *w = calloc((size_t)wm + 1, sizeof(wchar_t));
          if (w) {
            MultiByteToWideChar(CP_ACP, 0, p, (int)alen, w, wm);
            char *u = utf8(w);
            free(w);
            if (u) {
              size_t ulen = strlen(u);
              if (ulen > 0 && used_len + ulen + 1 <= max_bytes) {
                if (used_len + ulen + 1 > cap) {
                  size_t next_cap = cap * 2;
                  while (next_cap < used_len + ulen + 1) next_cap *= 2;
                  if (next_cap > max_bytes) next_cap = max_bytes;
                  char *grown = realloc(buf, next_cap);
                  if (!grown) { free(u); break; }
                  buf = grown;
                  cap = next_cap;
                }
                memcpy(buf + used_len, u, ulen + 1);
                used_len += ulen + 1;
                if (prev_len < KB_MAX_TEXT) {
                  if (prev_len > 0 && prev_len + 1 < KB_MAX_TEXT) preview[prev_len++] = '\n';
                  size_t avail = KB_MAX_TEXT - prev_len;
                  if (avail > 0) {
                    char chunk[KB_MAX_TEXT + 1];
                    prefix(chunk, u, avail);
                    size_t clen = strlen(chunk);
                    memcpy(preview + prev_len, chunk, clen);
                    prev_len += clen;
                    preview[prev_len] = 0;
                  }
                }
                ++count;
              }
              free(u);
            }
          }
        }
      }
      p += alen + 1;
      rem -= alen + 1;
    }
  }
  int ok = count > 0 && used_len > 0 && add_part(c, KB_FMT_FILES, buf, used_len);
  if (ok) prefix(c->text, preview, KB_MAX_TEXT);
  free(buf);
  return ok;
}

static int file_thumb_eligible(const wchar_t *path) {
  const wchar_t *ext = PathFindExtensionW(path);
  if (!ext || !*ext) return 0;
  static const wchar_t *const exts[] = {
      L".mp4", L".mov", L".mkv", L".webm", L".avi", L".wmv", L".m4v", L".flv", L".ts", L".mpg", L".mpeg",
      L".png", L".jpg", L".jpeg", L".webp", L".gif", L".bmp", L".heic", L".heif", L".tif", L".tiff", L".avif",
      L".pdf",
  };
  for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); ++i) {
    if (!_wcsicmp(ext, exts[i])) return 1;
  }
  return 0;
}

static WICBitmapAlphaChannelOption hbitmap_alpha_option(HBITMAP bitmap) {
  BITMAP bm = {0};
  if (!GetObjectW(bitmap, sizeof(bm), &bm) || bm.bmBitsPixel != 32 || bm.bmWidth <= 0 || bm.bmHeight <= 0 ||
      bm.bmWidth > 512 || bm.bmHeight > 512) {
    return WICBitmapIgnoreAlpha;
  }
  size_t count = (size_t)bm.bmWidth * (size_t)bm.bmHeight;
  DWORD *pixels = malloc(count * sizeof(DWORD));
  if (!pixels) return WICBitmapIgnoreAlpha;
  BITMAPINFO bi = {0};
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = bm.bmWidth;
  bi.bmiHeader.biHeight = -bm.bmHeight;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  HDC dc = GetDC(NULL);
  int got = dc && GetDIBits(dc, bitmap, 0, (UINT)bm.bmHeight, pixels, &bi, DIB_RGB_COLORS) > 0;
  if (dc) ReleaseDC(NULL, dc);
  int has_alpha = 0;
  if (got) {
    for (size_t i = 0; i < count; ++i) {
      if ((pixels[i] >> 24) != 0) { has_alpha = 1; break; }
    }
  }
  free(pixels);
  return has_alpha ? WICBitmapUseAlpha : WICBitmapIgnoreAlpha;
}

static void prepare_file_thumb(Clip *c) {
  Blob *files = c ? c->parts[KB_FMT_FILES] : NULL;
  if (!files || files->size <= 1) return;
  const char *first = (const char *)files->bytes;
  size_t flen = strnlen(first, (size_t)files->size);
  if (!flen || flen + 1 != (size_t)files->size) return;
  wchar_t *wpath = wide(first, (int)flen);
  if (!wpath) return;
  WIN32_FILE_ATTRIBUTE_DATA attrs;
  // Never probe UNC/offline cloud placeholders (avoids triggering OneDrive downloads).
  DWORD skip_mask = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT |
                    FILE_ATTRIBUTE_OFFLINE | 0x00400000u | 0x00040000u;
  if (PathGetDriveNumberW(wpath) >= 0 && !PathIsNetworkPathW(wpath) && file_thumb_eligible(wpath) &&
      GetFileAttributesExW(wpath, GetFileExInfoStandard, &attrs) && !(attrs.dwFileAttributes & skip_mask)) {
    IShellItemImageFactory *item = NULL;
    IWICImagingFactory *wic = factory();
    IWICBitmap *source = NULL;
    HBITMAP bitmap = NULL;
    SIZE size = {512, 512};
    if (wic && SUCCEEDED(SHCreateItemFromParsingName(wpath, NULL, &IID_IShellItemImageFactory, (void **)&item)) && item &&
        SUCCEEDED(IShellItemImageFactory_GetImage(item, size, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &bitmap)) && bitmap) {
      WICBitmapAlphaChannelOption alpha = hbitmap_alpha_option(bitmap);
      if (SUCCEEDED(IWICImagingFactory_CreateBitmapFromHBITMAP(wic, bitmap, NULL, alpha, &source)) && source) {
        Blob *thumb = encode(wic, (IWICBitmapSource *)source, 512);
        if (!thumb) thumb = encode(wic, (IWICBitmapSource *)source, 256);
        if (thumb) {
          size_t extra = sizeof(Blob) + thumb->size;
          if (c->cost + extra <= KB_MAX_ENTRY) c->thumb = thumb;
          else free(thumb);
        }
      }
    }
    if (source) IWICBitmap_Release(source);
    if (bitmap) DeleteObject(bitmap);
    if (item) IShellItemImageFactory_Release(item);
    if (wic) IWICImagingFactory_Release(wic);
  }
  free(wpath);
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
      UINT iw = 0, ih = 0;
      int has_dims = SUCCEEDED(IWICBitmapSource_GetSize(source, &iw, &ih)) && iw > 0 && ih > 0 &&
                     iw <= KB_MAX_PIXELS / ih;
      Blob *thumb = encode(wic, source, 256);
      if (thumb) {
        size_t extra = sizeof(Blob) + thumb->size;
        if (i == KB_FMT_PNG) compatibility_dib(c, source, extra);
        pack_dib(c, extra);
        if (i == KB_FMT_PNG && c->parts[KB_FMT_BITMAP] && c->cost + extra > KB_MAX_BITMAP_ENTRY)
          discard_part(c, KB_FMT_BITMAP);
        size_t limit = c->parts[KB_FMT_BITMAP] ? KB_MAX_BITMAP_ENTRY : KB_MAX_ENTRY;
        if (c->cost + extra <= limit) {
          c->thumb = thumb;
          if (has_dims) {
            c->img_w = (uint32_t)iw;
            c->img_h = (uint32_t)ih;
          }
        } else {
          free(thumb);
        }
      }
      IWICBitmapFrameDecode_Release(frame);
    }
    if (c->thumb) break;
    c->img_w = c->img_h = 0;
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
  int captured_files = 0;
  if (c && IsClipboardFormatAvailable(CF_HDROP) && seq == GetClipboardSequenceNumber()) {
    HANDLE h = GetClipboardData(CF_HDROP);
    SIZE_T size = h ? GlobalSize(h) : 0;
    if (size >= sizeof(DROPFILES) && size <= KB_MAX_ENTRY) {
      void *bytes = GlobalLock(h);
      if (bytes) {
        captured_files = copy_hdrop(c, bytes, size);
        GlobalUnlock(h);
      }
    }
  }
  for (int i = 0; c && !captured_files && i < KB_FMT_V1_FORMATS; ++i) {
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
    if (QueryFullProcessImageNameW(process, 0, path, &size)) {
      if (is_excluded_exe(path)) {
        CloseHandle(process);
        drop(c);
        return;
      }
      source_from_path(c, path);
    }
    CloseHandle(process);
  }
  if (clip_has_private_key(c)) {
    drop(c);
    return;
  }
  if (captured_files) prepare_file_thumb(c);
  else prepare_image(c);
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
  HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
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
static HGLOBAL build_files_text_handle(Blob *files) {
  if (!files || files->size <= 1) return NULL;
  const char *p = (const char *)files->bytes;
  size_t left = (size_t)files->size;
  size_t total_wchars = 1;
  int count = 0;
  while (left > 0 && count < KB_MAX_FILES) {
    size_t slen = strnlen(p, left);
    if (slen == left) break;
    if (slen > 0) {
      int m = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p, (int)slen, NULL, 0);
      if (m > 0) {
        if (count > 0) total_wchars += 2;
        total_wchars += (size_t)m;
        ++count;
      }
    }
    p += slen + 1;
    left -= slen + 1;
  }
  if (!count) return NULL;
  HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, total_wchars * sizeof(wchar_t));
  if (!mem) return NULL;
  wchar_t *dst = GlobalLock(mem);
  if (!dst) { GlobalFree(mem); return NULL; }
  p = (const char *)files->bytes;
  left = (size_t)files->size;
  size_t pos = 0;
  int written = 0;
  while (left > 0 && written < count) {
    size_t slen = strnlen(p, left);
    if (slen == left) break;
    if (slen > 0) {
      int m = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p, (int)slen, NULL, 0);
      if (m > 0) {
        if (written > 0) { dst[pos++] = L'\r'; dst[pos++] = L'\n'; }
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p, (int)slen, dst + pos, m);
        pos += (size_t)m;
        ++written;
      }
    }
    p += slen + 1;
    left -= slen + 1;
  }
  dst[pos] = 0;
  GlobalUnlock(mem);
  return mem;
}

static HGLOBAL build_hdrop_handle(Blob *files) {
  if (!files || files->size <= 1) return NULL;
  const char *p = (const char *)files->bytes;
  size_t left = (size_t)files->size;
  size_t total_wchars = 1;
  int count = 0;
  while (left > 0 && count < KB_MAX_FILES) {
    size_t slen = strnlen(p, left);
    if (slen == left) break;
    if (slen > 0) {
      wchar_t *w = wide(p, (int)slen);
      if (w) {
        if (GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES) {
          total_wchars += wcslen(w) + 1;
          ++count;
        }
        free(w);
      }
    }
    p += slen + 1;
    left -= slen + 1;
  }
  if (!count) return NULL;
  size_t bytes = sizeof(DROPFILES) + total_wchars * sizeof(wchar_t);
  HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
  if (!mem) return NULL;
  BYTE *dst = GlobalLock(mem);
  if (!dst) { GlobalFree(mem); return NULL; }
  DROPFILES *df = (DROPFILES *)dst;
  df->pFiles = sizeof(DROPFILES);
  df->fWide = TRUE;
  wchar_t *out = (wchar_t *)(dst + sizeof(DROPFILES));
  p = (const char *)files->bytes;
  left = (size_t)files->size;
  int written = 0;
  while (left > 0 && written < count) {
    size_t slen = strnlen(p, left);
    if (slen == left) break;
    if (slen > 0) {
      wchar_t *w = wide(p, (int)slen);
      if (w) {
        if (GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES) {
          size_t wl = wcslen(w);
          memcpy(out, w, (wl + 1) * sizeof(wchar_t));
          out += wl + 1;
          ++written;
        }
        free(w);
      }
    }
    p += slen + 1;
    left -= slen + 1;
  }
  *out = 0;
  GlobalUnlock(mem);
  return mem;
}

static int restore(Clip *c, int plain, int paste, Target before) {
  if (!c || (plain && !c->parts[KB_FMT_TEXT] && !c->parts[KB_FMT_FILES]) || !ensure_listener()) return 0;
  HGLOBAL copies[KB_FMT_FORMATS] = {0};
  HGLOBAL marker = transferable("1", 2);
  int ok = 0;
  if (!marker) return 0;
  if (c->parts[KB_FMT_FILES]) {
    if (plain) {
      copies[KB_FMT_TEXT] = build_files_text_handle(c->parts[KB_FMT_FILES]);
      if (!copies[KB_FMT_TEXT]) goto done;
    } else {
      copies[KB_FMT_FILES] = build_hdrop_handle(c->parts[KB_FMT_FILES]);
      if (!copies[KB_FMT_FILES]) goto done;
    }
  } else {
    for (int i = 0; i < KB_FMT_V1_FORMATS; ++i) {
      Blob *part = c->parts[i];
      if (!part || (plain && i != KB_FMT_TEXT)) continue;
      copies[i] = transfer_data(part->bytes, part->size, i == KB_FMT_BITMAP ? c->dib_bytes : 0);
      if (!copies[i]) goto done;
    }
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

int kb_put_ticket(int ticket_id, int plain, int paste) {
  Target before = target;
  cancel_paste();
  Clip *c = take_prepared_ticket(ticket_id);
  int result = c ? restore(c, plain, paste, before) : 0;
  drop(c);
  return result;
}

Blob *kb_encode_text_payload(const char *s, int n) {
  if (!s || n <= 0 || n > KB_MAX_ENTRY || memchr(s, 0, n)) return NULL;
  wchar_t *text = wide(s, n);
  if (!text) return NULL;
  Clip *c = new_clip(NULL);
  Blob *out = (c && add_part(c, KB_FMT_TEXT, text, (wcslen(text) + 1) * sizeof(wchar_t)))
              ? serialize_payload(c) : NULL;
  free(text);
  drop(c);
  return out;
}

Blob *kb_decode_text_payload(const unsigned char *payload, int n) {
  if (!payload || n <= 0) return NULL;
  Clip *c = deserialize_payload(payload, (size_t)n, NULL, 0);
  Blob *out = NULL;
  if (c && c->parts[KB_FMT_TEXT] && c->parts[KB_FMT_TEXT]->size >= (int)sizeof(wchar_t)) {
    const wchar_t *w = (const wchar_t *)c->parts[KB_FMT_TEXT]->bytes;
    size_t bound = (size_t)c->parts[KB_FMT_TEXT]->size / sizeof(wchar_t);
    if (wcsnlen(w, bound) < bound) {
      char *u = utf8(w);
      if (u) {
        size_t len = strlen(u);
        if (len > 0) out = blob(u, len);
        free(u);
      }
    }
  }
  drop(c);
  return out;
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

// The shell owns the modal confirmation and cancellation. Keep the shared
// launch/icon worker available while the dialog is open.
static DWORD WINAPI empty_trash_worker(void *arg) {
  (void)arg;
  HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
  SHEmptyRecycleBinW(NULL, NULL, 0);
  if (SUCCEEDED(hr)) CoUninitialize();
  return 0;
}

static int open_known_folder(int which) {
  HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
  wchar_t *path = kb_known_folder_path(which);
  INT_PTR result = path ? (INT_PTR)ShellExecuteW(NULL, L"open", path, NULL, NULL, SW_SHOWNORMAL) : 0;
  free(path);
  if (SUCCEEDED(hr)) CoUninitialize();
  return result > 32;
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
  if (n == 14 && !memcmp(action, "open-downloads", 14)) return open_known_folder(0);
  if (n == 12 && !memcmp(action, "open-desktop", 12)) return open_known_folder(1);
  return 0;
}

static int write_all_file(const wchar_t *path, const void *a, size_t na, const void *b, size_t nb) {
  HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  if (f == INVALID_HANDLE_VALUE) return 0;
  int ok = 1;
  DWORD written = 0;
  if (na && (!WriteFile(f, a, (DWORD)na, &written, NULL) || written != (DWORD)na)) ok = 0;
  if (ok && nb && (!WriteFile(f, b, (DWORD)nb, &written, NULL) || written != (DWORD)nb)) ok = 0;
  CloseHandle(f);
  if (!ok) DeleteFileW(path);
  return ok;
}

static int write_clip_image(Clip *c, wchar_t *out_path, size_t cap) {
  if (!c || !out_path || cap < MAX_PATH) return 0;
  wchar_t temp[MAX_PATH];
  DWORD n = GetTempPathW(MAX_PATH, temp);
  if (!n || n >= MAX_PATH) return 0;
  if (c->parts[KB_FMT_PNG]) {
    wchar_t name[64];
    swprintf(name, 64, L"kitebar-clip-%d.png", c->id);
    wchar_t *full = join(temp, name);
    if (!full) return 0;
    int ok = wcslen(full) < cap && write_all_file(full, c->parts[KB_FMT_PNG]->bytes, (size_t)c->parts[KB_FMT_PNG]->size, NULL, 0);
    if (ok) wcscpy_s(out_path, cap, full);
    free(full);
    return ok;
  }
  if (c->parts[KB_FMT_BITMAP]) {
    Blob *src = c->parts[KB_FMT_BITMAP];
    Blob *unpacked = NULL;
    if (c->dib_bytes > 0) {
      if (c->dib_bytes > KB_MAX_HISTORY) return 0;
      unpacked = malloc(sizeof(Blob) + c->dib_bytes);
      if (!unpacked) return 0;
      DECOMPRESSOR_HANDLE decoder;
      SIZE_T used = 0;
      int ok = CreateDecompressor(COMPRESS_ALGORITHM_XPRESS, NULL, &decoder);
      if (ok) {
        ok = Decompress(decoder, src->bytes, (SIZE_T)src->size, unpacked->bytes, c->dib_bytes, &used) &&
             used == c->dib_bytes;
        CloseDecompressor(decoder);
      }
      if (!ok) {
        free(unpacked);
        return 0;
      }
      unpacked->size = (int)c->dib_bytes;
      src = unpacked;
    }
    DWORD offset = dib_offset(src, NULL);
    int ok = 0;
    if (offset) {
      BITMAPFILEHEADER header = {0};
      header.bfType = 0x4d42;
      header.bfSize = (DWORD)(sizeof(header) + (size_t)src->size);
      header.bfOffBits = (DWORD)sizeof(header) + offset;
      wchar_t name[64];
      swprintf(name, 64, L"kitebar-clip-%d.bmp", c->id);
      wchar_t *full = join(temp, name);
      if (full) {
        ok = wcslen(full) < cap && write_all_file(full, &header, sizeof(header), src->bytes, (size_t)src->size);
        if (ok) wcscpy_s(out_path, cap, full);
        free(full);
      }
    }
    free(unpacked);
    return ok;
  }
  if (c->thumb) {
    wchar_t name[64];
    swprintf(name, 64, L"kitebar-clip-%d.png", c->id);
    wchar_t *full = join(temp, name);
    if (!full) return 0;
    int ok = wcslen(full) < cap && write_all_file(full, c->thumb->bytes, (size_t)c->thumb->size, NULL, 0);
    if (ok) wcscpy_s(out_path, cap, full);
    free(full);
    return ok;
  }
  return 0;
}

int kb_open_clip_image(int id) {
  Clip *c = acquire_clip(id);
  if (!c) return 0;
  wchar_t path[MAX_PATH] = {0};
  int wrote = write_clip_image(c, path, MAX_PATH);
  release_clip(c);
  if (!wrote) return 0;
  HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
  INT_PTR result = (INT_PTR)ShellExecuteW(NULL, L"open", path, NULL, NULL, SW_SHOWNORMAL);
  if (SUCCEEDED(hr)) CoUninitialize();
  return result > 32 ? 1 : 0;
}

int kb_open_clip_payload(int clip_id, const unsigned char *payload, int n, const unsigned char *thumb, int tn) {
  if (!payload || n <= 0) return 0;
  Clip *c = deserialize_payload(payload, (size_t)n, thumb, tn > 0 ? (size_t)tn : 0);
  if (!c) return 0;
  c->id = clip_id > 0 ? clip_id : 1;
  wchar_t path[MAX_PATH] = {0};
  int wrote = write_clip_image(c, path, MAX_PATH);
  drop(c);
  if (!wrote) return 0;
  HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
  INT_PTR result = (INT_PTR)ShellExecuteW(NULL, L"open", path, NULL, NULL, SW_SHOWNORMAL);
  if (SUCCEEDED(hr)) CoUninitialize();
  return result > 32 ? 1 : 0;
}

// ---------------------------------------------------------------------------------------------------------------
// Offline image OCR via WinRT Windows.Media.Ocr.OcrEngine (dynamically loaded combase.dll, pure C COM ABI).

typedef void *KbHString;
typedef struct {
  union {
    void *reserved1;
#ifdef _WIN64
    char reserved2[24];
#else
    char reserved2[20];
#endif
  } u;
} KbHStringHeader;

typedef HRESULT (WINAPI *KbRoInitFn)(int);
typedef void (WINAPI *KbRoUninitFn)(void);
typedef HRESULT (WINAPI *KbRoGetFactoryFn)(KbHString, const IID *, void **);
typedef HRESULT (WINAPI *KbWinStrRefFn)(const wchar_t *, UINT32, KbHStringHeader *, KbHString *);
typedef const wchar_t *(WINAPI *KbWinStrRawFn)(KbHString, UINT32 *);
typedef HRESULT (WINAPI *KbWinStrDelFn)(KbHString);

typedef struct {
  HRESULT (STDMETHODCALLTYPE *QueryInterface)(void *, const IID *, void **);
  ULONG (STDMETHODCALLTYPE *AddRef)(void *);
  ULONG (STDMETHODCALLTYPE *Release)(void *);
  HRESULT (STDMETHODCALLTYPE *GetIids)(void *, ULONG *, IID **);
  HRESULT (STDMETHODCALLTYPE *GetRuntimeClassName)(void *, KbHString *);
  HRESULT (STDMETHODCALLTYPE *GetTrustLevel)(void *, int *);
} KbInspVtbl;

typedef struct {
  KbInspVtbl base;
  HRESULT (STDMETHODCALLTYPE *Create)(void *, UINT32, void **);
} KbBufFactoryVtbl;

typedef struct {
  KbInspVtbl base;
  HRESULT (STDMETHODCALLTYPE *get_Capacity)(void *, UINT32 *);
  HRESULT (STDMETHODCALLTYPE *get_Length)(void *, UINT32 *);
  HRESULT (STDMETHODCALLTYPE *put_Length)(void *, UINT32);
} KbBufVtbl;

typedef struct {
  HRESULT (STDMETHODCALLTYPE *QueryInterface)(void *, const IID *, void **);
  ULONG (STDMETHODCALLTYPE *AddRef)(void *);
  ULONG (STDMETHODCALLTYPE *Release)(void *);
  HRESULT (STDMETHODCALLTYPE *Buffer)(void *, BYTE **);
} KbBufByteAccessVtbl;

typedef struct {
  KbInspVtbl base;
  void *Copy;
  void *Convert;
  void *ConvertWithAlpha;
  HRESULT (STDMETHODCALLTYPE *CreateCopyFromBuffer)(void *, void *, int32_t, int32_t, int32_t, void **);
  HRESULT (STDMETHODCALLTYPE *CreateCopyWithAlphaFromBuffer)(void *, void *, int32_t, int32_t, int32_t, int32_t, void **);
} KbSwBmpStaticsVtbl;

typedef struct {
  KbInspVtbl base;
  HRESULT (STDMETHODCALLTYPE *get_MaxImageDimension)(void *, UINT32 *);
  HRESULT (STDMETHODCALLTYPE *get_AvailableRecognizerLanguages)(void *, void **);
  void *IsLanguageSupported;
  HRESULT (STDMETHODCALLTYPE *TryCreateFromLanguage)(void *, void *, void **);
  HRESULT (STDMETHODCALLTYPE *TryCreateFromUserProfileLanguages)(void *, void **);
} KbOcrStaticsVtbl;

typedef struct {
  KbInspVtbl base;
  HRESULT (STDMETHODCALLTYPE *GetAt)(void *, UINT32, void **);
  HRESULT (STDMETHODCALLTYPE *get_Size)(void *, UINT32 *);
} KbVecViewVtbl;

typedef struct {
  KbInspVtbl base;
  HRESULT (STDMETHODCALLTYPE *GetAt)(void *, UINT32, KbHString *);
  HRESULT (STDMETHODCALLTYPE *get_Size)(void *, UINT32 *);
} KbVecViewHStrVtbl;

typedef struct {
  KbInspVtbl base;
  HRESULT (STDMETHODCALLTYPE *get_LanguageTag)(void *, KbHString *);
} KbLangVtbl;

typedef struct {
  KbInspVtbl base;
  void *get_Calendars;
  void *get_Clocks;
  void *get_Currencies;
  HRESULT (STDMETHODCALLTYPE *get_Languages)(void *, void **);
} KbGlobPrefStaticsVtbl;

typedef struct {
  KbInspVtbl base;
  HRESULT (STDMETHODCALLTYPE *RecognizeAsync)(void *, void *, void **);
  void *get_RecognizerLanguage;
} KbOcrEngineVtbl;

typedef struct {
  KbInspVtbl base;
  HRESULT (STDMETHODCALLTYPE *get_Id)(void *, UINT32 *);
  HRESULT (STDMETHODCALLTYPE *get_Status)(void *, int32_t *);
  HRESULT (STDMETHODCALLTYPE *get_ErrorCode)(void *, HRESULT *);
  HRESULT (STDMETHODCALLTYPE *Cancel)(void *);
  HRESULT (STDMETHODCALLTYPE *Close)(void *);
} KbAsyncInfoVtbl;

typedef struct {
  KbInspVtbl base;
  void *put_Completed;
  void *get_Completed;
  HRESULT (STDMETHODCALLTYPE *GetResults)(void *, void **);
} KbAsyncOpVtbl;

typedef struct {
  KbInspVtbl base;
  HRESULT (STDMETHODCALLTYPE *get_Lines)(void *, void **);
  void *get_TextAngle;
  HRESULT (STDMETHODCALLTYPE *get_Text)(void *, KbHString *);
} KbOcrResultVtbl;

typedef struct {
  KbInspVtbl base;
  void *get_Words;
  HRESULT (STDMETHODCALLTYPE *get_Text)(void *, KbHString *);
} KbOcrLineVtbl;

static void kb_com_release(void *p) {
  if (p) (*(KbInspVtbl **)p)->Release(p);
}

static int is_cjk_wchar(wchar_t c) {
  return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFFEF);
}

// Windows.Media.Ocr inserts spaces between every CJK character ("剪 贴 板");
// collapse a space only when both neighbors are CJK so English words stay intact.
static size_t compact_cjk_spaces(const wchar_t *src, size_t n, wchar_t *dst, size_t cap) {
  size_t out = 0;
  for (size_t i = 0; i < n && out + 1 < cap; ++i) {
    wchar_t ch = src[i];
    if (ch == L' ' && out > 0 && is_cjk_wchar(dst[out - 1]) && i + 1 < n && is_cjk_wchar(src[i + 1])) {
      continue;
    }
    dst[out++] = ch;
  }
  dst[out] = 0;
  return out;
}

static IWICBitmapFrameDecode *decode_clip_for_ocr(IWICImagingFactory *wic, Clip *c) {
  if (!wic || !c) return NULL;
  if (c->parts[KB_FMT_PNG]) {
    IWICBitmapFrameDecode *f = decode(wic, c->parts[KB_FMT_PNG], 0);
    if (f) return f;
  }
  if (c->parts[KB_FMT_BITMAP]) {
    Blob *src = c->parts[KB_FMT_BITMAP];
    Blob *unpacked = NULL;
    if (c->dib_bytes > 0) {
      if (c->dib_bytes > KB_MAX_HISTORY) return NULL;
      unpacked = malloc(sizeof(Blob) + (size_t)c->dib_bytes);
      if (!unpacked) return NULL;
      DECOMPRESSOR_HANDLE decoder;
      SIZE_T used = 0;
      int ok = CreateDecompressor(COMPRESS_ALGORITHM_XPRESS, NULL, &decoder);
      if (ok) {
        ok = Decompress(decoder, src->bytes, (SIZE_T)src->size, unpacked->bytes, (SIZE_T)c->dib_bytes, &used) &&
             used == (SIZE_T)c->dib_bytes;
        CloseDecompressor(decoder);
      }
      if (!ok) {
        free(unpacked);
        return NULL;
      }
      unpacked->size = c->dib_bytes;
      src = unpacked;
    }
    IWICBitmapFrameDecode *f = decode(wic, src, 1);
    free(unpacked);
    if (f) return f;
  }
  if (c->thumb) return decode(wic, c->thumb, 0);
  return NULL;
}

static int ocr_diag_step;
static int32_t ocr_diag_status;
static HRESULT ocr_diag_hr;

static int cjk_lang_group(const wchar_t *tag) {
  if (!tag || !tag[0]) return 0;
  if (!_wcsnicmp(tag, L"zh-Hans", 7) || !_wcsnicmp(tag, L"zh-CN", 5) || !_wcsnicmp(tag, L"zh-SG", 5) ||
      !_wcsicmp(tag, L"zh")) return 1;
  if (!_wcsnicmp(tag, L"zh-Hant", 7) || !_wcsnicmp(tag, L"zh-TW", 5) || !_wcsnicmp(tag, L"zh-HK", 5) ||
      !_wcsnicmp(tag, L"zh-MO", 5)) return 2;
  if (!_wcsnicmp(tag, L"ja", 2) && (tag[2] == 0 || tag[2] == L'-')) return 3;
  if (!_wcsnicmp(tag, L"ko", 2) && (tag[2] == 0 || tag[2] == L'-')) return 4;
  return 0;
}

static void *pick_cjk_ocr_engine(void *ocr_statics, void *avail, KbRoGetFactoryFn ro_factory,
                                 KbWinStrRefFn str_ref, KbWinStrRawFn str_raw, KbWinStrDelFn str_del) {
  static const IID iid_glob = {0x01BF4326, 0xED37, 0x4E96, {0xB0,0xE9,0xC1,0x34,0x0D,0x1E,0xA1,0x58}};
  if (!ocr_statics || !avail) return NULL;
  UINT32 navail = 0;
  if (FAILED((*(KbVecViewVtbl **)avail)->get_Size(avail, &navail)) || !navail) return NULL;

  KbHStringHeader hdr;
  KbHString hname = NULL;
  const wchar_t cls[] = L"Windows.System.UserProfile.GlobalizationPreferences";
  void *glob = NULL, *ulangs = NULL, *engine = NULL;
  if (FAILED(str_ref(cls, (UINT32)(sizeof(cls) / sizeof(wchar_t) - 1), &hdr, &hname)) ||
      FAILED(ro_factory(hname, &iid_glob, &glob)) || !glob) return NULL;
  if (SUCCEEDED((*(KbGlobPrefStaticsVtbl **)glob)->get_Languages(glob, &ulangs)) && ulangs) {
    UINT32 nu = 0;
    if (SUCCEEDED((*(KbVecViewHStrVtbl **)ulangs)->get_Size(ulangs, &nu))) {
      for (UINT32 u = 0; u < nu && !engine; ++u) {
        KbHString hu = NULL;
        if (FAILED((*(KbVecViewHStrVtbl **)ulangs)->GetAt(ulangs, u, &hu)) || !hu) continue;
        UINT32 ulen = 0;
        int want = cjk_lang_group(str_raw(hu, &ulen));
        str_del(hu);
        if (!want) continue;
        for (UINT32 a = 0; a < navail && !engine; ++a) {
          void *lang = NULL;
          if (FAILED((*(KbVecViewVtbl **)avail)->GetAt(avail, a, &lang)) || !lang) continue;
          KbHString ha = NULL;
          if (SUCCEEDED((*(KbLangVtbl **)lang)->get_LanguageTag(lang, &ha)) && ha) {
            UINT32 alen = 0;
            if (cjk_lang_group(str_raw(ha, &alen)) == want) {
              (*(KbOcrStaticsVtbl **)ocr_statics)->TryCreateFromLanguage(ocr_statics, lang, &engine);
            }
            str_del(ha);
          }
          kb_com_release(lang);
        }
      }
    }
    kb_com_release(ulangs);
  }
  kb_com_release(glob);
  return engine;
}

static Blob *ocr_clip(Clip *c) {
  static const IID iid_buf_factory = {0x71AF914D, 0xC10F, 0x484B, {0xBC,0x50,0x14,0xBC,0x62,0x3B,0x3A,0x27}};
  static const IID iid_buf_bytes   = {0x905A0FEF, 0xBC53, 0x11DF, {0x8C,0x49,0x00,0x1E,0x4F,0xC6,0x86,0xDA}};
  static const IID iid_sw_statics  = {0xDF0385DB, 0x672F, 0x4A9D, {0x80,0x6E,0xC2,0x44,0x2F,0x34,0x3E,0x86}};
  static const IID iid_ocr_statics = {0x5BFFA85A, 0x3384, 0x3540, {0x99,0x40,0x69,0x91,0x20,0xD4,0x28,0xA8}};
  static const IID iid_async_info  = {0x00000036, 0x0000, 0x0000, {0xC0,0x00,0x00,0x00,0x00,0x00,0x00,0x46}};

  ocr_diag_step = 0;
  ocr_diag_status = 0;
  ocr_diag_hr = S_OK;
  if (!c) return NULL;
  HMODULE combase = LoadLibraryW(L"combase.dll");
  if (!combase) { ocr_diag_step = 1; return NULL; }
  KbRoInitFn ro_init = (KbRoInitFn)(void *)GetProcAddress(combase, "RoInitialize");
  KbRoUninitFn ro_uninit = (KbRoUninitFn)(void *)GetProcAddress(combase, "RoUninitialize");
  KbRoGetFactoryFn ro_factory = (KbRoGetFactoryFn)(void *)GetProcAddress(combase, "RoGetActivationFactory");
  KbWinStrRefFn str_ref = (KbWinStrRefFn)(void *)GetProcAddress(combase, "WindowsCreateStringReference");
  KbWinStrRawFn str_raw = (KbWinStrRawFn)(void *)GetProcAddress(combase, "WindowsGetStringRawBuffer");
  KbWinStrDelFn str_del = (KbWinStrDelFn)(void *)GetProcAddress(combase, "WindowsDeleteString");
  if (!ro_init || !ro_uninit || !ro_factory || !str_ref || !str_raw || !str_del) {
    ocr_diag_step = 2;
    FreeLibrary(combase);
    return NULL;
  }

  HRESULT ro_hr = ro_init(1 /* RO_INIT_MULTITHREADED */);
  if (ro_hr == RPC_E_CHANGED_MODE) ro_hr = ro_init(0 /* RO_INIT_SINGLETHREADED */);
  int need_uninit = SUCCEEDED(ro_hr);
  Blob *out_blob = NULL;

  void *ocr_statics = NULL, *engine = NULL, *buf_factory = NULL, *ibuf = NULL;
  void *byte_access = NULL, *sw_statics = NULL, *sw_bmp = NULL, *async_op = NULL;
  void *async_info = NULL, *ocr_res = NULL, *lines = NULL;
  IWICImagingFactory *wic = NULL;
  IWICBitmapFrameDecode *frame = NULL;
  IWICBitmapScaler *scaler = NULL;
  IWICFormatConverter *conv = NULL;

  KbHStringHeader hdr;
  KbHString hname = NULL;
  ocr_diag_step = 3;
  if (FAILED(ocr_diag_hr = str_ref(L"Windows.Media.Ocr.OcrEngine", 27, &hdr, &hname)) ||
      FAILED(ocr_diag_hr = ro_factory(hname, &iid_ocr_statics, &ocr_statics)) || !ocr_statics) goto cleanup;

  UINT32 max_dim = 2048;
  (*(KbOcrStaticsVtbl **)ocr_statics)->get_MaxImageDimension(ocr_statics, &max_dim);
  if (max_dim == 0 || max_dim > 2048) max_dim = 2048;

  ocr_diag_step = 4;
  void *langs = NULL;
  if (SUCCEEDED((*(KbOcrStaticsVtbl **)ocr_statics)->get_AvailableRecognizerLanguages(ocr_statics, &langs)) && langs) {
    // Prefer a CJK engine in the user's preferred languages since Windows CJK OCR recognizes both CJK and Latin,
    // whereas en-US on English-UI Windows with Chinese installed drops all Chinese text.
    engine = pick_cjk_ocr_engine(ocr_statics, langs, ro_factory, str_ref, str_raw, str_del);
  }
  if (!engine) {
    ocr_diag_hr = (*(KbOcrStaticsVtbl **)ocr_statics)->TryCreateFromUserProfileLanguages(ocr_statics, &engine);
  }
  if (!engine && langs) {
    UINT32 nlangs = 0;
    if (SUCCEEDED((*(KbVecViewVtbl **)langs)->get_Size(langs, &nlangs))) {
      for (UINT32 i = 0; i < nlangs && !engine; ++i) {
        void *lang = NULL;
        if (SUCCEEDED((*(KbVecViewVtbl **)langs)->GetAt(langs, i, &lang)) && lang) {
          (*(KbOcrStaticsVtbl **)ocr_statics)->TryCreateFromLanguage(ocr_statics, lang, &engine);
          kb_com_release(lang);
        }
      }
    }
  }
  kb_com_release(langs);
  if (!engine) goto cleanup;

  ocr_diag_step = 5;
  wic = factory();
  int from_png = c->parts[KB_FMT_PNG] != NULL || (!c->parts[KB_FMT_BITMAP] && c->thumb != NULL);
  frame = decode_clip_for_ocr(wic, c);
  if (!frame) goto cleanup;

  UINT w = 0, h = 0;
  ocr_diag_step = 6;
  if (FAILED(ocr_diag_hr = IWICBitmapFrameDecode_GetSize(frame, &w, &h)) || !w || !h) goto cleanup;
  IWICBitmapSource *src = (IWICBitmapSource *)frame;
  UINT tw = w, th = h;
  if (w > max_dim || h > max_dim) {
    if (w >= h) { tw = max_dim; th = (UINT)(((uint64_t)h * max_dim + w / 2) / w); }
    else { th = max_dim; tw = (UINT)(((uint64_t)w * max_dim + h / 2) / h); }
    if (!tw) tw = 1;
    if (!th) th = 1;
    if (FAILED(ocr_diag_hr = IWICImagingFactory_CreateBitmapScaler(wic, &scaler)) ||
        FAILED(ocr_diag_hr = IWICBitmapScaler_Initialize(scaler, src, tw, th, WICBitmapInterpolationModeFant))) goto cleanup;
    src = (IWICBitmapSource *)scaler;
  }
  ocr_diag_step = 7;
  const WICPixelFormatGUID *pix_fmt = from_png ? &GUID_WICPixelFormat32bppPBGRA : &GUID_WICPixelFormat32bppBGR;
  if (FAILED(ocr_diag_hr = IWICImagingFactory_CreateFormatConverter(wic, &conv)) ||
      FAILED(ocr_diag_hr = IWICFormatConverter_Initialize(conv, src, pix_fmt,
                                                          WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom))) goto cleanup;

  uint64_t byte_len64 = (uint64_t)tw * (uint64_t)th * 4ULL;
  if (byte_len64 == 0 || byte_len64 > (32ULL << 20)) goto cleanup;
  UINT32 byte_len = (UINT32)byte_len64;

  ocr_diag_step = 8;
  if (FAILED(ocr_diag_hr = str_ref(L"Windows.Storage.Streams.Buffer", 30, &hdr, &hname)) ||
      FAILED(ocr_diag_hr = ro_factory(hname, &iid_buf_factory, &buf_factory)) || !buf_factory) goto cleanup;
  if (FAILED(ocr_diag_hr = (*(KbBufFactoryVtbl **)buf_factory)->Create(buf_factory, byte_len, &ibuf)) || !ibuf) goto cleanup;
  if (FAILED(ocr_diag_hr = (*(KbInspVtbl **)ibuf)->QueryInterface(ibuf, &iid_buf_bytes, &byte_access)) || !byte_access) goto cleanup;

  BYTE *dst_pixels = NULL;
  ocr_diag_step = 9;
  if (FAILED(ocr_diag_hr = (*(KbBufByteAccessVtbl **)byte_access)->Buffer(byte_access, &dst_pixels)) || !dst_pixels) goto cleanup;
  if (FAILED(ocr_diag_hr = IWICBitmapSource_CopyPixels((IWICBitmapSource *)conv, NULL, tw * 4, byte_len, dst_pixels))) goto cleanup;
  // Composite premultiplied PNG over white or force opaque alpha on GDI DIBs so OcrEngine never sees alpha=0 pixels.
  if (from_png) {
    for (UINT32 i = 0; i + 3 < byte_len; i += 4) {
      unsigned inv = 255u - (unsigned)dst_pixels[i + 3];
      unsigned b = (unsigned)dst_pixels[i] + inv;
      unsigned g = (unsigned)dst_pixels[i + 1] + inv;
      unsigned r = (unsigned)dst_pixels[i + 2] + inv;
      dst_pixels[i] = (BYTE)(b > 255u ? 255u : b);
      dst_pixels[i + 1] = (BYTE)(g > 255u ? 255u : g);
      dst_pixels[i + 2] = (BYTE)(r > 255u ? 255u : r);
      dst_pixels[i + 3] = 255u;
    }
  } else {
    for (UINT32 i = 3; i < byte_len; i += 4) dst_pixels[i] = 255u;
  }
  if (FAILED(ocr_diag_hr = (*(KbBufVtbl **)ibuf)->put_Length(ibuf, byte_len))) goto cleanup;

  ocr_diag_step = 10;
  if (FAILED(ocr_diag_hr = str_ref(L"Windows.Graphics.Imaging.SoftwareBitmap", 39, &hdr, &hname)) ||
      FAILED(ocr_diag_hr = ro_factory(hname, &iid_sw_statics, &sw_statics)) || !sw_statics) goto cleanup;
  if (FAILED(ocr_diag_hr = (*(KbSwBmpStaticsVtbl **)sw_statics)->CreateCopyWithAlphaFromBuffer(
          sw_statics, ibuf, 87 /* Bgra8 */, (int32_t)tw, (int32_t)th, 2 /* Ignore */, &sw_bmp)) || !sw_bmp) goto cleanup;

  ocr_diag_step = 11;
  if (FAILED(ocr_diag_hr = (*(KbOcrEngineVtbl **)engine)->RecognizeAsync(engine, sw_bmp, &async_op)) || !async_op) goto cleanup;
  if (FAILED(ocr_diag_hr = (*(KbInspVtbl **)async_op)->QueryInterface(async_op, &iid_async_info, &async_info)) || !async_info) goto cleanup;

  int32_t status = 0;
  ocr_diag_step = 12;
  for (int tries = 0; tries < 2500; ++tries) {
    if (FAILED(ocr_diag_hr = (*(KbAsyncInfoVtbl **)async_info)->get_Status(async_info, &status)) || status != 0) break;
    SleepEx(2, FALSE);
  }
  ocr_diag_status = status;
  if (SUCCEEDED(ocr_diag_hr) && status != 1) {
    HRESULT err_hr = S_OK;
    if (SUCCEEDED((*(KbAsyncInfoVtbl **)async_info)->get_ErrorCode(async_info, &err_hr))) ocr_diag_hr = err_hr;
  }
  if (status == 1 && SUCCEEDED(ocr_diag_hr = (*(KbAsyncOpVtbl **)async_op)->GetResults(async_op, &ocr_res)) && ocr_res) {
    ocr_diag_step = 13;
    wchar_t acc[KB_MAX_TEXT + 2];
    size_t acc_len = 0;
    acc[0] = 0;
    if (SUCCEEDED((*(KbOcrResultVtbl **)ocr_res)->get_Lines(ocr_res, &lines)) && lines) {
      UINT32 nlines = 0;
      if (SUCCEEDED((*(KbVecViewVtbl **)lines)->get_Size(lines, &nlines))) {
        for (UINT32 i = 0; i < nlines && acc_len + 2 < KB_MAX_TEXT; ++i) {
          void *line = NULL;
          if (FAILED((*(KbVecViewVtbl **)lines)->GetAt(lines, i, &line)) || !line) continue;
          KbHString hline = NULL;
          if (SUCCEEDED((*(KbOcrLineVtbl **)line)->get_Text(line, &hline)) && hline) {
            UINT32 slen = 0;
            const wchar_t *raw = str_raw(hline, &slen);
            if (raw && slen > 0) {
              if (acc_len > 0 && acc_len + 2 < KB_MAX_TEXT) acc[acc_len++] = L'\n';
              acc_len += compact_cjk_spaces(raw, (size_t)slen, acc + acc_len, KB_MAX_TEXT - acc_len);
            }
            str_del(hline);
          }
          kb_com_release(line);
        }
      }
    }
    if (acc_len > 0) {
      char *u8 = utf8(acc);
      if (u8) {
        char bounded[KB_MAX_TEXT + 1] = {0};
        prefix(bounded, u8, KB_MAX_TEXT);
        size_t ulen = strlen(bounded);
        if (ulen > 0 && !is_private_key_block(bounded, ulen)) {
          out_blob = blob(bounded, ulen);
        }
        free(u8);
      }
    }
  }
  (*(KbAsyncInfoVtbl **)async_info)->Close(async_info);

cleanup:
  kb_com_release(lines);
  kb_com_release(ocr_res);
  kb_com_release(async_info);
  kb_com_release(async_op);
  kb_com_release(sw_bmp);
  kb_com_release(sw_statics);
  kb_com_release(byte_access);
  kb_com_release(ibuf);
  kb_com_release(buf_factory);
  kb_com_release(engine);
  kb_com_release(ocr_statics);
  if (conv) IWICFormatConverter_Release(conv);
  if (scaler) IWICBitmapScaler_Release(scaler);
  if (frame) IWICBitmapFrameDecode_Release(frame);
  if (wic) IWICImagingFactory_Release(wic);
  if (need_uninit) ro_uninit();
  FreeLibrary(combase);
  return out_blob;
}

Blob *kb_ocr_token(int token) {
  Clip *c = take_ocr_token(token);
  if (!c) return NULL;
  Blob *out = ocr_clip(c);
  drop(c);
  return out;
}

int64_t kb_payload_image_dims(const unsigned char *payload, int n) {
  if (!payload || n <= 0) return 0;
  Clip *c = deserialize_payload(payload, (size_t)n, NULL, 0);
  if (!c) return 0;
  HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
  IWICImagingFactory *wic = factory();
  IWICBitmapFrameDecode *frame = wic ? decode_clip_for_ocr(wic, c) : NULL;
  int64_t packed = 0;
  if (frame) {
    UINT w = 0, h = 0;
    if (SUCCEEDED(IWICBitmapFrameDecode_GetSize(frame, &w, &h)) && w > 0 && h > 0 &&
        w <= KB_MAX_PIXELS / h) {
      packed = ((int64_t)w << 32) | (int64_t)h;
    }
    IWICBitmapFrameDecode_Release(frame);
  }
  if (wic) IWICImagingFactory_Release(wic);
  if (SUCCEEDED(hr)) CoUninitialize();
  drop(c);
  return packed;
}

Blob *kb_normalize_image(const unsigned char *raw, int n, int max_px, int as_jpeg) {
  if (!raw || n <= 0 || n > (32 << 20) || max_px < 16 || max_px > 2048) return NULL;
  HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
  IWICImagingFactory *wic = factory();
  IWICStream *in_stream = NULL;
  IWICBitmapDecoder *decoder = NULL;
  IWICBitmapFrameDecode *frame = NULL;
  IWICBitmapScaler *scaler = NULL;
  IWICFormatConverter *conv = NULL;
  IWICBitmap *flat_bmp = NULL;
  IWICBitmapEncoder *encoder = NULL;
  IWICBitmapFrameEncode *out_frame = NULL;
  IStream *out_stream = NULL;
  unsigned char *px = NULL;
  Blob *res = NULL;
  if (!wic) goto done;
  if (FAILED(IWICImagingFactory_CreateStream(wic, &in_stream)) ||
      FAILED(IWICStream_InitializeFromMemory(in_stream, (BYTE *)raw, (DWORD)n)) ||
      FAILED(IWICImagingFactory_CreateDecoderFromStream(wic, (IStream *)in_stream, NULL,
                                                        WICDecodeMetadataCacheOnDemand, &decoder))) goto done;
  UINT fcount = 0;
  if (FAILED(IWICBitmapDecoder_GetFrameCount(decoder, &fcount)) || !fcount) goto done;
  UINT best_idx = 0;
  int64_t best_score = -1;
  UINT scan = fcount > 16 ? 16 : fcount;
  for (UINT i = 0; i < scan; ++i) {
    IWICBitmapFrameDecode *f = NULL;
    UINT fw = 0, fh = 0;
    if (SUCCEEDED(IWICBitmapDecoder_GetFrame(decoder, i, &f)) && f) {
      if (SUCCEEDED(IWICBitmapFrameDecode_GetSize(f, &fw, &fh)) && fw && fh && fw <= KB_MAX_PIXELS / fh) {
        UINT s = fw > fh ? fw : fh;
        int64_t score = s >= (UINT)max_px ? (200000000LL - (int64_t)s) : (100000000LL + (int64_t)s);
        if (score > best_score) { best_score = score; best_idx = i; }
      }
      IWICBitmapFrameDecode_Release(f);
    }
  }
  if (best_score < 0 || FAILED(IWICBitmapDecoder_GetFrame(decoder, best_idx, &frame)) || !frame) goto done;
  UINT w = 0, h = 0;
  if (FAILED(IWICBitmapFrameDecode_GetSize(frame, &w, &h)) || !w || !h || w > KB_MAX_PIXELS / h) goto done;
  IWICBitmapSource *src = (IWICBitmapSource *)frame;
  UINT side = w > h ? w : h;
  if (side > (UINT)max_px) {
    w = (UINT)(((uint64_t)w * (uint64_t)max_px + side / 2u) / side);
    h = (UINT)(((uint64_t)h * (uint64_t)max_px + side / 2u) / side);
    if (!w) w = 1;
    if (!h) h = 1;
    if (FAILED(IWICImagingFactory_CreateBitmapScaler(wic, &scaler)) ||
        FAILED(IWICBitmapScaler_Initialize(scaler, src, w, h, WICBitmapInterpolationModeFant))) goto done;
    src = (IWICBitmapSource *)scaler;
  }
  uint8_t flags = 0;
  size_t stride = (size_t)w * 4u;
  size_t buf_sz = stride * (size_t)h;
  if (!buf_sz || buf_sz > (16u << 20)) goto done;
  const WICPixelFormatGUID *pix_fmt = as_jpeg ? &GUID_WICPixelFormat32bppPBGRA : &GUID_WICPixelFormat32bppBGRA;
  if (FAILED(IWICImagingFactory_CreateFormatConverter(wic, &conv)) ||
      FAILED(IWICFormatConverter_Initialize(conv, src, pix_fmt,
                                            WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom))) goto done;
  px = malloc(buf_sz);
  if (!px || FAILED(IWICBitmapSource_CopyPixels((IWICBitmapSource *)conv, NULL, (UINT)stride, (UINT)buf_sz, px))) goto done;
  IWICBitmapSource *enc_src = (IWICBitmapSource *)conv;
  if (!as_jpeg) {
    flags = kb_detect_dark_glyph(px, (size_t)w * (size_t)h, 1, 0);
  } else {
    for (size_t i = 0; i + 3 < buf_sz; i += 4) {
      unsigned inv = 255u - (unsigned)px[i + 3];
      unsigned b = (unsigned)px[i] + inv;
      unsigned g = (unsigned)px[i + 1] + inv;
      unsigned r = (unsigned)px[i + 2] + inv;
      px[i] = (unsigned char)(b > 255u ? 255u : b);
      px[i + 1] = (unsigned char)(g > 255u ? 255u : g);
      px[i + 2] = (unsigned char)(r > 255u ? 255u : r);
      px[i + 3] = 255u;
    }
    if (FAILED(IWICImagingFactory_CreateBitmapFromMemory(wic, w, h, &GUID_WICPixelFormat32bppBGR,
                                                         (UINT)stride, (UINT)buf_sz, px, &flat_bmp)) || !flat_bmp) goto done;
    enc_src = (IWICBitmapSource *)flat_bmp;
  }
  const GUID *fmt_guid = as_jpeg ? &GUID_ContainerFormatJpeg : &GUID_ContainerFormatPng;
  if (FAILED(CreateStreamOnHGlobal(NULL, TRUE, &out_stream)) ||
      FAILED(IWICImagingFactory_CreateEncoder(wic, fmt_guid, NULL, &encoder)) ||
      FAILED(IWICBitmapEncoder_Initialize(encoder, out_stream, WICBitmapEncoderNoCache)) ||
      FAILED(IWICBitmapEncoder_CreateNewFrame(encoder, &out_frame, NULL)) ||
      FAILED(IWICBitmapFrameEncode_Initialize(out_frame, NULL)) ||
      FAILED(IWICBitmapFrameEncode_SetSize(out_frame, w, h)) ||
      FAILED(IWICBitmapFrameEncode_WriteSource(out_frame, enc_src, NULL)) ||
      FAILED(IWICBitmapFrameEncode_Commit(out_frame)) ||
      FAILED(IWICBitmapEncoder_Commit(encoder))) goto done;
  HGLOBAL mem = NULL;
  STATSTG info;
  if (SUCCEEDED(IStream_Stat(out_stream, &info, STATFLAG_NONAME)) &&
      info.cbSize.QuadPart > 0 && info.cbSize.QuadPart <= KB_MAX_PREVIEW &&
      SUCCEEDED(GetHGlobalFromStream(out_stream, &mem))) {
    void *bytes = GlobalLock(mem);
    if (bytes) {
      res = kb_pack_normalized_image((uint32_t)w, (uint32_t)h, flags, bytes, (size_t)info.cbSize.LowPart);
      GlobalUnlock(mem);
    }
  }
done:
  free(px);
  if (out_frame) IWICBitmapFrameEncode_Release(out_frame);
  if (encoder) IWICBitmapEncoder_Release(encoder);
  if (out_stream) IStream_Release(out_stream);
  if (flat_bmp) IWICBitmap_Release(flat_bmp);
  if (conv) IWICFormatConverter_Release(conv);
  if (scaler) IWICBitmapScaler_Release(scaler);
  if (frame) IWICBitmapFrameDecode_Release(frame);
  if (decoder) IWICBitmapDecoder_Release(decoder);
  if (in_stream) IWICStream_Release(in_stream);
  if (wic) IWICImagingFactory_Release(wic);
  if (SUCCEEDED(hr)) CoUninitialize();
  return res;
}

// Kitebar 0.1.1-0.1.3 kept its own "Kitebar" Run value; the host now owns Run\<app id>.
// Delete the old value once and say whether it named a command.
static int take_run_value(const wchar_t *subkey) {
  HKEY key = NULL;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key) != ERROR_SUCCESS) return 0;
  DWORD type = 0, bytes = 0;
  LONG rc = RegQueryValueExW(key, L"Kitebar", NULL, &type, NULL, &bytes);
  int found = rc == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && bytes > sizeof(wchar_t);
  if (rc == ERROR_SUCCESS) RegDeleteValueW(key, L"Kitebar");
  RegCloseKey(key);
  return found;
}

int kb_take_legacy_run_entry(void) { return take_run_value(L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"); }

typedef UINT(WINAPI *KbGetDpiForWindowFn)(HWND);

static double kb_window_scale(HWND hwnd) {
  static KbGetDpiForWindowFn fn = NULL;
  static int tried = 0;
  if (!tried) {
    tried = 1;
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (u32) fn = (KbGetDpiForWindowFn)(void *)GetProcAddress(u32, "GetDpiForWindow");
  }
  UINT dpi = (fn && hwnd) ? fn(hwnd) : 96u;
  return dpi >= 48u ? (double)dpi / 96.0 : 1.0;
}

typedef struct {
  int min_w;
  int min_h;
  HWND best;
  int best_vis;
} KbPanelFind;

static BOOL CALLBACK kb_find_panel_cb(HWND hwnd, LPARAM lp) {
  KbPanelFind *f = (KbPanelFind *)lp;
  wchar_t title[32];
  int n = GetWindowTextW(hwnd, title, 32);
  if (n != 7 || wcsncmp(title, L"Kitebar", 7) != 0) return TRUE;
  RECT wr;
  if (!GetWindowRect(hwnd, &wr)) return TRUE;
  double sc = kb_window_scale(hwnd);
  int lw = (int)((double)(wr.right - wr.left) / sc + 0.5);
  int lh = (int)((double)(wr.bottom - wr.top) / sc + 0.5);
  if (lw < f->min_w || lh < f->min_h) return TRUE;
  int vis = IsWindowVisible(hwnd) ? 1 : 0;
  if (!f->best || (vis && !f->best_vis)) {
    f->best = hwnd;
    f->best_vis = vis;
  }
  return TRUE;
}

static void kb_put_i64_le(unsigned char *p, int64_t v) {
  uint64_t u = (uint64_t)v;
  for (int i = 0; i < 8; ++i) p[i] = (unsigned char)((u >> (i * 8)) & 0xffu);
}

static int64_t kb_round_16(double v) {
  double s = v * 16.0;
  return (int64_t)(s >= 0.0 ? s + 0.5 : s - 0.5);
}

Blob *kb_panel_backdrop_geom(int pad_l, int pad_t, int min_w, int min_h) {
  KbPanelFind f = {min_w, min_h, NULL, 0};
  EnumThreadWindows(GetCurrentThreadId(), kb_find_panel_cb, (LPARAM)&f);
  if (!f.best) return NULL;
  RECT wr;
  if (!GetWindowRect(f.best, &wr)) return NULL;
  HMONITOR mon = MonitorFromWindow(f.best, MONITOR_DEFAULTTONEAREST);
  if (!mon) return NULL;
  MONITORINFO mi;
  mi.cbSize = sizeof(mi);
  if (!GetMonitorInfoW(mon, &mi)) return NULL;
  double sc = kb_window_scale(f.best);
  double dx = (double)(wr.left - mi.rcMonitor.left) / sc + (double)pad_l;
  double dy = (double)(wr.top - mi.rcMonitor.top) / sc + (double)pad_t;
  double mw = (double)(mi.rcMonitor.right - mi.rcMonitor.left) / sc;
  double mh = (double)(mi.rcMonitor.bottom - mi.rcMonitor.top) / sc;
  if (mw <= 0.0 || mh <= 0.0) return NULL;
  unsigned char out[40];
  kb_put_i64_le(out + 0, kb_round_16(dx));
  kb_put_i64_le(out + 8, kb_round_16(dy));
  kb_put_i64_le(out + 16, kb_round_16(mw));
  kb_put_i64_le(out + 24, kb_round_16(mh));
  kb_put_i64_le(out + 32, (int64_t)(uintptr_t)mon);
  return blob(out, sizeof(out));
}
