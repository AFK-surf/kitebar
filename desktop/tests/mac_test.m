#define KB_TEST_CAPTURE 1
static unsigned frontReads;
#import "../native/mac.m"
#include "history.h"

static void test_focus(void) {
  NSObject *window = [NSObject new], *field = [NSObject new], *other = [NSObject new];
  rememberedWindow = window;
  assert(observed_focus(YES, YES, window, field) == KB_OTHER);
  rememberedField = field;
  assert(observed_focus(NO, NO, nil, nil) == KB_RETURNING);
  assert(observed_focus(YES, YES, window, nil) == KB_ARRIVING);
  assert(observed_focus(YES, YES, nil, field) == KB_ARRIVING);
  assert(observed_focus(YES, NO, window, field) == KB_ARRIVING);
  assert(observed_focus(NO, NO, other, nil) == KB_OTHER);
  assert(observed_focus(YES, YES, window, other) == KB_OTHER);
  assert(observed_focus(YES, YES, window, field) == KB_READY);
  cancel_paste();
  puts("incomplete capture, returning focus, changed window and field guards passed");
}

static void test_budget(NSData *image) {
  NSData *url = [@"https://example.com/" dataUsingEncoding:NSUTF8StringEncoding];
  size_t part = sizeof(Blob) + url.length;
  for (int missing = 0; missing <= 1; ++missing) {
    Clip *c = new_clip(NULL);
    // Simulate earlier formats leaving exactly two slots, or one byte less.
    c->cost = KB_MAX_ENTRY - 2 * part + missing;
    capture_part(c, KB_FMT_URL, url);
    assert(c->parts[KB_FMT_TEXT] && !strcmp(c->text, "https://example.com/"));
    assert(!!c->parts[KB_FMT_URL] == !missing && c->cost <= KB_MAX_ENTRY);
    drop(c);
  }
  Blob *preview = thumbnail(image, NULL, NULL);
  assert(preview);
  size_t both = image.length + preview->size + 2 * sizeof(Blob);
  free(preview);
  for (int missing = 0; missing <= 1; ++missing) {
    Clip *c = example(1);
    c->cost = KB_MAX_ENTRY - both + missing;
    capture_part(c, KB_FMT_PNG, image);
    assert(!!c->thumb == !missing && !!c->parts[KB_FMT_PNG] == !missing);
    insert(c);
    assert(length == 1 && !strcmp(history[0]->text, "copy-1"));
    assert(used == (missing ? KB_MAX_ENTRY - both + 1 : KB_MAX_ENTRY));
    kb_clear();
  }
  puts("URL and image plus preview exact fit and one-byte overflow preserved text");
}

static void copy_source_fixture(NSPasteboard *pb, NSData *marker, NSString *frontmost) {
  [pb clearContents];
  NSPasteboardItem *item = [NSPasteboardItem new];
  assert([item setString:@"same text" forType:NSPasteboardTypeString]);
  if (marker) assert([item setData:marker forType:@"org.nspasteboard.source"]);
  assert([pb writeObjects:@[item]]);
  observe(pb, frontmost);
  assert(length == 1 && !strcmp(history[0]->text, "same text"));
}

static void test_sources(NSPasteboard *pb) {
  NSString *other = @"Other App";
  NSString *identifier = @"org.example.Copy-Fixture2";
  copy_source_fixture(pb, [identifier dataUsingEncoding:NSUTF8StringEncoding], other);
  assert(!strcmp(history[0]->source, identifier.UTF8String));
  int idBefore = history[0]->id;
  Rows *before = kb_clips();
  copy_source_fixture(pb, nil, other);
  assert(history[0]->id == idBefore && !strcmp(history[0]->source, "Other App（推测）"));
  assert(!strcmp(kb_second(before, 0), identifier.UTF8String));
  kb_release(before);
  NSString *longName = [@"" stringByPaddingToLength:100 withString:@"图" startingAtIndex:0];
  copy_source_fixture(pb, nil, longName);
  assert([[NSString stringWithUTF8String:history[0]->source] hasSuffix:@"（推测）"]);
  copy_source_fixture(pb, nil, nil);
  assert(!history[0]->source[0]);

  NSString *longID = [@"org." stringByPaddingToLength:256 withString:@"a" startingAtIndex:0];
  for (NSData *marker in @[[NSData data], [NSData dataWithBytes:"org.\xff" length:5],
                           [NSData dataWithBytes:"org.\0app" length:8],
                           [@"org.example.\nApp" dataUsingEncoding:NSUTF8StringEncoding],
                           [@"org..example" dataUsingEncoding:NSUTF8StringEncoding],
                           [@"org.example/App" dataUsingEncoding:NSUTF8StringEncoding],
                           [longID dataUsingEncoding:NSUTF8StringEncoding]]) {
    copy_source_fixture(pb, marker, other);
    assert(!history[0]->source[0]);
  }
  // Exercise the setString: convention and a local display name if Finder
  // is running. This also works on a machine with no logged-in desktop.
  [pb clearContents];
  NSPasteboardItem *item = [NSPasteboardItem new];
  assert([item setString:@"same text" forType:NSPasteboardTypeString]);
  assert([item setString:@"com.apple.finder" forType:@"org.nspasteboard.source"]);
  assert([pb writeObjects:@[item]]);
  observe(pb, other);
  NSString *finder = [NSRunningApplication runningApplicationsWithBundleIdentifier:@"com.apple.finder"].firstObject.localizedName;
  assert(length == 1 && !strcmp(history[0]->source, finder.length ? finder.UTF8String : "com.apple.finder"));
  assert(history[0]->id == idBefore);
  kb_clear();
  puts("source marker, deduplication, inferred and unknown sources passed");
}

static void test_pasteboard(void) {
  dispatch_queue_t queue = capture_queue();
  for (int i = 0; i < 2; ++i) {
    assert(kb_monitor(1) && activationToken && queue == capture_queue());
    assert(kb_monitor(0) && !activationToken);
  }
  dispatch_sync(queue, ^{});
  NSPasteboard *pb = [NSPasteboard pasteboardWithUniqueName];
  assert([pb setString:@"before" forType:NSPasteboardTypeString]);
  reset_monitor(1, pb.changeCount);
  unsigned before = frontReads;
  cache_front_name(@"First");
  observe(pb, nil);
  assert(!length && before == frontReads);
  copy_source_fixture(pb, nil, nil);
  assert(!strcmp(history[0]->source, "First（推测）"));
  cache_front_name(@"Second");
  copy_source_fixture(pb, nil, nil);
  assert(!strcmp(history[0]->source, "Second（推测）") && frontReads == before + 2);
  cache_front_name(nil);
  kb_clear();
  for (NSString *type in @[@"org.nspasteboard.ConcealedType", @"org.nspasteboard.TransientType",
                           @"org.nspasteboard.AutoGeneratedType", own]) {
    [pb clearContents];
    NSPasteboardItem *privateItem = [NSPasteboardItem new];
    [privateItem setString:@"private" forType:NSPasteboardTypeString];
    [privateItem setString:@"1" forType:type];
    [privateItem setString:@"org.example.Private" forType:@"org.nspasteboard.source"];
    assert([pb writeObjects:@[privateItem]]);
    observe(pb, @"Fixture");
    assert(!length);
  }
  test_sources(pb);
  [pb clearContents];
  assert([pb setString:@"https://example.com/path" forType:NSPasteboardTypeURL]);
  observe(pb, @"Fixture");
  assert(length == 1 && !strcmp(history[0]->text, "https://example.com/path"));
  assert(history[0]->parts[KB_FMT_TEXT] && history[0]->parts[KB_FMT_URL]);
  kb_clear();
  [pb clearContents];
  NSPasteboardItem *item = [NSPasteboardItem new];
  [item setString:@"中文 🌏" forType:NSPasteboardTypeString];
  [item setString:@"<b>test</b>" forType:NSPasteboardTypeHTML];
  assert([pb writeObjects:@[item]]);
  observe(pb, @"Fixture");
  assert(length == 1 && !strcmp(history[0]->text, "中文 🌏"));
  assert(restore(pb, history[0], 0, 0) == 1);
  assert([[pb stringForType:NSPasteboardTypeHTML] isEqual:@"<b>test</b>"]);
  assert(restore(pb, history[0], 1, 0) == 1);
  assert(![pb.types containsObject:NSPasteboardTypeHTML]);
  assert([[pb stringForType:NSPasteboardTypeString] isEqual:@"中文 🌏"]);
  observe(pb, @"Fixture");
  assert(length == 1);
  CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
  CGContextRef ctx = CGBitmapContextCreate(NULL, 512, 512, 8, 0, space, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
  CGImageRef image = CGBitmapContextCreateImage(ctx);
  Blob *b = png(image);
  [pb clearContents];
  assert([pb setData:[NSData dataWithBytes:b->bytes length:b->size] forType:NSPasteboardTypePNG]);
  observe(pb, @"Fixture");
  assert(length == 2 && history[0]->thumb && history[0]->thumb->size < b->size);
  assert(history[0]->img_w == 512 && history[0]->img_h == 512);
  {
    Blob *env = serialize_captured_clip(history[0]);
    assert(env && env->size > 36 && (get_u32_le(env->bytes + 8) & 3u) == 3u);
    assert(get_u32_le(env->bytes + env->size - 8) == 512u && get_u32_le(env->bytes + env->size - 4) == 512u);
    kb_free(env);
    Blob *pay = serialize_payload(history[0]);
    assert(pay && kb_payload_image_dims(pay->bytes, pay->size) == (((int64_t)512 << 32) | 512));
    kb_free(pay);
  }
  assert(restore(pb, history[0], 1, 0) == 0 && restore(pb, history[0], 0, 0) == 1);
  NSData *d = [pb dataForType:NSPasteboardTypePNG];
  assert(d.length == (size_t)b->size && !memcmp(d.bytes, b->bytes, d.length));
  kb_free(b);
  CGImageRelease(image);
  CGContextRelease(ctx);
  CGColorSpaceRelease(space);
  assert(copy_text(pb, "test path", 9));
  assert([pb.types containsObject:own]);
  assert([[pb stringForType:NSPasteboardTypeString] isEqual:@"test path"]);
  observe(pb, @"Fixture");
  assert(length == 2);
  pendingBoard = pb;
  attempt = begin_paste(pb.changeCount, now_ms());
  assert(copy_text(pb, "another", 7));
  assert(!attempt.written && kb_retry_paste() == 1);
  pendingBoard = pb;
  attempt = begin_paste(pb.changeCount, now_ms());
  [pb clearContents];
  assert([pb setString:@"changed" forType:NSPasteboardTypeString]);
  NSInteger changed = pb.changeCount;
  assert(!owns_write(pb, changed) && !owns_write(pb, attempt.written));
  assert(kb_retry_paste() == 1 && kb_retry_paste() == 1 && pb.changeCount == changed);
  assert([[pb stringForType:NSPasteboardTypeString] isEqual:@"changed"]);
  reset_monitor(0, 0);
  kb_clear();
  [pb releaseGlobally];
  test_budget(d);
  puts("isolated pasteboard, rich and plain text, opt-in, private markers, images and self-write passed");
}

static void test_file_refs(void) {
  NSFileManager *fm = NSFileManager.defaultManager;
  NSString *dir = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
  assert([fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil]);
  NSString *pngPath = [dir stringByAppendingPathComponent:@"clip_demo.png"];
  NSString *vidPath = [dir stringByAppendingPathComponent:@"demo.mp4"];

  CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
  CGContextRef ctx = CGBitmapContextCreate(NULL, 128, 128, 8, 0, space, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
  CGContextSetRGBFillColor(ctx, 0.2, 0.4, 0.8, 1.0);
  CGContextFillRect(ctx, CGRectMake(0, 0, 128, 128));
  CGImageRef img = CGBitmapContextCreateImage(ctx);
  Blob *b = png(img);
  assert(b && [[NSData dataWithBytes:b->bytes length:(NSUInteger)b->size] writeToFile:pngPath atomically:YES]);
  kb_free(b);
  CGImageRelease(img);
  CGContextRelease(ctx);
  CGColorSpaceRelease(space);
  assert([[@"ftypmp42" dataUsingEncoding:NSUTF8StringEncoding] writeToFile:vidPath atomically:YES]);

  NSPasteboard *pb = [NSPasteboard pasteboardWithUniqueName];
  kb_clear();
  reset_monitor(1, pb.changeCount);

  // Single file via fileReferenceURL (file:///.file/id=...) resolves to POSIX path and generates thumbnail.
  NSURL *pngURL = [NSURL fileURLWithPath:pngPath];
  NSURL *refURL = pngURL.fileReferenceURL ?: pngURL;
  NSString *expectedPng = (refURL.filePathURL ?: pngURL).path;
  [pb clearContents];
  NSPasteboardItem *one = [NSPasteboardItem new];
  assert([one setString:refURL.absoluteString forType:NSPasteboardTypeFileURL]);
  assert([pb writeObjects:@[one]]);
  observe(pb, @"Finder");
  assert(length == 1 && history[0]->parts[KB_FMT_FILES] && !history[0]->parts[KB_FMT_TEXT]);
  assert(!strcmp(history[0]->text, expectedPng.UTF8String));
  assert(history[0]->thumb && history[0]->thumb->size > 8 && !memcmp(history[0]->thumb->bytes, "\x89PNG", 4));
  Rows *rows = kb_clips();
  assert(kb_count(rows) == 1 && !kb_image(rows, 0));
  kb_release(rows);
  {
    Blob *env = serialize_captured_clip(history[0]);
    assert(env && env->size > 28 && (get_u32_le(env->bytes + 8) & 5u) == 5u);
    kb_free(env);
    Blob *pay = serialize_payload(history[0]);
    assert(pay && pay->size > 44 && !memcmp(pay->bytes, "KBPF", 4) && get_u32_le(pay->bytes + 4) == 2u);
    Clip *rt = deserialize_payload(pay->bytes, (size_t)pay->size, history[0]->thumb->bytes, (size_t)history[0]->thumb->size);
    assert(rt && rt->parts[KB_FMT_FILES] && duplicate(rt, history[0]));
    drop(rt);
    kb_free(pay);
  }
  assert(restore(pb, history[0], 0, 0) == 1);
  assert(pb.pasteboardItems.count == 1 && [pb.types containsObject:own]);
  NSURL *restoredURL = [NSURL URLWithString:[pb.pasteboardItems.firstObject stringForType:NSPasteboardTypeFileURL]];
  assert(restoredURL.isFileURL && [restoredURL.path isEqual:expectedPng]);
  assert(restore(pb, history[0], 1, 0) == 1);
  assert([[pb stringForType:NSPasteboardTypeString] isEqual:expectedPng]);

  // Multi-item Finder selection: captures all items, skips single-file thumb, restores surviving subset, rejects all-deleted.
  kb_clear();
  NSURL *vidURL = [NSURL fileURLWithPath:vidPath];
  [pb clearContents];
  NSPasteboardItem *it1 = [NSPasteboardItem new];
  NSPasteboardItem *it2 = [NSPasteboardItem new];
  assert([it1 setString:vidURL.absoluteString forType:NSPasteboardTypeFileURL]);
  assert([it2 setString:pngURL.absoluteString forType:NSPasteboardTypeFileURL]);
  NSArray<NSPasteboardItem *> *twoItems = @[it1, it2];
  assert([pb writeObjects:twoItems]);
  observe(pb, @"Finder");
  assert(length == 1 && history[0]->parts[KB_FMT_FILES] && !history[0]->thumb);
  NSString *joined = [NSString stringWithFormat:@"%@\n%@", vidURL.path, pngURL.path];
  assert(!strcmp(history[0]->text, joined.UTF8String));
  assert(restore(pb, history[0], 0, 0) == 1 && pb.pasteboardItems.count == 2);
  assert(restore(pb, history[0], 1, 0) == 1 && [[pb stringForType:NSPasteboardTypeString] isEqual:joined]);

  assert([fm removeItemAtPath:vidPath error:nil]);
  assert(restore(pb, history[0], 0, 0) == 1 && pb.pasteboardItems.count == 1);
  assert([fm removeItemAtPath:pngPath error:nil]);
  assert(restore(pb, history[0], 0, 0) == 0);
  assert(restore(pb, history[0], 1, 0) == 1 && [[pb stringForType:NSPasteboardTypeString] isEqual:joined]);

  reset_monitor(0, 0);
  kb_clear();
  [pb releaseGlobally];
  assert([fm removeItemAtPath:dir error:nil]);
  puts("macOS NSPasteboardTypeFileURL single/multi file capture, KBPF v2 roundtrip, thumbnail and missing-file guard passed");
}

int main(int argc, const char *argv[]) {
  @autoreleasepool {
    if (argc == 2 && !strcmp(argv[1], "--pasteboard-only")) {
      test_pasteboard();
      return 0;
    }
    test_history();
    test_focus();
    NSFileManager *fm = NSFileManager.defaultManager;
    NSString *finder = @"/System/Library/CoreServices/Finder.app";
    NSString *utilities = @"/System/Applications/Utilities";
    NSString *safari = @"/Applications/Safari.app";
    Rows *apps = kb_apps();
    NSMutableArray *paths = [@[finder, [utilities stringByAppendingPathComponent:@"Terminal.app"]] mutableCopy];
    if ([fm fileExistsAtPath:safari]) [paths addObject:safari];
    for (NSString *path in paths) {
      const char *s = path.UTF8String;
      assert(known(s, (int)strlen(s)));
      Blob *icon = kb_icon(s, (int)strlen(s));
      assert(kb_size(icon) > 8 && !memcmp(icon->bytes, "\x89PNG", 4));
      printf("indexed %s with PNG (%d bytes)\n", path.lastPathComponent.UTF8String, kb_size(icon));
      kb_free(icon);
    }
    kb_release(apps);

    NSString *folder = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
    assert([fm createDirectoryAtPath:folder withIntermediateDirectories:NO attributes:nil error:nil]);
    NSString *alias = [folder stringByAppendingPathComponent:@"Alias.app"];
    assert([fm createSymbolicLinkAtPath:alias withDestinationPath:finder error:nil]);
    assert([fm createSymbolicLinkAtPath:[folder stringByAppendingPathComponent:@"LinkedDirectory"]
                      withDestinationPath:utilities error:nil]);
    assert([fm createSymbolicLinkAtPath:[folder stringByAppendingPathComponent:@".Hidden.app"]
                      withDestinationPath:finder error:nil]);
    apps = new_rows();
    scan(apps, @[folder]);
    publish(apps);
    assert(kb_count(apps) == 1);
    // NSTemporaryDirectory may spell /private/var as /var. Normalize the
    // parent only: resolving the final link would hide a wrong catalogue ID.
    const char *s = kb_second(apps, 0);
    NSString *indexed = [NSString stringWithUTF8String:s];
    assert([indexed.lastPathComponent isEqual:alias.lastPathComponent]);
    assert([indexed.stringByDeletingLastPathComponent.stringByStandardizingPath
            isEqual:folder.stringByStandardizingPath]);
    Blob *aliasIcon = kb_icon(s, (int)strlen(s));
    assert(kb_size(aliasIcon) > 8);
    kb_free(aliasIcon);
    assert([fm removeItemAtPath:alias error:nil]);
    assert([fm createSymbolicLinkAtPath:alias withDestinationPath:utilities error:nil]);
    assert(!kb_launch(s, (int)strlen(s)));
    assert([fm removeItemAtPath:folder error:nil]);
    kb_release(apps);
    publish(NULL);
    puts("visible app link preserved, directory and hidden links skipped, changed target rejected");
    test_pasteboard();
    test_file_refs();
    assert(!kb_launch("file:///tmp", 11));
    assert(!kb_launch_admin("file:///tmp", 11));
    assert(!kb_icon("unknown", 7));
    assert(kb_take_legacy_run_entry() == 0);
    Blob *ts = kb_format_unix_local(1700000000LL);
    assert(kb_size(ts) >= 29 && memcmp(ts->bytes + 19, " (UTC", 5) == 0);
    kb_free(ts);
    assert(kb_format_unix_local(-1LL) == NULL);
    assert(kb_system_action("unknown-action", 14) == 0);
    assert(kb_system_action("", 0) == 0);
    assert(kb_known_folder_path(0).length > 0);
    assert(kb_known_folder_path(1).length > 0);
    assert(kb_put_text("", 0, 0) == 0);
    {
      NSString *watchDir = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
      assert([fm createDirectoryAtPath:watchDir withIntermediateDirectories:YES attributes:nil error:nil]);
      int beforeGen = atomic_load(&appGeneration);
      assert(start_app_watcher(@[watchDir]));
      NSString *sub = [watchDir stringByAppendingPathComponent:@"Zan"];
      assert([fm createDirectoryAtPath:sub withIntermediateDirectories:YES attributes:nil error:nil]);
      assert([[@"hi" dataUsingEncoding:NSUTF8StringEncoding]
              writeToFile:[sub stringByAppendingPathComponent:@"Zan.app"] atomically:YES]);
      for (int i = 0; i < 60 && atomic_load(&appGeneration) == beforeGen; ++i) usleep(50000);
      assert(atomic_load(&appGeneration) > beforeGen);
      kb_stop_app_watcher();
      assert([fm removeItemAtPath:watchDir error:nil]);
      puts("app directory watcher passed");
    }
    {
      Clip *c = new_clip(NULL);
      c->id = 4242;
      const char pngBytes[] = "\x89PNG\r\n\x1a\nfake";
      assert(add_part(c, KB_FMT_PNG, pngBytes, sizeof(pngBytes) - 1));
      NSString *exported = write_clip_image(c);
      assert(exported.length && [exported hasSuffix:@"kitebar-clip-4242.png"]);
      NSData *readBack = [NSData dataWithContentsOfFile:exported];
      assert(readBack.length == sizeof(pngBytes) - 1 && !memcmp(readBack.bytes, pngBytes, readBack.length));
      assert([fm removeItemAtPath:exported error:nil]);
      drop(c);
      assert(kb_open_clip_image(-1) == 0);
      puts("clip image export passed");
    }
    {
      // Sensitive filtering: excluded bundle IDs and PEM/OpenSSH private key blocks.
      assert(is_excluded_bundle(@"com.apple.Passwords"));
      assert(is_excluded_bundle(@"com.1password.1password"));
      assert(is_excluded_bundle(@"org.keepassxc.keepassxc"));
      assert(!is_excluded_bundle(@"com.apple.Notes"));
      const char *pem = "-----BEGIN OPENSSH PRIVATE KEY-----\nabc123\n-----END OPENSSH PRIVATE KEY-----\n";
      assert(is_private_key_block(pem, strlen(pem)));
      const char *pub = "-----BEGIN PUBLIC KEY-----\nabc123\n-----END PUBLIC KEY-----\n";
      assert(!is_private_key_block(pub, strlen(pub)));
      const char *prose = "example:\n-----BEGIN PRIVATE KEY-----\nabc\n-----END PRIVATE KEY-----";
      assert(!is_private_key_block(prose, strlen(prose)));
      NSPasteboard *pb = [NSPasteboard pasteboardWithUniqueName];
      kb_clear();
      reset_monitor(1, pb.changeCount);
      cache_front_app(@"Passwords", @"com.apple.Passwords");
      [pb clearContents];
      assert([pb setString:@"secret-pass" forType:NSPasteboardTypeString]);
      observe(pb, nil);
      assert(length == 0);
      cache_front_app(@"Notes", @"com.apple.Notes");
      [pb clearContents];
      assert([pb setString:[NSString stringWithUTF8String:pem] forType:NSPasteboardTypeString]);
      observe(pb, nil);
      assert(length == 0);
      [pb clearContents];
      assert([pb setString:@"normal note" forType:NSPasteboardTypeString]);
      observe(pb, nil);
      assert(length == 1);
      kb_clear();
      cache_front_name(nil);
      puts("sensitive filtering passed");
    }
    {
      // Stateless handoff queue + KBPF payload encode + one-shot restore ticket roundtrip.
      NSPasteboard *pb = [NSPasteboard pasteboardWithUniqueName];
      kb_clear();
      kb_set_handoff(1);
      reset_monitor(1, pb.changeCount);
      [pb clearContents];
      assert([pb setString:@"handoff-alpha" forType:NSPasteboardTypeString]);
      observe(pb, @"Notes");
      assert(length == 0);
      Blob *env = kb_take_captured_clip();
      assert(env && env->size > 28 && memcmp(env->bytes, "KBCP", 4) == 0);
      kb_free(env);
      assert(kb_take_captured_clip() == NULL);
      Blob *encoded = kb_encode_text_payload("migrated-pin", 12);
      assert(encoded && encoded->size > 16 && memcmp(encoded->bytes, "KBPF", 4) == 0);
      Blob *decoded = kb_decode_text_payload(encoded->bytes, encoded->size);
      assert(decoded && decoded->size == 12 && !memcmp(decoded->bytes, "migrated-pin", 12));
      kb_free(decoded);
      assert(kb_resolve_target("/Applications/Missing.app", 25) == NULL);
      assert(kb_open_path("/nonexistent-kitebar-path-99999", 31) == 0);
      int tid = kb_prepare_clip(encoded->bytes, encoded->size, NULL, 0);
      assert(tid > 0);
      kb_discard_ticket(tid);
      assert(kb_put_ticket(tid, 0, 0) == 0);
      kb_free(encoded);
      kb_set_handoff(0);
      kb_clear();
      puts("stateless handoff and one-shot ticket passed");
    }
    {
      // Real on-device Apple Vision OCR on a synthesized PNG containing text.
      NSBitmapImageRep *rep = [[NSBitmapImageRep alloc]
          initWithBitmapDataPlanes:NULL pixelsWide:480 pixelsHigh:120 bitsPerSample:8 samplesPerPixel:4
                          hasAlpha:YES isPlanar:NO colorSpaceName:NSCalibratedRGBColorSpace
                       bytesPerRow:0 bitsPerPixel:0];
      NSGraphicsContext *gctx = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
      [NSGraphicsContext saveGraphicsState];
      [NSGraphicsContext setCurrentContext:gctx];
      [[NSColor whiteColor] setFill];
      NSRectFill(NSMakeRect(0, 0, 480, 120));
      NSDictionary *attrs = @{
        NSFontAttributeName: [NSFont boldSystemFontOfSize:48.0],
        NSForegroundColorAttributeName: [NSColor blackColor],
      };
      [@"KITEBAR 2026" drawAtPoint:NSMakePoint(32, 34) withAttributes:attrs];
      [NSGraphicsContext restoreGraphicsState];
      NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
      assert(png.length > 0);
      Clip *c = new_clip("Preview");
      assert(add_part(c, KB_FMT_PNG, png.bytes, png.length));
      Blob *pay = serialize_payload(c);
      drop(c);
      assert(pay && pay->size > 16);
      int tok = kb_stage_ocr_payload(pay->bytes, pay->size, NULL, 0);
      assert(tok > 0);
      Blob *ocr = kb_ocr_token(tok);
      kb_free(pay);
      assert(ocr && ocr->size > 0);
      NSString *text = [[NSString alloc] initWithBytes:ocr->bytes length:(NSUInteger)ocr->size encoding:NSUTF8StringEncoding];
      kb_free(ocr);
      assert([text.uppercaseString containsString:@"KITEBAR"] && [text containsString:@"2026"]);
      assert(kb_ocr_token(tok) == NULL); // token consumed once
      puts("macOS Apple Vision image OCR passed");
    }
    {
      // Normalize external OG covers (downscale + JPEG) and favicons (PNG + dark_glyph detection).
      CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
      // 1. 1024x512 colorful image -> JPEG 480x240, dark_glyph=0
      CGContextRef c1 = CGBitmapContextCreate(NULL, 1024, 512, 8, 0, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
      CGContextSetRGBFillColor(c1, 0.15, 0.45, 0.90, 1.0);
      CGContextFillRect(c1, CGRectMake(0, 0, 1024, 512));
      CGImageRef i1 = CGBitmapContextCreateImage(c1);
      Blob *p1 = png(i1);
      Blob *n1 = kb_normalize_image(p1->bytes, p1->size, 480, 1);
      assert(n1 && n1->size > 11);
      assert(get_u32_le(n1->bytes) == 480u && get_u32_le(n1->bytes + 4) == 240u && n1->bytes[8] == 0u);
      assert(n1->bytes[9] == 0xFFu && n1->bytes[10] == 0xD8u);
      kb_free(n1); kb_free(p1); CGImageRelease(i1); CGContextRelease(c1);

      // 2. 32x32 transparent black monochrome icon -> PNG 32x32, dark_glyph=1
      CGContextRef c2 = CGBitmapContextCreate(NULL, 32, 32, 8, 0, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
      CGContextClearRect(c2, CGRectMake(0, 0, 32, 32));
      CGContextSetRGBFillColor(c2, 0.05, 0.05, 0.05, 1.0);
      CGContextFillRect(c2, CGRectMake(8, 8, 16, 16));
      CGImageRef i2 = CGBitmapContextCreateImage(c2);
      Blob *p2 = png(i2);
      Blob *n2 = kb_normalize_image(p2->bytes, p2->size, 48, 0);
      assert(n2 && n2->size > 17);
      assert(get_u32_le(n2->bytes) == 32u && get_u32_le(n2->bytes + 4) == 32u && n2->bytes[8] == 1u);
      assert(!memcmp(n2->bytes + 9, "\x89PNG\r\n\x1a\n", 8));
      kb_free(n2); kb_free(p2); CGImageRelease(i2); CGContextRelease(c2);

      // 3. 32x32 transparent red icon -> PNG 32x32, dark_glyph=0
      CGContextRef c3 = CGBitmapContextCreate(NULL, 32, 32, 8, 0, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
      CGContextClearRect(c3, CGRectMake(0, 0, 32, 32));
      CGContextSetRGBFillColor(c3, 0.95, 0.12, 0.18, 1.0);
      CGContextFillRect(c3, CGRectMake(4, 6, 24, 20));
      CGImageRef i3 = CGBitmapContextCreateImage(c3);
      Blob *p3 = png(i3);
      Blob *n3 = kb_normalize_image(p3->bytes, p3->size, 48, 0);
      assert(n3 && n3->size > 17 && n3->bytes[8] == 0u);
      kb_free(n3); kb_free(p3); CGImageRelease(i3); CGContextRelease(c3);
      CGColorSpaceRelease(cs);

      assert(kb_normalize_image((const unsigned char *)"not-an-image", 12, 48, 0) == NULL);
      assert(kb_normalize_image(NULL, 0, 48, 0) == NULL);
      puts("kb_normalize_image downscale, JPEG, PNG and dark_glyph detection passed");
    }
    puts("no legacy launch-at-login entry, timestamp, folder paths and invalid targets passed");
  }
  return 0;
}
