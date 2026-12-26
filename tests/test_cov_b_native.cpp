// The library side of compiled programs (conforma/native.hpp), driven by programs written
// here by hand as `conforma build` would generate them: a program's declarations, its actors
// and its first statements. What a compiled program reaches only when something fails.
#include <pthread.h>

#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "conforma/ast.hpp"
#include "conforma/engine.hpp"
#include "conforma/native.hpp"
#include "test_framework.hpp"

extern "C" {
const char* conforma_error(void);
const void* conforma_result(void);
void conforma_close(void);
}

using namespace conforma;

namespace {

template <class Fn>
std::string failure_of(Fn&& fn) {
  try {
    fn();
  } catch (const std::exception& e) {
    return e.what();
  }
  return "<nothing thrown>";
}

std::string errors(const std::vector<Diagnostic>& diagnostics) {
  std::string out;
  for (const Diagnostic& d : diagnostics) out += d.code + " line " + std::to_string(d.span.line) + ": " + d.message + "\n";
  return out;
}

/// The declarations of `text`, as `conforma build` writes them into the program.
void declare(native::Program& program, const std::string& text) {
  static std::deque<std::string> kept;  // the program holds views of the bytes, as compiled code holds its literals
  std::vector<Diagnostic> diagnostics;
  const auto parsed = parse(text, diagnostics);
  CHECK_MSG(diagnostics.empty(), errors(diagnostics));
  program.declarations = kept.emplace_back(pack_declarations(*parsed));
}

/// An actor whose handlers are written here: `Hi` takes one argument, `Boom` throws what is
/// not a run-time error of the program, `failure` answers with `answer`.
class HandActor final : public native::NativeActor {
 public:
  explicit HandActor(std::string answer = "") : answer_(std::move(answer)) {}
  void init(native::Ctx&, const std::vector<bool>&) override {}
  int arity(std::string_view message) const override {
    if (message == "Hi") return 1;
    if (message == "Boom") return 0;
    if (message == "failure") return answer_.empty() ? -1 : 2;
    return -1;
  }
  RuntimeValue receive(native::Ctx&, std::string_view message, const ValueList&) override {
    if (message == "Boom") throw std::logic_error("the handler broke");
    if (message == "failure") return RuntimeValue(answer_);
    return UnitV{};
  }
  void save(ValueList&) const override {}
  void load(const std::string&, const RuntimeValue&) override {}

 private:
  std::string answer_;
};

const char* const kActors =
    "actor A {\n  on Hi(n: Int) { }\n  on Boom() { }\n}\n"
    "actor Boss {\n  on failure(child, error) { return \"escalate\"; }\n}\n"
    "actor W [supervisor: Boss(\"b\")] {\n  on Boom() { }\n}\n";

native::Program actors_program(void (*main)(native::Ctx&)) {
  native::Program program;
  declare(program, kActors);
  program.actors.push_back(native::ActorEntry{"A", [] { return std::unique_ptr<native::NativeActor>(new HandActor()); }, {}});
  program.actors.push_back(native::ActorEntry{"Boss", [] { return std::unique_ptr<native::NativeActor>(new HandActor("escalate")); }, {}});
  program.actors.push_back(native::ActorEntry{"W", [] { return std::unique_ptr<native::NativeActor>(new HandActor()); }, {}});
  program.main = main;
  return program;
}

}  // namespace

TEST(cov_b_native, the_helpers_of_compiled_code) {
  const Span where{3, 1, 0};
  CHECK_EQ(failure_of([&] { native::fail_int(1e300, where); }), std::string("the number 1e+300 has no integer value"));
  CHECK_EQ(failure_of([&] { (void)native::int_of(-1e19, where); }), std::string("the number -1e+19 has no integer value"));
  CHECK_EQ(failure_of([&] { (void)native::dot({1.0}, {1.0, 2.0}, where); }), std::string("the two vectors have different sizes"));
  CHECK_EQ(native::dot({1.0, 2.0}, {3.0, 4.0}, where), 11.0);
  CHECK_EQ(native::norm({3.0, 4.0}), 5.0);
}

TEST(cov_b_native, a_main_that_throws_what_is_not_a_failure) {
  native::Program program;
  program.main = [](native::Ctx&) { throw std::logic_error("not a run-time error"); };
  Engine engine;
  std::vector<Diagnostic> diagnostics;
  CHECK(!engine.run_native(program, diagnostics));
  CHECK_MSG(errors(diagnostics) == "E0900 line 0: not a run-time error\n", errors(diagnostics));

  // The same program opened for calls from C: it does not open.
  Engine opened;
  std::vector<Diagnostic> found;
  CHECK(opened.open_native(program, found) == nullptr);
  CHECK_MSG(errors(found) == "E0900 line 0: not a run-time error\n", errors(found));

  native::Program failing;
  failing.main = [](native::Ctx&) { throw native::Failure("stopped here", Span{1, 1, 0}); };
  Engine third;
  std::vector<Diagnostic> more;
  CHECK(third.open_native(failing, more) == nullptr);
  CHECK_MSG(errors(more) == "E0900 line 1: stopped here\n", errors(more));
}

namespace {
std::string g_asked;  // what the asks of compiled_actors_that_fail answered

void ask_and_keep(native::Ctx& ctx, const char* key, const char* message, std::vector<RuntimeValue> args) {
  try {
    (void)ctx.await(ctx.ask(RuntimeValue(ActorId{"A", key}), message, std::move(args), Span{}), Span{});
    g_asked += "answered\n";
  } catch (const std::exception& e) {
    g_asked += std::string(e.what()) + "\n";
  }
}
}  // namespace

TEST(cov_b_native, compiled_actors_that_fail) {
  // A message the actor has no handler for, one with the wrong number of arguments, and a
  // handler that throws what is not a run-time error: each fails the call.
  g_asked.clear();
  const native::Program program = actors_program([](native::Ctx& ctx) {
    ask_and_keep(ctx, "x", "Nope", {});
    ask_and_keep(ctx, "y", "Hi", {});
    ask_and_keep(ctx, "z", "Boom", {});
    ask_and_keep(ctx, "z", "Hi", {RuntimeValue(std::int64_t{1})});
    // A supervisor that answers "escalate" passes the failure up.
    ctx.tell(RuntimeValue(ActorId{"W", "w"}), "Boom", {}, Span{});
  });
  Engine engine;
  std::vector<Diagnostic> diagnostics;
  CHECK_MSG(engine.run_native(program, diagnostics), errors(diagnostics));
  CHECK_MSG(g_asked.find("the actor type A does not handle the message Nope") != std::string::npos, g_asked);
  CHECK_MSG(g_asked.find("the message Hi takes 1 argument(s)") != std::string::npos, g_asked);
  CHECK_MSG(g_asked.find("the handler broke") != std::string::npos, g_asked);
  CHECK_MSG(g_asked.find("answered") != std::string::npos, g_asked);
  std::string failures;
  for (const RootFailure& f : engine.root_failures()) failures += f.actor.str() + ": " + f.error + "\n";
  CHECK_EQ(failures, std::string("W/w: the handler broke\n"));
}

TEST(cov_b_native, a_compiled_program_started_with_arguments) {
  static std::atomic<int> runs{0};
  native::Program program;
  program.main = [](native::Ctx& ctx) {
    runs.fetch_add(1);
    ctx.tell(RuntimeValue(ActorId{"W", "w"}), "Boom", {}, Span{});  // a failure that reaches the root, reported
  };
  program = actors_program(program.main);
  const std::string store = (std::filesystem::temp_directory_path() / "cov_b_native_store").string();
  std::string a0 = "prog", a1 = "--seed", a2 = "3", a3 = "--threads", a4 = "0", a5 = "--store", a6 = store, a7 = "--", a8 = "x";
  char* argv[] = {a0.data(), a1.data(), a2.data(), a3.data(), a4.data(), a5.data(), a6.data(), a7.data(), a8.data()};
  const int status = native::run(program, 9, argv);
  CHECK_EQ(status, 0);
  CHECK_EQ(runs.load(), 1);
  a4 = "all";  // a thread for each processor
  argv[4] = a4.data();
  CHECK_EQ(native::run(program, 9, argv), 0);
  CHECK_EQ(runs.load(), 2);
  std::filesystem::remove_all(store);
}

TEST(cov_b_native, a_compiled_main_that_returns_an_error) {
  native::Program program;
  program.main = [](native::Ctx& ctx) {
    RecordV err;  // Err("gave up") of a Result<Unit, String>
    err.tag = 1;
    err.fields.push_back(RuntimeValue(std::string("gave up")));
    (void)ctx.builtin("$exit", {RuntimeValue(std::move(err))}, Span{});
  };
  std::string a0 = "prog";
  char* argv[] = {a0.data()};
  CHECK_EQ(native::run(program, 1, argv), 1);
}

TEST(cov_b_native, compiled_code_writes_a_list_of_numbers_as_bytes) {
  // Compiled code may hand `write` its bytes as a list of numbers.
  native::Program program;
  program.main = [](native::Ctx& ctx) {
    const RuntimeValue err = ctx.builtin("stderr", {}, Span{});
    ValueList bytes{RuntimeValue(std::int64_t{104}), RuntimeValue(std::int64_t{105}), RuntimeValue(std::int64_t{10})};
    const RuntimeValue result = ctx.builtin("write", {err, RuntimeValue(std::move(bytes))}, Span{});
    if (native::as_record(result, 0).tag != 0) throw std::logic_error("the write failed");
  };
  Engine engine;
  std::vector<Diagnostic> diagnostics;
  CHECK_MSG(engine.run_native(program, diagnostics), errors(diagnostics));
}

TEST(cov_b_native, a_list_that_is_not_read_again_moves_into_its_box) {
  std::vector<std::vector<double>> rows{{1.0, 2.0}, {3.0}};
  const double* first = rows[0].data();
  const RuntimeValue boxed = native::box(std::move(rows));
  const ValueList& items = boxed.as<ValueList>();
  CHECK_EQ(items.size(), std::size_t{2});
  CHECK(items[0].as<std::vector<double>>().data() == first);  // the numbers themselves, not a copy
  CHECK(items[1].as<std::vector<double>>() == (std::vector<double>{3.0}));
  // The same value as from a list that is kept, whatever the items are.
  const std::vector<std::vector<std::string>> words{{"a", "a word longer than a string holds in itself"}, {}};
  CHECK(native::box(std::vector<std::vector<std::string>>(words)) == native::box(words));
  const std::vector<bool> flags{true, false};
  CHECK(native::box(std::vector<bool>(flags)) == native::box(flags));
  const std::vector<std::int64_t> numbers{7, -1};
  CHECK(native::box(std::vector<std::int64_t>(numbers)) == native::box(numbers));
}

TEST(cov_b_native, compiled_code_hands_vectors_and_lists_to_the_runtime) {
  static std::string seen;
  seen.clear();
  native::Program program;
  program.main = [](native::Ctx& ctx) {
    const RuntimeValue v(std::vector<double>{4.0, 9.0});
    const auto text = [](const RuntimeValue& x) { return x.to_string(); };
    seen += text(ctx.binary("*", v, RuntimeValue(2.0), Span{})) + " ";
    seen += text(ctx.binary("*", RuntimeValue(2.0), v, Span{})) + " ";
    seen += text(ctx.unary("-", v, Span{})) + " ";
    seen += text(ctx.builtin("sqrt", {v}, Span{})) + " ";
    seen += text(ctx.builtin("dot", {v, v}, Span{})) + " ";
    try {
      (void)ctx.builtin("dot", {v}, Span{});
    } catch (const std::exception& e) {
      seen += std::string(e.what()) + " ";
    }
    // unpack takes the bytes as a list of numbers too
    ValueList bytes{RuntimeValue(std::int64_t{7})};
    seen += text(ctx.builtin("unpack", {RuntimeValue(std::move(bytes)), native::layout("B")}, Span{}));
  };
  Engine engine;
  std::vector<Diagnostic> diagnostics;
  CHECK_MSG(engine.run_native(program, diagnostics), errors(diagnostics));
  CHECK_EQ(seen, std::string("[8, 18] [8, 18] [-4, -9] [2, 3] 97 `dot` was called with the wrong number of arguments Ok(7)"));
}

namespace {
std::size_t g_fields_given = 0;  // how many fields the last activation of a StatefulActor was handed

/// An actor with state, whose activation records how many fields its host handed it.
class StatefulActor final : public native::NativeActor {
 public:
  void init(native::Ctx&, const std::vector<bool>& restored) override { g_fields_given = restored.size(); }
  int arity(std::string_view message) const override { return message == "Hi" ? 1 : -1; }
  RuntimeValue receive(native::Ctx&, std::string_view, const ValueList&) override { return UnitV{}; }
  void save(ValueList&) const override {}
  void load(const std::string&, const RuntimeValue&) override {}
};
}  // namespace

TEST(cov_b_native, an_opened_program_activates_its_actors_with_their_fields_after_it_opened) {
  // The actors of a program opened for calls (a library, or WebAssembly) are activated by the calls, after
  // open_native has returned and freed the copy of the program it registered them from: each actor holds its own
  // list of fields. The memory that copy used is taken back and overwritten before the actor is first asked.
  native::Program program;
  declare(program, "actor S {\n  state count: Int = 0;\n  state name: String = \"\";\n  on Hi(n: Int) { }\n}\n");
  program.actors.push_back(native::ActorEntry{"S", [] { return std::unique_ptr<native::NativeActor>(new StatefulActor()); },
                                              {StateField{"count", "Int", 1}, StateField{"name", "String", 2}}});
  program.main = [](native::Ctx&) {};
  Engine engine;
  std::vector<Diagnostic> diagnostics;
  native::Ctx* ctx = engine.open_native(program, diagnostics);
  CHECK_MSG(ctx != nullptr, errors(diagnostics));
  std::vector<std::vector<unsigned char>> overwritten;
  for (std::size_t size = 16; size <= 1024; size += 8) {
    for (int i = 0; i < 16; ++i) overwritten.emplace_back(size, static_cast<unsigned char>(0xFF));
  }
  g_fields_given = 0;
  (void)ctx->await(ctx->ask(RuntimeValue(ActorId{"S", "s"}), "Hi", {RuntimeValue(std::int64_t{1})}, Span{}), Span{});
  CHECK_EQ(g_fields_given, std::size_t{2});
}

namespace {
std::atomic<int> g_small_stack{0};
void build_actors_for_stack(native::Program& program) {
  program.main = [](native::Ctx&) {};
}
void* call_on_a_small_stack(void*) {
  {
    native::ExportCall call(&build_actors_for_stack);
    g_small_stack.store(call.ctx() != nullptr ? 1 : 2);
  }
  g_small_stack.store(g_small_stack.load() + 10);
  return nullptr;
}
}  // namespace

TEST(cov_b_native, an_exported_call_from_a_thread_with_a_small_stack) {
  // A stack too small to keep the usual reserve below: the limit is set one megabyte
  // below the frame instead... (the call itself needs little)
  { native::ExportCall opening(&build_actors_for_stack); CHECK(opening.ctx() != nullptr); }
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, 320 * 1024);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  pthread_t thread;
  g_small_stack.store(0);
  CHECK_EQ(pthread_create(&thread, &attr, &call_on_a_small_stack, nullptr), 0);
  pthread_attr_destroy(&attr);
  while (g_small_stack.load() < 10) spin_pause();
  CHECK_EQ(g_small_stack.load(), 11);
  conforma_close();
}

namespace {

void build_actors(native::Program& program) {
  program = actors_program([](native::Ctx&) {});
}
void build_broken(native::Program& program) {
  program.main = [](native::Ctx&) { throw std::logic_error("did not start"); };
}

}  // namespace

TEST(cov_b_native, exported_calls_in_the_wrong_order) {
  conforma_close();  // nothing is open: nothing happens
  CHECK(conforma_error() == nullptr);
  {
    native::ExportCall call(&build_actors);
    CHECK(call.ctx() != nullptr);
    // A call, or conforma_close, from inside a call on the same thread is refused.
    {
      native::ExportCall inner(&build_actors);
      CHECK(inner.ctx() == nullptr);
      CHECK(std::string(conforma_error()).find("while another ran on the same thread") != std::string::npos);
    }
    conforma_close();
    CHECK(std::string(conforma_error()).find("conforma_close() was called while an exported function ran") != std::string::npos);
    call.failed(std::logic_error("plain"));
    CHECK_EQ(std::string(conforma_error()), std::string("error: plain\n"));
    call.failed(native::Failure("placed", Span{2, 1, 0}));
    CHECK(std::string(conforma_error()).find("placed") != std::string::npos);
  }
  // Another thread's call waits, spinning, while a call runs; so does its conforma_close.
  {
    std::atomic<int> stage{0};
    std::thread other([&] {
      while (stage.load() != 1) spin_pause();
      { native::ExportCall waiting(&build_actors); }
      stage.store(2);
      while (stage.load() != 3) spin_pause();
      conforma_close();
      stage.store(4);
    });
    const auto hold = [&stage](int now) {
      native::ExportCall holding(&build_actors);
      stage.store(now);
      const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
      while (std::chrono::steady_clock::now() < until) spin_pause();  // the other thread spins meanwhile
    };
    hold(1);
    while (stage.load() != 2) spin_pause();
    hold(3);
    while (stage.load() != 4) spin_pause();
    other.detach();  // it has stored its last word and returns
  }
  // A program that does not start: every call says why.
  {
    native::ExportCall call(&build_broken);
    CHECK(call.ctx() == nullptr);
    CHECK(std::string(conforma_error()).find("did not start") != std::string::npos);
  }
  conforma_close();
  CHECK(conforma_result() != nullptr || native::export_result().empty());
}

TEST(cov_b_native, the_declarations_a_program_carries_are_those_it_was_built_from) {
  const std::string source =
      "system { seed: 3, threads: 0, ask_timeout: 2s }\n"
      "quantum { backend: density, max_qubits: 6, depolarizing: 0.01, t1: 50us }\n"
      "space S { dim: 3, model: elliptic, M: 8, kappa: -(-1.5) }\n"
      "gate flip(t: Angle, a, b) { ctrl @ rz(t / 2.0) a, b; inv @ s a; pow(2) @ x b; }\n"
      "defcal x(a) [duration: 20ns] { rz(pi) a; }\n"
      "defcal cx(a, b) [duration: 40ns, depolarizing: 0.02];\n"
      "actor A [mailbox: 4] { on Hi() { } }\n"
      "def f() { }\n";
  std::vector<Diagnostic> diagnostics;
  const auto program = parse(source, diagnostics);
  if (!diagnostics.empty()) {
    CHECK_MSG(false, errors(diagnostics));
    return;
  }
  std::vector<Span> places;
  const std::string bytes = pack_declarations(*program, &places);
  const auto again = unpack_declarations(bytes);
  // Everything the runtime sets up, in the order written, and not the function, which is C++ in a compiled program.
  CHECK_EQ(again->items.size(), program->items.size() - 1);
  CHECK_EQ(pack_declarations(*again), bytes);
  CHECK(!places.empty());
  for (const Span& place : places) CHECK(place.line >= 1 && place.line <= 7);
  // Bytes that were not written by it: every shorter piece is an end inside a declaration or fewer of them.
  std::size_t whole = 0;
  for (std::size_t n = 0; n < bytes.size(); ++n) {
    const std::string piece = bytes.substr(0, n);
    const std::string why = failure_of([&] { (void)unpack_declarations(piece); });
    CHECK(why == "<nothing thrown>" || why == "the declarations of the program are cut short");
    whole += why == "<nothing thrown>" ? 1 : 0;
  }
  CHECK_EQ(whole, again->items.size());  // no bytes, and an end after each declaration but the last
  CHECK_EQ(failure_of([] { (void)unpack_declarations(std::string("\x7e\x00\x01\x01\x01\x00", 6)); }),
           std::string("the declarations of the program hold a kind that is none"));
}

TEST(cov_b_native, a_program_built_without_a_part_of_the_runtime_says_which_built_in_it_misses) {
  // `conforma build` names the parts a program uses, so no program it makes comes here.
  static std::string seen;
  const auto run = [](std::vector<native::Part> parts) {
    seen.clear();
    native::Program program;
    program.parts = std::move(parts);
    program.main = [](native::Ctx& ctx) {
      seen = failure_of([&] { seen = ctx.builtin("ga_rev", {RuntimeValue(std::vector<double>(32, 1.0))}, Span{}).to_string(); });
    };
    Engine engine;
    std::vector<Diagnostic> diagnostics;
    CHECK_MSG(engine.run_native(program, diagnostics), errors(diagnostics));
    return seen;
  };
  CHECK_EQ(run({}), std::string("the program was built without the part of the runtime that has `ga_rev`"));
  const std::string with = run({&native::algebra});
  CHECK_MSG(with.find("without the part") == std::string::npos, with);
}
