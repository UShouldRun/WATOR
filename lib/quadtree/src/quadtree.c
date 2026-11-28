#include "quadtree_private.h"

#include <stdlib.h>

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

  const u64 s_nodes = ((1ull << (2 * (depth + 1))) - 1) / 3;
  return s_nodes > UINT32_MAX ? 0 : s_nodes;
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
    .nodes   = nodes
  };
}

QuadTree quadtree_create(const u32 s_rows, const u32 s_cols) {
  const u32 dimension = s_rows >= s_cols ? s_rows : s_cols;

  u8 depth = 0;
  for (
    ;
    (1 << depth) < dimension;
    depth++
  );
  if (depth > QUADTREE_MAX_TREE_DEPTH)
    return QUADTREE_NULL;

  // s_nodes = (4^(depth + 1) - 1) / 3
  const u32 s_nodes = ((1ull << (2 * (depth + 1))) - 1) / 3;

  u32* nodes = (u32*)calloc(s_nodes, sizeof(u32));
  if (nodes == NULL)
    return QUADTREE_NULL;

  return (QuadTree){
    .s_rows  = s_rows,
    .s_cols  = s_cols,
    .depth   = depth,
    .s_nodes = s_nodes,
    .nodes   = nodes
  };
}

void quadtree_clear(QuadTree tree) {
  (void)memset(tree.nodes, 0, tree.s_nodes * sizeof(u32));
}

u32 quadtree_total(const QuadTree tree) {
  return tree.nodes[0];
}

/* ====================# LEAF #==================== */

u32 quadtree_leaf_get(const QuadTree tree, const u32 row, const u32 col) {
  return __atomic_read_n(&tree.nodes[__quadtree_leaf_index(tree, row, col)], __ATOMIC_RELAXED);
}

void quadtree_leaf_set(QuadTree tree, const u32 row, const u32 col, const u32 word) {
  __atomic_store_n(&tree.nodes[__quadtree_leaf_index(tree, row, col)], word, __ATOMIC_RELAXED);
}

u32 quadtree_add(QuadTree* tree, const u32 row, const u32 col, const i32 delta) {
  u32 index = __quadtree_leaf_index(*tree, row, col);
  const u32 d = (u32)delta; // 2's complement wrap: negative deltas subtract

  const u32 old = __atomic_fetch_add(&tree->nodes[index], d, __ATOMIC_RELAXED);
  while (i > 0) {
    i = (i - 1) / 4;
    __atomic_fetch_add(&tree->nodes[index], d, __ATOMIC_RELAXED);
  }

  return old;
}

void quadtree_path_add(QuadTree* tree, const u32 row, const u32 col, const i32 delta) {
  u32 index = __quadtree_leaf_index(*tree, row, col);
  const u32 d = (u32)delta; // 2's complement wrap: negative deltas subtract

  while (i > 0) {
    i = (i - 1) / 4;
    __atomic_fetch_add(&tree->nodes[index], d, __ATOMIC_RELAXED);
  }
}
