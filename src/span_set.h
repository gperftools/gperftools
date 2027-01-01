/* -*- Mode: C++; c-basic-offset: 2; indent-tabs-mode: nil -*- */
#ifndef SPAN_SET_H_
#define SPAN_SET_H_

#include <config.h>

#include <stddef.h>
#include <stdint.h>

#include "common.h"
#include "internal_logging.h"
#include "mesa-rb-tree.h"
#include "span.h"

namespace tcmalloc {

// Set of spans ordered by length and then by address. We use it for
// best-fit search among large free spans.
//
// It is intrusive, so it never allocates memory. We also avoid
// std::set here, because debug versions of some STL implementations
// take locks when dealing with iterators. We cannot have that inside
// malloc.
//
// While span is in the set, its start and length must not change.
class SpanSet {
 public:
  constexpr SpanSet() : tree_{} {}

  bool empty() const { return rb_tree_is_empty(&tree_); }

  void Insert(Span* span) {
    // Note, sign of comparison is opposite to what one would expect:
    // rb_tree_insert wants negative value when b goes before a.
    auto cmp = [](const rb_node* a, const rb_node* b) -> int { return Less(ToSpan(b), ToSpan(a)) ? -1 : 1; };
    rb_tree_insert(&tree_, &span->tree_node, cmp);
  }

  // Also clears next, prev and objects of the span.
  void Remove(Span* span) {
    rb_tree_remove(&tree_, &span->tree_node);
    span->next = nullptr;
    span->prev = nullptr;
    span->objects = nullptr;
  }

  // Returns smallest span with at least n pages or nullptr. Among
  // spans of same length, returns one with the lowest address.
  Span* BestFit(Length n) const {
    Span* best = nullptr;
    for (rb_node* node = tree_.root; node != nullptr;) {
      Span* span = ToSpan(node);
      if (span->length < n) {
        node = node->right;
      } else {
        best = span;
        node = node->left;
      }
    }
    return best;
  }

  // First and Next iterate in order. Both return nullptr at the end.
  Span* First() {
    rb_node* node = rb_tree_first(&tree_);
    return node ? ToSpan(node) : nullptr;
  }
  static Span* Next(Span* span) {
    rb_node* node = rb_node_next(&span->tree_node);
    return node ? ToSpan(node) : nullptr;
  }

  // Checks tree invariants. Does nothing when NDEBUG is defined.
  void Validate() { rb_tree_validate(&tree_); }

 private:
  static Span* ToSpan(const rb_node* node) {
    return reinterpret_cast<Span*>(reinterpret_cast<uintptr_t>(node) - offsetof(Span, tree_node));
  }

  static bool Less(const Span* a, const Span* b) {
    if (a->length != b->length) return a->length < b->length;
    ASSERT(a->start != b->start);
    return a->start < b->start;
  }

  rb_tree tree_;
};

}  // namespace tcmalloc

#endif  // SPAN_SET_H_
