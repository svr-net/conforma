// Conforma - virtual actor runtime.
//
// Model
// -----
//  * A virtual actor is identified by an ActorId and always "exists": sending
//    to an id that was never used simply creates its mailbox. The actor
//    object itself (an "activation") is created by the registered factory
//    when the first message is processed (lazy activation), is destroyed
//    again when it is passivated (its snapshot goes to the snapshot store),
//    and is rebuilt from that snapshot by the next message.
//  * Each actor processes one message at a time. Nothing outside the actor
//    can touch its state: all interaction is `tell` (fire-and-forget) or
//    `ask` (the answer comes back through a Reply).
//  * Supervision: a handler that throws triggers the actor type's policy
//    (restart / stop / escalate to a supervisor actor), bounded by
//    max_restarts.
//
// Execution modes
// ---------------
//  * Threaded: a pool of worker threads runs actors. An actor with pending
//    messages is "scheduled" at most once (an atomic flag), so it runs on one
//    thread at a time; that is what makes its mailbox single-threaded.
//  * Deterministic (replay): no threads. Messages are processed by whoever
//    waits (`await`, `run_until_idle`), one message per step, and the actor
//    to run next is chosen by a seeded Rng. The same seed gives the same
//    interleaving. In this mode the system must be used from one thread.
//
// Concurrency (details in docs/concurrency.md)
// ---------------------------------------------
//  The runtime holds no mutex, no condition variable and no lock of the
//  standard library. Everything shared is an atomic that is changed by
//  compare-exchange:
//   * the per-actor mailbox (many producers push, the one consumer takes all);
//   * the run queue of the pool (bounded ring with a sequence number per slot);
//   * the actor directory and the in-memory snapshot store (hash tries that
//     only grow: a lookup reads atomics, an insert is one compare-exchange);
//   * the registered actor types, the in-memory write-ahead log and the list
//     of root failures (lists that only grow, pushed by compare-exchange);
//   * the reply of an `ask` (a state word; see Reply in value.hpp).
//  No thread blocks: a thread with nothing to do spins on a 32-bit word until
//  another thread changes it (Signal in common.hpp), a caller waiting for a
//  reply spins on the reply's word, and shutdown spins until every thread of
//  the pool has left instead of joining it. The slot of one actor's snapshot
//  is held by compare-exchange while a pointer is copied.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "conforma/common.hpp"
#include "conforma/value.hpp"

namespace conforma {

class KernelPool;

/// A typed message: a type name plus argument values, optionally with an
/// immutable structured payload.
struct ActorMessage {
  std::string type;
  std::vector<RuntimeValue> args;
  std::shared_ptr<const MessagePayload> payload;
};

class ActorError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};
/// The reply did not arrive in time, or (deterministic mode) cannot arrive.
class AskTimeout : public ActorError {
 public:
  using ActorError::ActorError;
};
class ActorStopped : public ActorError {
 public:
  using ActorError::ActorError;
};
class MailboxFull : public ActorError {
 public:
  using ActorError::ActorError;
};
class UnknownActorType : public ActorError {
 public:
  using ActorError::ActorError;
};

enum class SupervisorDirective { Restart, Stop, Escalate };
enum class SendStatus { Accepted, MailboxFull, Stopped, UnknownType, ShuttingDown };
enum class ActorState {
  Idle,     ///< known id, never activated
  Active,   ///< an activation exists
  Passive,  ///< passivated (or awaiting re-activation after a restart)
  Stopped,  ///< stopped by supervision; messages are rejected
};
const char* to_string(ActorState state) noexcept;
const char* to_string(SendStatus status) noexcept;
const char* to_string(SupervisorDirective directive) noexcept;

struct ActorOptions {
  SupervisorDirective on_failure = SupervisorDirective::Restart;
  /// Restarts allowed before the actor is stopped.
  std::uint32_t max_restarts = 3;
  /// On restart: true = rebuild from the last saved snapshot (if any),
  /// false = discard the snapshot and start from fresh state.
  bool restore_snapshot_on_restart = true;
  /// 0 = never passivated for idleness.
  std::chrono::nanoseconds idle_timeout{0};
  /// Bound of the user lane of the mailbox; 0 = unbounded.
  std::size_t mailbox_capacity = 0;
  /// Pinned actors are never passivated (neither by idleness nor on request).
  bool pinned = false;
  /// Receives escalated failures; without one, escalation stops the actor.
  std::optional<ActorId> supervisor;
  /// A promise by the type: its handlers never wait for another actor (no
  /// await, no bounded-mailbox send). A thread whose own handler is waiting
  /// may then run actors of this type meanwhile.
  bool never_waits = false;
};

class ActorSystem;
class ActorContext;

class Actor {
 public:
  virtual ~Actor() = default;
  /// Called after construction (and after `restore`, if a snapshot existed).
  virtual void on_activate(ActorContext& ctx) { (void)ctx; }
  /// Called before the snapshot is taken and the activation destroyed.
  virtual void on_passivate(ActorContext& ctx) { (void)ctx; }
  /// Handles one message; the return value answers an `ask`. Throwing fails
  /// the ask with the same exception and triggers supervision.
  virtual RuntimeValue receive(ActorContext& ctx, const ActorMessage& message) = 0;
  virtual std::string snapshot() const { return {}; }
  virtual void restore(std::string_view bytes) { (void)bytes; }
  /// The state as the entries of a stored state, one for each field in the order they are
  /// declared (state_entries in value.hpp; `snapshot()` is join_state of them). False for an
  /// actor whose state is not kept that way: a store's log then has nothing to write for it.
  virtual bool state_entries(std::vector<std::string>& out) const {
    (void)out;
    return false;
  }
  /// Decision of a supervisor about a failed child.
  virtual SupervisorDirective on_child_failure(ActorContext& ctx, const ActorId& child, const std::string& error) {
    (void)ctx;
    (void)child;
    (void)error;
    return SupervisorDirective::Escalate;
  }
};

using ActorFactory = std::function<std::unique_ptr<Actor>(const ActorId&)>;

// --- snapshot stores -----------------------------------------------------------

class StateLog;

class ISnapshotStore {
 public:
  virtual ~ISnapshotStore() = default;
  virtual void save(const ActorId& id, std::string bytes) = 0;
  virtual std::optional<std::string> load(const ActorId& id) = 0;
  virtual void erase(const ActorId& id) = 0;
  /// The log that keeps `id`'s state, or none (the default). With one, the system appends
  /// the fields each handled message changed and waits for the log before the message is
  /// acknowledged (see StateLog).
  virtual StateLog* log_for(const ActorId& id) {
    (void)id;
    return nullptr;
  }
  /// The end of the run (ActorSystem::shutdown, after the last actor is passivated): what the
  /// store still holds only in memory or in its log goes to its files. Throws on failure.
  virtual void close() {}
};

/// Snapshots in memory. Any number of threads may save, load and erase at the
/// same time; no call waits for a call about another actor.
class InMemorySnapshotStore final : public ISnapshotStore {
 public:
  InMemorySnapshotStore();
  ~InMemorySnapshotStore() override;
  void save(const ActorId& id, std::string bytes) override;
  std::optional<std::string> load(const ActorId& id) override;
  void erase(const ActorId& id) override;
  /// How many actors have a snapshot now.
  std::size_t size() const;

 private:
  struct Slots;
  std::unique_ptr<Slots> slots_;
};

/// One binary file per actor inside `directory` (created if missing).
class FileSnapshotStore final : public ISnapshotStore {
 public:
  explicit FileSnapshotStore(std::string directory);
  void save(const ActorId& id, std::string bytes) override;
  std::optional<std::string> load(const ActorId& id) override;
  void erase(const ActorId& id) override;
  std::string path_for(const ActorId& id) const;

 private:
  std::string directory_;
};

// --- the log of actor state -------------------------------------------------------

/// How far a record of state goes before the message that made it is acknowledged.
enum class Durability : std::uint8_t {
  None,   ///< no log: state is written when an actor is passivated, at checkpoint() and at the end
  Flush,  ///< written to the operating system (a killed process loses nothing acknowledged)
  Sync,   ///< written and on the device (fdatasync): a lost machine loses nothing acknowledged
};
const char* to_string(Durability durability) noexcept;
/// "none", "flush", "sync"; none for any other text.
std::optional<Durability> durability_named(std::string_view name);

struct StateLogOptions {
  Durability durability = Durability::Flush;
  /// A log longer than this is checkpointed: the state of each actor it changed goes to the
  /// actor's snapshot file, and the log is removed (a new one has started).
  std::uint64_t log_bytes = 64ull << 20;
  /// The size of each of the two buffers records are gathered in between two writes.
  std::size_t buffer_bytes = 1u << 20;
};

struct StateLogStats {
  std::uint64_t records = 0;      ///< records appended to the log
  std::uint64_t bytes = 0;        ///< bytes written to the log, headers included
  std::uint64_t writes = 0;       ///< write calls of the log (one per group of records)
  std::uint64_t syncs = 0;        ///< fdatasync calls of the log
  std::uint64_t snapshots = 0;    ///< snapshot files written
  std::uint64_t checkpoints = 0;  ///< logs checkpointed and removed
  std::uint64_t recovered_records = 0;  ///< records replayed when the store was opened
  std::uint64_t recovered_actors = 0;   ///< actors whose state the replay changed
  double recovery_seconds = 0;          ///< how long opening the store took
};

/// The state of a program's actors in a directory: one snapshot file per actor
/// (`Type@key.snap`) and a write-ahead log of state (`log-<n>.wal`), both files of records
/// with a CRC-32 each (the format is in docs/language.md). Each record of the log holds the
/// fields one handled message changed, in the stored-state form, and a number counting the
/// actor's records; a snapshot holds the whole state and the number of the last record it
/// includes. Opening the store replays the log over the snapshots, writes the snapshots and
/// removes the log: an actor's state is its last snapshot plus the records after it.
///
/// Appending takes room in the current buffer by fetch-add and copies the record there; the
/// thread that then needs the record durable becomes the flusher by compare-exchange (or
/// spins, backing off, while another one is), seals the buffer, installs the other one and
/// writes the sealed one in one write (and one fdatasync with Sync): the records of every
/// actor that came in meanwhile share that write. No mutex, no condition variable, no sleep.
class StateLog final : public ISnapshotStore {
 public:
  /// Makes the directory if needed and recovers what a killed process left. Throws on a log
  /// or snapshot that is damaged (a wrong checksum before the last record of a log).
  explicit StateLog(std::string directory, StateLogOptions options = {});
  ~StateLog() override;
  StateLog(const StateLog&) = delete;
  StateLog& operator=(const StateLog&) = delete;

  /// The whole state as a record of the log, then the snapshot file (Durability::None: the file).
  void save(const ActorId& id, std::string bytes) override;
  /// The latest state: what the log holds beyond the snapshot file, or the file.
  std::optional<std::string> load(const ActorId& id) override;
  /// A record that empties the state (the next activation starts from the initialisers).
  void erase(const ActorId& id) override;
  StateLog* log_for(const ActorId& id) override;
  /// Writes what the buffers hold, the snapshot of every actor changed since its last one,
  /// and removes the log. Idempotent; the store takes no record after it.
  void close() override;

  /// Appends the fields `changed` (indexes into `latest`, the actor's whole state as entries)
  /// and returns once the record is as durable as the options ask. Only the thread that runs
  /// the actor calls it for that actor. Throws when the log cannot be written.
  void append_fields(const ActorId& id, std::shared_ptr<const std::vector<std::string>> latest,
                     const std::vector<std::size_t>& changed);
  /// Writes the actor's snapshot file when the log holds more of it than the file; with
  /// `forget`, what the store holds of it in memory then goes.
  void snapshot(const ActorId& id, bool forget);

  const StateLogOptions& options() const noexcept;
  StateLogStats stats() const;
  std::string snapshot_path(const ActorId& id) const;
  std::string log_path(std::uint64_t number) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// --- write-ahead log of messages -------------------------------------------------

struct WalRecord {
  std::uint64_t seq = 0;
  ActorId target;
  ActorMessage message;
  bool is_ask = false;
};

/// Hook called with every user message immediately before its handler runs.
class IWal {
 public:
  virtual ~IWal() = default;
  virtual void append(const WalRecord& record) = 0;
};

/// Records in memory, in the order they were appended.
class InMemoryWal final : public IWal {
 public:
  InMemoryWal() = default;
  ~InMemoryWal() override;
  InMemoryWal(const InMemoryWal&) = delete;
  InMemoryWal& operator=(const InMemoryWal&) = delete;
  void append(const WalRecord& record) override;
  std::vector<WalRecord> records() const;

 private:
  struct Node;
  std::atomic<Node*> newest_{nullptr};
};

/// Appends one text line per record. Structured payloads are not written
/// (only the type and the argument values are), so `read` returns records
/// without payloads. The file is opened once for appending and every record
/// is one write, which the operating system places at the end of the file as
/// a whole: lines of different threads do not mix.
class FileWal final : public IWal {
 public:
  explicit FileWal(std::string path);
  ~FileWal() override;
  FileWal(const FileWal&) = delete;
  FileWal& operator=(const FileWal&) = delete;
  void append(const WalRecord& record) override;
  static std::vector<WalRecord> read(const std::string& path);

 private:
  std::string path_;
  int fd_ = -1;
};

// --- system ---------------------------------------------------------------------

struct SystemEvent {
  enum class Kind { Activated, Restored, Passivated, Failed, Restarted, Stopped, Escalated, DeadLetter };
  Kind kind = Kind::Activated;
  ActorId actor;
  std::string detail;
  std::uint64_t seq = 0;
};
const char* to_string(SystemEvent::Kind kind) noexcept;

struct SystemConfig {
  std::uint64_t seed = 1;
  /// true = replay mode (single-threaded, seeded scheduling order).
  bool deterministic = false;
  unsigned threads = 2;
  std::chrono::nanoseconds ask_timeout = std::chrono::seconds(5);
  /// How long a sender waits for room in a full bounded mailbox.
  std::chrono::nanoseconds send_timeout = std::chrono::seconds(1);
  /// Threaded mode: period of the background idle sweep; 0 = no sweeper thread.
  std::chrono::nanoseconds sweep_interval{0};
  std::shared_ptr<ISnapshotStore> snapshots;  ///< default: InMemorySnapshotStore
  std::shared_ptr<IWal> wal;                  ///< default: none
  std::size_t run_queue_capacity = 1u << 16;  ///< rounded up to a power of two
};

struct ActorStats {
  ActorState state = ActorState::Idle;
  std::uint64_t activations = 0;
  std::uint64_t passivations = 0;
  std::uint64_t restarts = 0;
  std::uint64_t failures = 0;
  std::uint64_t handled = 0;
  std::size_t mailbox = 0;
};

struct RootFailure {
  ActorId actor;
  std::string error;
};

class ActorSystem {
 public:
  explicit ActorSystem(SystemConfig config = {});
  ~ActorSystem();
  ActorSystem(const ActorSystem&) = delete;
  ActorSystem& operator=(const ActorSystem&) = delete;

  /// Registers a factory for all actors of `type`. Nothing is allocated or
  /// started until the first message for a concrete ActorId is processed.
  void register_virtual_actor(std::string type, ActorFactory factory, ActorOptions options = {});
  bool has_type(const std::string& type) const;

  /// Fire-and-forget send. With a bounded mailbox the sender waits for room
  /// (threaded: up to send_timeout; deterministic: by running other actors).
  SendStatus tell(const ActorId& to, ActorMessage message);
  /// Sends and returns the reply to come. A send that is refused yields a
  /// reply that already holds the corresponding exception.
  Reply ask(const ActorId& to, ActorMessage message);
  /// Waits for a reply. Rethrows the handler's exception; throws AskTimeout
  /// on timeout or (deterministic) when the reply cannot arrive.
  ///
  /// What runs while a caller waits:
  ///  * outside any handler, deterministic mode: any runnable actor, chosen
  ///    by the seeded generator; threaded mode: the pool runs, the caller spins;
  ///  * inside a handler: only the actor named by `from` (one message at a
  ///    time, until the reply exists) and, in threaded mode, actors whose type
  ///    promises `never_waits`. Running anything else on top of a waiting
  ///    handler could make it wait for the actor suspended beneath it. A
  ///    handler should therefore use the overload that names `from` (ask_sync
  ///    does); without it only `never_waits` actors (threaded) or any actor
  ///    (deterministic) run, and a reply that depends on other work can time out.
  /// A cycle of asks (A waits for B while B waits for A) cannot be resolved
  /// by any schedule and ends in AskTimeout.
  RuntimeValue await(Reply& reply);
  RuntimeValue await(Reply& reply, std::chrono::nanoseconds timeout);
  RuntimeValue await(Reply& reply, const ActorId& from);
  RuntimeValue ask_sync(const ActorId& to, ActorMessage message);

  /// Requests passivation; the reply is true if an activation was
  /// passivated, false if there was none or the actor is pinned.
  Reply passivate(const ActorId& id);
  /// Requests passivation of every actor idle for at least its idle_timeout.
  /// Returns the number of requests issued.
  std::size_t sweep_idle();
  /// The loops the threads of the pool take parts of while they have no message to handle
  /// (kernel.hpp); null in deterministic mode, which has no threads.
  KernelPool* loops() const noexcept;
  /// Advances the clock used for idleness (the whole clock in deterministic
  /// mode, an offset on top of the steady clock in threaded mode).
  void advance_time(std::chrono::nanoseconds delta);
  std::chrono::nanoseconds now() const;
  /// Deterministic: processes messages until none is left. Threaded: blocks
  /// until every sent message has been processed (not for use inside handlers).
  void run_until_idle();
  /// Deterministic mode only: processes one message; false if none was runnable.
  bool step();

  bool is_active(const ActorId& id) const;
  ActorStats stats(const ActorId& id) const;
  std::vector<ActorId> known_actors() const;
  std::vector<RootFailure> root_failures() const;

  /// Must be set before the first message is sent. The hook runs on the
  /// thread that performs the transition, and whatever it refers to must
  /// outlive the system: shutdown still reports the final passivations.
  void set_event_hook(std::function<void(const SystemEvent&)> hook);
  /// Next value of the system-wide sequence counter (used to order trace events).
  std::uint64_t next_seq() noexcept;

  /// Re-delivers logged messages in order, each one processed before the next.
  void replay(const std::vector<WalRecord>& records);

  /// Stops the workers, passivates every active actor and fails pending asks. Gives the
  /// actors whose passivation or snapshot failed (their state was not saved), each with
  /// the error; nothing after the first call.
  std::vector<RootFailure> shutdown();

  const SystemConfig& config() const noexcept { return config_; }
  bool deterministic() const noexcept { return config_.deterministic; }

 private:
  friend class ActorContext;
  struct Impl;
  RuntimeValue await_from(Reply& reply, const ActorId* from, std::chrono::nanoseconds timeout);
  SystemConfig config_;
  std::unique_ptr<Impl> impl_;
};

/// What an actor sees of the system while it handles a message.
class ActorContext {
 public:
  const ActorId& self() const noexcept { return *self_; }
  ActorSystem& system() noexcept { return *system_; }
  /// Per-actor random stream, seeded from the system seed and the actor id;
  /// it survives passivation.
  Rng& rng() noexcept { return *rng_; }
  SendStatus tell(const ActorId& to, ActorMessage message) { return system_->tell(to, std::move(message)); }
  Reply ask(const ActorId& to, ActorMessage message) { return system_->ask(to, std::move(message)); }
  RuntimeValue ask_sync(const ActorId& to, ActorMessage message) { return system_->ask_sync(to, std::move(message)); }
  /// Saves a snapshot of the running actor now ("last good state").
  void checkpoint();

  /// Constructed by the system for the duration of one handler call.
  ActorContext(ActorSystem* system, const ActorId* self, Rng* rng, void* cell)
      : system_(system), self_(self), rng_(rng), cell_(cell) {}

 private:
  ActorSystem* system_;
  const ActorId* self_;
  Rng* rng_;
  void* cell_;
};

}  // namespace conforma
