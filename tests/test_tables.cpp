// The tables of conforma/map.hpp: a map in the order of insertion, names with their labels, a list in one pointer.
#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "conforma/map.hpp"
#include "test_framework.hpp"

using namespace conforma;

namespace {

struct KeyMix {
  std::size_t operator()(std::int64_t key) const noexcept { return static_cast<std::size_t>(mix_key(static_cast<std::uint64_t>(key))); }
};
struct AllTheSame {  // every key in one chain of slots, with the same bits of its hash
  std::size_t operator()(std::int64_t) const noexcept { return 7; }
};

/// A long run of insertions, removals and lookups, held against a map of the standard library and a list of the keys in
/// the order they went in.
template <class Hash>
void compare_with_a_plain_map(std::int64_t keys, int steps) {
  OrderedMap<std::int64_t, std::int64_t, Hash> map;
  std::map<std::int64_t, std::int64_t> plain;
  std::vector<std::int64_t> order;
  std::uint64_t draw = 1;
  for (int step = 0; step < steps; ++step) {
    draw = mix_key(draw + 0x9e3779b97f4a7c15ULL);
    const auto key = static_cast<std::int64_t>(draw % static_cast<std::uint64_t>(keys));
    if ((draw >> 32) % 3 == 0) {
      const bool had = plain.erase(key) != 0;
      CHECK_EQ(map.erase(key), had);
      if (had) order.erase(std::find(order.begin(), order.end(), key));
    } else {
      if (plain.count(key) == 0) order.push_back(key);
      map.slot(key) = step;
      plain[key] = step;
    }
  }
  CHECK_EQ(map.size(), plain.size());
  CHECK(map.keys() == order);
  for (std::int64_t key = 0; key < keys; ++key) {
    const std::int64_t* found = map.find(key);
    const auto there = plain.find(key);
    CHECK_EQ(found != nullptr, there != plain.end());
    if (found != nullptr && there != plain.end()) CHECK_EQ(*found, there->second);
  }
}

}  // namespace

TEST(tables, a_map_keeps_its_keys_in_order_through_insertions_and_removals) {
  compare_with_a_plain_map<KeyMix>(400, 20000);
  compare_with_a_plain_map<KeyMix>(5000, 20000);
  compare_with_a_plain_map<AllTheSame>(40, 2000);
}

TEST(tables, a_map_with_room_made_first_and_one_emptied) {
  OrderedMap<std::int64_t, std::string, KeyMix> map;
  map.reserve(1000);
  for (std::int64_t i = 0; i < 1000; ++i) map.slot(i * 3) = std::to_string(i);
  CHECK_EQ(map.size(), std::size_t{1000});
  CHECK_EQ(map.positions(), std::size_t{1000});
  CHECK(!map.gone(5));
  CHECK(map.erase(15));
  CHECK(map.gone(5));
  CHECK(!map.erase(15));
  map.slot(15) = "again";  // a key put in again goes to the end
  CHECK_EQ(map.keys().back(), std::int64_t{15});
  const auto copy = map;
  CHECK(copy == map);
  map.slot(3) = "other";
  CHECK(!(copy == map));
  map.clear();
  CHECK(map.empty());
  CHECK(map.find(3) == nullptr);
  map.slot(3) = "new";
  CHECK(map.values() == std::vector<std::string>{"new"});
}

TEST(tables, names_by_their_labels_and_labels_by_their_names) {
  NameTable names;
  CHECK(names.empty());
  CHECK(names.find("a") == NameTable::kNone);
  CHECK(names.place_of(1) == NameTable::kNone);
  // Labels with gaps, names of every length, one of them empty.
  std::map<std::uint64_t, std::string> plain;
  for (std::uint64_t i = 0; i < 3000; ++i) {
    const std::uint64_t label = 10 + i * (i % 7 == 0 ? 2 : 1) + i * 2;
    if (!plain.empty() && label <= plain.rbegin()->first) continue;
    const std::string name = i == 0 ? std::string() : std::string(static_cast<std::size_t>(i % 40), 'n') + std::to_string(i);
    names.add(name, label);
    plain[label] = name;
  }
  const auto check_all = [&] {
    CHECK_EQ(names.size(), plain.size());
    std::vector<std::pair<std::uint64_t, std::string>> walked;
    names.each([&](std::string_view name, std::uint64_t label) { walked.emplace_back(label, std::string(name)); });
    CHECK(walked == (std::vector<std::pair<std::uint64_t, std::string>>(plain.begin(), plain.end())));
    for (std::uint64_t label = 0; label < 9100; ++label) {
      const std::size_t place = names.place_of(label);
      const auto there = plain.find(label);
      CHECK_EQ(place != NameTable::kNone, there != plain.end());
      if (place == NameTable::kNone || there == plain.end()) continue;
      CHECK_EQ(names.label_at(place), label);
      CHECK_EQ(names.name_at(place), std::string_view(there->second));
      CHECK_EQ(names.find(there->second), place);
    }
  };
  check_all();
  // Two of three go, and with them, when they are more than half, their letters.
  const std::size_t before = names.bytes();
  std::vector<std::uint64_t> gone;
  for (const auto& [label, name] : plain) {
    if (label % 3 != 0) gone.push_back(label);
  }
  for (const std::uint64_t label : gone) {
    names.remove(names.place_of(label));
    CHECK(names.find(plain[label]) == NameTable::kNone);
    plain.erase(label);
  }
  check_all();
  CHECK(names.bytes() <= before);
  // A name that went may come back, under a new label.
  names.add("n1", 100000);
  plain[100000] = "n1";
  check_all();
  CHECK_EQ(names.label_at(names.find("n1")), std::uint64_t{100000});
  names.clear();
  CHECK(names.empty());
  CHECK(names.find("n1") == NameTable::kNone);
}

TEST(tables, a_short_list_holds_what_a_vector_holds) {
  CHECK_EQ(sizeof(ShortList<std::uint32_t>), sizeof(void*));
  ShortList<std::uint32_t> list;
  std::vector<std::uint32_t> plain;
  const auto same = [&] { return std::vector<std::uint32_t>(list.begin(), list.end()) == plain && list.size() == plain.size() && list.empty() == plain.empty(); };
  CHECK(same());
  CHECK_EQ(list.bytes(), std::size_t{0});
  std::uint64_t draw = 5;
  for (int step = 0; step < 4000; ++step) {
    draw = mix_key(draw + 1);
    const auto item = static_cast<std::uint32_t>(draw >> 8);
    const std::size_t at = plain.empty() ? 0 : static_cast<std::size_t>(draw % (plain.size() + 1));
    if (draw % 5 < 3) {
      list.insert(list.begin() + at, item);
      plain.insert(plain.begin() + static_cast<std::ptrdiff_t>(at), item);
    } else if (draw % 5 == 3) {
      list.push_back(item);
      plain.push_back(item);
    } else if (at < plain.size()) {
      const std::size_t to = std::min(plain.size(), at + 3);
      list.erase(list.begin() + at, list.begin() + to);
      plain.erase(plain.begin() + static_cast<std::ptrdiff_t>(at), plain.begin() + static_cast<std::ptrdiff_t>(to));
    }
  }
  CHECK(same());
  CHECK(list.bytes() >= plain.size() * sizeof(std::uint32_t));
  ShortList<std::uint32_t> copy = list;
  list.clear();
  CHECK(list.empty());
  CHECK(std::vector<std::uint32_t>(copy.begin(), copy.end()) == plain);
  list = std::move(copy);
  CHECK(same());
  list.resize(plain.size() + 2);  // what it did not have is 0
  CHECK_EQ(list[plain.size()], 0u);
  list.resize(1);
  CHECK_EQ(list.size(), std::size_t{1});
  CHECK_EQ(list[0], plain[0]);
  list.erase(list.begin(), list.end());
  CHECK(list.empty());
  ShortList<std::uint32_t> none;
  none.erase(none.begin(), none.end());
  CHECK(none.empty());
}
