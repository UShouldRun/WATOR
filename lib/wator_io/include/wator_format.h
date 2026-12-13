/**
 * @file wator_format.h
 * @brief The binary world format: layout and header (de)serialisation
 *
 * The course format is text: a parameter line, then one "OBJECT X Y" line
 * per object. It stays the default on stdin and stdout. The binary format
 * is for the extra, larger worlds (tools/genworld -b), where parsing and
 * printing text would dominate: it is a fixed header and the grid itself,
 * so it is read and written with no parsing and at a fixed offset per row,
 * which makes both trivially parallel.
 *
 * Layout (little-endian, no padding between fields):
 *   offset  size  field
 *        0     8  magic "WATORBN1"
 *        8     4  i32 GEN_PROC_RABBITS
 *       12     4  i32 GEN_PROC_FOXES
 *       16     4  i32 GEN_FOOD_FOXES
 *       20     4  i32 N_GEN
 *       24     4  i32 R (rows)
 *       28     4  i32 C (columns)
 *       32     4  u32 flags, 0
 *       36     4  u32 reserved, 0
 *       40     8  u64 N, the object count (a checksum: the grid holds them)
 *       48        grid: R rows of ceil(C / 4) bytes, row-major; cell (x, y)
 *                 is in byte 48 + x * ceil(C / 4) + y / 4, bits
 *                 2 * (y % 4) .. 2 * (y % 4) + 1, with the WATOR_* values
 *                 (0 empty, 1 rock, 2 rabbit, 3 fox)
 *
 * The file is exactly 48 + R * ceil(C / 4) bytes. An output file has the
 * same layout, with N_GEN written as 0 (as the text format does).
 *
 * Header only, with no dependency but utils.h, so tools/genworld can use it.
 */
#ifndef __WATOR_FORMAT_H__
#define __WATOR_FORMAT_H__

#include <string.h>

#include "utils.h"

#define WATOR_BIN_MAGIC  "WATORBN1"
#define WATOR_BIN_HEADER 48

typedef struct wator_bin_header WatorBinHeader;

struct wator_bin_header {
  i32 
    s_gen_proc_rabbits,
    s_gen_proc_foxes,
    s_gen_food_foxes,
    s_gen,
    s_rows,
    s_cols;
  u64 
    s_objects;
};

// Bytes of one packed row: 4 cells per byte.
static inline u64 wator_bin_row_bytes(const i32 s_cols) {
  return ((u64)s_cols + 3) / 4;
}

// Bytes of a whole file.
static inline u64 wator_bin_size(const i32 s_rows, const i32 s_cols) {
  return WATOR_BIN_HEADER + (u64)s_rows * wator_bin_row_bytes(s_cols);
}

static inline void __wator_bin_put32(u8* p, const u32 v) {
  p[0] = (u8)v;
  p[1] = (u8)(v >> 8);
  p[2] = (u8)(v >> 16);
  p[3] = (u8)(v >> 24);
}

static inline u32 __wator_bin_get32(const u8* p) {
  return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}

// Writes the 48 header bytes to out.
static inline void wator_bin_header_write(u8* out, const WatorBinHeader* h) {
  memset(out, 0, WATOR_BIN_HEADER);
  memcpy(out, WATOR_BIN_MAGIC, 8);
  __wator_bin_put32(out +  8, (u32)h->s_gen_proc_rabbits);
  __wator_bin_put32(out + 12, (u32)h->s_gen_proc_foxes);
  __wator_bin_put32(out + 16, (u32)h->s_gen_food_foxes);
  __wator_bin_put32(out + 20, (u32)h->s_gen);
  __wator_bin_put32(out + 24, (u32)h->s_rows);
  __wator_bin_put32(out + 28, (u32)h->s_cols);
  __wator_bin_put32(out + 40, (u32)h->s_objects);
  __wator_bin_put32(out + 44, (u32)(h->s_objects >> 32));
}

// True when the buffer starts with the binary magic.
static inline bool wator_bin_is(const u8* data, const u64 size) {
  return size >= 8 && memcmp(data, WATOR_BIN_MAGIC, 8) == 0;
}

// Reads the header; false if the buffer is too short or not binary.
static inline bool wator_bin_header_read(const u8* data, const u64 size, WatorBinHeader* h) {
  if (size < WATOR_BIN_HEADER || !wator_bin_is(data, size))
    return false;

  h->s_gen_proc_rabbits = (i32)__wator_bin_get32(data +  8);
  h->s_gen_proc_foxes   = (i32)__wator_bin_get32(data + 12);
  h->s_gen_food_foxes   = (i32)__wator_bin_get32(data + 16);
  h->s_gen              = (i32)__wator_bin_get32(data + 20);
  h->s_rows             = (i32)__wator_bin_get32(data + 24);
  h->s_cols             = (i32)__wator_bin_get32(data + 28);
  h->s_objects          = (u64)__wator_bin_get32(data + 40) | (u64)__wator_bin_get32(data + 44) << 32;
  return true;
}

#endif // !__WATOR_FORMAT_H__
