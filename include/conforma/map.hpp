// Conforma - OrderedMap: the hash map behind the language's Map<K, V>.
//
// A map keeps its entries in the order they were first inserted, so walking
// it (keys, values, printing, serialising) gives the same sequence on every
// run and in both back ends: the interpreter instantiates this template with
// RuntimeValue, compiled programs with their own key and value types.
//
// Layout: the entries (key, value, removed flag) live in one vector in the
// order of insertion; `slots_` is an open-addressing table of entry numbers
// (0 = empty, otherwise entry + 1) that is never more than half full, removed
// entries included. Removing an entry marks it; marked entries are dropped the next
// time the table is rebuilt (when it would exceed half full, or when the
// removed ones outnumber the rest), which keeps insert, find and erase at
// O(1) amortised. A key that is removed and inserted again goes to the end.
//
// Growing one entry at a time doubles the entries (2^n places for n doublings) and the table
// with them, and each doubling copies what is there. Where the number of entries is known first
// (a map read from packed bytes carries its count), `reserve` makes the room once: the entries
// take exactly that many places, and the table the smallest power of two that keeps them a quarter
// full, 2^ceil(log2(4 count)) = exp(ceil(log2(4 count)) ln 2) slots, so no insert after it moves
// an entry or rebuilds the table.
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace conforma {

template <class K, class V, class Hash>
class OrderedMap {
 public:
  std::size_t size() const noexcept { return live_; }
  bool empty() const noexcept { return live_ == 0; }

  const V* find(const K& key) const {
    const std::size_t e = locate(key);
    return e == kNone ? nullptr : &entries_[e].value;
  }
  V* find(const K& key) {
    const std::size_t e = locate(key);
    return e == kNone ? nullptr : &entries_[e].value;
  }

  /// The value of `key`, inserted with a default value when the key is new.
  V& slot(const K& key) {
    const std::size_t e = locate(key);
    if (e != kNone) return entries_[e].value;
    if ((entries_.size() + 1) * 2 > slots_.size()) rebuild(live_ + 1);
    entries_.push_back(Entry{key, V(), false});
    ++live_;
    place(entries_.size() - 1);
    return entries_.back().value;
  }

  /// Room for `count` entries in all, made at once: inserting up to `count` entries after it moves
  /// no entry and rebuilds no table. Asking for less than the map holds changes nothing.
  void reserve(std::size_t count) {
    if (count <= entries_.size()) return;
    entries_.reserve(count);
    if (count * 2 > slots_.size()) rebuild(count);
  }

  bool erase(const K& key) {
    const std::size_t e = locate(key);
    if (e == kNone) return false;
    entries_[e].removed = true;  // the key stays where it is: later entries of its probe chain are still found
    entries_[e].value = V();
    --live_;
    if (entries_.size() > 16 && live_ * 2 < entries_.size()) rebuild(live_);
    return true;
  }

  void clear() {
    entries_.clear();
    slots_.clear();
    live_ = 0;
  }

  /// Calls fn(key, value) for every entry in insertion order.
  template <class Fn>
  void each(Fn&& fn) const {
    for (const Entry& entry : entries_) {
      if (!entry.removed) fn(entry.key, entry.value);
    }
  }

  /// The entries by position, for a walk that does not copy them: positions 0 to
  /// `positions()` - 1 in insertion order, those that are `gone` skipped.
  std::size_t positions() const noexcept { return entries_.size(); }
  bool gone(std::size_t at) const noexcept { return entries_[at].removed; }
  const K& key_at(std::size_t at) const noexcept { return entries_[at].key; }
  const V& value_at(std::size_t at) const noexcept { return entries_[at].value; }

  std::vector<K> keys() const {
    std::vector<K> out;
    out.reserve(live_);
    each([&out](const K& key, const V&) { out.push_back(key); });
    return out;
  }
  std::vector<V> values() const {
    std::vector<V> out;
    out.reserve(live_);
    each([&out](const K&, const V& value) { out.push_back(value); });
    return out;
  }

  /// The same keys with equal values, whatever the order of insertion.
  friend bool operator==(const OrderedMap& a, const OrderedMap& b) {
    if (a.live_ != b.live_) return false;
    for (const Entry& entry : a.entries_) {
      if (entry.removed) continue;
      const V* other = b.find(entry.key);
      if (other == nullptr || !(*other == entry.value)) return false;
    }
    return true;
  }

 private:
  static constexpr std::size_t kNone = static_cast<std::size_t>(-1);

  struct Entry {
    K key;
    V value;
    bool removed = false;
  };

  std::size_t locate(const K& key) const {
    if (slots_.empty()) return kNone;
    const std::size_t mask = slots_.size() - 1;
    for (std::size_t i = static_cast<std::size_t>(Hash{}(key)) & mask;; i = (i + 1) & mask) {
      const std::uint32_t s = slots_[i];
      if (s == 0) return kNone;
      const Entry& entry = entries_[s - 1];
      if (!entry.removed && entry.key == key) return s - 1;
    }
  }

  void place(std::size_t e) {
    const std::size_t mask = slots_.size() - 1;
    std::size_t i = static_cast<std::size_t>(Hash{}(entries_[e].key)) & mask;
    while (slots_[i] != 0) i = (i + 1) & mask;
    slots_[i] = static_cast<std::uint32_t>(e + 1);
  }

  /// Drops the removed entries and sizes the table for `count` entries at a quarter full.
  void rebuild(std::size_t count) {
    if (live_ != entries_.size()) {
      std::size_t to = 0;
      for (std::size_t e = 0; e < entries_.size(); ++e) {
        if (entries_[e].removed) continue;
        if (to != e) entries_[to] = std::move(entries_[e]);
        ++to;
      }
      entries_.resize(to);
    }
    std::size_t size = 8;
    while (size < count * 4) size *= 2;
    slots_.assign(size, 0);
    for (std::size_t e = 0; e < entries_.size(); ++e) place(e);
  }

  std::vector<Entry> entries_;
  std::vector<std::uint32_t> slots_;
  std::size_t live_ = 0;
};

/// Mixes the bits of an integer key (the finaliser of splitmix64).
constexpr std::uint64_t mix_key(std::uint64_t x) noexcept {
  x ^= x >> 30;
  x *= 0xbf58476d1ce4e5b9ULL;
  x ^= x >> 27;
  x *= 0x94d049bb133111ebULL;
  x ^= x >> 31;
  return x;
}

/// Joins the hash of one more part of a key to the hash of the parts before it.
constexpr std::size_t hash_join(std::size_t seed, std::size_t part) noexcept {
  return static_cast<std::size_t>(mix_key(static_cast<std::uint64_t>(seed) * 0x9e3779b97f4a7c15ULL + static_cast<std::uint64_t>(part)));
}

}  // namespace conforma
