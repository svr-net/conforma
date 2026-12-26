// Conforma - OrderedMap: the hash map behind the language's Map<K, V>; NameTable: names and their labels; ShortList: a
// list in one pointer.
//
// A map keeps its entries in the order they were first inserted, so walking
// it (keys, values, printing, serialising) gives the same sequence on every
// run and in both back ends: the interpreter instantiates this template with
// RuntimeValue, compiled programs with their own key and value types.
//
// Layout: the entries (key, value) lie in one vector in the order of insertion, and a SlotTable finds the one of a
// key. Removing an entry marks it, in a list of marks made at the first removal; marked entries are dropped the next
// time the table is made again (when it is full, or when the removed ones outnumber the rest), which keeps insert,
// find and erase at O(1) amortised. A key that is removed and inserted again goes to the end.
//
// Growing one entry at a time doubles the entries (2^n places for n doublings) and the table
// with them, and each doubling copies what is there. Where the number of entries is known first
// (a map read from packed bytes carries its count), `reserve` makes the room once: the entries
// take exactly that many places, and the table the smallest power of two that keeps them at most half
// full, 2^ceil(log2(2 count)) = exp(ceil(log2(2 count)) ln 2) slots, so no insert after it moves
// an entry or makes the table again.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <new>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace conforma {

/// The numbers of entries kept elsewhere, found by the hash of what each is known by: open addressing, 4 bytes a slot, at
/// most three quarters full. In a table of 2^k slots a slot holds an entry's number + 1 in its low k bits (0: empty) and
/// bits of its hash in the others, so that an entry with another hash is passed by without a look at it.
class SlotTable {
 public:
  static constexpr std::size_t kNone = static_cast<std::size_t>(-1);

  /// The entry of this hash for which same(entry) is true, else kNone.
  template <class Same>
  std::size_t find(std::size_t hash, Same&& same) const {
    if (slots_.empty()) return kNone;
    const std::size_t mask = slots_.size() - 1;
    const std::uint32_t mark = mark_of(hash);
    for (std::size_t i = hash & mask;; i = (i + 1) & mask) {
      const std::uint32_t s = slots_[i];
      if (s == 0) return kNone;
      if ((s & ~static_cast<std::uint32_t>(mask)) != mark) continue;
      const std::size_t entry = (s & mask) - 1;
      if (same(entry)) return entry;
    }
  }
  /// Whether a table made for fewer entries has no room for `count`.
  bool full(std::size_t count) const noexcept { return count * 4 > slots_.size() * 3; }
  void place(std::size_t hash, std::size_t entry) {
    const std::size_t mask = slots_.size() - 1;
    std::size_t i = hash & mask;
    while (slots_[i] != 0) i = (i + 1) & mask;
    slots_[i] = mark_of(hash) | static_cast<std::uint32_t>(entry + 1);
  }
  /// An empty table with room for `count` entries, at most half full with them.
  void make(std::size_t count) {
    std::size_t size = 8;
    while (size < count * 2) size *= 2;
    if (size != slots_.size()) std::vector<std::uint32_t>().swap(slots_);  // the old one goes before the new one is made
    slots_.assign(size, 0);
  }
  void clear() { std::vector<std::uint32_t>().swap(slots_); }
  std::size_t bytes() const noexcept { return slots_.capacity() * sizeof(std::uint32_t); }

 private:
  /// The high bits of the hash spread over the bits of a slot that no entry's number takes. (An entry's number + 1 is at
  /// most three quarters of the slots, so it fits in the low ones.)
  std::uint32_t mark_of(std::size_t hash) const noexcept {
    return static_cast<std::uint32_t>((static_cast<std::uint64_t>(hash) * 0x9e3779b97f4a7c15ULL) >> 32) &
           ~static_cast<std::uint32_t>(slots_.size() - 1);
  }

  std::vector<std::uint32_t> slots_;
};

template <class K, class V, class Hash>
class OrderedMap {
 public:
  std::size_t size() const noexcept { return live_; }
  bool empty() const noexcept { return live_ == 0; }

  const V* find(const K& key) const {
    const std::size_t e = locate(key);
    return e == SlotTable::kNone ? nullptr : &entries_[e].value;
  }
  V* find(const K& key) {
    const std::size_t e = locate(key);
    return e == SlotTable::kNone ? nullptr : &entries_[e].value;
  }

  /// The value of `key`, inserted with a default value when the key is new.
  V& slot(const K& key) {
    const std::size_t e = locate(key);
    if (e != SlotTable::kNone) return entries_[e].value;
    if (table_.full(entries_.size() + 1)) rebuild(live_ + 1);
    entries_.push_back(Entry{key, V()});
    if (!gone_.empty()) gone_.push_back(false);
    ++live_;
    table_.place(Hash{}(key), entries_.size() - 1);
    return entries_.back().value;
  }

  /// Room for `count` entries in all, made at once: inserting up to `count` entries after it moves
  /// no entry and makes no table again. Asking for less than the map holds changes nothing.
  void reserve(std::size_t count) {
    if (count <= entries_.size()) return;
    entries_.reserve(count);
    if (table_.full(count)) rebuild(count);
  }

  bool erase(const K& key) {
    const std::size_t e = locate(key);
    if (e == SlotTable::kNone) return false;
    if (gone_.empty()) gone_.resize(entries_.size());
    gone_[e] = true;  // the key stays where it is: later entries of its probe chain are still found
    entries_[e].value = V();
    --live_;
    if (entries_.size() > 16 && live_ * 2 < entries_.size()) rebuild(live_);
    return true;
  }

  void clear() {
    entries_.clear();
    gone_.clear();
    table_.clear();
    live_ = 0;
  }

  /// Calls fn(key, value) for every entry in insertion order.
  template <class Fn>
  void each(Fn&& fn) const {
    for (std::size_t e = 0; e < entries_.size(); ++e) {
      if (!gone(e)) fn(entries_[e].key, entries_[e].value);
    }
  }

  /// The entries by position, for a walk that does not copy them: positions 0 to
  /// `positions()` - 1 in insertion order, those that are `gone` skipped.
  std::size_t positions() const noexcept { return entries_.size(); }
  bool gone(std::size_t at) const noexcept { return !gone_.empty() && gone_[at]; }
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
    for (std::size_t e = 0; e < a.entries_.size(); ++e) {
      if (a.gone(e)) continue;
      const V* other = b.find(a.entries_[e].key);
      if (other == nullptr || !(*other == a.entries_[e].value)) return false;
    }
    return true;
  }

 private:
  struct Entry {
    K key;
    V value;
  };

  std::size_t locate(const K& key) const {
    return table_.find(Hash{}(key), [&](std::size_t e) { return !gone(e) && entries_[e].key == key; });
  }

  /// Drops the removed entries and makes the table for `count` entries.
  void rebuild(std::size_t count) {
    if (live_ != entries_.size()) {
      std::size_t to = 0;
      for (std::size_t e = 0; e < entries_.size(); ++e) {
        if (gone(e)) continue;
        if (to != e) entries_[to] = std::move(entries_[e]);
        ++to;
      }
      entries_.resize(to);
    }
    gone_.clear();
    table_.make(count);
    for (std::size_t e = 0; e < entries_.size(); ++e) table_.place(Hash{}(entries_[e].key), e);
  }

  std::vector<Entry> entries_;
  std::vector<bool> gone_;  ///< the removed entries; empty while none is
  SlotTable table_;
  std::size_t live_ = 0;
};

/// Names, each with a label, added in the order of their labels: the label of a name, the name of a label. The names lie one
/// after another in one text, so a name takes its letters, 16 bytes and its slots. A removed name's letters go when half
/// of the names have gone.
class NameTable {
 public:
  using Label = std::uint64_t;
  static constexpr std::size_t kNone = SlotTable::kNone;

  std::size_t size() const noexcept { return live_; }
  bool empty() const noexcept { return live_ == 0; }

  /// A place of a name: it is that of the same name until the next add or remove.
  std::size_t find(std::string_view name) const {
    return table_.find(hash_of(name), [&](std::size_t e) { return !gone(e) && name_at(e) == name; });
  }
  std::size_t place_of(Label label) const {
    // While nothing has been removed and no label left out, the first guess is the place.
    if (names_.empty() || label < names_[0].label) return kNone;
    const std::size_t last = static_cast<std::size_t>(std::min<Label>(label - names_[0].label, names_.size() - 1));
    std::size_t at = last;
    if (names_[last].label != label) {
      const auto end = names_.begin() + static_cast<std::ptrdiff_t>(last);
      const auto found = std::lower_bound(names_.begin(), end, label, [](const Name& n, Label l) { return n.label < l; });
      if (found->label != label) return kNone;
      at = static_cast<std::size_t>(found - names_.begin());
    }
    return gone(at) ? kNone : at;
  }
  std::string_view name_at(std::size_t place) const {
    const std::size_t begin = place == 0 ? 0 : names_[place - 1].end();
    return std::string_view(text_).substr(begin, names_[place].end() - begin);
  }
  Label label_at(std::size_t place) const { return names_[place].label; }

  /// A name the table does not hold, with a label above all it has held. Gives its place.
  std::size_t add(std::string_view name, Label label) {
    if (table_.full(names_.size() + 1)) rebuild(live_ + 1);
    text_ += name;
    names_.push_back(Name{label, static_cast<std::uint64_t>(text_.size()) << 1});
    ++live_;
    table_.place(hash_of(name), names_.size() - 1);
    return names_.size() - 1;
  }
  void remove(std::size_t place) {
    names_[place].end_gone |= 1;
    --live_;
    if (names_.size() > 16 && live_ * 2 < names_.size()) rebuild(live_);
  }
  void clear() { *this = NameTable(); }

  /// Calls fn(name, label) for every name, in the order of the labels.
  template <class Fn>
  void each(Fn&& fn) const {
    for (std::size_t e = 0; e < names_.size(); ++e) {
      if (!gone(e)) fn(name_at(e), names_[e].label);
    }
  }
  /// The memory it takes.
  std::size_t bytes() const noexcept { return text_.capacity() + names_.capacity() * sizeof(Name) + table_.bytes(); }

 private:
  struct Name {
    Label label = 0;
    std::uint64_t end_gone = 0;  ///< where its letters end, and in the lowest bit whether it was removed
    std::size_t end() const noexcept { return static_cast<std::size_t>(end_gone >> 1); }
  };

  static std::size_t hash_of(std::string_view name) noexcept { return std::hash<std::string_view>{}(name); }
  bool gone(std::size_t at) const noexcept { return (names_[at].end_gone & 1) != 0; }

  /// Drops the removed names and makes the table for `count` names.
  void rebuild(std::size_t count) {
    if (live_ != names_.size()) {
      std::size_t to = 0;
      std::size_t begin = 0;  // where the letters of name e begin
      std::size_t end = 0;    // where those kept so far end
      for (std::size_t e = 0; e < names_.size(); ++e) {
        const std::size_t length = names_[e].end() - begin;
        if (!gone(e)) {
          std::copy_n(text_.begin() + static_cast<std::ptrdiff_t>(begin), length, text_.begin() + static_cast<std::ptrdiff_t>(end));
          end += length;
          names_[to++] = Name{names_[e].label, static_cast<std::uint64_t>(end) << 1};
        }
        begin += length;
      }
      names_.resize(to);
      text_.resize(end);
    }
    table_.make(count);
    for (std::size_t e = 0; e < names_.size(); ++e) table_.place(hash_of(name_at(e)), e);
  }

  std::string text_;
  std::vector<Name> names_;
  SlotTable table_;
  std::size_t live_ = 0;
};

/// A list in one pointer: how many items it has and has room for lie before them, and an empty list takes no memory
/// beside the pointer. For lists that are many and short, as an index keeps for each of its entries.
template <class T>
class ShortList {
  static_assert(std::is_trivially_copyable_v<T> && alignof(T) <= 8);

 public:
  using value_type = T;

  ShortList() = default;
  ShortList(const ShortList& other) { assign(other.begin(), other.end()); }
  ShortList(ShortList&& other) noexcept : head_(std::exchange(other.head_, nullptr)) {}
  ShortList& operator=(ShortList other) noexcept {
    std::swap(head_, other.head_);
    return *this;
  }
  ~ShortList() { std::free(head_); }

  std::size_t size() const noexcept { return head_ == nullptr ? 0 : head_->size; }
  bool empty() const noexcept { return size() == 0; }
  T* data() noexcept { return head_ == nullptr ? nullptr : reinterpret_cast<T*>(head_ + 1); }
  const T* data() const noexcept { return head_ == nullptr ? nullptr : reinterpret_cast<const T*>(head_ + 1); }
  T* begin() noexcept { return data(); }
  T* end() noexcept { return data() + size(); }
  const T* begin() const noexcept { return data(); }
  const T* end() const noexcept { return data() + size(); }
  T& operator[](std::size_t i) noexcept { return data()[i]; }
  const T& operator[](std::size_t i) const noexcept { return data()[i]; }

  void push_back(T item) { insert(end(), item); }
  void insert(T* at, T item) {
    const auto place = static_cast<std::size_t>(at - begin());
    resize(size() + 1);
    std::copy_backward(begin() + place, end() - 1, end());
    data()[place] = item;
  }
  /// Takes out the items from `first` to `last`.
  void erase(T* first, T* last) {
    std::copy(last, end(), first);
    if (head_ != nullptr) head_->size -= static_cast<std::uint32_t>(last - first);
  }
  void assign(const T* first, const T* last) {
    resize(static_cast<std::size_t>(last - first));
    std::copy(first, last, begin());
  }
  /// The first `count` items, and T{} for those it did not have.
  void resize(std::size_t count) {
    const std::size_t had = size();
    if (count > room()) grow(count);
    if (count > had) std::fill(data() + had, data() + count, T{});
    if (head_ != nullptr) head_->size = static_cast<std::uint32_t>(count);
  }
  void clear() noexcept { std::free(std::exchange(head_, nullptr)); }

  /// The memory it takes beside itself.
  std::size_t bytes() const noexcept { return head_ == nullptr ? 0 : sizeof(Head) + room() * sizeof(T); }

 private:
  struct Head {
    std::uint32_t size;
    std::uint32_t room;
  };

  std::size_t room() const noexcept { return head_ == nullptr ? 0 : head_->room; }
  /// Room for `count` items, half as much again as it had at least, in all that the allocator gives for so many: its
  /// blocks are of 24, 40, 56, ... bytes.
  void grow(std::size_t count) {
    const std::size_t items = std::max(count, room() + room() / 2);
    const std::size_t bytes = ((sizeof(Head) + items * sizeof(T) + 7) & ~std::size_t{15}) + 8;
    auto* made = static_cast<Head*>(std::realloc(head_, bytes));
    if (made == nullptr) throw std::bad_alloc();
    if (head_ == nullptr) made->size = 0;
    made->room = static_cast<std::uint32_t>((bytes - sizeof(Head)) / sizeof(T));
    head_ = made;
  }

  Head* head_ = nullptr;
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
