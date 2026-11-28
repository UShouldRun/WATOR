/**
 * @file quadtree.h
 * @brief Quad tree over a grid (Public API)
 *
 * A complete quad tree stored as a flat array of u32, one word per node.
 * Its leaves are entries of a grid, addressed by
 * (row, col); the tree is padded to a power-of-two square of
 * leaves (2^depth x 2^depth), padded leaves stay 0.
 *
 * * QuadTree:
 * - What: an index of the non-empty entries of a grid: leaf words
 *   with the counts of every subtree above them.
 * - Words: an internal node holds a count, the sum of the counts below it;
 *   a node with 0 has nothing below it. A leaf
 *   holds a caller-defined word, used in one of two ways:
 *     count tree: the leaf is a count too. Update with quadtree_add.
 *     mask tree:  the leaf is any word and the counts above it are kept by the
 *                 caller. Update the leaf with quadtree_leaf_set and the 
 *                 counts with quadtree_path_add.
 * - When: created once per grid, cleared (count trees) or kept up to date
 *   (mask trees) between sub-steps, destroyed with the grid.
 * - Time Complexity: O(1) per leaf read or store, O(depth) per add;
 *   clear is O(s_nodes).
 * - Concurrency: all read or write functions are atomic (relaxed) and may 
 *   run from several workers at once. 
 *
 * The struct is public so a caller can hold a QuadTree in place instead of 
 * behind a pointer; its fields are read-only to the caller, and all updates 
 * go through this API.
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
  4i + 1 .. 4i + 4, its parent (i - 1) / 4. The leaves are level `depth`,
  2^depth x 2^depth of them, in Z (Morton) order: the four children of a
  node are four consecutive leaves, and leaf (row, col) is at
    leaf_base + morton(row, col),  leaf_base = (4^depth - 1) / 3
  s_nodes = (4^(depth + 1) - 1) / 3 words in all.
*/
struct quadtree {
  u32
    s_rows,         // leaves in use: rows of the grid
    s_cols,         // leaves in use: columns of the grid
    depth,         // leaf level; 2^depth >= max(s_rows, s_cols)
    s_nodes;       // node count, root included

  u32* nodes;      // leaf: caller word; internal: count of its subtree
};

#define QUADTREE_NULL (QuadTree){ 0 }

/* ====================# QUADTREE #==================== */

/*
  Creates a zeroed tree whose leaves cover s_rows x s_cols. 
  QUADTREE_NULL on allocation failure or when the grid needs more than
  QUADTREE_MAX_DEPTH levels.
*/
QuadTree  quadtree_create      (const u32 s_rows, const u32 s_cols);

/*
  Nodes (u32 words) of a tree whose leaves cover s_rows x s_cols:
  (4^(depth + 1) - 1) / 3. 0 when the grid needs more than
  QUADTREE_MAX_DEPTH levels or the count does not fit a u32.
*/
u64       quadtree_s_nodes     (const u32 s_rows, const u32 s_cols);

/*
  A tree over caller-owned nodes: `nodes` must hold
  quadtree_s_nodes(s_rows, s_cols) zeroed words and outlive the tree.
  Allocates nothing; the caller frees the buffer (never quadtree_destroy
  it). Lets many trees share one allocation. QUADTREE_NULL when nodes is
  NULL or the grid is too deep.
*/
QuadTree  quadtree_init        (u32* nodes, const u32 s_rows, const u32 s_cols);

// Zeroes every node (one memset): the reset of a count tree per sub-step.
void      quadtree_clear       (QuadTree* tree);

// Root word: the total count of the tree.
u32       quadtree_total       (const QuadTree tree);

/* ====================# LEAF #==================== */

// Atomically read the leaf word of (row, col).
u32       quadtree_leaf_get    (const QuadTree tree, const u32 row, const u32 col);
// Atomically stores the leaf word of (row, col); counts above it are untouched.
void      quadtree_leaf_set    (QuadTree tree, const u32 row, const u32 col, const u32 word);

/*
  Count tree: adds delta to the leaf of (row, col) and to every ancestor,
  atomically. Returns the leaf's previous value, so a caller can tell a
  0 -> 1 transition.
*/
u32       quadtree_add         (QuadTree* tree, const u32 row, const u32 col, const i32 delta);
// Mask tree: adds delta to every ancestor of (row, col), not the leaf; atomic.
void      quadtree_path_add    (QuadTree* tree, const u32 row, const u32 col, const i32 delta);

#endif // !__QUADTREE_H__
