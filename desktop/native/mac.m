#import <Cocoa/Cocoa.h>
#import <ApplicationServices/ApplicationServices.h>
#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreServices/CoreServices.h>
#import <ImageIO/ImageIO.h>
#import <Vision/Vision.h>
#include <dlfcn.h>
#include <stdatomic.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>
#include "desktop.h"

static NSString *utf8(const char *s, int n) {
  return [[NSString alloc] initWithBytes:s length:n encoding:NSUTF8StringEncoding];
}

// Safari, for example, may be an /Applications symlink into a cryptex.
// Keep the user-facing path stable; check the actual bundle on every use.
static NSURL *app_target(NSURL *url) {
  NSURL *target = url.URLByResolvingSymlinksInPath;
  if (![target.pathExtension.lowercaseString isEqual:@"app"]) return nil;
  NSNumber *app = nil;
  [target getResourceValue:&app forKey:NSURLIsApplicationKey error:nil];
  if (!app.boolValue || [target.path isEqual:NSBundle.mainBundle.bundlePath]) return nil;
  return target;
}

static void index_app(Rows *rows, NSURL *url, NSMutableSet *seenPaths) {
  NSURL *target = app_target(url);
  if (!target || [seenPaths containsObject:url.path]) return;
  NSString *name = nil;
  [url getResourceValue:&name forKey:NSURLLocalizedNameKey error:nil];
  // Finder's display name follows the login session language. Look up
  // the app's localized bundle name for a different process language too.
  NSBundle *bundle = [NSBundle bundleWithURL:target];
  NSDictionary *localized = bundle.localizedInfoDictionary;
  NSString *display = localized[@"CFBundleDisplayName"] ?: localized[@"CFBundleName"];
  if ([display isKindOfClass:NSString.class] && display.length) name = display;
  if (!name.length) name = url.lastPathComponent;
  if ([name.pathExtension.lowercaseString isEqual:@"app"]) name = name.stringByDeletingPathExtension;
  if (name.length && add_row(rows, name.UTF8String, url.path.UTF8String, 0, 0))
    [seenPaths addObject:url.path];
}

static void scan(Rows *rows, NSArray<NSString *> *roots) {
  NSFileManager *fm = NSFileManager.defaultManager;
  NSMutableSet *seenPaths = [NSMutableSet set];
  for (NSString *root in roots) {
    if ([root.pathExtension isEqual:@"app"]) {
      index_app(rows, [NSURL fileURLWithPath:root isDirectory:YES], seenPaths);
      continue;
    }
    struct stat st;
    if (lstat(root.fileSystemRepresentation, &st) || !S_ISDIR(st.st_mode)) continue;
    // NSDirectoryEnumerator never descends through symbolic links.
    NSDirectoryEnumerator *it = [fm enumeratorAtURL:[NSURL fileURLWithPath:root isDirectory:YES]
        includingPropertiesForKeys:@[NSURLIsHiddenKey, NSURLIsSymbolicLinkKey, NSURLIsDirectoryKey]
        options:NSDirectoryEnumerationSkipsPackageDescendants
        errorHandler:nil];
    for (NSURL *url in it) @autoreleasepool {
      // macOS marks Safari's /Applications link hidden. Let non-dot
      // application links through, but never descend into hidden trees.
      NSNumber *hidden = nil, *link = nil, *directory = nil;
      [url getResourceValue:&hidden forKey:NSURLIsHiddenKey error:nil];
      [url getResourceValue:&link forKey:NSURLIsSymbolicLinkKey error:nil];
      [url getResourceValue:&directory forKey:NSURLIsDirectoryKey error:nil];
      BOOL bundle = [url.pathExtension.lowercaseString isEqual:@"app"];
      BOOL skip = it.level > 5 || [url.lastPathComponent hasPrefix:@"."] ||
                  (hidden.boolValue && !link.boolValue);
      if (directory.boolValue && (skip || bundle || link.boolValue)) [it skipDescendants];
      if (skip || !bundle) continue;
      index_app(rows, url, seenPaths);
      if (kb_count(rows) >= KB_MAX_APPS) return;
    }
  }
}

Rows *kb_apps(void) {
  @autoreleasepool {
    Rows *r = new_rows();
    scan(r, @[@"/System/Library/CoreServices/Finder.app", @"/Applications", @"/System/Applications",
              @"/System/Library/CoreServices/Applications", [NSHomeDirectory() stringByAppendingPathComponent:@"Applications"]]);
    return publish(r);
  }
}

static _Atomic int appGeneration = 0;
static FSEventStreamRef appWatchStream = NULL;
static dispatch_queue_t appWatchQueue = nil;
static int appWatchStarted = 0;

static void app_watch_callback(ConstFSEventStreamRef stream, void *info, size_t count, void *paths,
                               const FSEventStreamEventFlags flags[], const FSEventStreamEventId ids[]) {
  (void)stream; (void)info; (void)count; (void)paths; (void)flags; (void)ids;
  atomic_fetch_add(&appGeneration, 1);
}

void kb_stop_app_watcher(void) {
  FSEventStreamRef stream = NULL;
  lock_state();
  stream = appWatchStream;
  appWatchStream = NULL;
  appWatchStarted = 0;
  unlock_state();
  if (stream) {
    FSEventStreamStop(stream);
    FSEventStreamInvalidate(stream);
    FSEventStreamRelease(stream);
  }
}

static int start_app_watcher(NSArray<NSString *> *dirs) {
  if (!dirs.count) return 0;
  lock_state();
  if (appWatchStream) {
    unlock_state();
    return 1;
  }
  if (!appWatchQueue) {
    appWatchQueue = dispatch_queue_create("surf.afk.kitebar.apps-watch", DISPATCH_QUEUE_SERIAL);
  }
  FSEventStreamContext ctx = {0};
  FSEventStreamRef stream = FSEventStreamCreate(
      NULL, app_watch_callback, &ctx, (__bridge CFArrayRef)dirs,
      kFSEventStreamEventIdSinceNow, 0.2, kFSEventStreamCreateFlagNoDefer);
  if (!stream) {
    unlock_state();
    return 0;
  }
  FSEventStreamSetDispatchQueue(stream, appWatchQueue);
  if (!FSEventStreamStart(stream)) {
    FSEventStreamInvalidate(stream);
    FSEventStreamRelease(stream);
    unlock_state();
    return 0;
  }
  appWatchStream = stream;
  unlock_state();
  return 1;
}

static void ensure_app_watcher(void) {
  lock_state();
  int started = appWatchStarted;
  if (!started) appWatchStarted = 1;
  unlock_state();
  if (started) return;
  @autoreleasepool {
    start_app_watcher(@[@"/Applications", @"/System/Applications",
                        @"/System/Library/CoreServices/Applications",
                        [NSHomeDirectory() stringByAppendingPathComponent:@"Applications"]]);
  }
}

int kb_apps_generation(void) {
  ensure_app_watcher();
  return atomic_load(&appGeneration);
}

int kb_launch(const char *s, int n) {
  @autoreleasepool {
    if (!known(s, n)) return 0;
    NSURL *url = app_target([NSURL fileURLWithPath:utf8(s, n) isDirectory:YES]);
    if (!url) return 0;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block BOOL success = NO;
    [NSWorkspace.sharedWorkspace openApplicationAtURL:url
        configuration:NSWorkspaceOpenConfiguration.configuration
        completionHandler:^(NSRunningApplication *running, NSError *error) {
          success = running != nil && !error;
          dispatch_semaphore_signal(done);
        }];
    return dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) == 0 && success;
  }
}

int kb_launch_admin(const char *s, int n) {
  (void)s;
  (void)n;
  return 0;
}

Blob *kb_resolve_target(const char *s, int n) {
  (void)s;
  (void)n;
  return NULL;
}

int kb_open_path(const char *s, int n) {
  @autoreleasepool {
    if (!s || n <= 0 || n > 32767 || memchr(s, 0, n)) return 0;
    NSString *path = utf8(s, n);
    if (!path || ![NSFileManager.defaultManager fileExistsAtPath:path]) return 0;
    return [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:path]] ? 1 : 0;
  }
}

static Blob *png(CGImageRef image) {
  if (!image) return NULL;
  NSMutableData *data = [NSMutableData data];
  CGImageDestinationRef sink = CGImageDestinationCreateWithData((__bridge CFMutableDataRef)data,
                                                                 CFSTR("public.png"), 1, NULL);
  if (!sink) return NULL;
  CGImageDestinationAddImage(sink, image, NULL);
  BOOL ok = CGImageDestinationFinalize(sink);
  CFRelease(sink);
  return ok && data.length <= KB_MAX_PREVIEW ? blob(data.bytes, data.length) : NULL;
}

Blob *kb_icon(const char *s, int n) {
  @autoreleasepool {
    if (!known(s, n)) return NULL;
    NSURL *target = app_target([NSURL fileURLWithPath:utf8(s, n) isDirectory:YES]);
    if (!target) return NULL;
    NSImage *icon = [NSWorkspace.sharedWorkspace iconForFile:target.path];
    NSRect rect = NSMakeRect(0, 0, 96, 96);
    CGImageRef source = [icon CGImageForProposedRect:&rect context:nil hints:nil];
    if (!source) return NULL;
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(NULL, 96, 96, 8, 0, space, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(space);
    if (!ctx) return NULL;
    CGContextDrawImage(ctx, CGRectMake(0, 0, 96, 96), source);
    CGImageRef scaled = CGBitmapContextCreateImage(ctx);
    CGContextRelease(ctx);
    Blob *b = png(scaled);
    if (scaled) CGImageRelease(scaled);
    return b;
  }
}

// Capture happens on a serial queue, independent of Invar's frame loop.
static Blob *thumbnail(NSData *data, uint32_t *out_w, uint32_t *out_h) {
  if (out_w) *out_w = 0;
  if (out_h) *out_h = 0;
  NSDictionary *opts = @{(__bridge NSString *)kCGImageSourceShouldCache: @NO};
  CGImageSourceRef src = CGImageSourceCreateWithData((__bridge CFDataRef)data, (__bridge CFDictionaryRef)opts);
  if (!src) return NULL;
  NSDictionary *meta = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(src, 0, NULL));
  long long w = [meta[(__bridge NSString *)kCGImagePropertyPixelWidth] longLongValue];
  long long h = [meta[(__bridge NSString *)kCGImagePropertyPixelHeight] longLongValue];
  int orient = [meta[(__bridge NSString *)kCGImagePropertyOrientation] intValue];
  long long dw = (orient >= 5 && orient <= 8) ? h : w;
  long long dh = (orient >= 5 && orient <= 8) ? w : h;
  Blob *out = NULL;
  if (w > 0 && h > 0 && w <= KB_MAX_PIXELS / h) {
    NSDictionary *scale = @{(__bridge NSString *)kCGImageSourceCreateThumbnailFromImageAlways: @YES,
                            (__bridge NSString *)kCGImageSourceThumbnailMaxPixelSize: @256,
                            (__bridge NSString *)kCGImageSourceCreateThumbnailWithTransform: @YES};
    CGImageRef image = CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)scale);
    out = png(image);
    if (image) CGImageRelease(image);
    if (out && dw > 0 && dh > 0) {
      if (out_w) *out_w = (uint32_t)dw;
      if (out_h) *out_h = (uint32_t)dh;
    }
  }
  CFRelease(src);
  return out;
}

static NSString *const own = @"surf.afk.kitebar.restored";
static NSArray<NSPasteboardType> *formats(void) {
  return @[NSPasteboardTypeString, NSPasteboardTypeRTF, NSPasteboardTypeHTML, NSPasteboardTypeURL,
           NSPasteboardTypePNG, NSPasteboardTypeTIFF];
}
static BOOL skip_types(NSArray<NSPasteboardType> *types) {
  if (!types.count) return YES;
  for (NSString *type in @[own, @"org.nspasteboard.TransientType", @"org.nspasteboard.ConcealedType",
                           @"org.nspasteboard.AutoGeneratedType", @"com.agilebits.onepassword",
                           @"de.petermaurer.TransientPasteboardType", @"com.typeit4me.clipping",
                           @"Pasteboard generator type", @"com.apple.is-remote-clipboard"]) {
    if ([types containsObject:type]) return YES;
  }
  return NO;
}

static Blob *file_thumbnail(NSString *path) {
  if (!path.length) return NULL;
  NSURL *url = [NSURL fileURLWithPath:path];
  NSNumber *isDir = nil;
  [url getResourceValue:&isDir forKey:NSURLIsDirectoryKey error:nil];
  if (isDir.boolValue) return NULL;
  NSString *cloudStatus = nil;
  [url getResourceValue:&cloudStatus forKey:NSURLUbiquitousItemDownloadingStatusKey error:nil];
  if (cloudStatus && [cloudStatus isEqualToString:NSURLUbiquitousItemDownloadingStatusNotDownloaded]) return NULL;
  NSString *ext = path.pathExtension.lowercaseString;
  static NSSet<NSString *> *imgExts;
  static NSSet<NSString *> *vidExts;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    imgExts = [NSSet setWithArray:@[@"png", @"jpg", @"jpeg", @"webp", @"gif", @"bmp", @"heic", @"heif", @"tif", @"tiff", @"avif"]];
    vidExts = [NSSet setWithArray:@[@"mp4", @"mov", @"m4v", @"mkv", @"webm", @"avi"]];
  });
  if ([imgExts containsObject:ext]) {
    NSDictionary *opts = @{(__bridge NSString *)kCGImageSourceShouldCache: @NO};
    CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)url, (__bridge CFDictionaryRef)opts);
    if (!src) return NULL;
    Blob *out = NULL;
    for (int lim = 512; lim >= 256 && !out; lim /= 2) {
      NSDictionary *scale = @{(__bridge NSString *)kCGImageSourceCreateThumbnailFromImageAlways: @YES,
                              (__bridge NSString *)kCGImageSourceThumbnailMaxPixelSize: @(lim),
                              (__bridge NSString *)kCGImageSourceCreateThumbnailWithTransform: @YES};
      CGImageRef image = CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)scale);
      out = png(image);
      if (image) CGImageRelease(image);
    }
    CFRelease(src);
    return out;
  }
  if ([vidExts containsObject:ext]) {
    if (@available(macOS 13.0, *)) {
      AVURLAsset *asset = [AVURLAsset URLAssetWithURL:url options:@{AVURLAssetPreferPreciseDurationAndTimingKey: @NO}];
      AVAssetImageGenerator *gen = [AVAssetImageGenerator assetImageGeneratorWithAsset:asset];
      gen.appliesPreferredTrackTransform = YES;
      gen.maximumSize = CGSizeMake(512.0, 512.0);
      dispatch_semaphore_t sem = dispatch_semaphore_create(0);
      NSObject *lock = [NSObject new];
      __block BOOL done = NO;
      __block CGImageRef captured = NULL;
      [gen generateCGImageAsynchronouslyForTime:kCMTimeZero completionHandler:^(CGImageRef image, CMTime actualTime, NSError *error) {
        (void)actualTime;
        (void)error;
        @synchronized(lock) {
          if (!done && image) captured = CGImageRetain(image);
        }
        dispatch_semaphore_signal(sem);
      }];
      BOOL ok = dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC)) == 0;
      CGImageRef image = NULL;
      @synchronized(lock) {
        done = YES;
        image = captured;
        captured = NULL;
      }
      if (!ok) [gen cancelAllCGImageGeneration];
      Blob *out = image ? png(image) : NULL;
      if (!out && image) {
        size_t iw = CGImageGetWidth(image), ih = CGImageGetHeight(image);
        size_t side = iw > ih ? iw : ih;
        if (side > 256) {
          size_t nw = (iw * 256 + side - 1) / side;
          size_t nh = (ih * 256 + side - 1) / side;
          if (!nw) nw = 1;
          if (!nh) nh = 1;
          CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
          CGContextRef ctx = CGBitmapContextCreate(NULL, nw, nh, 8, 0, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
          CGColorSpaceRelease(cs);
          if (ctx) {
            CGContextDrawImage(ctx, CGRectMake(0, 0, (CGFloat)nw, (CGFloat)nh), image);
            CGImageRef small = CGBitmapContextCreateImage(ctx);
            CGContextRelease(ctx);
            if (small) {
              out = png(small);
              CGImageRelease(small);
            }
          }
        }
      }
      if (image) CGImageRelease(image);
      return out;
    }
    return NULL;
  }
  return NULL;
}
// Optional formats must never displace usable text. The history charges
// the preview at insertion, so reserve both blobs before accepting an image.
static void capture_part(Clip *c, int i, NSData *d) {
  if (!d.length || d.length > KB_MAX_ENTRY) return;
  size_t part = sizeof(Blob) + d.length;
  size_t available = KB_MAX_ENTRY - c->cost;
  if (part > available) return;
  if (i == KB_FMT_TEXT || (i == KB_FMT_URL && !c->parts[KB_FMT_TEXT])) {
    NSString *text = utf8(d.bytes, (int)d.length);
    if (!text.length || memchr(d.bytes, 0, d.length)) return;
    if (!add_part(c, KB_FMT_TEXT, d.bytes, d.length)) return;
    prefix(c->text, text.UTF8String, KB_MAX_TEXT);
    // A URL-only pasteboard needs searchable text first. Restore its
    // native representation as well only when two copies fit.
    if (i == KB_FMT_TEXT || part > available / 2) return;
  }
  if (i == KB_FMT_PNG || i == KB_FMT_BITMAP) {
    uint32_t iw = 0, ih = 0;
    Blob *thumb = thumbnail(d, &iw, &ih);
    if (!thumb) return;
    if (sizeof(Blob) + thumb->size > available - part || !add_part(c, i, d.bytes, d.length)) {
      free(thumb);
      return;
    }
    c->thumb = thumb;
    c->img_w = iw;
    c->img_h = ih;
    return;
  }
  add_part(c, i, d.bytes, d.length);
}

static BOOL is_excluded_bundle(NSString *bundleId) {
  if (!bundleId.length) return NO;
  NSString *low = bundleId.lowercaseString;
  static NSSet<NSString *> *blocked;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    blocked = [NSSet setWithArray:@[
      @"com.apple.passwords",
      @"com.apple.keychainaccess",
      @"com.1password.1password",
      @"com.1password.1password7",
      @"com.agilebits.onepassword7",
      @"com.bitwarden.desktop",
      @"org.keepassxc.keepassxc",
      @"com.lastpass.lastpass",
      @"com.dashlane.dashlane",
      @"in.sinew.enpass-desktop",
      @"me.proton.pass.electron",
    ]];
  });
  return [blocked containsObject:low];
}

static NSString *declared_source_bundle(NSPasteboardItem *item) {
  NSString *type = @"org.nspasteboard.source";
  enum { capacity = sizeof(((Clip *)0)->source) };
  if (![item.types containsObject:type]) return nil;
  NSData *data = [item dataForType:type];
  if (!data.length || data.length >= capacity) return nil;
  const unsigned char *bytes = data.bytes;
  for (NSUInteger i = 0; i < data.length; ++i) {
    unsigned char ch = bytes[i];
    if (ch == '.') {
      if (!i || i + 1 == data.length || bytes[i - 1] == '.') return nil;
    } else if (!(ch >= 'a' && ch <= 'z') && !(ch >= 'A' && ch <= 'Z') &&
               !(ch >= '0' && ch <= '9') && ch != '-') {
      return nil;
    }
  }
  return utf8(data.bytes, (int)data.length);
}

// NSPasteboard.org's source marker is display metadata only. Even an empty
// marker is intentional: the writer does not know the original application.
static NSString *clip_source(NSPasteboardItem *item, NSString *frontmost) {
  NSString *type = @"org.nspasteboard.source";
  enum { capacity = sizeof(((Clip *)0)->source) };
  if (![item.types containsObject:type]) {
    if (!frontmost.length) return nil;
    // Preserve the qualifier even for a long, multibyte application name.
    char name[capacity - sizeof("（推测）") + 1] = {0};
    prefix(name, frontmost.UTF8String, sizeof(name) - 1);
    return [[NSString stringWithUTF8String:name] stringByAppendingString:@"（推测）"];
  }
  NSString *identifier = declared_source_bundle(item);
  if (!identifier.length) return nil;
  for (NSRunningApplication *app in [NSRunningApplication runningApplicationsWithBundleIdentifier:identifier]) {
    NSString *name = app.localizedName;
    if (name.length) return name;
  }
  return identifier;
}

static Clip *read_clip(NSPasteboard *pb, NSInteger seq, NSString *frontmost, NSString *frontBundle) {
  if (skip_types(pb.types) || pb.changeCount != seq) return NULL;
  if (is_excluded_bundle(frontBundle)) return NULL;
  NSArray<NSPasteboardItem *> *items = pb.pasteboardItems;
  if (!items.count || pb.changeCount != seq) return NULL;
  BOOL hasFiles = NO;
  for (NSPasteboardItem *it in items) {
    if (skip_types(it.types) || is_excluded_bundle(declared_source_bundle(it))) return NULL;
    if ([it.types containsObject:NSPasteboardTypeFileURL]) hasFiles = YES;
  }
  if (pb.changeCount != seq) return NULL;
  if (hasFiles) {
    NSMutableData *buf = [NSMutableData data];
    NSMutableString *preview = [NSMutableString string];
    NSString *firstPath = nil;
    NSUInteger count = 0;
    for (NSPasteboardItem *it in items) {
      if (count >= KB_MAX_FILES || pb.changeCount != seq) break;
      NSString *raw = [it stringForType:NSPasteboardTypeFileURL];
      if (!raw.length) continue;
      NSURL *url = [NSURL URLWithString:raw];
      if (!url.isFileURL) continue;
      NSURL *resolved = url.filePathURL ?: url;
      NSString *path = resolved.path;
      if (!path.length) continue;
      const char *u = path.UTF8String;
      if (!u || !*u) continue;
      size_t ulen = strlen(u);
      if (buf.length + ulen + 1 > KB_MAX_ENTRY - sizeof(Clip) - sizeof(Blob)) break;
      [buf appendBytes:u length:ulen + 1];
      if (!firstPath) firstPath = path;
      if (preview.length < KB_MAX_TEXT) {
        if (preview.length) [preview appendString:@"\n"];
        [preview appendString:path];
      }
      ++count;
    }
    if (!count || pb.changeCount != seq) return NULL;
    NSString *source = clip_source(items.firstObject, frontmost);
    if (pb.changeCount != seq) return NULL;
    Clip *c = new_clip(source.UTF8String);
    if (!c) return NULL;
    if (!add_part(c, KB_FMT_FILES, buf.bytes, buf.length)) {
      drop(c);
      return NULL;
    }
    prefix(c->text, preview.UTF8String, KB_MAX_TEXT);
    if (count == 1 && firstPath && pb.changeCount == seq) {
      Blob *thumb = file_thumbnail(firstPath);
      if (thumb) {
        if (c->cost + sizeof(Blob) + thumb->size <= KB_MAX_ENTRY) c->thumb = thumb;
        else free(thumb);
      }
    }
    return c;
  }
  if (items.count != 1) return NULL;
  NSPasteboardItem *item = items.firstObject;
  NSString *source = clip_source(item, frontmost);
  if (pb.changeCount != seq) return NULL;
  Clip *c = new_clip(source.UTF8String);
  if (!c) return NULL;
  NSArray *types = formats();
  for (int i = 0; i < KB_FMT_V1_FORMATS; ++i) {
    if (![item.types containsObject:types[i]] || pb.changeCount != seq) continue;
    if (i == KB_FMT_BITMAP && c->thumb) continue;
    capture_part(c, i, [item dataForType:types[i]]);
  }
  if (c->parts[KB_FMT_TEXT] &&
      is_private_key_block((const char *)c->parts[KB_FMT_TEXT]->bytes, (size_t)c->parts[KB_FMT_TEXT]->size)) {
    drop(c);
    return NULL;
  }
  return c;
}

static dispatch_queue_t capture_queue(void) {
  static dispatch_once_t once;
  static dispatch_queue_t queue;
  dispatch_once(&once, ^{
    queue = dispatch_queue_create("surf.afk.kitebar.capture", DISPATCH_QUEUE_SERIAL);
  });
  return queue;
}

static id activationToken;
static NSString *frontName;
static NSString *frontBundleId;

static void cache_front_app(NSString *name, NSString *bundleId) {
  lock_state();
  frontName = name;
  frontBundleId = bundleId;
  unlock_state();
}

static void cache_front_name(NSString *name) {
  cache_front_app(name, nil);
}

static NSString *cached_front_name(void) {
  lock_state();
#ifdef KB_TEST_CAPTURE
  ++frontReads;
#endif
  NSString *name = frontName;
  unlock_state();
  return name;
}

static NSString *cached_front_bundle(void) {
  lock_state();
  NSString *bundle = frontBundleId;
  unlock_state();
  return bundle;
}

static void observe(NSPasteboard *pb, NSString *frontmost) {
  uint64_t g = ticket();
  if (!g) return;
  NSInteger seq = pb.changeCount;
  if (!begin_read(g, seq)) return;
  NSString *name = frontmost ?: cached_front_name();
  NSString *bundle = frontmost ? nil : cached_front_bundle();
  Clip *c = read_clip(pb, seq, name, bundle);
  finish_read(g, seq, pb.changeCount, c);
}

static dispatch_source_t timer;
void kb_clear(void) {
  clear_history(timer ? NSPasteboard.generalPasteboard.changeCount : 0);
}
int kb_monitor(int on) {
  if (![NSThread isMainThread]) {
    __block int result;
    dispatch_sync(dispatch_get_main_queue(), ^{ result = kb_monitor(on); });
    return result;
  }
  if (!!on == !!timer) return 1;
  if (!on) {
    reset_monitor(0, 0);
    dispatch_source_cancel(timer);
    timer = nil;
    [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:activationToken];
    activationToken = nil;
    cache_front_name(nil);
    return 1;
  }
  timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, capture_queue());
  if (!timer) return 0;
  NSWorkspace *workspace = NSWorkspace.sharedWorkspace;
  activationToken = [workspace.notificationCenter addObserverForName:NSWorkspaceDidActivateApplicationNotification
      object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *note) {
    NSRunningApplication *app = note.userInfo[NSWorkspaceApplicationKey];
    cache_front_app(app.localizedName, app.bundleIdentifier);
  }];
  NSRunningApplication *front = workspace.frontmostApplication;
  cache_front_app(front.localizedName, front.bundleIdentifier);
  reset_monitor(1, NSPasteboard.generalPasteboard.changeCount);
  dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, 150 * NSEC_PER_MSEC),
                            150 * NSEC_PER_MSEC, 25 * NSEC_PER_MSEC);
  dispatch_source_set_event_handler(timer, ^{
    @autoreleasepool {
      observe(NSPasteboard.generalPasteboard, nil);
    }
  });
  dispatch_resume(timer);
  return 1;
}

// AX identities distinguish windows (and fields) in the same application.
// With no permission, an unresponsive target, or a changed field, just copy.
static NSRunningApplication *destination;
static id rememberedWindow, rememberedField;
static NSPasteboard *pendingBoard;
static id activationObserver;

static uint64_t now_ms(void) {
  return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / 1000000;
}
static void cancel_paste(void) {
  attempt = (PasteAttempt){0};
  destination = nil;
  rememberedWindow = rememberedField = nil;
  pendingBoard = nil;
  if (activationObserver) {
    [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:activationObserver];
    activationObserver = nil;
  }
}
// A single bounded AX transaction per observation. Do not ask for text,
// titles or values, and never prompt for accessibility permission.
// Capture is on the summon path. Rechecking before sending can spend
// more of the existing 175 ms return window on a slow target.
static const float captureTimeout = 0.012f;
static const float pasteTimeout = 0.030f;
static BOOL focus_pair(pid_t pid, float timeout, id *window, id *field) {
  AXUIElementRef app = AXUIElementCreateApplication(pid);
  if (!app) return NO;
  CFArrayRef values = NULL;
  NSArray *keys = @[(__bridge NSString *)kAXFocusedWindowAttribute,
                    (__bridge NSString *)kAXFocusedUIElementAttribute];
  AXError rc = AXUIElementSetMessagingTimeout(app, timeout);
  if (!rc) rc = AXUIElementCopyMultipleAttributeValues(app, (__bridge CFArrayRef)keys, 0, &values);
  CFRelease(app);
  NSArray *pair = CFBridgingRelease(values);
  if (rc || pair.count != 2) return NO;
  for (int i = 0; i < 2; ++i) {
    CFTypeRef v = (__bridge CFTypeRef)pair[i];
    if (v == kCFNull) continue;
    if (CFGetTypeID(v) != AXUIElementGetTypeID()) {
      AXError err;
      if (CFGetTypeID(v) != AXValueGetTypeID() ||
          !AXValueGetValue((AXValueRef)v, kAXValueAXErrorType, &err) || err != kAXErrorNoValue) return NO;
      continue;
    }
    pid_t owner = 0;
    if (AXUIElementGetPid((AXUIElementRef)v, &owner) || owner != pid) return NO;
    if (i) *field = pair[i];
    else *window = pair[i];
  }
  return YES;
}
static BOOL permitted(void) {
  return AXIsProcessTrusted() && CGPreflightPostEventAccess();
}
void kb_capture(void) {
  cancel_paste();
  NSRunningApplication *app = NSWorkspace.sharedWorkspace.frontmostApplication;
  if (!app || app.processIdentifier <= 0 || app.processIdentifier == getpid()) return;
  destination = app;
  if (!permitted()) return;
  id window = nil, field = nil;
  if (focus_pair(app.processIdentifier, captureTimeout, &window, &field) && window && field && app.active) {
    rememberedWindow = window;
    rememberedField = field;
  }
}
static BOOL matches_focus(id expectedWindow, id expectedField, id window, id field) {
  return expectedWindow && expectedField && [expectedWindow isEqual:window] && [expectedField isEqual:field];
}
static BOOL return_focus(NSRunningApplication *app) {
  if (!app || app.terminated) return NO;
  pid_t front = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
  if (front == app.processIdentifier) return YES;
  return front == getpid() && [app activateWithOptions:0];
}
static enum FocusState observed_focus(BOOL front, BOOL active, id window, id field) {
  if (!rememberedWindow || !rememberedField ||
      (window && ![window isEqual:rememberedWindow]) || (field && ![field isEqual:rememberedField]))
    return KB_OTHER;
  if (!front) return KB_RETURNING;
  return active && matches_focus(rememberedWindow, rememberedField, window, field) ? KB_READY : KB_ARRIVING;
}
static enum FocusState focus_state(NSRunningApplication *app) {
  pid_t front = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
  if (!app || app.terminated || !rememberedWindow || !rememberedField) return KB_OTHER;
  if (front && front != getpid() && front != app.processIdentifier) return KB_OTHER;
  id window = nil, field = nil;
  uint64_t now = now_ms();
  if (now >= attempt.expires_ms) return KB_OTHER;
  float timeout = fminf(pasteTimeout, (attempt.expires_ms - now) / 1000.0f);
  if (!focus_pair(app.processIdentifier, timeout, &window, &field)) return KB_OTHER;
  return observed_focus(front == app.processIdentifier, app.active, window, field);
}
static BOOL clear_modifiers(void) {
  CGEventFlags flags = CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState);
  return !(flags & (kCGEventFlagMaskControl | kCGEventFlagMaskAlternate | kCGEventFlagMaskShift |
                    kCGEventFlagMaskCommand));
}
static BOOL owns_write(NSPasteboard *pb, NSInteger seq) {
  return pb && seq && pb.changeCount == seq && [pb.types containsObject:own] && pb.changeCount == seq;
}
static void observe_activation(void) {
  if (activationObserver) return;
  activationObserver = [NSWorkspace.sharedWorkspace.notificationCenter
      addObserverForName:NSWorkspaceDidActivateApplicationNotification object:nil
      queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *note) {
        NSRunningApplication *app = note.userInfo[NSWorkspaceApplicationKey];
        if (!attempt.written) return;
        if (app.processIdentifier == destination.processIdentifier) attempt.reached = 1;
        else if (attempt.reached || app.processIdentifier != getpid()) cancel_paste();
      }];
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 175 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
    if (attempt.written && now_ms() >= attempt.expires_ms) cancel_paste();
  });
}
static int try_paste(BOOL initial) {
  if (!attempt.written) return 1;
  NSPasteboard *pb = pendingBoard;
  NSInteger seq = (NSInteger)attempt.written;
  NSRunningApplication *app = destination;
  if (now_ms() >= attempt.expires_ms || !owns_write(pb, seq) || !permitted() || !clear_modifiers()) {
    cancel_paste();
    return 1;
  }
  enum FocusState state = focus_state(app);
  int result = paste_step(&attempt, now_ms(), pb.changeCount, owns_write(pb, seq),
                          permitted(), clear_modifiers(), state);
  if (result == 3) {
    observe_activation();
    if (initial && state == KB_RETURNING &&
        NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier == getpid() &&
        !return_focus(app)) {
      cancel_paste();
      return 1;
    }
    if (attempt.written && now_ms() < attempt.expires_ms) return 3;
  } else if (result == 2) {
    CGEventRef down = CGEventCreateKeyboardEvent(NULL, 9, true);
    CGEventRef up = CGEventCreateKeyboardEvent(NULL, 9, false);
    BOOL posted = NO;
    if (down && up) {
      CGEventSetFlags(down, kCGEventFlagMaskCommand);
      CGEventSetFlags(up, kCGEventFlagMaskCommand);
      if (app == destination && permitted() && clear_modifiers() && owns_write(pb, seq) &&
          app.active && !app.terminated &&
          NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier == app.processIdentifier &&
          now_ms() < attempt.expires_ms) {
        CGEventPostToPid(app.processIdentifier, down);
        CGEventPostToPid(app.processIdentifier, up);
        posted = YES;
      }
    }
    if (down) CFRelease(down);
    if (up) CFRelease(up);
    cancel_paste();
    return posted ? 2 : 1;
  }
  cancel_paste();
  return 1;
}
int kb_retry_paste(void) { return try_paste(NO); }

static int restore(NSPasteboard *pb, Clip *c, int plain, int paste) {
  if (!c || (plain && !c->parts[KB_FMT_TEXT] && !c->parts[KB_FMT_FILES])) return 0;
  NSMutableArray<NSPasteboardItem *> *writeItems = [NSMutableArray array];
  if (c->parts[KB_FMT_FILES]) {
    Blob *files = c->parts[KB_FMT_FILES];
    const char *p = (const char *)files->bytes;
    size_t left = (size_t)files->size;
    if (plain) {
      NSMutableString *joined = [NSMutableString string];
      int count = 0;
      while (left > 0 && count < KB_MAX_FILES) {
        size_t slen = strnlen(p, left);
        if (slen == left) break;
        if (slen > 0) {
          NSString *s = utf8(p, (int)slen);
          if (s.length) {
            if (joined.length) [joined appendString:@"\n"];
            [joined appendString:s];
            ++count;
          }
        }
        p += slen + 1;
        left -= slen + 1;
      }
      if (!joined.length) return 0;
      NSPasteboardItem *item = [NSPasteboardItem new];
      if (![item setString:joined forType:NSPasteboardTypeString]) return 0;
      if (![item setString:@"1" forType:own]) return 0;
      [writeItems addObject:item];
    } else {
      NSFileManager *fm = NSFileManager.defaultManager;
      int count = 0;
      while (left > 0 && count < KB_MAX_FILES) {
        size_t slen = strnlen(p, left);
        if (slen == left) break;
        if (slen > 0) {
          NSString *path = utf8(p, (int)slen);
          if (path.length && [fm fileExistsAtPath:path]) {
            NSPasteboardItem *item = [NSPasteboardItem new];
            NSURL *url = [NSURL fileURLWithPath:path];
            if (!url.absoluteString.length || ![item setString:url.absoluteString forType:NSPasteboardTypeFileURL]) return 0;
            if (!writeItems.count && ![item setString:@"1" forType:own]) return 0;
            [writeItems addObject:item];
            ++count;
          }
        }
        p += slen + 1;
        left -= slen + 1;
      }
      if (!writeItems.count) return 0;
    }
  } else {
    NSPasteboardItem *item = [NSPasteboardItem new];
    NSArray *types = formats();
    for (int i = 0; i < KB_FMT_V1_FORMATS; ++i) {
      Blob *part = c->parts[i];
      if (!part || (plain && i != KB_FMT_TEXT)) continue;
      NSData *d = [NSData dataWithBytes:part->bytes length:part->size];
      if (![item setData:d forType:types[i]]) return 0;
    }
    if (![item setString:@"1" forType:own]) return 0;
    [writeItems addObject:item];
  }
  [pb clearContents];
  if (![pb writeObjects:writeItems]) return 0;
  NSInteger seq = pb.changeCount;
  if (!owns_write(pb, seq)) return 0;
  reset_monitor(ticket() != 0, seq);
  int result = 1;
  if (paste && destination && rememberedWindow && rememberedField) {
    pendingBoard = pb;
    attempt = begin_paste(seq, now_ms());
    result = try_paste(YES);
  }
  return result == 1 && !owns_write(pb, seq) ? 0 : result;
}
int kb_put(int id, int plain, int paste) {
  if (attempt.written) cancel_paste();
  Clip *c = acquire_clip(id);
  int result = c ? restore(NSPasteboard.generalPasteboard, c, plain, paste) : 0;
  release_clip(c);
  if (result != 3) cancel_paste();
  return result;
}

int kb_put_ticket(int ticket_id, int plain, int paste) {
  @autoreleasepool {
    if (attempt.written) cancel_paste();
    Clip *c = take_prepared_ticket(ticket_id);
    int result = c ? restore(NSPasteboard.generalPasteboard, c, plain, paste) : 0;
    drop(c);
    if (result != 3) cancel_paste();
    return result;
  }
}

Blob *kb_encode_text_payload(const char *s, int n) {
  @autoreleasepool {
    if (!s || n <= 0 || n > KB_MAX_ENTRY || memchr(s, 0, n) || !utf8(s, n)) return NULL;
    Clip *c = new_clip(NULL);
    Blob *out = (c && add_part(c, KB_FMT_TEXT, s, (size_t)n)) ? serialize_payload(c) : NULL;
    drop(c);
    return out;
  }
}

Blob *kb_decode_text_payload(const unsigned char *payload, int n) {
  if (!payload || n <= 0) return NULL;
  Clip *c = deserialize_payload(payload, (size_t)n, NULL, 0);
  Blob *out = (c && c->parts[KB_FMT_TEXT] && c->parts[KB_FMT_TEXT]->size > 0)
              ? blob(c->parts[KB_FMT_TEXT]->bytes, (size_t)c->parts[KB_FMT_TEXT]->size)
              : NULL;
  drop(c);
  return out;
}

static int copy_text(NSPasteboard *pb, const char *s, int n) {
  cancel_paste();
  if (!s || n <= 0 || n > KB_MAX_ENTRY || memchr(s, 0, n) || !utf8(s, n)) return 0;
  Clip *c = new_clip(NULL);
  int ok = add_part(c, KB_FMT_TEXT, s, n) && restore(pb, c, 1, 0);
  drop(c);
  return ok;
}
int kb_copy_text(const char *s, int n) {
  if (n <= 0) { cancel_paste(); return 0; }
  return copy_text(NSPasteboard.generalPasteboard, s, n);
}

int kb_put_text(const char *s, int n, int paste) {
  @autoreleasepool {
    if (attempt.written) cancel_paste();
    if (!s || n <= 0 || n > KB_MAX_ENTRY || memchr(s, 0, n) || !utf8(s, n)) {
      cancel_paste();
      return 0;
    }
    Clip *c = new_clip(NULL);
    int result = c && add_part(c, KB_FMT_TEXT, s, n) ? restore(NSPasteboard.generalPasteboard, c, 1, paste) : 0;
    drop(c);
    if (result != 3) cancel_paste();
    return result;
  }
}

Blob *kb_format_unix_local(int64_t secs) {
  if (secs < 0 || secs > 253402300799LL) return NULL;
  time_t t = (time_t)secs;
  struct tm lt;
  if (!localtime_r(&t, &lt)) return NULL;
  long off = lt.tm_gmtoff;
  char sign = off < 0 ? '-' : '+';
  long aoff = off < 0 ? -off : off;
  long oh = aoff / 3600;
  long om = (aoff % 3600) / 60;
  char buf[64];
  int n = snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d (UTC%c%02ld:%02ld)",
                   lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                   lt.tm_hour, lt.tm_min, lt.tm_sec, sign, oh, om);
  return (n > 0 && n < (int)sizeof(buf)) ? blob(buf, (size_t)n) : NULL;
}

static NSString *kb_known_folder_path(int which) {
  NSSearchPathDirectory dir = which == 0 ? NSDownloadsDirectory : NSDesktopDirectory;
  return NSSearchPathForDirectoriesInDomains(dir, NSUserDomainMask, YES).firstObject;
}

static int run_pmset(NSString *argument) {
  NSTask *task = [NSTask new];
  task.executableURL = [NSURL fileURLWithPath:@"/usr/bin/pmset"];
  task.arguments = @[argument];
  if (![task launchAndReturnError:NULL]) return 0;
  [task waitUntilExit];
  return task.terminationReason == NSTaskTerminationReasonExit && task.terminationStatus == 0;
}

int kb_system_action(const char *action, int n) {
  @autoreleasepool {
    if (!action || n <= 0 || n > 64 || memchr(action, 0, n)) return 0;
    if (n == 4 && !memcmp(action, "lock", 4)) {
      typedef void (*sac_lock_fn)(void);
      static sac_lock_fn lock_screen;
      static dispatch_once_t once;
      dispatch_once(&once, ^{
        void *h = dlopen("/System/Library/PrivateFrameworks/login.framework/login", RTLD_LAZY);
        if (h) lock_screen = (sac_lock_fn)dlsym(h, "SACLockScreenImmediate");
      });
      if (!lock_screen) return run_pmset(@"displaysleepnow");
      lock_screen();
      return 1;
    }
    if (n == 5 && !memcmp(action, "sleep", 5)) return run_pmset(@"sleepnow");
    if (n == 11 && !memcmp(action, "empty-trash", 11)) {
      NSURL *trash = [NSURL fileURLWithPath:[NSHomeDirectory() stringByAppendingPathComponent:@".Trash"] isDirectory:YES];
      return [NSWorkspace.sharedWorkspace openURL:trash] ? 1 : 0;
    }
    if (n == 14 && !memcmp(action, "open-downloads", 14)) {
      NSString *p = kb_known_folder_path(0);
      if (!p.length) return 0;
      return [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:p isDirectory:YES]] ? 1 : 0;
    }
    if (n == 12 && !memcmp(action, "open-desktop", 12)) {
      NSString *p = kb_known_folder_path(1);
      if (!p.length) return 0;
      return [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:p isDirectory:YES]] ? 1 : 0;
    }
    return 0;
  }
}

// Only Windows builds before 0.1.4 kept a launch-at-login entry of their own.
int kb_take_legacy_run_entry(void) { return 0; }

static NSString *write_clip_image(Clip *c) {
  if (!c) return nil;
  Blob *src = NULL;
  NSString *ext = nil;
  if (c->parts[KB_FMT_PNG]) {
    src = c->parts[KB_FMT_PNG];
    ext = @"png";
  } else if (c->parts[KB_FMT_BITMAP]) {
    src = c->parts[KB_FMT_BITMAP];
    ext = @"tiff";
  } else if (c->thumb) {
    src = c->thumb;
    ext = @"png";
  }
  if (!src || src->size <= 0) return nil;
  NSString *name = [NSString stringWithFormat:@"kitebar-clip-%d.%@", c->id, ext];
  NSString *path = [NSTemporaryDirectory() stringByAppendingPathComponent:name];
  NSData *data = [NSData dataWithBytesNoCopy:src->bytes length:(NSUInteger)src->size freeWhenDone:NO];
  return [data writeToFile:path options:NSDataWritingAtomic error:nil] ? path : nil;
}

int kb_open_clip_image(int id) {
  @autoreleasepool {
    Clip *c = acquire_clip(id);
    if (!c) return 0;
    NSString *path = write_clip_image(c);
    release_clip(c);
    if (!path.length) return 0;
    return [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:path]] ? 1 : 0;
  }
}

int kb_open_clip_payload(int clip_id, const unsigned char *payload, int n, const unsigned char *thumb, int tn) {
  @autoreleasepool {
    if (!payload || n <= 0) return 0;
    Clip *c = deserialize_payload(payload, (size_t)n, thumb, tn > 0 ? (size_t)tn : 0);
    if (!c) return 0;
    c->id = clip_id > 0 ? clip_id : 1;
    NSString *path = write_clip_image(c);
    drop(c);
    if (!path.length) return 0;
    return [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:path]] ? 1 : 0;
  }
}

static Blob *ocr_image_bytes(const void *bytes, size_t n) {
  if (!bytes || !n) return NULL;
  NSData *data = [NSData dataWithBytesNoCopy:(void *)bytes length:n freeWhenDone:NO];
  CGImageSourceRef src = CGImageSourceCreateWithData((__bridge CFDataRef)data, NULL);
  if (!src) return NULL;
  CGImageRef cg = CGImageSourceCreateImageAtIndex(src, 0, NULL);
  CFRelease(src);
  if (!cg) return NULL;
  VNRecognizeTextRequest *req = [[VNRecognizeTextRequest alloc] init];
  req.recognitionLevel = VNRequestTextRecognitionLevelAccurate;
  req.usesLanguageCorrection = YES;
  if (@available(macOS 13.0, *)) {
    req.automaticallyDetectsLanguage = YES;
  } else {
    req.recognitionLanguages = @[@"zh-Hans", @"zh-Hant", @"en-US"];
  }
  VNImageRequestHandler *handler = [[VNImageRequestHandler alloc] initWithCGImage:cg options:@{}];
  NSError *err = nil;
  BOOL ok = [handler performRequests:@[req] error:&err];
  CGImageRelease(cg);
  if (!ok || req.results.count == 0) return NULL;
  NSMutableString *joined = [NSMutableString string];
  for (VNRecognizedTextObservation *obs in req.results) {
    VNRecognizedText *top = [obs topCandidates:1].firstObject;
    if (!top.string.length) continue;
    if (joined.length) [joined appendString:@"\n"];
    [joined appendString:top.string];
    if (joined.length >= KB_MAX_TEXT) break;
  }
  if (!joined.length) return NULL;
  char bounded[KB_MAX_TEXT + 1] = {0};
  prefix(bounded, joined.UTF8String, KB_MAX_TEXT);
  size_t out_len = strlen(bounded);
  if (!out_len || is_private_key_block(bounded, out_len)) return NULL;
  return blob(bounded, out_len);
}

static Blob *ocr_clip(Clip *c) {
  if (!c) return NULL;
  Blob *src = c->parts[KB_FMT_PNG] ? c->parts[KB_FMT_PNG]
            : c->parts[KB_FMT_BITMAP] ? c->parts[KB_FMT_BITMAP]
            : c->thumb;
  return src && src->size > 0 ? ocr_image_bytes(src->bytes, (size_t)src->size) : NULL;
}

Blob *kb_ocr_token(int token) {
  @autoreleasepool {
    Clip *c = take_ocr_token(token);
    if (!c) return NULL;
    Blob *out = ocr_clip(c);
    drop(c);
    return out;
  }
}

int64_t kb_payload_image_dims(const unsigned char *payload, int n) {
  @autoreleasepool {
    if (!payload || n <= 0) return 0;
    Clip *c = deserialize_payload(payload, (size_t)n, NULL, 0);
    if (!c) return 0;
    Blob *src = c->parts[KB_FMT_PNG] ? c->parts[KB_FMT_PNG] : c->parts[KB_FMT_BITMAP];
    int64_t packed = 0;
    if (src && src->size > 0) {
      NSData *data = [NSData dataWithBytesNoCopy:src->bytes length:(NSUInteger)src->size freeWhenDone:NO];
      NSDictionary *opts = @{(__bridge NSString *)kCGImageSourceShouldCache: @NO};
      CGImageSourceRef img = CGImageSourceCreateWithData((__bridge CFDataRef)data, (__bridge CFDictionaryRef)opts);
      if (img) {
        NSDictionary *meta = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(img, 0, NULL));
        CFRelease(img);
        long long w = [meta[(__bridge NSString *)kCGImagePropertyPixelWidth] longLongValue];
        long long h = [meta[(__bridge NSString *)kCGImagePropertyPixelHeight] longLongValue];
        int orient = [meta[(__bridge NSString *)kCGImagePropertyOrientation] intValue];
        if (orient >= 5 && orient <= 8) {
          long long tmp = w; w = h; h = tmp;
        }
        if (w > 0 && h > 0 && w <= KB_MAX_PIXELS / h) {
          packed = ((int64_t)w << 32) | (int64_t)h;
        }
      }
    }
    drop(c);
    return packed;
  }
}

Blob *kb_normalize_image(const unsigned char *raw, int n, int max_px, int as_jpeg) {
  @autoreleasepool {
    if (!raw || n <= 0 || n > (32 << 20) || max_px < 16 || max_px > 2048) return NULL;
    NSData *data = [NSData dataWithBytesNoCopy:(void *)raw length:(NSUInteger)n freeWhenDone:NO];
    NSDictionary *opts = @{(__bridge NSString *)kCGImageSourceShouldCache: @NO};
    CGImageSourceRef src = CGImageSourceCreateWithData((__bridge CFDataRef)data, (__bridge CFDictionaryRef)opts);
    if (!src) return NULL;
    size_t count = CGImageSourceGetCount(src);
    if (!count) { CFRelease(src); return NULL; }
    // For multi-resolution ICO files, prefer the smallest frame >= max_px (clean downscale), else largest < max_px.
    size_t best_idx = 0;
    long long best_score = -1;
    long long bw = 0, bh = 0;
    size_t scan_limit = count > 16 ? 16 : count;
    for (size_t i = 0; i < scan_limit; ++i) {
      NSDictionary *meta = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(src, i, NULL));
      long long w = [meta[(__bridge NSString *)kCGImagePropertyPixelWidth] longLongValue];
      long long h = [meta[(__bridge NSString *)kCGImagePropertyPixelHeight] longLongValue];
      int orient = [meta[(__bridge NSString *)kCGImagePropertyOrientation] intValue];
      if (orient >= 5 && orient <= 8) { long long t = w; w = h; h = t; }
      if (w <= 0 || h <= 0 || w > KB_MAX_PIXELS / h) continue;
      long long side = w > h ? w : h;
      long long score = side >= max_px ? (200000000LL - side) : (100000000LL + side);
      if (score > best_score) {
        best_score = score;
        best_idx = i;
        bw = w;
        bh = h;
      }
    }
    if (best_score < 0 || bw <= 0 || bh <= 0) { CFRelease(src); return NULL; }
    long long side = bw > bh ? bw : bh;
    long long target_max = side > max_px ? max_px : side;
    NSDictionary *scale = @{
      (__bridge NSString *)kCGImageSourceCreateThumbnailFromImageAlways: @YES,
      (__bridge NSString *)kCGImageSourceThumbnailMaxPixelSize: @(target_max),
      (__bridge NSString *)kCGImageSourceCreateThumbnailWithTransform: @YES,
    };
    CGImageRef img = CGImageSourceCreateThumbnailAtIndex(src, best_idx, (__bridge CFDictionaryRef)scale);
    CFRelease(src);
    if (!img) return NULL;
    size_t ow = CGImageGetWidth(img);
    size_t oh = CGImageGetHeight(img);
    if (!ow || !oh || ow > (size_t)max_px + 1 || oh > (size_t)max_px + 1) {
      CGImageRelease(img);
      return NULL;
    }
    uint8_t flags = 0;
    CGImageRef final_img = img;
    CGImageRef flat_img = NULL;
    if (!as_jpeg) {
      CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
      unsigned char *rgba = calloc(ow * oh, 4);
      CGContextRef ctx = rgba ? CGBitmapContextCreate(rgba, ow, oh, 8, ow * 4, cs,
                                                      (CGBitmapInfo)kCGImageAlphaPremultipliedLast) : NULL;
      CGColorSpaceRelease(cs);
      if (ctx) {
        CGContextDrawImage(ctx, CGRectMake(0, 0, (CGFloat)ow, (CGFloat)oh), img);
        flags = kb_detect_dark_glyph(rgba, ow * oh, 0, 1);
        CGContextRelease(ctx);
      }
      free(rgba);
    } else {
      CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
      CGContextRef ctx = CGBitmapContextCreate(NULL, ow, oh, 8, 0, cs,
                                               (CGBitmapInfo)kCGImageAlphaNoneSkipLast);
      CGColorSpaceRelease(cs);
      if (ctx) {
        CGContextSetRGBFillColor(ctx, 1.0, 1.0, 1.0, 1.0);
        CGContextFillRect(ctx, CGRectMake(0, 0, (CGFloat)ow, (CGFloat)oh));
        CGContextDrawImage(ctx, CGRectMake(0, 0, (CGFloat)ow, (CGFloat)oh), img);
        flat_img = CGBitmapContextCreateImage(ctx);
        CGContextRelease(ctx);
        if (flat_img) final_img = flat_img;
      }
    }
    NSMutableData *out_data = [NSMutableData data];
    CFStringRef uti = as_jpeg ? CFSTR("public.jpeg") : CFSTR("public.png");
    CGImageDestinationRef sink = CGImageDestinationCreateWithData((__bridge CFMutableDataRef)out_data, uti, 1, NULL);
    Blob *res = NULL;
    if (sink) {
      NSDictionary *enc_opts = as_jpeg ? @{(__bridge NSString *)kCGImageDestinationLossyCompressionQuality: @0.82} : nil;
      CGImageDestinationAddImage(sink, final_img, (__bridge CFDictionaryRef)enc_opts);
      if (CGImageDestinationFinalize(sink) && out_data.length > 0 && out_data.length <= KB_MAX_PREVIEW) {
        res = kb_pack_normalized_image((uint32_t)ow, (uint32_t)oh, flags, out_data.bytes, out_data.length);
      }
      CFRelease(sink);
    }
    if (flat_img) CGImageRelease(flat_img);
    CGImageRelease(img);
    return res;
  }
}

Blob *kb_panel_backdrop_geom(int pad_l, int pad_t, int min_w, int min_h) {
  (void)pad_l;
  (void)pad_t;
  (void)min_w;
  (void)min_h;
  return NULL;
}
