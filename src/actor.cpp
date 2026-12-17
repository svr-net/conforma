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

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <shared_mutex>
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

}  // namespace

// ---------------------------------------------------------------------------
// Snapshot stores
// ---------------------------------------------------------------------------
void InMemorySnapshotStore::save(const ActorId& id, std::string bytes) {
  const std::lock_guard<std::mutex> lock(mu_);
  data_[id] = std::move(bytes);
}

std::optional<std::string> InMemorySnapshotStore::load(const ActorId& id) {
  const std::lock_guard<std::mutex> lock(mu_);
  const auto it = data_.find(id);
  if (it == data_.end()) return std::nullopt;
  return it->second;
}

void InMemorySnapshotStore::erase(const ActorId& id) {
  const std::lock_guard<std::mutex> lock(mu_);
  data_.erase(id);
}

std::size_t InMemorySnapshotStore::size() const {
  const std::lock_guard<std::mutex> lock(mu_);
  return data_.size();
}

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
// Write-ahead logs
// ---------------------------------------------------------------------------
void InMemoryWal::append(const WalRecord& record) {
  const std::lock_guard<std::mutex> lock(mu_);
  records_.push_back(record);
}

std::vector<WalRecord> InMemoryWal::records() const {
  const std::lock_guard<std::mutex> lock(mu_);
  return records_;
}

FileWal::FileWal(std::string path) : path_(std::move(path)) {
  std::ofstream out(path_, std::ios::app);
  if (!out) throw ActorError("cannot open the write-ahead log " + path_);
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
  const std::lock_guard<std::mutex> lock(mu_);
  std::ofstream out(path_, std::ios::app);
  if (!out) throw ActorError("cannot append to the write-ahead log " + path_);
  out << line;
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
  std::optional<std::promise<RuntimeValue>> reply;
  ActorId subject;
  std::string detail;
  SupervisorDirective directive = SupervisorDirective::Restart;
  std::uint32_t hops = 0;  ///< how many supervisors have escalated this failure
  Envelope* next = nullptr;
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
    for (Envelope* e : local) delete e;  // a pending promise reports broken_promise
  }
};

struct TypeEntry {
  std::string name;
  ActorFactory factory;
  ActorOptions options;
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
  // --- consumer-owned ---
  std::unique_ptr<Actor> actor;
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

constexpr int kBatch = 32;              ///< messages per scheduling of one actor
constexpr std::uint32_t kMaxHops = 16;  ///< bound on an escalation chain

}  // namespace

struct ActorSystem::Impl {
  ActorSystem* self = nullptr;
  bool deterministic = false;
  std::shared_ptr<ISnapshotStore> snapshots;
  std::shared_ptr<IWal> wal;

  mutable std::shared_mutex dir_mu;
  std::map<std::string, std::unique_ptr<TypeEntry>, std::less<>> types;
  std::map<ActorId, std::unique_ptr<Cell>> cells;

  std::unique_ptr<RunQueue> ring;
  std::vector<std::thread> workers;
  std::thread sweeper;
  std::atomic<std::uint32_t> wake{0};
  std::atomic<bool> stopping{false};
  std::atomic<bool> shut{false};
  std::atomic<std::uint64_t> pending{0};
  std::atomic<std::uint64_t> seq{0};
  std::atomic<std::int64_t> clock_offset_ns{0};
  std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
  std::function<void(const SystemEvent&)> hook;

  mutable std::mutex fail_mu;
  std::vector<RootFailure> root_failures;

  // Deterministic mode only (single thread).
  std::vector<Cell*> runnable;
  Rng sched_rng;
  int handler_depth = 0;  ///< deterministic mode: handlers currently on the stack

  // --- directory -------------------------------------------------------------
  Cell* find(const ActorId& id) const {
    const std::shared_lock<std::shared_mutex> lock(dir_mu);
    const auto it = cells.find(id);
    return it == cells.end() ? nullptr : it->second.get();
  }

  Cell* find_or_create(const ActorId& id) {
    if (Cell* cell = find(id)) return cell;
    const std::unique_lock<std::shared_mutex> lock(dir_mu);
    const auto it = cells.find(id);
    if (it != cells.end()) return it->second.get();
    const auto type = types.find(id.type);
    if (type == types.end()) return nullptr;
    auto cell = std::make_unique<Cell>();
    cell->id = id;
    cell->type = type->second.get();
    cell->rng.reseed(Rng::mix(self->config_.seed, Rng::hash(id.str())));
    Cell* raw = cell.get();
    cells.emplace(id, std::move(cell));
    return raw;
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
    const std::lock_guard<std::mutex> lock(fail_mu);
    root_failures.push_back(RootFailure{actor, error});
  }

  void done_one() {
    if (pending.fetch_sub(1, std::memory_order_acq_rel) == 1) pending.notify_all();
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
    wake.fetch_add(1, std::memory_order_release);
    wake.notify_one();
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
      const std::uint32_t seen = wake.load(std::memory_order_acquire);
      if (help_one()) continue;
      if (stopping.load(std::memory_order_acquire)) break;
      wake.wait(seen, std::memory_order_acquire);
    }
    tl_pool_of = nullptr;
  }

  void sweeper_loop() {
    const auto interval = self->config_.sweep_interval;
    const auto slice = std::min<std::chrono::nanoseconds>(interval, std::chrono::milliseconds(5));
    auto next = std::chrono::steady_clock::now() + interval;
    while (!stopping.load(std::memory_order_acquire)) {
      std::this_thread::sleep_for(slice);
      if (std::chrono::steady_clock::now() < next) continue;
      next = std::chrono::steady_clock::now() + interval;
      self->sweep_idle();
    }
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
          if (tl_pool_of != this || !help_waiting(cell, room)) std::this_thread::sleep_for(std::chrono::microseconds(50));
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
      if (const auto snapshot = snapshots->load(cell.id)) {
        actor->restore(*snapshot);
        restored = true;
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
      snapshots->save(cell.id, cell.actor->snapshot());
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
    cell.passivations.fetch_add(1, std::memory_order_relaxed);
    cell.state.store(ActorState::Passive, std::memory_order_release);
    emit(SystemEvent::Kind::Passivated, cell.id);
    return true;
  }

  void stop(Cell& cell, const std::string& reason) {
    cell.actor.reset();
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
    if (!options.restore_snapshot_on_restart) snapshots->erase(cell.id);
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

  // --- message processing ----------------------------------------------------------
  void handle_user(Cell& cell, Envelope& env) {
    if (cell.state.load(std::memory_order_acquire) == ActorState::Stopped) {
      if (env.reply) env.reply->set_exception(refusal(SendStatus::Stopped, cell.id));
      emit(SystemEvent::Kind::DeadLetter, cell.id, env.message.type);
      return;
    }
    std::string error;
    if (!activate(cell, error)) {
      if (env.reply) env.reply->set_exception(std::make_exception_ptr(ActorError(error)));
      fail(cell, error);
      return;
    }
    if (wal) {
      WalRecord record;
      record.seq = seq.fetch_add(1, std::memory_order_relaxed) + 1;
      record.target = cell.id;
      record.message = env.message;
      record.is_ask = env.reply.has_value();
      wal->append(record);
    }
    ActorContext ctx(self, &cell.id, &cell.rng, &cell);
    try {
      RuntimeValue value = cell.actor->receive(ctx, env.message);
      cell.handled.fetch_add(1, std::memory_order_relaxed);
      cell.last_active_ns.store(now_ns(), std::memory_order_relaxed);
      if (env.reply) env.reply->set_value(std::move(value));
      return;
    } catch (const std::exception& e) {
      error = e.what();
      if (env.reply) env.reply->set_exception(std::current_exception());
    } catch (...) {
      error = "unknown exception";
      if (env.reply) env.reply->set_exception(std::current_exception());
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
        if (env.reply) env.reply->set_value(RuntimeValue(done));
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
    for (unsigned i = 0; i < threads; ++i) impl_->workers.emplace_back([impl = impl_.get()] { impl->worker_loop(); });
    if (config_.sweep_interval.count() > 0) {
      impl_->sweeper = std::thread([impl = impl_.get()] { impl->sweeper_loop(); });
    }
  }
}

ActorSystem::~ActorSystem() { shutdown(); }

void ActorSystem::register_virtual_actor(std::string type, ActorFactory factory, ActorOptions options) {
  if (!factory) throw ActorError("the actor type " + type + " needs a factory");
  const std::unique_lock<std::shared_mutex> lock(impl_->dir_mu);
  if (impl_->types.find(type) != impl_->types.end()) {
    throw ActorError("the actor type " + type + " is already registered");
  }
  auto entry = std::make_unique<TypeEntry>();
  entry->name = type;
  entry->factory = std::move(factory);
  entry->options = std::move(options);
  impl_->types.emplace(std::move(type), std::move(entry));
}

bool ActorSystem::has_type(const std::string& type) const {
  const std::shared_lock<std::shared_mutex> lock(impl_->dir_mu);
  return impl_->types.find(type) != impl_->types.end();
}

SendStatus ActorSystem::tell(const ActorId& to, ActorMessage message) {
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

std::future<RuntimeValue> ActorSystem::ask(const ActorId& to, ActorMessage message) {
  auto* env = new Envelope;
  env->kind = Envelope::Kind::User;
  env->message = std::move(message);
  env->reply.emplace();
  std::future<RuntimeValue> future = env->reply->get_future();
  const SendStatus status = impl_->submit(to, env);
  if (status != SendStatus::Accepted) {
    impl_->emit(SystemEvent::Kind::DeadLetter, to, std::string(to_string(status)) + ": " + env->message.type);
    env->reply->set_exception(Impl::refusal(status, to));
    delete env;
  }
  return future;
}

RuntimeValue ActorSystem::await(std::future<RuntimeValue>& reply) { return await(reply, config_.ask_timeout); }

RuntimeValue ActorSystem::await(std::future<RuntimeValue>& reply, std::chrono::nanoseconds timeout) {
  return await_from(reply, nullptr, timeout);
}

RuntimeValue ActorSystem::await(std::future<RuntimeValue>& reply, const ActorId& from) {
  return await_from(reply, &from, config_.ask_timeout);
}

RuntimeValue ActorSystem::await_from(std::future<RuntimeValue>& reply, const ActorId* from,
                                     std::chrono::nanoseconds timeout) {
  if (!reply.valid()) throw ActorError("await on a reply that was already taken");
  const std::function<bool()> ready = [&reply] {
    return reply.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
  };
  if (ready()) return reply.get();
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
    int misses = 0;
    while (!ready()) {
      if (std::chrono::steady_clock::now() >= deadline) throw AskTimeout("no reply within the ask timeout");
      if (impl_->help_waiting(target, ready)) {
        misses = 0;
      } else if (++misses < 32) {
        std::this_thread::yield();
      } else {
        std::this_thread::sleep_for(std::chrono::microseconds(20));
      }
    }
    return reply.get();
  }
  if (reply.wait_for(timeout) != std::future_status::ready) throw AskTimeout("no reply within the ask timeout");
  return reply.get();
}

RuntimeValue ActorSystem::ask_sync(const ActorId& to, ActorMessage message) {
  std::future<RuntimeValue> reply = ask(to, std::move(message));
  return await(reply, to);
}

std::future<RuntimeValue> ActorSystem::passivate(const ActorId& id) {
  Cell* cell = impl_->stopping.load(std::memory_order_acquire) ? nullptr : impl_->find(id);
  if (cell == nullptr) {
    std::promise<RuntimeValue> none;
    none.set_value(RuntimeValue(false));
    return none.get_future();
  }
  auto* env = new Envelope;
  env->kind = Envelope::Kind::Passivate;
  env->reply.emplace();
  std::future<RuntimeValue> future = env->reply->get_future();
  impl_->push_system(cell, env);
  return future;
}

std::size_t ActorSystem::sweep_idle() {
  if (impl_->stopping.load(std::memory_order_acquire)) return 0;
  std::vector<Cell*> idle;
  const std::int64_t now = impl_->now_ns();
  {
    const std::shared_lock<std::shared_mutex> lock(impl_->dir_mu);
    for (const auto& [id, cell] : impl_->cells) {
      const ActorOptions& options = cell->type->options;
      if (options.idle_timeout.count() <= 0 || options.pinned) continue;
      if (cell->state.load(std::memory_order_acquire) != ActorState::Active) continue;
      if (cell->user_count.load(std::memory_order_acquire) != 0) continue;
      if (now - cell->last_active_ns.load(std::memory_order_relaxed) < options.idle_timeout.count()) continue;
      idle.push_back(cell.get());
    }
  }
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
    const std::uint64_t waiting = impl_->pending.load(std::memory_order_acquire);
    if (waiting == 0 || impl_->stopping.load(std::memory_order_acquire)) return;
    impl_->pending.wait(waiting, std::memory_order_acquire);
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
  const std::shared_lock<std::shared_mutex> lock(impl_->dir_mu);
  ids.reserve(impl_->cells.size());
  for (const auto& [id, cell] : impl_->cells) ids.push_back(id);
  return ids;
}

std::vector<RootFailure> ActorSystem::root_failures() const {
  const std::lock_guard<std::mutex> lock(impl_->fail_mu);
  return impl_->root_failures;
}

void ActorSystem::set_event_hook(std::function<void(const SystemEvent&)> hook) { impl_->hook = std::move(hook); }

std::uint64_t ActorSystem::next_seq() noexcept { return impl_->seq.fetch_add(1, std::memory_order_relaxed) + 1; }

void ActorSystem::replay(const std::vector<WalRecord>& records) {
  for (const WalRecord& record : records) {
    if (record.is_ask) {
      std::future<RuntimeValue> reply = ask(record.target, record.message);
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

void ActorSystem::shutdown() {
  if (impl_->shut.exchange(true, std::memory_order_acq_rel)) return;
  impl_->stopping.store(true, std::memory_order_release);
  impl_->wake.fetch_add(1, std::memory_order_release);
  impl_->wake.notify_all();
  for (std::thread& worker : impl_->workers) {
    if (worker.joinable()) worker.join();
  }
  if (impl_->sweeper.joinable()) impl_->sweeper.join();

  // Single-threaded from here on.
  const std::exception_ptr down = std::make_exception_ptr(ActorStopped("the actor system was shut down"));
  for (auto& [id, cell] : impl_->cells) {
    for (Lane* lane : {&cell->sys, &cell->user}) {
      lane->drain();
      for (Envelope* env : lane->local) {
        if (env->reply) env->reply->set_exception(down);
        delete env;
      }
      lane->local.clear();
    }
    cell->user_count.store(0, std::memory_order_release);
    if (cell->actor) {
      try {
        ActorContext ctx(this, &cell->id, &cell->rng, cell.get());
        cell->actor->on_passivate(ctx);
        impl_->snapshots->save(cell->id, cell->actor->snapshot());
        cell->passivations.fetch_add(1, std::memory_order_relaxed);
        impl_->emit(SystemEvent::Kind::Passivated, cell->id, "shutdown");
      } catch (...) {
        // Nothing can supervise during shutdown; the state is dropped.
      }
      cell->actor.reset();
      cell->state.store(ActorState::Passive, std::memory_order_release);
    }
  }
  impl_->runnable.clear();
  impl_->pending.store(0, std::memory_order_release);
  impl_->pending.notify_all();
}

void ActorContext::checkpoint() {
  auto* cell = static_cast<Cell*>(cell_);
  if (cell == nullptr || !cell->actor) return;
  system_->impl_->snapshots->save(cell->id, cell->actor->snapshot());
}

}  // namespace conforma
