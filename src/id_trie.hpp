// Conforma - a directory of actors that only grows (src/actor.cpp): a hash trie from ActorId
// to an item, read without waiting and added to by compare-exchange.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "conforma/value.hpp"

namespace conforma::detail {

/// Hash of an actor id, computed without building a string.
inline std::uint64_t hash_of(const ActorId& id) noexcept {
  std::uint64_t h = 0xCBF29CE484222325ull;  // FNV-1a
  for (const char c : id.type) {
    h ^= static_cast<unsigned char>(c);
    h *= 0x100000001B3ull;
  }
  h ^= 0xFFu;  // a byte no text holds, so ("ab", "c") and ("a", "bc") differ
  h *= 0x100000001B3ull;
  for (const char c : id.key) {
    h ^= static_cast<unsigned char>(c);
    h *= 0x100000001B3ull;
  }
  // The trie reads the hash six bits at a time from the bottom: mix all of it.
  h ^= h >> 33;
  h *= 0xFF51AFD7ED558CCDull;
  h ^= h >> 33;
  h *= 0xC4CEB9FE1A85EC53ull;
  h ^= h >> 33;
  return h;
}

/// A map from ActorId to T (T has a member `id`) as a hash trie with 64 ways
/// per level. Items are added and never removed or moved, so an item found
/// once stays where it is for the life of the trie, and no reader ever waits:
///  * a lookup reads atomics and nothing else;
///  * an insert is one compare-exchange on an empty slot;
///  * when two hashes meet in one slot, a new branch takes the slot (one
///    compare-exchange) with the leaf that was there one level down;
///  * ids whose whole hashes are equal form a chain that grows at its end.
/// Two different hashes part ways within eleven levels, since eleven levels
/// read all 64 bits.
/// The hash an IdTrie files ids under (a test gives another, to make ids share one).
struct IdHash {
  std::uint64_t operator()(const ActorId& id) const noexcept { return hash_of(id); }
};

template <class T, class Hash = IdHash>
class IdTrie {
 public:
  IdTrie() = default;
  IdTrie(const IdTrie&) = delete;
  IdTrie& operator=(const IdTrie&) = delete;
  ~IdTrie() { free_below(root_); }

  T* find(const ActorId& id) const noexcept {
    const std::uint64_t hash = Hash{}(id);
    const Branch* branch = &root_;
    for (unsigned shift = 0;; shift += kBits) {
      const std::uintptr_t v = branch->slot[way(hash, shift)].load(std::memory_order_acquire);
      if (v == 0) return nullptr;
      if (is_branch(v)) {
        branch = as_branch(v);
        continue;
      }
      Leaf* leaf = as_leaf(v);
      if (leaf->hash != hash) return nullptr;
      for (; leaf != nullptr; leaf = leaf->same.load(std::memory_order_acquire)) {
        if (leaf->item.id == id) return &leaf->item;
      }
      return nullptr;
    }
  }

  /// The item of `id`. When there is none yet, a new one is added after
  /// `init` has filled it in; of several threads that add the same id at the
  /// same moment one wins, and the others get the winner's item.
  template <class Init>
  T* find_or_add(const ActorId& id, Init&& init) {
    const std::uint64_t hash = Hash{}(id);
    std::unique_ptr<Leaf> fresh;  // not yet visible to anyone
    const auto mine = [&] {
      if (!fresh) {
        fresh = std::make_unique<Leaf>();
        fresh->hash = hash;
        fresh->item.id = id;
        init(fresh->item);
      }
      return fresh.get();
    };
    Branch* branch = &root_;
    unsigned shift = 0;
    for (;;) {
      std::atomic<std::uintptr_t>& slot = branch->slot[way(hash, shift)];
      std::uintptr_t v = slot.load(std::memory_order_acquire);
      if (v == 0) {
        if (slot.compare_exchange_strong(v, reinterpret_cast<std::uintptr_t>(mine()), std::memory_order_release,
                                         std::memory_order_relaxed)) {
          return &added(fresh)->item;
        }
        continue;  // somebody was faster: look at the slot again
      }
      if (is_branch(v)) {
        branch = as_branch(v);
        shift += kBits;
        continue;
      }
      Leaf* leaf = as_leaf(v);
      if (leaf->hash == hash) {
        for (;;) {
          if (leaf->item.id == id) return &leaf->item;
          Leaf* next = leaf->same.load(std::memory_order_acquire);
          if (next == nullptr &&
              leaf->same.compare_exchange_strong(next, mine(), std::memory_order_release, std::memory_order_acquire)) {
            return &added(fresh)->item;
          }
          leaf = next;
        }
      }
      // Another hash lives in this slot: both go one level down.
      auto deeper = std::make_unique<Branch>();
      deeper->slot[way(leaf->hash, shift + kBits)].store(v, std::memory_order_relaxed);
      if (slot.compare_exchange_strong(v, reinterpret_cast<std::uintptr_t>(deeper.get()) | 1u,
                                       std::memory_order_release, std::memory_order_relaxed)) {
        branch = deeper.release();
        shift += kBits;
      }
    }
  }

  /// Every item, in no particular order. Items added meanwhile may be missed.
  template <class Fn>
  void each(Fn&& fn) const {
    walk(root_, fn);
  }

  std::size_t size() const noexcept { return size_.load(std::memory_order_acquire); }

 private:
  static constexpr unsigned kBits = 6;
  struct Leaf {
    std::uint64_t hash = 0;
    std::atomic<Leaf*> same{nullptr};  ///< the next id with the same hash
    T item;
  };
  struct Branch {
    std::atomic<std::uintptr_t> slot[1u << kBits] = {};  ///< 0, a Leaf*, or a Branch* with bit 0 set
  };

  /// Which of the 64 ways `hash` takes at the level that starts at bit `shift`.
  static std::size_t way(std::uint64_t hash, unsigned shift) noexcept {
    return shift < 64 ? (hash >> shift) & ((1u << kBits) - 1) : 0;
  }
  static bool is_branch(std::uintptr_t v) noexcept { return (v & 1u) != 0; }
  static Branch* as_branch(std::uintptr_t v) noexcept { return reinterpret_cast<Branch*>(v & ~std::uintptr_t{1}); }
  static Leaf* as_leaf(std::uintptr_t v) noexcept { return reinterpret_cast<Leaf*>(v); }

  Leaf* added(std::unique_ptr<Leaf>& fresh) noexcept {
    size_.fetch_add(1, std::memory_order_release);
    return fresh.release();
  }

  template <class Fn>
  static void walk(const Branch& branch, Fn& fn) {
    for (const std::atomic<std::uintptr_t>& slot : branch.slot) {
      const std::uintptr_t v = slot.load(std::memory_order_acquire);
      if (v == 0) continue;
      if (is_branch(v)) {
        walk(*as_branch(v), fn);
        continue;
      }
      for (Leaf* leaf = as_leaf(v); leaf != nullptr; leaf = leaf->same.load(std::memory_order_acquire)) fn(leaf->item);
    }
  }

  static void free_below(Branch& branch) noexcept {
    for (std::atomic<std::uintptr_t>& slot : branch.slot) {
      const std::uintptr_t v = slot.load(std::memory_order_acquire);
      if (v == 0) continue;
      if (is_branch(v)) {
        Branch* below = as_branch(v);
        free_below(*below);
        delete below;
        continue;
      }
      for (Leaf* leaf = as_leaf(v); leaf != nullptr;) {
        Leaf* next = leaf->same.load(std::memory_order_acquire);
        delete leaf;
        leaf = next;
      }
    }
  }

  Branch root_;
  std::atomic<std::size_t> size_{0};
};

}  // namespace conforma::detail
