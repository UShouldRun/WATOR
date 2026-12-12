/**
 * @file quadtree_private.h
 * @brief QuadTree internals: private index helpers
 *
 * Includes the public API, then defines the index helpers. Only
 * translation units of the library and its tests include this header.
 */
#ifndef __QUADTREE_PRIVATE_H__
#define __QUADTREE_PRIVATE_H__

#include "quadtree.h"

/* ====================# INDEX #==================== */

// Spreads the low 16 bits of x to the even positions: each step moves the
// upper half of every group up by half the group width (8, 4, 2, 1).
static inline u32 __quadtree_spread(u32 x) {
  x &= 0xFFFF;
  x = (x | (x << 8)) & 0x00FF00FFu;
  x = (x | (x << 4)) & 0x0F0F0F0Fu;
  x = (x | (x << 2)) & 0x33333333u;
  x = (x | (x << 1)) & 0x55555555u;
  return x;
}

// Interleaves the bits of row (odd positions) and col (even positions):
// bit b of row goes to bit 2b + 1, bit b of col to bit 2b.
static inline u32 __quadtree_morton(const u32 row, const u32 col) {
  return (__quadtree_spread(row) << 1) | __quadtree_spread(col);
}

// Node index of leaf (row, col).
static inline u32 __quadtree_leaf_index(const QuadTree* tree, const u32 row, const u32 col) {
  return quadtree_leaf_base(tree) + __quadtree_morton(row, col);
}

#endif // !__QUADTREE_PRIVATE_H__
