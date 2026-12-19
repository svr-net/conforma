// Conforma - the parallel ordered map and set of the language (ParMap, ParSet, ParIndex):
// entries kept in one or more orders, each a lock-free skip list of chunks of keys, with
// epoch-based reclamation. One header serves the interpreter and compiled programs.
//
// No lock anywhere: writers coordinate by compare-exchange and fetch-add, readers only
// load (and announce, in a word of their own thread, the epoch they read in).
//
// - An entry holds what identifies it (a map's key, a set's value) and what it holds (a map's
//   value). Each order of a store - the first by the key itself, the others by a key function
//   of the entry ("indexes") - is a skip list of headers. A header holds a chunk: up to
//   kChunkMax cells in key order, each the first 8 bytes of a key (in Z order the first 64
//   bits of the interleaved coordinates; compared as one word) and an item that holds the
//   whole key. The header's `entry` word holds the chunk and how many of its cells are in
//   use. A cell in use is never changed: a put at the end of a chunk with room writes the
//   next cell and counts it in by one compare-exchange on the word (an append); any other
//   put, and a removal, makes a copy and installs it by one compare-exchange on the word.
//   Readers walk the cells the word they read counts, as an array. The skip list's links
//   carry the first key word of the header they point to, so a search compares without
//   loading the header.
// - A full chunk is split: the splitter links a header for the upper half (a redirect, which
//   searches pass over), freezes the chunk (the low bit of the word: no copy is installed
//   over it and nothing is appended to it any more), agrees the halves by one
//   compare-exchange, and then installs them, each step a compare-exchange that any thread
//   can do and none can do twice. An emptied chunk's header is unlinked.
// - The first order has one item per key, a slot, whose `entry` word names the entry that is
//   current for that key: nullptr when none is, tomb() once the slot is being taken out.
//   An entry is live while its slot names it. So a new entry is linked into every other order
//   first, and becomes live, in every order at once, by one compare-exchange on its slot; a
//   removal (or a put that replaces it) ends it in every order at once by one compare-exchange
//   on the same word. Walks skip entries that are not live. A new key's slot, its first entry
//   and the entry's index slots are one allocation.
// - The keys of an index are made unique by the serial number of the entry, so every list
//   holds each key once.
// - Headers, items, chunks and entries are retired once nothing in the structure reaches
//   them (headers and items counted, chunks replaced, entries once no longer live and every
//   item naming them is retired); what is retired is freed two epochs later, when no reader
//   can still hold it.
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
/// Each has a cache line of its own, so that the threads' announcements do not share one.
struct alignas(64) Record {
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
  // Every 32 retirements while the epochs move on (what waits stays near 64, so a freed chunk
  // is used again while its lines are still in the cache); when a long read holds them back,
  // every quarter of what waits, so a collection costs O(1) a retirement.
  if (++local.since >= std::max<std::size_t>(32, local.limbo.size() / 4)) collect(local);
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
/// The first 64 bits of the interleaved key of a point of `d` coordinates (the highest bit of
/// each coordinate, the first coordinate first, then the next bit of each): z_compare orders
/// points as their interleaved keys, so two points whose heads differ are ordered by them.
inline std::uint64_t z_head(const std::uint64_t* a, unsigned d) noexcept {
  std::uint64_t h = 0;
  unsigned got = 0;
  for (int bit = 63; bit >= 0 && got < 64; --bit) {
    for (unsigned i = 0; i < d && got < 64; ++i, ++got) h = (h << 1) | ((a[i] >> bit) & 1);
  }
  return h;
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
// Headers, chunks and items
// =============================================================================
//
// Each order is a skip list of headers. A header stands for the keys from its own key (its
// low bound) up to the next header's, and holds them in a chunk: an array, never changed once
// it is published, of up to kChunkMax cells in the order of their keys, each the first eight
// bytes of a key (its head: one word compares most keys) and the item it belongs to. A change
// makes a new chunk and puts it in place by one compare-exchange on the header's `entry` word,
// so a reader always holds a whole chunk and a search touches a few headers and one chunk
// instead of a node for each key it passes.
//
// - An item is a key's place in one order: in the first order its slot, whose `entry` word
//   names the key's live entry (as before: nullptr when none is, kTomb once it is going); in an
//   index the entry it stands for. An item lives in one chunk at a time and leaves it once.
// - A full chunk is split. The thread that splits it first links a new header for the upper
//   half into the skip list as any node is linked, holding no chunk yet (a redirect: searches
//   pass over it, its keys are still in the header before it). Then it freezes the full
//   chunk's header word (its low bit set); a plan is agreed on by compare-exchange (the lower
//   half, and the upper half for the redirect after the header); the upper half goes into the
//   redirect frozen, the lower half into the header, and the upper half is unfrozen. Each step
//   is one compare-exchange that cannot take once the split is done, and any thread that
//   finds a frozen word finishes the plan first, so nothing waits. A walk that crosses from
//   the old chunk to the new header passes over the cells it saw already.
// - A chunk left empty by a removal takes its header out (frozen with the removal plan, then
//   marked and unlinked as a skip list node is).

inline constexpr unsigned kMaxHeight = 32;
/// At most this many cells in a chunk: a search reads at most 8 lines of heads in one.
inline constexpr std::uint32_t kChunkMax = 64;

/// One level of a header's tower: the next header, and a hint, the head of the key of the
/// header `next` pointed at when it was last set (kNoHead past the last). A search at a level
/// above the lowest goes down without reading the next header when the hint is past its key.
/// A hint may be out of date after two threads changed the link at once: then the search goes
/// down too early (or reads the header after all), never past a key, and the lowest level is
/// always read itself.
struct Link {
  std::atomic<std::uintptr_t> next{0};
  std::atomic<std::uint64_t> head{~std::uint64_t{0}};
};
inline constexpr std::uint64_t kNoHead = ~std::uint64_t{0};

/// A header: its chunk (`entry`, low bit: frozen), its counts, its key, then `height` links
/// and the key's bytes in the same block. The lowest bit of a next pointer marks the header
/// removed at that level.
struct alignas(8) Node {
  std::atomic<void*> entry{nullptr};
  std::uint64_t head = 0;  ///< the head of the key, as the cells of its order have it
  std::atomic<std::uint32_t> refs{0};
  std::uint32_t klen = 0;
  std::uint8_t height = 0;

  Link& link(unsigned level) noexcept { return reinterpret_cast<Link*>(this + 1)[level]; }
  const unsigned char* key() noexcept { return reinterpret_cast<const unsigned char*>(reinterpret_cast<Link*>(this + 1) + height); }
};
/// The head of the header a link points at, for its hint.
inline std::uint64_t head_at(std::uintptr_t w) noexcept {
  Node* n = reinterpret_cast<Node*>(w & ~std::uintptr_t{1});
  return n != nullptr ? n->head : kNoHead;
}

inline void* tomb() noexcept { return reinterpret_cast<void*>(std::uintptr_t{1}); }
inline bool marked(std::uintptr_t w) noexcept { return (w & 1) != 0; }
inline Node* ptr(std::uintptr_t w) noexcept { return reinterpret_cast<Node*>(w & ~std::uintptr_t{1}); }
inline std::uintptr_t word(Node* n) noexcept { return reinterpret_cast<std::uintptr_t>(n); }

inline std::uint64_t head_of(const unsigned char* bytes, std::size_t len) noexcept {
  std::uint64_t h = 0;
  for (std::size_t i = 0; i < 8; ++i) h = (h << 8) | (i < len ? bytes[i] : 0);
  return h;
}

inline Node* make_node(unsigned height, std::string_view key, std::uint64_t head, void* entry) {
  const std::size_t bytes = sizeof(Node) + height * sizeof(Link) + key.size();
  void* raw = ::operator new(bytes);
  Node* n = new (raw) Node;
  n->entry.store(entry, std::memory_order_relaxed);
  n->height = static_cast<std::uint8_t>(height);
  n->klen = static_cast<std::uint32_t>(key.size());
  for (unsigned i = 0; i < height; ++i) new (&n->link(i)) Link;
  if (!key.empty()) std::memcpy(const_cast<unsigned char*>(n->key()), key.data(), key.size());
  n->head = head;
  return n;
}
inline void free_node(void* p) noexcept {
  static_cast<Node*>(p)->~Node();
  ::operator delete(p);
}

/// A key's place in one order (see above), with the key's bytes after it. A slot made by a
/// put is the second part of a block whose first part is that put's entry (see Store::Entry).
struct Item {
  std::atomic<void*> entry{nullptr};
  std::atomic<std::uint32_t> refs{0};
  /// The key's length (bits 0 to 26), the number of indexes of the entry before it in its block
  /// (27 to 29), in a block (30), an item of an index (31).
  std::uint32_t bits = 0;
  std::uint32_t klen() const noexcept { return bits & 0x07ffffffu; }
  bool secondary() const noexcept { return (bits >> 31) != 0; }
  bool in_block() const noexcept { return ((bits >> 30) & 1) != 0; }
  unsigned block_indexes() const noexcept { return (bits >> 27) & 7; }
  const unsigned char* key() const noexcept { return reinterpret_cast<const unsigned char*>(this + 1); }
};

inline Item* make_item(bool secondary, std::string_view key, void* entry) {
  void* raw = ::operator new(sizeof(Item) + key.size());
  Item* it = new (raw) Item;
  it->entry.store(entry, std::memory_order_relaxed);
  it->bits = static_cast<std::uint32_t>(key.size()) | (secondary ? 0x80000000u : 0u);
  if (!key.empty()) std::memcpy(reinterpret_cast<unsigned char*>(it + 1), key.data(), key.size());
  return it;
}
inline void free_item(void* p) noexcept {
  static_cast<Item*>(p)->~Item();
  ::operator delete(p);
}

struct Plan;
/// The cells of a header: room for `cap` heads, then room for `cap` items. How many of them
/// are in use is in the header's word (see chunk_word), not here: a put at the end of a chunk
/// with room writes the next cell in place and publishes it by one compare-exchange of that
/// word (an append), so a reader holds the cells the word it read counts, and those never
/// change. The items past the count are null until an append claims one (by compare-exchange,
/// so that one thread writes each cell). Only `plan` changes once a chunk is published (set
/// once, by compare-exchange, after the chunk is frozen).
struct Chunk {
  std::atomic<Plan*> plan{nullptr};
  std::uint32_t cap = 0;   ///< cells it has room for
  std::uint32_t made = 0;  ///< cells it was made with: its count when it is first put in place
  std::uint64_t* heads() noexcept { return reinterpret_cast<std::uint64_t*>(this + 1); }
  Item** items() noexcept { return reinterpret_cast<Item**>(heads() + cap); }
  /// The item of cell `i`. A cell is read by an atomic load (a plain one on the machines this
  /// runs on), since an append's compare-exchange on an empty cell may meet it: a thread that
  /// found the cell published reads it after the thread that published it, never after one
  /// that failed to claim it.
  Item* cell(std::uint32_t i) noexcept { return __atomic_load_n(items() + i, __ATOMIC_RELAXED); }
  /// Cells [from, to) into `out` (of a chunk not published yet).
  void copy_cells(std::uint32_t from, std::uint32_t to, Item** out) noexcept {
    for (std::uint32_t i = from; i < to; ++i) *out++ = cell(i);
  }
};
/// Chunks are made in sizes of 8 cells, and a thread keeps up to kChunksKept freed blocks of
/// each size to make its next chunks of: a change makes a chunk and frees one, and malloc is
/// left out of it (and of freeing on one thread what another made).
inline constexpr unsigned kChunkSizes = kChunkMax / 8 + 1;
inline constexpr std::uint32_t kChunksKept = 64;
/// Where a header's word keeps the count of its chunk (7 bits). With 64-bit pointers, bits 48
/// to 54, which no address a program is given uses (the top byte is left alone: some systems
/// keep a tag there); a chunk is then aligned as malloc aligns. With 32-bit pointers
/// (WebAssembly), bits 1 to 7, and a chunk starts on a multiple of 256.
#if UINTPTR_MAX > 0xffffffffu
inline constexpr unsigned kCountShift = 48;
inline constexpr std::size_t kChunkAlign = __STDCPP_DEFAULT_NEW_ALIGNMENT__;
#else
inline constexpr unsigned kCountShift = 1;
inline constexpr std::size_t kChunkAlign = 256;
#endif
inline constexpr std::uintptr_t kCountBits = std::uintptr_t{0x7f} << kCountShift;
inline void* chunk_block(std::size_t bytes) {
  void* raw = nullptr;
  if constexpr (kChunkAlign > __STDCPP_DEFAULT_NEW_ALIGNMENT__) {
    raw = ::operator new(bytes, std::align_val_t{kChunkAlign});
  } else {
    raw = ::operator new(bytes);
  }
  if ((reinterpret_cast<std::uintptr_t>(raw) & (kCountBits | 1)) != 0) throw std::bad_alloc();  // no address of this system does
  return raw;
}
inline void free_chunk_block(void* p) noexcept {
  if constexpr (kChunkAlign > __STDCPP_DEFAULT_NEW_ALIGNMENT__) {
    ::operator delete(p, std::align_val_t{kChunkAlign});
  } else {
    ::operator delete(p);
  }
}
struct ChunkCache {
  void* blocks[kChunkSizes] = {};
  std::uint32_t kept[kChunkSizes] = {};
  ChunkCache() = default;
  ChunkCache(const ChunkCache&) = delete;
  ChunkCache& operator=(const ChunkCache&) = delete;
  ~ChunkCache();
};
/// Set when the thread's cache is gone (the thread is ending): blocks go to malloc again.
inline thread_local bool t_chunk_cache_gone = false;
inline thread_local ChunkCache t_chunk_cache;
inline ChunkCache::~ChunkCache() {
  t_chunk_cache_gone = true;
  for (void*& b : blocks) {
    while (b != nullptr) {
      void* next = *static_cast<void**>(b);
      free_chunk_block(b);
      b = next;
    }
  }
}
/// A chunk for `count` cells (filled in by the caller), with room for at least `room`.
inline Chunk* make_chunk(std::uint32_t count, std::uint32_t room = 0) {
  const std::uint32_t size = (std::max(count, room) + 7) / 8;
  void* raw = nullptr;
  if (!t_chunk_cache_gone) {
    ChunkCache& cache = t_chunk_cache;
    if (cache.blocks[size] != nullptr) {
      raw = cache.blocks[size];
      cache.blocks[size] = *static_cast<void**>(raw);
      --cache.kept[size];
    }
  }
  if (raw == nullptr) raw = chunk_block(sizeof(Chunk) + size * 8 * (sizeof(std::uint64_t) + sizeof(Item*)));
  Chunk* c = new (raw) Chunk;
  c->cap = size * 8;
  c->made = count;
  std::fill(c->items() + count, c->items() + c->cap, nullptr);
  return c;
}
inline void free_chunk(void* p) noexcept {
  const std::uint32_t size = static_cast<Chunk*>(p)->cap / 8;
  static_cast<Chunk*>(p)->~Chunk();
  if (!t_chunk_cache_gone) {
    ChunkCache& cache = t_chunk_cache;
    if (cache.kept[size] < kChunksKept) {
      *static_cast<void**>(p) = cache.blocks[size];
      cache.blocks[size] = p;
      ++cache.kept[size];
      return;
    }
  }
  free_chunk_block(p);
}

/// A header's word: its chunk, the number of cells in use (kCountBits) and the frozen bit
/// (bit 0); or redirect() while it holds no chunk yet.
inline void* chunk_word(Chunk* c, std::uint32_t count) noexcept {
  return reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(c) | (std::uintptr_t{count} << kCountShift));
}
inline void* chunk_word(Chunk* c) noexcept { return chunk_word(c, c->made); }
inline Chunk* chunk_of(void* w) noexcept { return reinterpret_cast<Chunk*>(reinterpret_cast<std::uintptr_t>(w) & ~(kCountBits | 1)); }
inline std::uint32_t count_of(void* w) noexcept { return static_cast<std::uint32_t>((reinterpret_cast<std::uintptr_t>(w) & kCountBits) >> kCountShift); }
inline bool is_frozen(void* w) noexcept { return (reinterpret_cast<std::uintptr_t>(w) & 1) != 0; }
inline void* frozen(void* w) noexcept { return reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(w) | 1); }
inline void* thawed(void* w) noexcept { return reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(w) & ~std::uintptr_t{1}); }
/// The word of a header that holds no chunk yet (a redirect): no chunk, and a count no chunk has.
inline void* redirect() noexcept { return reinterpret_cast<void*>(kCountBits); }
static_assert(kChunkMax < 0x7f, "a header's word counts the cells of its chunk in 7 bits");
/// A header's chunk and the cells of it in use, as one load of its word saw them.
struct View {
  Chunk* c = nullptr;
  std::uint32_t n = 0;
};
inline View view(void* w) noexcept { return View{chunk_of(w), count_of(w)}; }
inline View view(Node* h) noexcept { return view(h->entry.load(std::memory_order_acquire)); }
/// Takes the empty cell `cell` for `it`; false when another thread took it first.
inline bool claim_cell(Item** cell, Item* it) noexcept {
  Item* none = nullptr;
  return __atomic_compare_exchange_n(cell, &none, it, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

/// What becomes of a frozen chunk (`frozen`, its frozen word): the chunk of `lower` takes its
/// place, and, when the chunk is split, the redirect `upper` after its header takes the chunk of
/// `upper_chunk` frozen (it names this plan for the threads that find it there), then
/// `upper_final`, the same cells naming no plan, so that no chunk in place ever names a plan
/// that is done. `dropped` are the slots it held that were going: they leave with it.
/// `frozen`, `lower` and `upper_final` are header words, with their counts; `upper_chunk` is
/// kept as a plain pointer, since the plan alone holds it until it frees it, and a word with
/// a count in its high bits does not look like a pointer to a leak checker.
struct Plan {
  Node* header = nullptr;
  void* frozen = nullptr;
  void* lower = nullptr;
  Node* upper = nullptr;
  Chunk* upper_chunk = nullptr;
  void* upper_final = nullptr;
  std::vector<Item*> dropped;
};
/// The plan of an emptied chunk: its header goes.
inline Plan g_removal_plan;
inline Plan* removal_plan() noexcept { return &g_removal_plan; }
/// A plan that is done, with the frozen upper chunk it had made.
inline void free_plan(void* p) noexcept {
  auto* plan = static_cast<Plan*>(p);
  if (plan->upper_chunk != nullptr) free_chunk(plan->upper_chunk);
  delete plan;
}

/// A key looked for.
struct Probe {
  const unsigned char* bytes = nullptr;
  std::uint32_t len = 0;
  std::uint64_t head = 0;
};
inline Probe header_probe(Node* n) noexcept { return Probe{n->key(), n->klen, n->head}; }

/// The last slot this thread put in new: a key put in right after it is taken for a rising run.
inline thread_local const Item* t_last_slot = nullptr;

/// A height of 1 + k with chance 1/2^k: about 2 links a header (headers are few: one for
/// 32 to 64 keys; with the hints, a search reads about one header a level).
inline unsigned random_height() noexcept {
  thread_local std::uint64_t state = 0;
  if (state == 0) state = (reinterpret_cast<std::uintptr_t>(&state) | 1) * 0x9E3779B97F4A7C15ull;
  state ^= state << 13;
  state ^= state >> 7;
  state ^= state << 17;
  std::uint64_t r = state;
  unsigned h = 1;
  while (h < kMaxHeight && (r & 1) == 0) {
    ++h;
    r >>= 1;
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
  /// An entry: then its item in each index; when it was made with its slot, the slot after
  /// those, in one block (one allocation, one line read less for a get). Such a block is
  /// freed once both its parts are done with: an entry that ends gives back what its key and
  /// value hold at once, and the block when the slot has gone too.
  struct Entry {
    std::atomic<Item*> primary{nullptr};  ///< its slot in the first order
    std::atomic<std::uint32_t> refs{1};   ///< its claim (while it may be or become live) and one per item of an index
    std::atomic<std::uint32_t> parts{0};  ///< in a block: the parts of the block still in use; 0 for an entry alone
    Id id;
    Val val;
    Item** sec() noexcept { return reinterpret_cast<Item**>(this + 1); }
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
    for (unsigned i = 0; i < n; ++i) {
      Node* h = lists_[i].head;
      while (h != nullptr) {
        Node* next = ptr(h->link(0).next.load(std::memory_order_acquire));
        if (h->entry.load(std::memory_order_acquire) != redirect()) {
          const View v = view(h);
          Chunk* c = v.c;
          for (std::uint32_t j = 0; j < v.n; ++j) {
            Item* it = c->cell(j);
            if (i == 0) {
              void* e = it->entry.load(std::memory_order_acquire);
              if (e != nullptr && e != tomb()) free_entry(e);
            }
            free_any_item(it);
          }
          free_chunk(c);
        }
        free_node(h);
        h = next;
      }
    }
  }

  Kind kind() const noexcept { return kind_; }
  unsigned orders() const noexcept { return layout_.load(std::memory_order_acquire) & 0xff; }
  Order order(unsigned index) const noexcept { return lists_[index].order; }
  unsigned dims(unsigned index) const noexcept { return lists_[index].dims; }
  /// The number of live entries (exact when no thread is changing the store).
  std::int64_t size() const noexcept {
    std::int64_t n = 0;
    for (const Count& c : count_) n += c.n.load(std::memory_order_acquire);
    return n;
  }

  /// How many headers of an order hold a chunk, and how many cells those hold (when no thread
  /// is changing the store): what the tests read of the shape of an order.
  std::pair<std::size_t, std::size_t> chunks(unsigned index) const {
    epoch::Guard guard;
    std::size_t headers = 0;
    std::size_t cells = 0;
    for (Node* h = lists_[index].head; h != nullptr; h = ptr(h->link(0).next.load(std::memory_order_acquire))) {
      void* w = h->entry.load(std::memory_order_acquire);
      if (w == redirect() || removed(h)) continue;
      ++headers;
      cells += count_of(w);
    }
    return {headers, cells};
  }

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
    const Probe p0 = probe_of(lists_[0], keys[0]);
    if (!replace && live_slot_entry(p0) != nullptr) return std::nullopt;
    bool made = false;
    Item* slot = slot_for(p0, keys[0], n - 1, made);  // held for the entry
    Entry* e = made ? block_entry(slot) : new_entry(n - 1);
    if (made) e->parts.store(2, std::memory_order_relaxed);
    e->id = id;
    e->val = val;
    e->refs.store(n, std::memory_order_relaxed);
    e->primary.store(slot, std::memory_order_relaxed);
    const std::uint64_t serial = n > 1 ? serial_.fetch_add(1, std::memory_order_relaxed) : 0;
    for (unsigned i = 1; i < n; ++i) {
      put_word(keys[i], serial);
      Item* item = make_item(true, keys[i], e);
      item->refs.store(1, std::memory_order_relaxed);  // its place in the index
      e->sec()[i - 1] = item;
      insert_item(lists_[i], item, probe_of(lists_[i], keys[i]));
    }
    for (;;) {
      void* cur = slot->entry.load(std::memory_order_acquire);
      while (cur != tomb()) {
        if (cur != nullptr && !replace) {
          end_entry(e);
          return std::nullopt;
        }
        if (slot->entry.compare_exchange_strong(cur, e, std::memory_order_acq_rel, std::memory_order_acquire)) {
          done = true;
          if (cur == nullptr) {
            count().fetch_add(1, std::memory_order_acq_rel);
            return std::nullopt;
          }
          auto* before = static_cast<Entry*>(cur);
          std::optional<Val> was(before->val);
          end_entry(before);
          return was;
        }
      }
      // The slot is on its way out: help, then find or make another (a block made now keeps
      // its entry part unused).
      remove_item(lists_[0], slot);
      bool again = false;
      slot = slot_for(p0, keys[0], n - 1, again);
      if (Item* old = e->primary.exchange(slot, std::memory_order_acq_rel); old != nullptr) drop_item(old);
    }
  }

  /// Takes out the live entry of `key` (a key of the first order); gives what it held.
  std::optional<std::pair<Id, Val>> remove(std::string_view key) const {
    epoch::Guard guard;
    Item* slot = exact(lists_[0], probe_of(lists_[0], key));
    if (slot == nullptr) return std::nullopt;
    return claim(slot, nullptr);
  }

  /// Takes out the first (or the last) live entry of an order, by one compare-exchange.
  std::optional<std::pair<Id, Val>> pop(unsigned index, bool back) const {
    epoch::Guard guard;
    const List& l = lists_[index];
    for (;;) {
      Entry* e = nullptr;
      if (!back) {
        for (Up u(*this, l, nullptr); !u.done() && e == nullptr; u.next()) e = live_entry(l, u.item());
      } else {
        for (Down d(*this, l, nullptr); !d.done() && e == nullptr; d.next()) e = live_entry(l, d.item());
      }
      if (e == nullptr) return std::nullopt;
      Item* slot = e->primary.load(std::memory_order_acquire);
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
      plo = probe_of(l, lo_key);
    }
    if (hi != nullptr) {
      hi_key = *hi;
      if (l.secondary) hi_key.append(8, '\xff');
      phi = probe_of(l, hi_key);
    }
    epoch::Guard guard;
    if (!back) {
      for (Up u(*this, l, lo != nullptr ? &plo : nullptr); !u.done(); u.next()) {
        if (hi != nullptr && cmp_cell(l, u.head(), u.item(), phi) > 0) break;
        if (Entry* e = live_entry(l, u.item())) {
          if (!visit(static_cast<const Entry&>(*e))) break;
        }
      }
    } else {
      for (Down d(*this, l, hi != nullptr ? &phi : nullptr); !d.done(); d.next()) {
        if (lo != nullptr && cmp_cell(l, d.head(), d.item(), plo) < 0) break;
        if (Entry* e = live_entry(l, d.item())) {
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
      Probe p = probe_of(l, start);
      Up u(*this, l, &p);
      while (!u.done()) {
        Item* it = u.item();
        std::memcpy(at, it->key(), 8 * d);
        if (z_compare(at, hi.data(), d) > 0) break;
        if (inside(at, lo.data(), hi.data(), d)) {
          if (Entry* e = live_entry(l, it)) {
            if (!visit(static_cast<const Entry&>(*e))) break;
          }
          u.next();
          continue;
        }
        std::uint64_t jump[kMaxDims];
        if (!bigmin(at, lo.data(), hi.data(), d, jump)) break;
        start = raw_words(jump, d);
        if (l.secondary) start.append(8, '\0');
        p = probe_of(l, start);
        u.seek(&p);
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
    const Probe pf = probe_of(l, from);
    const Probe pt = probe_of(l, to);
    for (Up u(*this, l, &pf); !u.done(); u.next()) {
      Item* it = u.item();
      if (cmp_cell(l, u.head(), it, pt) > 0) break;
      if (it->klen() < 8 * d) continue;
      for (unsigned i = 0; i < d; ++i) at[i] = read_word(it->key() + 8 * i);
      if (!inside(at, lo.data(), hi.data(), d)) continue;
      if (Entry* e = live_entry(l, it)) {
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
    Node* head = nullptr;  ///< the first header: its key is empty, below every other; it never goes
    KeyFn key;
    mutable std::atomic<unsigned> top{0};  ///< the highest level any header reaches
  };

  static void make_list(List& l, Order order, unsigned dims, bool secondary, KeyFn key) {
    l.order = order;
    l.dims = dims;
    l.secondary = secondary;
    l.head = make_node(kMaxHeight, std::string_view(), 0, chunk_word(make_chunk(0)));
    l.key = std::move(key);
  }

  static std::string raw_words(const std::uint64_t* w, unsigned d) {
    std::string out(8 * d, '\0');
    std::memcpy(out.data(), w, 8 * d);
    return out;
  }

  /// The head of a key in an order: its first eight bytes, the highest first; in Z-order the
  /// first 64 bits of its interleaved coordinates (as many as compare_keys compares).
  static std::uint64_t list_head(const List& l, const unsigned char* bytes, std::size_t len) noexcept {
    if (l.order == Order::Lex) return head_of(bytes, len);
    const unsigned words = static_cast<unsigned>(len / 8);
    unsigned d = l.dims != 0 ? l.dims : words - (l.secondary && words > 0 ? 1 : 0);
    d = std::min({d, words, kMaxDims});
    if (d == 0) return 0;
    std::uint64_t a[kMaxDims];
    std::memcpy(a, bytes, 8 * d);
    return z_head(a, d);
  }
  static Probe probe_of(const List& l, std::string_view key) noexcept {
    const auto* b = reinterpret_cast<const unsigned char*>(key.data());
    return Probe{b, static_cast<std::uint32_t>(key.size()), list_head(l, b, key.size())};
  }
  static Probe probe_of(const List& l, Item* it) noexcept { return Probe{it->key(), it->klen(), list_head(l, it->key(), it->klen())}; }

  /// The order of a key (its bytes and head) against a probe.
  static int compare_keys(const List& l, const unsigned char* key, std::uint32_t len, std::uint64_t head, const Probe& p) noexcept {
    if (head != p.head) return head < p.head ? -1 : 1;
    if (l.order == Order::Z) {
      std::uint64_t a[kMaxDims + 1];
      std::uint64_t b[kMaxDims + 1];
      const unsigned na = std::min<unsigned>(len / 8, kMaxDims + 1);
      const unsigned nb = std::min<unsigned>(p.len / 8, kMaxDims + 1);
      std::memcpy(a, key, 8 * na);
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
    const std::uint32_t common = std::min(len, p.len);
    if (common > 8) {
      if (const int c = std::memcmp(key + 8, p.bytes + 8, common - 8); c != 0) return c < 0 ? -1 : 1;
    }
    return len < p.len ? -1 : len > p.len ? 1 : 0;
  }
  /// The order of a header's key against a probe.
  static int compare(const List& l, Node* n, const Probe& p) noexcept { return compare_keys(l, n->key(), n->klen, n->head, p); }
  /// The order of a cell against a probe: the item is read only when the heads are equal.
  static int cmp_cell(const List& l, std::uint64_t head, Item* it, const Probe& p) noexcept {
    if (head != p.head) return head < p.head ? -1 : 1;
    return compare_keys(l, it->key(), it->klen(), head, p);
  }
  /// The first of the `n` cells of a chunk not below `p` (`upper`: above `p`).
  static std::uint32_t bound(const List& l, Chunk* c, std::uint32_t n, const Probe& p, bool upper) noexcept {
    std::uint32_t lo = 0;
    std::uint32_t hi = n;
    const std::uint64_t* heads = c->heads();
    // Every line of heads asked for at once: the search then waits for memory about once.
    for (std::uint32_t at = 0; at < hi; at += 8) __builtin_prefetch(heads + at);
    while (lo < hi) {
      const std::uint32_t mid = (lo + hi) / 2;
      const int k = cmp_cell(l, heads[mid], c->cell(mid), p);
      if (k < 0 || (upper && k == 0)) {
        lo = mid + 1;
      } else {
        hi = mid;
      }
    }
    return lo;
  }

  // --- counts -------------------------------------------------------------------------------

  /// A new entry alone, with room for its items in `nsec` indexes.
  static Entry* new_entry(unsigned nsec) {
    void* raw = ::operator new(sizeof(Entry) + nsec * sizeof(Item*));
    return new (raw) Entry();
  }
  /// A block: an entry (unused yet), room for its items in `nsec` indexes, and a slot of `key`.
  static Item* make_block(unsigned nsec, std::string_view key) {
    const std::size_t at = sizeof(Entry) + nsec * sizeof(Item*);
    void* raw = ::operator new(at + sizeof(Item) + key.size());
    auto* e = new (raw) Entry();
    e->parts.store(1, std::memory_order_relaxed);
    Item* it = new (static_cast<unsigned char*>(raw) + at) Item;
    it->bits = static_cast<std::uint32_t>(key.size()) | (1u << 30) | (nsec << 27);
    if (!key.empty()) std::memcpy(reinterpret_cast<unsigned char*>(it + 1), key.data(), key.size());
    return it;
  }
  static Entry* block_entry(Item* it) noexcept {
    return reinterpret_cast<Entry*>(reinterpret_cast<unsigned char*>(it) - sizeof(Entry) - it->block_indexes() * sizeof(Item*));
  }
  /// One part of a block done with; the last frees it.
  static void release_part(Entry* e) noexcept {
    if (e->parts.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
    e->~Entry();
    ::operator delete(e);
  }
  static void free_entry(void* p) noexcept {
    auto* e = static_cast<Entry*>(p);
    if (e->parts.load(std::memory_order_acquire) == 0) {
      e->~Entry();
      ::operator delete(e);
      return;
    }
    e->id = Id{};  // what the key and the value hold is given back now; the block when its slot goes
    e->val = Val{};
    release_part(e);
  }
  /// A slot, or an item of an index.
  static void free_any_item(void* p) noexcept {
    auto* it = static_cast<Item*>(p);
    if (it->in_block()) {
      it->~Item();
      release_part(block_entry(it));
    } else {
      free_item(p);
    }
  }
  /// A header and the chunk it held last.
  static void free_header(void* p) noexcept {
    auto* n = static_cast<Node*>(p);
    if (Chunk* c = chunk_of(n->entry.load(std::memory_order_relaxed)); c != nullptr) free_chunk(c);
    free_node(n);
  }

  /// One count of a header less (its tower's, its removal's); at none it is retired.
  static void drop_header(Node* n) {
    if (n->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) epoch::retire(n, &free_header);
  }
  /// One count of an item less (its place in a chunk, an entry naming it as its slot); at none
  /// it is retired, and the entry of an index's item loses one.
  static void drop_item(Item* it) {
    if (it->refs.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
    auto* e = it->secondary() ? static_cast<Entry*>(it->entry.load(std::memory_order_acquire)) : nullptr;
    epoch::retire(it, &free_any_item);
    if (e != nullptr) drop_entry(e);
  }
  static void drop_entry(Entry* e) {
    if (e->refs.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
    Item* slot = e->primary.load(std::memory_order_acquire);
    epoch::retire(e, &free_entry);
    if (slot != nullptr) drop_item(slot);
  }
  /// One count more of an item that has not reached none (false when it has: it is going).
  static bool hold(Item* it) noexcept {
    std::uint32_t r = it->refs.load(std::memory_order_acquire);
    while (r != 0) {
      if (it->refs.compare_exchange_weak(r, r + 1, std::memory_order_acq_rel, std::memory_order_acquire)) return true;
    }
    return false;
  }

  // --- the skip list of headers -----------------------------------------------------------

  void raise_top(const List& l, unsigned level) const noexcept {
    unsigned t = l.top.load(std::memory_order_acquire);
    while (t < level && !l.top.compare_exchange_weak(t, level, std::memory_order_acq_rel, std::memory_order_acquire)) {
    }
  }

  /// For a writer: the headers before and from `p` at each level, unlinking on the way the
  /// headers marked removed. True when the header at level 0 holds `p`.
  bool find(const List& l, const Probe& p, Node** preds, Node** succs, unsigned height) const {
  retry:
    const unsigned start = std::max<unsigned>(l.top.load(std::memory_order_acquire), height - 1);
    Node* pred = l.head;
    for (int level = static_cast<int>(start); level >= 0; --level) {
      Node* curr = ptr(pred->link(level).next.load(std::memory_order_acquire));
      while (curr != nullptr) {
        std::uintptr_t succ = curr->link(level).next.load(std::memory_order_acquire);
        while (marked(succ)) {
          std::uintptr_t expect = word(curr);
          if (!pred->link(level).next.compare_exchange_strong(expect, succ & ~std::uintptr_t{1}, std::memory_order_acq_rel,
                                                           std::memory_order_acquire)) {
            goto retry;
          }
          pred->link(level).head.store(head_at(succ), std::memory_order_relaxed);
          curr = ptr(succ);
          if (curr == nullptr) break;
          succ = curr->link(level).next.load(std::memory_order_acquire);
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

  /// For a reader: the last header at level 0 below `p` (or not above it, `inclusive`), the
  /// first header when there is none; null `p` is past every key. Removed headers and
  /// redirects are walked over, never stopped at, and nothing is written.
  Node* below(const List& l, const Probe* p, bool inclusive) const noexcept {
    Node* pred = l.head;
    for (int level = static_cast<int>(l.top.load(std::memory_order_acquire)); level >= 0; --level) {
      if (level > 0 && p != nullptr && pred->link(level).head.load(std::memory_order_relaxed) > p->head) continue;
      Node* curr = ptr(pred->link(level).next.load(std::memory_order_acquire));
      while (curr != nullptr) {
        const std::uintptr_t succ = curr->link(level).next.load(std::memory_order_acquire);
        if (marked(succ) || curr->entry.load(std::memory_order_acquire) == redirect()) {
          curr = ptr(succ);
          continue;
        }
        const int c = p != nullptr ? compare(l, curr, *p) : -1;
        if (c < 0 || (inclusive && c == 0)) {
          pred = curr;
          if (level > 0 && p != nullptr && curr->link(level).head.load(std::memory_order_relaxed) > p->head) break;
          curr = ptr(succ);
        } else {
          break;
        }
      }
    }
    return pred;
  }
  static bool removed(Node* n) noexcept { return marked(n->link(0).next.load(std::memory_order_acquire)); }
  /// The first header after `n` that is neither removed nor a redirect.
  static Node* after(Node* n) noexcept {
    Node* at = ptr(n->link(0).next.load(std::memory_order_acquire));
    while (at != nullptr && (removed(at) || at->entry.load(std::memory_order_acquire) == redirect())) {
      at = ptr(at->link(0).next.load(std::memory_order_acquire));
    }
    return at;
  }

  /// Builds the levels above the lowest of a header just linked there, then gives up the
  /// tower's count. A header marked meanwhile stops its tower; a level linked after the mark
  /// is unlinked again by one more search.
  void build_tower(const List& l, Node* node, Node** preds, Node** succs) const {
    raise_top(l, node->height - 1u);
    const Probe p = header_probe(node);
    for (unsigned level = 1; level < node->height; ++level) {
      for (;;) {
        std::uintptr_t mine = node->link(level).next.load(std::memory_order_acquire);
        if (marked(mine)) goto done;
        if (mine != word(succs[level]) &&
            !node->link(level).next.compare_exchange_strong(mine, word(succs[level]), std::memory_order_acq_rel, std::memory_order_acquire)) {
          continue;
        }
        node->link(level).head.store(head_at(word(succs[level])), std::memory_order_relaxed);
        std::uintptr_t expect = word(succs[level]);
        if (preds[level]->link(level).next.compare_exchange_strong(expect, word(node), std::memory_order_acq_rel, std::memory_order_acquire)) {
          preds[level]->link(level).head.store(node->head, std::memory_order_relaxed);
          break;
        }
        if (!find(l, p, preds, succs, node->height) || succs[0] != node) goto done;
      }
    }
  done:
    if (removed(node)) {
      Node* pr[kMaxHeight];
      Node* su[kMaxHeight];
      (void)find(l, p, pr, su, 1);
    }
    drop_header(node);
  }

  /// Marks a header removed at every level, the highest first. The thread whose mark of the
  /// lowest level takes unlinks it and gives up the removal's count.
  void mark_node(const List& l, Node* node) const {
    for (int level = node->height - 1; level >= 1; --level) node->link(level).next.fetch_or(1, std::memory_order_acq_rel);
    if (marked(node->link(0).next.fetch_or(1, std::memory_order_acq_rel))) return;
    Node* preds[kMaxHeight];
    Node* succs[kMaxHeight];
    (void)find(l, header_probe(node), preds, succs, 1);
    drop_header(node);
  }

  // --- chunks ---------------------------------------------------------------------------

  /// The `n` cells of `a` with `it` put in at `i`. A cell put in at the end leaves room for
  /// the next ones to be appended in place (a rising run of keys).
  static Chunk* inserted(Chunk* a, std::uint32_t n, std::uint32_t i, std::uint64_t head, Item* it) {
    Chunk* b = make_chunk(n + 1, i == n ? kChunkMax : 0);
    std::copy(a->heads(), a->heads() + i, b->heads());
    b->heads()[i] = head;
    std::copy(a->heads() + i, a->heads() + n, b->heads() + i + 1);
    a->copy_cells(0, i, b->items());
    b->items()[i] = it;
    a->copy_cells(i, n, b->items() + i + 1);
    return b;
  }
  static Chunk* replaced(Chunk* a, std::uint32_t n, std::uint32_t i, Item* it) {
    Chunk* b = make_chunk(n);
    std::copy(a->heads(), a->heads() + n, b->heads());
    a->copy_cells(0, n, b->items());
    b->items()[i] = it;
    return b;
  }
  static Chunk* without(Chunk* a, std::uint32_t n, std::uint32_t i) {
    Chunk* b = make_chunk(n - 1);
    std::copy(a->heads(), a->heads() + i, b->heads());
    std::copy(a->heads() + i + 1, a->heads() + n, b->heads() + i);
    a->copy_cells(0, i, b->items());
    a->copy_cells(i + 1, n, b->items() + i);
    return b;
  }

  /// Puts `it` after the last of the cells of `h`'s word `raw` without copying them: claims
  /// the next empty cell, writes its head and counts it in the word by one compare-exchange.
  /// kIn when it is in; kCopy when there is no room or another thread holds that cell (the
  /// caller copies the chunk instead, so no thread waits for another); kAgain when the word
  /// changed meanwhile (the cell taken stays unpublished, and `it` with the caller).
  enum class Append { kIn, kCopy, kAgain };
  static Append append(Node* h, void* raw, std::uint64_t head, Item* it) noexcept {
    const View v = view(raw);
    Chunk* a = v.c;
    if (v.n >= a->cap || a->plan.load(std::memory_order_acquire) != nullptr) return Append::kCopy;
    if (a->cell(v.n) != nullptr || !claim_cell(a->items() + v.n, it)) return Append::kCopy;
    a->heads()[v.n] = head;
    void* expect = raw;
    if (h->entry.compare_exchange_strong(expect, chunk_word(a, v.n + 1), std::memory_order_acq_rel, std::memory_order_acquire)) {
      return Append::kIn;
    }
    return Append::kAgain;
  }

  /// For a writer: the header whose keys `p` belongs among, and its word, not frozen (a frozen
  /// one is finished first). While that word stays in place the header's keys can only grow:
  /// a header comes after it only by its own split, which freezes it first.
  std::pair<Node*, void*> locate(const List& l, const Probe& p) const {
    for (;;) {
      Node* h = below(l, &p, true);
      void* raw = h->entry.load(std::memory_order_acquire);
      if (is_frozen(raw)) {
        help(l, h, raw);
        continue;
      }
      Node* nx = after(h);
      if (nx != nullptr && compare(l, nx, p) <= 0) continue;  // split meanwhile: look again
      return {h, raw};
    }
  }

  /// Finishes what the frozen word `raw` of `h` waits for.
  void help(const List& l, Node* h, void* raw) const {
    Chunk* c = chunk_of(raw);
    Plan* p = c->plan.load(std::memory_order_acquire);
    if (p == removal_plan()) {
      mark_node(l, h);
      return;
    }
    if (p == nullptr) {
      Plan* mine = make_plan(l, h, raw);
      if (c->plan.compare_exchange_strong(p, mine, std::memory_order_acq_rel, std::memory_order_acquire)) {
        p = mine;
      } else {
        discard_plan(mine);
      }
    }
    finish_split(l, p);
  }

  /// Splits the full chunk of `h`'s word `raw`: a redirect at the middle key; at the key of
  /// cell `cut` when one is given (a rising run of keys goes in before it: the run then goes on
  /// at the end of the lower half, by appends); or at `hint`, the key about to go in, when it
  /// comes after every key (a rising run fills each chunk). When a redirect already follows
  /// `h` (another split links it, or linked it and found the chunk changed), the split is at
  /// that one: the plan splits at the first redirect after its header, so one linked now would
  /// wait behind it and the chunks after would be split short of full. Then the chunk is
  /// frozen and the plan finished.
  void split(const List& l, Node* h, void* raw, const Probe* hint, std::uint32_t cut) const {
    const View v = view(raw);
    Chunk* a = v.c;
    const std::uint32_t n = v.n;
    Node* r = ptr(h->link(0).next.load(std::memory_order_acquire));
    while (r != nullptr && removed(r)) r = ptr(r->link(0).next.load(std::memory_order_acquire));
    if (r == nullptr || r->entry.load(std::memory_order_acquire) != redirect()) {
      Probe at;
      if (cut > 0 && cut < n) {
        Item* c = a->cell(cut);
        at = Probe{c->key(), c->klen(), a->heads()[cut]};
      } else if (hint != nullptr && cmp_cell(l, a->heads()[n - 1], a->cell(n - 1), *hint) < 0) {
        at = *hint;
      } else {
        Item* mid = a->cell(n / 2);
        at = Probe{mid->key(), mid->klen(), a->heads()[n / 2]};
      }
      if (!insert_redirect(l, at)) return;  // a header holds that key: the caller looks again
    }
    void* expect = raw;
    if (!h->entry.compare_exchange_strong(expect, frozen(raw), std::memory_order_acq_rel, std::memory_order_acquire) && expect != frozen(raw)) {
      return;  // changed meanwhile: the caller looks again (the redirect serves a later split)
    }
    help(l, h, frozen(raw));
  }

  /// Links a redirect with the key `at` into the skip list (one thread links it, as a node of
  /// a lock-free skip list is linked); true when one is there, false when a header that holds
  /// keys has that key.
  bool insert_redirect(const List& l, const Probe& at) const {
    Node* preds[kMaxHeight];
    Node* succs[kMaxHeight];
    const unsigned height = random_height();
    Node* fresh = nullptr;
    for (;;) {
      if (find(l, at, preds, succs, height)) {
        if (fresh != nullptr) free_node(fresh);  // never linked
        return succs[0]->entry.load(std::memory_order_acquire) == redirect();
      }
      if (fresh == nullptr) {
        fresh = make_node(height, std::string_view(reinterpret_cast<const char*>(at.bytes), at.len), at.head, redirect());
        fresh->refs.store(2, std::memory_order_relaxed);  // the tower, and the removal
      }
      fresh->link(0).next.store(word(succs[0]), std::memory_order_relaxed);
      fresh->link(0).head.store(head_at(word(succs[0])), std::memory_order_relaxed);
      std::uintptr_t expect = word(succs[0]);
      if (preds[0]->link(0).next.compare_exchange_strong(expect, word(fresh), std::memory_order_acq_rel, std::memory_order_acquire)) {
        preds[0]->link(0).head.store(fresh->head, std::memory_order_relaxed);
        build_tower(l, fresh, preds, succs);
        return true;
      }
    }
  }

  /// A plan for the frozen word `raw` of `h`: the slots going are left out; when a redirect
  /// follows `h`, the cells from its key on go to it.
  Plan* make_plan(const List& l, Node* h, void* raw) const {
    const View v = view(raw);
    Chunk* a = v.c;
    auto* p = new Plan();
    p->header = h;
    p->frozen = raw;
    std::vector<std::uint32_t> kept;
    kept.reserve(v.n);
    for (std::uint32_t i = 0; i < v.n; ++i) {
      Item* it = a->cell(i);
      if (!l.secondary && it->entry.load(std::memory_order_acquire) == tomb()) {
        p->dropped.push_back(it);
      } else {
        kept.push_back(i);
      }
    }
    const auto build = [&](std::uint32_t from, std::uint32_t to) {
      Chunk* c = make_chunk(to - from);
      for (std::uint32_t j = from; j < to; ++j) {
        c->heads()[j - from] = a->heads()[kept[j]];
        c->items()[j - from] = a->cell(kept[j]);
      }
      return c;
    };
    const auto k = static_cast<std::uint32_t>(kept.size());
    Node* r = ptr(h->link(0).next.load(std::memory_order_acquire));
    while (r != nullptr && removed(r)) r = ptr(r->link(0).next.load(std::memory_order_acquire));
    if (r == nullptr || r->entry.load(std::memory_order_acquire) != redirect()) {
      p->lower = chunk_word(build(0, k));
      return p;
    }
    const Probe low = header_probe(r);
    std::uint32_t s = 0;
    while (s < k && cmp_cell(l, a->heads()[kept[s]], a->cell(kept[s]), low) < 0) ++s;
    p->lower = chunk_word(build(0, s));
    Chunk* upper = build(s, k);
    upper->plan.store(p, std::memory_order_relaxed);
    p->upper_chunk = upper;
    p->upper_final = chunk_word(build(s, k));
    p->upper = r;
    return p;
  }
  /// A plan that lost the compare-exchange: nothing of it was published.
  static void discard_plan(Plan* p) noexcept {
    free_chunk(chunk_of(p->lower));
    if (p->upper_final != nullptr) free_chunk(chunk_of(p->upper_final));
    free_plan(p);
  }

  /// The steps of a plan, each one compare-exchange, the same for every thread that finishes
  /// it, each failing once it is done: the upper half into the redirect, frozen; the lower half
  /// into the header (the old chunk is retired: no reader can find it any more); the upper half
  /// unfrozen (its frozen chunk is retired with the plan). A word installed unfrozen may be
  /// appended to at once, so a step compares with the frozen words only.
  void finish_split(const List&, Plan* p) const {
    Node* h = p->header;
    Node* r = p->upper;
    if (r != nullptr) {
      void* waiting = redirect();
      (void)r->entry.compare_exchange_strong(waiting, frozen(chunk_word(p->upper_chunk)), std::memory_order_acq_rel, std::memory_order_acquire);
    }
    void* old = p->frozen;
    if (h->entry.compare_exchange_strong(old, p->lower, std::memory_order_acq_rel, std::memory_order_acquire)) {
      epoch::retire(chunk_of(p->frozen), &free_chunk);
      for (Item* it : p->dropped) drop_item(it);
      if (r == nullptr) epoch::retire(p, &free_plan);
    }
    if (r != nullptr) {
      void* upper = frozen(chunk_word(p->upper_chunk));
      if (r->entry.compare_exchange_strong(upper, p->upper_final, std::memory_order_acq_rel, std::memory_order_acquire)) {
        epoch::retire(p, &free_plan);
      }
    }
  }

  /// Puts an item of an index in its place (its key is unique: it ends in the entry's serial).
  void insert_item(const List& l, Item* it, const Probe& p) const {
    for (;;) {
      auto [h, raw] = locate(l, p);
      const View v = view(raw);
      const std::uint32_t i = bound(l, v.c, v.n, p, false);
      if (i == v.n) {
        const Append got = append(h, raw, p.head, it);
        if (got == Append::kIn) return;
        if (got == Append::kAgain) continue;
      }
      if (v.n >= kChunkMax) {
        split(l, h, raw, &p, 0);
        continue;
      }
      Chunk* b = inserted(v.c, v.n, i, p.head, it);
      void* expect = raw;
      if (h->entry.compare_exchange_strong(expect, chunk_word(b), std::memory_order_acq_rel, std::memory_order_acquire)) {
        epoch::retire(v.c, &free_chunk);
        return;
      }
      free_chunk(b);
    }
  }

  /// Takes an item out of its chunk, once: the thread whose chunk leaves it out gives up its
  /// place's count. An emptied chunk takes its header out (a chunk of no cells has no room, so
  /// no append goes into it).
  void remove_item(const List& l, Item* it) const {
    const Probe p = probe_of(l, it);
    for (;;) {
      auto [h, raw] = locate(l, p);
      const View v = view(raw);
      const std::uint32_t i = bound(l, v.c, v.n, p, false);
      if (i >= v.n || v.c->cell(i) != it) return;  // gone already
      Chunk* b = without(v.c, v.n, i);
      const bool emptied = b->made == 0 && h != l.head;
      if (emptied) b->plan.store(removal_plan(), std::memory_order_relaxed);
      void* expect = raw;
      if (h->entry.compare_exchange_strong(expect, chunk_word(b), std::memory_order_acq_rel, std::memory_order_acquire)) {
        epoch::retire(v.c, &free_chunk);
        drop_item(it);
        void* empty = chunk_word(b, 0);
        if (emptied && h->entry.compare_exchange_strong(empty, frozen(empty), std::memory_order_acq_rel, std::memory_order_acquire)) {
          mark_node(l, h);
        }
        return;
      }
      free_chunk(b);
    }
  }

  /// The slot of a key in the first order, found or put in new (naming no entry), with one
  /// count held for the entry about to be put in it. A slot that is going is replaced in its
  /// cell by the new one. A new slot is made in a block with room for an entry with `nsec`
  /// indexes (`made`). A key after the last of its chunk is appended in place when it can be.
  Item* slot_for(const Probe& p, std::string_view key, unsigned nsec, bool& made) const {
    made = false;
    const List& l = lists_[0];
    Item* fresh = nullptr;
    for (;;) {
      auto [h, raw] = locate(l, p);
      const View v = view(raw);
      Chunk* a = v.c;
      const std::uint32_t i = bound(l, a, v.n, p, false);
      const bool hit = i < v.n && cmp_cell(l, a->heads()[i], a->cell(i), p) == 0;
      Item* was = hit ? a->cell(i) : nullptr;
      if (was != nullptr && was->entry.load(std::memory_order_acquire) != tomb() && hold(was)) {
        if (fresh != nullptr) release_part(block_entry(fresh));  // never published
        return was;
      }
      if (fresh == nullptr) {
        fresh = make_block(nsec, key);
        fresh->refs.store(2, std::memory_order_relaxed);  // its place, and the entry
      }
      if (i == v.n) {
        const Append got = append(h, raw, p.head, fresh);
        if (got == Append::kAgain) continue;
        if (got == Append::kIn) {
          t_last_slot = fresh;
          made = true;
          return fresh;
        }
      }
      if (!hit && v.n >= kChunkMax) {
        // Right after this thread's last new key: a rising run, which goes on in the lower half.
        const bool run = i > 0 && i < v.n && a->cell(i - 1) == t_last_slot;
        split(l, h, raw, &p, run ? i : 0);
        continue;
      }
      Chunk* b = hit ? replaced(a, v.n, i, fresh) : inserted(a, v.n, i, p.head, fresh);
      void* expect = raw;
      if (h->entry.compare_exchange_strong(expect, chunk_word(b), std::memory_order_acq_rel, std::memory_order_acquire)) {
        epoch::retire(a, &free_chunk);
        if (was != nullptr) drop_item(was);
        t_last_slot = fresh;
        made = true;
        return fresh;
      }
      free_chunk(b);
    }
  }

  // --- reading ----------------------------------------------------------------------------

  /// A walk upwards from a key: each cell once, rising. Where a chunk was split while the walk
  /// went on, the cells of the new header it saw already in the old chunk are passed over.
  class Up {
   public:
    Up(const Store& s, const List& l, const Probe* from) : s_(s), l_(l) { seek(from); }
    void seek(const Probe* from) {
      last_ = nullptr;
      has_floor_ = from != nullptr;
      if (from != nullptr) floor_ = *from;
      h_ = from != nullptr ? s_.below(l_, from, true) : l_.head;
      load();
      i_ = from != nullptr ? bound(l_, c_, n_, *from, false) : 0;
      settle();
    }
    bool done() const noexcept { return h_ == nullptr; }
    Item* item() const noexcept { return c_->cell(i_); }
    std::uint64_t head() const noexcept { return c_->heads()[i_]; }
    void next() {
      last_ = item();
      last_head_ = head();
      ++i_;
      settle();
    }

   private:
    void load() noexcept {
      const View v = view(h_);
      c_ = v.c;
      n_ = v.n;
    }
    void settle() {
      while (i_ >= n_) {
        h_ = after(h_);
        if (h_ == nullptr) return;
        load();
        if (last_ != nullptr) {
          i_ = bound(l_, c_, n_, Probe{last_->key(), last_->klen(), last_head_}, true);
        } else {
          i_ = has_floor_ ? bound(l_, c_, n_, floor_, false) : 0;
        }
      }
    }
    const Store& s_;
    const List& l_;
    Node* h_ = nullptr;
    Chunk* c_ = nullptr;
    std::uint32_t n_ = 0;
    std::uint32_t i_ = 0;
    Item* last_ = nullptr;
    std::uint64_t last_head_ = 0;
    bool has_floor_ = false;
    Probe floor_;
  };

  /// A walk downwards from a key (included): each cell once, falling.
  class Down {
   public:
    Down(const Store& s, const List& l, const Probe* from) : s_(s), l_(l) {
      has_ceil_ = from != nullptr;
      if (from != nullptr) ceil_ = *from;
      h_ = s_.below(l_, from, true);
      load();
      i_ = from != nullptr ? bound(l_, c_, n_, *from, true) : n_;
      settle();
    }
    bool done() const noexcept { return h_ == nullptr; }
    Item* item() const noexcept { return c_->cell(i_ - 1); }
    std::uint64_t head() const noexcept { return c_->heads()[i_ - 1]; }
    void next() {
      last_ = item();
      last_head_ = head();
      --i_;
      settle();
    }

   private:
    void settle() {
      while (i_ == 0) {
        if (h_ == l_.head) {
          h_ = nullptr;
          return;
        }
        const Probe low = header_probe(h_);
        h_ = s_.below(l_, &low, false);
        load();
        if (last_ != nullptr) {
          i_ = bound(l_, c_, n_, Probe{last_->key(), last_->klen(), last_head_}, false);
        } else {
          i_ = has_ceil_ ? bound(l_, c_, n_, ceil_, true) : n_;
        }
      }
    }
    void load() noexcept {
      const View v = view(h_);
      c_ = v.c;
      n_ = v.n;
    }
    const Store& s_;
    const List& l_;
    Node* h_ = nullptr;
    Chunk* c_ = nullptr;
    std::uint32_t n_ = 0;
    std::uint32_t i_ = 0;
    Item* last_ = nullptr;
    std::uint64_t last_head_ = 0;
    bool has_ceil_ = false;
    Probe ceil_;
  };

  /// The item of an order holding `p`; null when there is none.
  Item* exact(const List& l, const Probe& p) const noexcept {
    Up u(*this, l, &p);
    return !u.done() && cmp_cell(l, u.head(), u.item(), p) == 0 ? u.item() : nullptr;
  }

  /// The entry an item stands for, when it is live: in the first order the entry its slot
  /// names, in an index its own entry while that entry's slot names it.
  static Entry* live_entry(const List& l, Item* it) noexcept {
    void* e = it->entry.load(std::memory_order_acquire);
    if (e == nullptr || e == tomb()) return nullptr;
    auto* entry = static_cast<Entry*>(e);
    if (!l.secondary) return entry;
    Item* slot = entry->primary.load(std::memory_order_acquire);
    return slot != nullptr && slot->entry.load(std::memory_order_acquire) == e ? entry : nullptr;
  }
  Entry* live_slot_entry(const Probe& p) const noexcept {
    Item* slot = exact(lists_[0], p);
    return slot != nullptr ? live_entry(lists_[0], slot) : nullptr;
  }

  /// An entry that is not live and never will be again: its index items go, and its claim.
  void end_entry(Entry* e) const {
    const unsigned n = orders();
    for (unsigned i = 1; i < n; ++i) remove_item(lists_[i], e->sec()[i - 1]);
    drop_entry(e);
  }

  /// Ends the entry `slot` names (only when it is `only`, if given) by one compare-exchange;
  /// then the slot itself is taken out unless another entry came into it.
  std::optional<std::pair<Id, Val>> claim(Item* slot, Entry* only) const {
    void* cur = slot->entry.load(std::memory_order_acquire);
    for (;;) {
      if (cur == nullptr || cur == tomb() || (only != nullptr && cur != only)) return std::nullopt;
      if (slot->entry.compare_exchange_strong(cur, nullptr, std::memory_order_acq_rel, std::memory_order_acquire)) break;
    }
    auto* e = static_cast<Entry*>(cur);
    count().fetch_sub(1, std::memory_order_acq_rel);
    std::pair<Id, Val> out{e->id, e->val};
    end_entry(e);
    void* vacant = nullptr;
    if (slot->entry.compare_exchange_strong(vacant, tomb(), std::memory_order_acq_rel, std::memory_order_acquire)) remove_item(lists_[0], slot);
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
  /// The number of live entries in parts, each on a line of its own, a thread counting in one
  /// part (puts on several threads do not all change one line).
  struct alignas(64) Count {
    std::atomic<std::int64_t> n{0};
  };
  static constexpr unsigned kCounts = 8;
  std::atomic<std::int64_t>& count() const noexcept {
    // Threads take the parts in turn, so up to kCounts threads never share one.
    static std::atomic<unsigned> next_part{0};
    thread_local const unsigned part = next_part.fetch_add(1, std::memory_order_relaxed);
    return count_[part % kCounts].n;
  }
  mutable std::array<Count, kCounts> count_;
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
