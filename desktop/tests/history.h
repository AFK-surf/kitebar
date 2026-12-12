#include <assert.h>
#include <stdio.h>

static Clip *example(unsigned number) {
  Clip *c = new_clip("Fixture");
  snprintf(c->text, sizeof(c->text), "copy-%u", number);
  assert(add_part(c, KB_FMT_TEXT, c->text, strlen(c->text)));
  return c;
}

static void test_history(void) {
  assert(!ticket() && !begin_read(0, 1));
  reset_monitor(1, 50);
  uint64_t g = ticket();
  assert(!begin_read(g, 50)); // pre-existing text
  assert(begin_read(g, 51));
  finish_read(g, 51, 52, example(1)); // changed mid-read
  assert(length == 0);
  assert(begin_read(g, 52));
  reset_monitor(0, 0);
  reset_monitor(1, 53);
  finish_read(g, 52, 52, example(2));
  assert(!length && !begin_read(ticket(), 53) && !begin_read(g, 54));
  g = ticket();
  assert(begin_read(g, 54));
  kb_clear();
  finish_read(g, 54, 54, example(2));
  assert(!length);
  insert(example(1));
  int first = history[0]->id;
  insert(example(2));
  insert(example(1));
  assert(length == 2 && history[0]->id == first);
  Rows *snapshot = kb_clips();
  assert(kb_count(snapshot) == 2 && kb_id(snapshot, 0) == first && !kb_image(snapshot, 0));
  kb_delete(first);
  assert(!acquire_clip(first) && length == 1 && !strcmp(kb_first(snapshot, 0), "copy-1"));
  kb_release(snapshot);
  for (int i = 1; i <= 150; ++i) insert(example(i));
  assert(length == KB_MAX_COUNT && !strcmp(history[0]->text, "copy-150"));
  kb_clear();
  assert(!used && !length);
  unsigned char *buf = calloc(1, KB_MAX_ENTRY);
  for (int i = 1; i <= 8; ++i) {
    Clip *c = example(i);
    assert(!add_part(c, KB_FMT_HTML, buf, (size_t)-1));
    assert(!add_part(c, KB_FMT_HTML, buf, KB_MAX_ENTRY));
    assert(add_part(c, KB_FMT_HTML, buf, 7 << 20));
    insert(c);
    assert(used <= KB_MAX_HISTORY);
  }
  free(buf);
  assert(length == 4);
  kb_clear();
  reset_monitor(0, 0);

  char short_text[7] = {0};
  prefix(short_text, "abcd\xe4\xb8\xad", 6);
  assert(!strcmp(short_text, "abcd"));
  prefix(short_text, "abc\xe4\xb8\xad", 6);
  assert(strlen(short_text) == 6);

  PasteAttempt a = begin_paste(7, 100);
  assert(paste_step(&a, 100, 7, 1, 1, 1, KB_RETURNING) == 3);
  assert(paste_step(&a, 120, 7, 1, 1, 1, KB_ARRIVING) == 3);
  assert(paste_step(&a, 130, 7, 1, 1, 1, KB_READY) == 2);
  assert(paste_step(&a, 140, 7, 1, 1, 1, KB_READY) == 1);
  for (int conflict = 0; conflict < 7; ++conflict) {
    a = begin_paste(7, 100);
    assert(paste_step(&a, 101, 7, 1, 1, 1, KB_ARRIVING) == 3);
    assert(paste_step(&a, conflict == 0 ? 275 : 110, conflict == 1 ? 8 : 7,
                      conflict != 2, conflict != 3, conflict != 4,
                      conflict == 5 ? KB_OTHER : conflict == 6 ? KB_RETURNING : KB_READY) == 1);
    assert(paste_step(&a, 276, 7, 1, 1, 1, KB_READY) == 1 && !a.written);
  }
  attempt = begin_paste(7, 100);
  kb_clear();
  assert(!attempt.written && kb_retry_paste() == 1);

  Rows *apps = new_rows();
  add_row(apps, "Fixture", "x & y", 0, 0);
  kb_release(publish(apps));
  assert(known("x & y", 5));
  assert(!known("x & y\0foo", 9) && !known("x", 1));
  publish(NULL);
  assert(!known("x & y", 5));
  puts("history, memory bounds, snapshots, paste guards and launch allowlist passed");
}
