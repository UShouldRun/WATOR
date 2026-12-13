#include "wator_io_private.h"

/*
  The course format: "GEN_PROC_RABBITS GEN_PROC_FOXES GEN_FOOD_FOXES N_GEN
  R C N", then one "OBJECT X Y" line per object (ROCK, RABBIT or FOX).

  Load: the object lines are cut into chunks at line starts, one per
  thread (at least WATOR_IO_CHUNK_MIN bytes each). Pass 1 counts each
  chunk's lines and object lines; their prefix sums give every chunk its
  first line number (for messages) and object index (only the first N
  objects count, as a sequential reader would take them). Pass 2 parses
  and sets the cells: objects land anywhere, so another thread may set a
  cell of the same grid byte; the bits go in with one atomic or, whose old
  bits also catch two objects on one cell. The first error by line number
  is the one reported, as a sequential parse would.

  Format: each thread prints its bands of rows, row-major, into pieces of
  its own arena; the header goes last, once the object count is known.
*/

const WatorIoCodec wator_io_text = {
  .name   = "text",
  .is     = __wator_io_text_is,
  .load   = __wator_io_text_load,
  .format = __wator_io_text_format,
};

/* ====================# HELPERS #==================== */

static inline bool __wator_io_text_blank(const u8 c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f';
}

// Writes the decimal digits of v at out; returns their count.
static inline u32 __wator_io_text_utoa(u8* out, u32 v) {
  u8  digits[10];
  u32 s_digits = 0;

  do {
    digits[s_digits++] = (u8)('0' + v % 10);
    v /= 10;
  } while (v != 0);

  for (u32 i = 0; i < s_digits; i++)
    out[i] = digits[s_digits - 1 - i];

  return s_digits;
}

/* ====================# CODEC #==================== */

// Text is whatever is not binary.
bool __wator_io_text_is(const u8* data, const u64 s_data) {
  return !wator_io_binary.is(data, s_data);
}

bool __wator_io_text_load(Wator* wator, const WatorIoSource* src, i32 s_threads) {
  const u8* p   = src->data;
  const u8* end = src->data + src->s_data;
  u64 line = 1;

  // Header: 7 integers, newlines allowed between them (as with scanf).
  i64 params[7];
  for (i32 i = 0; i < 7; i++)
    if (!__wator_io_text_int(&p, end, &params[i], true, &line)) {
      JOURNAL_ERROR(
        "%s:%" PRIu64 ": expected 7 integers (GEN_PROC_RABBITS GEN_PROC_FOXES GEN_FOOD_FOXES N_GEN R C N), found %d",
        src->name, line, i
      );
      return false;
    }

  // The rest of the header line is blank; the objects start after it.
  while (p < end && __wator_io_text_blank(*p))
    p++;

  if (p < end && *p != '\n') {
    JOURNAL_ERROR("%s:%" PRIu64 ": unexpected text after the 7 parameters", src->name, line);
    return false;
  }

  if (p < end)
    p++;

  if (!__wator_io_setup(wator, params, src->name))
    return false;

  // One chunk per thread, no thread for less than WATOR_IO_CHUNK_MIN bytes.
  const u64 s_body = (u64)(end - p);
  if ((u64)s_threads > s_body / WATOR_IO_CHUNK_MIN + 1)
    s_threads = (i32)(s_body / WATOR_IO_CHUNK_MIN + 1);

  Arena* arena = arena_create((u64)s_threads * sizeof(WatorIoChunk) + WATOR_IO_SLACK, 1);
  WatorIoChunk* chunks = arena != NULL ? (WatorIoChunk*)arena_alloc(arena, (u64)s_threads * sizeof(WatorIoChunk)) : NULL;
  if (chunks == NULL) {
    JOURNAL_ERROR("%s: out of memory", src->name);
    arena_destroy(arena);
    __wator_free(wator);
    return false;
  }

  memset(chunks, 0, (u64)s_threads * sizeof(WatorIoChunk));
  __wator_io_text_chunks(chunks, s_threads, p, end);

  WatorIoText job = {
    .wator     = wator,
    .chunks    = chunks,
    .s_objects = (u64)params[6],
  };
  __wator_io_parallel(s_threads, __wator_io_text_count_task, &job);

  u64
    s_lines   = line + 1,
    s_objects = 0;
  for (i32 k = 0; k < s_threads; k++) {
    chunks[k].line0   = s_lines;
    chunks[k].object0 = s_objects;
    s_lines   += chunks[k].s_lines;
    s_objects += chunks[k].s_objects;
  }

  __wator_io_parallel(s_threads, __wator_io_text_parse_task, &job);

  const WatorIoError* first = NULL;
  u64 s_placed = 0;
  for (i32 k = 0; k < s_threads; k++) {
    s_placed += chunks[k].s_placed;
    if (chunks[k].error.line != 0 && (first == NULL || chunks[k].error.line < first->line))
      first = &chunks[k].error;
  }

  bool ok = true;
  if (first != NULL) {
    JOURNAL_ERROR("%s:%" PRIu64 ": %s", src->name, first->line, first->msg);
    ok = false;
  } else if (s_placed < job.s_objects) {
    JOURNAL_ERROR(
      "%s: the header announces N = %" PRIu64 " objects, the file has %" PRIu64,
      src->name, job.s_objects, s_placed
    );
    ok = false;
  }

  arena_destroy(arena);
  if (!ok) {
    __wator_free(wator);
    return false;
  }

  if (s_objects > job.s_objects)
    JOURNAL_WARN(
      "%s: %" PRIu64 " object lines after the first N = %" PRIu64 " were ignored",
      src->name, s_objects - job.s_objects, job.s_objects
    );

  __wator_io_count_tiles(wator, s_threads);

  return true;
}

bool __wator_io_text_format(WatorIoOutput* out, const Wator* wator, const i32 s_gen, const i32 s_threads) {
  WatorIoJob job = {
    .out   = out,
    .wator = wator,
  };
  __wator_io_parallel(s_threads, __wator_io_text_format_task, &job);

  u64 s_objects = 0;
  for (i32 b = 1; b < out->s_bands; b++) {
    if (out->bands[b].oom)
      return false;

    s_objects += out->bands[b].s_objects;
  }

  // The header, now that the object count is known.
  WatorIoBand* header = &out->bands[0];
  if (!__wator_io_band_reserve(header, out->arena, WATOR_IO_MSG))
    return false;

  const WatorParams* p = &wator->params;
  header->last->size = (u64)snprintf(
    (char*)header->last->data, WATOR_IO_MSG, "%d %d %d %d %d %d %" PRIu64 "\n",
    p->s_gen_proc_rabbits, p->s_gen_proc_foxes, p->s_gen_food_foxes, s_gen,
    wator->s_rows, wator->s_cols, s_objects
  );

  return true;
}

/* ====================# LOAD #==================== */

/*
  Parses a decimal integer at *p, after any blanks (and newlines when
  `lines`, counted in *line). False if there is none or it overflows i64.
*/
bool __wator_io_text_int(const u8** p, const u8* end, i64* out, const bool lines, u64* line) {
  const u8* s = *p;
  while (s < end && (__wator_io_text_blank(*s) || (lines && *s == '\n'))) {
    if (*s == '\n')
      (*line)++;

    s++;
  }

  bool negative = false;
  if (s < end && (*s == '-' || *s == '+'))
    negative = *s++ == '-';

  if (s == end || *s < '0' || *s > '9')
    return false;

  i64 v = 0;
  for (; s < end && *s >= '0' && *s <= '9'; s++) {
    if (v > (INT64_MAX - 9) / 10)
      return false;

    v = v * 10 + (*s - '0');
  }

  *out = negative ? -v : v;
  *p   = s;

  return true;
}

// Cuts [begin, end) into s_chunks chunks of about equal size, at line starts.
void __wator_io_text_chunks(WatorIoChunk* chunks, const i32 s_chunks, const u8* begin, const u8* end) {
  const u64 s_body = (u64)(end - begin);

  for (i32 k = 0; k < s_chunks; k++) {
    const u8* b = begin + __wator_io_split(s_body, k, s_chunks);
    if (k > 0) {
      const u8* nl = memchr(b, '\n', (size_t)(end - b));
      b = nl != NULL ? nl + 1 : end;
      if (b < chunks[k - 1].begin)
        b = chunks[k - 1].begin;

      chunks[k - 1].end = b;
    }

    chunks[k].begin = b;
  }

  chunks[s_chunks - 1].end = end;
}

// Pass 1: the lines and the object (non-blank) lines of chunk `id`.
void __wator_io_text_count_task(void* ctx, const i32 id, const i32 s_ids) {
  (void) s_ids;
  WatorIoChunk* c = &((WatorIoText*)ctx)->chunks[id];

  for (const u8* s = c->begin; s < c->end;) {
    const u8* nl  = memchr(s, '\n', (size_t)(c->end - s));
    const u8* eol = nl != NULL ? nl : c->end;

    bool blank = true;
    for (const u8* q = s; q < eol && blank; q++)
      blank = __wator_io_text_blank(*q);

    c->s_lines++;
    c->s_objects += !blank;
    s = eol + (nl != NULL);
  }
}

// Records the chunk's error: line, then a message about token tok.
void __wator_io_text_fail(WatorIoChunk* c, const u64 line, const char* fmt, const u8* tok, const u64 s_tok) {
  c->error.line = line;
  snprintf(c->error.msg, WATOR_IO_MSG, fmt, (i32)(s_tok > 24 ? 24 : s_tok), (const char*)tok);
}

// Pass 2: parses the object lines of chunk `id` and sets their cells.
void __wator_io_text_parse_task(void* ctx, const i32 id, const i32 s_ids) {
  (void) s_ids;
  const WatorIoText* job = ctx;
  WatorIoChunk* c = &job->chunks[id];
  Wator* wator = job->wator;
  const i32 t = wator->tiling.t;

  u64
    line   = c->line0,
    object = c->object0;
  for (
    const u8* s = c->begin;
    s < c->end && object < job->s_objects;
    line++
  ) {
    const u8* nl  = memchr(s, '\n', (size_t)(c->end - s));
    const u8* eol = nl != NULL ? nl : c->end;
    const u8* p   = s;
    s = eol + (nl != NULL);

    while (p < eol && __wator_io_text_blank(*p))
      p++;

    if (p == eol)
      continue;  // a blank line

    // OBJECT
    const u8* name = p;
    while (p < eol && !__wator_io_text_blank(*p))
      p++;

    const u64 s_name = (u64)(p - name);

    u8 type;
    if      (s_name == 4 && memcmp(name, "ROCK",   4) == 0) type = WATOR_ROCK;
    else if (s_name == 6 && memcmp(name, "RABBIT", 6) == 0) type = WATOR_RABBIT;
    else if (s_name == 3 && memcmp(name, "FOX",    3) == 0) type = WATOR_FOX;
    else {
      __wator_io_text_fail(c, line, "unknown object '%.*s' (ROCK, RABBIT or FOX)", name, s_name);
      return;
    }

    // X Y, then nothing
    i64 x, y;
    u64 unused = 0;
    if (!__wator_io_text_int(&p, eol, &x, false, &unused) || !__wator_io_text_int(&p, eol, &y, false, &unused)) {
      __wator_io_text_fail(c, line, "%.*s needs a row and a column", name, s_name);
      return;
    }

    while (p < eol && __wator_io_text_blank(*p))
      p++;

    if (p != eol) {
      __wator_io_text_fail(c, line, "unexpected '%.*s' after the column", p, (u64)(eol - p));
      return;
    }

    if (x < 0 || x >= wator->s_rows || y < 0 || y >= wator->s_cols) {
      c->error.line = line;
      snprintf(
        c->error.msg, WATOR_IO_MSG, "%.*s at (%" PRId64 ", %" PRId64 ") is outside the %d x %d world",
        (i32)s_name, (const char*)name, x, y, wator->s_rows, wator->s_cols
      );
      return;
    }

    WatorTile* tile  = __wator_tile_of(wator, (i32)x, (i32)y);
    const u32  l     = __wator_tile_local(t, (i32)x, (i32)y);
    const u32  shift = (l & 3) * 2;
    const u8   old   = __atomic_fetch_or(&tile->world[0].grid[l >> 2], (u8)(type << shift), __ATOMIC_RELAXED);
    if (((old >> shift) & 3) != WATOR_EMPTY) {
      c->error.line = line;
      snprintf(c->error.msg, WATOR_IO_MSG, "two objects on cell (%" PRId64 ", %" PRId64 ")", x, y);
      return;
    }

    c->s_placed++;
    object++;
  }
}

/* ====================# FORMAT #==================== */

// Prints the bands b = id + 1, id + 1 + s_ids, ... into pieces of this
// thread's arena, created here (first touched by this thread).
void __wator_io_text_format_task(void* ctx, const i32 id, const i32 s_ids) {
  static const char* const names[]   = { [WATOR_ROCK] = "ROCK ", [WATOR_RABBIT] = "RABBIT ", [WATOR_FOX] = "FOX " };
  static const u32         s_names[] = { [WATOR_ROCK] = 5,       [WATOR_RABBIT] = 7,         [WATOR_FOX] = 4 };

  const WatorIoJob* job = ctx;
  WatorIoOutput* out = job->out;
  const Wator* wator = job->wator;
  const WatorTiling* tiling = &wator->tiling;
  const i32
    t    = tiling->t,
    side = 1 << t;

  Arena* arena = arena_create(WATOR_IO_THREAD_NODE, WATOR_IO_NODES_MAX);
  out->arenas[id] = arena;

  for (i32 b = id + 1; b < out->s_bands; b += s_ids) {
    WatorIoBand* band = &out->bands[b];
    if (arena == NULL) {
      band->oom = true;
      continue;
    }

    i32 r0, r1;
    __wator_io_band_rows(wator, out->s_bands, b, &r0, &r1);

    for (i32 x = r0; x < r1 && !band->oom; x++) {
      const u64 row_bits = __wator_morton_spread((u32)(x & (side - 1))) << 1;
      u8 xs[10];
      const u32 s_xs = __wator_io_text_utoa(xs, (u32)x);

      for (i32 tcol = 0; tcol < tiling->s_tile_cols && !band->oom; tcol++) {
        const WatorTile* tile = &tiling->tiles[tiling->slot_of[(i64)(x >> t) * tiling->s_tile_cols + tcol]];
        const i32 c0 = tcol << t;
        const i32 c1 = c0 + side < wator->s_cols ? c0 + side : wator->s_cols;

        for (i32 y = c0; y < c1; y++) {
          const u8 type = __wator_io_cell(tile, row_bits, y - c0);
          if (type == WATOR_EMPTY)
            continue;

          if (!__wator_io_band_reserve(band, arena, WATOR_IO_LINE_MAX))
            break;

          WatorIoPiece* piece = band->last;
          u8* o = piece->data + piece->size;
          memcpy(o, names[type], s_names[type]);
          o += s_names[type];
          memcpy(o, xs, s_xs);
          o += s_xs;
          *o++ = ' ';
          o += __wator_io_text_utoa(o, (u32)y);
          *o++ = '\n';

          piece->size = (u64)(o - piece->data);
          band->s_objects++;
        }
      }
    }
  }
}
