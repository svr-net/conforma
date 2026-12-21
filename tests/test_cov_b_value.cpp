// RuntimeValue on its own: every kind's name, comparison, printing and binary form, the
// stored state of a program actor, and the reply cell, called directly rather than through
// a program.
#include <chrono>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>

#include "conforma/value.hpp"
#include "test_framework.hpp"

using namespace conforma;

namespace {

/// True when `fn` throws std::runtime_error whose message contains `part`.
template <class Fn>
bool throws_with(Fn&& fn, const std::string& part) {
  try {
    fn();
  } catch (const std::runtime_error& e) {
    return std::string(e.what()).find(part) != std::string::npos;
  }
  return false;
}

/// A payload that keeps the default description.
struct PlainPayload final : MessagePayload {};

std::shared_ptr<const RecordType> record_type(const std::string& name, bool is_enum, std::vector<std::string> names) {
  auto t = std::make_shared<RecordType>();
  t->name = name;
  t->is_enum = is_enum;
  (is_enum ? t->variants : t->fields) = std::move(names);
  return t;
}

HitV hit(const std::string& key, double dist) {
  HitV h;
  h.space = "S";
  h.entity = ActorId{"Entity/S", key};
  h.label = 7;
  h.dist = dist;
  return h;
}

/// The value read back from its own binary form, with nothing left over.
RuntimeValue round_trip(const RuntimeValue& value) {
  std::string bytes;
  serialize(value, bytes);
  std::string_view in = bytes;
  RuntimeValue back = deserialize(in);
  CHECK(in.empty());
  return back;
}

/// One value of every kind, in the order of the variant.
std::vector<RuntimeValue> one_of_each() {
  RouteV route;
  route.space = "S";
  route.query = {1.0, 0.0};
  route.layer = 2;
  route.refined = true;
  route.candidates = {hit("a", 0.5)};
  RecordV record;
  record.type = record_type("P", false, {"x"});
  record.fields = {std::int64_t{1}};
  MapV map;
  map.entries.slot(RuntimeValue(std::string("k"))) = RuntimeValue(std::int64_t{2});
  auto block = std::make_shared<FnBlock>();
  block->target = "f";
  return {UnitV{},
          true,
          std::int64_t{3},
          2.5,
          std::string("s"),
          AngleV{1.5},
          DurationV{2e-3},
          std::vector<double>{1.0, 2.0},
          ValueList{std::int64_t{1}},
          ActorId{"A", "k"},
          PointV{"S", {0.6, 0.8}},
          hit("a", 0.25),
          route,
          QubitV{3},
          QRegV{{0, 1}},
          BitsV{{1, 0, 1}, true},
          FutureV{Reply::of(std::int64_t{1}), ActorId{"A", "k"}},
          OpaqueV{std::make_shared<PlainPayload>()},
          std::uint64_t{9},
          BytesV{{1, 2}},
          record,
          map,
          FnV{block},
          I128V{-5},
          U128V{6}};
}

}  // namespace

TEST(cov_b_value, every_kind_has_its_name) {
  const char* const names[] = {"Unit",  "Bool",  "Int",   "Float", "String", "Angle",  "Duration", "Vec",   "List",
                               "Actor", "Point", "Hit",   "Route", "Qubit",  "QReg",   "Bits",     "Future", "Opaque",
                               "U64",   "Bytes", "Record", "Map",  "Fn",     "I128",   "U128"};
  const std::vector<RuntimeValue> values = one_of_each();
  CHECK_EQ(values.size(), sizeof(names) / sizeof(names[0]));
  for (std::size_t i = 0; i < values.size(); ++i) CHECK_EQ(std::string(values[i].type_name()), std::string(names[i]));
}

TEST(cov_b_value, the_wrong_type_is_named_when_asked_for) {
  RuntimeValue value(std::int64_t{4});
  const RuntimeValue& view = value;
  CHECK(throws_with([&] { (void)view.as<bool>(); }, "runtime value has type Int"));
  CHECK(throws_with([&] { (void)view.as<I128V>(); }, "not the type requested"));
  CHECK(throws_with([&] { (void)view.as<MapV>(); }, "Int"));
  CHECK(throws_with([&] { (void)view.as<ValueList>(); }, "Int"));
  CHECK(throws_with([&] { (void)view.as<std::vector<double>>(); }, "Int"));
  CHECK(throws_with([&] { (void)value.as<std::string>(); }, "Int"));
  CHECK(!value.is<UnitV>());
  CHECK(RuntimeValue().is<UnitV>());
  CHECK(RuntimeValue(true).as<bool>());
  CHECK(RuntimeValue(I128V{-1}).as<I128V>().v == -1);
  CHECK_EQ(RuntimeValue(MapV{}).as<MapV>().entries.size(), 0u);
  CHECK_EQ(RuntimeValue(ValueList{UnitV{}}).as<ValueList>().size(), 1u);
  CHECK_EQ(RuntimeValue(std::vector<double>{1.0}).as<std::vector<double>>().size(), 1u);
}

TEST(cov_b_value, numbers_of_every_numeric_kind) {
  CHECK_EQ(RuntimeValue(std::int64_t{-2}).number(), -2.0);
  CHECK_EQ(RuntimeValue(0.5).number(), 0.5);
  CHECK_EQ(RuntimeValue(AngleV{1.25}).number(), 1.25);
  CHECK_EQ(RuntimeValue(BitsV{{1, 1}, true}).number(), 3.0);
  CHECK_EQ(RuntimeValue(std::uint64_t{8}).number(), 8.0);
  CHECK_EQ(RuntimeValue(I128V{-3}).number(), -3.0);
  CHECK_EQ(RuntimeValue(U128V{5}).number(), 5.0);
  CHECK(throws_with([] { (void)RuntimeValue(std::string("x")).number(); }, "expected a number, found String"));
}

TEST(cov_b_value, values_compare_by_what_they_hold) {
  const std::vector<RuntimeValue> a = one_of_each();
  const std::vector<RuntimeValue> b = one_of_each();
  for (std::size_t i = 0; i < a.size(); ++i) {
    const bool is_fn = a[i].is<FnV>();
    const bool shares = a[i].is<FutureV>() || a[i].is<OpaqueV>();  // equal only when the same cell
    CHECK_MSG((a[i] == b[i]) == (!is_fn && !shares), "kind " << a[i].type_name());
    if (!is_fn) CHECK_MSG(a[i] == a[i], "kind " << a[i].type_name());
  }
  CHECK(!(RuntimeValue(QubitV{1}) == RuntimeValue(QubitV{2})));
  CHECK(!(RuntimeValue(HitV{}) == RuntimeValue(hit("a", 0.0))));

  // Records: the same descriptor, two descriptors of one name, a missing descriptor.
  RecordV x;
  x.type = record_type("P", false, {"x"});
  RecordV y = x;
  y.type = record_type("P", false, {"x"});
  CHECK(x == y);
  y.type = record_type("Q", false, {"x"});
  CHECK(!(x == y));
  y.type = nullptr;
  CHECK(!(x == y));
  y.type = x.type;
  y.tag = 1;
  CHECK(!(x == y));
}

TEST(cov_b_value, keys_of_every_kind_hash) {
  const ValueKeyHash h;
  CHECK_EQ(h(RuntimeValue(std::int64_t{1})), h(RuntimeValue(std::int64_t{1})));
  CHECK_EQ(h(RuntimeValue(std::uint64_t{1})), h(RuntimeValue(std::uint64_t{1})));
  const int128 big = (static_cast<int128>(1) << 100) + 3;
  CHECK_EQ(h(RuntimeValue(I128V{big})), h(RuntimeValue(I128V{big})));
  CHECK(h(RuntimeValue(U128V{static_cast<uint128>(big)})) != h(RuntimeValue(U128V{1})));
  CHECK_EQ(h(RuntimeValue(true)), 1u);
  CHECK_EQ(h(RuntimeValue(false)), 0u);
  RecordV r;
  r.type = option_type();
  r.tag = 1;
  r.fields = {std::int64_t{4}};
  CHECK_EQ(h(RuntimeValue(r)), h(RuntimeValue(r)));
  CHECK_EQ(h(RuntimeValue(ValueList{std::int64_t{1}, std::string("a")})), h(RuntimeValue(ValueList{std::int64_t{1}, std::string("a")})));
  CHECK_EQ(h(RuntimeValue(BytesV{{1, 2, 3}})), h(RuntimeValue(BytesV{{1, 2, 3}})));
  CHECK(throws_with([&] { (void)h(RuntimeValue(1.5)); }, "a Float cannot be the key of a map"));
}

TEST(cov_b_value, every_kind_prints) {
  const std::vector<RuntimeValue> v = one_of_each();
  const std::string expected[] = {"()",
                                  "true",
                                  "3",
                                  "2.5",
                                  "s",
                                  "1.5rad",
                                  "2ms",
                                  "[1, 2]",
                                  "[1]",
                                  "A/k",
                                  "S[0.6, 0.8]",
                                  "Hit(Entity/S/a, 0.25)",
                                  "Route(S, layer 2, 1 candidate)",
                                  "qubit#3",
                                  "qreg[2]",
                                  "101",
                                  "<future>",
                                  "<payload>",
                                  "9",
                                  "[1, 2]",
                                  "P(x: 1)",
                                  "{k: 2}",
                                  "<fn>",
                                  "-5",
                                  "6"};
  for (std::size_t i = 0; i < v.size(); ++i) CHECK_EQ(v[i].to_string(), expected[i]);

  RouteV two;
  two.space = "S";
  two.candidates = {hit("a", 0.1), hit("b", 0.2)};
  CHECK_EQ(RuntimeValue(two).to_string(), std::string("Route(S, layer 0, 2 candidates)"));
  CHECK_EQ(RuntimeValue(OpaqueV{}).to_string(), std::string("<null payload>"));
  CHECK_EQ(RuntimeValue(OpaqueV{std::make_shared<AtomicCell>(7, true)}).to_string(), std::string("Atomic(7)"));
  CHECK_EQ(RuntimeValue(RecordV{}).to_string(), std::string("<record>"));
  RecordV odd;
  odd.type = record_type("E", true, {"A"});
  odd.tag = 5;  // no such variant
  CHECK_EQ(RuntimeValue(odd).to_string(), std::string("?"));
  CHECK_EQ(RuntimeValue(DurationV{0.0}).to_string(), std::string("0ns"));
  CHECK_EQ(RuntimeValue(DurationV{3e-9}).to_string(), std::string("3ns"));
  CHECK_EQ(RuntimeValue(DurationV{4e-6}).to_string(), std::string("4us"));
  CHECK_EQ(RuntimeValue(DurationV{2.0}).to_string(), std::string("2s"));
  CHECK_EQ(RuntimeValue(BitsV{{1}, false}).to_string(), std::string("1"));
  CHECK_EQ(RuntimeValue(BitsV{{}, false}).to_string(), std::string("0"));
}

TEST(cov_b_value, every_serialisable_kind_round_trips) {
  for (const RuntimeValue& value : one_of_each()) {
    if (value.is<QubitV>() || value.is<QRegV>() || value.is<FutureV>() || value.is<OpaqueV>() || value.is<FnV>()) continue;
    CHECK_MSG(round_trip(value) == value, "kind " << value.type_name());
  }
  const int128 big = -((static_cast<int128>(1) << 90) + 1);
  CHECK(round_trip(RuntimeValue(I128V{big})) == RuntimeValue(I128V{big}));
  CHECK(round_trip(RuntimeValue(U128V{static_cast<uint128>(-big)})) == RuntimeValue(U128V{static_cast<uint128>(-big)}));

  // The two built-in enums come back with their one shared descriptor; another enum with its own.
  RecordV some;
  some.type = option_type();
  some.tag = 1;
  some.fields = {std::int64_t{2}};
  CHECK(round_trip(RuntimeValue(some)).as<RecordV>().type == option_type());
  RecordV err;
  err.type = result_type();
  err.tag = 1;
  err.fields = {std::string("no")};
  CHECK(round_trip(RuntimeValue(err)).as<RecordV>().type == result_type());
  RecordV mine;
  mine.type = record_type("Option", false, {"x"});  // a struct of that name is not the enum
  mine.fields = {std::int64_t{1}};
  CHECK(round_trip(RuntimeValue(mine)).as<RecordV>().type != option_type());
  CHECK(round_trip(RuntimeValue(RecordV{})).as<RecordV>().type->name.empty());

  const ValueList list = {std::int64_t{1}, std::string("two"), 3.0};
  CHECK(deserialize_list(serialize(list)) == list);
}

TEST(cov_b_value, what_cannot_be_serialised_says_so) {
  std::string out;
  CHECK(throws_with([&] { serialize(RuntimeValue(QubitV{1}), out); }, "a Qubit cannot be serialized"));
  CHECK(throws_with([&] { serialize(RuntimeValue(QRegV{{1}}), out); }, "a QReg cannot be serialized"));
  CHECK(throws_with([&] { serialize(RuntimeValue(FutureV{}), out); }, "a Future cannot be serialized"));
  CHECK(throws_with([&] { serialize(RuntimeValue(FnV{}), out); }, "a function cannot be serialized"));
  CHECK(throws_with([&] { serialize(RuntimeValue(OpaqueV{}), out); }, "an opaque payload cannot be serialized"));
}

TEST(cov_b_value, broken_bytes_are_refused) {
  auto read = [](std::string bytes) {
    std::string_view in = bytes;
    (void)deserialize(in);
  };
  CHECK(throws_with([&] { read(""); }, "truncated serialized value"));
  CHECK(throws_with([&] { read(std::string(1, '\x0d')); }, "unknown tag in serialized value"));  // a Qubit
  CHECK(throws_with([&] { read(std::string(1, '\x16')); }, "unknown tag"));                   // a function
  // A string, a vector, bits and bytes that claim more than is there.
  std::string text;
  serialize(RuntimeValue(std::string("hello")), text);
  CHECK(throws_with([&] { read(text.substr(0, text.size() - 1)); }, "truncated"));
  std::string vec;
  serialize(RuntimeValue(std::vector<double>{1.0, 2.0}), vec);
  CHECK(throws_with([&] { read(vec.substr(0, vec.size() - 1)); }, "truncated"));
  std::string bits;
  serialize(RuntimeValue(BitsV{{1, 0, 1}, true}), bits);
  CHECK(throws_with([&] { read(bits.substr(0, bits.size() - 1)); }, "truncated"));
  std::string bytes;
  serialize(RuntimeValue(BytesV{{1, 2, 3}}), bytes);
  CHECK(throws_with([&] { read(bytes.substr(0, bytes.size() - 1)); }, "truncated"));
}

TEST(cov_b_value, stored_state_refuses_what_it_cannot_read) {
  const std::vector<StateField> fields = {{"n", "Int", 11}, {"s", "String", 22}};
  const RuntimeValue n(std::int64_t{5});
  const RuntimeValue s(std::string("x"));
  const std::string saved = save_state(fields, {&n, &s});
  const auto back = load_state(saved, fields, "Counter");
  CHECK(back.size() == 2 && back[0] == n && back[1] == s);

  // A field the program no longer declares is left out; one it now declares starts empty.
  const std::vector<StateField> now = {{"s", "String", 22}, {"m", "Int", 33}};
  const auto later = load_state(saved, now, "Counter");
  CHECK(later[0] == s && !later[1].has_value());
  // A value left out is saved as Unit.
  CHECK(load_state(save_state(fields, {&n}), fields, "C")[1] == RuntimeValue());

  std::string wrong_form;
  serialize(RuntimeValue(std::string("something else")), wrong_form);
  CHECK(throws_with([&] { (void)load_state(wrong_form, fields, "Counter"); }, "the stored state of `Counter` is not one"));
  std::string negative;
  serialize(RuntimeValue(std::string("conforma state 1")), negative);
  serialize(RuntimeValue(std::int64_t{-1}), negative);
  CHECK(throws_with([&] { (void)load_state(negative, fields, "C"); }, "is not one this program can read"));
  std::string bad_name;
  serialize(RuntimeValue(std::string("conforma state 1")), bad_name);
  serialize(RuntimeValue(std::int64_t{1}), bad_name);
  for (int i = 0; i < 4; ++i) serialize(RuntimeValue(std::int64_t{0}), bad_name);
  CHECK(throws_with([&] { (void)load_state(bad_name, fields, "C"); }, "is not one this program can read"));
  CHECK(throws_with([&] { (void)load_state(saved + "x", fields, "C"); }, "is not one this program can read"));

  const std::vector<StateField> reshaped = {{"n", "Int", 99}};
  CHECK(throws_with([&] { (void)load_state(saved, reshaped, "C"); }, "`n` as a `Int` of another shape"));
  const std::vector<StateField> retyped = {{"n", "Float", 98}};
  CHECK(throws_with([&] { (void)load_state(saved, retyped, "C"); },
                    "`n` as `Int`, and the program declares it as `Float`: give the field another name"));
}

TEST(cov_b_value, replies_hand_out_once) {
  Reply empty;
  CHECK(!empty.valid());
  CHECK(!empty.ready());
  CHECK(!empty.wait_for(std::chrono::milliseconds(1)));
  CHECK(throws_with([&] { (void)empty.get(); }, "this reply is empty"));

  Reply value = Reply::of(std::int64_t{4});
  CHECK(value.valid() && value.ready());
  CHECK(value.get() == RuntimeValue(std::int64_t{4}));
  CHECK(!value.valid());
  CHECK(throws_with([&] { (void)value.get(); }, "this reply was already taken"));

  Reply failed = Reply::failed(std::make_exception_ptr(std::runtime_error("it broke")));
  CHECK(throws_with([&] { (void)failed.get(); }, "it broke"));

  auto cell = std::make_shared<ReplyCell>();
  Reply pending(cell);
  CHECK(!pending.wait_for(std::chrono::nanoseconds(0)));
  CHECK(!pending.wait_for(std::chrono::microseconds(200)));  // nobody answers in time
  CHECK(!cell->answered());
  CHECK(cell->set_error(std::make_exception_ptr(std::runtime_error("late"))));
  CHECK(!cell->set_value(std::int64_t{1}));  // the first answer wins
  CHECK(!cell->set_error(nullptr));
  CHECK(pending.wait_for(kForever));
}

TEST(cov_b_value, payloads_describe_themselves) {
  const PlainPayload plain;
  CHECK_EQ(plain.describe(), std::string("<payload>"));
  CHECK_EQ(AtomicCell(static_cast<std::uint64_t>(-3), false).describe(), std::string("Atomic(-3)"));
  CHECK(atomic_cell(RuntimeValue(OpaqueV{std::make_shared<AtomicCell>(1, false)})) != nullptr);
  CHECK(atomic_cell(RuntimeValue(std::int64_t{1})) == nullptr);
}

TEST(cov_b_value, a_stored_state_splits_into_its_entries) {
  // An entry is four values one after another (name, type, shape, value).
  const auto entry = [](const std::string& name, std::int64_t value) {
    std::string out;
    serialize(RuntimeValue(name), out);
    serialize(RuntimeValue(std::string("Int")), out);
    serialize(RuntimeValue(std::string("")), out);
    serialize(RuntimeValue(value), out);
    return out;
  };
  const std::vector<std::string> entries{entry("a", 1), entry("b", 2)};
  const std::string joined = join_state(entries);
  CHECK(split_state(joined) == entries);
  CHECK(split_state(join_state({})).empty());
  CHECK_EQ(state_entry_name(entries[1]), std::string("b"));
  std::string nameless;
  serialize(RuntimeValue(std::int64_t{3}), nameless);
  CHECK_THROWS((void)state_entry_name(nameless));

  // Bytes join_state did not write are refused.
  const std::string refused = "a stored state is not one this program can read";
  const auto failure = [](std::string_view bytes) {
    try {
      (void)split_state(bytes);
    } catch (const std::exception& e) {
      return std::string(e.what());
    }
    return std::string("<nothing thrown>");
  };
  std::string wrong_form;
  serialize(RuntimeValue(std::string("another form")), wrong_form);
  CHECK_EQ(failure(wrong_form), refused);
  std::string not_text;
  serialize(RuntimeValue(std::int64_t{0}), not_text);  // a number where the form belongs
  CHECK_EQ(failure(not_text), refused);
  const std::string empty = join_state({});
  std::string_view rest = empty;
  const RuntimeValue form = deserialize(rest);  // the form join_state writes, then a count below 0
  std::string negative;
  serialize(form, negative);
  serialize(RuntimeValue(std::int64_t{-1}), negative);
  CHECK_EQ(failure(negative), refused);
  std::string bad_count = join_state({});
  bad_count.resize(bad_count.size() - 1);  // cut inside the count
  CHECK(failure(bad_count) != "<nothing thrown>");
  CHECK_EQ(failure(joined + "x"), refused);
}

TEST(cov_b_value, a_map_given_room_first_takes_its_entries_without_moving_one) {
  MapV map;
  map.entries.reserve(1000);
  RuntimeValue& first = map.entries.slot(RuntimeValue(std::int64_t{0}));
  first = RuntimeValue(std::string("zero"));
  for (std::int64_t i = 1; i < 1000; ++i) map.entries.slot(RuntimeValue(i)) = RuntimeValue(i * i);
  // The entry made first is where it was: no entry moved while the other 999 came in.
  CHECK(map.entries.find(RuntimeValue(std::int64_t{0})) == &first);
  CHECK_EQ(map.entries.size(), 1000u);
  CHECK(*map.entries.find(RuntimeValue(std::int64_t{999})) == RuntimeValue(std::int64_t{998001}));
  // Less room than it holds, or as much, changes nothing; the order of the entries stays.
  map.entries.reserve(10);
  map.entries.reserve(1000);
  CHECK(map.entries.find(RuntimeValue(std::int64_t{0})) == &first);
  CHECK(map.entries.key_at(0) == RuntimeValue(std::int64_t{0}));
  CHECK(map.entries.key_at(999) == RuntimeValue(std::int64_t{999}));
  // With removed entries, more room drops them and keeps the rest in order.
  for (std::int64_t i = 0; i < 1000; i += 2) CHECK(map.entries.erase(RuntimeValue(i)));
  map.entries.reserve(5000);
  CHECK_EQ(map.entries.size(), 500u);
  CHECK(map.entries.key_at(0) == RuntimeValue(std::int64_t{1}));
  CHECK(map.entries.find(RuntimeValue(std::int64_t{2})) == nullptr);
  CHECK(*map.entries.find(RuntimeValue(std::int64_t{3})) == RuntimeValue(std::int64_t{9}));
}
