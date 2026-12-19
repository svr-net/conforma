// Conforma - virtual actor runtime (see include/conforma/actor.hpp for the model).
//
// Ownership rules that make the mailboxes single-threaded
// -------------------------------------------------------
//  * A Cell is the permanent record of one ActorId. Its `scheduled` flag is
//    the only way to become the cell's consumer: whoever flips it from false
//    to true puts the cell on the run queue, and the one thread that takes it
//    off the queue runs it. The fields marked "consumer-owned" are read and
//    written by that thread only.
//  * Producers touch nothing but the two lock-free lanes (compare-exchange
//    push), the user-lane counter and the `scheduled` flag.
//  * After a batch the consumer clears `scheduled` and then looks at the
//    lanes once more; a producer that pushed in between either sees the flag
//    still set (the consumer will find the message) or wins the flag itself.
#include "conforma/actor.hpp"
#include "conforma/space_file.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>

namespace conforma {

const char* to_string(ActorState state) noexcept {
  switch (state) {
    case ActorState::Idle: return "idle";
    case ActorState::Active: return "active";
    case ActorState::Passive: return "passive";
    case ActorState::Stopped: return "stopped";
  }
  return "?";
}

const char* to_string(SendStatus status) noexcept {
  switch (status) {
    case SendStatus::Accepted: return "accepted";
    case SendStatus::MailboxFull: return "mailbox-full";
    case SendStatus::Stopped: return "stopped";
    case SendStatus::UnknownType: return "unknown-type";
    case SendStatus::ShuttingDown: return "shutting-down";
  }
  return "?";
}

const char* to_string(SupervisorDirective directive) noexcept {
  switch (directive) {
    case SupervisorDirective::Restart: return "restart";
    case SupervisorDirective::Stop: return "stop";
    case SupervisorDirective::Escalate: return "escalate";
  }
  return "?";
}

const char* to_string(SystemEvent::Kind kind) noexcept {
  switch (kind) {
    case SystemEvent::Kind::Activated: return "activated";
    case SystemEvent::Kind::Restored: return "restored";
    case SystemEvent::Kind::Passivated: return "passivated";
    case SystemEvent::Kind::Failed: return "failed";
    case SystemEvent::Kind::Restarted: return "restarted";
    case SystemEvent::Kind::Stopped: return "stopped";
    case SystemEvent::Kind::Escalated: return "escalated";
    case SystemEvent::Kind::DeadLetter: return "dead-letter";
  }
  return "?";
}

// ---------------------------------------------------------------------------
// Text helpers shared by the file stores
// ---------------------------------------------------------------------------
namespace {

const char kHex[] = "0123456789abcdef";

/// Keeps [A-Za-z0-9.-_]; everything else becomes %XX.
std::string escape_field(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char ch : text) {
    const auto c = static_cast<unsigned char>(ch);
    if (std::isalnum(c) != 0 || c == '.' || c == '-' || c == '_') {
      out.push_back(ch);
    } else {
      out.push_back('%');
      out.push_back(kHex[c >> 4]);
      out.push_back(kHex[c & 15]);
    }
  }
  return out;
}

int hex_value(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::string unescape_field(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '%' && i + 2 < text.size() && hex_value(text[i + 1]) >= 0 && hex_value(text[i + 2]) >= 0) {
      out.push_back(static_cast<char>(hex_value(text[i + 1]) * 16 + hex_value(text[i + 2])));
      i += 2;
    } else {
      out.push_back(text[i]);
    }
  }
  return out;
}

std::string to_hex(std::string_view bytes) {
  std::string out;
  out.reserve(bytes.size() * 2);
  for (const char ch : bytes) {
    const auto c = static_cast<unsigned char>(ch);
    out.push_back(kHex[c >> 4]);
    out.push_back(kHex[c & 15]);
  }
  return out;
}

bool from_hex(std::string_view text, std::string& out) {
  if (text.size() % 2 != 0) return false;
  out.clear();
  for (std::size_t i = 0; i < text.size(); i += 2) {
    const int hi = hex_value(text[i]);
    const int lo = hex_value(text[i + 1]);
    if (hi < 0 || lo < 0) return false;
    out.push_back(static_cast<char>(hi * 16 + lo));
  }
  return true;
}

std::vector<std::string_view> split_tabs(std::string_view line) {
  std::vector<std::string_view> fields;
  std::size_t start = 0;
  for (;;) {
    const std::size_t tab = line.find('\t', start);
    if (tab == std::string_view::npos) {
      fields.push_back(line.substr(start));
      return fields;
    }
    fields.push_back(line.substr(start, tab - start));
    start = tab + 1;
  }
}

// ---------------------------------------------------------------------------
// A directory that only grows
// ---------------------------------------------------------------------------
/// Hash of an actor id, computed without building a string.
std::uint64_t hash_of(const ActorId& id) noexcept {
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
template <class T>
class IdTrie {
 public:
  IdTrie() = default;
  IdTrie(const IdTrie&) = delete;
  IdTrie& operator=(const IdTrie&) = delete;
  ~IdTrie() { free_below(root_); }

  T* find(const ActorId& id) const noexcept {
    const std::uint64_t hash = hash_of(id);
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
    const std::uint64_t hash = hash_of(id);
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

/// The snapshot of one actor. The pointer is read and replaced while `word`
/// is held, which is as long as it takes to copy or swap one shared_ptr; the
/// bytes themselves are copied and freed outside.
struct SnapshotSlot {
  ActorId id;
  SpinWord word;
  std::shared_ptr<const std::string> bytes;
};

}  // namespace

// ---------------------------------------------------------------------------
// Snapshot stores
// ---------------------------------------------------------------------------
struct InMemorySnapshotStore::Slots {
  IdTrie<SnapshotSlot> trie;
  std::atomic<std::size_t> held{0};
};

InMemorySnapshotStore::InMemorySnapshotStore() : slots_(std::make_unique<Slots>()) {}
InMemorySnapshotStore::~InMemorySnapshotStore() = default;

void InMemorySnapshotStore::save(const ActorId& id, std::string bytes) {
  std::shared_ptr<const std::string> swapped = std::make_shared<const std::string>(std::move(bytes));
  SnapshotSlot* slot = slots_->trie.find_or_add(id, [](SnapshotSlot&) {});
  {
    const SpinHold hold(slot->word);
    swapped.swap(slot->bytes);
  }
  if (swapped == nullptr) slots_->held.fetch_add(1, std::memory_order_relaxed);
}

std::optional<std::string> InMemorySnapshotStore::load(const ActorId& id) {
  SnapshotSlot* slot = slots_->trie.find(id);
  if (slot == nullptr) return std::nullopt;
  std::shared_ptr<const std::string> bytes;
  {
    const SpinHold hold(slot->word);
    bytes = slot->bytes;
  }
  if (bytes == nullptr) return std::nullopt;
  return *bytes;
}

void InMemorySnapshotStore::erase(const ActorId& id) {
  SnapshotSlot* slot = slots_->trie.find(id);
  if (slot == nullptr) return;
  std::shared_ptr<const std::string> gone;
  {
    const SpinHold hold(slot->word);
    gone.swap(slot->bytes);
  }
  if (gone != nullptr) slots_->held.fetch_sub(1, std::memory_order_relaxed);
}

std::size_t InMemorySnapshotStore::size() const { return slots_->held.load(std::memory_order_relaxed); }

FileSnapshotStore::FileSnapshotStore(std::string directory) : directory_(std::move(directory)) {
  std::error_code ec;
  std::filesystem::create_directories(directory_, ec);
  if (ec) throw ActorError("cannot create the snapshot directory " + directory_ + ": " + ec.message());
}

std::string FileSnapshotStore::path_for(const ActorId& id) const {
  // '@' cannot appear in an escaped field, so the two parts never run together.
  return directory_ + "/" + escape_field(id.type) + "@" + escape_field(id.key) + ".snap";
}

void FileSnapshotStore::save(const ActorId& id, std::string bytes) {
  const std::string path = path_for(id);
  const std::string tmp = path + ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) throw ActorError("cannot write the snapshot file " + tmp);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!out) throw ActorError("short write to the snapshot file " + tmp);
  }
  std::error_code ec;
  std::filesystem::rename(tmp, path, ec);  // atomic replacement on POSIX
  if (ec) throw ActorError("cannot move the snapshot into place at " + path + ": " + ec.message());
}

std::optional<std::string> FileSnapshotStore::load(const ActorId& id) {
  std::ifstream in(path_for(id), std::ios::binary);
  if (!in) return std::nullopt;
  std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  return bytes;
}

void FileSnapshotStore::erase(const ActorId& id) {
  std::error_code ec;
  std::filesystem::remove(path_for(id), ec);
}

// ---------------------------------------------------------------------------
// The log of actor state
// ---------------------------------------------------------------------------
// The files, all records with a CRC-32 (the frame of include/conforma/space_file.hpp):
//
//   log-<n>.wal    header "CFSTLOG" 0x00, version 1 (u32), 0 (u32); then records:
//                    FIELDS  (1)  type, key, number (u64), count (u32), entries: the fields
//                                 a message changed, each a str (u32 length, bytes)
//                    WHOLE   (2)  the same, holding every field: the state is these entries
//                    EMPTIED (3)  type, key, number: the state is emptied
//   Type@key.snap  header "CFSTATE" 0x00, version 1, 0; one HEAD record (number of the last
//                  record included (u64), count of fields (u32)), then one FIELD record a field
//                  (its entry, as is). A file without the header is a snapshot of 0.7.0 (the
//                  stored state alone, number 0).
//
// An entry is a field of the stored-state form (state_entries in value.hpp): its name, type,
// shape hash and value, serialized. A record number counts the records of one actor, so a
// snapshot and the records after it never disagree about what comes first.
const char* to_string(Durability durability) noexcept {
  switch (durability) {
    case Durability::None: return "none";
    case Durability::Flush: return "flush";
    case Durability::Sync: return "sync";
  }
  return "?";
}

std::optional<Durability> durability_named(std::string_view name) {
  if (name == "none") return Durability::None;
  if (name == "flush") return Durability::Flush;
  if (name == "sync") return Durability::Sync;
  return std::nullopt;
}

namespace {

constexpr char kLogMagic[8] = {'C', 'F', 'S', 'T', 'L', 'O', 'G', '\0'};
constexpr char kSnapMagic[8] = {'C', 'F', 'S', 'T', 'A', 'T', 'E', '\0'};
constexpr std::uint32_t kStoreVersion = 1;
enum LogRecord : std::uint8_t { kFields = 1, kWhole = 2, kEmptied = 3 };
enum SnapRecord : std::uint8_t { kSnapHead = 1, kSnapField = 2 };
/// Added to a buffer's reservation counter when it is sealed: a reservation that sees it
/// goes to the next buffer.
constexpr std::uint64_t kSealed = 1ull << 62;

/// One record being written: its frame is filled in by `finish`.
class RecordOut {
 public:
  explicit RecordOut(std::size_t reserve) { b_.reserve(reserve + spacefile::kFrameBytes); b_.resize(5); }
  void u32(std::uint32_t x) {
    for (int i = 0; i < 4; ++i) b_.push_back(static_cast<char>(x >> (8 * i)));
  }
  void u64(std::uint64_t x) {
    for (int i = 0; i < 8; ++i) b_.push_back(static_cast<char>(x >> (8 * i)));
  }
  void str(std::string_view s) {
    u32(static_cast<std::uint32_t>(s.size()));
    b_.append(s.data(), s.size());
  }
  void raw(std::string_view s) { b_.append(s.data(), s.size()); }
  /// The record: type, length, payload, CRC-32 of the three.
  std::string finish(std::uint8_t type) {
    const std::size_t n = b_.size() - 5;
    if (n > spacefile::kMaxRecord) {
      throw ActorError("a record of " + std::to_string(n) + " bytes is longer than a record of the store may be (" +
                       std::to_string(spacefile::kMaxRecord) + ")");
    }
    b_[0] = static_cast<char>(type);
    for (int i = 0; i < 4; ++i) b_[1 + static_cast<std::size_t>(i)] = static_cast<char>(n >> (8 * i));
    const auto* p = reinterpret_cast<const std::uint8_t*>(b_.data());
    const std::uint32_t crc = spacefile::crc32(p + 5, n, spacefile::crc32(p, 5));
    u32(crc);
    return std::move(b_);
  }

 private:
  std::string b_;
};

std::string file_header(const char* magic) {
  std::string h(spacefile::kHeaderBytes, '\0');
  std::memcpy(h.data(), magic, 8);
  h[8] = static_cast<char>(kStoreVersion);
  return h;
}

std::string os_error(const std::string& what) { return what + ": " + std::strerror(errno); }

bool write_all(int fd, const char* data, std::size_t n) {
  while (n > 0) {
    const ssize_t k = ::write(fd, data, n);
    if (k < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    data += k;
    n -= static_cast<std::size_t>(k);
  }
  return true;
}

void sync_directory(const std::string& dir) {
  const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) throw ActorError(os_error("cannot open the store " + dir));
  const int r = ::fsync(fd);
  ::close(fd);
  if (r != 0) throw ActorError(os_error("cannot sync the store " + dir));
}

/// The snapshot file of one actor, written whole to a `.tmp` file and renamed over the old
/// one (a reader sees the old file or the new one).
void write_snapshot_file(const std::string& path, std::uint64_t number, const std::vector<std::string>& entries,
                         bool sync) {
  std::string out = file_header(kSnapMagic);
  RecordOut head(12);
  head.u64(number);
  head.u32(static_cast<std::uint32_t>(entries.size()));
  out += head.finish(kSnapHead);
  for (const std::string& entry : entries) {
    RecordOut field(entry.size());
    field.raw(entry);
    out += field.finish(kSnapField);
  }
  const std::string tmp = path + ".tmp";
  const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) throw ActorError(os_error("cannot write the snapshot file " + tmp));
  const bool ok = write_all(fd, out.data(), out.size()) && (!sync || ::fdatasync(fd) == 0);
  const std::string why = ok ? std::string() : os_error("cannot write the snapshot file " + tmp);
  ::close(fd);
  if (!ok) throw ActorError(why);
  if (::rename(tmp.c_str(), path.c_str()) != 0) throw ActorError(os_error("cannot move the snapshot into place at " + path));
}

/// Reads a snapshot file: false when there is none.
bool read_snapshot_file(const std::string& path, std::uint64_t& number, std::vector<std::string>& entries) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  char magic[8] = {};
  in.read(magic, sizeof magic);
  if (in.gcount() != 8 || std::memcmp(magic, kSnapMagic, 8) != 0) {
    // The form of 0.7.0: the stored state alone.
    in.clear();
    in.seekg(0);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    number = 0;
    entries = bytes.empty() ? std::vector<std::string>{} : split_state(bytes);
    return true;
  }
  in.close();
  spacefile::Reader reader;
  std::string why;
  if (!reader.open(path, why, kSnapMagic, kStoreVersion, "a stored state")) throw ActorError(why);
  std::uint8_t type = 0;
  std::vector<std::uint8_t> payload;
  const auto damaged = [&](const char* what) { return ActorError("the stored state " + path + " is damaged: " + what); };
  if (reader.next(type, payload) != spacefile::Reader::Next::Record || type != kSnapHead) throw damaged("no head record");
  spacefile::In head(payload.data(), payload.size());
  number = head.u64();
  const std::uint32_t count = head.u32();
  entries.clear();
  entries.reserve(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    if (reader.next(type, payload) != spacefile::Reader::Next::Record || type != kSnapField) throw damaged("a field is missing");
    entries.emplace_back(reinterpret_cast<const char*>(payload.data()), payload.size());
  }
  return true;
}

/// What the store knows of one actor.
struct StateSlot {
  ActorId id;
  SpinWord word;  ///< held while the plain fields below are read or changed
  std::shared_ptr<const std::vector<std::string>> latest;  ///< the state the log holds beyond the file
  std::uint64_t number = 0;    ///< of the actor's last record
  std::uint64_t in_file = 0;   ///< the number the snapshot file holds
  bool known = false;          ///< the file has been looked at
  bool emptied = false;        ///< the last record emptied the state
  std::atomic<bool> writing{false};  ///< taken (compare-exchange) by whoever writes the file
};

/// One of the two buffers records gather in between two writes of the log.
struct LogBuffer {
  std::unique_ptr<char[]> data;
  std::size_t cap = 0;
  std::atomic<std::uint64_t> reserved{kSealed};
  std::atomic<std::uint64_t> filled{0};
  std::atomic<std::uint64_t> failed{0};
  std::atomic<std::uint64_t> gen{0};
};

/// Takes a flag by compare-exchange, spinning with backoff while another thread holds it.
void take_flag(std::atomic<bool>& flag) noexcept {
  Backoff backoff;
  bool expected = false;
  while (!flag.compare_exchange_weak(expected, true, std::memory_order_acquire, std::memory_order_relaxed)) {
    expected = false;
    backoff.pause();
  }
}

}  // namespace

struct StateLog::Impl {
  std::string dir;
  StateLogOptions options;
  IdTrie<StateSlot> slots;

  LogBuffer buffers[2];
  std::atomic<LogBuffer*> current{nullptr};
  std::atomic<std::uint64_t> done_gen{0};  ///< every buffer up to this one is written
  std::atomic<bool> flushing{false};       ///< held by the one thread that writes the log
  std::atomic<bool> compacting{false};     ///< held by the one thread that checkpoints
  std::atomic<bool> breaking{false};  ///< taken by the first thread that finds the log cannot be written
  std::atomic<bool> broken{false};
  std::string broken_why;  ///< written before `broken` is raised
  std::atomic<bool> closed{false};

  // The log being written: changed only by the thread that holds `flushing`.
  int fd = -1;
  std::atomic<std::uint64_t> segment{0};  ///< its number
  std::uint64_t segment_bytes = 0;
  std::atomic<std::uint64_t> oldest{0};   ///< the oldest log not yet removed (held by `compacting`)

  std::atomic<std::uint64_t> n_records{0}, n_bytes{0}, n_writes{0}, n_syncs{0}, n_snapshots{0}, n_checkpoints{0};
  StateLogStats recovery;

  bool logging() const noexcept { return options.durability != Durability::None; }
  bool syncs() const noexcept { return options.durability == Durability::Sync; }

  std::string snap_path(const ActorId& id) const {
    return dir + "/" + escape_field(id.type) + "@" + escape_field(id.key) + ".snap";
  }
  std::string log_path(std::uint64_t number) const {
    char name[32];
    std::snprintf(name, sizeof name, "log-%08llu.wal", static_cast<unsigned long long>(number));
    return dir + "/" + name;
  }

  [[noreturn]] void fail_log(const std::string& why) {
    bool first = false;
    if (breaking.compare_exchange_strong(first, true, std::memory_order_acq_rel)) {
      broken_why = why;
      broken.store(true, std::memory_order_release);
    }
    throw ActorError(why);
  }
  void check() const {
    if (broken.load(std::memory_order_acquire)) throw ActorError("the log of the store cannot be written: " + broken_why);
  }

  StateSlot* slot(const ActorId& id) {
    return slots.find_or_add(id, [](StateSlot&) {});
  }

  /// Reads the slot's snapshot file once; with `keep`, its entries become `latest`.
  void know(StateSlot& s, bool keep) {
    {
      const SpinHold hold(s.word);
      if (s.known) return;
    }
    std::uint64_t number = 0;
    std::vector<std::string> entries;
    const bool found = read_snapshot_file(snap_path(s.id), number, entries);
    const SpinHold hold(s.word);
    if (s.known) return;
    s.known = true;
    s.number = s.in_file = number;
    if (keep && found) s.latest = std::make_shared<const std::vector<std::string>>(std::move(entries));
  }

  // --- the log ------------------------------------------------------------------------------
  void open_segment(std::uint64_t number) {
    const std::string path = log_path(number);
    const int f = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC, 0644);
    if (f < 0) fail_log(os_error("cannot create the log " + path));
    const std::string header = file_header(kLogMagic);
    if (!write_all(f, header.data(), header.size()) || (syncs() && ::fdatasync(f) != 0)) {
      ::close(f);
      fail_log(os_error("cannot write the log " + path));
    }
    if (fd >= 0) ::close(fd);
    fd = f;
    segment_bytes = header.size();
    segment.store(number, std::memory_order_release);
    if (syncs()) sync_directory(dir);
  }

  /// Takes room in the current buffer and copies the record there; gives the buffer's
  /// generation, which `flush_through` makes durable. A record longer than a buffer is
  /// written at once (and 0 is given).
  std::uint64_t put(const std::string& record) {
    Backoff backoff;
    for (;;) {
      check();
      LogBuffer* buf = current.load(std::memory_order_acquire);
      if (record.size() > buf->cap) return put_large(record);
      const std::uint64_t at = buf->reserved.fetch_add(record.size(), std::memory_order_acq_rel);
      if ((at & kSealed) != 0) {
        backoff.pause();  // being written: the flusher installs the other buffer
        continue;
      }
      const std::uint64_t gen = buf->gen.load(std::memory_order_relaxed);
      if (at + record.size() <= buf->cap) {
        std::memcpy(buf->data.get() + at, record.data(), record.size());
        buf->filled.fetch_add(record.size(), std::memory_order_release);
        return gen;
      }
      buf->failed.fetch_add(record.size(), std::memory_order_release);
      flush_through(gen);  // full: it goes out, then the record goes into the next one
    }
  }

  std::uint64_t put_large(const std::string& record) {
    take_flag(flushing);
    bool rotated = false;
    try {
      rotated = flush_current();
      if (!write_all(fd, record.data(), record.size()) || (syncs() && ::fdatasync(fd) != 0)) {
        fail_log(os_error("cannot write the log " + log_path(segment.load())));
      }
      n_writes.fetch_add(1, std::memory_order_relaxed);
      if (syncs()) n_syncs.fetch_add(1, std::memory_order_relaxed);
      n_bytes.fetch_add(record.size(), std::memory_order_relaxed);
      segment_bytes += record.size();
      if (!rotated && segment_bytes >= options.log_bytes) {
        open_segment(segment.load(std::memory_order_relaxed) + 1);
        rotated = true;
      }
    } catch (...) {
      flushing.store(false, std::memory_order_release);
      throw;
    }
    flushing.store(false, std::memory_order_release);
    if (rotated) checkpoint_logs();
    return 0;
  }

  /// Returns once the buffer of generation `gen` is written (and synced with Sync): the
  /// caller becomes the flusher when nobody is, otherwise it spins until the flusher is done.
  void flush_through(std::uint64_t gen) {
    Backoff backoff;
    while (done_gen.load(std::memory_order_acquire) < gen) {
      check();
      bool expected = false;
      if (!flushing.compare_exchange_weak(expected, true, std::memory_order_acquire, std::memory_order_relaxed)) {
        backoff.pause();
        continue;
      }
      bool rotated = false;
      try {
        if (done_gen.load(std::memory_order_acquire) < gen) rotated = flush_current();
      } catch (...) {
        flushing.store(false, std::memory_order_release);
        throw;
      }
      flushing.store(false, std::memory_order_release);
      if (rotated) checkpoint_logs();
      backoff.reset();
    }
  }

  /// Holder of `flushing`: seals the current buffer, installs the other one, waits for the
  /// copies still going into the sealed one and writes it. True when the log was then long
  /// enough that a new one was started.
  bool flush_current() {
    LogBuffer* buf = current.load(std::memory_order_acquire);
    LogBuffer* next = buf == &buffers[0] ? &buffers[1] : &buffers[0];
    next->filled.store(0, std::memory_order_relaxed);
    next->failed.store(0, std::memory_order_relaxed);
    next->gen.store(buf->gen.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    next->reserved.store(0, std::memory_order_release);
    current.store(next, std::memory_order_release);
    const std::uint64_t total = buf->reserved.fetch_add(kSealed, std::memory_order_acq_rel);
    Backoff backoff;
    while (buf->filled.load(std::memory_order_acquire) + buf->failed.load(std::memory_order_acquire) != total) backoff.pause();
    const std::uint64_t size = buf->filled.load(std::memory_order_acquire);
    if (size > 0) {
      if (!write_all(fd, buf->data.get(), size) || (syncs() && ::fdatasync(fd) != 0)) {
        fail_log(os_error("cannot write the log " + log_path(segment.load())));
      }
      n_writes.fetch_add(1, std::memory_order_relaxed);
      if (syncs()) n_syncs.fetch_add(1, std::memory_order_relaxed);
      n_bytes.fetch_add(size, std::memory_order_relaxed);
      segment_bytes += size;
    }
    done_gen.store(buf->gen.load(std::memory_order_relaxed), std::memory_order_release);
    if (segment_bytes >= options.log_bytes) {
      open_segment(segment.load(std::memory_order_relaxed) + 1);
      return true;
    }
    return false;
  }

  // --- snapshots and checkpoints ------------------------------------------------------------
  /// Writes the slot's snapshot file when the log holds more than it. With `forget`, the
  /// state then leaves memory (the file holds it).
  void write_slot(StateSlot& s, bool forget) {
    take_flag(s.writing);
    try {
      std::shared_ptr<const std::vector<std::string>> latest;
      std::uint64_t number = 0;
      std::uint64_t in_file = 0;
      bool emptied = false;
      {
        const SpinHold hold(s.word);
        latest = s.latest;
        number = s.number;
        in_file = s.in_file;
        emptied = s.emptied;
      }
      if (number > in_file && (latest != nullptr || emptied)) {
        write_snapshot_file(snap_path(s.id), number, latest != nullptr ? *latest : std::vector<std::string>{}, syncs());
        n_snapshots.fetch_add(1, std::memory_order_relaxed);
        const SpinHold hold(s.word);
        if (s.in_file < number) s.in_file = number;
      }
      if (forget) {
        const SpinHold hold(s.word);
        if (s.number == number) s.latest.reset();
      }
    } catch (...) {
      s.writing.store(false, std::memory_order_release);
      throw;
    }
    s.writing.store(false, std::memory_order_release);
  }

  void write_changed_slots() {
    std::vector<StateSlot*> changed;
    slots.each([&](StateSlot& s) {
      const SpinHold hold(s.word);
      if (s.number > s.in_file) changed.push_back(&s);
    });
    for (StateSlot* s : changed) write_slot(*s, false);
  }

  void remove_logs_below(std::uint64_t limit) {
    for (std::uint64_t k = oldest.load(std::memory_order_relaxed); k < limit; ++k) {
      if (::unlink(log_path(k).c_str()) != 0 && errno != ENOENT) {
        throw ActorError(os_error("cannot remove the log " + log_path(k)));
      }
    }
    oldest.store(limit, std::memory_order_relaxed);
    if (syncs()) sync_directory(dir);
  }

  /// After a new log has started: the snapshot of every actor changed since its last one is
  /// written, then the logs before the current one go. One thread at a time; another that
  /// finds it busy leaves the work to it (it looks again before it stops).
  void checkpoint_logs() {
    for (;;) {
      bool expected = false;
      if (!compacting.compare_exchange_strong(expected, true, std::memory_order_acquire, std::memory_order_relaxed)) return;
      try {
        for (;;) {
          const std::uint64_t limit = segment.load(std::memory_order_acquire);
          if (oldest.load(std::memory_order_relaxed) >= limit || closed.load(std::memory_order_acquire)) break;
          check();
          write_changed_slots();
          remove_logs_below(limit);
          n_checkpoints.fetch_add(1, std::memory_order_relaxed);
        }
      } catch (const std::exception& e) {
        compacting.store(false, std::memory_order_release);
        fail_log(e.what());
      }
      compacting.store(false, std::memory_order_release);
      if (oldest.load(std::memory_order_acquire) >= segment.load(std::memory_order_acquire) ||
          closed.load(std::memory_order_acquire)) {
        return;
      }
    }
  }

  // --- recovery -----------------------------------------------------------------------------
  /// Applies one record of a log to the state the store knows (recovery only).
  void apply(std::uint8_t type, const std::vector<std::uint8_t>& payload) {
    spacefile::In in(payload.data(), payload.size());
    ActorId id;
    id.type = in.str();
    id.key = in.str();
    const std::uint64_t number = in.u64();
    StateSlot& s = *slot(id);
    know(s, true);
    if (number <= s.number) return;  // the snapshot file holds it already
    std::vector<std::string> entries;
    if (type == kFields || type == kWhole) {
      const std::uint32_t count = in.u32();
      entries.reserve(count);
      for (std::uint32_t i = 0; i < count; ++i) entries.push_back(in.str());
    }
    if (type == kFields && s.latest != nullptr) {
      std::vector<std::string> merged = *s.latest;
      std::vector<std::string> names;
      names.reserve(merged.size());
      for (const std::string& entry : merged) names.push_back(state_entry_name(entry));
      for (std::string& entry : entries) {
        const std::string name = state_entry_name(entry);
        const auto at = std::find(names.begin(), names.end(), name);
        if (at == names.end()) {
          names.push_back(name);
          merged.push_back(std::move(entry));
        } else {
          merged[static_cast<std::size_t>(at - names.begin())] = std::move(entry);
        }
      }
      entries = std::move(merged);
    }
    if (type == kEmptied) {
      s.latest.reset();
      s.emptied = true;
    } else {
      s.latest = std::make_shared<const std::vector<std::string>>(std::move(entries));
      s.emptied = false;
    }
    s.number = number;
    ++recovery.recovered_records;
  }

  void recover() {
    std::vector<std::uint64_t> logs;
    std::error_code ec;
    for (const auto& item : std::filesystem::directory_iterator(dir, ec)) {
      const std::string name = item.path().filename().string();
      if (name.size() == 16 && name.compare(0, 4, "log-") == 0 && name.compare(12, 4, ".wal") == 0) {
        logs.push_back(std::strtoull(name.c_str() + 4, nullptr, 10));
      }
    }
    if (ec) throw ActorError("cannot read the store " + dir + ": " + ec.message());
    std::sort(logs.begin(), logs.end());
    std::uint8_t type = 0;
    std::vector<std::uint8_t> payload;
    for (const std::uint64_t k : logs) {
      const std::string path = log_path(k);
      std::error_code size_ec;
      if (std::filesystem::file_size(path, size_ec) < spacefile::kHeaderBytes) continue;  // cut before its header was whole
      spacefile::Reader reader;
      std::string why;
      if (!reader.open(path, why, kLogMagic, kStoreVersion, "a log of actor state")) throw ActorError(why);
      for (;;) {
        const std::uint64_t at = reader.offset();
        const spacefile::Reader::Next next = reader.next(type, payload);
        if (next == spacefile::Reader::Next::End || next == spacefile::Reader::Next::Cut) break;  // a torn last record: dropped
        if (next == spacefile::Reader::Next::Damaged) {
          throw ActorError(path + " is damaged: the record at byte " + std::to_string(at) + " does not match its checksum");
        }
        try {
          apply(type, payload);
        } catch (const std::exception& e) {
          throw ActorError(path + " is damaged: the record at byte " + std::to_string(at) + ": " + e.what());
        }
      }
    }
    std::uint64_t actors = 0;
    slots.each([&](StateSlot& s) {
      if (s.number > s.in_file) ++actors;
    });
    recovery.recovered_actors = actors;
    write_changed_slots();
    // The files hold everything now: the recovered states leave memory, the logs go.
    slots.each([](StateSlot& s) { s.latest.reset(); });
    const std::uint64_t next = logs.empty() ? 1 : logs.back() + 1;
    oldest.store(logs.empty() ? next : logs.front(), std::memory_order_relaxed);
    remove_logs_below(next);
    if (logging()) open_segment(next);
  }
};

StateLog::StateLog(std::string directory, StateLogOptions options) : impl_(std::make_unique<Impl>()) {
  const auto start = std::chrono::steady_clock::now();
  impl_->dir = std::move(directory);
  impl_->options = options;
  if (impl_->options.buffer_bytes < 4096) impl_->options.buffer_bytes = 4096;
  std::error_code ec;
  std::filesystem::create_directories(impl_->dir, ec);
  if (ec) throw ActorError("the store `" + impl_->dir + "` cannot be made: " + ec.message());
  for (LogBuffer& buf : impl_->buffers) {
    buf.cap = impl_->options.buffer_bytes;
    buf.data = std::make_unique<char[]>(buf.cap);
  }
  impl_->buffers[0].gen.store(1, std::memory_order_relaxed);
  impl_->buffers[0].reserved.store(0, std::memory_order_relaxed);
  impl_->current.store(&impl_->buffers[0], std::memory_order_release);
  impl_->recover();
  impl_->recovery.recovery_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

StateLog::~StateLog() {
  try {
    close();
  } catch (...) {
    // A store that cannot be finished leaves its log: the next open replays it.
  }
  if (impl_->fd >= 0) ::close(impl_->fd);
}

const StateLogOptions& StateLog::options() const noexcept { return impl_->options; }

StateLogStats StateLog::stats() const {
  StateLogStats s = impl_->recovery;
  s.records = impl_->n_records.load(std::memory_order_relaxed);
  s.bytes = impl_->n_bytes.load(std::memory_order_relaxed);
  s.writes = impl_->n_writes.load(std::memory_order_relaxed);
  s.syncs = impl_->n_syncs.load(std::memory_order_relaxed);
  s.snapshots = impl_->n_snapshots.load(std::memory_order_relaxed);
  s.checkpoints = impl_->n_checkpoints.load(std::memory_order_relaxed);
  return s;
}

std::string StateLog::snapshot_path(const ActorId& id) const { return impl_->snap_path(id); }
std::string StateLog::log_path(std::uint64_t number) const { return impl_->log_path(number); }

StateLog* StateLog::log_for(const ActorId& id) {
  (void)id;
  return impl_->logging() ? this : nullptr;
}

void StateLog::append_fields(const ActorId& id, std::shared_ptr<const std::vector<std::string>> latest,
                             const std::vector<std::size_t>& changed) {
  Impl& m = *impl_;
  if (m.closed.load(std::memory_order_acquire)) throw ActorError("the store " + m.dir + " is closed");
  m.check();
  StateSlot& s = *m.slot(id);
  m.know(s, false);
  std::uint64_t number = 0;
  {
    const SpinHold hold(s.word);
    number = s.number + 1;
  }
  std::size_t bytes = id.type.size() + id.key.size() + 24;
  for (const std::size_t i : changed) bytes += (*latest)[i].size() + 4;
  RecordOut out(bytes);
  out.str(id.type);
  out.str(id.key);
  out.u64(number);
  out.u32(static_cast<std::uint32_t>(changed.size()));
  for (const std::size_t i : changed) out.str((*latest)[i]);
  const std::string record = out.finish(changed.size() == latest->size() ? kWhole : kFields);
  {
    // The slot first: a checkpoint that starts now writes this state to the file before it
    // removes the log the record lands in.
    const SpinHold hold(s.word);
    s.latest = std::move(latest);
    s.number = number;
    s.emptied = false;
  }
  m.n_records.fetch_add(1, std::memory_order_relaxed);
  if (!m.logging()) return;
  const std::uint64_t gen = m.put(record);
  m.flush_through(gen);
}

void StateLog::snapshot(const ActorId& id, bool forget) {
  StateSlot& s = *impl_->slot(id);
  impl_->write_slot(s, forget);
}

void StateLog::save(const ActorId& id, std::string bytes) {
  auto latest = std::make_shared<const std::vector<std::string>>(split_state(bytes));
  std::vector<std::size_t> all(latest->size());
  for (std::size_t i = 0; i < all.size(); ++i) all[i] = i;
  append_fields(id, std::move(latest), all);
  snapshot(id, true);  // the file holds it now: memory keeps none of it (a passivated actor's)
}

std::optional<std::string> StateLog::load(const ActorId& id) {
  Impl& m = *impl_;
  StateSlot& s = *m.slot(id);
  m.know(s, false);
  std::shared_ptr<const std::vector<std::string>> latest;
  {
    const SpinHold hold(s.word);
    if (s.emptied) return std::nullopt;
    latest = s.latest;
  }
  if (latest != nullptr) return join_state(*latest);
  std::uint64_t number = 0;
  std::vector<std::string> entries;
  if (!read_snapshot_file(m.snap_path(id), number, entries) || entries.empty()) return std::nullopt;
  return join_state(entries);
}

void StateLog::erase(const ActorId& id) {
  Impl& m = *impl_;
  StateSlot& s = *m.slot(id);
  m.know(s, false);
  if (!m.logging()) {
    take_flag(s.writing);
    std::error_code ec;
    std::filesystem::remove(m.snap_path(id), ec);
    {
      const SpinHold hold(s.word);
      s.latest.reset();
      s.in_file = s.number;
    }
    s.writing.store(false, std::memory_order_release);
    return;
  }
  m.check();
  std::uint64_t number = 0;
  {
    const SpinHold hold(s.word);
    number = s.number + 1;
    s.latest.reset();
    s.emptied = true;
    s.number = number;
  }
  RecordOut out(id.type.size() + id.key.size() + 16);
  out.str(id.type);
  out.str(id.key);
  out.u64(number);
  m.n_records.fetch_add(1, std::memory_order_relaxed);
  m.flush_through(m.put(out.finish(kEmptied)));
}

void StateLog::close() {
  Impl& m = *impl_;
  if (m.closed.exchange(true, std::memory_order_acq_rel)) return;
  if (m.logging() && !m.broken.load(std::memory_order_acquire)) {
    // What the buffers hold goes out, then every changed state goes to its file, and the
    // logs go: a store that was closed is its snapshot files alone.
    m.flush_through(m.current.load(std::memory_order_acquire)->gen.load(std::memory_order_acquire));
    take_flag(m.compacting);
    try {
      m.write_changed_slots();
      take_flag(m.flushing);
      if (m.fd >= 0) ::close(m.fd);
      m.fd = -1;
      m.remove_logs_below(m.segment.load(std::memory_order_relaxed) + 1);
      m.flushing.store(false, std::memory_order_release);
    } catch (...) {
      m.compacting.store(false, std::memory_order_release);
      throw;
    }
    m.compacting.store(false, std::memory_order_release);
  } else if (!m.logging()) {
    m.write_changed_slots();
  }
}

// ---------------------------------------------------------------------------
// Write-ahead logs
// ---------------------------------------------------------------------------
// In memory: a list that only grows at its head, by compare-exchange.
struct InMemoryWal::Node {
  WalRecord record;
  Node* older = nullptr;
};

InMemoryWal::~InMemoryWal() {
  for (Node* node = newest_.load(std::memory_order_acquire); node != nullptr;) {
    Node* older = node->older;
    delete node;
    node = older;
  }
}

void InMemoryWal::append(const WalRecord& record) {
  Node* node = new Node{record, newest_.load(std::memory_order_relaxed)};
  while (!newest_.compare_exchange_weak(node->older, node, std::memory_order_release, std::memory_order_relaxed)) {
  }
}

std::vector<WalRecord> InMemoryWal::records() const {
  std::vector<WalRecord> out;
  for (const Node* node = newest_.load(std::memory_order_acquire); node != nullptr; node = node->older) {
    out.push_back(node->record);
  }
  std::reverse(out.begin(), out.end());
  return out;
}

FileWal::FileWal(std::string path) : path_(std::move(path)) {
  fd_ = ::open(path_.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
  if (fd_ < 0) throw ActorError("cannot open the write-ahead log " + path_);
}

FileWal::~FileWal() {
  if (fd_ >= 0) (void)::close(fd_);
}

// One line per record: seq, ask flag, actor type, actor key, message type and
// the hex of the serialised arguments ("-" when an argument cannot be
// serialised, e.g. a qubit or a pending reply).
void FileWal::append(const WalRecord& record) {
  std::string args = "-";
  try {
    args = to_hex(serialize(record.message.args));
  } catch (const std::exception&) {
    args = "-";
  }
  std::string line = std::to_string(record.seq) + "\t" + (record.is_ask ? "1" : "0") + "\t" +
                     escape_field(record.target.type) + "\t" + escape_field(record.target.key) + "\t" +
                     escape_field(record.message.type) + "\t" + args + "\n";
  // One write per record: with O_APPEND the system puts the whole line at
  // the end of the file, whatever other threads append at the same moment.
  const char* at = line.data();
  std::size_t left = line.size();
  while (left > 0) {
    const ssize_t n = ::write(fd_, at, left);
    if (n < 0) {
      if (errno == EINTR) continue;
      throw ActorError("cannot append to the write-ahead log " + path_);
    }
    at += n;
    left -= static_cast<std::size_t>(n);
  }
}

std::vector<WalRecord> FileWal::read(const std::string& path) {
  std::vector<WalRecord> records;
  std::ifstream in(path);
  if (!in) throw ActorError("cannot read the write-ahead log " + path);
  std::string line;
  std::size_t line_no = 0;
  while (std::getline(in, line)) {
    ++line_no;
    if (line.empty()) continue;
    const auto fields = split_tabs(line);
    if (fields.size() != 6) {
      throw ActorError("write-ahead log " + path + ", line " + std::to_string(line_no) + ": expected 6 fields");
    }
    WalRecord record;
    record.seq = 0;
    for (const char c : fields[0]) {
      if (c < '0' || c > '9') {
        throw ActorError("write-ahead log " + path + ", line " + std::to_string(line_no) + ": bad sequence number");
      }
      record.seq = record.seq * 10 + static_cast<std::uint64_t>(c - '0');
    }
    record.is_ask = fields[1] == "1";
    record.target.type = unescape_field(fields[2]);
    record.target.key = unescape_field(fields[3]);
    record.message.type = unescape_field(fields[4]);
    if (fields[5] != "-") {
      std::string bytes;
      if (!from_hex(fields[5], bytes)) {
        throw ActorError("write-ahead log " + path + ", line " + std::to_string(line_no) + ": bad argument bytes");
      }
      record.message.args = deserialize_list(bytes);
    }
    records.push_back(std::move(record));
  }
  return records;
}

// ---------------------------------------------------------------------------
// Internals
// ---------------------------------------------------------------------------
namespace {

struct Envelope {
  enum class Kind : std::uint8_t {
    User,           ///< a message for the actor's handler
    Passivate,      ///< explicit passivation request
    IdlePassivate,  ///< passivation request of the idle sweep (re-checked on arrival)
    ChildFailure,   ///< to a supervisor: `subject` failed with `detail`
    Directive,      ///< to a suspended child: the supervisor's decision
  };
  Kind kind = Kind::User;
  ActorMessage message;
  std::shared_ptr<ReplyCell> reply;  ///< set for an `ask` and for a passivation that is waited for
  ActorId subject;
  std::string detail;
  SupervisorDirective directive = SupervisorDirective::Restart;
  std::uint32_t hops = 0;  ///< how many supervisors have escalated this failure
  Envelope* next = nullptr;

  Envelope() = default;
  Envelope(const Envelope&) = delete;
  Envelope& operator=(const Envelope&) = delete;
  /// A message that goes away unhandled fails its ask instead of leaving the asker waiting.
  ~Envelope() {
    if (reply && !reply->answered()) {
      (void)reply->set_error(std::make_exception_ptr(ActorStopped("the message was dropped before it was handled")));
    }
  }
};

/// Multi-producer single-consumer lane: producers push with compare-exchange,
/// the consumer takes everything at once and replays it in arrival order.
struct Lane {
  std::atomic<Envelope*> head{nullptr};
  std::deque<Envelope*> local;  // consumer-owned, oldest first

  void push(Envelope* e) noexcept {
    Envelope* old = head.load(std::memory_order_relaxed);
    do {
      e->next = old;
    } while (!head.compare_exchange_weak(old, e, std::memory_order_release, std::memory_order_relaxed));
  }
  void drain() {
    Envelope* list = head.exchange(nullptr, std::memory_order_acquire);
    Envelope* oldest_first = nullptr;
    while (list != nullptr) {
      Envelope* next = list->next;
      list->next = oldest_first;
      oldest_first = list;
      list = next;
    }
    while (oldest_first != nullptr) {
      Envelope* next = oldest_first->next;
      oldest_first->next = nullptr;
      local.push_back(oldest_first);
      oldest_first = next;
    }
  }
  bool has_pushed() const noexcept { return head.load(std::memory_order_acquire) != nullptr; }
  ~Lane() {
    drain();
    for (Envelope* e : local) delete e;  // an ask still waiting fails (see ~Envelope)
  }
};

struct TypeEntry {
  std::string name;
  ActorFactory factory;
  ActorOptions options;
  TypeEntry* older = nullptr;  ///< the list of registered types, newest first
};

struct FailureNode {
  RootFailure failure;
  FailureNode* older = nullptr;
};

struct Cell {
  ActorId id;
  const TypeEntry* type = nullptr;
  Lane sys;
  Lane user;
  std::atomic<std::size_t> user_count{0};
  std::atomic<bool> scheduled{false};
  std::atomic<ActorState> state{ActorState::Idle};
  std::atomic<std::uint64_t> activations{0};
  std::atomic<std::uint64_t> passivations{0};
  std::atomic<std::uint64_t> restarts{0};
  std::atomic<std::uint64_t> failures{0};
  std::atomic<std::uint64_t> handled{0};
  std::atomic<std::int64_t> last_active_ns{0};
  StateLog* log = nullptr;  ///< the store's log of this actor's state, if it has one (set when the cell is made)
  // --- consumer-owned ---
  std::unique_ptr<Actor> actor;
  /// With a log: the state as the log holds it (entries), to tell which fields a message changed.
  std::shared_ptr<const std::vector<std::string>> logged;
  Rng rng;
  std::uint32_t restart_count = 0;
  bool suspended = false;  ///< waiting for a supervisor's decision: only the system lane runs
};

/// Bounded multi-producer multi-consumer ring (per-slot sequence numbers).
class RunQueue {
 public:
  explicit RunQueue(std::size_t capacity) {
    std::size_t size = 2;
    while (size < capacity) size <<= 1;
    mask_ = size - 1;
    slots_ = std::make_unique<Slot[]>(size);
    for (std::size_t i = 0; i < size; ++i) slots_[i].seq.store(i, std::memory_order_relaxed);
  }
  bool push(Cell* cell) noexcept {
    std::size_t pos = tail_.load(std::memory_order_relaxed);
    for (;;) {
      Slot& slot = slots_[pos & mask_];
      const std::size_t seq = slot.seq.load(std::memory_order_acquire);
      const auto diff = static_cast<std::ptrdiff_t>(seq) - static_cast<std::ptrdiff_t>(pos);
      if (diff == 0) {
        if (tail_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
          slot.cell = cell;
          slot.seq.store(pos + 1, std::memory_order_release);
          return true;
        }
      } else if (diff < 0) {
        return false;  // full
      } else {
        pos = tail_.load(std::memory_order_relaxed);
      }
    }
  }
  bool pop(Cell*& cell) noexcept {
    std::size_t pos = head_.load(std::memory_order_relaxed);
    for (;;) {
      Slot& slot = slots_[pos & mask_];
      const std::size_t seq = slot.seq.load(std::memory_order_acquire);
      const auto diff = static_cast<std::ptrdiff_t>(seq) - static_cast<std::ptrdiff_t>(pos + 1);
      if (diff == 0) {
        if (head_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
          cell = slot.cell;
          slot.seq.store(pos + mask_ + 1, std::memory_order_release);
          return true;
        }
      } else if (diff < 0) {
        return false;  // empty
      } else {
        pos = head_.load(std::memory_order_relaxed);
      }
    }
  }

 private:
  struct Slot {
    std::atomic<std::size_t> seq{0};
    Cell* cell = nullptr;
  };
  std::unique_ptr<Slot[]> slots_;
  std::size_t mask_ = 0;
  alignas(64) std::atomic<std::size_t> head_{0};
  alignas(64) std::atomic<std::size_t> tail_{0};
};

/// Set on pool threads to the system they serve, so that a handler that
/// waits (await, backpressure) keeps running other actors instead of
/// blocking a worker.
thread_local const void* tl_pool_of = nullptr;

/// The messages a handler of an actor whose state is logged has told and that wait until its
/// state is committed: they acknowledge the message it handles, so they go out after the log
/// holds what it changed. One for each handler on this thread's stack (a handler that waits
/// runs others on top of it).
struct Outbox {
  const void* system = nullptr;
  Cell* cell = nullptr;
  std::vector<std::pair<ActorId, Envelope*>> held;
  Outbox* outer = nullptr;
};
thread_local Outbox* tl_outbox = nullptr;

constexpr int kBatch = 32;              ///< messages per scheduling of one actor
constexpr std::uint32_t kMaxHops = 16;  ///< bound on an escalation chain

}  // namespace

struct ActorSystem::Impl {
  ActorSystem* self = nullptr;
  bool deterministic = false;
  std::shared_ptr<ISnapshotStore> snapshots;
  std::shared_ptr<IWal> wal;

  // The directory: both parts only grow, so what a lookup returns stays valid
  // for the life of the system and no lookup waits for anything.
  std::atomic<TypeEntry*> types{nullptr};  ///< registered types, newest first
  IdTrie<Cell> cells;

  std::unique_ptr<RunQueue> ring;
  std::vector<std::thread> workers;
  std::thread sweeper;
  /// The threads of the pool (workers and the sweeper) that have not left yet: shutdown
  /// spins until it is 0 instead of joining them.
  std::atomic<unsigned> running{0};
  Signal wake;  ///< moved when a cell enters the run queue: idle workers spin on it
  Signal idle;  ///< moved when the last pending message is done: run_until_idle spins on it
  std::atomic<bool> stopping{false};
  std::atomic<bool> shut{false};
  std::atomic<std::uint64_t> pending{0};
  std::atomic<std::uint64_t> seq{0};
  std::atomic<std::int64_t> clock_offset_ns{0};
  std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
  std::function<void(const SystemEvent&)> hook;

  std::atomic<FailureNode*> failures{nullptr};  ///< failures that reached the root, newest first

  // Deterministic mode only (single thread).
  std::vector<Cell*> runnable;
  Rng sched_rng;
  int handler_depth = 0;  ///< deterministic mode: handlers currently on the stack

  Impl() = default;
  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;
  ~Impl() {
    for (TypeEntry* entry = types.load(std::memory_order_acquire); entry != nullptr;) {
      TypeEntry* older = entry->older;
      delete entry;
      entry = older;
    }
    for (FailureNode* node = failures.load(std::memory_order_acquire); node != nullptr;) {
      FailureNode* older = node->older;
      delete node;
      node = older;
    }
  }

  // --- directory -------------------------------------------------------------
  /// The type registered under `name`. Of two entries with one name (two
  /// threads registered it at the same moment) the older one is the type.
  const TypeEntry* find_type(std::string_view name) const noexcept {
    const TypeEntry* found = nullptr;
    for (const TypeEntry* entry = types.load(std::memory_order_acquire); entry != nullptr; entry = entry->older) {
      if (entry->name == name) found = entry;
    }
    return found;
  }

  Cell* find(const ActorId& id) const noexcept { return cells.find(id); }

  Cell* find_or_create(const ActorId& id) {
    if (Cell* cell = cells.find(id)) return cell;
    const TypeEntry* type = find_type(id.type);
    if (type == nullptr) return nullptr;
    return cells.find_or_add(id, [&](Cell& cell) {
      cell.type = type;
      cell.log = snapshots->log_for(id);
      cell.rng.reseed(Rng::mix(self->config_.seed, Rng::hash(id.str())));
    });
  }

  /// Every known cell that `keep` accepts, in the order of the ids.
  template <class Keep>
  std::vector<Cell*> cells_in_order(Keep&& keep) const {
    std::vector<Cell*> out;
    cells.each([&](Cell& cell) {
      if (keep(cell)) out.push_back(&cell);
    });
    std::sort(out.begin(), out.end(), [](const Cell* a, const Cell* b) { return a->id < b->id; });
    return out;
  }

  // --- small helpers -----------------------------------------------------------
  std::int64_t now_ns() const {
    std::int64_t t = clock_offset_ns.load(std::memory_order_relaxed);
    if (!deterministic) {
      t += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
    }
    return t;
  }

  void emit(SystemEvent::Kind kind, const ActorId& actor, std::string detail = {}) {
    if (!hook) return;
    SystemEvent event;
    event.kind = kind;
    event.actor = actor;
    event.detail = std::move(detail);
    event.seq = seq.fetch_add(1, std::memory_order_relaxed) + 1;
    hook(event);
  }

  void root_failure(const ActorId& actor, const std::string& error) {
    auto* node = new FailureNode{RootFailure{actor, error}, failures.load(std::memory_order_relaxed)};
    while (!failures.compare_exchange_weak(node->older, node, std::memory_order_release, std::memory_order_relaxed)) {
    }
  }

  void done_one() {
    if (pending.fetch_sub(1, std::memory_order_acq_rel) == 1) idle.raise();
  }

  // --- scheduling ----------------------------------------------------------------
  void enqueue(Cell* cell) {
    if (deterministic) {
      runnable.push_back(cell);
      return;
    }
    while (!ring->push(cell)) {
      // The ring is full: make room by running something, or wait for the workers.
      if (stopping.load(std::memory_order_acquire)) return;
      if (tl_pool_of != this || !help_one()) std::this_thread::yield();
    }
    wake.raise();
  }

  void schedule(Cell* cell) {
    if (!cell->scheduled.exchange(true, std::memory_order_acq_rel)) enqueue(cell);
  }

  /// Threaded mode: runs one scheduled actor on the calling pool thread.
  bool help_one() {
    Cell* cell = nullptr;
    if (!ring->pop(cell)) return false;
    run_cell(*cell);
    return true;
  }

  /// A handler on this pool thread is waiting (for a reply from `target`, or
  /// for room in its mailbox). Running an arbitrary actor on top of the
  /// waiting one could make that actor wait for the one suspended below it on
  /// this very stack, so only two kinds of work are taken: the target itself,
  /// one message at a time until `done` holds (a wait can only end through the
  /// target's own progress), and actors whose handlers never wait. Any other
  /// actor goes back into the run queue for a free worker.
  bool help_waiting(Cell* target, const std::function<bool()>& done) {
    Cell* cell = nullptr;
    if (!ring->pop(cell)) return false;
    if (cell == target) {
      run_cell(*cell, &done);
      return true;
    }
    if (cell->type->options.never_waits) {
      run_cell(*cell);
      return true;
    }
    enqueue(cell);
    return false;
  }

  void run_cell(Cell& cell, const std::function<bool()>* stop = nullptr) {
    for (int i = 0; i < kBatch; ++i) {
      if (stop != nullptr && (*stop)()) break;
      if (!process_one(cell)) break;
    }
    cell.sys.drain();
    cell.user.drain();
    const bool suspended = cell.suspended;
    if (!cell.sys.local.empty() || (!suspended && !cell.user.local.empty())) {
      enqueue(&cell);  // still the consumer: hand the cell on with the flag set
      return;
    }
    cell.scheduled.store(false, std::memory_order_release);
    // From here on another thread may own the cell: only atomics are read.
    if ((cell.sys.has_pushed() || (!suspended && cell.user.has_pushed())) &&
        !cell.scheduled.exchange(true, std::memory_order_acq_rel)) {
      enqueue(&cell);
    }
  }

  /// Deterministic mode: one message of the runnable actor at `index`.
  bool step_at(std::size_t index) {
    Cell* cell = runnable[index];
    runnable.erase(runnable.begin() + static_cast<std::ptrdiff_t>(index));
    ++handler_depth;
    bool did = false;
    try {
      did = process_one(*cell);
    } catch (...) {
      --handler_depth;
      throw;
    }
    --handler_depth;
    cell->sys.drain();
    cell->user.drain();
    if (!cell->sys.local.empty() || (!cell->suspended && !cell->user.local.empty())) {
      runnable.push_back(cell);
    } else {
      cell->scheduled.store(false, std::memory_order_release);
    }
    return did;
  }

  /// Deterministic mode: one message of one actor chosen by the seeded Rng.
  bool step() {
    while (!runnable.empty()) {
      if (step_at(static_cast<std::size_t>(sched_rng.below(runnable.size())))) return true;
    }
    return false;
  }

  /// Deterministic mode: one message of `target`, or false if it cannot run
  /// (it has nothing to do, or it is itself in the middle of a handler).
  bool step_cell(Cell* target) {
    const auto it = std::find(runnable.begin(), runnable.end(), target);
    if (it == runnable.end()) return false;
    return step_at(static_cast<std::size_t>(it - runnable.begin()));
  }

  /// Deterministic mode, called by a waiter: the top level lets any actor run
  /// (chosen by the seeded generator); a handler that waits lets only the
  /// actor it waits for run. The handlers on the stack then always form the
  /// chain of who waits for whom, so no actor is ever asked to answer while
  /// it is suspended underneath the asker - except in a true cycle of asks,
  /// which is reported.
  bool step_for(Cell* target) {
    if (handler_depth > 0 && target != nullptr) return step_cell(target);
    return step();
  }

  void worker_loop() {
    tl_pool_of = this;
    for (;;) {
      const std::uint32_t seen = wake.seen();
      if (help_one()) continue;
      if (stopping.load(std::memory_order_acquire)) break;
      wake.wait(seen);
    }
    tl_pool_of = nullptr;
    running.fetch_sub(1, std::memory_order_acq_rel);  // the last thing it touches
  }

  /// Spins until the next sweep is due (or the system stops), then sweeps.
  void sweeper_loop() {
    const auto interval = self->config_.sweep_interval;
    auto next = std::chrono::steady_clock::now() + interval;
    Backoff backoff;
    while (!stopping.load(std::memory_order_acquire)) {
      backoff.pause();
      if (std::chrono::steady_clock::now() < next) continue;
      next = std::chrono::steady_clock::now() + interval;
      self->sweep_idle();
    }
    running.fetch_sub(1, std::memory_order_acq_rel);  // the last thing it touches
  }

  // --- sending --------------------------------------------------------------------
  void push_system(Cell* cell, Envelope* env) {
    pending.fetch_add(1, std::memory_order_acq_rel);
    cell->sys.push(env);
    schedule(cell);
  }

  /// Takes ownership of `env` only when the result is Accepted.
  SendStatus submit(const ActorId& to, Envelope* env) {
    if (stopping.load(std::memory_order_acquire)) return SendStatus::ShuttingDown;
    Cell* cell = find_or_create(to);
    if (cell == nullptr) return SendStatus::UnknownType;
    if (cell->state.load(std::memory_order_acquire) == ActorState::Stopped) return SendStatus::Stopped;

    const std::size_t capacity = cell->type->options.mailbox_capacity;
    if (capacity == 0) {
      cell->user_count.fetch_add(1, std::memory_order_acq_rel);
    } else {
      // Backpressure: wait for room in the bounded user lane.
      const auto deadline = std::chrono::steady_clock::now() + self->config_.send_timeout;
      std::size_t count = cell->user_count.load(std::memory_order_acquire);
      for (;;) {
        if (count < capacity) {
          if (cell->user_count.compare_exchange_weak(count, count + 1, std::memory_order_acq_rel)) break;
          continue;
        }
        if (deterministic) {
          if (!step_for(cell)) return SendStatus::MailboxFull;  // nobody can make room
        } else {
          if (stopping.load(std::memory_order_acquire)) return SendStatus::ShuttingDown;
          if (std::chrono::steady_clock::now() >= deadline) return SendStatus::MailboxFull;
          const std::function<bool()> room = [cell, capacity] {
            return cell->user_count.load(std::memory_order_acquire) < capacity;
          };
          if (tl_pool_of != this || !help_waiting(cell, room)) spin_pause();
        }
        count = cell->user_count.load(std::memory_order_acquire);
      }
    }
    pending.fetch_add(1, std::memory_order_acq_rel);
    cell->user.push(env);
    schedule(cell);
    return SendStatus::Accepted;
  }

  static std::exception_ptr refusal(SendStatus status, const ActorId& to) {
    switch (status) {
      case SendStatus::MailboxFull:
        return std::make_exception_ptr(MailboxFull("the mailbox of " + to.str() + " is full"));
      case SendStatus::Stopped:
        return std::make_exception_ptr(ActorStopped("the actor " + to.str() + " is stopped"));
      case SendStatus::UnknownType:
        return std::make_exception_ptr(UnknownActorType("no actor type named " + to.type + " is registered"));
      case SendStatus::ShuttingDown:
      case SendStatus::Accepted: break;
    }
    return std::make_exception_ptr(ActorStopped("the actor system is shutting down"));
  }

  // --- lifecycle --------------------------------------------------------------------
  bool activate(Cell& cell, std::string& error) {
    if (cell.actor) return true;
    bool restored = false;
    try {
      std::unique_ptr<Actor> actor = cell.type->factory(cell.id);
      if (!actor) throw ActorError("the factory of " + cell.type->name + " returned no actor");
      cell.logged.reset();
      if (const auto snapshot = snapshots->load(cell.id)) {
        actor->restore(*snapshot);
        restored = true;
        if (cell.log != nullptr) {
          // What the log holds: what on_activate changes (a new field's initialiser, the
          // handler) is written by the next commit.
          auto entries = std::make_shared<std::vector<std::string>>();
          if (actor->state_entries(*entries)) cell.logged = std::move(entries);
        }
      }
      cell.actor = std::move(actor);
      ActorContext ctx(self, &cell.id, &cell.rng, &cell);
      cell.actor->on_activate(ctx);
    } catch (const std::exception& e) {
      cell.actor.reset();
      error = std::string("activation failed: ") + e.what();
      return false;
    } catch (...) {
      cell.actor.reset();
      error = "activation failed: unknown exception";
      return false;
    }
    cell.activations.fetch_add(1, std::memory_order_relaxed);
    cell.last_active_ns.store(now_ns(), std::memory_order_relaxed);
    cell.state.store(ActorState::Active, std::memory_order_release);
    if (restored) emit(SystemEvent::Kind::Restored, cell.id);
    emit(SystemEvent::Kind::Activated, cell.id);
    return true;
  }

  /// on_passivate, snapshot, destroy. False (after supervision) if either step threw.
  bool passivate_now(Cell& cell) {
    std::string error;
    try {
      ActorContext ctx(self, &cell.id, &cell.rng, &cell);
      cell.actor->on_passivate(ctx);
      if (cell.log != nullptr) {
        commit_state(cell);
        cell.log->snapshot(cell.id, true);
      } else {
        snapshots->save(cell.id, cell.actor->snapshot());
      }
    } catch (const std::exception& e) {
      error = std::string("passivation failed: ") + e.what();
    } catch (...) {
      error = "passivation failed: unknown exception";
    }
    if (!error.empty()) {
      fail(cell, error);
      return false;
    }
    cell.actor.reset();
    cell.logged.reset();
    cell.passivations.fetch_add(1, std::memory_order_relaxed);
    cell.state.store(ActorState::Passive, std::memory_order_release);
    emit(SystemEvent::Kind::Passivated, cell.id);
    return true;
  }

  void stop(Cell& cell, const std::string& reason) {
    cell.actor.reset();
    cell.logged.reset();
    cell.suspended = false;
    cell.state.store(ActorState::Stopped, std::memory_order_release);
    emit(SystemEvent::Kind::Stopped, cell.id, reason);
  }

  void restart(Cell& cell, const std::string& error) {
    const ActorOptions& options = cell.type->options;
    if (cell.restart_count >= options.max_restarts) {
      const std::string reason =
          "stopped after " + std::to_string(options.max_restarts) + " restart(s); last failure: " + error;
      stop(cell, reason);
      root_failure(cell.id, reason);
      return;
    }
    ++cell.restart_count;
    cell.restarts.fetch_add(1, std::memory_order_relaxed);
    cell.actor.reset();  // the bad state is discarded
    cell.logged.reset();
    if (!options.restore_snapshot_on_restart) {
      try {
        snapshots->erase(cell.id);
      } catch (const std::exception& e) {
        emit(SystemEvent::Kind::Failed, cell.id, std::string("the stored state was not emptied: ") + e.what());
      }
    }
    cell.state.store(ActorState::Passive, std::memory_order_release);
    emit(SystemEvent::Kind::Restarted, cell.id, error);
  }

  void escalate(Cell& child, const std::optional<ActorId>& supervisor, const std::string& error,
                std::uint32_t hops) {
    Cell* target = nullptr;
    if (supervisor && *supervisor != child.id && hops < kMaxHops) target = find_or_create(*supervisor);
    if (target == nullptr || target->state.load(std::memory_order_acquire) == ActorState::Stopped) {
      // Nobody above: the failure reaches the root and the actor is stopped.
      root_failure(child.id, error);
      decide(child, SupervisorDirective::Stop, error);
      return;
    }
    auto* env = new Envelope;
    env->kind = Envelope::Kind::ChildFailure;
    env->subject = child.id;
    env->detail = error;
    env->hops = hops + 1;
    push_system(target, env);
  }

  /// Delivers a supervisor's decision to the (suspended) child.
  void decide(Cell& child, SupervisorDirective directive, const std::string& error) {
    auto* env = new Envelope;
    env->kind = Envelope::Kind::Directive;
    env->directive = directive;
    env->detail = error;
    push_system(&child, env);
  }

  /// Supervision of a failure of `cell`; runs on the cell's consumer.
  void fail(Cell& cell, const std::string& error) {
    cell.failures.fetch_add(1, std::memory_order_relaxed);
    emit(SystemEvent::Kind::Failed, cell.id, error);
    switch (cell.type->options.on_failure) {
      case SupervisorDirective::Restart: restart(cell, error); break;
      case SupervisorDirective::Stop: stop(cell, error); break;
      case SupervisorDirective::Escalate:
        cell.suspended = true;  // user messages wait for the decision
        emit(SystemEvent::Kind::Escalated, cell.id, error);
        escalate(cell, cell.type->options.supervisor, error, 0);
        break;
    }
  }

  // --- the log of state ---------------------------------------------------------------
  /// Appends the fields of the actor's state that changed since the log last had them and
  /// waits until the log holds them as durably as the store asks. Throws when it cannot.
  void commit_state(Cell& cell) {
    if (cell.log == nullptr || !cell.actor) return;
    auto entries = std::make_shared<std::vector<std::string>>();
    if (!cell.actor->state_entries(*entries)) return;
    std::vector<std::size_t> changed;
    const std::vector<std::string>* old = cell.logged.get();
    for (std::size_t i = 0; i < entries->size(); ++i) {
      if (old == nullptr || i >= old->size() || (*old)[i] != (*entries)[i]) changed.push_back(i);
    }
    if (changed.empty()) return;
    std::shared_ptr<const std::vector<std::string>> latest = std::move(entries);
    cell.log->append_fields(cell.id, latest, changed);
    cell.logged = std::move(latest);
  }

  void release_held(Outbox& box) {
    std::vector<std::pair<ActorId, Envelope*>> held;
    held.swap(box.held);
    for (auto& [to, env] : held) {
      const SendStatus status = submit(to, env);
      if (status != SendStatus::Accepted) {
        emit(SystemEvent::Kind::DeadLetter, to, std::string(to_string(status)) + ": " + env->message.type);
        delete env;
      }
    }
  }

  void drop_held(Outbox& box) {
    for (auto& held : box.held) delete held.second;
    box.held.clear();
  }

  /// Before anything leaves a handler of a logged actor (an ask, a message to a bounded
  /// mailbox, the end of the handler): the state is committed, then what it told goes out.
  /// When the commit fails, nothing it told goes: it would acknowledge what was not kept.
  void settle(Outbox& box) {
    try {
      commit_state(*box.cell);
    } catch (...) {
      drop_held(box);
      throw;
    }
    release_held(box);
  }

  // --- message processing ----------------------------------------------------------
  void handle_user(Cell& cell, Envelope& env) {
    if (cell.state.load(std::memory_order_acquire) == ActorState::Stopped) {
      if (env.reply) (void)env.reply->set_error(refusal(SendStatus::Stopped, cell.id));
      emit(SystemEvent::Kind::DeadLetter, cell.id, env.message.type);
      return;
    }
    std::string error;
    if (!activate(cell, error)) {
      if (env.reply) (void)env.reply->set_error(std::make_exception_ptr(ActorError(error)));
      fail(cell, error);
      return;
    }
    if (wal) {
      WalRecord record;
      record.seq = seq.fetch_add(1, std::memory_order_relaxed) + 1;
      record.target = cell.id;
      record.message = env.message;
      record.is_ask = env.reply != nullptr;
      wal->append(record);
    }
    ActorContext ctx(self, &cell.id, &cell.rng, &cell);
    // With a log, what the handler tells waits in `box` until its state is committed.
    Outbox box;
    const bool logs = cell.log != nullptr;
    if (logs) {
      box.system = this;
      box.cell = &cell;
      box.outer = tl_outbox;
      tl_outbox = &box;
    }
    try {
      RuntimeValue value = cell.actor->receive(ctx, env.message);
      if (logs) {
        tl_outbox = box.outer;
        settle(box);  // the state is in the log before the reply and the messages go out
      }
      cell.handled.fetch_add(1, std::memory_order_relaxed);
      cell.last_active_ns.store(now_ns(), std::memory_order_relaxed);
      if (env.reply) (void)env.reply->set_value(std::move(value));
      return;
    } catch (const std::exception& e) {
      error = e.what();
      if (env.reply) (void)env.reply->set_error(std::current_exception());
    } catch (...) {
      error = "unknown exception";
      if (env.reply) (void)env.reply->set_error(std::current_exception());
    }
    if (logs) {
      // A handler that failed: what it told goes, as without a store (a failed commit has
      // dropped it already); its state is discarded by the restart.
      tl_outbox = box.outer;
      release_held(box);
    }
    cell.last_active_ns.store(now_ns(), std::memory_order_relaxed);
    fail(cell, error);
  }

  void handle_system(Cell& cell, Envelope& env) {
    switch (env.kind) {
      case Envelope::Kind::User: break;
      case Envelope::Kind::Passivate:
      case Envelope::Kind::IdlePassivate: {
        bool done = false;
        if (cell.actor && !cell.type->options.pinned) {
          bool wanted = true;
          if (env.kind == Envelope::Kind::IdlePassivate) {
            // The actor may have received work since the sweep looked at it.
            const auto idle = now_ns() - cell.last_active_ns.load(std::memory_order_relaxed);
            cell.user.drain();
            wanted = cell.user.local.empty() && idle >= cell.type->options.idle_timeout.count();
          }
          if (wanted) done = passivate_now(cell);
        }
        if (env.reply) (void)env.reply->set_value(RuntimeValue(done));
        break;
      }
      case Envelope::Kind::ChildFailure: {
        // `cell` is the supervisor. Its decision travels back as a message.
        SupervisorDirective decision = SupervisorDirective::Escalate;
        std::string error;
        if (cell.state.load(std::memory_order_acquire) != ActorState::Stopped && activate(cell, error)) {
          try {
            ActorContext ctx(self, &cell.id, &cell.rng, &cell);
            decision = cell.actor->on_child_failure(ctx, env.subject, env.detail);
          } catch (...) {
            decision = SupervisorDirective::Escalate;
          }
        }
        Cell* child = find(env.subject);
        if (child == nullptr) break;
        if (decision == SupervisorDirective::Escalate) {
          escalate(*child, cell.type->options.supervisor, env.detail, env.hops);
        } else {
          decide(*child, decision, env.detail);
        }
        break;
      }
      case Envelope::Kind::Directive:
        cell.suspended = false;
        if (cell.state.load(std::memory_order_acquire) == ActorState::Stopped) break;
        if (env.directive == SupervisorDirective::Restart) {
          restart(cell, env.detail);
        } else {
          stop(cell, env.detail);
        }
        break;
    }
  }

  /// Processes one message of `cell` (system lane first). Consumer only.
  bool process_one(Cell& cell) {
    cell.sys.drain();
    Envelope* env = nullptr;
    if (!cell.sys.local.empty()) {
      env = cell.sys.local.front();
      cell.sys.local.pop_front();
      handle_system(cell, *env);
    } else {
      if (cell.suspended) return false;
      cell.user.drain();
      if (cell.user.local.empty()) return false;
      env = cell.user.local.front();
      cell.user.local.pop_front();
      cell.user_count.fetch_sub(1, std::memory_order_acq_rel);
      handle_user(cell, *env);
    }
    delete env;
    done_one();
    return true;
  }
};

// ---------------------------------------------------------------------------
// ActorSystem
// ---------------------------------------------------------------------------
ActorSystem::ActorSystem(SystemConfig config) : config_(std::move(config)), impl_(std::make_unique<Impl>()) {
  impl_->self = this;
  impl_->deterministic = config_.deterministic;
  impl_->snapshots = config_.snapshots ? config_.snapshots : std::make_shared<InMemorySnapshotStore>();
  impl_->wal = config_.wal;
  impl_->sched_rng.reseed(Rng::mix(config_.seed, 0x5CED5CED5CED5CEDull));
  if (!config_.deterministic) {
    impl_->ring = std::make_unique<RunQueue>(config_.run_queue_capacity);
    const unsigned threads = config_.threads == 0 ? 1u : config_.threads;
    impl_->workers.reserve(threads);
    const bool sweeps = config_.sweep_interval.count() > 0;
    impl_->running.store(threads + (sweeps ? 1u : 0u), std::memory_order_release);
    for (unsigned i = 0; i < threads; ++i) impl_->workers.emplace_back([impl = impl_.get()] { impl->worker_loop(); });
    if (sweeps) impl_->sweeper = std::thread([impl = impl_.get()] { impl->sweeper_loop(); });
  }
}

ActorSystem::~ActorSystem() { shutdown(); }

void ActorSystem::register_virtual_actor(std::string type, ActorFactory factory, ActorOptions options) {
  if (!factory) throw ActorError("the actor type " + type + " needs a factory");
  if (impl_->find_type(type) != nullptr) throw ActorError("the actor type " + type + " is already registered");
  auto* entry = new TypeEntry;
  entry->name = std::move(type);
  entry->factory = std::move(factory);
  entry->options = std::move(options);
  // (Acquire, also when the exchange fails: the entries behind this one are read below,
  // and each was filled in by the thread that put it there.)
  entry->older = impl_->types.load(std::memory_order_acquire);
  while (!impl_->types.compare_exchange_weak(entry->older, entry, std::memory_order_release,
                                             std::memory_order_acquire)) {
  }
  // Another thread may have registered the same name at the same moment.
  // The entry that entered the list first is the type; this one stays in the
  // list unused (find_type never returns it).
  for (const TypeEntry* older = entry->older; older != nullptr; older = older->older) {
    if (older->name == entry->name) throw ActorError("the actor type " + entry->name + " is already registered");
  }
}

bool ActorSystem::has_type(const std::string& type) const { return impl_->find_type(type) != nullptr; }

SendStatus ActorSystem::tell(const ActorId& to, ActorMessage message) {
  Outbox* box = tl_outbox;
  if (box != nullptr && box->system == impl_.get() && !impl_->stopping.load(std::memory_order_acquire)) {
    // A handler of a logged actor: the message waits until the handler's state is committed.
    Cell* cell = impl_->find_or_create(to);
    if (cell != nullptr && cell->state.load(std::memory_order_acquire) != ActorState::Stopped) {
      if (cell->type->options.mailbox_capacity == 0) {
        auto* held = new Envelope;
        held->kind = Envelope::Kind::User;
        held->message = std::move(message);
        box->held.emplace_back(to, held);
        return SendStatus::Accepted;
      }
      impl_->settle(*box);  // a bounded mailbox may make the sender wait: what came before goes first
    }
  }
  auto* env = new Envelope;
  env->kind = Envelope::Kind::User;
  env->message = std::move(message);
  const SendStatus status = impl_->submit(to, env);
  if (status != SendStatus::Accepted) {
    impl_->emit(SystemEvent::Kind::DeadLetter, to, std::string(to_string(status)) + ": " + env->message.type);
    delete env;
  }
  return status;
}

Reply ActorSystem::ask(const ActorId& to, ActorMessage message) {
  Outbox* box = tl_outbox;
  if (box != nullptr && box->system == impl_.get()) impl_->settle(*box);  // the ask acknowledges what came before
  auto* env = new Envelope;
  env->kind = Envelope::Kind::User;
  env->message = std::move(message);
  env->reply = std::make_shared<ReplyCell>();
  Reply reply(env->reply);
  const SendStatus status = impl_->submit(to, env);
  if (status != SendStatus::Accepted) {
    impl_->emit(SystemEvent::Kind::DeadLetter, to, std::string(to_string(status)) + ": " + env->message.type);
    (void)env->reply->set_error(Impl::refusal(status, to));
    delete env;
  }
  return reply;
}

RuntimeValue ActorSystem::await(Reply& reply) { return await(reply, config_.ask_timeout); }

RuntimeValue ActorSystem::await(Reply& reply, std::chrono::nanoseconds timeout) {
  return await_from(reply, nullptr, timeout);
}

RuntimeValue ActorSystem::await(Reply& reply, const ActorId& from) {
  return await_from(reply, &from, config_.ask_timeout);
}

RuntimeValue ActorSystem::await_from(Reply& reply, const ActorId* from, std::chrono::nanoseconds timeout) {
  if (!reply.valid()) throw ActorError("await on a reply that was already taken");
  if (reply.ready()) return reply.get();
  const std::function<bool()> ready = [&reply] { return reply.ready(); };
  Cell* target = from != nullptr ? impl_->find(*from) : nullptr;
  if (config_.deterministic) {
    // The waiting thread is the scheduler (see Impl::step_for).
    while (!ready()) {
      if (!impl_->step_for(target)) {
        throw AskTimeout(impl_->handler_depth > 0 && target != nullptr
                             ? "the reply cannot arrive: " + from->str() +
                                   " cannot run (it is waiting itself - a cycle of asks - or it is stopped)"
                             : "the reply cannot arrive: no actor is runnable (a cycle of asks, or the actor is stopped)");
      }
    }
    return reply.get();
  }
  if (tl_pool_of == impl_.get()) {
    // On a pool thread: see Impl::help_waiting for what may run meanwhile.
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    Backoff backoff;
    while (!ready()) {
      if (std::chrono::steady_clock::now() >= deadline) throw AskTimeout("no reply within the ask timeout");
      if (impl_->help_waiting(target, ready)) {
        backoff.reset();
      } else {
        backoff.pause();
      }
    }
    return reply.get();
  }
  // Outside the pool: this thread spins on the reply's own word until it is answered.
  if (!reply.wait_for(timeout)) throw AskTimeout("no reply within the ask timeout");
  return reply.get();
}

RuntimeValue ActorSystem::ask_sync(const ActorId& to, ActorMessage message) {
  Reply reply = ask(to, std::move(message));
  return await(reply, to);
}

Reply ActorSystem::passivate(const ActorId& id) {
  Cell* cell = impl_->stopping.load(std::memory_order_acquire) ? nullptr : impl_->find(id);
  if (cell == nullptr) return Reply::of(RuntimeValue(false));
  auto* env = new Envelope;
  env->kind = Envelope::Kind::Passivate;
  env->reply = std::make_shared<ReplyCell>();
  Reply reply(env->reply);
  impl_->push_system(cell, env);
  return reply;
}

std::size_t ActorSystem::sweep_idle() {
  if (impl_->stopping.load(std::memory_order_acquire)) return 0;
  const std::int64_t now = impl_->now_ns();
  const std::vector<Cell*> idle = impl_->cells_in_order([now](const Cell& cell) {
    const ActorOptions& options = cell.type->options;
    if (options.idle_timeout.count() <= 0 || options.pinned) return false;
    if (cell.state.load(std::memory_order_acquire) != ActorState::Active) return false;
    if (cell.user_count.load(std::memory_order_acquire) != 0) return false;
    return now - cell.last_active_ns.load(std::memory_order_relaxed) >= options.idle_timeout.count();
  });
  for (Cell* cell : idle) {
    auto* env = new Envelope;
    env->kind = Envelope::Kind::IdlePassivate;
    impl_->push_system(cell, env);
  }
  return idle.size();
}

void ActorSystem::advance_time(std::chrono::nanoseconds delta) {
  impl_->clock_offset_ns.fetch_add(delta.count(), std::memory_order_relaxed);
}

std::chrono::nanoseconds ActorSystem::now() const { return std::chrono::nanoseconds(impl_->now_ns()); }

void ActorSystem::run_until_idle() {
  if (config_.deterministic) {
    while (impl_->step()) {
    }
    return;
  }
  for (;;) {
    const std::uint32_t seen = impl_->idle.seen();
    if (impl_->pending.load(std::memory_order_acquire) == 0 || impl_->stopping.load(std::memory_order_acquire)) return;
    impl_->idle.wait(seen);
  }
}

bool ActorSystem::step() {
  if (!config_.deterministic) throw ActorError("step() is only available in deterministic mode");
  return impl_->step();
}

bool ActorSystem::is_active(const ActorId& id) const {
  const Cell* cell = impl_->find(id);
  return cell != nullptr && cell->state.load(std::memory_order_acquire) == ActorState::Active;
}

ActorStats ActorSystem::stats(const ActorId& id) const {
  ActorStats stats;
  const Cell* cell = impl_->find(id);
  if (cell == nullptr) return stats;
  stats.state = cell->state.load(std::memory_order_acquire);
  stats.activations = cell->activations.load(std::memory_order_relaxed);
  stats.passivations = cell->passivations.load(std::memory_order_relaxed);
  stats.restarts = cell->restarts.load(std::memory_order_relaxed);
  stats.failures = cell->failures.load(std::memory_order_relaxed);
  stats.handled = cell->handled.load(std::memory_order_relaxed);
  stats.mailbox = cell->user_count.load(std::memory_order_acquire);
  return stats;
}

std::vector<ActorId> ActorSystem::known_actors() const {
  std::vector<ActorId> ids;
  ids.reserve(impl_->cells.size());
  impl_->cells.each([&ids](const Cell& cell) { ids.push_back(cell.id); });
  std::sort(ids.begin(), ids.end());
  return ids;
}

std::vector<RootFailure> ActorSystem::root_failures() const {
  std::vector<RootFailure> out;
  for (const FailureNode* node = impl_->failures.load(std::memory_order_acquire); node != nullptr;
       node = node->older) {
    out.push_back(node->failure);
  }
  std::reverse(out.begin(), out.end());  // in the order they happened
  return out;
}

void ActorSystem::set_event_hook(std::function<void(const SystemEvent&)> hook) { impl_->hook = std::move(hook); }

std::uint64_t ActorSystem::next_seq() noexcept { return impl_->seq.fetch_add(1, std::memory_order_relaxed) + 1; }

void ActorSystem::replay(const std::vector<WalRecord>& records) {
  for (const WalRecord& record : records) {
    if (record.is_ask) {
      Reply reply = ask(record.target, record.message);
      try {
        (void)await(reply);
      } catch (const std::exception&) {
        // The original ask failed the same way; supervision has run again.
      }
    } else {
      (void)tell(record.target, record.message);
    }
    run_until_idle();
  }
}

std::vector<RootFailure> ActorSystem::shutdown() {
  std::vector<RootFailure> unsaved;
  if (impl_->shut.exchange(true, std::memory_order_acq_rel)) return unsaved;
  impl_->stopping.store(true, std::memory_order_release);
  impl_->wake.raise();
  // No join: spin until every thread of the pool has said it left (its last step), then
  // let the threads end on their own.
  Backoff backoff;
  while (impl_->running.load(std::memory_order_acquire) != 0) backoff.pause();
  for (std::thread& worker : impl_->workers) {
    if (worker.joinable()) worker.detach();
  }
  if (impl_->sweeper.joinable()) impl_->sweeper.detach();

  // Single-threaded from here on.
  const std::exception_ptr down = std::make_exception_ptr(ActorStopped("the actor system was shut down"));
  for (Cell* cell : impl_->cells_in_order([](const Cell&) { return true; })) {
    for (Lane* lane : {&cell->sys, &cell->user}) {
      lane->drain();
      for (Envelope* env : lane->local) {
        if (env->reply) (void)env->reply->set_error(down);
        delete env;
      }
      lane->local.clear();
    }
    cell->user_count.store(0, std::memory_order_release);
    if (cell->actor) {
      try {
        ActorContext ctx(this, &cell->id, &cell->rng, cell);
        cell->actor->on_passivate(ctx);
        if (cell->log != nullptr) {
          impl_->commit_state(*cell);
          cell->log->snapshot(cell->id, true);
        } else {
          impl_->snapshots->save(cell->id, cell->actor->snapshot());
        }
        cell->passivations.fetch_add(1, std::memory_order_relaxed);
        impl_->emit(SystemEvent::Kind::Passivated, cell->id, "shutdown");
      } catch (const std::exception& e) {
        // Nothing can supervise during shutdown: the state is dropped, and the caller told.
        unsaved.push_back(RootFailure{cell->id, e.what()});
      } catch (...) {
        unsaved.push_back(RootFailure{cell->id, "unknown exception"});
      }
      cell->actor.reset();
      cell->logged.reset();
      cell->state.store(ActorState::Passive, std::memory_order_release);
    }
  }
  try {
    impl_->snapshots->close();
  } catch (const std::exception& e) {
    unsaved.push_back(RootFailure{ActorId{"store", "close"}, e.what()});
  }
  impl_->runnable.clear();
  impl_->pending.store(0, std::memory_order_release);
  impl_->idle.raise();
  return unsaved;
}

void ActorContext::checkpoint() {
  auto* cell = static_cast<Cell*>(cell_);
  if (cell == nullptr || !cell->actor) return;
  if (cell->log != nullptr) {
    system_->impl_->commit_state(*cell);
    cell->log->snapshot(cell->id, false);
    return;
  }
  system_->impl_->snapshots->save(cell->id, cell->actor->snapshot());
}

}  // namespace conforma
