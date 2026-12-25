// Shared Pion ABI and bounded, process-local history. Included once per platform.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define kb_strdup _strdup
static SRWLOCK mutex = SRWLOCK_INIT;
static void lock_state(void) { AcquireSRWLockExclusive(&mutex); }
static void unlock_state(void) { ReleaseSRWLockExclusive(&mutex); }
#else
#include <pthread.h>
#define kb_strdup strdup
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static void lock_state(void) { pthread_mutex_lock(&mutex); }
static void unlock_state(void) { pthread_mutex_unlock(&mutex); }
#endif

enum {
  KB_MAX_PREVIEW = 512 << 10, KB_MAX_TEXT = 4096,
  KB_MAX_ENTRY = 8 << 20, KB_MAX_HISTORY = 32 << 20, KB_MAX_COUNT = 100,
  KB_MAX_PIXELS = 16 << 20, KB_MAX_APPS = 16384
};

#ifdef _WIN32
// One bitmap entry must leave room for a full ordinary entry.
enum { KB_MAX_BITMAP_ENTRY = KB_MAX_HISTORY - KB_MAX_ENTRY };
#endif

typedef struct { int size; unsigned char bytes[]; } Blob;
static Blob *blob(const void *bytes, size_t n) {
  if (!bytes || !n || n > KB_MAX_ENTRY) return NULL;
  Blob *b = malloc(sizeof(*b) + n);
  if (b) {
    b->size = (int)n;
    memcpy(b->bytes, bytes, n);
  }
  return b;
}
int kb_size(Blob *b) { return b ? b->size : 0; }
void *kb_data(Blob *b) { return b ? b->bytes : NULL; }
void kb_free(Blob *b) { free(b); }

typedef struct { char *first, *second; int id, image; } Row;
typedef struct { int count, capacity, refs; Row *items; } Rows;
static Rows *catalogue;
static Rows *new_rows(void) {
  Rows *r = calloc(1, sizeof(*r));
  if (r) r->refs = 1;
  return r;
}
static int add_row(Rows *r, const char *a, const char *b, int id, int image) {
  if (!r || !a || !b || r->count >= KB_MAX_APPS) return 0;
  if (r->count == r->capacity) {
    int cap = r->capacity ? 2 * r->capacity : 32;
    Row *next = realloc(r->items, sizeof(Row) * cap);
    if (!next) return 0;
    r->items = next;
    r->capacity = cap;
  }
  Row item = {kb_strdup(a), kb_strdup(b), id, image};
  if (!item.first || !item.second) {
    free(item.first);
    free(item.second);
    return 0;
  }
  r->items[r->count++] = item;
  return 1;
}
int kb_count(Rows *r) { return r ? r->count : 0; }
const char *kb_first(Rows *r, int i) { return r->items[i].first; }
const char *kb_second(Rows *r, int i) { return r->items[i].second; }
int kb_id(Rows *r, int i) { return r->items[i].id; }
int kb_image(Rows *r, int i) { return r->items[i].image; }
void kb_release(Rows *r) {
  if (!r) return;
  lock_state();
  int last = --r->refs == 0;
  unlock_state();
  if (!last) return;
  for (int i = 0; i < r->count; ++i) {
    free(r->items[i].first);
    free(r->items[i].second);
  }
  free(r->items);
  free(r);
}
static int compare_rows(const void *x, const void *y) {
  const Row *a = x, *b = y;
  int order = strcmp(a->first, b->first);
  return order ? order : strcmp(a->second, b->second);
}
static Rows *publish(Rows *r) {
  if (kb_count(r) > 1) qsort(r->items, r->count, sizeof(Row), compare_rows);
  lock_state();
  Rows *old = catalogue;
  catalogue = r;
  if (r) ++r->refs;
  unlock_state();
  kb_release(old);
  return r;
}
// Only targets discovered in this process can be passed to OS launch APIs.
// Never reinterpret a stale setting, pasted path, URL or command as an app.
static int known(const char *s, int n) {
  if (!s || n <= 0 || n > 131072 || memchr(s, 0, n)) return 0;
  lock_state();
  Rows *r = catalogue;
  if (r) ++r->refs;
  unlock_state();
  int found = 0;
  for (int i = 0; i < kb_count(r); ++i) {
    const char *target = kb_second(r, i);
    if (strlen(target) == (size_t)n && !memcmp(s, target, n)) { found = 1; break; }
  }
  kb_release(r);
  return found;
}

// One platform representation per slot. The text representation stays in
// native encoding, independent of the bounded UTF-8 string used for search.
enum { KB_FMT_TEXT, KB_FMT_RTF, KB_FMT_HTML, KB_FMT_URL, KB_FMT_PNG, KB_FMT_BITMAP, KB_FMT_FORMATS };
typedef struct {
  int id, refs;
  size_t cost;
  Blob *parts[KB_FMT_FORMATS], *thumb;
  char text[KB_MAX_TEXT + 1], source[256];
#ifdef _WIN32
  int dib_bytes; // Original byte count for internally compressed CF_DIB only.
#endif
} Clip;
static Clip *history[KB_MAX_COUNT];
static size_t used;
static int length, next_id, enabled;
static uint64_t generation, seen;

// Match a whole-text PEM or OpenSSH private key block (leading/trailing whitespace allowed).
// Never match arbitrary prefixes, entropy, JWTs or code snippets to avoid false positives.
static int is_private_key_block(const char *s, size_t n) {
  if (!s || n < 52) return 0;
  while (n && (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')) { ++s; --n; }
  while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) --n;
  if (n < 52 || memcmp(s, "-----BEGIN ", 11) != 0) return 0;
  const char *line_end = memchr(s, '\n', n);
  if (!line_end) return 0;
  size_t head_len = (size_t)(line_end - s);
  if (head_len && s[head_len - 1] == '\r') --head_len;
  if (head_len < 28 || memcmp(s + head_len - 17, " PRIVATE KEY-----", 17) != 0) return 0;
  size_t label_len = head_len - 16;
  size_t tail_need = 9 + label_len + 5;
  if (n <= head_len + tail_need) return 0;
  const char *tail = s + n - tail_need;
  if (tail[-1] != '\n' && tail[-1] != '\r') return 0;
  if (memcmp(tail, "-----END ", 9) != 0) return 0;
  if (memcmp(tail + 9, s + 11, label_len) != 0) return 0;
  return memcmp(tail + 9 + label_len, "-----", 5) == 0;
}

static void prefix(char *out, const char *s, size_t cap) {
  if (!s) return;
  size_t n = strnlen(s, cap + 1);
  if (n > cap) {
    n = cap;
    while (n && ((unsigned char)s[n] & 0xc0) == 0x80) --n;
  }
  memcpy(out, s, n);
  out[n] = 0;
}
static Clip *new_clip(const char *source) {
  Clip *c = calloc(1, sizeof(*c));
  if (c) {
    c->refs = 1;
    c->cost = sizeof(*c);
    prefix(c->source, source, sizeof(c->source) - 1);
  }
  return c;
}
// Capture non-bitmap formats first. Only a Windows packed DIB can use
// the remaining history budget. Reserve its final storage before WIC writes.
static size_t part_room(Clip *c, int format) {
  if (!c || c->parts[format]) return 0;
  size_t limit = KB_MAX_ENTRY;
#ifdef _WIN32
  if (format == KB_FMT_BITMAP) limit = KB_MAX_HISTORY;
#endif
  return c->cost < limit ? limit - c->cost : 0;
}
static Blob *reserve_part(Clip *c, int format, size_t n) {
  size_t room = part_room(c, format);
  if (!n || room <= sizeof(Blob) || n > room - sizeof(Blob)) return NULL;
  Blob *b = malloc(sizeof(*b) + n);
  if (!b) return NULL;
  b->size = (int)n;
  c->parts[format] = b;
  c->cost += sizeof(*b) + n;
  return b;
}
static int add_part(Clip *c, int format, const void *p, size_t n) {
  Blob *b = p ? reserve_part(c, format, n) : NULL;
  if (!b) return 0;
  memcpy(b->bytes, p, n);
  return 1;
}
static void drop(Clip *c) {
  if (!c || --c->refs) return;
  for (int i = 0; i < KB_FMT_FORMATS; ++i) free(c->parts[i]);
  free(c->thumb);
  free(c);
}
static int duplicate(Clip *a, Clip *b) {
#ifdef _WIN32
  if (a->dib_bytes != b->dib_bytes) return 0;
#endif
  for (int i = 0; i < KB_FMT_FORMATS; ++i) {
    Blob *x = a->parts[i], *y = b->parts[i];
    if (kb_size(x) != kb_size(y) || (x && memcmp(x->bytes, y->bytes, x->size))) return 0;
  }
  return 1;
}
static void remove_at(int i) {
  used -= history[i]->cost;
  drop(history[i]);
  --length;
  memmove(history + i, history + i + 1, (length - i) * sizeof(Clip *));
}
static void insert(Clip *c) {
  if (!c) return;
  if (c->thumb) c->cost += sizeof(Blob) + c->thumb->size;
  size_t limit = KB_MAX_ENTRY;
#ifdef _WIN32
  if (c->parts[KB_FMT_BITMAP] && c->thumb) limit = KB_MAX_BITMAP_ENTRY;
#endif
  if ((!c->parts[KB_FMT_TEXT] && !c->thumb) || c->cost > limit || kb_size(c->thumb) > KB_MAX_PREVIEW) {
    drop(c);
    return;
  }
  for (int i = 0; i < length; ++i) {
    if (duplicate(c, history[i])) {
      c->id = history[i]->id;
      remove_at(i);
      break;
    }
  }
  while (length >= KB_MAX_COUNT || used + c->cost > KB_MAX_HISTORY) remove_at(length - 1);
  if (!c->id) {
    if (next_id == INT32_MAX) { drop(c); return; }
    c->id = ++next_id;
  }
  memmove(history + 1, history, length * sizeof(Clip *));
  history[0] = c;
  ++length;
  used += c->cost;
}
// No clipboard IPC or decoding under the history lock. A pause, clear or
// self-write invalidates even a read already in flight on the capture queue.
static void reset_monitor(int on, uint64_t sequence) {
  lock_state();
  ++generation;
  enabled = on;
  seen = sequence;
  unlock_state();
}
static uint64_t ticket(void) {
  lock_state();
  uint64_t g = enabled ? generation : 0;
  unlock_state();
  return g;
}
static int begin_read(uint64_t g, uint64_t sequence) {
  lock_state();
  int ok = enabled && g == generation && seen != sequence;
  if (ok) seen = sequence;
  unlock_state();
  return ok;
}
static void finish_read(uint64_t g, uint64_t sequence, uint64_t current, Clip *c) {
  lock_state();
  if (enabled && g == generation && seen == sequence && current == sequence) insert(c);
  else drop(c);
  unlock_state();
}
static Clip *acquire_clip(int id) {
  lock_state();
  Clip *c = NULL;
  for (int i = 0; i < length; ++i) {
    if (history[i]->id == id) { c = history[i]; ++c->refs; break; }
  }
  unlock_state();
  return c;
}
static void release_clip(Clip *c) {
  lock_state();
  drop(c);
  unlock_state();
}
Rows *kb_clips(void) {
  Rows *r = new_rows();
  lock_state();
  for (int i = 0; i < length; ++i) {
    Clip *c = history[i];
    add_row(r, c->text, c->source, c->id, c->thumb != NULL);
  }
  unlock_state();
  return r;
}
Blob *kb_preview(int id) {
  Clip *c = acquire_clip(id);
  Blob *b = c && c->thumb ? blob(c->thumb->bytes, c->thumb->size) : NULL;
  release_clip(c);
  return b;
}
static void cancel_paste(void);
void kb_delete(int id) {
  cancel_paste();
  lock_state();
  for (int i = 0; i < length; ++i)
    if (history[i]->id == id) { remove_at(i); break; }
  unlock_state();
}
static void clear_history(uint64_t current) {
  cancel_paste();
  lock_state();
  ++generation;
  if (current) seen = current;
  while (length) remove_at(length - 1);
  unlock_state();
}

// Main-thread only. Once the target is seen, a move away (even back to
// Kitebar) is terminal. Only the OS can restore focus; this never sleeps.
typedef struct {
  uint64_t written, expires_ms;
  int reached;
} PasteAttempt;
enum FocusState { KB_OTHER, KB_RETURNING, KB_ARRIVING, KB_READY };
static PasteAttempt attempt;

static PasteAttempt begin_paste(uint64_t written, uint64_t now_ms) {
  return (PasteAttempt){written, now_ms + 175, 0};
}
static int paste_step(PasteAttempt *a, uint64_t now_ms, uint64_t seq, int owns, int allowed,
                      int clear, enum FocusState focus) {
  if (a->written && now_ms < a->expires_ms && a->written == seq && owns && allowed && clear) {
    if (focus == KB_RETURNING && !a->reached) return 3;
    if (focus == KB_ARRIVING) { a->reached = 1; return 3; }
    if (focus == KB_READY) { a->written = 0; return 2; }
  }
  a->written = 0;
  return 1;
}
