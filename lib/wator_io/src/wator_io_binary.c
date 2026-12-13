#include "wator_io_private.h"

/*
  The binary format of wator_format.h: a 48-byte header, then R rows of
  ceil(C / 4) bytes, 2 bits per cell.

  Load: each thread decodes the rows of its own run of tile slots straight
  into those tiles, then builds their occupancy trees; no two threads
  touch a tile, so there are no atomics. The header's N is a checksum: the
  decoded objects must add up to it.

  Format: the file has a fixed size, so it is one buffer in one arena
  node; each thread packs its bands of rows at their fixed offsets, and
  each band's piece points at its rows.
*/

const WatorIoCodec wator_io_binary = {
  .name   = "binary",
  .is     = __wator_io_binary_is,
  .load   = __wator_io_binary_load,
  .format = __wator_io_binary_format,
};

/* ====================# CODEC #==================== */

bool __wator_io_binary_is(const u8* data, const u64 s_data) {
  return wator_bin_is(data, s_data);
}

bool __wator_io_binary_load(Wator* wator, const WatorIoSource* src, i32 s_threads) {
  WatorBinHeader h;
  if (!wator_bin_header_read(src->data, src->s_data, &h)) {
    JOURNAL_ERROR(
      "%s: truncated binary header (%" PRIu64 " bytes, %d expected)",
      src->name, src->s_data, WATOR_BIN_HEADER
    );
    return false;
  }

  if (h.s_rows > 0 && h.s_cols > 0 && src->s_data != wator_bin_size(h.s_rows, h.s_cols)) {
    JOURNAL_ERROR(
      "%s: %" PRIu64 " bytes, a %d x %d binary world has %" PRIu64,
      src->name, src->s_data, h.s_rows, h.s_cols, wator_bin_size(h.s_rows, h.s_cols)
    );
    return false;
  }

  const i64 params[7] = {
    h.s_gen_proc_rabbits,
    h.s_gen_proc_foxes,
    h.s_gen_food_foxes,
    h.s_gen,
    h.s_rows,
    h.s_cols,
    0,  // N is checked against the grid below
  };
  if (!__wator_io_setup(wator, params, src->name))
    return false;

  if (s_threads > wator->tiling.s_tiles)
    s_threads = wator->tiling.s_tiles;

  Arena* arena = arena_create((u64)s_threads * sizeof(u64) + WATOR_IO_SLACK, 1);
  u64* s_placed = arena != NULL ? (u64*)arena_alloc(arena, (u64)s_threads * sizeof(u64)) : NULL;
  if (s_placed == NULL) {
    JOURNAL_ERROR("%s: out of memory", src->name);
    arena_destroy(arena);
    __wator_free(wator);
    return false;
  }

  WatorIoBinary job = {
    .wator     = wator,
    .grid      = src->data + WATOR_BIN_HEADER,
    .s_row     = wator_bin_row_bytes(h.s_cols),
    .s_placed  = s_placed,
  };
  __wator_io_parallel(s_threads, __wator_io_binary_load_task, &job);

  u64 s_objects = 0;
  for (i32 k = 0; k < s_threads; k++)
    s_objects += s_placed[k];

  arena_destroy(arena);

  if (s_objects != h.s_objects) {
    JOURNAL_ERROR(
      "%s: the header announces N = %" PRIu64 " objects, the grid holds %" PRIu64 " (corrupt file?)",
      src->name, h.s_objects, s_objects
    );
    __wator_free(wator);
    return false;
  }

  return true;
}

bool __wator_io_binary_format(WatorIoOutput* out, const Wator* wator, const i32 s_gen, const i32 s_threads) {
  const u64 s_file = wator_bin_size(wator->s_rows, wator->s_cols);
  const u64 s_row  = wator_bin_row_bytes(wator->s_cols);

  out->file = arena_create(s_file + WATOR_IO_SLACK, 1);
  u8* file  = out->file != NULL ? (u8*)arena_alloc(out->file, s_file) : NULL;
  if (file == NULL)
    return false;

  // One piece per band, pointing into the file.
  for (i32 b = 0; b < out->s_bands; b++) {
    WatorIoPiece* piece = __wator_io_piece_create(out->arena, 0);
    if (piece == NULL)
      return false;

    i32 r0 = 0, r1 = 0;
    if (b > 0)
      __wator_io_band_rows(wator, out->s_bands, b, &r0, &r1);

    piece->data = b == 0 ? file : file + WATOR_BIN_HEADER + (u64)r0 * s_row;
    piece->size = b == 0 ? WATOR_BIN_HEADER : (u64)(r1 - r0) * s_row;
    piece->cap  = piece->size;

    out->bands[b].first = piece;
    out->bands[b].last  = piece;
  }

  WatorIoJob job = {
    .out   = out,
    .wator = wator,
  };
  __wator_io_parallel(s_threads, __wator_io_binary_format_task, &job);

  u64 s_objects = 0;
  for (i32 b = 1; b < out->s_bands; b++)
    s_objects += out->bands[b].s_objects;

  const WatorParams* p = &wator->params;
  const WatorBinHeader h = {
    .s_gen_proc_rabbits = p->s_gen_proc_rabbits,
    .s_gen_proc_foxes   = p->s_gen_proc_foxes,
    .s_gen_food_foxes   = p->s_gen_food_foxes,
    .s_gen              = s_gen,
    .s_rows             = wator->s_rows,
    .s_cols             = wator->s_cols,
    .s_objects          = s_objects,
  };
  wator_bin_header_write(file, &h);

  return true;
}

/* ====================# LOAD #==================== */

// Decodes the rows of its run of tile slots into them, then their trees.
void __wator_io_binary_load_task(void* ctx, const i32 id, const i32 s_ids) {
  WatorIoBinary* job = ctx;
  Wator* wator = job->wator;
  const WatorTiling* tiling = &wator->tiling;
  const i32
    t     = tiling->t,
    side  = 1 << t,
    begin = (i32)__wator_io_split((u64)tiling->s_tiles, id,     s_ids),
    end   = (i32)__wator_io_split((u64)tiling->s_tiles, id + 1, s_ids);

  u64 s_placed = 0;
  for (i32 slot = begin; slot < end; slot++) {
    WatorTile* tile = &tiling->tiles[slot];
    const i32
      r0 = tile->trow << t,
      c0 = tile->tcol << t,
      r1 = r0 + side < wator->s_rows ? r0 + side : wator->s_rows,
      c1 = c0 + side < wator->s_cols ? c0 + side : wator->s_cols;

    for (i32 r = r0; r < r1; r++) {
      const u8* row      = job->grid + (u64)r * job->s_row;
      const u64 row_bits = __wator_morton_spread((u32)(r - r0)) << 1;

      // c0 is a multiple of 4: each grid byte holds 4 cells of this tile.
      for (i32 c = c0; c < c1; c += 4) {
        const u8 byte = row[c >> 2];
        if (byte == 0)
          continue;

        for (i32 k = 0; k < 4 && c + k < c1; k++) {
          const u8 type = (byte >> (2 * k)) & 3;
          if (type == WATOR_EMPTY)
            continue;

          __wator_world_grid_set(tile->world[0].grid, (u32)(row_bits | __wator_morton_spread((u32)(c + k - c0))), type);
          s_placed++;
        }
      }
    }
  }

  __wator_count_tiles_range(wator, begin, end);
  job->s_placed[id] = s_placed;
}

/* ====================# FORMAT #==================== */

// Packs the bands b = id + 1, id + 1 + s_ids, ... at their rows' offsets.
void __wator_io_binary_format_task(void* ctx, const i32 id, const i32 s_ids) {
  const WatorIoJob* job = ctx;
  WatorIoOutput* out = job->out;
  const Wator* wator = job->wator;
  const WatorTiling* tiling = &wator->tiling;
  const i32
    t    = tiling->t,
    side = 1 << t;
  const u64 s_row = wator_bin_row_bytes(wator->s_cols);

  for (i32 b = id + 1; b < out->s_bands; b += s_ids) {
    WatorIoBand* band = &out->bands[b];
    i32 r0, r1;
    __wator_io_band_rows(wator, out->s_bands, b, &r0, &r1);

    for (i32 x = r0; x < r1; x++) {
      u8* row = band->first->data + (u64)(x - r0) * s_row;
      const u64 row_bits = __wator_morton_spread((u32)(x & (side - 1))) << 1;
      memset(row, 0, s_row);

      for (i32 tcol = 0; tcol < tiling->s_tile_cols; tcol++) {
        const WatorTile* tile = &tiling->tiles[tiling->slot_of[(i64)(x >> t) * tiling->s_tile_cols + tcol]];
        const i32
          c0 = tcol << t,
          c1 = c0 + side < wator->s_cols ? c0 + side : wator->s_cols;

        for (i32 y = c0; y < c1; y++) {
          const u8 type = __wator_io_cell(tile, row_bits, y - c0);
          if (type == WATOR_EMPTY)
            continue;

          row[y >> 2] |= (u8)(type << (2 * (y & 3)));
          band->s_objects++;
        }
      }
    }
  }
}
