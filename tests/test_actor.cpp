// Virtual actor runtime: lazy activation, tell / ask, passivation and
// snapshot reactivation, supervision, backpressure, the write-ahead log,
// deterministic replay and the threaded pool.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

#include "conforma/actor.hpp"
#include "conforma/kernel.hpp"
#include "conforma/space_file.hpp"
#include "test_framework.hpp"

using namespace conforma;
using namespace std::chrono_literals;

namespace {

SystemConfig det(std::uint64_t seed = 1) {
  SystemConfig config;
  config.deterministic = true;
  config.seed = seed;
  return config;
}

SystemConfig pool(unsigned threads) {
  SystemConfig config;
  config.threads = threads;
  return config;
}

ActorMessage msg(std::string type, std::vector<RuntimeValue> args = {}) {
  return ActorMessage{std::move(type), std::move(args), nullptr};
}

RuntimeValue int_value(std::int64_t v) { return RuntimeValue(v); }

/// State is one integer; the snapshot is that integer.
class Counter final : public Actor {
 public:
  explicit Counter(std::atomic<int>* constructed = nullptr) {
    if (constructed != nullptr) constructed->fetch_add(1);
  }
  RuntimeValue receive(ActorContext& ctx, const ActorMessage& m) override {
    if (m.type == "add") {
      value_ += m.args.at(0).as<std::int64_t>();
      return value_;
    }
    if (m.type == "get") return value_;
    if (m.type == "checkpoint") {
      ctx.checkpoint();
      return UnitV{};
    }
    if (m.type == "rand") return static_cast<std::int64_t>(ctx.rng().below(1000000));
    if (m.type == "boom") throw std::runtime_error("boom");
    if (m.type == "fatal") throw std::runtime_error("fatal");
    throw std::runtime_error("unknown message " + m.type);
  }
  std::string snapshot() const override { return serialize(ValueList{int_value(value_)}); }
  void restore(std::string_view bytes) override { value_ = deserialize_list(bytes).at(0).as<std::int64_t>(); }

 private:
  std::int64_t value_ = 0;
};

ActorFactory counter_factory(std::atomic<int>* constructed = nullptr) {
  return [constructed](const ActorId&) { return std::make_unique<Counter>(constructed); };
}

std::int64_t get(ActorSystem& system, const ActorId& id) { return system.ask_sync(id, msg("get")).as<std::int64_t>(); }

/// Collects lifecycle events as "kind actor".
struct EventLog {
  std::vector<std::string> lines;
  void attach(ActorSystem& system) {
    system.set_event_hook([this](const SystemEvent& e) {
      lines.push_back(std::string(to_string(e.kind)) + " " + e.actor.str());
    });
  }
};

}  // namespace

TEST(actor, lazy_activation_on_first_message) {
  std::atomic<int> constructed{0};
  ActorSystem system(det());
  system.register_virtual_actor("counter", counter_factory(&constructed));
  const ActorId id{"counter", "a"};

  CHECK(system.has_type("counter"));
  CHECK_EQ(constructed.load(), 0);
  CHECK(system.known_actors().empty());
  CHECK(system.stats(id).state == ActorState::Idle);

  CHECK(system.tell(id, msg("add", {int_value(5)})) == SendStatus::Accepted);
  // The message is queued; nothing was constructed yet.
  CHECK_EQ(constructed.load(), 0);
  CHECK(!system.is_active(id));
  CHECK_EQ(system.stats(id).mailbox, std::size_t{1});

  system.run_until_idle();
  CHECK_EQ(constructed.load(), 1);
  CHECK(system.is_active(id));
  CHECK_EQ(system.stats(id).activations, std::uint64_t{1});
  CHECK_EQ(system.stats(id).handled, std::uint64_t{1});
  CHECK_EQ(system.known_actors().size(), std::size_t{1});

  // A second actor of the same type is a different activation.
  CHECK_EQ(get(system, ActorId{"counter", "b"}), std::int64_t{0});
  CHECK_EQ(constructed.load(), 2);
  CHECK_EQ(get(system, id), std::int64_t{5});
}

TEST(actor, tell_and_ask) {
  ActorSystem system(det());
  system.register_virtual_actor("counter", counter_factory());
  const ActorId id{"counter", "a"};
  for (int i = 1; i <= 4; ++i) CHECK(system.tell(id, msg("add", {int_value(i)})) == SendStatus::Accepted);
  Reply reply = system.ask(id, msg("add", {int_value(10)}));
  CHECK_EQ(system.await(reply).as<std::int64_t>(), std::int64_t{20});
  CHECK_EQ(get(system, id), std::int64_t{20});
  CHECK_EQ(system.stats(id).handled, std::uint64_t{6});
}

TEST(actor, ask_propagates_the_handler_exception) {
  ActorSystem system(det());
  system.register_virtual_actor("counter", counter_factory());
  const ActorId id{"counter", "a"};
  Reply reply = system.ask(id, msg("boom"));
  std::string what;
  try {
    (void)system.await(reply);
  } catch (const std::runtime_error& e) {
    what = e.what();
  }
  CHECK_EQ(what, std::string("boom"));
  CHECK_EQ(system.stats(id).failures, std::uint64_t{1});
}

TEST(actor, idle_threads_of_the_pool_take_parts_of_loops) {
  // Without threads there is no one to help.
  ActorSystem alone(det());
  CHECK(alone.loops() == nullptr);
  // Four parts that wait for each other: this thread and the three of the pool are in them at
  // the same moment, or the loop does not end before the time is over.
  ActorSystem sys(pool(3));
  CHECK(sys.loops() != nullptr);
  CHECK_EQ(sys.loops()->helpers(), 3u);
  std::atomic<int> met{0};
  std::atomic<int> together{0};
  CHECK(sys.loops()->run(4, 1, [&](unsigned, std::size_t, std::size_t) {
    met.fetch_add(1, std::memory_order_acq_rel);
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (met.load(std::memory_order_acquire) < 4 && std::chrono::steady_clock::now() < end) std::this_thread::yield();
    if (met.load(std::memory_order_acquire) == 4) together.fetch_add(1, std::memory_order_relaxed);
  }));
  CHECK_EQ(together.load(), 4);
}

TEST(actor, unknown_type_is_refused) {
  EventLog log;  // declared first: the system still reports events while it shuts down
  ActorSystem system(det());
  log.attach(system);
  const ActorId id{"nothing", "x"};
  CHECK(system.tell(id, msg("add")) == SendStatus::UnknownType);
  Reply reply = system.ask(id, msg("get"));
  bool refused = false;
  try {
    (void)system.await(reply);
  } catch (const UnknownActorType&) {
    refused = true;
  }
  CHECK(refused);
  CHECK_EQ(log.lines.size(), std::size_t{2});
  CHECK_EQ(log.lines.at(0), std::string("dead-letter nothing/x"));
}

TEST(actor, explicit_passivation_and_snapshot_reactivation) {
  EventLog log;  // declared first: the system still reports events while it shuts down
  auto store = std::make_shared<InMemorySnapshotStore>();
  SystemConfig config = det();
  config.snapshots = store;
  ActorSystem system(config);
  log.attach(system);
  system.register_virtual_actor("counter", counter_factory());
  const ActorId id{"counter", "a"};

  system.tell(id, msg("add", {int_value(7)}));
  system.run_until_idle();
  CHECK_EQ(store->size(), std::size_t{0});

  Reply passivated = system.passivate(id);
  CHECK(system.await(passivated).as<bool>());
  CHECK(!system.is_active(id));
  CHECK(system.stats(id).state == ActorState::Passive);
  CHECK_EQ(store->size(), std::size_t{1});

  // Nothing to passivate now.
  Reply again = system.passivate(id);
  CHECK(!system.await(again).as<bool>());
  // An id that was never used.
  Reply never = system.passivate(ActorId{"counter", "never"});
  CHECK(!system.await(never).as<bool>());

  // The next message rebuilds the actor from its snapshot.
  CHECK_EQ(get(system, id), std::int64_t{7});
  CHECK(system.is_active(id));
  CHECK_EQ(system.stats(id).activations, std::uint64_t{2});
  CHECK_EQ(system.stats(id).passivations, std::uint64_t{1});

  const std::vector<std::string> want = {"activated counter/a", "passivated counter/a", "restored counter/a",
                                         "activated counter/a"};
  CHECK(log.lines == want);
}

TEST(actor, idle_passivation_by_sweep) {
  ActorSystem system(det());
  ActorOptions options;
  options.idle_timeout = 1s;
  system.register_virtual_actor("counter", counter_factory(), options);
  const ActorId id{"counter", "a"};
  system.tell(id, msg("add", {int_value(3)}));
  system.run_until_idle();

  system.advance_time(500ms);
  CHECK_EQ(system.sweep_idle(), std::size_t{0});
  system.advance_time(600ms);
  CHECK_EQ(system.sweep_idle(), std::size_t{1});
  CHECK(system.is_active(id));  // only requested so far
  system.run_until_idle();
  CHECK(system.stats(id).state == ActorState::Passive);
  CHECK_EQ(get(system, id), std::int64_t{3});

  // A request that finds new work waiting is dropped.
  system.advance_time(2s);
  CHECK_EQ(system.sweep_idle(), std::size_t{1});
  system.tell(id, msg("add", {int_value(1)}));
  system.run_until_idle();
  CHECK(system.is_active(id));
  CHECK_EQ(system.stats(id).passivations, std::uint64_t{1});
  CHECK_EQ(get(system, id), std::int64_t{4});
}

TEST(actor, pinned_actor_is_never_passivated) {
  ActorSystem system(det());
  ActorOptions options;
  options.idle_timeout = 1s;
  options.pinned = true;
  system.register_virtual_actor("counter", counter_factory(), options);
  const ActorId id{"counter", "a"};
  system.tell(id, msg("add", {int_value(3)}));
  system.run_until_idle();
  system.advance_time(10s);
  CHECK_EQ(system.sweep_idle(), std::size_t{0});
  Reply reply = system.passivate(id);
  CHECK(!system.await(reply).as<bool>());
  CHECK(system.is_active(id));
}

TEST(actor, restart_restores_the_last_good_snapshot) {
  EventLog log;  // declared first: the system still reports events while it shuts down
  ActorSystem system(det());
  log.attach(system);
  system.register_virtual_actor("counter", counter_factory());  // default policy: restart
  const ActorId id{"counter", "a"};
  system.tell(id, msg("add", {int_value(5)}));
  system.tell(id, msg("checkpoint"));
  system.tell(id, msg("add", {int_value(3)}));  // 8, not checkpointed
  system.tell(id, msg("boom"));
  system.run_until_idle();
  CHECK(system.stats(id).state == ActorState::Passive);  // awaiting re-activation
  CHECK_EQ(system.stats(id).restarts, std::uint64_t{1});
  CHECK_EQ(get(system, id), std::int64_t{5});
  const std::vector<std::string> want = {"activated counter/a", "failed counter/a", "restarted counter/a",
                                         "restored counter/a", "activated counter/a"};
  CHECK(log.lines == want);
}

TEST(actor, restart_can_reset_to_fresh_state) {
  ActorSystem system(det());
  ActorOptions options;
  options.restore_snapshot_on_restart = false;
  system.register_virtual_actor("counter", counter_factory(), options);
  const ActorId id{"counter", "a"};
  system.tell(id, msg("add", {int_value(5)}));
  system.tell(id, msg("checkpoint"));
  system.tell(id, msg("boom"));
  system.run_until_idle();
  CHECK_EQ(get(system, id), std::int64_t{0});
}

TEST(actor, stopped_after_max_restarts) {
  ActorSystem system(det());
  ActorOptions options;
  options.max_restarts = 2;
  system.register_virtual_actor("counter", counter_factory(), options);
  const ActorId id{"counter", "a"};
  for (int i = 0; i < 3; ++i) system.tell(id, msg("boom"));
  system.run_until_idle();
  CHECK(system.stats(id).state == ActorState::Stopped);
  CHECK_EQ(system.stats(id).restarts, std::uint64_t{2});
  CHECK_EQ(system.stats(id).failures, std::uint64_t{3});
  CHECK(system.tell(id, msg("add", {int_value(1)})) == SendStatus::Stopped);
  Reply reply = system.ask(id, msg("get"));
  bool stopped = false;
  try {
    (void)system.await(reply);
  } catch (const ActorStopped&) {
    stopped = true;
  }
  CHECK(stopped);
  CHECK_EQ(system.root_failures().size(), std::size_t{1});
  CHECK(system.root_failures().at(0).actor == id);
}

TEST(actor, stop_policy_rejects_queued_messages) {
  ActorSystem system(det());
  ActorOptions options;
  options.on_failure = SupervisorDirective::Stop;
  system.register_virtual_actor("counter", counter_factory(), options);
  const ActorId id{"counter", "a"};
  system.tell(id, msg("boom"));
  Reply queued = system.ask(id, msg("get"));  // accepted before the failure
  bool stopped = false;
  try {
    (void)system.await(queued);
  } catch (const ActorStopped&) {
    stopped = true;
  }
  CHECK(stopped);
  CHECK(system.stats(id).state == ActorState::Stopped);
  CHECK(system.root_failures().empty());  // a stop policy is not an unhandled failure
}

namespace {

/// Decides by the error text; counts what it saw.
class Supervisor final : public Actor {
 public:
  RuntimeValue receive(ActorContext&, const ActorMessage& m) override {
    if (m.type == "seen") return seen_;
    return UnitV{};
  }
  SupervisorDirective on_child_failure(ActorContext&, const ActorId&, const std::string& error) override {
    ++seen_;
    if (error == "boom") return SupervisorDirective::Restart;
    if (error == "fatal") return SupervisorDirective::Stop;
    return SupervisorDirective::Escalate;
  }

 private:
  std::int64_t seen_ = 0;
};

}  // namespace

TEST(actor, escalation_to_a_supervisor) {
  EventLog log;  // declared first: the system still reports events while it shuts down
  ActorSystem system(det());
  log.attach(system);
  system.register_virtual_actor("sup", [](const ActorId&) { return std::make_unique<Supervisor>(); });
  ActorOptions options;
  options.on_failure = SupervisorDirective::Escalate;
  options.supervisor = ActorId{"sup", "root"};
  system.register_virtual_actor("counter", counter_factory(), options);
  const ActorId a{"counter", "a"};
  const ActorId b{"counter", "b"};

  system.tell(a, msg("add", {int_value(2)}));
  system.tell(a, msg("checkpoint"));
  system.tell(a, msg("boom"));
  system.tell(a, msg("add", {int_value(1)}));  // waits for the supervisor's decision
  system.run_until_idle();
  CHECK_EQ(system.stats(a).restarts, std::uint64_t{1});
  CHECK_EQ(get(system, a), std::int64_t{3});  // snapshot 2, then the queued add

  system.tell(b, msg("fatal"));
  system.run_until_idle();
  CHECK(system.stats(b).state == ActorState::Stopped);
  CHECK(system.stats(a).state == ActorState::Active);
  CHECK_EQ(system.ask_sync(ActorId{"sup", "root"}, msg("seen")).as<std::int64_t>(), std::int64_t{2});
  CHECK(system.root_failures().empty());

  bool escalated = false;
  for (const std::string& line : log.lines) escalated = escalated || line == "escalated counter/a";
  CHECK(escalated);
}

TEST(actor, escalation_climbs_the_supervision_tree) {
  ActorSystem system(det());
  // leaf -> mid (always escalates: unknown error text) -> top (stops on "fatal").
  ActorOptions mid_options;
  mid_options.supervisor = ActorId{"top", "t"};
  system.register_virtual_actor("top", [](const ActorId&) { return std::make_unique<Supervisor>(); });
  system.register_virtual_actor(
      "mid",
      [](const ActorId&) {
        struct AlwaysEscalate final : Actor {
          RuntimeValue receive(ActorContext&, const ActorMessage&) override { return UnitV{}; }
        };
        return std::make_unique<AlwaysEscalate>();
      },
      mid_options);
  ActorOptions leaf_options;
  leaf_options.on_failure = SupervisorDirective::Escalate;
  leaf_options.supervisor = ActorId{"mid", "m"};
  system.register_virtual_actor("counter", counter_factory(), leaf_options);

  const ActorId leaf{"counter", "leaf"};
  system.tell(leaf, msg("fatal"));
  system.run_until_idle();
  CHECK(system.stats(leaf).state == ActorState::Stopped);
  CHECK_EQ(system.ask_sync(ActorId{"top", "t"}, msg("seen")).as<std::int64_t>(), std::int64_t{1});
  CHECK(system.root_failures().empty());
}

TEST(actor, escalation_without_a_supervisor_reaches_the_root) {
  ActorSystem system(det());
  ActorOptions options;
  options.on_failure = SupervisorDirective::Escalate;
  system.register_virtual_actor("counter", counter_factory(), options);
  const ActorId id{"counter", "a"};
  system.tell(id, msg("boom"));
  system.run_until_idle();
  CHECK(system.stats(id).state == ActorState::Stopped);
  CHECK_EQ(system.root_failures().size(), std::size_t{1});
  CHECK_EQ(system.root_failures().at(0).error, std::string("boom"));
}

namespace {

/// Appends "key:arg" to a log owned by the test (deterministic mode only).
class Logger final : public Actor {
 public:
  Logger(std::vector<std::string>* log, std::string key) : log_(log), key_(std::move(key)) {}
  RuntimeValue receive(ActorContext&, const ActorMessage& m) override {
    log_->push_back(key_ + ":" + m.args.at(0).to_string());
    return UnitV{};
  }

 private:
  std::vector<std::string>* log_;
  std::string key_;
};

std::vector<std::string> interleaving(std::uint64_t seed) {
  std::vector<std::string> log;
  ActorSystem system(det(seed));
  system.register_virtual_actor("logger",
                                [&log](const ActorId& id) { return std::make_unique<Logger>(&log, id.key); });
  for (int round = 0; round < 6; ++round) {
    for (const char* key : {"a", "b", "c", "d", "e"}) {
      system.tell(ActorId{"logger", key}, msg("m", {int_value(round)}));
    }
  }
  system.run_until_idle();
  return log;
}

}  // namespace

TEST(actor, deterministic_mode_replays_the_same_interleaving) {
  const std::vector<std::string> first = interleaving(7);
  CHECK_EQ(first.size(), std::size_t{30});
  CHECK(first == interleaving(7));
  CHECK(first != interleaving(8));
  // Whatever the interleaving, each mailbox is first-in first-out.
  for (const std::uint64_t seed : {std::uint64_t{7}, std::uint64_t{8}}) {
    const std::vector<std::string> log = interleaving(seed);
    for (const char* key : {"a", "b", "c", "d", "e"}) {
      int expected = 0;
      for (const std::string& line : log) {
        if (line.rfind(std::string(key) + ":", 0) != 0) continue;
        CHECK_EQ(line, std::string(key) + ":" + std::to_string(expected));
        ++expected;
      }
      CHECK_EQ(expected, 6);
    }
  }
}

namespace {

/// Forwards "get" to a counter and waits for the answer inside its handler.
class Relay final : public Actor {
 public:
  RuntimeValue receive(ActorContext& ctx, const ActorMessage& m) override {
    if (m.type == "via") return ctx.ask_sync(m.args.at(0).as<ActorId>(), ActorMessage{"get", {}, nullptr});
    if (m.type == "ping") return ctx.ask_sync(m.args.at(0).as<ActorId>(), ActorMessage{"ping", {ctx.self()}, nullptr});
    return UnitV{};
  }
};

}  // namespace

TEST(actor, ask_inside_a_handler) {
  for (const bool deterministic : {true, false}) {
    ActorSystem system(deterministic ? det() : pool(1));  // one worker: the handler must help
    system.register_virtual_actor("counter", counter_factory());
    system.register_virtual_actor("relay", [](const ActorId&) { return std::make_unique<Relay>(); });
    const ActorId counter{"counter", "a"};
    system.tell(counter, msg("add", {int_value(9)}));
    const RuntimeValue seen = system.ask_sync(ActorId{"relay", "r"}, msg("via", {RuntimeValue(counter)}));
    CHECK_EQ(seen.as<std::int64_t>(), std::int64_t{9});
  }
}

TEST(actor, a_cycle_of_asks_is_reported_in_deterministic_mode) {
  ActorSystem system(det());
  system.register_virtual_actor("relay", [](const ActorId&) { return std::make_unique<Relay>(); });
  const ActorId a{"relay", "a"};
  const ActorId b{"relay", "b"};
  // a asks b to ping a, while a is still inside its handler.
  Reply reply = system.ask(a, msg("ping", {RuntimeValue(b)}));
  bool timed_out = false;
  try {
    (void)system.await(reply);
  } catch (const AskTimeout&) {
    timed_out = true;
  }
  CHECK(timed_out);
}

TEST(actor, bounded_mailbox_makes_room_in_deterministic_mode) {
  ActorSystem system(det());
  ActorOptions options;
  options.mailbox_capacity = 2;
  system.register_virtual_actor("counter", counter_factory(), options);
  const ActorId id{"counter", "a"};
  for (int i = 0; i < 10; ++i) {
    // A full mailbox makes the sender run the receiver until there is room.
    CHECK(system.tell(id, msg("add", {int_value(1)})) == SendStatus::Accepted);
    CHECK(system.stats(id).mailbox <= std::size_t{2});
  }
  CHECK_EQ(get(system, id), std::int64_t{10});
}

namespace {

struct Gate {
  std::atomic<bool> entered{false};
  std::atomic<bool> open{false};
};

/// "block" holds the mailbox until the test opens the gate.
class Blocker final : public Actor {
 public:
  explicit Blocker(Gate* gate) : gate_(gate) {}
  RuntimeValue receive(ActorContext&, const ActorMessage& m) override {
    if (m.type == "block") {
      gate_->entered.store(true);
      while (!gate_->open.load()) std::this_thread::sleep_for(100us);
    }
    return ++handled_;
  }

 private:
  Gate* gate_;
  std::int64_t handled_ = 0;
};

bool wait_for(const std::function<bool()>& done, std::chrono::milliseconds limit = 5000ms) {
  const auto deadline = std::chrono::steady_clock::now() + limit;
  while (!done()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(200us);
  }
  return true;
}

}  // namespace

TEST(actor, bounded_mailbox_backpressure_and_ask_timeout_in_the_pool) {
  Gate gate;
  SystemConfig config = pool(2);
  config.send_timeout = 20ms;
  ActorSystem system(config);
  ActorOptions options;
  options.mailbox_capacity = 1;
  system.register_virtual_actor("blocker", [&gate](const ActorId&) { return std::make_unique<Blocker>(&gate); },
                                options);
  const ActorId id{"blocker", "a"};

  CHECK(system.tell(id, msg("block")) == SendStatus::Accepted);
  CHECK(wait_for([&gate] { return gate.entered.load(); }));  // taken off the mailbox, handler running
  Reply queued = system.ask(id, msg("next"));  // fills the one slot
  CHECK(system.tell(id, msg("overflow")) == SendStatus::MailboxFull);

  bool timed_out = false;
  try {
    (void)system.await(queued, 20ms);
  } catch (const AskTimeout&) {
    timed_out = true;
  }
  CHECK(timed_out);

  gate.open.store(true);
  CHECK_EQ(system.await(queued).as<std::int64_t>(), std::int64_t{2});
  system.run_until_idle();
  CHECK_EQ(system.stats(id).handled, std::uint64_t{2});
}

TEST(actor, no_message_is_left_behind_when_an_actor_hands_back_its_turn) {
  // Actors whose handler does nothing empty their mailboxes and give up their turns over and
  // over, while threads send to them: each send that lands just as an actor gives up its turn
  // must still be run. (A send that put its message in the mailbox and saw the actor still
  // scheduled, while the actor saw its mailbox empty, would leave the message there for good,
  // and the system would never be idle.)
  ActorSystem system(pool(3));
  system.register_virtual_actor("counter", counter_factory());
  constexpr int kActors = 64;
  constexpr int kSenders = 3;
  constexpr int kEach = 400000;
  std::vector<std::thread> senders;
  for (int t = 0; t < kSenders; ++t) {
    senders.emplace_back([&system, t] {
      // After each send a pause whose length goes round from none to about the time an actor
      // takes for one message, so that sends land at every moment of its giving up its turn.
      std::atomic<std::uint64_t> sink{0};
      for (int i = 0; i < kEach; ++i) {
        const ActorId to{"counter", std::to_string((i + t * 17) % kActors)};
        while (system.tell(to, msg("add", {int_value(1)})) != SendStatus::Accepted) std::this_thread::yield();
        const int pause = (i * 7 + t * 13) % 300;
        for (int k = 0; k < pause; ++k) sink.fetch_add(1, std::memory_order_relaxed);
      }
    });
  }
  for (std::thread& t : senders) t.join();
  const auto handled = [&system] {
    std::uint64_t n = 0;
    for (int a = 0; a < kActors; ++a) n += system.stats(ActorId{"counter", std::to_string(a)}).handled;
    return n;
  };
  const auto total = static_cast<std::uint64_t>(kSenders) * kEach;
  CHECK(wait_for([&] { return handled() == total; }, 60s));
  CHECK_EQ(handled(), total);
}

TEST(actor, write_ahead_log_and_replay) {
  auto wal = std::make_shared<InMemoryWal>();
  const ActorId a{"counter", "a"};
  const ActorId b{"counter", "b"};
  {
    SystemConfig config = det(3);
    config.wal = wal;
    ActorSystem system(config);
    system.register_virtual_actor("counter", counter_factory());
    system.tell(a, msg("add", {int_value(4)}));
    system.tell(b, msg("add", {int_value(10)}));
    system.tell(a, msg("add", {int_value(6)}));
    system.run_until_idle();
    CHECK_EQ(get(system, a), std::int64_t{10});  // logged too (an ask)
  }
  const std::vector<WalRecord> records = wal->records();
  CHECK_EQ(records.size(), std::size_t{4});
  std::uint64_t last = 0;
  for (const WalRecord& record : records) {
    CHECK(record.seq > last);
    last = record.seq;
  }
  CHECK(records.back().is_ask);
  CHECK_EQ(records.back().message.type, std::string("get"));

  ActorSystem fresh(det(99));  // another scheduling seed: the log fixes the order
  fresh.register_virtual_actor("counter", counter_factory());
  fresh.replay(records);
  CHECK_EQ(get(fresh, a), std::int64_t{10});
  CHECK_EQ(get(fresh, b), std::int64_t{10});
}

TEST(actor, file_snapshot_store_and_file_wal) {
  const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("conforma-test-actor-" + std::to_string(::getpid()));
  std::filesystem::remove_all(dir);
  const ActorId odd{"counter", "a/b c%d"};  // characters that cannot be file names as they are
  {
    auto store = std::make_shared<FileSnapshotStore>((dir / "snap").string());
    auto wal = std::make_shared<FileWal>((dir / "wal.log").string());
    SystemConfig config = det();
    config.snapshots = store;
    config.wal = wal;
    ActorSystem system(config);
    system.register_virtual_actor("counter", counter_factory());
    system.tell(odd, msg("add", {int_value(41)}));
    system.tell(odd, msg("add", {int_value(1)}));
    system.run_until_idle();
    Reply done = system.passivate(odd);
    CHECK(system.await(done).as<bool>());
    CHECK(std::filesystem::exists(store->path_for(odd)));
    CHECK(store->load(odd).has_value());
    CHECK(!store->load(ActorId{"counter", "other"}).has_value());
  }
  {
    // A new process would see the same files.
    SystemConfig config = det();
    config.snapshots = std::make_shared<FileSnapshotStore>((dir / "snap").string());
    ActorSystem system(config);
    system.register_virtual_actor("counter", counter_factory());
    CHECK_EQ(get(system, odd), std::int64_t{42});
  }
  const std::vector<WalRecord> records = FileWal::read((dir / "wal.log").string());
  CHECK_EQ(records.size(), std::size_t{2});
  CHECK(records.at(0).target == odd);
  CHECK_EQ(records.at(0).message.type, std::string("add"));
  CHECK_EQ(records.at(0).message.args.at(0).as<std::int64_t>(), std::int64_t{41});
  CHECK(!records.at(1).is_ask);

  FileSnapshotStore store((dir / "snap").string());
  store.erase(odd);
  CHECK(!store.load(odd).has_value());
  std::filesystem::remove_all(dir);
}

TEST(actor, the_actor_random_stream_survives_passivation) {
  const ActorId id{"counter", "a"};
  std::vector<std::int64_t> plain;
  std::vector<std::int64_t> passivated;
  for (const bool passivate : {false, true}) {
    ActorSystem system(det(5));
    system.register_virtual_actor("counter", counter_factory());
    std::vector<std::int64_t>& out = passivate ? passivated : plain;
    out.push_back(system.ask_sync(id, msg("rand")).as<std::int64_t>());
    if (passivate) {
      Reply done = system.passivate(id);
      CHECK(system.await(done).as<bool>());
    }
    out.push_back(system.ask_sync(id, msg("rand")).as<std::int64_t>());
  }
  CHECK(plain == passivated);
  CHECK(plain.at(0) != plain.at(1));

  ActorSystem other(det(6));  // another system seed: another stream
  other.register_virtual_actor("counter", counter_factory());
  CHECK(other.ask_sync(id, msg("rand")).as<std::int64_t>() != plain.at(0));
}

TEST(actor, shutdown_passivates_and_fails_pending_asks) {
  auto store = std::make_shared<InMemorySnapshotStore>();
  SystemConfig config = det();
  config.snapshots = store;
  ActorSystem system(config);
  system.register_virtual_actor("counter", counter_factory());
  const ActorId id{"counter", "a"};
  system.tell(id, msg("add", {int_value(2)}));
  system.run_until_idle();
  Reply pending = system.ask(id, msg("get"));  // never processed
  system.shutdown();
  bool failed = false;
  try {
    (void)pending.get();
  } catch (const ActorStopped&) {
    failed = true;
  }
  CHECK(failed);
  CHECK_EQ(store->size(), std::size_t{1});
  CHECK(system.tell(id, msg("add", {int_value(1)})) == SendStatus::ShuttingDown);
}

namespace {

struct Probe {
  std::atomic<int> inside{0};
  std::atomic<int> max_inside{0};
};

/// Counts with a plain integer; the probe sees whether two threads were ever
/// inside the handler of one actor at the same time.
class Guarded final : public Actor {
 public:
  explicit Guarded(Probe* probe) : probe_(probe) {}
  RuntimeValue receive(ActorContext&, const ActorMessage&) override {
    const int now = probe_->inside.fetch_add(1) + 1;
    int seen = probe_->max_inside.load();
    while (now > seen && !probe_->max_inside.compare_exchange_weak(seen, now)) {
    }
    ++count_;
    probe_->inside.fetch_sub(1);
    return count_;
  }

 private:
  Probe* probe_;
  std::int64_t count_ = 0;
};

}  // namespace

TEST(actor, a_mailbox_runs_on_one_thread_at_a_time) {
  Probe probe;
  ActorSystem system(pool(4));
  system.register_virtual_actor("guarded", [&probe](const ActorId&) { return std::make_unique<Guarded>(&probe); });
  const ActorId id{"guarded", "one"};
  const int senders = 4;
  const int each = 2000;
  std::vector<std::thread> threads;
  for (int s = 0; s < senders; ++s) {
    threads.emplace_back([&system, &id] {
      for (int i = 0; i < each; ++i) (void)system.tell(id, ActorMessage{"tick", {}, nullptr});
    });
  }
  for (std::thread& thread : threads) thread.join();
  system.run_until_idle();
  CHECK_EQ(system.ask_sync(id, msg("tick")).as<std::int64_t>(), std::int64_t{senders * each + 1});
  CHECK_EQ(probe.max_inside.load(), 1);
  CHECK_EQ(system.stats(id).activations, std::uint64_t{1});
}

TEST(actor, many_actors_in_the_pool) {
  ActorSystem system(pool(4));
  system.register_virtual_actor("counter", counter_factory());
  const int actors = 64;
  const int senders = 4;
  const int rounds = 50;
  std::vector<std::thread> threads;
  for (int s = 0; s < senders; ++s) {
    threads.emplace_back([&system] {
      for (int r = 0; r < rounds; ++r) {
        for (int a = 0; a < actors; ++a) {
          (void)system.tell(ActorId{"counter", std::to_string(a)}, msg("add", {int_value(1)}));
        }
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  system.run_until_idle();
  std::int64_t total = 0;
  for (int a = 0; a < actors; ++a) total += get(system, ActorId{"counter", std::to_string(a)});
  CHECK_EQ(total, std::int64_t{actors * senders * rounds});
  CHECK_EQ(system.known_actors().size(), static_cast<std::size_t>(actors));
}

TEST(actor, the_sweeper_thread_passivates_idle_actors) {
  SystemConfig config = pool(2);
  config.sweep_interval = 2ms;
  ActorSystem system(config);
  ActorOptions options;
  options.idle_timeout = 5ms;
  system.register_virtual_actor("counter", counter_factory(), options);
  const ActorId id{"counter", "a"};
  system.tell(id, msg("add", {int_value(11)}));
  CHECK(wait_for([&system, &id] { return system.stats(id).passivations >= 1; }));
  CHECK_EQ(get(system, id), std::int64_t{11});  // reactivated from the snapshot
  CHECK(system.stats(id).activations >= 2);
}

// --- waiting inside a handler ---------------------------------------------------

namespace {

/// A tree of asks: an actor whose key is shorter than three letters asks its two
/// children ("r" -> "r0", "r1" -> "r00", ...) and adds their answers; a leaf answers 1.
class Adder final : public Actor {
 public:
  RuntimeValue receive(ActorContext& ctx, const ActorMessage& m) override {
    if (m.type != "total") return UnitV{};
    const std::string& key = ctx.self().key;
    if (key.size() >= 3) return std::int64_t{1};
    std::int64_t sum = 0;
    for (const char* child : {"0", "1"}) {
      sum += ctx.ask_sync(ActorId{"adder", key + child}, ActorMessage{"total", {}, nullptr}).as<std::int64_t>();
    }
    return sum;
  }
};

/// "loose" awaits a reply without saying whom it waits for.
class Waiter final : public Actor {
 public:
  RuntimeValue receive(ActorContext& ctx, const ActorMessage& m) override {
    if (m.type != "loose") return UnitV{};
    Reply reply = ctx.ask(m.args.at(0).as<ActorId>(), ActorMessage{"get", {}, nullptr});
    return ctx.system().await(reply);
  }
};

/// Requests from outside for every level of the tree at once: 4 from the root, 2 from
/// a middle actor, 1 from a leaf.
void ask_the_whole_tree(ActorSystem& system) {
  system.register_virtual_actor("adder", [](const ActorId&) { return std::make_unique<Adder>(); });
  std::vector<std::pair<std::int64_t, Reply>> replies;
  for (int round = 0; round < 3; ++round) {
    replies.emplace_back(4, system.ask(ActorId{"adder", "r"}, msg("total")));
    replies.emplace_back(2, system.ask(ActorId{"adder", "r0"}, msg("total")));
    replies.emplace_back(1, system.ask(ActorId{"adder", "r01"}, msg("total")));
    replies.emplace_back(2, system.ask(ActorId{"adder", "r1"}, msg("total")));
  }
  for (auto& [expected, reply] : replies) CHECK_EQ(system.await(reply).as<std::int64_t>(), expected);
}

}  // namespace

TEST(actor, a_waiting_handler_runs_only_the_actor_it_waits_for) {
  // Middle actors and leaves have requests of their own queued while a parent waits for
  // them. Whichever actor the seeded scheduler picks first, a waiting handler steps only
  // the actor it asked, so no handler ends up waiting for one that is suspended beneath it.
  for (std::uint64_t seed = 1; seed <= 25; ++seed) {
    ActorSystem system(det(seed));
    ask_the_whole_tree(system);
  }
}

TEST(actor, a_tree_of_asks_completes_in_small_pools) {
  // With one worker the whole tree runs on the stack of the thread that waits.
  for (const unsigned threads : {1u, 2u, 4u}) {
    ActorSystem system(pool(threads));
    ask_the_whole_tree(system);
  }
}

TEST(actor, an_unnamed_wait_runs_only_actors_that_never_wait) {
  SystemConfig config = pool(1);
  config.ask_timeout = 1s;
  ActorSystem system(config);
  ActorOptions leaf;
  leaf.never_waits = true;
  system.register_virtual_actor("leaf", counter_factory(), leaf);
  system.register_virtual_actor("counter", counter_factory());
  system.register_virtual_actor("waiter", [](const ActorId&) { return std::make_unique<Waiter>(); });
  // The only worker is inside the waiter's handler. It may run an actor that promises
  // never to wait, so the reply arrives.
  system.tell(ActorId{"leaf", "a"}, msg("add", {int_value(5)}));
  CHECK_EQ(system.ask_sync(ActorId{"waiter", "w"}, msg("loose", {RuntimeValue(ActorId{"leaf", "a"})})).as<std::int64_t>(),
           std::int64_t{5});
  // An ordinary actor is not run on top of a waiting handler, and no other thread exists:
  // the wait ends in an error after the timeout instead of in a deadlock.
  bool failed = false;
  const auto started = std::chrono::steady_clock::now();
  try {
    (void)system.ask_sync(ActorId{"waiter", "w2"}, msg("loose", {RuntimeValue(ActorId{"counter", "b"})}));
  } catch (const ActorError&) {
    failed = true;
  }
  CHECK(failed);
  CHECK(std::chrono::steady_clock::now() - started < 4s);
}

TEST(actor, a_cycle_of_asks_times_out_in_the_pool) {
  SystemConfig config = pool(2);
  config.ask_timeout = 500ms;
  ActorSystem system(config);
  system.register_virtual_actor("relay", [](const ActorId&) { return std::make_unique<Relay>(); });
  bool failed = false;
  const auto started = std::chrono::steady_clock::now();
  try {
    (void)system.ask_sync(ActorId{"relay", "a"}, msg("ping", {RuntimeValue(ActorId{"relay", "b"})}));
  } catch (const ActorError&) {
    failed = true;
  }
  CHECK(failed);
  CHECK(std::chrono::steady_clock::now() - started < 4s);
}

// --- no locks: replies, the directory, the stores and the logs under threads ------

TEST(actor, a_reply_is_answered_once_and_taken_once) {
  Reply empty;
  CHECK(!empty.valid());
  CHECK(!empty.ready());
  CHECK(!empty.wait_for(1ms));

  auto cell = std::make_shared<ReplyCell>();
  Reply reply(cell);
  Reply same = reply;  // a copy shares the reply
  CHECK(reply == same);
  CHECK(reply.valid());
  CHECK(!reply.ready());
  CHECK(!cell->answered());
  const auto t0 = std::chrono::steady_clock::now();
  CHECK(!reply.wait_for(30ms));  // nobody answers: the wait ends by itself
  CHECK(std::chrono::steady_clock::now() - t0 >= 20ms);

  CHECK(cell->set_value(int_value(7)));
  CHECK(!cell->set_value(int_value(8)));  // the first answer stands
  CHECK(!cell->set_error(std::make_exception_ptr(ActorError("late"))));
  CHECK(cell->answered());
  CHECK(reply.ready());
  CHECK(reply.wait_for(0ns));
  CHECK_EQ(reply.get().as<std::int64_t>(), std::int64_t{7});
  CHECK(!reply.valid());
  CHECK(!same.valid());
  bool again = false;
  try {
    (void)same.get();
  } catch (const std::runtime_error&) {
    again = true;
  }
  CHECK(again);

  Reply failed = Reply::failed(std::make_exception_ptr(MailboxFull("full")));
  CHECK(failed.ready());
  bool threw = false;
  try {
    (void)failed.get();
  } catch (const MailboxFull&) {
    threw = true;
  }
  CHECK(threw);
  CHECK_EQ(Reply::of(int_value(3)).get().as<std::int64_t>(), std::int64_t{3});
}

TEST(actor, a_thread_spinning_on_a_reply_sees_the_answer) {
  for (int round = 0; round < 200; ++round) {
    auto cell = std::make_shared<ReplyCell>();
    std::atomic<int> got{0};
    std::vector<std::thread> waiters;
    for (int w = 0; w < 3; ++w) {
      waiters.emplace_back([cell, &got] {
        Reply reply(cell);
        if (reply.wait_for(std::chrono::seconds(20))) got.fetch_add(1);
      });
    }
    // Some rounds answer while the waiters still pause, others once they give their time away.
    if (round % 4 == 0) std::this_thread::sleep_for(1ms);
    std::atomic<int> winners{0};
    std::vector<std::thread> answerers;
    for (int a = 0; a < 2; ++a) {
      answerers.emplace_back([cell, a, &winners] {
        if (cell->set_value(int_value(a))) winners.fetch_add(1);
      });
    }
    for (std::thread& t : answerers) t.join();
    for (std::thread& t : waiters) t.join();
    CHECK_EQ(winners.load(), 1);
    CHECK_EQ(got.load(), 3);
    const std::int64_t value = Reply(cell).get().as<std::int64_t>();
    CHECK(value == 0 || value == 1);
  }
}

TEST(actor, the_directory_takes_new_actors_from_many_threads_at_once) {
  // Eight threads send one message to each of the same 3,001 ids, each thread
  // in an order of its own, so an id is created by several threads at the same
  // moment. Each id must end up as exactly one actor that has handled all eight.
  const int threads = 8;
  const int ids = 3001;  // a prime: every step 2t+1 below visits each id once
  ActorSystem system(pool(4));
  system.register_virtual_actor("counter", counter_factory());
  std::vector<std::thread> senders;
  std::atomic<int> refused{0};
  for (int t = 0; t < threads; ++t) {
    senders.emplace_back([&system, &refused, t] {
      for (int i = 0; i < ids; ++i) {
        const int k = (i * (2 * t + 1) + 37 * t) % ids;
        if (system.tell(ActorId{"counter", "k" + std::to_string(k)}, msg("add", {int_value(1)})) !=
            SendStatus::Accepted) {
          refused.fetch_add(1);
        }
      }
    });
  }
  for (std::thread& t : senders) t.join();
  system.run_until_idle();
  CHECK_EQ(refused.load(), 0);
  const std::vector<ActorId> known = system.known_actors();
  CHECK_EQ(known.size(), static_cast<std::size_t>(ids));
  CHECK(std::is_sorted(known.begin(), known.end()));
  CHECK(std::adjacent_find(known.begin(), known.end()) == known.end());
  std::int64_t sum = 0;
  bool each_once = true;
  for (int i = 0; i < ids; ++i) {
    const ActorId id{"counter", "k" + std::to_string(i)};
    const std::int64_t value = get(system, id);
    sum += value;
    each_once = each_once && value == threads && system.stats(id).activations == 1;
  }
  CHECK(each_once);
  CHECK_EQ(sum, static_cast<std::int64_t>(threads) * ids);
  CHECK(system.stats(ActorId{"counter", "never"}).state == ActorState::Idle);
  CHECK(!system.is_active(ActorId{"nothing", "k1"}));
}

TEST(actor, one_type_name_is_registered_once_even_by_threads_at_the_same_moment) {
  for (int round = 0; round < 50; ++round) {
    ActorSystem system(det());
    std::atomic<int> registered{0};
    std::atomic<int> turned_down{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 6; ++t) {
      threads.emplace_back([&] {
        try {
          system.register_virtual_actor("counter", counter_factory());
          registered.fetch_add(1);
        } catch (const ActorError&) {
          turned_down.fetch_add(1);
        }
      });
    }
    for (std::thread& t : threads) t.join();
    CHECK_EQ(registered.load(), 1);
    CHECK_EQ(turned_down.load(), 5);
    CHECK(system.has_type("counter"));
    CHECK(!system.has_type("count"));
    CHECK_EQ(get(system, ActorId{"counter", "a"}), std::int64_t{0});
  }
}

TEST(actor, the_snapshot_store_serves_many_threads) {
  InMemorySnapshotStore store;
  const int threads = 6;
  const int rounds = 4000;
  std::atomic<int> wrong{0};
  std::vector<std::thread> workers;
  for (int t = 0; t < threads; ++t) {
    workers.emplace_back([&store, &wrong, t] {
      // Each thread owns the ids "own/<t>/..." and shares "shared/0..7" with the others.
      for (int i = 0; i < rounds; ++i) {
        const ActorId own{"own", std::to_string(t) + "/" + std::to_string(i % 50)};
        const std::string text = "t" + std::to_string(t) + "-" + std::to_string(i);
        store.save(own, text);
        const auto back = store.load(own);
        if (!back || *back != text) wrong.fetch_add(1);
        const ActorId shared{"shared", std::to_string(i % 8)};
        store.save(shared, std::string(static_cast<std::size_t>(64 + i % 7), static_cast<char>('a' + t)));
        if (const auto seen = store.load(shared)) {
          // Whole values only: one writer's letter, repeated.
          const bool whole = !seen->empty() && seen->find_first_not_of(seen->front()) == std::string::npos;
          if (!whole) wrong.fetch_add(1);
        }
        if (i % 5 == 0) store.erase(shared);
      }
    });
  }
  for (std::thread& w : workers) w.join();
  CHECK_EQ(wrong.load(), 0);
  for (int k = 0; k < 8; ++k) store.erase(ActorId{"shared", std::to_string(k)});
  CHECK_EQ(store.size(), static_cast<std::size_t>(threads) * 50);
  CHECK(!store.load(ActorId{"shared", "3"}).has_value());
  CHECK(!store.load(ActorId{"own", "9/0"}).has_value());
  store.erase(ActorId{"own", "0/0"});
  store.erase(ActorId{"own", "0/0"});  // erasing twice counts once
  CHECK_EQ(store.size(), static_cast<std::size_t>(threads) * 50 - 1);
}

TEST(actor, the_logs_keep_every_record_of_many_threads) {
  const int threads = 6;
  const int each = 2000;
  const auto path = (std::filesystem::temp_directory_path() / ("conforma_wal_threads-" + std::to_string(::getpid()) + ".log")).string();
  std::filesystem::remove(path);
  InMemoryWal memory;
  {
    FileWal file(path);
    std::vector<std::thread> writers;
    for (int t = 0; t < threads; ++t) {
      writers.emplace_back([&memory, &file, t] {
        for (int i = 0; i < each; ++i) {
          WalRecord record;
          record.seq = static_cast<std::uint64_t>(i);
          record.target = ActorId{"writer", std::to_string(t)};
          record.message = msg("line", {int_value(i), RuntimeValue(std::string(40, static_cast<char>('a' + t)))});
          memory.append(record);
          file.append(record);
        }
      });
    }
    for (std::thread& w : writers) w.join();
  }
  // Every record is there, whole, and each writer's records are in its own order.
  for (const std::vector<WalRecord>& records : {memory.records(), FileWal::read(path)}) {
    CHECK_EQ(records.size(), static_cast<std::size_t>(threads) * each);
    std::vector<std::int64_t> next(static_cast<std::size_t>(threads), 0);
    bool ordered = true;
    bool whole = true;
    for (const WalRecord& record : records) {
      const auto t = static_cast<std::size_t>(std::stoi(record.target.key));
      ordered = ordered && record.message.args.at(0).as<std::int64_t>() == next[t];
      ++next[t];
      whole = whole && record.message.type == "line" &&
              record.message.args.at(1).as<std::string>() == std::string(40, static_cast<char>('a' + t));
    }
    CHECK(ordered);
    CHECK(whole);
  }
  std::filesystem::remove(path);
}

TEST(actor, root_failures_are_listed_in_the_order_they_happened) {
  ActorSystem system(det());
  ActorOptions options;
  options.on_failure = SupervisorDirective::Escalate;  // no supervisor: every failure reaches the root
  system.register_virtual_actor("counter", counter_factory(), options);
  for (const char* key : {"c", "a", "b"}) {
    system.tell(ActorId{"counter", key}, msg("boom"));
    system.run_until_idle();
  }
  const std::vector<RootFailure> failures = system.root_failures();
  CHECK_EQ(failures.size(), std::size_t{3});
  if (failures.size() == 3) {
    CHECK_EQ(failures[0].actor.key, std::string("c"));
    CHECK_EQ(failures[1].actor.key, std::string("a"));
    CHECK_EQ(failures[2].actor.key, std::string("b"));
  }
}

// ---------------------------------------------------------------------------
// The log of actor state (StateLog): records with a CRC-32, a torn last record, replay,
// checkpoints and group commit. A killed process is played by copying the store's
// directory as it is before the store is closed, and opening the copy.
// ---------------------------------------------------------------------------
namespace {

std::filesystem::path wal_dir(const std::string& name) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / ("conforma-wal-" + name + "-" + std::to_string(::getpid()));
  std::filesystem::remove_all(dir);
  return dir;
}

/// What a process killed now would leave: the directory as it is.
std::filesystem::path killed_copy(const std::filesystem::path& dir, const std::string& name) {
  const std::filesystem::path copy = wal_dir(name);
  std::filesystem::copy(dir, copy, std::filesystem::copy_options::recursive);
  return copy;
}

const std::vector<StateField>& two_fields() {
  static const std::vector<StateField> fields{{"count", "Int", 11}, {"name", "String", 22}};
  return fields;
}

std::shared_ptr<const std::vector<std::string>> entries_of(std::int64_t count, const std::string& name) {
  const RuntimeValue c(count);
  const RuntimeValue n(name);
  return std::make_shared<const std::vector<std::string>>(state_entries(two_fields(), {&c, &n}));
}

/// count and name of a stored state; (-1, "") when there is none.
std::pair<std::int64_t, std::string> read_back(StateLog& log, const ActorId& id) {
  const std::optional<std::string> bytes = log.load(id);
  if (!bytes) return {-1, ""};
  const std::vector<std::optional<RuntimeValue>> values = load_state(*bytes, two_fields(), id.type);
  return {values[0] ? values[0]->as<std::int64_t>() : -1, values[1] ? values[1]->as<std::string>() : ""};
}

std::vector<std::string> logs_in(const std::filesystem::path& dir) {
  std::vector<std::string> out;
  for (const auto& item : std::filesystem::directory_iterator(dir)) {
    const std::string name = item.path().filename().string();
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".wal") == 0) out.push_back(name);
  }
  std::sort(out.begin(), out.end());
  return out;
}

/// The records of a log file: their types, read with the checksums checked.
std::vector<int> record_types(const std::string& path, spacefile::Reader::Next& end) {
  static const char magic[8] = {'C', 'F', 'S', 'T', 'L', 'O', 'G', '\0'};
  spacefile::Reader reader;
  std::string why;
  std::vector<int> types;
  end = spacefile::Reader::Next::Damaged;
  if (!reader.open(path, why, magic, 1, "a log of actor state")) return types;
  std::uint8_t type = 0;
  std::vector<std::uint8_t> payload;
  for (;;) {
    end = reader.next(type, payload);
    if (end != spacefile::Reader::Next::Record) return types;
    types.push_back(type);
  }
}

/// An actor of the language's kind: its state is fields in the stored-state form.
class Fields final : public Actor {
 public:
  RuntimeValue receive(ActorContext& ctx, const ActorMessage& m) override {
    if (m.type == "add") {
      count_ += m.args.at(0).as<std::int64_t>();
      if (m.args.size() > 1) (void)ctx.tell(m.args.at(1).as<ActorId>(), msg("add", {RuntimeValue(std::int64_t{1})}));
      return count_;
    }
    if (m.type == "name") {
      name_ = m.args.at(0).as<std::string>();
      return UnitV{};
    }
    if (m.type == "get") return count_;
    if (m.type == "boom") {
      count_ += 1000;
      throw std::runtime_error("boom");
    }
    throw std::runtime_error("unknown message " + m.type);
  }
  std::string snapshot() const override { return save_state(two_fields(), values()); }
  void restore(std::string_view bytes) override {
    const auto values = load_state(bytes, two_fields(), "Fields");
    if (values[0]) count_ = values[0]->as<std::int64_t>();
    if (values[1]) name_ = values[1]->as<std::string>();
  }
  bool state_entries(std::vector<std::string>& out) const override {
    out = conforma::state_entries(two_fields(), values());
    return true;
  }

 private:
  std::vector<const RuntimeValue*> values() const {
    c_ = RuntimeValue(count_);
    n_ = RuntimeValue(name_);
    return {&c_, &n_};
  }
  std::int64_t count_ = 0;
  std::string name_;
  mutable RuntimeValue c_, n_;
};

}  // namespace

TEST(state_log, records_have_checksums_and_replay_over_the_snapshot) {
  const std::filesystem::path dir = wal_dir("replay");
  const ActorId a{"A", "one"};
  const ActorId b{"B", "two"};
  {
    StateLog log(dir.string());
    log.append_fields(a, entries_of(1, "x"), {0, 1});  // every field: a WHOLE record
    log.append_fields(a, entries_of(2, "x"), {0});     // one field: FIELDS
    log.append_fields(b, entries_of(7, "b"), {0, 1});
    log.erase(b);                                      // EMPTIED
    log.append_fields(a, entries_of(2, "y"), {1});     // only the name changed in this record
    const std::vector<std::string> logs = logs_in(dir);
    CHECK_EQ(logs.size(), 1u);
    if (!logs.empty()) {
      spacefile::Reader::Next end{};
      const std::vector<int> types = record_types((dir / logs[0]).string(), end);
      CHECK(end == spacefile::Reader::Next::End);
      CHECK_EQ(types.size(), 5u);
      if (types.size() == 5) {
        CHECK_EQ(types[0], 2);
        CHECK_EQ(types[1], 1);
        CHECK_EQ(types[3], 3);
      }
    }
    const std::filesystem::path copy = killed_copy(dir, "replay-killed");
    StateLog recovered(copy.string());
    // The last record held only the name: the count comes from the record before it.
    CHECK(read_back(recovered, a) == std::make_pair(std::int64_t{2}, std::string("y")));
    CHECK(read_back(recovered, b) == std::make_pair(std::int64_t{-1}, std::string()));
    CHECK_EQ(recovered.stats().recovered_records, 5u);
    CHECK_EQ(recovered.stats().recovered_actors, 2u);
    // Recovery wrote the snapshots and removed the log.
    CHECK(std::filesystem::exists(recovered.snapshot_path(a)));
    CHECK_EQ(logs_in(copy).size(), 1u);  // the new, empty log
    std::filesystem::remove_all(copy);
  }
  // Closed: the snapshots alone, and they read back.
  CHECK_EQ(logs_in(dir).size(), 0u);
  StateLog again(dir.string());
  CHECK(read_back(again, a) == std::make_pair(std::int64_t{2}, std::string("y")));
  CHECK_EQ(again.stats().recovered_records, 0u);
  again.close();
  std::filesystem::remove_all(dir);
}

TEST(state_log, a_torn_last_record_is_dropped_and_damage_before_it_is_refused) {
  const std::filesystem::path dir = wal_dir("torn");
  const ActorId a{"A", "one"};
  StateLog log(dir.string());
  log.append_fields(a, entries_of(1, "x"), {0, 1});
  log.append_fields(a, entries_of(2, "x"), {0});
  const std::string name = logs_in(dir).at(0);
  const auto size = std::filesystem::file_size(dir / name);
  {
    // Cut in the middle of the last record.
    const std::filesystem::path copy = killed_copy(dir, "torn-cut");
    std::filesystem::resize_file(copy / name, size - 5);
    StateLog recovered(copy.string());
    CHECK(read_back(recovered, a) == std::make_pair(std::int64_t{1}, std::string("x")));
    CHECK_EQ(recovered.stats().recovered_records, 1u);
    recovered.close();
    std::filesystem::remove_all(copy);
  }
  const auto flip = [&](const std::filesystem::path& file, std::uintmax_t at) {
    std::fstream f(file, std::ios::in | std::ios::out | std::ios::binary);
    f.seekg(static_cast<std::streamoff>(at));
    char c = 0;
    f.read(&c, 1);
    c = static_cast<char>(c ^ 0x5A);
    f.seekp(static_cast<std::streamoff>(at));
    f.write(&c, 1);
  };
  {
    // A wrong checksum in the last record: a write cut short, dropped.
    const std::filesystem::path copy = killed_copy(dir, "torn-crc");
    flip(copy / name, size - 6);
    StateLog recovered(copy.string());
    CHECK(read_back(recovered, a) == std::make_pair(std::int64_t{1}, std::string("x")));
    recovered.close();
    std::filesystem::remove_all(copy);
  }
  {
    // A wrong checksum before the last record is damage: the store is not opened.
    const std::filesystem::path copy = killed_copy(dir, "torn-damage");
    flip(copy / name, spacefile::kHeaderBytes + 12);
    CHECK_THROWS(StateLog(copy.string()));
    std::filesystem::remove_all(copy);
  }
  log.close();
  std::filesystem::remove_all(dir);
}

TEST(state_log, a_long_log_is_checkpointed_into_snapshots_and_a_new_log) {
  const std::filesystem::path dir = wal_dir("checkpoint");
  StateLogOptions options;
  options.log_bytes = 4096;
  StateLog log(dir.string(), options);
  const std::string padding(100, 'p');
  for (std::int64_t i = 1; i <= 500; ++i) {
    log.append_fields(ActorId{"A", std::to_string(i % 7)}, entries_of(i, padding), {0, 1});
    CHECK(logs_in(dir).size() <= 2u);  // the disk the log takes stays bounded
  }
  const StateLogStats stats = log.stats();
  CHECK(stats.checkpoints >= 10u);
  CHECK(stats.snapshots >= 7u);
  CHECK_EQ(stats.records, 500u);
  const std::filesystem::path copy = killed_copy(dir, "checkpoint-killed");
  {
    StateLog recovered(copy.string());
    for (std::int64_t k = 0; k < 7; ++k) {
      const std::int64_t last = 500 - ((500 - k) % 7);  // the last i with i % 7 == k
      CHECK(read_back(recovered, ActorId{"A", std::to_string(k)}) == std::make_pair(last, padding));
    }
    // What recovery replays is at most the records since the last checkpoint.
    CHECK(recovered.stats().recovered_records < 100u);
  }
  std::filesystem::remove_all(copy);
  log.close();
  std::filesystem::remove_all(dir);
}

TEST(state_log, group_commit_writes_the_records_of_many_threads_together) {
  const std::filesystem::path dir = wal_dir("group");
  StateLogOptions options;
  options.durability = Durability::Sync;
  StateLog log(dir.string(), options);
  constexpr int kThreads = 8;
  constexpr std::int64_t kEach = 150;
  std::atomic<int> done{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&log, &done, t] {
      const ActorId id{"G", std::to_string(t)};
      for (std::int64_t i = 1; i <= kEach; ++i) log.append_fields(id, entries_of(i, "g"), {0});
      done.fetch_add(1, std::memory_order_release);
    });
  }
  Backoff backoff;
  while (done.load(std::memory_order_acquire) != kThreads) backoff.pause();
  for (std::thread& t : threads) t.detach();
  const StateLogStats stats = log.stats();
  CHECK_EQ(stats.records, static_cast<std::uint64_t>(kThreads * kEach));
  // Each append waited for an fdatasync, and they shared them.
  CHECK_MSG(stats.writes < stats.records, std::to_string(stats.writes) + " writes for " + std::to_string(stats.records));
  CHECK_EQ(stats.syncs, stats.writes);
  const std::filesystem::path copy = killed_copy(dir, "group-killed");
  {
    StateLog recovered(copy.string());
    for (int t = 0; t < kThreads; ++t) CHECK_EQ(read_back(recovered, ActorId{"G", std::to_string(t)}).first, kEach);
  }
  std::filesystem::remove_all(copy);
  log.close();
  std::filesystem::remove_all(dir);
}

TEST(state_log, a_reply_comes_after_the_log_holds_the_change) {
  for (const bool threaded : {false, true}) {
    const std::filesystem::path dir = wal_dir(threaded ? "reply-pool" : "reply");
    auto store = std::make_shared<StateLog>(dir.string());
    SystemConfig config = threaded ? pool(2) : det();
    config.snapshots = store;
    ActorSystem system(config);
    system.register_virtual_actor("F", [](const ActorId&) { return std::make_unique<Fields>(); });
    const ActorId a{"F", "a"};
    const ActorId b{"F", "b"};
    CHECK_EQ(system.ask_sync(a, msg("add", {RuntimeValue(std::int64_t{5}), RuntimeValue(b)})).as<std::int64_t>(), 5);
    // Killed right after the reply: the change is in the log.
    {
      const std::filesystem::path copy = killed_copy(dir, threaded ? "reply-pool-killed" : "reply-killed");
      StateLog recovered(copy.string());
      CHECK_EQ(read_back(recovered, a).first, 5);
      std::filesystem::remove_all(copy);
    }
    // A message that changes nothing writes nothing; one that fails is not logged, and the
    // restart starts from what the log holds.
    system.run_until_idle();  // b handles what a told it
    const std::uint64_t before = store->stats().records;
    (void)system.ask_sync(a, msg("get"));
    CHECK_THROWS(system.ask_sync(a, msg("boom")));
    CHECK_EQ(store->stats().records, before);
    CHECK_EQ(system.ask_sync(a, msg("get")).as<std::int64_t>(), 5);
    system.run_until_idle();
    CHECK_EQ(system.ask_sync(b, msg("get")).as<std::int64_t>(), 1);  // the told message went out
    CHECK(system.shutdown().empty());
    StateLog again(dir.string());
    CHECK_EQ(read_back(again, a).first, 5);
    CHECK_EQ(read_back(again, b).first, 1);
    again.close();
    std::filesystem::remove_all(dir);
  }
}
