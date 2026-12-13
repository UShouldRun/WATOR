#include "wator_io_private.h"

/* ====================# PUBLIC #==================== */

/**
 * @brief Reads a world from a file, or stdin when path is NULL or "-":
 *        text or binary, told by the first bytes, on s_threads threads.
 * @return false on an unreadable or malformed input (logged).
 */
bool wator_io_read(Wator* wator, const char* path, const i32 s_threads) {
  const f64 t0 = __wator_io_now_ms();

  WatorIoInput input;
  if (!__wator_io_input_open(&input, path))
    return false;

  const f64 t1 = __wator_io_now_ms();
  const bool ok = __wator_io_load(wator, &input.source, s_threads);
  const f64 t2 = __wator_io_now_ms();

  if (ok)
    JOURNAL_DEBUG(
      "read %s: %s, %.1f MB, %d x %d, %d threads: open %.3f ms, parse %.3f ms",
      input.source.name, __wator_io_codec_of(input.source.data, input.source.s_data)->name,
      (f64)input.source.s_data / 1e6, wator->s_rows, wator->s_cols, s_threads, t1 - t0, t2 - t1
    );

  __wator_io_input_close(&input);

  return ok;
}

/**
 * @brief Writes world[0] to a file, or stdout when path is NULL or "-",
 *        in `format`, on s_threads threads. N_GEN is the generations
 *        left: 0 after wator_run, all of them for a world never run.
 * @return false on allocation or write failure (logged).
 */
bool wator_io_write(const Wator* wator, const char* path, const WatorIoFormat format, const i32 s_threads) {
  const bool  is_stdout = path == NULL || strcmp(path, "-") == 0;
  const char* name      = is_stdout ? "stdout" : path;
  const f64   t0        = __wator_io_now_ms();

  WatorIoOutput out;
  if (!__wator_io_output_create(&out, wator, s_threads)) {
    JOURNAL_ERROR("%s: out of memory", name);
    __wator_io_output_destroy(&out);
    return false;
  }

  const i32 s_gen = wator->run ? 0 : wator->params.s_gen;
  if (!__wator_io_format(&out, wator, format, s_gen, s_threads)) {
    JOURNAL_ERROR("%s: out of memory formatting the world", name);
    __wator_io_output_destroy(&out);
    return false;
  }

  const f64 t1 = __wator_io_now_ms();

  i32 fd = STDOUT_FILENO;
  if (is_stdout)
    fflush(stdout);  // anything printed through stdio goes first
  else
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);

  if (fd < 0) {
    JOURNAL_ERROR("cannot create %s: %s", name, strerror(errno));
    __wator_io_output_destroy(&out);
    return false;
  }

  bool ok = __wator_io_put(&out, fd, s_threads, name);
  if (!is_stdout && close(fd) != 0 && ok) {
    JOURNAL_ERROR("cannot write %s: %s", name, strerror(errno));
    ok = false;
  }

  const f64 t2 = __wator_io_now_ms();
  const WatorIoPiece* last = out.s_pieces > 0 ? out.pieces[out.s_pieces - 1] : NULL;
  const u64 s_bytes = last != NULL ? last->offset + last->size : 0;

  if (ok)
    JOURNAL_DEBUG(
      "write %s: %s, %.1f MB, %d threads: format %.3f ms, write %.3f ms",
      name, format == WATOR_IO_BINARY ? "binary" : "text", (f64)s_bytes / 1e6, s_threads, t1 - t0, t2 - t1
    );

  __wator_io_output_destroy(&out);

  return ok;
}

/**
 * @brief Reads a world from a stream, text or binary, on one thread.
 * @return false on a malformed input (logged when there is a journal).
 */
bool wator_io_load(Wator* wator, FILE* in) {
  WatorIoInput input = { 0 };
  if (!__wator_io_input_slurp(&input, __wator_io_read_stream, in, "input"))
    return false;

  const bool ok = __wator_io_load(wator, &input.source, 1);
  __wator_io_input_close(&input);

  return ok;
}

/**
 * @brief Prints world[0] to a stream in the course's text format, N_GEN
 *        printed as 0, on one thread.
 * @return false on allocation or write failure.
 */
bool wator_io_print(const Wator* wator, FILE* out) {
  WatorIoOutput output;
  bool ok =
    __wator_io_output_create(&output, wator, 1) &&
    __wator_io_format(&output, wator, WATOR_IO_TEXT, 0, 1);

  for (
    u64 k = 0;
    ok && k < output.s_pieces;
    k++
  )
    ok = fwrite(output.pieces[k]->data, 1, output.pieces[k]->size, out) == output.pieces[k]->size;

  __wator_io_output_destroy(&output);

  return ok;
}

/* ====================# PRIVATE: THREADS #==================== */

void* __wator_io_thread(void* arg) {
  const WatorIoArg* a = arg;
  a->task(a->ctx, a->id, a->s_ids);
  return NULL;
}

/*
  Runs task(ctx, id, s_threads) for id = 0 .. s_threads - 1, on s_threads
  threads, id 0 on the caller. A share whose thread cannot be created runs
  on the caller after the others, so the result never depends on thread
  creation. One thread in the sequential build.
*/
void __wator_io_parallel(i32 s_threads, const WatorIoTask task, void* ctx) {
#ifdef WATOR_SEQUENTIAL
  s_threads = 1;
#endif
  if (s_threads <= 1) {
    task(ctx, 0, 1);
    return;
  }

  const u64 s_n = (u64)s_threads;
  Arena* arena = arena_create(s_n * (sizeof(pthread_t) + sizeof(WatorIoArg) + sizeof(bool)) + 4 * WATOR_IO_SLACK, 1);
  pthread_t*  threads = arena != NULL ? (pthread_t*)arena_alloc(arena, s_n * sizeof(pthread_t))   : NULL;
  WatorIoArg* args    = arena != NULL ? (WatorIoArg*)arena_alloc(arena, s_n * sizeof(WatorIoArg)) : NULL;
  bool*       started = arena != NULL ? (bool*)arena_alloc(arena, s_n * sizeof(bool))             : NULL;

  if (threads == NULL || args == NULL || started == NULL) {
    for (i32 id = 0; id < s_threads; id++)
      task(ctx, id, s_threads);

    arena_destroy(arena);
    return;
  }

  for (i32 id = 1; id < s_threads; id++) {
    args[id]    = (WatorIoArg){ .task = task, .ctx = ctx, .id = id, .s_ids = s_threads };
    started[id] = pthread_create(&threads[id], NULL, __wator_io_thread, &args[id]) == 0;
  }

  task(ctx, 0, s_threads);

  for (i32 id = 1; id < s_threads; id++) {
    if (started[id])
      pthread_join(threads[id], NULL);
    else
      task(ctx, id, s_threads);
  }

  arena_destroy(arena);
}

f64 __wator_io_now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);

  return (f64)t.tv_sec * 1e3 + (f64)t.tv_nsec / 1e6;
}

/* ====================# PRIVATE: READ #==================== */

i64 __wator_io_read_fd(void* src, u8* buf, const u64 cap) {
  const i32 fd = *(const i32*)src;

  for (;;) {
    const i64 got = (i64)read(fd, buf, cap);
    if (got >= 0 || errno != EINTR)
      return got;
  }
}

i64 __wator_io_read_stream(void* src, u8* buf, const u64 cap) {
  FILE* in = src;
  const u64 got = fread(buf, 1, cap, in);

  return got == 0 && ferror(in) ? -1 : (i64)got;
}

/*
  Opens path (stdin when NULL or "-"): a regular file is mapped, from the
  current offset (stdin may be past its start); anything else is read to
  its end. False (logged) if it cannot be opened or read.
*/
bool __wator_io_input_open(WatorIoInput* input, const char* path) {
  *input = (WatorIoInput){ 0 };

  const bool  is_stdin = path == NULL || strcmp(path, "-") == 0;
  const char* name     = is_stdin ? "stdin" : path;
  i32 fd = is_stdin ? STDIN_FILENO : open(path, O_RDONLY);
  if (fd < 0) {
    JOURNAL_ERROR("cannot open %s: %s", name, strerror(errno));
    return false;
  }

  bool ok = false;
  struct stat st;
  if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
    off_t at = lseek(fd, 0, SEEK_CUR);
    if (at < 0 || at > st.st_size)
      at = 0;

    void* map = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (map != MAP_FAILED) {
      input->map    = map;
      input->s_map  = (u64)st.st_size;
      input->source = (WatorIoSource){
        .data   = (const u8*)map + at,
        .s_data = (u64)(st.st_size - at),
        .name   = name,
      };
      ok = true;
    }
  }

  if (!ok)
    ok = __wator_io_input_slurp(input, __wator_io_read_fd, &fd, name);

  if (!is_stdin)
    close(fd);

  return ok;
}

/*
  Reads src to its end with reader, into WATOR_IO_READ_PIECE pieces of a
  scratch arena, then copies them into one buffer in input->arena (one
  node): the parsers index the input directly. False (logged) on a read
  error or no memory.
*/
bool __wator_io_input_slurp(WatorIoInput* input, const WatorIoReader reader, void* src, const char* name) {
  Arena* scratch = arena_create(WATOR_IO_READ_NODE, WATOR_IO_NODES_MAX);
  if (scratch == NULL) {
    JOURNAL_ERROR("%s: out of memory", name);
    return false;
  }

  WatorIoBand pieces = { 0 };
  u64 s_data = 0;
  for (;;) {
    if (!__wator_io_band_reserve(&pieces, scratch, WATOR_IO_READ_PIECE)) {
      JOURNAL_ERROR("%s: out of memory after %" PRIu64 " bytes", name, s_data);
      arena_destroy(scratch);
      return false;
    }

    WatorIoPiece* last = pieces.last;
    const i64 got = reader(src, last->data + last->size, last->cap - last->size);
    if (got < 0) {
      JOURNAL_ERROR("cannot read %s: %s", name, strerror(errno));
      arena_destroy(scratch);
      return false;
    }

    if (got == 0)
      break;

    last->size += (u64)got;
    s_data     += (u64)got;
  }

  input->arena = arena_create(s_data + WATOR_IO_SLACK, 1);
  u8* data = input->arena != NULL ? (u8*)arena_alloc(input->arena, s_data + 1) : NULL;
  if (data == NULL) {
    JOURNAL_ERROR("%s: out of memory for %" PRIu64 " bytes", name, s_data);
    arena_destroy(scratch);
    return false;
  }

  u64 at = 0;
  for (const WatorIoPiece* piece = pieces.first; piece != NULL; piece = piece->next) {
    memcpy(data + at, piece->data, piece->size);
    at += piece->size;
  }

  arena_destroy(scratch);
  input->source = (WatorIoSource){ .data = data, .s_data = s_data, .name = name };

  return true;
}

bool __wator_io_input_close(WatorIoInput* input) {
  if (input->map != NULL)
    munmap(input->map, input->s_map);

  if (input->arena != NULL)
    arena_destroy(input->arena);

  *input = (WatorIoInput){ 0 };

  return true;
}

// The codec of the bytes: binary when they start with its magic, else text.
const WatorIoCodec* __wator_io_codec_of(const u8* data, const u64 s_data) {
  return wator_io_binary.is(data, s_data) ? &wator_io_binary : &wator_io_text;
}

bool __wator_io_load(Wator* wator, const WatorIoSource* src, const i32 s_threads) {
  if (src->s_data == 0) {
    JOURNAL_ERROR("%s: empty input", src->name);
    return false;
  }

  return __wator_io_codec_of(src->data, src->s_data)->load(wator, src, s_threads < 1 ? 1 : s_threads);
}

/*
  Validates the parameters, in input order (GEN_PROC_RABBITS
  GEN_PROC_FOXES GEN_FOOD_FOXES N_GEN R C N), and allocates the world;
  logs what is wrong. The GEN_* fit the u16 ages.
*/
bool __wator_io_setup(Wator* wator, const i64 params[7], const char* name) {
  static const char* const what[] = {
    "GEN_PROC_RABBITS", "GEN_PROC_FOXES", "GEN_FOOD_FOXES", "N_GEN", "R", "C", "N",
  };

  for (i32 i = 0; i < 7; i++) {
    const i64 max = i < 3 ? UINT16_MAX : INT32_MAX;
    const i64 min = i == 4 || i == 5 ? 1 : 0;
    if (params[i] < min || params[i] > max) {
      JOURNAL_ERROR(
        "%s: %s = %" PRId64 " is outside %" PRId64 " .. %" PRId64,
        name, what[i], params[i], min, max
      );
      return false;
    }
  }

  WatorParams* p = &wator->params;
  p->s_gen_proc_rabbits = (i32)params[0];
  p->s_gen_proc_foxes   = (i32)params[1];
  p->s_gen_food_foxes   = (i32)params[2];
  p->s_gen              = (i32)params[3];
  p->s_rebalance_every  = WATOR_REBALANCE_EVERY;
  wator->run            = false;

  __wator_free(wator);  // a second load replaces the first world
  if (!__wator_alloc(wator, (i32)params[4], (i32)params[5])) {
    JOURNAL_ERROR("%s: cannot allocate a %" PRId64 " x %" PRId64 " world", name, params[4], params[5]);
    return false;
  }

  return true;
}

void __wator_io_count_tiles_task(void* ctx, const i32 id, const i32 s_ids) {
  Wator* wator = ctx;
  const u64 s_tiles = (u64)wator->tiling.s_tiles;

  __wator_count_tiles_range(
    wator,
    (i32)__wator_io_split(s_tiles, id,     s_ids),
    (i32)__wator_io_split(s_tiles, id + 1, s_ids)
  );
}

// Builds every tile's occupancy tree from world[0], a run of slots per thread.
void __wator_io_count_tiles(Wator* wator, const i32 s_threads) {
  __wator_io_parallel(s_threads < wator->tiling.s_tiles ? s_threads : wator->tiling.s_tiles, __wator_io_count_tiles_task, wator);
}

/* ====================# PRIVATE: WRITE #==================== */

/*
  An output for wator on s_threads threads: WATOR_IO_BANDS row bands per
  thread (at most one per row) after the header band, and room for one
  arena per thread. False on allocation failure; destroy it either way.
*/
bool __wator_io_output_create(WatorIoOutput* out, const Wator* wator, const i32 s_threads) {
  *out = (WatorIoOutput){ 0 };

  const i32 s_ids = s_threads < 1 ? 1 : s_threads;
  i32 s_row_bands = WATOR_IO_BANDS * s_ids;
  if (s_row_bands > wator->s_rows)
    s_row_bands = wator->s_rows;

  out->s_bands  = s_row_bands + 1;
  out->s_arenas = s_ids;
  out->arena    = arena_create(WATOR_IO_META_NODE, WATOR_IO_NODES_MAX);
  if (out->arena == NULL)
    return false;

  out->bands  = (WatorIoBand*)arena_alloc(out->arena, (u64)out->s_bands * sizeof(WatorIoBand));
  out->arenas = (Arena**)arena_alloc(out->arena, (u64)out->s_arenas * sizeof(Arena*));
  if (out->bands == NULL || out->arenas == NULL)
    return false;

  memset(out->bands,  0, (u64)out->s_bands * sizeof(WatorIoBand));
  memset(out->arenas, 0, (u64)out->s_arenas * sizeof(Arena*));

  return true;
}

// Chains every band's pieces into one table, in file order, with offsets.
bool __wator_io_output_flatten(WatorIoOutput* out) {
  u64 s_pieces = 0;
  for (i32 b = 0; b < out->s_bands; b++) {
    if (out->bands[b].oom)
      return false;

    for (const WatorIoPiece* piece = out->bands[b].first; piece != NULL; piece = piece->next)
      s_pieces++;
  }

  out->table  = arena_create(s_pieces * sizeof(WatorIoPiece*) + WATOR_IO_SLACK, 1);
  out->pieces = out->table != NULL ? (WatorIoPiece**)arena_alloc(out->table, s_pieces * sizeof(WatorIoPiece*) + 1) : NULL;
  if (out->pieces == NULL)
    return false;

  u64 offset = 0;
  for (i32 b = 0; b < out->s_bands; b++)
    for (WatorIoPiece* piece = out->bands[b].first; piece != NULL; piece = piece->next) {
      piece->offset = offset;
      offset += piece->size;
      out->pieces[out->s_pieces++] = piece;
    }

  return true;
}

bool __wator_io_output_destroy(WatorIoOutput* out) {
  if (out->arenas != NULL)
    for (i32 id = 0; id < out->s_arenas; id++)
      if (out->arenas[id] != NULL)
        arena_destroy(out->arenas[id]);

  if (out->file != NULL)
    arena_destroy(out->file);

  if (out->table != NULL)
    arena_destroy(out->table);

  if (out->arena != NULL)
    arena_destroy(out->arena);

  *out = (WatorIoOutput){ 0 };

  return true;
}

// Lays world[0] out in `format`, then flattens the pieces.
bool __wator_io_format(WatorIoOutput* out, const Wator* wator, const WatorIoFormat format, const i32 s_gen, const i32 s_threads) {
  const WatorIoCodec* codec = format == WATOR_IO_BINARY ? &wator_io_binary : &wator_io_text;

  return
    codec->format(out, wator, s_gen, s_threads < 1 ? 1 : s_threads) &&
    __wator_io_output_flatten(out);
}

// A piece with cap bytes of its own after it (cap 0: the caller points data).
WatorIoPiece* __wator_io_piece_create(Arena* arena, const u64 cap) {
  WatorIoPiece* piece = (WatorIoPiece*)arena_alloc(arena, sizeof(WatorIoPiece) + cap);
  if (piece == NULL)
    return NULL;

  *piece = (WatorIoPiece){
    .next = NULL,
    .data = cap > 0 ? (u8*)(piece + 1) : NULL,
    .cap  = cap,
  };

  return piece;
}

// Makes room for s_bytes at the end of the band, in a new piece if needed;
// false (and band->oom) when the arena is full.
bool __wator_io_band_reserve(WatorIoBand* band, Arena* arena, const u64 s_bytes) {
  if (band->last != NULL && band->last->cap - band->last->size >= s_bytes)
    return true;

  WatorIoPiece* piece = __wator_io_piece_create(arena, s_bytes > WATOR_IO_PIECE ? s_bytes : WATOR_IO_PIECE);
  if (piece == NULL) {
    band->oom = true;
    return false;
  }

  if (band->last != NULL)
    band->last->next = piece;
  else
    band->first = piece;

  band->last = piece;

  return true;
}

void __wator_io_put_task(void* ctx, const i32 id, const i32 s_ids) {
  WatorIoPut* job = ctx;

  for (u64 k = (u64)id; k < job->out->s_pieces; k += (u64)s_ids) {
    const WatorIoPiece* piece = job->out->pieces[k];
    const u8* p    = piece->data;
    u64       left = piece->size;
    u64       at   = job->base + piece->offset;

    while (left > 0) {
      const i64 put = (i64)pwrite(job->fd, p, left, (off_t)at);
      if (put < 0 && errno == EINTR)
        continue;

      if (put <= 0) {
        __atomic_store_n(&job->error, put < 0 ? errno : EIO, __ATOMIC_RELAXED);
        return;
      }

      p    += put;
      left -= (u64)put;
      at   += (u64)put;
    }
  }
}

/*
  Writes the pieces in file order: to a regular file, each with one pwrite
  at its offset, in parallel; to anything else, one after another. A file
  opened for appending (`>>`) also goes one after another: there pwrite
  ignores the offset and appends, so the pieces would land in the order
  the threads finish. False (logged) on a write error.
*/
bool __wator_io_put(const WatorIoOutput* out, const i32 fd, const i32 s_threads, const char* name) {
  WatorIoPut job = { .out = out, .fd = fd };

  struct stat st;
  const i32   flags  = fcntl(fd, F_GETFL);
  const bool  append = flags >= 0 && (flags & O_APPEND) != 0;
  const off_t base   = lseek(fd, 0, SEEK_CUR);
  if (!append && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && base >= 0) {
    const WatorIoPiece* last = out->s_pieces > 0 ? out->pieces[out->s_pieces - 1] : NULL;
    const u64 s_bytes = last != NULL ? last->offset + last->size : 0;

    job.base = (u64)base;
    __wator_io_parallel((u64)s_threads < out->s_pieces ? s_threads : (i32)out->s_pieces, __wator_io_put_task, &job);

    if (job.error == 0)
      lseek(fd, base + (off_t)s_bytes, SEEK_SET);  // later writes go after
  } else {
    for (u64 k = 0; k < out->s_pieces && job.error == 0; k++) {
      const u8* p    = out->pieces[k]->data;
      u64       left = out->pieces[k]->size;

      while (left > 0) {
        const i64 put = (i64)write(fd, p, left);
        if (put < 0 && errno == EINTR)
          continue;

        if (put <= 0) {
          job.error = put < 0 ? errno : EIO;
          break;
        }

        p    += put;
        left -= (u64)put;
      }
    }
  }

  if (job.error != 0) {
    JOURNAL_ERROR("cannot write %s: %s", name, strerror(job.error));
    return false;
  }

  return true;
}
