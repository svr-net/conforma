// The log of actor state (StateLog in src/actor.cpp): a store with no log, a snapshot of the
// first form and of another version, a record that only adds a field, a damaged record whose
// checksum holds, records longer than a buffer or than a record may be, the ways a log stops
// being writable (a full device, a file size limit, a log that cannot be removed or created),
// a store that cannot be closed, and many threads at once. Root in docker can write any
// file, so a refusing file is played by /dev/full, by a directory where a file goes, and by
// the limit of the size of files (RLIMIT_FSIZE, with SIGXFSZ ignored while it holds).
#include <sys/resource.h>
#include <unistd.h>

#include <atomic>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "conforma/actor.hpp"
#include "conforma/space_file.hpp"
#include "test_framework.hpp"

using namespace conforma;
namespace fs = std::filesystem;

namespace {

fs::path store_dir(const std::string& name) {
  const fs::path dir = fs::temp_directory_path() / ("conforma-cov-d-log-" + name + "-" + std::to_string(::getpid()));
  fs::remove_all(dir);
  return dir;
}

const std::vector<StateField>& fields() {
  static const std::vector<StateField> f{{"count", "Int", 11}, {"name", "String", 22}};
  return f;
}

std::shared_ptr<const std::vector<std::string>> both(std::int64_t count, const std::string& name) {
  const RuntimeValue c(count);
  const RuntimeValue n(name);
  return std::make_shared<const std::vector<std::string>>(state_entries(fields(), {&c, &n}));
}

std::shared_ptr<const std::vector<std::string>> count_only(std::int64_t count) {
  const RuntimeValue c(count);
  const std::vector<StateField> one{fields()[0]};
  return std::make_shared<const std::vector<std::string>>(state_entries(one, {&c}));
}

std::pair<std::int64_t, std::string> read_back(StateLog& log, const ActorId& id) {
  const std::optional<std::string> bytes = log.load(id);
  if (!bytes) return {-1, ""};
  const auto values = load_state(*bytes, fields(), id.type);
  return {values[0] ? values[0]->as<std::int64_t>() : -1, values[1] ? values[1]->as<std::string>() : ""};
}

template <class F>
std::string thrown(F&& f) {
  try {
    f();
  } catch (const std::exception& e) {
    return e.what();
  }
  return "nothing";
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

/// A file of the store: header, then records with their frames.
std::string header(const char* magic, std::uint32_t version) {
  std::string h(spacefile::kHeaderBytes, '\0');
  for (int i = 0; i < 8; ++i) h[static_cast<std::size_t>(i)] = magic[i];
  for (int i = 0; i < 4; ++i) h[8 + static_cast<std::size_t>(i)] = static_cast<char>(version >> (8 * i));
  return h;
}

std::string record(std::uint8_t type, const std::string& payload) {
  std::string r(5, '\0');
  r[0] = static_cast<char>(type);
  for (int i = 0; i < 4; ++i) r[1 + static_cast<std::size_t>(i)] = static_cast<char>(payload.size() >> (8 * i));
  r += payload;
  const auto* p = reinterpret_cast<const std::uint8_t*>(r.data());
  const std::uint32_t crc = spacefile::crc32(p + 5, payload.size(), spacefile::crc32(p, 5));
  for (int i = 0; i < 4; ++i) r.push_back(static_cast<char>(crc >> (8 * i)));
  return r;
}

void write_file(const fs::path& path, const std::string& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << bytes;
}

/// While it lives, a file may grow to `bytes` at most; writes past that fail (EFBIG).
class FileSizeLimit {
 public:
  explicit FileSizeLimit(rlim_t bytes) {
    old_signal_ = std::signal(SIGXFSZ, SIG_IGN);
    ::getrlimit(RLIMIT_FSIZE, &old_);
    rlimit limit = old_;
    limit.rlim_cur = bytes;
    ::setrlimit(RLIMIT_FSIZE, &limit);
  }
  ~FileSizeLimit() {
    ::setrlimit(RLIMIT_FSIZE, &old_);
    std::signal(SIGXFSZ, old_signal_);
  }
  FileSizeLimit(const FileSizeLimit&) = delete;
  FileSizeLimit& operator=(const FileSizeLimit&) = delete;

 private:
  rlimit old_{};
  void (*old_signal_)(int) = nullptr;
};

}  // namespace

TEST(cov_d_actor_log, a_store_with_no_log_writes_its_files_and_erases_them) {
  const fs::path dir = store_dir("none");
  const ActorId a{"A", "one"};
  {
    StateLogOptions options;
    options.durability = Durability::None;
    StateLog log(dir.string(), options);
    CHECK(log.options().durability == Durability::None);
    CHECK(log.log_for(a) == nullptr);
    CHECK(has(log.log_path(3), "log-00000003.wal"));
    log.append_fields(a, both(4, "x"), {0, 1});
    CHECK(read_back(log, a) == std::make_pair(std::int64_t{4}, std::string("x")));
    log.erase(a);
    CHECK(!fs::exists(log.snapshot_path(a)));
    log.append_fields(a, both(5, "y"), {0, 1});
    log.close();  // no log: the changed state goes to its file
    CHECK(fs::exists(log.snapshot_path(a)));
  }
  StateLog again(dir.string());
  CHECK(read_back(again, a) == std::make_pair(std::int64_t{5}, std::string("y")));
  // save: the whole state, straight to the file.
  const ActorId b{"B", "two"};
  const RuntimeValue c(std::int64_t{9});
  const RuntimeValue n(std::string("z"));
  again.save(b, save_state(fields(), {&c, &n}));
  CHECK(fs::exists(again.snapshot_path(b)));
  CHECK(read_back(again, b) == std::make_pair(std::int64_t{9}, std::string("z")));
  again.close();
  fs::remove_all(dir);
}

TEST(cov_d_actor_log, snapshots_of_the_first_form_and_of_another_version) {
  const fs::path dir = store_dir("forms");
  fs::create_directories(dir);
  const ActorId old{"Old", "o"};
  const ActorId empty{"Old", "e"};
  const ActorId newer{"New", "n"};
  {
    StateLog probe(dir.string());
    // The form of 0.7.0: the stored state alone, no header.
    const RuntimeValue c(std::int64_t{3});
    const RuntimeValue n(std::string("old"));
    write_file(probe.snapshot_path(old), save_state(fields(), {&c, &n}));
    write_file(probe.snapshot_path(empty), "");
    // A snapshot of a version this build does not read.
    write_file(probe.snapshot_path(newer), header("CFSTATE", 2));
    CHECK(read_back(probe, old) == std::make_pair(std::int64_t{3}, std::string("old")));
    CHECK(read_back(probe, empty) == std::make_pair(std::int64_t{-1}, std::string()));
    CHECK(has(thrown([&] { (void)probe.load(newer); }), "version"));
    fs::remove(probe.snapshot_path(newer));
    // A snapshot whose head record is missing, and one whose field is.
    const ActorId headless{"New", "h"};
    write_file(probe.snapshot_path(headless), header("CFSTATE", 1));
    CHECK(has(thrown([&] { (void)probe.load(headless); }), "is damaged: no head record"));
    std::string head(12, '\0');
    head[8] = 1;  // the record number 0, then one field
    const ActorId fieldless{"New", "f"};
    write_file(probe.snapshot_path(fieldless), header("CFSTATE", 1) + record(1, head));
    CHECK(has(thrown([&] { (void)probe.load(fieldless); }), "is damaged: a field is missing"));
    fs::remove(probe.snapshot_path(headless));
    fs::remove(probe.snapshot_path(fieldless));
    probe.close();
  }
  fs::remove_all(dir);
}

TEST(cov_d_actor_log, a_record_that_adds_a_field_and_a_record_that_does_not_read) {
  const fs::path dir = store_dir("merge");
  const ActorId a{"A", "one"};
  {
    StateLog log(dir.string());
    log.append_fields(a, count_only(1), {0});    // the whole state of one field
    log.append_fields(a, both(1, "added"), {1});  // FIELDS: a field the state did not have
    const fs::path copy = store_dir("merge-killed");
    fs::copy(dir, copy, fs::copy_options::recursive);
    {
      StateLog recovered(copy.string());
      CHECK(read_back(recovered, a) == std::make_pair(std::int64_t{1}, std::string("added")));
    }
    fs::remove_all(copy);
  }
  fs::remove_all(dir);
  // A record whose checksum holds but whose payload ends too soon.
  const fs::path bad = store_dir("short");
  fs::create_directories(bad);
  write_file(bad / "log-00000001.wal", header("CFSTLOG", 1) + record(1, "ab"));
  CHECK(has(thrown([&] { StateLog log(bad.string()); }), "is damaged: the record at byte 16: "));
  fs::remove_all(bad);
}

TEST(cov_d_actor_log, records_longer_than_a_buffer_and_than_a_record_may_be) {
  const fs::path dir = store_dir("large");
  const ActorId a{"A", "one"};
  {
    StateLogOptions options;
    options.buffer_bytes = 4096;
    options.log_bytes = 8192;  // the large record starts a new log
    StateLog log(dir.string(), options);
    log.append_fields(a, both(1, std::string(10000, 'n')), {0, 1});
    log.append_fields(a, both(2, std::string(10000, 'm')), {0, 1});
    CHECK(read_back(log, a).first == 2);
    CHECK(log.stats().checkpoints >= 1);
    const std::string huge(spacefile::kMaxRecord + 1, 'h');
    CHECK(has(thrown([&] { log.append_fields(a, both(3, huge), {1}); }), "is longer than a record of the store may be"));
    log.close();
  }
  StateLog again(dir.string());
  CHECK(read_back(again, a).first == 2);
  again.close();
  fs::remove_all(dir);
}

TEST(cov_d_actor_log, a_log_that_cannot_be_started_breaks_the_store) {
  const fs::path dir = store_dir("full");
  const ActorId a{"A", "one"};
  {
    StateLogOptions options;
    options.log_bytes = 64;  // every write starts a new log
    StateLog log(dir.string(), options);
    // The next log is a full device: its header cannot be written.
    fs::create_symlink("/dev/full", log.log_path(2));
    CHECK(has(thrown([&] { log.append_fields(a, both(1, "x"), {0, 1}); }), "cannot write the log"));
    CHECK(has(thrown([&] { log.append_fields(a, both(2, "x"), {0}); }), "the log of the store cannot be written"));
    CHECK(has(thrown([&] { log.erase(a); }), "the log of the store cannot be written"));
    log.close();  // broken: nothing more is written
  }
  fs::remove_all(dir);
  // The next log is a directory: it cannot be created.
  const fs::path dir2 = store_dir("dir");
  {
    StateLogOptions options;
    options.log_bytes = 64;
    StateLog log(dir2.string(), options);
    fs::create_directories(log.log_path(2));
    CHECK(has(thrown([&] { log.append_fields(a, both(1, "x"), {0, 1}); }), "cannot create the log"));
  }
  fs::remove_all(dir2);
}

TEST(cov_d_actor_log, a_log_that_cannot_be_removed_breaks_the_store) {
  const fs::path dir = store_dir("unlink");
  const ActorId a{"A", "one"};
  {
    StateLogOptions options;
    options.log_bytes = 64;
    StateLog log(dir.string(), options);
    // The first log, still open, is replaced by a directory: the checkpoint cannot remove it.
    fs::remove(log.log_path(1));
    fs::create_directories(fs::path(log.log_path(1)) / "inside");
    CHECK(has(thrown([&] { log.append_fields(a, both(1, "x"), {0, 1}); }), "cannot remove the log"));
    CHECK(has(thrown([&] { log.append_fields(a, both(2, "x"), {0}); }), "the log of the store cannot be written"));
  }
  fs::remove_all(dir);
}

TEST(cov_d_actor_log, writes_past_the_size_a_file_may_have_break_the_store) {
  const ActorId a{"A", "one"};
  for (const bool large : {false, true}) {
    const fs::path dir = store_dir(large ? "limit-large" : "limit");
    {
      StateLogOptions options;
      options.buffer_bytes = 4096;
      StateLog log(dir.string(), options);
      log.append_fields(a, both(1, "x"), {0, 1});
      std::string why;
      {
        const FileSizeLimit limit(static_cast<rlim_t>(fs::file_size(log.log_path(1)) + 8));
        why = thrown([&] { log.append_fields(a, both(2, std::string(large ? 10000 : 100, 'y')), {0, 1}); });
      }
      CHECK_MSG(has(why, "cannot write the log"), why);
    }
    fs::remove_all(dir);
  }
}

TEST(cov_d_actor_log, a_store_that_cannot_write_a_snapshot_at_its_end_keeps_its_log) {
  const fs::path dir = store_dir("end");
  const ActorId a{"A", "one"};
  std::string tmp;
  {
    StateLog log(dir.string());
    log.append_fields(a, both(7, "kept"), {0, 1});
    tmp = log.snapshot_path(a) + ".tmp";
    fs::create_symlink("/dev/full", tmp);
  }  // the destructor cannot close it: the log stays for the next open
  fs::remove(tmp);
  {
    StateLog again(dir.string());
    CHECK(read_back(again, a) == std::make_pair(std::int64_t{7}, std::string("kept")));
    CHECK_EQ(again.stats().recovered_records, std::uint64_t{1});
    again.close();
  }
  fs::remove_all(dir);
}

TEST(cov_d_actor_log, many_threads_append_snapshot_and_flush_at_once) {
  const fs::path dir = store_dir("threads");
  {
    StateLogOptions options;
    options.buffer_bytes = 4096;  // small: buffers fill and are sealed while others copy in
    options.log_bytes = 1 << 16;
    options.durability = Durability::Sync;  // slow writes: records gather behind each one
    StateLog log(dir.string(), options);
    constexpr int kThreads = 6;
    constexpr int kEach = 150;
    std::atomic<int> ready{0};
    std::atomic<int> done{0};
    std::atomic<int> failed{0};
    for (int t = 0; t < kThreads; ++t) {
      std::thread([&log, &ready, &done, &failed, t] {
        ready.fetch_add(1);
        Backoff wait;
        while (ready.load() != kThreads) wait.pause();
        try {
          const ActorId own{"T", std::to_string(t)};
          const ActorId shared{"T", "shared"};
          for (int i = 0; i < kEach; ++i) {
            log.append_fields(own, both(i, std::string(static_cast<std::size_t>(900 + (i * 37) % 500), 'p')), {0, 1});  // a few fill a buffer
            if (i % 10 == 0) log.snapshot(shared, false);
            if (i % 50 == 0) log.append_fields(shared, both(i, "s"), {0, 1});
            if (i % 97 == 0) log.append_fields(own, both(i, std::string(5000, 'L')), {1});
          }
        } catch (...) {
          failed.fetch_add(1);
        }
        done.fetch_add(1, std::memory_order_release);
      }).detach();
    }
    Backoff backoff;
    while (done.load(std::memory_order_acquire) != kThreads) backoff.pause();
    CHECK_EQ(failed.load(), 0);
    for (int t = 0; t < kThreads; ++t) CHECK_EQ(read_back(log, ActorId{"T", std::to_string(t)}).first, std::int64_t{kEach - 1});
    log.close();
  }
  fs::remove_all(dir);
}
