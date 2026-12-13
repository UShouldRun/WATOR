/**
 * @file wator_io_private.h
 * @brief WatorIo internals: the codec interface, buffers and private prototypes
 *
 * Includes the public API, the world's internals (the I/O writes straight
 * into the tiles), the binary format and the journal, then defines the
 * data layouts and declares every internal function. Only the sources of
 * the library (wator_io.c, wator_io_text.c, wator_io_binary.c) and its
 * tests include this header.
 *
 * * Codecs: a format is a WatorIoCodec, three functions behind one
 *   interface, wator_io_text (wator_io_text.c) and wator_io_binary
 *   (wator_io_binary.c); wator_io.c holds what they share (threads, the
 *   input, the output pieces, the writes) and the public API.
 *
 * * Read: a regular file is mmap-ed (its pages fault in on the thread
 *   that parses them), a pipe is read into one arena; the codec is the
 *   first whose `is` accepts the bytes (binary has a magic; text takes the
 *   rest). Its `load` parses on s_threads threads into a world it
 *   allocates, then builds each tile's occupancy tree in parallel.
 *
 * * Write: the codec's `format` lays world[0] out as pieces: bands[0] is
 *   the header, then the rows are cut into WATOR_IO_BANDS bands per thread
 *   (more bands than threads: animals are not spread evenly), formatted by
 *   the threads in turn (band b on thread b % T). The pieces, in band
 *   order, are the file: each is written with one pwrite at its prefix-sum
 *   offset to a regular file (in parallel), or in order to a pipe.
 *
 * * Memory: arenas (Arena-Allocator), one lifetime each: per read, the
 *   piped input and the parse's bookkeeping; per write, the bands and the
 *   piece table, the binary file (one node), and one arena per thread for
 *   its text pieces (WATOR_IO_PIECE bytes each, never reallocated).
 */
#ifndef __WATOR_IO_PRIVATE_H__
#define __WATOR_IO_PRIVATE_H__

#include "wator_io.h"
#include "wator_private.h"
#include "wator_format.h"
#include "journal.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* ====================# DATA LAYOUT #==================== */

#define WATOR_IO_PIECE       KB(64)       // bytes of a text output piece
#define WATOR_IO_THREAD_NODE MB(4)        // arena node of a formatting thread
#define WATOR_IO_META_NODE   MB(1)        // arena node of one read's or write's bookkeeping
#define WATOR_IO_READ_PIECE  MB(1)        // bytes read from a pipe at a time
#define WATOR_IO_READ_NODE   MB(16)       // arena node of a piped input
#define WATOR_IO_NODES_MAX   (1ull << 32) // arenas grow until memory runs out
#define WATOR_IO_SLACK       64           // above a one-node arena's payload: its headers
#define WATOR_IO_BANDS       8            // output row bands per thread
#define WATOR_IO_CHUNK_MIN   KB(64)       // text input bytes per parsing thread, at least
#define WATOR_IO_MSG         160          // bytes of a text parse error message
#define WATOR_IO_LINE_MAX    32           // bytes of the longest text object line

typedef struct wator_io_source WatorIoSource;
typedef struct wator_io_input  WatorIoInput;
typedef struct wator_io_piece  WatorIoPiece;
typedef struct wator_io_band   WatorIoBand;
typedef struct wator_io_output WatorIoOutput;
typedef struct wator_io_codec  WatorIoCodec;
typedef struct wator_io_error  WatorIoError;
typedef struct wator_io_chunk  WatorIoChunk;

// A share of a parallel job: task(ctx, id, s_ids) for id = 0 .. s_ids - 1.
typedef void (*WatorIoTask)   (void* ctx, const i32 id, const i32 s_ids);
// Reads up to cap bytes into buf: the count, 0 at the end, -1 on error.
typedef i64  (*WatorIoReader) (void* src, u8* buf, const u64 cap);

// Bytes to parse, and the name its messages give them.
struct wator_io_source {
  const u8*   data;
  u64         s_data;
  const char* name;
};

// An opened input: a mapped file, or a pipe read into `arena`.
struct wator_io_input {
  WatorIoSource source;

  void* map;
  u64   s_map;

  Arena* arena;
};

// A run of output bytes; pieces chain in file order. offset: its place in
// the file, set by __wator_io_output_flatten.
struct wator_io_piece {
  WatorIoPiece* next;
  u8*           data;
  u64
    size,
    cap,
    offset;
};

// The pieces of one band of rows (bands[0]: the header).
struct wator_io_band {
  WatorIoPiece* first,
              * last;
  u64  s_objects;
  bool oom;
};

/*
  A formatted world: bands[0 .. s_bands - 1] in file order; `pieces`, the
  same chained pieces flattened into one table, s_pieces long, once the
  codec is done (__wator_io_output_flatten).
*/
struct wator_io_output {
  Arena* arena;   // the bands, the header pieces
  Arena* file;    // binary: the whole file, in one node
  Arena* table;   // the piece table, in one node
  Arena** arenas; // text: one per thread, its pieces
  i32 s_arenas;

  WatorIoBand* bands;
  i32 s_bands;

  WatorIoPiece** pieces;
  u64 s_pieces;
};

/*
  A format: wator_io_text and wator_io_binary.
    is:     whether the bytes are in this format;
    load:   parses src into wator (allocated here) on s_threads threads,
            occupancy trees included; false on malformed input, logged,
            with wator left without buffers;
    format: lays world[0] out in out (created by the caller) on s_threads
            threads, with s_gen as N_GEN; false on allocation failure.
*/
struct wator_io_codec {
  const char* name;
  bool (*is)     (const u8* data, const u64 s_data);
  bool (*load)   (Wator* wator, const WatorIoSource* src, const i32 s_threads);
  bool (*format) (WatorIoOutput* out, const Wator* wator, const i32 s_gen, const i32 s_threads);
};

extern const WatorIoCodec wator_io_text;
extern const WatorIoCodec wator_io_binary;

// A thread of __wator_io_parallel: its share of the task.
typedef struct wator_io_arg WatorIoArg;

struct wator_io_arg {
  WatorIoTask task;
  void*       ctx;
  i32
    id,
    s_ids;
};

// The parallel write of an output to a regular file.
typedef struct wator_io_put WatorIoPut;

struct wator_io_put {
  const WatorIoOutput* out;

  i32
    fd,
    error;  // errno of the first failure, 0 if none

  u64 base;  // file offset of the first piece
};

// The first error of a text chunk: its line (0 = none) and what is wrong.
struct wator_io_error {
  u64  line;
  char msg[WATOR_IO_MSG];
};

/*
  A share of the object lines of a text input, cut at line starts: pass 1
  counts its lines and object lines, the prefix sums give its first line
  number and object index, pass 2 parses it.
*/
struct wator_io_chunk {
  const u8* begin,
          * end;
  u64
    s_lines,
    s_objects,
    line0,
    object0,
    s_placed;

  WatorIoError error;
};

// A text load: the world, its chunks, and N (objects past it are ignored).
typedef struct wator_io_text_job WatorIoText;

struct wator_io_text_job {
  Wator*        wator;
  WatorIoChunk* chunks;
  u64           s_objects;
};

// A binary load: the world, the packed rows, objects decoded per thread.
typedef struct wator_io_binary_job WatorIoBinary;

struct wator_io_binary_job {
  Wator*    wator;
  const u8* grid;
  u64       s_row;
  u64*      s_placed;
};

// A format: the output and its world.
typedef struct wator_io_job WatorIoJob;

struct wator_io_job {
  WatorIoOutput* out;
  const Wator*   wator;
};

/* ====================# HELPERS #==================== */

// Start of part id of s_ids equal parts of [0, total).
static inline u64 __wator_io_split(const u64 total, const i32 id, const i32 s_ids) {
  return total * (u64)id / (u64)s_ids;  // total * id stays far below 2^64
}

// Rows [*r0, *r1) of row band `band` (1 .. s_bands - 1; bands[0] is the header).
static inline void __wator_io_band_rows(const Wator* wator, const i32 s_bands, const i32 band, i32* r0, i32* r1) {
  *r0 = (i32)__wator_io_split((u64)wator->s_rows, band - 1, s_bands - 1);
  *r1 = (i32)__wator_io_split((u64)wator->s_rows, band,     s_bands - 1);
}

// WATOR_* type of world[0] at local column lcol of a tile row (row_bits:
// the spread local row, shifted to the odd bits).
static inline u8 __wator_io_cell(const WatorTile* tile, const u64 row_bits, const i32 lcol) {
  return __wator_world_grid_get(tile->world[0].grid, (u32)(row_bits | __wator_morton_spread((u32)lcol)));
}

/* ====================# PRIVATE: THREADS (wator_io.c) #==================== */

void                __wator_io_parallel       (i32 s_threads, const WatorIoTask task, void* ctx);
void*               __wator_io_thread         (void* arg);
f64                 __wator_io_now_ms         (void);

/* ====================# PRIVATE: READ (wator_io.c) #==================== */

i64                 __wator_io_read_fd        (void* src, u8* buf, const u64 cap);
i64                 __wator_io_read_stream    (void* src, u8* buf, const u64 cap);
bool                __wator_io_input_open     (WatorIoInput* input, const char* path);
bool                __wator_io_input_slurp    (WatorIoInput* input, const WatorIoReader reader, void* src, const char* name);
bool                __wator_io_input_close    (WatorIoInput* input);
const WatorIoCodec* __wator_io_codec_of       (const u8* data, const u64 s_data);
bool                __wator_io_load           (Wator* wator, const WatorIoSource* src, const i32 s_threads);
bool                __wator_io_setup          (Wator* wator, const i64 params[7], const char* name);
void                __wator_io_count_tiles    (Wator* wator, const i32 s_threads);
void                __wator_io_count_tiles_task (void* ctx, const i32 id, const i32 s_ids);

/* ====================# PRIVATE: WRITE (wator_io.c) #==================== */

bool                __wator_io_output_create  (WatorIoOutput* out, const Wator* wator, const i32 s_threads);
bool                __wator_io_output_flatten (WatorIoOutput* out);
bool                __wator_io_output_destroy (WatorIoOutput* out);
bool                __wator_io_format         (WatorIoOutput* out, const Wator* wator, const WatorIoFormat format, const i32 s_gen, const i32 s_threads);
WatorIoPiece*       __wator_io_piece_create   (Arena* arena, const u64 cap);
bool                __wator_io_band_reserve   (WatorIoBand* band, Arena* arena, const u64 s_bytes);
bool                __wator_io_put            (const WatorIoOutput* out, const i32 fd, const i32 s_threads, const char* name);
void                __wator_io_put_task       (void* ctx, const i32 id, const i32 s_ids);

/* ====================# PRIVATE: TEXT (wator_io_text.c) #==================== */

bool                __wator_io_text_is          (const u8* data, const u64 s_data);
bool                __wator_io_text_load        (Wator* wator, const WatorIoSource* src, i32 s_threads);
bool                __wator_io_text_format      (WatorIoOutput* out, const Wator* wator, const i32 s_gen, const i32 s_threads);
bool                __wator_io_text_int         (const u8** p, const u8* end, i64* out, const bool lines, u64* line);
void                __wator_io_text_chunks      (WatorIoChunk* chunks, const i32 s_chunks, const u8* begin, const u8* end);
void                __wator_io_text_count_task  (void* ctx, const i32 id, const i32 s_ids);
void                __wator_io_text_fail        (WatorIoChunk* c, const u64 line, const char* fmt, const u8* tok, const u64 s_tok);
void                __wator_io_text_parse_task  (void* ctx, const i32 id, const i32 s_ids);
void                __wator_io_text_format_task (void* ctx, const i32 id, const i32 s_ids);

/* ====================# PRIVATE: BINARY (wator_io_binary.c) #==================== */

bool                __wator_io_binary_is          (const u8* data, const u64 s_data);
bool                __wator_io_binary_load        (Wator* wator, const WatorIoSource* src, i32 s_threads);
bool                __wator_io_binary_format      (WatorIoOutput* out, const Wator* wator, const i32 s_gen, const i32 s_threads);
void                __wator_io_binary_load_task   (void* ctx, const i32 id, const i32 s_ids);
void                __wator_io_binary_format_task (void* ctx, const i32 id, const i32 s_ids);

#endif // !__WATOR_IO_PRIVATE_H__
