// The actor runtime (src/actor.cpp) below the language: the names of its states, the
// directory of actors when ids share one hash, the write-ahead log of messages and what a
// system does when that log refuses, and the paths of supervision, mailboxes and the run
// queue that the other tests do not take. Threads coordinate by atomics and spin-waits.
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "conforma/actor.hpp"
#include "id_trie.hpp"
#include "test_framework.hpp"

using namespace conforma;
using namespace std::chrono_literals;

namespace {

ActorMessage message(std::string type, std::vector<RuntimeValue> args = {}) {
  return ActorMessage{std::move(type), std::move(args), nullptr};
}

SystemConfig deterministic() {
  SystemConfig config;
  config.deterministic = true;
  return config;
}

std::string temp_path(const std::string& name) {
  return (std::filesystem::temp_directory_path() / ("conforma_cov_d_actor_" + std::to_string(::getpid()) + "_" + name)).string();
}

/// Spins (with a pause) until `done` holds or `limit` has passed; true when it held.
template <class Done>
bool spin_until(Done&& done, std::chrono::milliseconds limit = 20000ms) {
  const auto end = std::chrono::steady_clock::now() + limit;
  Backoff backoff;
  while (!done()) {
    if (std::chrono::steady_clock::now() > end) return false;
    backoff.pause();
  }
  return true;
}

/// An actor told what to do by the message type.
class Worker final : public Actor {
 public:
  explicit Worker(std::atomic<int>* started = nullptr, std::atomic<bool>* go = nullptr) : started_(started), go_(go) {}
  RuntimeValue receive(ActorContext&, const ActorMessage& m) override {
    if (m.type == "block") {
      started_->fetch_add(1);
      spin_until([this] { return go_->load(); });
      return UnitV{};
    }
    if (m.type == "spin") {  // keeps its thread busy for a while, by the clock
      const auto end = std::chrono::steady_clock::now() + 50ms;
      Backoff backoff;
      while (std::chrono::steady_clock::now() < end) backoff.pause();
      return UnitV{};
    }
    if (m.type == "boom") throw std::runtime_error("boom");
    if (m.type == "odd") throw 3;  // not a std::exception
    return std::int64_t{++handled_};
  }

 private:
  std::atomic<int>* started_;
  std::atomic<bool>* go_;
  std::int64_t handled_ = 0;
};

ActorFactory worker(std::atomic<int>* started = nullptr, std::atomic<bool>* go = nullptr) {
  return [started, go](const ActorId&) { return std::make_unique<Worker>(started, go); };
}

/// What the event hook saw, as "kind detail" lines.
struct Seen {
  std::atomic<bool> word{false};
  std::vector<std::string> lines;
  void attach(ActorSystem& system) {
    system.set_event_hook([this](const SystemEvent& e) {
      Backoff backoff;
      bool expected = false;
      while (!word.compare_exchange_weak(expected, true, std::memory_order_acquire)) {
        expected = false;
        backoff.pause();
      }
      lines.push_back(std::string(to_string(e.kind)) + " " + e.detail);
      word.store(false, std::memory_order_release);
    });
  }
  bool has(const std::string& part) {
    for (const std::string& line : lines) {
      if (line.find(part) != std::string::npos) return true;
    }
    return false;
  }
};

/// The text of what `f` throws.
template <class F>
std::string thrown(F&& f) {
  try {
    f();
  } catch (const std::exception& e) {
    return e.what();
  } catch (...) {
    return "something not a std::exception";
  }
  return "nothing";
}

}  // namespace

TEST(cov_d_actor, every_state_has_a_name) {
  CHECK_EQ(std::string(to_string(ActorState::Idle)), std::string("idle"));
  CHECK_EQ(std::string(to_string(ActorState::Active)), std::string("active"));
  CHECK_EQ(std::string(to_string(ActorState::Passive)), std::string("passive"));
  CHECK_EQ(std::string(to_string(ActorState::Stopped)), std::string("stopped"));
  CHECK_EQ(std::string(to_string(SendStatus::Accepted)), std::string("accepted"));
  CHECK_EQ(std::string(to_string(SendStatus::MailboxFull)), std::string("mailbox-full"));
  CHECK_EQ(std::string(to_string(SendStatus::Stopped)), std::string("stopped"));
  CHECK_EQ(std::string(to_string(SendStatus::UnknownType)), std::string("unknown-type"));
  CHECK_EQ(std::string(to_string(SendStatus::ShuttingDown)), std::string("shutting-down"));
  CHECK_EQ(std::string(to_string(SupervisorDirective::Restart)), std::string("restart"));
  CHECK_EQ(std::string(to_string(SupervisorDirective::Stop)), std::string("stop"));
  CHECK_EQ(std::string(to_string(SupervisorDirective::Escalate)), std::string("escalate"));
  CHECK_EQ(std::string(to_string(SystemEvent::Kind::DeadLetter)), std::string("dead-letter"));
  CHECK_EQ(std::string(to_string(SystemEvent::Kind::Escalated)), std::string("escalated"));
  CHECK_EQ(std::string(to_string(Durability::None)), std::string("none"));
  CHECK_EQ(std::string(to_string(Durability::Flush)), std::string("flush"));
  CHECK_EQ(std::string(to_string(Durability::Sync)), std::string("sync"));
  CHECK(durability_named("none") == Durability::None);
  CHECK(durability_named("flush") == Durability::Flush);
  CHECK(durability_named("sync") == Durability::Sync);
  CHECK(!durability_named("often"));
}

namespace {
struct OneHash {
  std::uint64_t operator()(const ActorId&) const noexcept { return 42; }
};
struct Item {
  ActorId id;
  int value = 0;
};
}  // namespace

TEST(cov_d_actor, ids_of_one_hash_form_a_chain) {
  detail::IdTrie<Item, OneHash> trie;
  int made = 0;
  const auto init = [&](Item& item) { item.value = ++made; };
  Item* a = trie.find_or_add(ActorId{"T", "a"}, init);
  Item* b = trie.find_or_add(ActorId{"T", "b"}, init);  // the end of a's chain
  Item* c = trie.find_or_add(ActorId{"T", "c"}, init);  // past a and b
  CHECK(trie.find_or_add(ActorId{"T", "b"}, init) == b);
  CHECK(trie.find(ActorId{"T", "a"}) == a);
  CHECK(trie.find(ActorId{"T", "c"}) == c);
  CHECK(trie.find(ActorId{"T", "d"}) == nullptr);
  CHECK_EQ(trie.size(), std::size_t{3});
  CHECK_EQ(made, 3);
  int each = 0;
  trie.each([&](Item&) { ++each; });
  CHECK_EQ(each, 3);
}

TEST(cov_d_actor, the_write_ahead_log_reads_what_it_wrote_and_refuses_what_it_did_not) {
  const std::string path = temp_path("wal");
  std::filesystem::remove(path);
  {
    FileWal wal(path);
    WalRecord kept;
    kept.seq = 7;
    kept.target = ActorId{"T", "k\tey"};
    kept.message = message("add", {RuntimeValue(std::int64_t{5})});
    wal.append(kept);
    WalRecord opaque;  // an argument that cannot be serialized: written as "-"
    opaque.seq = 8;
    opaque.is_ask = true;
    opaque.target = ActorId{"T", "o"};
    opaque.message = message("odd", {RuntimeValue(OpaqueV{})});
    wal.append(opaque);
  }
  std::vector<WalRecord> back = FileWal::read(path);
  CHECK_EQ(back.size(), std::size_t{2});
  if (back.size() == 2) {
    CHECK_EQ(back[0].target.key, std::string("k\tey"));
    CHECK_EQ(back[0].message.args.size(), std::size_t{1});
    CHECK(back[1].is_ask);
    CHECK(back[1].message.args.empty());
  }
  // The hex of the arguments in capitals reads the same.
  std::string text;
  {
    std::ifstream in(path);
    std::getline(in, text);
  }
  const std::size_t tab = text.rfind('\t');
  std::string upper = text;
  for (std::size_t i = tab + 1; i < upper.size(); ++i) {
    if (upper[i] >= 'a' && upper[i] <= 'f') upper[i] = static_cast<char>(upper[i] - 'a' + 'A');
  }
  const auto write = [&](const std::string& content) {
    std::ofstream out(path, std::ios::trunc);
    out << content;
  };
  write(upper + "\n\n");
  back = FileWal::read(path);
  CHECK_EQ(back.size(), std::size_t{1});
  if (!back.empty()) CHECK_EQ(back[0].message.args.at(0).as<std::int64_t>(), std::int64_t{5});
  write("1\t0\tT\tk\tadd\n");
  CHECK(thrown([&] { (void)FileWal::read(path); }).find("line 1: expected 6 fields") != std::string::npos);
  write("1x\t0\tT\tk\tadd\t-\n");
  CHECK(thrown([&] { (void)FileWal::read(path); }).find("bad sequence number") != std::string::npos);
  write("1\t0\tT\tk\tadd\t0g\n");
  CHECK(thrown([&] { (void)FileWal::read(path); }).find("bad argument bytes") != std::string::npos);
  std::filesystem::remove(path);
  // A log on a full device refuses the record.
  FileWal full("/dev/full");
  WalRecord record;
  record.target = ActorId{"T", "k"};
  record.message = message("add");
  CHECK(thrown([&] { full.append(record); }).find("cannot append to the write-ahead log /dev/full") != std::string::npos);
}

TEST(cov_d_actor, a_message_the_log_refuses_is_a_dead_letter_and_the_asker_is_told) {
  for (const bool threaded : {false, true}) {
    Seen seen;
    SystemConfig config = threaded ? SystemConfig{} : deterministic();
    config.wal = std::make_shared<FileWal>("/dev/full");
    ActorSystem system(config);
    seen.attach(system);
    system.register_virtual_actor("W", worker());
    const ActorId id{"W", "a"};
    Reply reply = system.ask(id, message("count"));
    CHECK(thrown([&] { (void)system.await(reply); }).find("cannot append to the write-ahead log") != std::string::npos);
    CHECK(system.tell(id, message("count")) == SendStatus::Accepted);
    system.run_until_idle();
    CHECK_EQ(system.stats(id).handled, std::uint64_t{0});
    system.set_event_hook(nullptr);
    CHECK(seen.has("not logged: cannot append"));
    CHECK(system.shutdown().empty());
  }
}

TEST(cov_d_actor, a_hook_that_throws_frees_the_message_and_tells_the_asker) {
  ActorSystem system(deterministic());
  std::atomic<bool> once{true};
  system.set_event_hook([&](const SystemEvent& e) {
    if (e.kind == SystemEvent::Kind::Activated && once.exchange(false)) throw std::runtime_error("the hook failed");
  });
  system.register_virtual_actor("W", worker());
  const ActorId id{"W", "a"};
  Reply reply = system.ask(id, message("count"));
  CHECK(thrown([&] { (void)system.step(); }).find("the hook failed") != std::string::npos);
  CHECK(thrown([&] { (void)system.await(reply); }).find("dropped before it was handled") != std::string::npos);
  // The count of waiting messages went down: the system is idle, and works on.
  system.run_until_idle();
  CHECK_EQ(system.ask_sync(id, message("count")).as<std::int64_t>(), std::int64_t{1});
  CHECK(system.now() >= 0ns);
  CHECK(system.shutdown().empty());
  CHECK_EQ(system.sweep_idle(), std::size_t{0});  // after shutdown: nothing to sweep
}

TEST(cov_d_actor, step_is_only_for_a_deterministic_system) {
  ActorSystem system;
  CHECK(thrown([&] { (void)system.step(); }).find("only available in deterministic mode") != std::string::npos);
  CHECK(system.shutdown().empty());
}

namespace {

/// An actor whose activation, passivation or supervision throws, as told at construction.
class Faulty final : public Actor {
 public:
  explicit Faulty(std::string where) : where_(std::move(where)) {}
  void on_activate(ActorContext&) override {
    if (where_ == "activate") throw 7;
  }
  void on_passivate(ActorContext&) override {
    if (where_ == "passivate") throw std::runtime_error("cannot passivate");
    if (where_ == "passivate odd") throw 7;
  }
  RuntimeValue receive(ActorContext&, const ActorMessage& m) override {
    if (m.type == "boom") throw std::runtime_error("boom");
    return UnitV{};
  }
  SupervisorDirective on_child_failure(ActorContext&, const ActorId&, const std::string&) override {
    throw std::runtime_error("the supervisor failed");
  }

 private:
  std::string where_;
};

ActorFactory faulty() {
  return [](const ActorId& id) { return std::make_unique<Faulty>(id.key); };
}

}  // namespace

TEST(cov_d_actor, failures_that_are_not_std_exceptions_and_failing_supervisors) {
  Seen seen;
  ActorSystem system(deterministic());
  seen.attach(system);
  system.register_virtual_actor("F", faulty());
  system.register_virtual_actor("W", worker());
  // An activation that throws something not a std::exception.
  Reply activation = system.ask(ActorId{"F", "activate"}, message("hello"));
  system.run_until_idle();
  CHECK(thrown([&] { (void)system.await(activation); }).find("activation failed: unknown exception") != std::string::npos);
  // A handler that throws something not a std::exception.
  Reply odd = system.ask(ActorId{"W", "odd"}, message("odd"));
  system.run_until_idle();
  CHECK_EQ(thrown([&] { (void)system.await(odd); }), std::string("something not a std::exception"));
  // Passivations that throw, a std::exception and not.
  for (const char* key : {"passivate", "passivate odd"}) {
    const ActorId id{"F", key};
    (void)system.ask_sync(id, message("hello"));
    Reply done = system.passivate(id);
    system.run_until_idle();
    CHECK(!system.await(done).as<bool>());
  }
  system.set_event_hook(nullptr);
  CHECK(seen.has("passivation failed: cannot passivate"));
  CHECK(seen.has("passivation failed: unknown exception"));
  (void)system.shutdown();  // the actors that fail to passivate fail again here
}

TEST(cov_d_actor, a_supervisor_that_throws_escalates) {
  ActorSystem system(deterministic());
  system.register_virtual_actor("sup", faulty());
  ActorOptions options;
  options.on_failure = SupervisorDirective::Escalate;
  options.supervisor = ActorId{"sup", "s"};
  system.register_virtual_actor("W", worker(), options);
  system.tell(ActorId{"W", "child"}, message("boom"));
  system.run_until_idle();
  // The supervisor has no supervisor of its own: the failure reaches the root.
  CHECK(!system.root_failures().empty());
  (void)system.shutdown();
}

namespace {

/// A store whose erase fails.
class NoErase final : public ISnapshotStore {
 public:
  void save(const ActorId&, std::string) override {}
  std::optional<std::string> load(const ActorId&) override { return std::nullopt; }
  void erase(const ActorId&) override { throw std::runtime_error("cannot erase"); }
};

/// An actor whose passivation throws something not a std::exception, at shutdown.
class OddAtEnd final : public Actor {
 public:
  void on_passivate(ActorContext&) override { throw 7; }
  RuntimeValue receive(ActorContext&, const ActorMessage&) override { return UnitV{}; }
};

}  // namespace

TEST(cov_d_actor, a_restart_whose_store_cannot_empty_and_a_shutdown_that_cannot_passivate) {
  Seen seen;
  SystemConfig config = deterministic();
  config.snapshots = std::make_shared<NoErase>();
  ActorSystem system(config);
  seen.attach(system);
  ActorOptions options;
  options.restore_snapshot_on_restart = false;
  system.register_virtual_actor("W", worker(), options);
  system.register_virtual_actor("O", [](const ActorId&) { return std::make_unique<OddAtEnd>(); });
  system.tell(ActorId{"W", "a"}, message("boom"));
  system.run_until_idle();
  system.set_event_hook(nullptr);
  CHECK(seen.has("the stored state was not emptied: cannot erase"));
  (void)system.ask_sync(ActorId{"O", "o"}, message("hello"));
  const std::vector<RootFailure> unsaved = system.shutdown();
  CHECK_EQ(unsaved.size(), std::size_t{1});
  if (!unsaved.empty()) CHECK_EQ(unsaved[0].error, std::string("unknown exception"));
}

TEST(cov_d_actor, a_replayed_ask_that_fails_again_is_passed_over) {
  ActorSystem system(deterministic());
  system.register_virtual_actor("W", worker());
  WalRecord ask;
  ask.seq = 1;
  ask.is_ask = true;
  ask.target = ActorId{"W", "a"};
  ask.message = message("boom");
  WalRecord tell = ask;
  tell.seq = 2;
  tell.is_ask = false;
  tell.message = message("count");
  system.replay({ask, tell});
  system.run_until_idle();
  CHECK_EQ(system.ask_sync(ActorId{"W", "a"}, message("count")).as<std::int64_t>(), std::int64_t{2});
  (void)system.shutdown();
}

TEST(cov_d_actor, a_full_mailbox_makes_a_sender_wait_then_refuses) {
  std::atomic<int> started{0};
  std::atomic<bool> go{false};
  SystemConfig config;
  config.threads = 2;
  config.send_timeout = 20ms;
  ActorSystem system(config);
  ActorOptions options;
  options.mailbox_capacity = 1;
  system.register_virtual_actor("W", worker(&started, &go), options);
  const ActorId id{"W", "a"};
  CHECK(system.tell(id, message("block")) == SendStatus::Accepted);
  CHECK(spin_until([&] { return started.load() == 1; }));
  CHECK(system.tell(id, message("count")) == SendStatus::Accepted);  // the one place
  CHECK(system.tell(id, message("count")) == SendStatus::MailboxFull);  // after the wait
  Reply refused = system.ask(id, message("count"));
  CHECK(thrown([&] { (void)system.await(refused); }).find("is full") != std::string::npos);
  go.store(true);
  system.run_until_idle();
  CHECK(system.shutdown().empty());
}

TEST(cov_d_actor, a_full_run_queue_makes_the_scheduler_wait) {
  SystemConfig config;
  config.threads = 1;
  config.run_queue_capacity = 2;
  ActorSystem system(config);
  system.register_virtual_actor("W", worker());
  // The one worker is busy for a while; the actors told meanwhile fill the queue of two.
  CHECK(system.tell(ActorId{"W", "busy"}, message("spin")) == SendStatus::Accepted);
  for (int i = 0; i < 8; ++i) CHECK(system.tell(ActorId{"W", std::to_string(i)}, message("count")) == SendStatus::Accepted);
  system.run_until_idle();
  for (int i = 0; i < 8; ++i) CHECK_EQ(system.stats(ActorId{"W", std::to_string(i)}).handled, std::uint64_t{1});
  CHECK(system.shutdown().empty());
}

// --- actors whose state a StateLog keeps ------------------------------------------------
namespace {

std::filesystem::path log_dir(const std::string& name) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / ("conforma-cov-d-actor-" + name + "-" + std::to_string(::getpid()));
  std::filesystem::remove_all(dir);
  return dir;
}

const std::vector<StateField>& count_field() {
  static const std::vector<StateField> f{{"count", "Int", 11}};
  return f;
}

/// An actor of the language's kind (its state is one field), told what to do by the message.
class Logged final : public Actor {
 public:
  explicit Logged(std::atomic<int>* started = nullptr) : started_(started) {}
  RuntimeValue receive(ActorContext& ctx, const ActorMessage& m) override {
    ++count_;
    if (m.type == "tell") (void)ctx.tell(m.args.at(0).as<ActorId>(), message("count"));
    if (m.type == "checkpoint") ctx.checkpoint();
    if (m.type == "hold until stopped") {
      // What it tells waits for the end of the handler; meanwhile the target is stopped.
      const ActorId to = m.args.at(0).as<ActorId>();
      (void)ctx.tell(to, message("count"));
      started_->fetch_add(1);
      spin_until([&] { return ctx.system().stats(to).state == ActorState::Stopped; });
    }
    return count_;
  }
  void restore(std::string_view bytes) override {
    const auto values = load_state(bytes, count_field(), "L");
    if (values[0]) count_ = values[0]->as<std::int64_t>();
  }
  bool state_entries(std::vector<std::string>& out) const override {
    const RuntimeValue c(count_);
    out = conforma::state_entries(count_field(), {&c});
    return true;
  }

 private:
  std::atomic<int>* started_;
  std::int64_t count_ = 0;
};

/// A store that holds bytes for every actor: an activation restores them.
class AlwaysHolds final : public ISnapshotStore {
 public:
  void save(const ActorId&, std::string) override {}
  std::optional<std::string> load(const ActorId&) override { return std::string("held"); }
  void erase(const ActorId&) override {}
};

}  // namespace

TEST(cov_d_actor, a_logged_actor_passivates_checkpoints_and_tells_a_bounded_mailbox) {
  const std::filesystem::path dir = log_dir("passivate");
  auto store = std::make_shared<StateLog>(dir.string());
  SystemConfig config = deterministic();
  config.snapshots = store;
  {
    ActorSystem system(config);
    system.register_virtual_actor("L", [](const ActorId&) { return std::make_unique<Logged>(); });
    ActorOptions bounded;
    bounded.mailbox_capacity = 4;
    system.register_virtual_actor("B", worker(), bounded);
    system.register_virtual_actor("W", worker());  // no state_entries: nothing to log
    const ActorId a{"L", "a"};
    CHECK_EQ(system.ask_sync(a, message("checkpoint")).as<std::int64_t>(), std::int64_t{1});
    CHECK(std::filesystem::exists(store->snapshot_path(a)));
    CHECK_EQ(system.ask_sync(a, message("tell", {RuntimeValue(ActorId{"B", "b"})})).as<std::int64_t>(), std::int64_t{2});
    system.run_until_idle();
    CHECK_EQ(system.stats(ActorId{"B", "b"}).handled, std::uint64_t{1});
    Reply passivated = system.passivate(a);
    system.run_until_idle();
    CHECK(system.await(passivated).as<bool>());
    CHECK_EQ(system.ask_sync(a, message("count")).as<std::int64_t>(), std::int64_t{3});  // restored from the log
    (void)system.ask_sync(ActorId{"W", "w"}, message("count"));
    CHECK(system.shutdown().empty());
  }
  store->close();
  std::filesystem::remove_all(dir);
  // An actor that does not override restore is given the stored bytes all the same.
  SystemConfig held = deterministic();
  held.snapshots = std::make_shared<AlwaysHolds>();
  ActorSystem system(held);
  system.register_virtual_actor("W", worker());
  CHECK_EQ(system.ask_sync(ActorId{"W", "w"}, message("count")).as<std::int64_t>(), std::int64_t{1});
  CHECK(system.shutdown().empty());
}

TEST(cov_d_actor, a_commit_that_fails_drops_what_the_handler_told) {
  const std::filesystem::path dir = log_dir("drop");
  StateLogOptions options;
  options.log_bytes = 64;  // the first commit starts a new log, which cannot be created
  auto store = std::make_shared<StateLog>(dir.string(), options);
  std::filesystem::create_directories(store->log_path(2));
  SystemConfig config = deterministic();
  config.snapshots = store;
  {
    ActorSystem system(config);
    system.register_virtual_actor("L", [](const ActorId&) { return std::make_unique<Logged>(); });
    system.register_virtual_actor("W", worker());
    Reply reply = system.ask(ActorId{"L", "a"}, message("tell", {RuntimeValue(ActorId{"W", "w"})}));
    system.run_until_idle();
    CHECK(thrown([&] { (void)system.await(reply); }).find("cannot create the log") != std::string::npos);
    CHECK_EQ(system.stats(ActorId{"W", "w"}).handled, std::uint64_t{0});  // what it told was dropped
    (void)system.shutdown();
  }
  store.reset();
  std::filesystem::remove_all(dir);
}

TEST(cov_d_actor, a_held_message_to_an_actor_stopped_meanwhile_is_a_dead_letter) {
  const std::filesystem::path dir = log_dir("held");
  auto store = std::make_shared<StateLog>(dir.string());
  std::atomic<int> started{0};
  Seen seen;
  {
    SystemConfig config;
    config.threads = 2;
    config.snapshots = store;
    ActorSystem system(config);
    seen.attach(system);
    system.register_virtual_actor("L", [&started](const ActorId&) { return std::make_unique<Logged>(&started); });
    ActorOptions stop;
    stop.on_failure = SupervisorDirective::Stop;
    system.register_virtual_actor("X", worker(), stop);
    const ActorId x{"X", "x"};
    CHECK(system.tell(ActorId{"L", "a"}, message("hold until stopped", {RuntimeValue(x)})) == SendStatus::Accepted);
    CHECK(spin_until([&] { return started.load() == 1; }));
    CHECK(system.tell(x, message("boom")) == SendStatus::Accepted);
    system.run_until_idle();
    system.set_event_hook(nullptr);
    CHECK(seen.has("stopped: count"));
    CHECK(system.shutdown().empty());
  }
  store->close();
  std::filesystem::remove_all(dir);
}

TEST(cov_d_actor, a_handler_that_tells_a_full_mailbox_waits_on_its_pool_thread) {
  std::atomic<int> started{0};
  std::atomic<bool> go{false};
  SystemConfig config;
  config.threads = 2;
  config.send_timeout = 20ms;
  ActorSystem system(config);
  ActorOptions bounded;
  bounded.mailbox_capacity = 1;
  system.register_virtual_actor("B", worker(&started, &go), bounded);
  system.register_virtual_actor("S", [](const ActorId&) {
    struct Sender final : Actor {
      RuntimeValue receive(ActorContext& ctx, const ActorMessage& m) override {
        const ActorId to = m.args.at(0).as<ActorId>();
        return std::string(to_string(ctx.tell(to, message("count"))));
      }
    };
    return std::make_unique<Sender>();
  });
  const ActorId b{"B", "b"};
  CHECK(system.tell(b, message("block")) == SendStatus::Accepted);
  CHECK(spin_until([&] { return started.load() == 1; }));
  CHECK(system.tell(b, message("count")) == SendStatus::Accepted);  // the one place
  // A handler on the other pool thread finds no room: it waits there, helping, then gives up.
  CHECK_EQ(system.ask_sync(ActorId{"S", "s"}, message("send", {RuntimeValue(b)})).as<std::string>(), std::string("mailbox-full"));
  go.store(true);
  system.run_until_idle();
  CHECK(system.shutdown().empty());
}

TEST(cov_d_actor, many_threads_tell_one_bounded_mailbox_at_once) {
  SystemConfig config;
  config.threads = 2;
  ActorSystem system(config);
  ActorOptions bounded;
  bounded.mailbox_capacity = 100000;  // never full: the senders only race for the count
  system.register_virtual_actor("B", worker(), bounded);
  const ActorId b{"B", "b"};
  constexpr int kThreads = 6;
  constexpr int kEach = 2000;
  std::atomic<int> ready{0};
  std::atomic<int> done{0};
  std::atomic<int> refused{0};
  for (int t = 0; t < kThreads; ++t) {
    std::thread([&] {
      ready.fetch_add(1);
      spin_until([&] { return ready.load() == kThreads; });
      for (int i = 0; i < kEach; ++i) {
        if (system.tell(b, message("count")) != SendStatus::Accepted) refused.fetch_add(1);
      }
      done.fetch_add(1, std::memory_order_release);
    }).detach();
  }
  CHECK(spin_until([&] { return done.load(std::memory_order_acquire) == kThreads; }));
  CHECK_EQ(refused.load(), 0);
  system.run_until_idle();
  CHECK_EQ(system.stats(b).handled, std::uint64_t{kThreads * kEach});
  CHECK(system.shutdown().empty());
}

TEST(cov_d_actor, a_handler_waiting_for_room_runs_the_full_actor_itself) {
  SystemConfig config;
  config.threads = 1;
  ActorSystem system(config);
  ActorOptions bounded;
  bounded.mailbox_capacity = 1;
  system.register_virtual_actor("B", worker(), bounded);
  system.register_virtual_actor("W", worker());
  system.register_virtual_actor("S", [](const ActorId&) {
    struct Sender final : Actor {
      RuntimeValue receive(ActorContext& ctx, const ActorMessage& m) override {
        return std::string(to_string(ctx.tell(m.args.at(0).as<ActorId>(), message("count"))));
      }
    };
    return std::make_unique<Sender>();
  });
  const ActorId b{"B", "b"};
  // The one worker is busy; meanwhile the sender is queued, then B with its one message.
  CHECK(system.tell(ActorId{"W", "busy"}, message("spin")) == SendStatus::Accepted);
  Reply sent = system.ask(ActorId{"S", "s"}, message("send", {RuntimeValue(b)}));
  CHECK(system.tell(b, message("count")) == SendStatus::Accepted);
  // The sender finds B full, takes B off the queue and runs it until there is room.
  CHECK_EQ(system.await(sent).as<std::string>(), std::string("accepted"));
  system.run_until_idle();
  CHECK_EQ(system.stats(b).handled, std::uint64_t{2});
  CHECK(system.shutdown().empty());
}

TEST(cov_d_actor, a_system_keeps_its_settings) {
  SystemConfig config;
  config.deterministic = true;
  config.seed = 9;
  config.ask_timeout = 250ms;
  ActorSystem replay(config);
  CHECK(replay.deterministic());
  CHECK_EQ(replay.config().seed, std::uint64_t{9});
  CHECK(replay.config().ask_timeout == 250ms);
  ActorSystem threaded;
  CHECK(!threaded.deterministic());
  CHECK_EQ(threaded.config().threads, 2u);
}
