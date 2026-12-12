/**
 * @file quadtree.h
 * @brief Quad tree of counts over a grid (Public API)
 *
 * A complete quad tree stored as a flat array of u32, one word per node.
 * Its leaves are entries of a grid, addressed by (row, col); the tree is
 * padded to a power-of-two square of leaves (2^depth x 2^depth), padded
 * leaves stay 0.
 *
 * * QuadTree:
 * - What: a count tree: every node holds the sum of the leaves below it,
 *   so a node with 0 has nothing below it and a descent skips it.
 * - When: bound to caller-owned nodes once per grid, then cleared or kept
 *   up to date with quadtree_add.
 * - Time Complexity: O(depth) per add; clear is O(s_nodes).
 * - Concurrency: quadtree_add is atomic (relaxed) and may run from several
 *   workers at once; reads of the nodes need a happens-before with the
 *   adds (the callers' sync).
 *
 * The struct is public so a caller can hold a QuadTree in place and walk
 * its nodes (layout below); its fields are read-only to the caller, and
 * all updates go through this API.
 */
#ifndef __QUADTREE_H__
#define __QUADTREE_H__

#include "utils.h"

typedef struct quadtree QuadTree;

// Deepest tree supported: 2^16 x 2^16 leaves (a 262144 x 262144 grid).
#define QUADTREE_MAX_DEPTH 16

/* ====================# DATA LAYOUT #==================== */

/*
  Flat complete quad tree, root first, level by level: level l holds 4^l
  nodes starting at index (4^l - 1) / 3. The children of node i are
  4i + 1 .. 4i + 4, in the order (top, left), (top, right), (bottom, left),
  (bottom, right); its parent is (i - 1) / 4. The leaves are level `depth`,
  in Z (Morton) order: leaf (row, col) is at
    leaf_base + morton(row, col),  leaf_base = (4^depth - 1) / 3
  s_nodes = (4^(depth + 1) - 1) / 3 words in all.
*/
struct quadtree {
  u32
    s_rows,   // leaves in use: rows of the grid
    s_cols,   // leaves in use: columns of the grid
    depth,    // leaf level; 2^depth >= max(s_rows, s_cols)
    s_nodes;  // node count, root included

  u32* nodes;  // count of the subtree (a leaf: its own count)
};

#define QUADTREE_NULL (QuadTree){ 0 }

/* ====================# QUADTREE #==================== */

/*
  Nodes (u32 words) of a tree whose leaves cover s_rows x s_cols:
  (4^(depth + 1) - 1) / 3. 0 when the grid needs more than
  QUADTREE_MAX_DEPTH levels or the count does not fit a u32.
*/
u64       quadtree_s_nodes  (const u32 s_rows, const u32 s_cols);

/*
  A tree over caller-owned nodes: `nodes` must hold
  quadtree_s_nodes(s_rows, s_cols) zeroed words and outlive the tree.
  Allocates nothing, so many trees can share one allocation.
  QUADTREE_NULL when nodes is NULL or the grid is too deep.
*/
QuadTree  quadtree_init     (u32* nodes, const u32 s_rows, const u32 s_cols);

// Zeroes every node (one memset).
void      quadtree_clear    (QuadTree* tree);

// Root word: the total count of the tree.
u32       quadtree_total    (const QuadTree* tree);

// Index of the first leaf, (4^depth - 1) / 3: leaf (row, col) is node
// leaf_base + morton(row, col).
u32       quadtree_leaf_base(const QuadTree* tree);

/*
  Adds delta to the leaf of (row, col) and to every ancestor, atomically.
  Returns the leaf's previous value.
*/
u32       quadtree_add      (QuadTree* tree, const u32 row, const u32 col, const i32 delta);

#endif // !__QUADTREE_H__
