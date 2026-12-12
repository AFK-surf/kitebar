// Run only in an isolated graphical session. The regular parent owns two
// fields; a second process owns the non-activating panel. No key events.
#import "../native/mac.m"
#include <assert.h>
#include <stdio.h>
#include <sys/event.h>

static NSString *const fixturePrefix = @"surf.afk.kitebar.launchtest.";
static NSString *const fixtureApp = @"KitebarFixture.app";

static NSString *marker_path(NSString *root) {
  return [root stringByAppendingPathComponent:[root.lastPathComponent stringByAppendingString:@".started"]];
}

// Launch Services need not inherit the runner environment. Only the copied
// executable in its UUID-specific bundle may take this path, never --panel.
static int mark_launch(NSBundle *bundle) {
  NSString *root = bundle.bundlePath.stringByDeletingLastPathComponent;
  NSUUID *token = [[NSUUID alloc] initWithUUIDString:root.lastPathComponent];
  if (!token || ![bundle.bundlePath.lastPathComponent isEqual:fixtureApp] ||
      ![bundle.bundleIdentifier isEqual:[fixturePrefix stringByAppendingString:token.UUIDString]]) return 1;
  [NSApplication.sharedApplication finishLaunching];
  int fd = open(marker_path(root).fileSystemRepresentation, O_WRONLY | O_CREAT | O_EXCL, 0600);
  return fd < 0 || close(fd) != 0;
}

static BOOL launch_fixture(NSString *root) {
  NSFileManager *fm = NSFileManager.defaultManager;
  NSString *app = [root stringByAppendingPathComponent:fixtureApp];
  NSString *contents = [app stringByAppendingPathComponent:@"Contents"];
  NSString *bin = [contents stringByAppendingPathComponent:@"MacOS"];
  NSString *identifier = [fixturePrefix stringByAppendingString:root.lastPathComponent];
  NSDictionary *info = @{@"CFBundleIdentifier": identifier, @"CFBundlePackageType": @"APPL",
                         @"CFBundleName": @"KitebarFixture", @"CFBundleExecutable": @"KitebarFixture",
                         @"CFBundleVersion": @"1", @"LSUIElement": @YES};
  if (![fm createDirectoryAtPath:bin withIntermediateDirectories:YES attributes:nil error:nil] ||
      ![fm copyItemAtPath:NSBundle.mainBundle.executablePath
                   toPath:[bin stringByAppendingPathComponent:@"KitebarFixture"] error:nil] ||
      ![info writeToFile:[contents stringByAppendingPathComponent:@"Info.plist"] atomically:YES]) return NO;

  Rows *rows = new_rows();
  if (!rows) return NO;
  scan(rows, @[root]);
  publish(rows);
  NSString *path = kb_count(rows) == 1 ? [NSString stringWithUTF8String:kb_second(rows, 0)] : nil;
  kb_release(rows);
  // Enumeration may canonicalize /var to /private/var. Never launch a
  // different result, even if it was the only app returned by scan.
  if (![path.stringByStandardizingPath isEqual:app.stringByStandardizingPath] ||
      ![[NSBundle bundleWithPath:path].bundleIdentifier isEqual:identifier]) return NO;

  // Subscribe before launch so even a short-lived helper leaves evidence.
  NSString *marker = marker_path(root);
  int dir = open(root.fileSystemRepresentation, O_EVTONLY | O_NOFOLLOW | O_CLOEXEC);
  if (dir < 0) return NO;
  int queue = kqueue();
  struct kevent event;
  EV_SET(&event, dir, EVFILT_VNODE, EV_ADD | EV_ONESHOT, NOTE_WRITE, 0, NULL);
  BOOL ready = queue >= 0 && kevent(queue, &event, 1, NULL, 0, NULL) == 0 && ![fm fileExistsAtPath:marker];
  BOOL launched = ready && kb_launch(path.UTF8String, (int)strlen(path.UTF8String));
  if (launched && ![fm fileExistsAtPath:marker]) {
    struct timespec timeout = {2, 0};
    kevent(queue, NULL, 0, &event, 1, &timeout);
  }
  BOOL marked = [fm fileExistsAtPath:marker];
  if (queue >= 0) close(queue);
  close(dir);
  fprintf(stderr, "launch fixture ready=%d kb_launch=%d marker=%d\n", ready, launched, marked);
  return launched && marked;
}

@interface FixturePanel : NSPanel
@end
@implementation FixturePanel
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return NO; }
@end

static void panel(void) {
  pid_t parent = getppid();
  assert(NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier == parent);
  kb_capture();
  assert(destination.processIdentifier == parent);
  FixturePanel *w = [[FixturePanel alloc] initWithContentRect:NSMakeRect(180, 140, 180, 60)
      styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
      backing:NSBackingStoreBuffered defer:NO];
  w.floatingPanel = YES;
  w.becomesKeyOnlyIfNeeded = NO;
  w.hidesOnDeactivate = NO;
  w.level = NSFloatingWindowLevel;
  w.animationBehavior = NSWindowAnimationBehaviorNone;
  [w orderFrontRegardless];
  [w makeKeyWindow];
  assert(w.keyWindow && NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier == parent);
  NSPasteboard *pb = [NSPasteboard pasteboardWithUniqueName];
  Clip *c = new_clip("Fixture");
  assert(c && add_part(c, KB_FMT_TEXT, "test", 4));
  [w orderOut:nil];
  assert(restore(pb, c, 0, 0) == 1);
  assert([[pb stringForType:NSPasteboardTypeString] isEqual:@"test"]);
  assert(return_focus(destination));
  assert(NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier == parent);
  assert(!w.keyWindow);
  NSInteger before = pb.changeCount;
  pendingBoard = pb;
  attempt = begin_paste(before, now_ms());
  [pb clearContents];
  assert([pb setString:@"newer" forType:NSPasteboardTypeString]);
  NSInteger changed = pb.changeCount;
  assert(kb_retry_paste() == 1 && !attempt.written && kb_retry_paste() == 1);
  assert(pb.changeCount == changed && [[pb stringForType:NSPasteboardTypeString] isEqual:@"newer"]);
  puts("external capture, key panel, foreground restore and stale private pasteboard passed");
  drop(c);
  [pb releaseGlobally];
}

@interface Destination : NSObject <NSApplicationDelegate>
@property(strong) NSWindow *window;
@property(strong) NSTextView *first;
@property(strong) NSTextView *second;
@property(strong) NSTask *child;
@property int status;
@property BOOL focusComplete;
@end
@implementation Destination
- (void)applicationDidFinishLaunching:(NSNotification *)note {
  (void)note;
  self.window = [[NSWindow alloc] initWithContentRect:NSMakeRect(120, 120, 220, 96)
      styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
  self.window.title = @"Kitebar destination fixture";
  self.first = [[NSTextView alloc] initWithFrame:NSMakeRect(8, 50, 204, 36)];
  self.second = [[NSTextView alloc] initWithFrame:NSMakeRect(8, 8, 204, 36)];
  [self.window.contentView addSubview:self.first];
  [self.window.contentView addSubview:self.second];
  [self.window makeKeyAndOrderFront:nil];
  [self.window makeFirstResponder:self.first];
  [NSApp activateIgnoringOtherApps:YES];
  dispatch_async(dispatch_get_main_queue(), ^{ [self startWhenActive]; });
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
    if (self.focusComplete) return;
    fprintf(stderr, "fixture active=%d key=%d visible=%d child=%d\n",
            NSApp.active, self.window.keyWindow, self.window.visible, self.child != nil);
    [NSApp terminate:nil];
  });
}
- (void)applicationDidBecomeActive:(NSNotification *)note {
  (void)note;
  dispatch_async(dispatch_get_main_queue(), ^{ [self startWhenActive]; });
}
- (void)startWhenActive {
  if (self.child || !self.window.keyWindow || !NSApp.active) return;
  assert(self.window.firstResponder == self.first);
  self.child = [NSTask new];
  self.child.executableURL = NSBundle.mainBundle.executableURL;
  self.child.arguments = @[@"--panel"];
  __weak Destination *weakSelf = self;
  self.child.terminationHandler = ^(NSTask *task) {
    Destination *self = weakSelf;
    dispatch_async(dispatch_get_main_queue(), ^{
      self.status = task.terminationStatus;
      if (!self.status) {
        assert(matches_focus(self.window, self.first, NSApp.keyWindow, self.window.firstResponder));
        assert([self.window makeFirstResponder:self.second]);
        assert(!matches_focus(self.window, self.first, NSApp.keyWindow, self.window.firstResponder));
        puts("target first responder restored, switching field rejected");
        [self testLaunch];
        return;
      }
      [NSApp terminate:nil];
    });
  };
  assert([self.child launchAndReturnError:nil]);
}
- (void)testLaunch {
  self.focusComplete = YES;
  self.status = 1;
  NSString *root = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
  if (mkdir(root.fileSystemRepresentation, 0700)) {
    perror("create launch fixture directory");
    [NSApp terminate:nil];
    return;
  }
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
    fputs("Launch fixture timed out\n", stderr);
    [NSFileManager.defaultManager removeItemAtPath:root error:nil];
    [NSApp terminate:nil];
  });
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    @autoreleasepool {
      BOOL ok = launch_fixture(root);
      publish(NULL);
      BOOL cleaned = [NSFileManager.defaultManager removeItemAtPath:root error:nil];
      dispatch_async(dispatch_get_main_queue(), ^{
        if (ok && cleaned) {
          self.status = 0;
          puts("indexed fixture launched through kb_launch and wrote its unique marker");
        } else {
          fprintf(stderr, "Launch fixture failed, verified=%d cleaned=%d\n", ok, cleaned);
        }
        [NSApp terminate:nil];
      });
    }
  });
}
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender {
  (void)sender;
  exit(self.status);
}
@end

int main(int argc, const char *argv[]) {
  @autoreleasepool {
    NSBundle *bundle = NSBundle.mainBundle;
    if ([bundle.bundleIdentifier hasPrefix:fixturePrefix]) return mark_launch(bundle);
    NSDictionary *env = NSProcessInfo.processInfo.environment;
    if (![env[@"GITHUB_ACTIONS"] isEqual:@"true"] || ![env[@"RUNNER_OS"] isEqual:@"macOS"] ||
        ![env[@"RUNNER_ENVIRONMENT"] isEqual:@"github-hosted"] ||
        NSProcessInfo.processInfo.operatingSystemVersion.majorVersion != 15) {
      fputs("Requires a disposable GitHub-hosted macos-15 runner\n", stderr);
      return 3;
    }
    [NSApplication sharedApplication];
    if (argc > 1) {
      if (argc != 2 || strcmp(argv[1], "--panel")) return 1;
      [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
      [NSApp finishLaunching];
      panel();
      return 0;
    }
    NSDictionary *session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    NSNumber *console = session[(__bridge NSString *)kCGSessionOnConsoleKey];
    NSNumber *login = session[(__bridge NSString *)kCGSessionLoginDoneKey];
    NSNumber *locked = session[@"CGSSessionScreenIsLocked"];
    fprintf(stderr, "console=%d login=%d locked=%d (-1=unavailable)\n",
            console ? console.boolValue : -1, login ? login.boolValue : -1, locked ? locked.boolValue : -1);
    if (locked.boolValue || (console && !console.boolValue) || (login && !login.boolValue)) {
      fputs("Requires an unlocked interactive session\n", stderr);
      return 3;
    }
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    Destination *d = [Destination new];
    d.status = 1;
    NSApp.delegate = d;
    [NSApp run];
    return d.status;
  }
}
