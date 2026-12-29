// Shared Pion ABI and bounded, process-local history. Included once per platform.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define KB_PLATFORM_ID 1u
#define kb_strdup _strdup
static SRWLOCK mutex = SRWLOCK_INIT;
static void lock_state(void) { AcquireSRWLockExclusive(&mutex); }
static void unlock_state(void) { ReleaseSRWLockExclusive(&mutex); }
static CONDITION_VARIABLE handoff_cv = CONDITION_VARIABLE_INIT;
static void wait_handoff_locked(void) { SleepConditionVariableSRW(&handoff_cv, &mutex, INFINITE, 0); }
static void wake_handoff_locked(void) { WakeAllConditionVariable(&handoff_cv); }
#else
#include <pthread.h>
#define KB_PLATFORM_ID 0u
#define kb_strdup strdup
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static void lock_state(void) { pthread_mutex_lock(&mutex); }
static void unlock_state(void) { pthread_mutex_unlock(&mutex); }
static pthread_cond_t handoff_cv = PTHREAD_COND_INITIALIZER;
static void wait_handoff_locked(void) { pthread_cond_wait(&handoff_cv, &mutex); }
static void wake_handoff_locked(void) { pthread_cond_broadcast(&handoff_cv); }
#endif

enum {
  KB_MAX_PREVIEW = 512 << 10, KB_MAX_TEXT = 4096,
  KB_MAX_ENTRY = 8 << 20, KB_MAX_HISTORY = 32 << 20, KB_MAX_COUNT = 100,
  KB_MAX_PIXELS = 16 << 20, KB_MAX_APPS = 16384, KB_MAX_FILES = 1024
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
#ifdef _WIN32
static int known_admin(const char *s, int n) {
  if (!s || n <= 0 || n > 131072 || memchr(s, 0, n)) return 0;
  lock_state();
  Rows *r = catalogue;
  if (r) ++r->refs;
  unlock_state();
  int found = 0;
  for (int i = 0; i < kb_count(r); ++i) {
    const char *target = kb_second(r, i);
    if (strlen(target) == (size_t)n && !memcmp(s, target, n)) { found = kb_id(r, i) != 0; break; }
  }
  kb_release(r);
  return found;
}
#endif

// One platform representation per slot. The text representation stays in
// native encoding, independent of the bounded UTF-8 string used for search.
enum {
  KB_FMT_TEXT, KB_FMT_RTF, KB_FMT_HTML, KB_FMT_URL, KB_FMT_PNG, KB_FMT_BITMAP,
  KB_FMT_FILES, KB_FMT_FORMATS
};
enum { KB_FMT_V1_FORMATS = KB_FMT_FILES };
typedef struct {
  int id, refs;
  size_t cost;
  Blob *parts[KB_FMT_FORMATS], *thumb;
  char text[KB_MAX_TEXT + 1], source[256];
  uint32_t img_w, img_h;
#ifdef _WIN32
  int dib_bytes; // Original byte count for internally compressed CF_DIB only.
#endif
} Clip;
static Clip *history[KB_MAX_COUNT];
static size_t used;
static int length, next_id, enabled;
static uint64_t generation, seen;

enum { KB_HANDOFF_CAP = 64 };
static int handoff_mode;
static int handoff_stopped;
static uint64_t handoff_seq;
static Clip *handoff_q[KB_HANDOFF_CAP];
static int handoff_head, handoff_count;
static int prepared_ticket_id, next_ticket_id;
static Clip *prepared_clip;
enum { KB_OCR_SLOTS = 8 };
typedef struct { int token; Clip *clip; } OcrSlot;
static OcrSlot ocr_slots[KB_OCR_SLOTS];
static int next_ocr_token;

static void put_u32_le(unsigned char *p, uint32_t v) {
  p[0] = (unsigned char)(v & 0xffu);
  p[1] = (unsigned char)((v >> 8) & 0xffu);
  p[2] = (unsigned char)((v >> 16) & 0xffu);
  p[3] = (unsigned char)((v >> 24) & 0xffu);
}

static uint32_t get_u32_le(const unsigned char *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint8_t kb_detect_dark_glyph(const unsigned char *px, size_t count, int is_bgra, int premul) {
  if (!px || !count) return 0;
  uint64_t opaque = 0, trans = 0, luma_sum = 0, chroma_sum = 0;
  for (size_t i = 0; i < count; ++i) {
    unsigned a = px[i * 4 + 3];
    if (a < 200u) ++trans;
    if (a < 64u) continue;
    unsigned r = is_bgra ? px[i * 4 + 2] : px[i * 4 + 0];
    unsigned g = px[i * 4 + 1];
    unsigned b = is_bgra ? px[i * 4 + 0] : px[i * 4 + 2];
    if (premul && a < 255u) {
      r = (r * 255u) / a; if (r > 255u) r = 255u;
      g = (g * 255u) / a; if (g > 255u) g = 255u;
      b = (b * 255u) / a; if (b > 255u) b = 255u;
    }
    unsigned mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    unsigned mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    luma_sum += (299u * r + 587u * g + 114u * b) / 1000u;
    chroma_sum += mx - mn;
    ++opaque;
  }
  if (!opaque) return 0;
  return (trans * 20u >= count && (luma_sum / opaque) < 72u && (chroma_sum / opaque) < 32u) ? 1u : 0u;
}

static Blob *kb_pack_normalized_image(uint32_t w, uint32_t h, uint8_t flags, const void *bytes, size_t n) {
  if (!bytes || !n || n > KB_MAX_PREVIEW || !w || !h) return NULL;
  Blob *b = malloc(sizeof(*b) + 9 + n);
  if (!b) return NULL;
  b->size = (int)(9 + n);
  put_u32_le(b->bytes, w);
  put_u32_le(b->bytes + 4, h);
  b->bytes[8] = flags;
  memcpy(b->bytes + 9, bytes, n);
  return b;
}

static Blob *blob_alloc(size_t n) {
  if (!n || n > (size_t)KB_MAX_HISTORY + (1u << 20)) return NULL;
  Blob *b = malloc(sizeof(*b) + n);
  if (b) b->size = (int)n;
  return b;
}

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
  if ((!c->parts[KB_FMT_TEXT] && !c->parts[KB_FMT_FILES] && !c->thumb) || c->cost > limit || kb_size(c->thumb) > KB_MAX_PREVIEW) {
    drop(c);
    return;
  }
  if (handoff_mode) {
    if (handoff_stopped) {
      drop(c);
      return;
    }
    if (handoff_count >= KB_HANDOFF_CAP) {
      drop(handoff_q[handoff_head]);
      handoff_q[handoff_head] = NULL;
      handoff_head = (handoff_head + 1) % KB_HANDOFF_CAP;
      --handoff_count;
    }
    int tail = (handoff_head + handoff_count) % KB_HANDOFF_CAP;
    handoff_q[tail] = c;
    ++handoff_count;
    ++handoff_seq;
    wake_handoff_locked();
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
    add_row(r, c->text, c->source, c->id, c->parts[KB_FMT_FILES] ? 0 : (c->thumb != NULL));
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
static size_t payload_byte_size(Clip *c) {
  int slots = c->parts[KB_FMT_FILES] ? KB_FMT_FORMATS : KB_FMT_V1_FORMATS;
  size_t total = 16;
  for (int i = 0; i < slots; ++i) total += 4 + (size_t)kb_size(c->parts[i]);
  return total;
}

static void write_payload_bytes(unsigned char *out, Clip *c) {
  int has_files = c->parts[KB_FMT_FILES] != NULL;
  int slots = has_files ? KB_FMT_FORMATS : KB_FMT_V1_FORMATS;
  memcpy(out, "KBPF", 4);
  put_u32_le(out + 4, has_files ? 2u : 1u);
  put_u32_le(out + 8, KB_PLATFORM_ID);
#ifdef _WIN32
  put_u32_le(out + 12, c->dib_bytes > 0 ? (uint32_t)c->dib_bytes : 0u);
#else
  put_u32_le(out + 12, 0u);
#endif
  size_t off = 16;
  for (int i = 0; i < slots; ++i) {
    int n = kb_size(c->parts[i]);
    put_u32_le(out + off, (uint32_t)n);
    off += 4;
    if (n > 0) {
      memcpy(out + off, c->parts[i]->bytes, (size_t)n);
      off += (size_t)n;
    }
  }
}

static Blob *serialize_payload(Clip *c) {
  if (!c) return NULL;
  size_t n = payload_byte_size(c);
  Blob *b = blob_alloc(n);
  if (!b) return NULL;
  write_payload_bytes(b->bytes, c);
  return b;
}

static Blob *serialize_captured_clip(Clip *c) {
  if (!c) return NULL;
  size_t text_len = strlen(c->text);
  size_t src_len = strlen(c->source);
  size_t thumb_len = (size_t)kb_size(c->thumb);
  size_t pay_len = payload_byte_size(c);
  int has_dims = c->img_w > 0 && c->img_h > 0;
  int is_file = c->parts[KB_FMT_FILES] != NULL;
  size_t total = 28 + text_len + src_len + thumb_len + pay_len + (has_dims ? 8 : 0);
  Blob *b = blob_alloc(total);
  if (!b) return NULL;
  unsigned char *p = b->bytes;
  memcpy(p, "KBCP", 4);
  put_u32_le(p + 4, 1u);
  put_u32_le(p + 8, (c->thumb ? 1u : 0u) | (has_dims ? 2u : 0u) | (is_file ? 4u : 0u));
  size_t off = 12;
  put_u32_le(p + off, (uint32_t)text_len); off += 4;
  if (text_len) { memcpy(p + off, c->text, text_len); off += text_len; }
  put_u32_le(p + off, (uint32_t)src_len); off += 4;
  if (src_len) { memcpy(p + off, c->source, src_len); off += src_len; }
  put_u32_le(p + off, (uint32_t)thumb_len); off += 4;
  if (thumb_len) { memcpy(p + off, c->thumb->bytes, thumb_len); off += thumb_len; }
  put_u32_le(p + off, (uint32_t)pay_len); off += 4;
  write_payload_bytes(p + off, c);
  off += pay_len;
  if (has_dims) {
    put_u32_le(p + off, c->img_w); off += 4;
    put_u32_le(p + off, c->img_h);
  }
  return b;
}

static Clip *deserialize_payload(const unsigned char *buf, size_t n, const unsigned char *thumb, size_t tn) {
  if (!buf || n < 16 + KB_FMT_V1_FORMATS * 4) return NULL;
  if (memcmp(buf, "KBPF", 4) != 0) return NULL;
  uint32_t ver = get_u32_le(buf + 4);
  if ((ver != 1u && ver != 2u) || get_u32_le(buf + 8) != KB_PLATFORM_ID) return NULL;
  int slots = ver == 2u ? KB_FMT_FORMATS : KB_FMT_V1_FORMATS;
  uint32_t dib = get_u32_le(buf + 12);
  if (dib > KB_MAX_HISTORY) return NULL;
  Clip *c = new_clip(NULL);
  if (!c) return NULL;
  size_t off = 16;
  for (int i = 0; i < slots; ++i) {
    if (off + 4 > n) { drop(c); return NULL; }
    uint32_t len = get_u32_le(buf + off);
    off += 4;
    if (len > n - off) { drop(c); return NULL; }
    if (len > 0) {
      if (!add_part(c, i, buf + off, (size_t)len)) { drop(c); return NULL; }
      off += (size_t)len;
    }
  }
  if (off != n) { drop(c); return NULL; }
#ifdef _WIN32
  if (dib > 0 && c->parts[KB_FMT_BITMAP]) c->dib_bytes = (int)dib;
#else
  if (dib > 0) { drop(c); return NULL; }
#endif
  if (thumb && tn > 0) {
    if (tn > KB_MAX_PREVIEW) { drop(c); return NULL; }
    c->thumb = blob(thumb, tn);
    if (!c->thumb) { drop(c); return NULL; }
  }
  if (!c->parts[KB_FMT_TEXT] && !c->parts[KB_FMT_PNG] && !c->parts[KB_FMT_BITMAP] &&
      !c->parts[KB_FMT_FILES] && !c->thumb) {
    drop(c);
    return NULL;
  }
  return c;
}

void kb_set_handoff(int on) {
  lock_state();
  handoff_mode = !!on;
  if (handoff_mode) {
    handoff_stopped = 0;
  } else {
    while (handoff_count > 0) {
      drop(handoff_q[handoff_head]);
      handoff_q[handoff_head] = NULL;
      handoff_head = (handoff_head + 1) % KB_HANDOFF_CAP;
      --handoff_count;
    }
  }
  unlock_state();
}

void kb_stop_clip_handoff(void) {
  lock_state();
  handoff_stopped = 1;
  wake_handoff_locked();
  unlock_state();
}

int64_t kb_wait_clip_event(int64_t seen_seq) {
  lock_state();
  while ((uint64_t)seen_seq == handoff_seq && !handoff_stopped) {
    wait_handoff_locked();
  }
  int64_t out = ((uint64_t)seen_seq != handoff_seq) ? (int64_t)handoff_seq : 0;
  unlock_state();
  return out;
}

Blob *kb_take_captured_clip(void) {
  lock_state();
  Clip *c = NULL;
  if (handoff_count > 0) {
    c = handoff_q[handoff_head];
    handoff_q[handoff_head] = NULL;
    handoff_head = (handoff_head + 1) % KB_HANDOFF_CAP;
    --handoff_count;
  }
  unlock_state();
  if (!c) return NULL;
  Blob *b = serialize_captured_clip(c);
  drop(c);
  return b;
}

int kb_prepare_clip(const unsigned char *payload, int n, const unsigned char *thumb, int tn) {
  if (!payload || n <= 0) return 0;
  Clip *c = deserialize_payload(payload, (size_t)n, thumb, tn > 0 ? (size_t)tn : 0);
  if (!c) return 0;
  lock_state();
  Clip *old = prepared_clip;
  if (next_ticket_id == INT32_MAX) next_ticket_id = 0;
  int tid = ++next_ticket_id;
  prepared_ticket_id = tid;
  prepared_clip = c;
  unlock_state();
  drop(old);
  return tid;
}

void kb_discard_ticket(int ticket_id) {
  lock_state();
  Clip *old = NULL;
  if (prepared_clip && (ticket_id <= 0 || prepared_ticket_id == ticket_id)) {
    old = prepared_clip;
    prepared_clip = NULL;
    prepared_ticket_id = 0;
  }
  unlock_state();
  drop(old);
}

static Clip *take_prepared_ticket(int ticket_id) {
  lock_state();
  Clip *c = NULL;
  if (ticket_id > 0 && prepared_clip && prepared_ticket_id == ticket_id) {
    c = prepared_clip;
    prepared_clip = NULL;
    prepared_ticket_id = 0;
  }
  unlock_state();
  return c;
}

int kb_stage_ocr_payload(const unsigned char *payload, int n, const unsigned char *thumb, int tn) {
  if (!payload || n <= 0) return 0;
  Clip *c = deserialize_payload(payload, (size_t)n, thumb, tn > 0 ? (size_t)tn : 0);
  if (!c) return 0;
  lock_state();
  int slot = -1;
  for (int i = 0; i < KB_OCR_SLOTS; ++i) {
    if (!ocr_slots[i].clip) { slot = i; break; }
  }
  Clip *evicted = NULL;
  if (slot < 0) {
    slot = 0;
    evicted = ocr_slots[0].clip;
  }
  if (next_ocr_token == INT32_MAX) next_ocr_token = 0;
  int tok = ++next_ocr_token;
  ocr_slots[slot].token = tok;
  ocr_slots[slot].clip = c;
  unlock_state();
  drop(evicted);
  return tok;
}

void kb_discard_ocr_token(int token) {
  lock_state();
  Clip *old = NULL;
  for (int i = 0; i < KB_OCR_SLOTS; ++i) {
    if (ocr_slots[i].clip && (token <= 0 || ocr_slots[i].token == token)) {
      old = ocr_slots[i].clip;
      ocr_slots[i].clip = NULL;
      ocr_slots[i].token = 0;
      if (token > 0) break;
      unlock_state();
      drop(old);
      old = NULL;
      lock_state();
    }
  }
  unlock_state();
  drop(old);
}

static Clip *take_ocr_token(int token) {
  lock_state();
  Clip *c = NULL;
  if (token > 0) {
    for (int i = 0; i < KB_OCR_SLOTS; ++i) {
      if (ocr_slots[i].clip && ocr_slots[i].token == token) {
        c = ocr_slots[i].clip;
        ocr_slots[i].clip = NULL;
        ocr_slots[i].token = 0;
        break;
      }
    }
  }
  unlock_state();
  return c;
}

static void clear_history(uint64_t current) {
  cancel_paste();
  lock_state();
  ++generation;
  if (current) seen = current;
  while (length) remove_at(length - 1);
  while (handoff_count > 0) {
    drop(handoff_q[handoff_head]);
    handoff_q[handoff_head] = NULL;
    handoff_head = (handoff_head + 1) % KB_HANDOFF_CAP;
    --handoff_count;
  }
  Clip *old_ticket = prepared_clip;
  prepared_clip = NULL;
  prepared_ticket_id = 0;
  unlock_state();
  drop(old_ticket);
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
