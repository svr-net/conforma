#include "conforma/space_file.hpp"

#include <array>
#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace conforma::spacefile {

namespace {

constexpr std::array<std::uint32_t, 256> make_table() {
  std::array<std::uint32_t, 256> t{};
  for (std::uint32_t i = 0; i < 256; ++i) {
    std::uint32_t c = i;
    for (int k = 0; k < 8; ++k) c = (c & 1u) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    t[i] = c;
  }
  return t;
}
constexpr std::array<std::uint32_t, 256> kTable = make_table();

std::uint32_t le32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) | static_cast<std::uint32_t>(p[1]) << 8 | static_cast<std::uint32_t>(p[2]) << 16 |
         static_cast<std::uint32_t>(p[3]) << 24;
}

std::uint64_t le64(const std::uint8_t* p) noexcept {
  return static_cast<std::uint64_t>(le32(p)) | static_cast<std::uint64_t>(le32(p + 4)) << 32;
}

void put32(std::uint8_t* p, std::uint32_t x) noexcept {
  for (int i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>(x >> (8 * i));
}

std::string os_reason() { return errno != 0 ? std::string(": ") + std::strerror(errno) : std::string(); }

}  // namespace

std::uint32_t crc32(const std::uint8_t* data, std::size_t n, std::uint32_t crc) noexcept {
  crc = ~crc;
  for (std::size_t i = 0; i < n; ++i) crc = kTable[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
  return ~crc;
}

// --- Out / In ------------------------------------------------------------------------------
void Out::u32(std::uint32_t x) {
  for (int i = 0; i < 4; ++i) b_.push_back(static_cast<std::uint8_t>(x >> (8 * i)));
}

void Out::u64(std::uint64_t x) {
  for (int i = 0; i < 8; ++i) b_.push_back(static_cast<std::uint8_t>(x >> (8 * i)));
}

void Out::f64(double x) {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &x, sizeof bits);
  u64(bits);
}

void Out::patch_u32(std::size_t at, std::uint32_t x) {
  for (int i = 0; i < 4; ++i) b_.at(at + static_cast<std::size_t>(i)) = static_cast<std::uint8_t>(x >> (8 * i));
}

void Out::str(const std::string& s) {
  u32(static_cast<std::uint32_t>(s.size()));
  b_.insert(b_.end(), s.begin(), s.end());
}

void In::need(std::size_t k) const {
  if (n_ - at_ < k) throw std::runtime_error("a record is shorter than its contents");
}

std::uint8_t In::u8() {
  need(1);
  return p_[at_++];
}

std::uint32_t In::u32() {
  need(4);
  const std::uint32_t x = le32(p_ + at_);
  at_ += 4;
  return x;
}

std::uint64_t In::u64() {
  need(8);
  const std::uint64_t x = le64(p_ + at_);
  at_ += 8;
  return x;
}

double In::f64() {
  const std::uint64_t bits = u64();
  double x = 0.0;
  std::memcpy(&x, &bits, sizeof x);
  return x;
}

std::string In::str() {
  const std::uint32_t n = u32();
  need(n);
  std::string s(reinterpret_cast<const char*>(p_ + at_), n);
  at_ += n;
  return s;
}

// --- Writer --------------------------------------------------------------------------------
Writer::~Writer() {
  if (f_ != nullptr) std::fclose(f_);
}

bool Writer::fail(const std::string& what) {
  if (why_.empty()) why_ = what + os_reason();
  return false;
}

bool Writer::open(const std::string& path, bool fresh) {
  path_ = path;
  errno = 0;
  f_ = std::fopen(path.c_str(), fresh ? "wb" : "r+b");
  if (f_ == nullptr) return fail("cannot " + std::string(fresh ? "create " : "open ") + path);
  if (!fresh && ::fseeko(f_, 0, SEEK_END) != 0) return fail("cannot write " + path);
  if (fresh) {
    std::uint8_t header[kHeaderBytes] = {};
    std::memcpy(header, kMagic, sizeof kMagic);
    put32(header + 8, kVersion);
    errno = 0;
    if (std::fwrite(header, 1, sizeof header, f_) != sizeof header) return fail("cannot write " + path);
    written_ += sizeof header;
  }
  return true;
}

void Writer::open_memory(bool header) {
  memory_ = true;
  path_ = "memory";
  mem_.clear();
  if (header) {
    mem_.resize(kHeaderBytes);
    std::memcpy(mem_.data(), kMagic, sizeof kMagic);
    put32(mem_.data() + 8, kVersion);
    written_ += kHeaderBytes;
  }
}

bool Writer::record(std::uint8_t type, const Out& payload) {
  if ((f_ == nullptr && !memory_) || !why_.empty()) return false;
  const std::vector<std::uint8_t>& p = payload.bytes();
  if (p.size() > kMaxRecord) return fail("a record of " + std::to_string(p.size()) + " bytes is too long for " + path_);
  std::uint8_t head[5];
  head[0] = type;
  put32(head + 1, static_cast<std::uint32_t>(p.size()));
  std::uint8_t tail[4];
  put32(tail, crc32(p.data(), p.size(), crc32(head, sizeof head)));
  if (memory_) {
    mem_.insert(mem_.end(), head, head + sizeof head);
    mem_.insert(mem_.end(), p.begin(), p.end());
    mem_.insert(mem_.end(), tail, tail + sizeof tail);
    written_ += sizeof head + p.size() + sizeof tail;
    return true;
  }
  errno = 0;
  if (std::fwrite(head, 1, sizeof head, f_) != sizeof head || (!p.empty() && std::fwrite(p.data(), 1, p.size(), f_) != p.size()) ||
      std::fwrite(tail, 1, sizeof tail, f_) != sizeof tail) {
    return fail("cannot write " + path_);
  }
  written_ += sizeof head + p.size() + sizeof tail;
  return true;
}

bool Writer::close(bool sync) {
  if (f_ == nullptr) return why_.empty();
  errno = 0;
  bool ok = std::fflush(f_) == 0 && (!sync || ::fsync(fileno(f_)) == 0);
  if (!ok) fail("cannot write " + path_);
  errno = 0;
  if (std::fclose(f_) != 0 && ok) {
    // GCOVR_EXCL_START: reached only when the system fails to close a file it has flushed
    ok = false;
    fail("cannot finish writing " + path_);
    // GCOVR_EXCL_STOP
  }
  f_ = nullptr;
  return ok && why_.empty();
}

// --- Reader --------------------------------------------------------------------------------
Reader::~Reader() {
  if (f_ != nullptr) std::fclose(f_);
}

bool Reader::open(const std::string& path, std::string& why, const char* magic, std::uint32_t version, const char* what) {
  errno = 0;
  f_ = std::fopen(path.c_str(), "rb");
  if (f_ == nullptr) {
    why = "cannot open " + path + os_reason();
    return false;
  }
  struct stat st {};
  if (::fstat(fileno(f_), &st) != 0) {
    // GCOVR_EXCL_START: reached only when the system cannot describe a file it has just opened
    why = "cannot look at " + path + os_reason();
    return false;
    // GCOVR_EXCL_STOP
  }
  size_ = static_cast<std::uint64_t>(st.st_size);
  std::uint8_t header[kHeaderBytes];
  if (std::fread(header, 1, sizeof header, f_) != sizeof header || std::memcmp(header, magic, sizeof kMagic) != 0) {
    why = path + " is not " + what;
    return false;
  }
  if (le32(header + 8) != version) {
    why = path + " is " + what + " of version " + std::to_string(le32(header + 8)) + "; this build reads version " +
          std::to_string(version);
    return false;
  }
  at_ = kHeaderBytes;
  return true;
}

bool Reader::open_memory(const std::uint8_t* data, std::size_t n, std::string& why) {
  if (n < kHeaderBytes || std::memcmp(data, kMagic, sizeof kMagic) != 0) {
    why = "the data is not a saved space";
    return false;
  }
  if (le32(data + 8) != kVersion) {
    why = "the data is a saved space of version " + std::to_string(le32(data + 8)) + "; this build reads version " +
          std::to_string(kVersion);
    return false;
  }
  mem_ = data;
  size_ = n;
  at_ = kHeaderBytes;
  return true;
}

bool Reader::get(std::uint8_t* to, std::size_t n, std::uint64_t at) {
  if (mem_ != nullptr) {  // the caller has checked that the record lies within the bytes
    std::memcpy(to, mem_ + at, n);
    return true;
  }
  return std::fread(to, 1, n, f_) == n;
}

Reader::Next Reader::next(std::uint8_t& type, std::vector<std::uint8_t>& payload) {
  if (at_ == size_) return Next::End;
  if (size_ - at_ < kFrameBytes) return Next::Cut;
  std::uint8_t head[5];
  if (!get(head, sizeof head, at_)) return Next::Cut;
  const std::uint32_t n = le32(head + 1);
  if (n > kMaxRecord) return size_ - at_ <= kFrameBytes + 8 ? Next::Cut : Next::Damaged;
  if (size_ - at_ < kFrameBytes + static_cast<std::uint64_t>(n)) return Next::Cut;
  payload.resize(n);
  std::uint8_t tail[4];
  if ((n > 0 && !get(payload.data(), n, at_ + 5)) || !get(tail, sizeof tail, at_ + 5 + n)) return Next::Cut;
  const bool last = at_ + kFrameBytes + n == size_;
  if (crc32(payload.data(), n, crc32(head, sizeof head)) != le32(tail)) return last ? Next::Cut : Next::Damaged;
  type = head[0];
  at_ += kFrameBytes + n;
  return Next::Record;
}

namespace {

// Checks every record `in` reads; `path` names what it reads in `why`.
bool scan_records(Reader& in, const std::string& path, Scan& out, std::string& why) {
  out = Scan{};
  out.size = in.size();
  std::uint8_t type = 0;
  std::vector<std::uint8_t> payload;
  std::uint64_t records = 0;
  for (;;) {
    const std::uint64_t at = in.offset();
    const Reader::Next next = in.next(type, payload);
    if (next == Reader::Next::End || next == Reader::Next::Cut) break;
    if (next == Reader::Next::Damaged) {
      why = path + " is damaged: the record at byte " + std::to_string(at) + " does not match its checksum";
      return false;
    }
    ++records;
    if (type == kCommit) {
      if (payload.size() != 8) {
        why = path + " is damaged: the commit at byte " + std::to_string(at) + " has the wrong length";
        return false;
      }
      out.limit = in.offset();
      out.token = le64(payload.data());
      out.records = records;
    }
  }
  if (out.limit == 0) {
    why = path + " holds no complete save";
    return false;
  }
  return true;
}

}  // namespace

bool scan(const std::string& path, Scan& out, std::string& why) {
  Reader in;
  return in.open(path, why) && scan_records(in, path, out, why);
}

bool scan(const std::uint8_t* data, std::size_t n, Scan& out, std::string& why) {
  Reader in;
  return in.open_memory(data, n, why) && scan_records(in, "the data", out, why);
}

bool ends_with_commit(const std::string& path, std::uint64_t size, std::uint64_t token) {
  struct stat st {};
  if (::stat(path.c_str(), &st) != 0 || static_cast<std::uint64_t>(st.st_size) != size || size < kHeaderBytes + kCommitBytes) {
    return false;
  }
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (f == nullptr) return false;
  std::uint8_t last[kCommitBytes];
  const bool read = ::fseeko(f, static_cast<off_t>(size - kCommitBytes), SEEK_SET) == 0 &&
                    std::fread(last, 1, sizeof last, f) == sizeof last;
  std::fclose(f);
  if (!read || last[0] != kCommit || le32(last + 1) != 8) return false;
  if (crc32(last + 5, 8, crc32(last, 5)) != le32(last + 13)) return false;
  return le64(last + 5) == token;
}

}  // namespace conforma::spacefile
