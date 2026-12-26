// Conforma - the file a space is saved in: records, each with a checksum, appended.
//
//   header   "CFSPACE" 0x00, version (u32), 0 (u32)
//   record   type (u8), length (u32), payload (length bytes), CRC-32 of the three (u32)
//
// Integers are little-endian, floats the 8 bytes of an IEEE double (bit for bit, so a
// loaded space computes the same digits). No JSON and no text format.
//
// A save writes records and ends them with a COMMIT. The first save of a space to a file
// writes everything into <path>.part and renames it over <path> (one step within a file
// system: a reader sees the old file or the new one). Later saves to the same file append
// only what changed, then a COMMIT. A space can also be saved into bytes in memory, and loaded
// from them: the same header and records, always a whole save, ending with a COMMIT. A load
// applies every record up to the last COMMIT:
// records after it (a save cut short) are not part of the space. A record that runs past
// the end of the file, or a last record whose checksum is wrong, is such a cut; a wrong
// checksum anywhere else is damage, and the load fails.
//
// Records, in the order a full save writes them:
//   SETTINGS  the space's settings (dim, model, kappa, metric, the index's parameters)
//   NODE      one entry: id, label, level, removed?, radius, tags, vector, links per layer
//   LINKS     an entry's links per layer (an append, when only they changed)
//   META      an entry's removed flag, radius and tags (an append, when only they changed)
//   TAGS      tag names first used since the last save, with their ids
//   STATE     entry point, top layer, counts, the Rng's state
//   FIELD     the conformal field: omega0, zoom, the anchors
//   NAMES     the directory: names added (label, name) and removed (label)
//   COORD     the next label the directory hands out
//   GRADE     an entry of a space with channels: its grade, its shape (a pair's ends, a
//             circle's plane, the points it was made from) and what it meets; after its NODE,
//             or alone when only what it meets changed
//   CHANNELS  each channel's entry point and top layer (a space with channels; after STATE)
//   EDGES     edges made or removed: from, to, tag, removed? (all of them in a full save;
//             those since the last save in an append, in the order they were made). An edge
//             0 to 0, tag 0, flag 2 clears every edge before it; an append writes it, then all
//             the edges, when a memory limit let the list of changes go
//   COMMIT    a token: the save is complete
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace conforma::spacefile {

inline constexpr char kMagic[8] = {'C', 'F', 'S', 'P', 'A', 'C', 'E', '\0'};
inline constexpr std::uint32_t kVersion = 1;
inline constexpr std::size_t kHeaderBytes = 16;
/// The bytes of a record around its payload: type, length, checksum.
inline constexpr std::size_t kFrameBytes = 9;
/// No record is longer than this (a node of 2^20 coordinates fits); a longer length is damage.
inline constexpr std::uint32_t kMaxRecord = 64u << 20;

enum Record : std::uint8_t {
  kSettings = 1,
  kNode = 2,
  kLinks = 3,
  kMeta = 4,
  kTags = 5,
  kState = 6,
  kField = 7,
  kNames = 8,
  kCoord = 9,
  kCommit = 10,
  kGrade = 11,
  kChannels = 12,
  kEdges = 13,
};
/// The bytes of a COMMIT record, frame included: a save's last record.
inline constexpr std::size_t kCommitBytes = kFrameBytes + 8;

/// CRC-32 (IEEE 802.3, reflected, as zlib computes it), continued from `crc`.
std::uint32_t crc32(const std::uint8_t* data, std::size_t n, std::uint32_t crc = 0) noexcept;

/// A payload being written.
class Out {
 public:
  void u8(std::uint8_t x) { b_.push_back(x); }
  void u32(std::uint32_t x);
  void u64(std::uint64_t x);
  void i32(std::int32_t x) { u32(static_cast<std::uint32_t>(x)); }
  void f64(double x);
  void str(std::string_view s);
  /// Writes x over the four bytes at `at` (a count known only after what follows it).
  void patch_u32(std::size_t at, std::uint32_t x);
  const std::vector<std::uint8_t>& bytes() const noexcept { return b_; }
  std::size_t size() const noexcept { return b_.size(); }
  void clear() noexcept { b_.clear(); }

 private:
  std::vector<std::uint8_t> b_;
};

/// A payload being read. Reading past its end throws std::runtime_error.
class In {
 public:
  In(const std::uint8_t* data, std::size_t n) : p_(data), n_(n) {}
  std::uint8_t u8();
  std::uint32_t u32();
  std::uint64_t u64();
  std::int32_t i32() { return static_cast<std::int32_t>(u32()); }
  double f64();
  std::string str();
  bool done() const noexcept { return at_ == n_; }
  std::size_t left() const noexcept { return n_ - at_; }

 private:
  void need(std::size_t k) const;
  const std::uint8_t* p_;
  std::size_t n_;
  std::size_t at_ = 0;
};

/// Appends records to a file, or to bytes in memory. Every write is checked; the first failure
/// is kept in why().
class Writer {
 public:
  Writer() = default;
  ~Writer();
  Writer(const Writer&) = delete;
  Writer& operator=(const Writer&) = delete;

  /// Opens `path` to append to (it must exist) or, with `fresh`, empties or creates it and
  /// writes the header.
  bool open(const std::string& path, bool fresh);
  /// Writes into memory instead of a file: the header first, with `header`; take() hands the
  /// bytes over.
  void open_memory(bool header);
  /// The bytes written in memory, which the writer no longer holds.
  std::vector<std::uint8_t> take() noexcept { return std::move(mem_); }
  bool record(std::uint8_t type, const Out& payload);
  /// Flushes the file (and with `sync` makes the device hold it), then closes it.
  bool close(bool sync);
  bool ok() const noexcept { return why_.empty(); }
  const std::string& why() const noexcept { return why_; }
  std::uint64_t written() const noexcept { return written_; }

 private:
  bool fail(const std::string& what);
  std::FILE* f_ = nullptr;
  bool memory_ = false;
  std::vector<std::uint8_t> mem_;
  std::string path_;
  std::string why_;
  std::uint64_t written_ = 0;
};

/// Reads the records of a file one at a time: one payload in memory, never the file. Or the
/// records of bytes in memory, which the reader does not own: they must outlive it.
class Reader {
 public:
  enum class Next { Record, End, Cut, Damaged };
  Reader() = default;
  ~Reader();
  Reader(const Reader&) = delete;
  Reader& operator=(const Reader&) = delete;

  /// Opens the file and checks its header: `magic` and `version` (a space's by default;
  /// the actors' store has its own), `what` names the kind of file in `why`.
  bool open(const std::string& path, std::string& why, const char* magic = kMagic, std::uint32_t version = kVersion,
            const char* what = "a saved space");
  /// Reads the `n` bytes at `data` instead of a file: a space saved into memory. `why` names
  /// them "the data".
  bool open_memory(const std::uint8_t* data, std::size_t n, std::string& why);
  /// The next record: its type and payload (reusing the buffer). End at the end of the
  /// file; Cut for a record that runs past the end or a last record with a wrong checksum;
  /// Damaged for a wrong checksum or length before the last record.
  Next next(std::uint8_t& type, std::vector<std::uint8_t>& payload);
  /// The offset of the next record (after the one just read).
  std::uint64_t offset() const noexcept { return at_; }
  std::uint64_t size() const noexcept { return size_; }

 private:
  /// The `n` bytes at offset `at` (the next ones, in a file), into `to`.
  bool get(std::uint8_t* to, std::size_t n, std::uint64_t at);
  std::FILE* f_ = nullptr;
  const std::uint8_t* mem_ = nullptr;
  std::uint64_t at_ = 0;
  std::uint64_t size_ = 0;
};

/// What a scan of a file found: where the last COMMIT ends, and its token.
struct Scan {
  std::uint64_t limit = 0;   ///< the offset just after the last COMMIT (0: none)
  std::uint64_t token = 0;   ///< that COMMIT's token
  std::uint64_t size = 0;    ///< the file's size
  std::uint64_t records = 0; ///< records up to the limit
};
/// Reads the whole file once, record by record, checking each. Returns false with the reason
/// when it is not a space file, is damaged, or holds no COMMIT.
bool scan(const std::string& path, Scan& out, std::string& why);
/// The same for the `n` bytes at `data`: a space saved into memory.
bool scan(const std::uint8_t* data, std::size_t n, Scan& out, std::string& why);

/// True when the file at `path` is `size` bytes long and ends with a COMMIT of `token`:
/// the file a save left, unchanged since, so the next save can append to it.
bool ends_with_commit(const std::string& path, std::uint64_t size, std::uint64_t token);

}  // namespace conforma::spacefile
