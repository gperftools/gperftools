/* -*- Mode: C++; c-basic-offset: 2; indent-tabs-mode: nil -*- */
#include "config_for_unittests.h"

#include "span_set.h"

#include <stddef.h>

#include <random>
#include <set>
#include <tuple>
#include <vector>

#include "gtest/gtest.h"

using tcmalloc::Span;
using tcmalloc::SpanSet;

namespace {

// Compares SpanSet with std::set that does the same operations.
class Checker {
 public:
  void Insert(Span* span) {
    set_.Insert(span);
    model_.insert(Key(span));
  }

  void Remove(Span* span) {
    set_.Remove(span);
    model_.erase(Key(span));

    // PageHeap depends on this
    ASSERT_EQ(span->next, nullptr);
    ASSERT_EQ(span->prev, nullptr);
    ASSERT_EQ(span->objects, nullptr);
  }

  void CheckBestFit(Length n) {
    auto it = model_.lower_bound({n, 0, nullptr});
    ASSERT_EQ(set_.BestFit(n), it == model_.end() ? nullptr : std::get<2>(*it)) << "n = " << n;
  }

  void CheckContents() {
    set_.Validate();
    ASSERT_EQ(set_.empty(), model_.empty());
    Span* span = set_.First();
    for (const auto& key : model_) {
      ASSERT_EQ(span, std::get<2>(key));
      span = SpanSet::Next(span);
    }
    ASSERT_EQ(span, nullptr);
  }

 private:
  using KeyType = std::tuple<Length, PageID, Span*>;
  static KeyType Key(Span* span) { return {span->length, span->start, span}; }

  SpanSet set_;
  std::set<KeyType> model_;
};

}  // namespace

TEST(SpanSetTest, Empty) {
  SpanSet set;
  EXPECT_TRUE(set.empty());
  EXPECT_EQ(set.First(), nullptr);
  EXPECT_EQ(set.BestFit(0), nullptr);
}

TEST(SpanSetTest, PrefersLowestAddress) {
  Span spans[3];
  SpanSet set;
  const PageID starts[] = {200, 100, 300};
  for (int i = 0; i < 3; i++) {
    spans[i].start = starts[i];
    spans[i].length = 10;
    set.Insert(&spans[i]);
  }
  EXPECT_EQ(set.BestFit(10), &spans[1]);
  EXPECT_EQ(set.BestFit(5), &spans[1]);
  EXPECT_EQ(set.BestFit(11), nullptr);

  set.Remove(&spans[1]);
  EXPECT_EQ(set.BestFit(10), &spans[0]);
}

TEST(SpanSetTest, Sorted) {
  // Inserting and removing in order makes tree do the most of
  // rebalancing.
  for (bool backwards : {false, true}) {
    std::vector<Span> spans(1000);
    Checker checker;
    for (size_t i = 0; i < spans.size(); i++) {
      spans[i].start = i + 1;
      spans[i].length = backwards ? spans.size() - i : i + 1;
      checker.Insert(&spans[i]);
      ASSERT_NO_FATAL_FAILURE(checker.CheckContents());
    }
    for (Span& span : spans) {
      ASSERT_NO_FATAL_FAILURE(checker.Remove(&span));
      ASSERT_NO_FATAL_FAILURE(checker.CheckContents());
    }
  }
}

TEST(SpanSetTest, Random) {
  std::mt19937 rng(42);
  for (int round = 0; round < 200; round++) {
    // Vary size of the set and how often we have spans of same length.
    std::vector<Span> spans(size_t{1} << (rng() % 11));
    std::vector<bool> inserted(spans.size());
    const Length max_length = Length{1} << (rng() % 14);
    Checker checker;

    for (int i = 0; i < 3000; i++) {
      const size_t idx = rng() % spans.size();
      Span* span = &spans[idx];
      if (inserted[idx]) {
        ASSERT_NO_FATAL_FAILURE(checker.Remove(span));
      } else {
        span->start = idx + 1;
        span->length = 1 + rng() % max_length;
        checker.Insert(span);
      }
      inserted[idx] = !inserted[idx];

      ASSERT_NO_FATAL_FAILURE(checker.CheckBestFit(rng() % (max_length + 2)));
      if (i % 64 == 0 || spans.size() <= 16) {
        ASSERT_NO_FATAL_FAILURE(checker.CheckContents());
      }
    }
  }
}
