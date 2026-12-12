#include "quadtree_private.h"

#include <string.h>

/* ====================# QUADTREE #==================== */

// Smallest depth with 2^depth >= max(s_rows, s_cols).
static u32 __quadtree_depth(const u32 s_rows, const u32 s_cols) {
  const u32 dimension = s_rows >= s_cols ? s_rows : s_cols;

  u32 depth = 0;
  while (depth < 32 && (1ull << depth) < dimension)
    depth++;
  return depth;
}

u64 quadtree_s_nodes(const u32 s_rows, const u32 s_cols) {
  const u32 depth = __quadtree_depth(s_rows, s_cols);
  if (depth > QUADTREE_MAX_DEPTH)
    return 0;

  // 1 + 4 + ... + 4^depth = (4^(depth + 1) - 1) / 3; 4^k is 1 << 2k.
  const u64 s_nodes = ((1ull << (2 * (depth + 1))) - 1) / 3;
  return s_nodes > UINT32_MAX ? 0 : s_nodes;  // node indices are u32
}

QuadTree quadtree_init(u32* nodes, const u32 s_rows, const u32 s_cols) {
  const u64 s_nodes = quadtree_s_nodes(s_rows, s_cols);
  if (nodes == NULL || s_nodes == 0)
    return QUADTREE_NULL;

  return (QuadTree){
    .s_rows  = s_rows,
    .s_cols  = s_cols,
    .depth   = __quadtree_depth(s_rows, s_cols),
    .s_nodes = (u32)s_nodes,
    .nodes   = nodes,
  };
}

void quadtree_clear(QuadTree* tree) {
  memset(tree->nodes, 0, (u64)tree->s_nodes * sizeof(u32));
}

u32 quadtree_total(const QuadTree* tree) {
  return tree->nodes[0];
}

u32 quadtree_leaf_base(const QuadTree* tree) {
  return (u32)(((1ull << (2 * tree->depth)) - 1) / 3);
}

/* ====================# LEAF #==================== */

// Atomic unless built single-threaded (WATOR_SEQUENTIAL, ecosystem-seq).
static inline u32 __quadtree_fetch_add(u32* node, const u32 d) {
#ifdef WATOR_SEQUENTIAL
  const u32 old = *node;
  *node = old + d;
  return old;
#else
  return __atomic_fetch_add(node, d, __ATOMIC_RELAXED);
#endif
}

u32 quadtree_add(QuadTree* tree, const u32 row, const u32 col, const i32 delta) {
  u32 index = __quadtree_leaf_index(tree, row, col);
  const u32 d = (u32)delta;  // two's complement: a negative delta subtracts

  const u32 old = __quadtree_fetch_add(&tree->nodes[index], d);
  while (index > 0) {
    index = (index - 1) / 4;  // parent
    __quadtree_fetch_add(&tree->nodes[index], d);
  }

  return old;
}
