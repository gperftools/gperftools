/* -*- Mode: C++; c-basic-offset: 2; indent-tabs-mode: nil -*-
 *
 * Red-black tree we vendor from Mesa, with all its global symbols
 * prefixed. So that we don't conflict with programs that happen to have
 * their own copy and link to us statically.
 */
#ifndef MESA_RB_TREE_H_
#define MESA_RB_TREE_H_

#define rb_node_next tcmalloc_rb_node_next
#define rb_node_prev tcmalloc_rb_node_prev
#define rb_tree_first tcmalloc_rb_tree_first
#define rb_tree_insert_at tcmalloc_rb_tree_insert_at
#define rb_tree_last tcmalloc_rb_tree_last
#define rb_tree_remove tcmalloc_rb_tree_remove
#define rb_tree_validate tcmalloc_rb_tree_validate

#include "../vendor/mesa-rb-tree/rb_tree.h"

#endif  // MESA_RB_TREE_H_
