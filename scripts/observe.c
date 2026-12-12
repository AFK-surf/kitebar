// Observe the launcher's panel from outside the packaged process. The held
// 200x120 host window, system windows and other processes never count.
#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#include <windows.h>
#include <dwmapi.h>

static DWORD target;

static BOOL CALLBACK check_window(HWND w, LPARAM result) {
  DWORD owner = 0, cloaked = 0;
  RECT r;
  GetWindowThreadProcessId(w, &owner);
  if (owner == target && IsWindowVisible(w) && !IsIconic(w) && GetClientRect(w, &r) &&
      r.right >= 500 && r.bottom >= 300) {
    if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
      return TRUE;
    *(int *)result = 1;
    return FALSE;
  }
  return TRUE;
}

static int visible(int pid) {
  target = (DWORD)pid;
  int found = 0;
  if (!EnumWindows(check_window, (LPARAM)&found) && !found) return -1;
  return found;
}

static void tick(void) { Sleep(50); }
#else
#include <CoreGraphics/CoreGraphics.h>
#include <unistd.h>

static int visible(int pid) {
  CFArrayRef windows = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
  if (!windows) return -1;
  int found = 0;
  for (CFIndex i = 0; i < CFArrayGetCount(windows); i++) {
    CFDictionaryRef w = CFArrayGetValueAtIndex(windows, i);
    CFNumberRef number = CFDictionaryGetValue(w, kCGWindowOwnerPID);
    CFDictionaryRef frame = CFDictionaryGetValue(w, kCGWindowBounds);
    CGRect bounds;
    int owner;
    if (number && CFNumberGetValue(number, kCFNumberIntType, &owner) && owner == pid &&
        frame && CGRectMakeWithDictionaryRepresentation(frame, &bounds) &&
        bounds.size.width >= 500 && bounds.size.height >= 300) {
      found = 1;
      break;
    }
  }
  CFRelease(windows);
  return found;
}

static void tick(void) { usleep(50000); }
#endif

int main(int argc, char **argv) {
  int pid = argc == 2 ? atoi(argv[1]) : 0;
  if (pid <= 0) return 2;
  int stage = 0, samples = 0;
  for (int i = 0; i < 300; i++) {
    int shown = visible(pid);
    if (shown < 0) return 3;
    samples = shown == (stage != 1) ? samples + 1 : 0;
    if (samples == 3) {
      printf("Kitebar PID %d: %s\n", pid, shown ? "visible" : "hidden");
      fflush(stdout);
      if (++stage == 3) return 0;
      samples = 0;
    }
    tick();
  }
  fprintf(stderr, "Kitebar PID %d: missing transition %d of 3\n", pid, stage + 1);
  return 1;
}
