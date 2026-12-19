// Conforma - the parallel ordered map and set of the language (ParMap, ParSet, ParIndex):
// entries shared by several lock-free skip lists, one per order, with epoch-based
// reclamation. One header serves the interpreter and compiled programs.
//
// No lock anywhere: writers coordinate by compare-exchange and fetch-add, readers only
// load (and announce, in a word of their own thread, the epoch they read in).
//
// - An entry holds what identifies it (a map's key, a set's value) and what it holds (a map's
//   value). Each order of a store - the first by the key itself, the others by a key function
//   of the entry ("indexes") - is a skip list whose nodes point at entries.
// - The first order has one node per key, a slot, whose `entry` word names the entry that is
//   current for that key: nullptr when none is, kTomb once the slot is being taken out.
//   An entry is live while its slot names it. So a new entry is linked into every other order
//   first, and becomes live, in every order at once, by one compare-exchange on its slot; a
//   removal (or a put that replaces it) ends it in every order at once by one compare-exchange
//   on the same word. Walks skip entries that are not live.
// - The keys of an index are made unique by the serial number of the entry, so every list
//   holds each key once.
// - Nodes and entries are counted: a node is retired once it is unlinked (the thread that
//   marks it gives up one count, the thread that built its tower another, each entry that
//   names it as its slot one); an entry once it is no longer live and every node pointing at
//   it is retired. What is retired is freed two epochs later, when no reader can still hold it.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "conforma/common.hpp"
#include "conforma/value.hpp"

namespace conforma::par {

// =============================================================================
// Epoch-based reclamation
// =============================================================================
namespace epoch {

/// One thread's announcement: `(epoch << 1) | 1` while it reads, the epoch alone otherwise.
/// Records are never freed: a thread that ends gives its record back for another to take.
struct Record {
  std::atomic<std::uint64_t> state{0};
  std::atomic<bool> taken{false};
  std::atomic<Record*> next{nullptr};
};

/// Something unlinked, and the epoch in which it was: it is freed once the epoch is two behind.
struct Retired {
  void* p;
  void (*free)(void*);
  std::uint64_t epoch;
};

/// What a thread that ended still had to free; the next thread that collects takes it over.
struct Orphans {
  std::vector<Retired> items;
  Orphans* next = nullptr;
};

struct Domain {
  std::atomic<std::uint64_t> global{2};
  std::atomic<Record*> records{nullptr};
  std::atomic<Orphans*> orphans{nullptr};
};

/// Constant-initialised: there is nothing to make before the first thread reads.
inline Domain g_domain;

inline Record* claim_record() {
  Domain& d = g_domain;
  for (Record* r = d.records.load(std::memory_order_acquire); r != nullptr; r = r->next.load(std::memory_order_acquire)) {
    bool free = false;
    if (!r->taken.load(std::memory_order_relaxed) && r->taken.compare_exchange_strong(free, true, std::memory_order_acq_rel)) return r;
  }
  auto* r = new Record();
  r->taken.store(true, std::memory_order_relaxed);
  Record* head = d.records.load(std::memory_order_acquire);
  do {
    r->next.store(head, std::memory_order_relaxed);
  } while (!d.records.compare_exchange_weak(head, r, std::memory_order_acq_rel, std::memory_order_acquire));
  return r;
}

/// A thread's own part: its record, how deep its reads are nested, and what it retired.
struct Local {
  Record* record = nullptr;
  unsigned depth = 0;
  std::size_t since = 0;  ///< retired since the last collection
  std::vector<Retired> limbo;
  Local() = default;
  Local(const Local&) = delete;
  Local& operator=(const Local&) = delete;
  /// The thread ends: what it could not free yet goes to the orphans, its record back to the domain.
  ~Local() {
    if (!limbo.empty()) {
      auto* batch = new Orphans{std::move(limbo), nullptr};
      Orphans* head = g_domain.orphans.load(std::memory_order_acquire);
      do {
        batch->next = head;
      } while (!g_domain.orphans.compare_exchange_weak(head, batch, std::memory_order_acq_rel, std::memory_order_acquire));
    }
    if (record != nullptr) {
      record->state.store(0, std::memory_order_seq_cst);
      record->taken.store(false, std::memory_order_release);
    }
  }
};

inline thread_local Local t_local;

/// Moves the epoch on when every thread that reads has seen the current one.
inline void try_advance() {
  Domain& d = g_domain;
  std::uint64_t now = d.global.load(std::memory_order_seq_cst);
  for (Record* r = d.records.load(std::memory_order_acquire); r != nullptr; r = r->next.load(std::memory_order_acquire)) {
    const std::uint64_t s = r->state.load(std::memory_order_seq_cst);
    if ((s & 1) != 0 && (s >> 1) != now) return;
  }
  d.global.compare_exchange_strong(now, now + 1, std::memory_order_seq_cst);
}

/// Frees what was retired two epochs ago or earlier (taking over orphans first).
inline void collect(Local& local) {
  Domain& d = g_domain;
  if (d.orphans.load(std::memory_order_relaxed) != nullptr) {
    Orphans* batch = d.orphans.exchange(nullptr, std::memory_order_acq_rel);
    while (batch != nullptr) {
      local.limbo.insert(local.limbo.end(), batch->items.begin(), batch->items.end());
      Orphans* next = batch->next;
      delete batch;
      batch = next;
    }
  }
  try_advance();
  const std::uint64_t now = d.global.load(std::memory_order_seq_cst);
  const auto keep = std::partition(local.limbo.begin(), local.limbo.end(), [now](const Retired& r) { return r.epoch + 2 > now; });
  std::vector<Retired> ready(keep, local.limbo.end());
  local.limbo.erase(keep, local.limbo.end());
  local.since = 0;
  for (const Retired& r : ready) r.free(r.p);
}

/// `p` is unlinked: it is freed by `free` once no thread can still be reading it.
inline void retire(void* p, void (*free)(void*)) {
  Local& local = t_local;
  local.limbo.push_back(Retired{p, free, g_domain.global.load(std::memory_order_seq_cst)});
  if (++local.since >= 64 + local.limbo.size() / 2) collect(local);
}

/// For the length of a scope the thread reads: nothing it can reach is freed meanwhile.
/// Nested guards are one read.
class Guard {
 public:
  Guard() {
    Local& local = t_local;
    if (local.depth++ == 0) {
      if (local.record == nullptr) local.record = claim_record();
      const std::uint64_t now = g_domain.global.load(std::memory_order_seq_cst);
      local.record->state.store((now << 1) | 1, std::memory_order_seq_cst);
    }
  }
  ~Guard() {
    Local& local = t_local;
    if (--local.depth == 0) {
      local.record->state.store(local.record->state.load(std::memory_order_relaxed) & ~std::uint64_t{1}, std::memory_order_seq_cst);
    }
  }
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;
};

}  // namespace epoch

// =============================================================================
// Keys: bytes compared byte by byte (Lex), or coordinates compared in Z-order (Z)
// =============================================================================

enum class Order : std::uint8_t { Lex, Z };

inline constexpr std::uint64_t kSign = std::uint64_t{1} << 63;
/// At most this many orders on one store, and this many coordinates in a key of Z-order.
inline constexpr unsigned kMaxOrders = 8;
inline constexpr unsigned kMaxDims = 16;

/// Eight bytes, the highest first: their order is the order of the numbers.
inline void put_word(std::string& out, std::uint64_t x) {
  for (int shift = 56; shift >= 0; shift -= 8) out.push_back(static_cast<char>((x >> shift) & 0xff));
}
inline std::uint64_t read_word(const unsigned char* p) noexcept {
  std::uint64_t x = 0;
  for (int i = 0; i < 8; ++i) x = (x << 8) | p[i];
  return x;
}
/// An Int as a word in the order of the Ints.
inline std::uint64_t int_word(std::int64_t x) noexcept { return static_cast<std::uint64_t>(x) ^ kSign; }
/// A Float as a word in the order of the Floats: -0.0 is 0.0, and every NaN is one value,
/// after infinity.
inline std::uint64_t float_word(double x) noexcept {
  if (std::isnan(x)) return ~std::uint64_t{0};
  if (x == 0.0) x = 0.0;
  std::uint64_t bits = 0;
  std::memcpy(&bits, &x, sizeof bits);
  return (bits & kSign) != 0 ? ~bits : bits | kSign;
}
/// A text: each zero byte doubled as 00 FF, and 00 00 at the end, so a text that is the start
/// of another comes first, and what follows a text in a key never mixes with it.
inline void put_text(std::string& out, std::string_view s) {
  for (const char c : s) {
    out.push_back(c);
    if (c == '\0') out.push_back('\xff');
  }
  out.push_back('\0');
  out.push_back('\0');
}

/// Of two coordinates' differences, is the highest bit of `a` below that of `b`?
inline bool less_msb(std::uint64_t a, std::uint64_t b) noexcept { return a < b && a < (a ^ b); }
/// Two points in Z-order (Morton order) without making the interleaved key: the coordinate
/// whose bits differ highest decides; of two that differ at the same bit, the first.
inline int z_compare(const std::uint64_t* a, const std::uint64_t* b, unsigned d) noexcept {
  unsigned top = 0;
  std::uint64_t high = 0;
  for (unsigned i = 0; i < d; ++i) {
    const std::uint64_t x = a[i] ^ b[i];
    if (less_msb(high, x)) {
      top = i;
      high = x;
    }
  }
  if (high == 0) return 0;
  return a[top] < b[top] ? -1 : 1;
}
inline bool inside(const std::uint64_t* p, const std::uint64_t* lo, const std::uint64_t* hi, unsigned d) noexcept {
  for (unsigned i = 0; i < d; ++i) {
    if (p[i] < lo[i] || p[i] > hi[i]) return false;
  }
  return true;
}
/// BIGMIN: the first point after `z` in Z-order that lies in the box [lo, hi], for a `z`
/// outside the box between its corners; false when there is none. Bit by bit from the top,
/// the coordinates of the box's corners are narrowed as the interleaved key would be.
inline bool bigmin(const std::uint64_t* z, const std::uint64_t* lo, const std::uint64_t* hi, unsigned d, std::uint64_t* out) noexcept {
  std::uint64_t mn[kMaxDims];
  std::uint64_t mx[kMaxDims];
  std::copy(lo, lo + d, mn);
  std::copy(hi, hi + d, mx);
  bool found = false;
  for (int b = 63; b >= 0; --b) {
    const std::uint64_t bit = std::uint64_t{1} << b;
    const std::uint64_t below = bit - 1;
    for (unsigned i = 0; i < d; ++i) {
      const bool zb = (z[i] & bit) != 0;
      const bool nb = (mn[i] & bit) != 0;
      const bool xb = (mx[i] & bit) != 0;
      if (!zb && !nb && xb) {  // the upper half of the box comes after z: its first point is a candidate
        std::copy(mn, mn + d, out);
        out[i] = (mn[i] | bit) & ~below;
        found = true;
        mx[i] = (mx[i] & ~bit) | below;
      } else if (!zb && nb && xb) {  // the whole box from here on comes after z
        std::copy(mn, mn + d, out);
        return true;
      } else if (zb && !nb && !xb) {  // z is past the box from here on
        return found;
      } else if (zb && !nb && xb) {  // z is in the upper half
        mn[i] = (mn[i] | bit) & ~below;
      }
    }
  }
  return found;
}

// =============================================================================
// Nodes of the skip lists
// =============================================================================

inline constexpr unsigned kMaxHeight = 24;

/// A node: the entry it points at, its counts, its key, then `height` next pointers and the
/// key's bytes in the same block. The lowest bit of a next pointer marks the node removed at
/// that level.
struct alignas(8) Node {
  std::atomic<void*> entry{nullptr};
  std::uint64_t head = 0;  ///< Lex: the first eight bytes of the key, the highest first (zeros after its end)
  std::atomic<std::uint32_t> refs{0};
  std::uint32_t klen = 0;
  std::uint8_t height = 0;
  bool secondary = false;  ///< a node of an index: `entry` never changes

  std::atomic<std::uintptr_t>* next() noexcept { return reinterpret_cast<std::atomic<std::uintptr_t>*>(this + 1); }
  const unsigned char* key() noexcept { return reinterpret_cast<const unsigned char*>(next() + height); }
};

inline void* tomb() noexcept { return reinterpret_cast<void*>(std::uintptr_t{1}); }
inline bool marked(std::uintptr_t w) noexcept { return (w & 1) != 0; }
inline Node* ptr(std::uintptr_t w) noexcept { return reinterpret_cast<Node*>(w & ~std::uintptr_t{1}); }
inline std::uintptr_t word(Node* n) noexcept { return reinterpret_cast<std::uintptr_t>(n); }

inline std::uint64_t head_of(const unsigned char* bytes, std::size_t len) noexcept {
  std::uint64_t h = 0;
  for (std::size_t i = 0; i < 8; ++i) h = (h << 8) | (i < len ? bytes[i] : 0);
  return h;
}

inline Node* make_node(unsigned height, bool secondary, std::string_view key, void* entry) {
  const std::size_t bytes = sizeof(Node) + height * sizeof(std::atomic<std::uintptr_t>) + key.size();
  void* raw = ::operator new(bytes);
  Node* n = new (raw) Node;
  n->entry.store(entry, std::memory_order_relaxed);
  n->height = static_cast<std::uint8_t>(height);
  n->secondary = secondary;
  n->klen = static_cast<std::uint32_t>(key.size());
  for (unsigned i = 0; i < height; ++i) new (&n->next()[i]) std::atomic<std::uintptr_t>(0);
  if (!key.empty()) std::memcpy(const_cast<unsigned char*>(n->key()), key.data(), key.size());
  n->head = head_of(reinterpret_cast<const unsigned char*>(key.data()), key.size());
  return n;
}
inline void free_node(void* p) noexcept {
  static_cast<Node*>(p)->~Node();
  ::operator delete(p);
}

/// A key looked for.
struct Probe {
  const unsigned char* bytes = nullptr;
  std::uint32_t len = 0;
  std::uint64_t head = 0;
};
inline Probe probe_of(std::string_view key) noexcept {
  const auto* b = reinterpret_cast<const unsigned char*>(key.data());
  return Probe{b, static_cast<std::uint32_t>(key.size()), head_of(b, key.size())};
}
inline Probe probe_of(Node* n) noexcept { return Probe{n->key(), n->klen, n->head}; }

/// A height of 1 + k with chance 3/4^k: about 1.33 pointers a node.
inline unsigned random_height() noexcept {
  thread_local std::uint64_t state = 0;
  if (state == 0) state = (reinterpret_cast<std::uintptr_t>(&state) | 1) * 0x9E3779B97F4A7C15ull;
  state ^= state << 13;
  state ^= state >> 7;
  state ^= state << 17;
  std::uint64_t r = state;
  unsigned h = 1;
  while (h < kMaxHeight && (r & 3) == 0) {
    ++h;
    r >>= 2;
  }
  return h;
}

// =============================================================================
// The store
// =============================================================================

/// What a store is to the language: the entries of a map (a key and a value) or of a set.
enum class Kind : std::uint8_t { Map, Set };

template <class Id, class Val, class Env>
class Store final : public MessagePayload {
 public:
  struct Entry {
    std::atomic<Node*> primary{nullptr};  ///< its slot in the first order
    std::atomic<std::uint32_t> refs{1};   ///< its claim (while it may be or become live) and one per node of an index
    std::uint32_t nsec = 0;
    std::unique_ptr<Node*[]> sec;          ///< its node in each index
    Id id;
    Val val;
  };
  /// The key of an entry in one order, written as bytes (Lex) or coordinates (Z).
  using KeyFn = std::function<void(Env&, const Id&, const Val&, std::string&)>;
  /// How `print` shows an entry.
  using Show = std::string (*)(const Id&, const Val&);

  Store(Kind kind, KeyFn primary, Show show) : kind_(kind), show_(show) {
    make_list(lists_[0], Order::Lex, 0, false, std::move(primary));
    layout_.store(1, std::memory_order_relaxed);
  }
  Store(const Store&) = delete;
  Store& operator=(const Store&) = delete;

  /// No thread holds the store any more: what is still linked is freed here; what was
  /// retired before, the epochs free.
  ~Store() override {
    const unsigned n = layout_.load(std::memory_order_acquire) & 0xff;
    std::vector<Entry*> live;
    for (unsigned i = 0; i < n; ++i) {
      Node* at = ptr(lists_[i].head->next()[0].load(std::memory_order_acquire));
      while (at != nullptr) {
        Node* next = ptr(at->next()[0].load(std::memory_order_acquire));
        if (i == 0) {
          void* e = at->entry.load(std::memory_order_acquire);
          if (e != nullptr && e != tomb()) live.push_back(static_cast<Entry*>(e));
        }
        free_node(at);
        at = next;
      }
      free_node(lists_[i].head);
    }
    for (Entry* e : live) delete e;
  }

  Kind kind() const noexcept { return kind_; }
  unsigned orders() const noexcept { return layout_.load(std::memory_order_acquire) & 0xff; }
  Order order(unsigned index) const noexcept { return lists_[index].order; }
  unsigned dims(unsigned index) const noexcept { return lists_[index].dims; }
  /// The number of live entries (exact when no thread is changing the store).
  std::int64_t size() const noexcept { return count_.load(std::memory_order_acquire); }

  /// A new order of the entries by `key` (an index), made before the first entry goes in;
  /// gives its number. std::runtime_error after the first entry, or past kMaxOrders.
  unsigned add_order(Order order, unsigned dims, KeyFn key) const {
    std::uint32_t w = layout_.load(std::memory_order_acquire);
    for (;;) {
      if ((w & kSealed) != 0) {
        throw std::runtime_error("an index is made before the first value goes in: make it right after the map or set");
      }
      if ((w & kBuilding) != 0) {
        spin_pause();
        w = layout_.load(std::memory_order_acquire);
        continue;
      }
      if ((w & 0xff) >= kMaxOrders) throw std::runtime_error("a map or a set has at most 7 indexes");
      if (layout_.compare_exchange_weak(w, w | kBuilding, std::memory_order_acq_rel, std::memory_order_acquire)) break;
    }
    const unsigned n = w & 0xff;
    make_list(lists_[n], order, dims, true, std::move(key));
    layout_.store(n + 1, std::memory_order_release);
    return n;
  }

  /// Puts an entry in. With `replace`, a live entry of the same key is replaced and its value
  /// given back; without, nothing changes when one is live (`done` false). Of two threads
  /// that put one key at once, the puts take effect one after the other, in the order of
  /// their compare-exchange on the key's slot.
  std::optional<Val> put(Env& env, const Id& id, const Val& val, bool replace, bool& done) const {
    const unsigned n = seal();
    // Every key first: a key function may fail, and nothing is linked before all are known.
    std::array<std::string, kMaxOrders> keys;
    for (unsigned i = 0; i < n; ++i) lists_[i].key(env, id, val, keys[i]);
    epoch::Guard guard;
    done = false;
    if (!replace && live_slot_entry(keys[0]) != nullptr) return std::nullopt;
    auto* e = new Entry();
    e->id = id;
    e->val = val;
    e->nsec = n - 1;
    e->refs.store(n, std::memory_order_relaxed);
    if (n > 1) e->sec.reset(new Node*[n - 1]);
    const std::uint64_t serial = serial_.fetch_add(1, std::memory_order_relaxed);
    for (unsigned i = 1; i < n; ++i) {
      put_word(keys[i], serial);
      Node* node = make_node(random_height(), true, keys[i], e);
      node->refs.store(2, std::memory_order_relaxed);  // the tower, and the removal
      e->sec[i - 1] = node;
      link(lists_[i], node);
    }
    for (;;) {
      Node* slot = slot_for(keys[0]);  // held for e
      if (Node* old = e->primary.exchange(slot, std::memory_order_acq_rel); old != nullptr) drop_node(old);
      void* cur = slot->entry.load(std::memory_order_acquire);
      while (cur != tomb()) {
        if (cur != nullptr && !replace) {
          end_entry(e);
          return std::nullopt;
        }
        if (slot->entry.compare_exchange_strong(cur, e, std::memory_order_acq_rel, std::memory_order_acquire)) {
          done = true;
          if (cur == nullptr) {
            count_.fetch_add(1, std::memory_order_acq_rel);
            return std::nullopt;
          }
          auto* before = static_cast<Entry*>(cur);
          std::optional<Val> was(before->val);
          end_entry(before);
          return was;
        }
      }
      mark_node(lists_[0], slot);  // the slot is on its way out: help, and find or make another
    }
  }

  /// Takes out the live entry of `key` (a key of the first order); gives what it held.
  std::optional<std::pair<Id, Val>> remove(std::string_view key) const {
    epoch::Guard guard;
    Node* slot = exact(lists_[0], probe_of(key));
    if (slot == nullptr) return std::nullopt;
    return claim(slot, nullptr);
  }

  /// Takes out the first (or the last) live entry of an order, by one compare-exchange.
  std::optional<std::pair<Id, Val>> pop(unsigned index, bool back) const {
    epoch::Guard guard;
    const List& l = lists_[index];
    for (;;) {
      Node* n = back ? last_live(l, nullptr) : first_live(l, nullptr);
      if (n == nullptr) return std::nullopt;
      Entry* e = live_entry(l, n);
      if (e == nullptr) continue;
      Node* slot = e->primary.load(std::memory_order_acquire);
      if (auto got = claim(slot, e)) return got;
    }
  }

  /// Calls `visit(entry)` with each live entry of an order whose key lies between `lo` and
  /// `hi` (either may be left out), from the lowest key up or from the highest down, until
  /// `visit` gives false. A key of an index is matched by every entry it holds.
  template <class F>
  void walk(unsigned index, const std::string* lo, const std::string* hi, bool back, F&& visit) const {
    const List& l = lists_[index];
    std::string lo_key;
    std::string hi_key;
    Probe plo;
    Probe phi;
    if (lo != nullptr) {
      lo_key = *lo;
      if (l.secondary) lo_key.append(8, '\0');
      plo = probe_of(lo_key);
    }
    if (hi != nullptr) {
      hi_key = *hi;
      if (l.secondary) hi_key.append(8, '\xff');
      phi = probe_of(hi_key);
    }
    epoch::Guard guard;
    if (!back) {
      for (Node* n = first_from(l, lo != nullptr ? &plo : nullptr); n != nullptr; n = after(n)) {
        if (hi != nullptr && compare(l, n, phi) > 0) break;
        if (Entry* e = live_entry(l, n)) {
          if (!visit(static_cast<const Entry&>(*e))) break;
        }
      }
    } else {
      for (Node* n = last_upto(l, hi != nullptr ? &phi : nullptr, true); n != nullptr; n = before(l, n)) {
        if (lo != nullptr && compare(l, n, plo) < 0) break;
        if (Entry* e = live_entry(l, n)) {
          if (!visit(static_cast<const Entry&>(*e))) break;
        }
      }
    }
  }

  /// Calls `visit(entry)` with each live entry whose key - a point of `lo.size()`
  /// coordinates - lies in the box [lo, hi] on every coordinate, until it gives false. An
  /// order in Z-order jumps over what lies outside the box (BIGMIN); an order of bytes walks
  /// the keys from `lo` to `hi` and looks at each.
  template <class F>
  void within(unsigned index, const std::vector<std::uint64_t>& lo, const std::vector<std::uint64_t>& hi, F&& visit) const {
    const List& l = lists_[index];
    const unsigned d = static_cast<unsigned>(std::min<std::size_t>(lo.size(), kMaxDims));
    if (d == 0 || hi.size() != lo.size()) return;
    for (unsigned i = 0; i < d; ++i) {
      if (lo[i] > hi[i]) return;
    }
    epoch::Guard guard;
    std::uint64_t at[kMaxDims];
    if (l.order == Order::Z) {
      std::string start = raw_words(lo.data(), d);
      if (l.secondary) start.append(8, '\0');
      Probe p = probe_of(start);
      Node* n = first_from(l, &p);
      while (n != nullptr) {
        std::memcpy(at, n->key(), 8 * d);
        if (z_compare(at, hi.data(), d) > 0) break;
        if (inside(at, lo.data(), hi.data(), d)) {
          if (Entry* e = live_entry(l, n)) {
            if (!visit(static_cast<const Entry&>(*e))) break;
          }
          n = after(n);
          continue;
        }
        std::uint64_t jump[kMaxDims];
        if (!bigmin(at, lo.data(), hi.data(), d, jump)) break;
        start = raw_words(jump, d);
        if (l.secondary) start.append(8, '\0');
        p = probe_of(start);
        n = first_from(l, &p);
      }
      return;
    }
    std::string from;
    std::string to;
    for (unsigned i = 0; i < d; ++i) {
      put_word(from, lo[i]);
      put_word(to, hi[i]);
    }
    if (l.secondary) {
      from.append(8, '\0');
      to.append(8, '\xff');
    }
    const Probe pf = probe_of(from);
    const Probe pt = probe_of(to);
    for (Node* n = first_from(l, &pf); n != nullptr; n = after(n)) {
      if (compare(l, n, pt) > 0) break;
      if (n->klen < 8 * d) continue;
      for (unsigned i = 0; i < d; ++i) at[i] = read_word(n->key() + 8 * i);
      if (!inside(at, lo.data(), hi.data(), d)) continue;
      if (Entry* e = live_entry(l, n)) {
        if (!visit(static_cast<const Entry&>(*e))) break;
      }
    }
  }

  std::string describe() const override {
    std::string out = kind_ == Kind::Map ? "ParMap{" : "ParSet{";
    bool first = true;
    walk(0, nullptr, nullptr, false, [&](const Entry& e) {
      out += (first ? "" : ", ") + show_(e.id, e.val);
      first = false;
      return true;
    });
    return out + "}";
  }
  /// The entries in the order of one index, as `print` shows an index.
  std::string describe_order(unsigned index) const {
    std::string out = "ParIndex{";
    bool first = true;
    walk(index, nullptr, nullptr, false, [&](const Entry& e) {
      out += (first ? "" : ", ") + show_(e.id, e.val);
      first = false;
      return true;
    });
    return out + "}";
  }

 private:
  static constexpr std::uint32_t kSealed = 1u << 8;
  static constexpr std::uint32_t kBuilding = 1u << 9;

  struct List {
    Order order = Order::Lex;
    unsigned dims = 0;
    bool secondary = false;
    Node* head = nullptr;
    KeyFn key;
    mutable std::atomic<unsigned> top{0};  ///< the highest level any node reaches
  };

  static void make_list(List& l, Order order, unsigned dims, bool secondary, KeyFn key) {
    l.order = order;
    l.dims = dims;
    l.secondary = secondary;
    l.head = make_node(kMaxHeight, secondary, std::string_view(), nullptr);
    l.key = std::move(key);
  }

  static std::string raw_words(const std::uint64_t* w, unsigned d) {
    std::string out(8 * d, '\0');
    std::memcpy(out.data(), w, 8 * d);
    return out;
  }

  /// The order of a node's key against a probe.
  static int compare(const List& l, Node* n, const Probe& p) noexcept {
    if (l.order == Order::Z) {
      std::uint64_t a[kMaxDims + 1];
      std::uint64_t b[kMaxDims + 1];
      const unsigned na = std::min<unsigned>(n->klen / 8, kMaxDims + 1);
      const unsigned nb = std::min<unsigned>(p.len / 8, kMaxDims + 1);
      std::memcpy(a, n->key(), 8 * na);
      std::memcpy(b, p.bytes, 8 * nb);
      // The coordinates, then (in an index) the serial number: as many as the keys say when
      // the order was not told.
      const unsigned common = std::min(na, nb);
      const unsigned d = l.dims != 0 ? std::min(l.dims, common) : common - (l.secondary && common > 0 ? 1 : 0);
      if (const int c = z_compare(a, b, d); c != 0) return c;
      for (unsigned i = d; i < std::min(na, nb); ++i) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
      }
      return na < nb ? -1 : na > nb ? 1 : 0;
    }
    if (n->head != p.head) return n->head < p.head ? -1 : 1;
    const std::uint32_t common = std::min(n->klen, p.len);
    if (common > 8) {
      if (const int c = std::memcmp(n->key() + 8, p.bytes + 8, common - 8); c != 0) return c < 0 ? -1 : 1;
    }
    return n->klen < p.len ? -1 : n->klen > p.len ? 1 : 0;
  }

  // --- counts -------------------------------------------------------------------------------

  static void free_entry(void* p) noexcept { delete static_cast<Entry*>(p); }

  /// One count of a node less; at none it is retired (and the entry of an index node loses one).
  static void drop_node(Node* n) {
    if (n->refs.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
    auto* e = n->secondary ? static_cast<Entry*>(n->entry.load(std::memory_order_acquire)) : nullptr;
    epoch::retire(n, &free_node);
    if (e != nullptr) drop_entry(e);
  }
  static void drop_entry(Entry* e) {
    if (e->refs.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
    Node* slot = e->primary.load(std::memory_order_acquire);
    epoch::retire(e, &free_entry);
    if (slot != nullptr) drop_node(slot);
  }
  /// One count more of a node that has not reached none (false when it has: it is going).
  static bool hold(Node* n) noexcept {
    std::uint32_t r = n->refs.load(std::memory_order_acquire);
    while (r != 0) {
      if (n->refs.compare_exchange_weak(r, r + 1, std::memory_order_acq_rel, std::memory_order_acquire)) return true;
    }
    return false;
  }

  // --- the lists ----------------------------------------------------------------------------

  void raise_top(const List& l, unsigned level) const noexcept {
    unsigned t = l.top.load(std::memory_order_acquire);
    while (t < level && !l.top.compare_exchange_weak(t, level, std::memory_order_acq_rel, std::memory_order_acquire)) {
    }
  }

  /// For a writer: the nodes before and from `p` at each level, unlinking on the way the nodes
  /// marked removed. True when the node at level 0 holds `p`.
  bool find(const List& l, const Probe& p, Node** preds, Node** succs, unsigned height) const {
  retry:
    const unsigned start = std::max<unsigned>(l.top.load(std::memory_order_acquire), height - 1);
    Node* pred = l.head;
    for (int level = static_cast<int>(start); level >= 0; --level) {
      Node* curr = ptr(pred->next()[level].load(std::memory_order_acquire));
      while (curr != nullptr) {
        std::uintptr_t succ = curr->next()[level].load(std::memory_order_acquire);
        while (marked(succ)) {
          std::uintptr_t expect = word(curr);
          if (!pred->next()[level].compare_exchange_strong(expect, succ & ~std::uintptr_t{1}, std::memory_order_acq_rel,
                                                           std::memory_order_acquire)) {
            goto retry;
          }
          curr = ptr(succ);
          if (curr == nullptr) break;
          succ = curr->next()[level].load(std::memory_order_acquire);
        }
        if (curr == nullptr) break;
        if (compare(l, curr, p) < 0) {
          pred = curr;
          curr = ptr(succ);
        } else {
          break;
        }
      }
      preds[level] = pred;
      succs[level] = curr;
    }
    return succs[0] != nullptr && compare(l, succs[0], p) == 0;
  }

  /// For a reader: the last node at level 0 below `p` (or not above it, `inclusive`), the
  /// head when there is none; null `p` is past every key. Removed nodes are walked over, never
  /// stopped at, and nothing is written.
  Node* below(const List& l, const Probe* p, bool inclusive) const noexcept {
    Node* pred = l.head;
    for (int level = static_cast<int>(l.top.load(std::memory_order_acquire)); level >= 0; --level) {
      Node* curr = ptr(pred->next()[level].load(std::memory_order_acquire));
      while (curr != nullptr) {
        const std::uintptr_t succ = curr->next()[level].load(std::memory_order_acquire);
        if (marked(succ)) {
          curr = ptr(succ);
          continue;
        }
        const int c = p != nullptr ? compare(l, curr, *p) : -1;
        if (c < 0 || (inclusive && c == 0)) {
          pred = curr;
          curr = ptr(succ);
        } else {
          break;
        }
      }
    }
    return pred;
  }
  static bool removed(Node* n) noexcept { return marked(n->next()[0].load(std::memory_order_acquire)); }
  /// The first node not removed after `n`.
  static Node* after(Node* n) noexcept {
    Node* at = ptr(n->next()[0].load(std::memory_order_acquire));
    while (at != nullptr && removed(at)) at = ptr(at->next()[0].load(std::memory_order_acquire));
    return at;
  }
  /// The first node not removed whose key is not below `p` (null `p`: the first). A node
  /// linked after the search passed its place may come first: it is stepped over.
  Node* first_from(const List& l, const Probe* p) const noexcept {
    if (p == nullptr) return after(l.head);
    Node* n = after(below(l, p, false));
    while (n != nullptr && compare(l, n, *p) < 0) n = after(n);
    return n;
  }
  /// The last node not removed whose key is not above `p` (below it, without `inclusive`).
  Node* last_upto(const List& l, const Probe* p, bool inclusive) const noexcept {
    Node* n = below(l, p, inclusive);
    return n == l.head ? nullptr : n;
  }
  /// The node before `n`: a fresh search for the largest key below its own.
  Node* before(const List& l, Node* n) const noexcept {
    const Probe p = probe_of(n);
    return last_upto(l, &p, false);
  }
  /// The node of the first order holding `p`, not removed; null when there is none.
  Node* exact(const List& l, const Probe& p) const noexcept {
    Node* n = first_from(l, &p);
    return n != nullptr && compare(l, n, p) == 0 ? n : nullptr;
  }

  /// The entry a node stands for, when it is live: in the first order the entry its slot
  /// names, in an index its own entry while that entry's slot names it.
  static Entry* live_entry(const List& l, Node* n) noexcept {
    void* e = n->entry.load(std::memory_order_acquire);
    if (e == nullptr || e == tomb()) return nullptr;
    auto* entry = static_cast<Entry*>(e);
    if (!l.secondary) return entry;
    Node* slot = entry->primary.load(std::memory_order_acquire);
    return slot != nullptr && slot->entry.load(std::memory_order_acquire) == e ? entry : nullptr;
  }
  Node* first_live(const List& l, const Probe* p) const noexcept {
    Node* n = first_from(l, p);
    while (n != nullptr && live_entry(l, n) == nullptr) n = after(n);
    return n;
  }
  Node* last_live(const List& l, const Probe* p) const noexcept {
    Node* n = last_upto(l, p, true);
    while (n != nullptr && live_entry(l, n) == nullptr) n = before(l, n);
    return n;
  }
  Entry* live_slot_entry(std::string_view key) const noexcept {
    Node* slot = exact(lists_[0], probe_of(key));
    return slot != nullptr ? live_entry(lists_[0], slot) : nullptr;
  }

  /// Builds the levels above the lowest of a node just linked there, then gives up the
  /// tower's count. A node marked meanwhile stops its tower; a level linked after the mark is
  /// unlinked again by one more search.
  void build_tower(const List& l, Node* node, Node** preds, Node** succs) const {
    raise_top(l, node->height - 1u);
    const Probe p = probe_of(node);
    for (unsigned level = 1; level < node->height; ++level) {
      for (;;) {
        std::uintptr_t mine = node->next()[level].load(std::memory_order_acquire);
        if (marked(mine)) goto done;
        if (mine != word(succs[level]) &&
            !node->next()[level].compare_exchange_strong(mine, word(succs[level]), std::memory_order_acq_rel, std::memory_order_acquire)) {
          continue;
        }
        std::uintptr_t expect = word(succs[level]);
        if (preds[level]->next()[level].compare_exchange_strong(expect, word(node), std::memory_order_acq_rel, std::memory_order_acquire)) break;
        if (!find(l, p, preds, succs, node->height) || succs[0] != node) goto done;
      }
    }
  done:
    if (removed(node)) {
      Node* pr[kMaxHeight];
      Node* su[kMaxHeight];
      (void)find(l, p, pr, su, 1);
    }
    drop_node(node);
  }

  /// Links a node of an index (its key is unique: it ends in the entry's serial number).
  void link(const List& l, Node* node) const {
    Node* preds[kMaxHeight];
    Node* succs[kMaxHeight];
    const Probe p = probe_of(node);
    for (;;) {
      (void)find(l, p, preds, succs, node->height);
      node->next()[0].store(word(succs[0]), std::memory_order_relaxed);
      std::uintptr_t expect = word(succs[0]);
      if (preds[0]->next()[0].compare_exchange_strong(expect, word(node), std::memory_order_acq_rel, std::memory_order_acquire)) break;
    }
    build_tower(l, node, preds, succs);
  }

  /// The slot of `key` in the first order, found or linked new (naming no entry), with one
  /// count held for the entry about to be put in it.
  Node* slot_for(std::string_view key) const {
    const List& l = lists_[0];
    Node* preds[kMaxHeight];
    Node* succs[kMaxHeight];
    const Probe p = probe_of(key);
    const unsigned height = random_height();
    Node* fresh = nullptr;
    for (;;) {
      if (find(l, p, preds, succs, height)) {
        if (hold(succs[0])) {
          if (fresh != nullptr) free_node(fresh);  // never linked, never named
          return succs[0];
        }
        continue;  // going: the next search unlinks it
      }
      if (fresh == nullptr) {
        fresh = make_node(height, false, key, nullptr);
        fresh->refs.store(3, std::memory_order_relaxed);  // the tower, the removal, the entry
      }
      fresh->next()[0].store(word(succs[0]), std::memory_order_relaxed);
      std::uintptr_t expect = word(succs[0]);
      if (preds[0]->next()[0].compare_exchange_strong(expect, word(fresh), std::memory_order_acq_rel, std::memory_order_acquire)) {
        build_tower(l, fresh, preds, succs);
        return fresh;
      }
    }
  }

  /// Marks a node removed at every level, the highest first. The thread whose mark of the
  /// lowest level takes unlinks it and gives up the removal's count.
  void mark_node(const List& l, Node* node) const {
    for (int level = node->height - 1; level >= 1; --level) node->next()[level].fetch_or(1, std::memory_order_acq_rel);
    if (marked(node->next()[0].fetch_or(1, std::memory_order_acq_rel))) return;
    Node* preds[kMaxHeight];
    Node* succs[kMaxHeight];
    (void)find(l, probe_of(node), preds, succs, 1);
    drop_node(node);
  }

  /// An entry that is not live and never will be again: its index nodes go, and its claim.
  void end_entry(Entry* e) const {
    for (std::uint32_t i = 0; i < e->nsec; ++i) mark_node(lists_[i + 1], e->sec[i]);
    drop_entry(e);
  }

  /// Ends the entry `slot` names (only when it is `only`, if given) by one compare-exchange;
  /// then the slot itself is taken out unless another entry came into it.
  std::optional<std::pair<Id, Val>> claim(Node* slot, Entry* only) const {
    void* cur = slot->entry.load(std::memory_order_acquire);
    for (;;) {
      if (cur == nullptr || cur == tomb() || (only != nullptr && cur != only)) return std::nullopt;
      if (slot->entry.compare_exchange_strong(cur, nullptr, std::memory_order_acq_rel, std::memory_order_acquire)) break;
    }
    auto* e = static_cast<Entry*>(cur);
    count_.fetch_sub(1, std::memory_order_acq_rel);
    std::pair<Id, Val> out{e->id, e->val};
    end_entry(e);
    void* vacant = nullptr;
    if (slot->entry.compare_exchange_strong(vacant, tomb(), std::memory_order_acq_rel, std::memory_order_acquire)) mark_node(lists_[0], slot);
    return out;
  }

  /// The orders are fixed from the first put on: gives how many there are.
  unsigned seal() const noexcept {
    std::uint32_t w = layout_.load(std::memory_order_acquire);
    for (;;) {
      if ((w & kBuilding) != 0) {
        spin_pause();
        w = layout_.load(std::memory_order_acquire);
        continue;
      }
      if ((w & kSealed) != 0) return w & 0xff;
      if (layout_.compare_exchange_weak(w, w | kSealed, std::memory_order_acq_rel, std::memory_order_acquire)) return w & 0xff;
    }
  }

  const Kind kind_;
  const Show show_;
  mutable std::array<List, kMaxOrders> lists_;
  mutable std::atomic<std::uint32_t> layout_{0};  ///< how many orders; sealed once an entry went in
  mutable std::atomic<std::uint64_t> serial_{1};
  mutable std::atomic<std::int64_t> count_{0};
};

/// One index of a store as a value: what `ParIndex` holds, in a message and for `print`.
template <class S>
struct OrderOf final : MessagePayload {
  OrderOf(std::shared_ptr<const S> store_, unsigned index_) : store(std::move(store_)), index(index_) {}
  std::shared_ptr<const S> store;
  unsigned index;
  std::string describe() const override { return store->describe_order(index); }
};

// =============================================================================
// The interpreter's keys: a value as bytes, or as coordinates
// =============================================================================

/// The key of a value as bytes in its order: Ints, integers of a fixed width and Floats as
/// words (U64 as itself, the others through int_word and float_word), texts escaped, Bools
/// as one byte, a struct as its fields one after another, an enum (Option and Result too) as
/// its variant's number and what it holds, a list as each item after a 1 and a 0 at the end.
/// A compiled program writes the same for the same types (cf::order_key).
inline void order_key(std::string& out, const RuntimeValue& v) {
  if (const auto* i = std::get_if<std::int64_t>(&v.v)) {
    put_word(out, int_word(*i));
  } else if (const auto* u = std::get_if<std::uint64_t>(&v.v)) {
    put_word(out, *u);
  } else if (const auto* f = std::get_if<double>(&v.v)) {
    put_word(out, float_word(*f));
  } else if (const auto* s = std::get_if<std::string>(&v.v)) {
    put_text(out, *s);
  } else if (const auto* b = std::get_if<bool>(&v.v)) {
    out.push_back(*b ? 1 : 0);
  } else if (const auto* r = std::get_if<RecordV>(&v.v)) {
    if (r->type && r->type->is_enum) out.push_back(static_cast<char>(r->tag));
    for (const RuntimeValue& field : r->fields) order_key(out, field);
  } else if (const auto* xs = std::get_if<ValueList>(&v.v)) {
    for (const RuntimeValue& x : *xs) {
      out.push_back(1);
      order_key(out, x);
    }
    out.push_back(0);
  } else if (const auto* vec = std::get_if<std::vector<double>>(&v.v)) {
    for (const double x : *vec) {
      out.push_back(1);
      put_word(out, float_word(x));
    }
    out.push_back(0);
  } else if (const auto* bytes = std::get_if<BytesV>(&v.v)) {
    for (const std::uint8_t x : bytes->data) {
      out.push_back(1);
      put_word(out, int_word(x));
    }
    out.push_back(0);
  } else if (const auto* wide = std::get_if<I128V>(&v.v)) {
    const auto bits = static_cast<uint128>(wide->v) ^ (static_cast<uint128>(1) << 127);
    put_word(out, static_cast<std::uint64_t>(bits >> 64));
    put_word(out, static_cast<std::uint64_t>(bits));
  } else if (const auto* uwide = std::get_if<U128V>(&v.v)) {
    put_word(out, static_cast<std::uint64_t>(uwide->v >> 64));
    put_word(out, static_cast<std::uint64_t>(uwide->v));
  } else if (!v.is<UnitV>()) {
    throw std::runtime_error(std::string("a ") + v.type_name() + " has no order");
  }
}

/// The coordinates of a point: each field of a struct of numbers as a word (as order_key
/// writes it), or a number alone.
inline void z_words(std::vector<std::uint64_t>& out, const RuntimeValue& v) {
  if (const auto* r = std::get_if<RecordV>(&v.v)) {
    for (const RuntimeValue& field : r->fields) z_words(out, field);
  } else if (const auto* i = std::get_if<std::int64_t>(&v.v)) {
    out.push_back(int_word(*i));
  } else if (const auto* u = std::get_if<std::uint64_t>(&v.v)) {
    out.push_back(*u);
  } else if (const auto* f = std::get_if<double>(&v.v)) {
    out.push_back(float_word(*f));
  } else {
    throw std::runtime_error(std::string("a ") + v.type_name() + " is not a coordinate");
  }
}
inline void put_z_key(std::string& out, const std::vector<std::uint64_t>& w) {
  const std::size_t at = out.size();
  out.resize(at + 8 * w.size());
  std::memcpy(out.data() + at, w.data(), 8 * w.size());
}

/// What the interpreter calls a key function through (the machine running the program).
class Caller {
 public:
  virtual ~Caller() = default;
  virtual RuntimeValue call(const RuntimeValue& fn, std::vector<RuntimeValue> args) = 0;
};

/// The interpreter's stores: keys and values are RuntimeValues (a set's value is Unit).
using ValueStore = Store<RuntimeValue, RuntimeValue, Caller>;
using ValueOrder = OrderOf<ValueStore>;

}  // namespace conforma::par
