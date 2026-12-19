// The parallel ordered map and set (include/conforma/par.hpp) on its own: each operation,
// and four threads putting, removing, reading, walking and popping at once, with the
// invariants checked when they are done. Threads are made as the runtime makes them:
// detached, counted out with fetch-add, waited for by spinning; no join.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "conforma/par.hpp"
#include "test_framework.hpp"

using namespace conforma;

namespace {

struct NoEnv {};
using IntStore = par::Store<std::int64_t, std::int64_t, NoEnv>;

std::string show_pair(const std::int64_t& k, const std::int64_t& v) { return std::to_string(k) + ": " + std::to_string(v); }

/// A map of Ints ordered by key, and by value in its index 1 (`index_by_value`).
std::shared_ptr<IntStore> int_map(bool index_by_value) {
  auto store = std::make_shared<IntStore>(
      par::Kind::Map, [](NoEnv&, const std::int64_t& k, const std::int64_t&, std::string& out) { par::put_word(out, par::int_word(k)); },
      &show_pair);
  if (index_by_value) {
    store->add_order(par::Order::Lex, 0,
                     [](NoEnv&, const std::int64_t&, const std::int64_t& v, std::string& out) { par::put_word(out, par::int_word(v)); });
  }
  return store;
}

std::string key_of(std::int64_t k) {
  std::string out;
  par::put_word(out, par::int_word(k));
  return out;
}

std::vector<std::int64_t> keys_in_order(const IntStore& s, unsigned index, bool back) {
  std::vector<std::int64_t> out;
  s.walk(index, nullptr, nullptr, back, [&](const IntStore::Entry& e) {
    out.push_back(e.id);
    return true;
  });
  return out;
}

/// Runs `body(t)` on `n` detached threads and spins until every one is done.
template <class F>
void on_threads(unsigned n, F body) {
  auto done = std::make_shared<std::atomic<unsigned>>(0);
  auto go = std::make_shared<std::atomic<bool>>(false);
  for (unsigned t = 0; t < n; ++t) {
    std::thread([t, done, go, body]() {
      while (!go->load(std::memory_order_acquire)) spin_pause();
      body(t);
      done->fetch_add(1, std::memory_order_acq_rel);
    }).detach();
  }
  go->store(true, std::memory_order_release);
  while (done->load(std::memory_order_acquire) != n) spin_pause();
}

}  // namespace

TEST(par, a_store_puts_gets_replaces_and_removes) {
  auto s = int_map(true);
  NoEnv env;
  bool done = false;
  CHECK(!s->put(env, 5, 50, true, done).has_value());
  CHECK(done);
  CHECK(!s->put(env, 1, 70, true, done).has_value());
  CHECK(!s->put(env, 9, 10, true, done).has_value());
  const std::optional<std::int64_t> was = s->put(env, 5, 55, true, done);
  CHECK(was.has_value() && *was == 50);
  CHECK(!s->put(env, 9, 99, false, done).has_value());
  CHECK(!done);
  CHECK_EQ(s->size(), 3);
  CHECK_EQ(s->describe(), std::string("ParMap{1: 70, 5: 55, 9: 10}"));
  CHECK_EQ(s->describe_order(1), std::string("ParIndex{9: 10, 5: 55, 1: 70}"));
  CHECK(keys_in_order(*s, 0, true) == (std::vector<std::int64_t>{9, 5, 1}));
  CHECK(keys_in_order(*s, 1, true) == (std::vector<std::int64_t>{1, 5, 9}));
  const auto gone = s->remove(key_of(5));
  CHECK(gone.has_value() && gone->second == 55);
  CHECK(!s->remove(key_of(5)).has_value());
  CHECK_EQ(s->size(), 2);
  CHECK_EQ(s->describe_order(1), std::string("ParIndex{9: 10, 1: 70}"));
  CHECK(!s->put(env, 5, 5, false, done).has_value());
  CHECK(done);
  CHECK_EQ(s->describe(), std::string("ParMap{1: 70, 5: 5, 9: 10}"));
}

TEST(par, a_store_walks_between_keys_both_ways_and_stops) {
  auto s = int_map(true);
  NoEnv env;
  bool done = false;
  for (std::int64_t k = 0; k < 100; ++k) (void)s->put(env, k, (k * 37) % 100, true, done);
  std::vector<std::int64_t> got;
  const std::string lo = key_of(10);
  const std::string hi = key_of(20);
  s->walk(0, &lo, &hi, false, [&](const IntStore::Entry& e) {
    got.push_back(e.id);
    return true;
  });
  CHECK_EQ(got.size(), 11u);
  CHECK_EQ(got.front(), 10);
  CHECK_EQ(got.back(), 20);
  got.clear();
  s->walk(0, &lo, &hi, true, [&](const IntStore::Entry& e) {
    got.push_back(e.id);
    return got.size() < 3;
  });
  CHECK(got == (std::vector<std::int64_t>{20, 19, 18}));
  got.clear();
  s->walk(1, &lo, nullptr, false, [&](const IntStore::Entry& e) {
    got.push_back(e.val);
    return got.size() < 4;
  });
  CHECK(got == (std::vector<std::int64_t>{10, 11, 12, 13}));
  const auto first = s->pop(1, false);
  const auto last = s->pop(1, true);
  CHECK(first.has_value() && first->second == 0);
  CHECK(last.has_value() && last->second == 99);
  CHECK_EQ(s->size(), 98);
}

TEST(par, a_store_in_z_order_finds_the_points_in_a_box) {
  using Point = std::vector<std::uint64_t>;
  struct P2 {
    std::int64_t x, y;
  };
  auto s = std::make_shared<par::Store<std::int64_t, std::int64_t, NoEnv>>(
      par::Kind::Map, [](NoEnv&, const std::int64_t& k, const std::int64_t&, std::string& out) { par::put_word(out, par::int_word(k)); },
      &show_pair);
  // The point of entry k is (k % 64 - 32, k / 64 - 32), kept in the value as x * 1000 + y.
  const unsigned z = s->add_order(par::Order::Z, 2, [](NoEnv&, const std::int64_t& k, const std::int64_t&, std::string& out) {
    par::put_z_key(out, {par::int_word(k % 64 - 32), par::int_word(k / 64 - 32)});
  });
  NoEnv env;
  bool done = false;
  for (std::int64_t k = 0; k < 64 * 64; ++k) (void)s->put(env, k, k, true, done);
  const Point lo{par::int_word(-5), par::int_word(3)};
  const Point hi{par::int_word(7), par::int_word(9)};
  std::set<std::int64_t> seen;
  s->within(z, lo, hi, [&](const IntStore::Entry& e) {
    seen.insert(e.id);
    return true;
  });
  std::set<std::int64_t> want;
  for (std::int64_t k = 0; k < 64 * 64; ++k) {
    const P2 p{k % 64 - 32, k / 64 - 32};
    if (p.x >= -5 && p.x <= 7 && p.y >= 3 && p.y <= 9) want.insert(k);
  }
  CHECK_EQ(seen.size(), want.size());
  CHECK(seen == want);
  // The first order holds Ints alone: a box of one coordinate is a range of keys.
  seen.clear();
  s->within(0, Point{par::int_word(100)}, Point{par::int_word(104)}, [&](const IntStore::Entry& e) {
    seen.insert(e.id);
    return true;
  });
  CHECK((seen == std::set<std::int64_t>{100, 101, 102, 103, 104}));
}

TEST(par, z_order_compares_by_the_highest_differing_bit_and_bigmin_jumps_into_the_box) {
  const std::uint64_t a[2] = {1, 2};
  const std::uint64_t b[2] = {2, 1};
  CHECK_EQ(par::z_compare(a, b, 2), -1);  // interleaved y1x1 y0x0: a = (x=01, y=10) -> 1001... b = 0110
  const std::uint64_t c[2] = {3, 0};
  CHECK_EQ(par::z_compare(c, b, 2), 1);  // c = 1010, b = 1001
  CHECK_EQ(par::z_compare(a, a, 2), 0);
  // The box x in [2, 3], y in [2, 3] over 4 x 4: after (3, 1) in Z-order the next point in it is (2, 2).
  const std::uint64_t lo[2] = {2, 2};
  const std::uint64_t hi[2] = {3, 3};
  const std::uint64_t z[2] = {3, 1};
  std::uint64_t out[2] = {0, 0};
  CHECK(par::bigmin(z, lo, hi, 2, out));
  CHECK_EQ(out[0], 2u);
  CHECK_EQ(out[1], 2u);
  CHECK(par::float_word(-0.0) == par::float_word(0.0));
  CHECK(par::float_word(-1.5) < par::float_word(-1.0));
  CHECK(par::float_word(1e300) < par::float_word(std::nan("")));
}

TEST(par, an_index_is_made_before_the_first_value) {
  auto s = int_map(false);
  NoEnv env;
  bool done = false;
  (void)s->put(env, 1, 1, true, done);
  bool refused = false;
  try {
    s->add_order(par::Order::Lex, 0, [](NoEnv&, const std::int64_t&, const std::int64_t&, std::string&) {});
  } catch (const std::runtime_error&) {
    refused = true;
  }
  CHECK(refused);
}

TEST(par, two_threads_that_put_one_key_take_turns) {
  // Each key is put by four threads at once, each with its own value: the puts take effect
  // one after another, so exactly one finds the key empty, each other one finds the value of
  // the put before it, and the value left is the one no put found.
  auto s = int_map(true);
  constexpr std::int64_t keys = 2000;
  auto before = std::make_shared<std::vector<std::atomic<std::int64_t>>>(keys * 4);
  on_threads(4, [s, before](unsigned t) {
    NoEnv env;
    bool done = false;
    for (std::int64_t k = 0; k < keys; ++k) {
      const auto was = s->put(env, k, k * 10 + t, true, done);
      (*before)[k * 4 + t].store(was ? *was : -1, std::memory_order_relaxed);
    }
  });
  bool ok = true;
  for (std::int64_t k = 0; k < keys; ++k) {
    std::multiset<std::int64_t> found;
    for (unsigned t = 0; t < 4; ++t) found.insert((*before)[k * 4 + t].load(std::memory_order_relaxed));
    std::int64_t left = -2;
    s->walk(0, nullptr, nullptr, false, [&](const IntStore::Entry& e) {
      if (e.id == k) left = e.val;
      return e.id < k;
    });
    found.insert(left);
    std::multiset<std::int64_t> want{-1};
    for (unsigned t = 0; t < 4; ++t) want.insert(k * 10 + t);
    if (found != want) ok = false;
  }
  CHECK(ok);
  CHECK_EQ(s->size(), keys);
  // A set: of four threads that add one value at once, exactly one is told it was new.
  auto wins = std::make_shared<std::atomic<std::int64_t>>(0);
  auto set = int_map(false);
  on_threads(4, [set, wins](unsigned) {
    NoEnv env;
    bool done = false;
    for (std::int64_t k = 0; k < keys; ++k) {
      (void)set->put(env, k, 0, false, done);
      if (done) wins->fetch_add(1, std::memory_order_relaxed);
    }
  });
  CHECK_EQ(wins->load(), keys);
  CHECK_EQ(set->size(), keys);
}

TEST(par, four_threads_put_remove_get_walk_and_pop_at_once) {
  auto s = int_map(true);
  auto bad = std::make_shared<std::atomic<int>>(0);
  auto popped = std::make_shared<std::atomic<std::int64_t>>(0);
  constexpr std::int64_t range = 512;
  on_threads(4, [s, bad, popped](unsigned t) {
    NoEnv env;
    bool done = false;
    std::uint64_t r = 0x9E3779B97F4A7C15ull * (t + 1);
    for (int step = 0; step < 20000; ++step) {
      r ^= r << 13;
      r ^= r >> 7;
      r ^= r << 17;
      const std::int64_t k = static_cast<std::int64_t>(r % range);
      switch ((r >> 20) % 8) {
        case 0:
        case 1:
        case 2: (void)s->put(env, k, k * 1000 + static_cast<std::int64_t>(r % 997), true, done); break;
        case 3: (void)s->remove(key_of(k)); break;
        case 4: {
          // What a key holds was put for that key.
          const std::string key = key_of(k);
          s->walk(0, &key, &key, false, [&](const IntStore::Entry& e) {
            if (e.id != k || e.val / 1000 != k) bad->fetch_add(1);
            return true;
          });
          break;
        }
        case 5: {
          // A walk sees each key once, rising; in the index the values do not fall (a value can
          // come twice when its key is put again with the same value while the walk goes on).
          const bool by_key = (r >> 40) % 2 == 0;
          std::int64_t last = -1;
          s->walk(by_key ? 0u : 1u, nullptr, nullptr, false, [&](const IntStore::Entry& e) {
            const std::int64_t at = by_key ? e.id : e.val;
            if (by_key ? at <= last : at < last) bad->fetch_add(1);
            last = at;
            return true;
          });
          break;
        }
        case 6: {
          std::int64_t last = std::numeric_limits<std::int64_t>::max();
          s->walk(0, nullptr, nullptr, true, [&](const IntStore::Entry& e) {
            if (e.id >= last) bad->fetch_add(1);
            last = e.id;
            return e.id > k;
          });
          break;
        }
        default:
          if (s->pop(1, (r >> 30) % 2 == 0).has_value()) popped->fetch_add(1);
          break;
      }
    }
  });
  CHECK_EQ(bad->load(), 0);
  CHECK(popped->load() > 0);
  // Quiet again: both orders hold the same entries, as many as the count says.
  const std::vector<std::int64_t> by_key = keys_in_order(*s, 0, false);
  std::vector<std::int64_t> by_value = keys_in_order(*s, 1, false);
  CHECK_EQ(static_cast<std::int64_t>(by_key.size()), s->size());
  CHECK_EQ(by_value.size(), by_key.size());
  std::sort(by_value.begin(), by_value.end());
  CHECK(by_value == by_key);
  std::vector<std::int64_t> back = keys_in_order(*s, 0, true);
  std::reverse(back.begin(), back.end());
  CHECK(back == by_key);
  // Everything left comes out, the smallest value first.
  std::int64_t last = -1;
  std::int64_t out = 0;
  while (auto e = s->pop(1, false)) {
    CHECK(e->second > last);
    last = e->second;
    ++out;
  }
  CHECK_EQ(out, static_cast<std::int64_t>(by_key.size()));
  CHECK_EQ(s->size(), 0);
}

TEST(par, four_threads_split_chunks_while_others_walk_both_ways) {
  // Four threads put 40000 keys, each thread every fourth key of a scattered order, so that
  // the same chunks fill and split under all of them; meanwhile each thread walks a stretch of
  // both orders up and down: every walk sees its keys once, in order.
  auto s = int_map(true);
  auto bad = std::make_shared<std::atomic<int>>(0);
  constexpr std::int64_t n = 40000;
  on_threads(4, [s, bad](unsigned t) {
    NoEnv env;
    bool done = false;
    for (std::int64_t i = t; i < n; i += 4) {
      const std::int64_t k = (i * 7919) % n;
      (void)s->put(env, k, -k, true, done);
      if (i % 2000 < 4) {
        for (unsigned index = 0; index < 2; ++index) {
          std::int64_t last = std::numeric_limits<std::int64_t>::min();
          s->walk(index, nullptr, nullptr, false, [&](const IntStore::Entry& e) {
            const std::int64_t at = index == 0 ? e.id : e.val;
            if (at <= last || e.val != -e.id) bad->fetch_add(1);
            last = at;
            return true;
          });
          last = std::numeric_limits<std::int64_t>::max();
          s->walk(index, nullptr, nullptr, true, [&](const IntStore::Entry& e) {
            const std::int64_t at = index == 0 ? e.id : e.val;
            if (at >= last) bad->fetch_add(1);
            last = at;
            return true;
          });
        }
      }
    }
  });
  CHECK_EQ(bad->load(), 0);
  CHECK_EQ(s->size(), n);
  const std::vector<std::int64_t> up = keys_in_order(*s, 0, false);
  CHECK_EQ(static_cast<std::int64_t>(up.size()), n);
  bool rising = true;
  for (std::int64_t k = 0; k < static_cast<std::int64_t>(up.size()); ++k) rising = rising && up[k] == k;
  CHECK(rising);
  std::vector<std::int64_t> by_value = keys_in_order(*s, 1, true);
  CHECK(by_value == up);
  // Each order is in chunks of at most 64 cells, n cells in all.
  for (unsigned index = 0; index < 2; ++index) {
    const auto [headers, cells] = s->chunks(index);
    CHECK_EQ(cells, static_cast<std::size_t>(n));
    CHECK(headers >= static_cast<std::size_t>(n / 64));
  }
}

TEST(par, walks_go_on_while_every_entry_is_taken_out_and_put_back) {
  // Two threads take every key out (one from each end, by pop and by remove) and put half of
  // them back, while two walk up and down: a walk sees keys in order, once; chunks left empty
  // take their headers out (chunks are not merged, so only the cells are counted), and the
  // map fills again after.
  auto s = int_map(true);
  NoEnv env;
  bool done = false;
  constexpr std::int64_t n = 20000;
  for (std::int64_t k = 0; k < n; ++k) (void)s->put(env, k, k, true, done);
  auto bad = std::make_shared<std::atomic<int>>(0);
  auto taken = std::make_shared<std::atomic<std::int64_t>>(0);
  auto writers = std::make_shared<std::atomic<int>>(2);
  on_threads(4, [s, bad, taken, writers](unsigned t) {
    NoEnv e;
    bool d = false;
    if (t < 2) {
      for (std::int64_t i = 0; i < n / 2; ++i) {
        if (t == 0) {
          if (s->pop(1, false).has_value()) taken->fetch_add(1);
        } else {
          if (s->remove(key_of(n - 1 - i)).has_value()) taken->fetch_add(1);
        }
        if (i % 4 == 0) (void)s->put(e, n + i * 2 + t, n + i * 2 + t, true, d);
      }
      writers->fetch_sub(1);
      return;
    }
    while (writers->load() > 0) {
      std::int64_t last = t == 2 ? std::numeric_limits<std::int64_t>::min() : std::numeric_limits<std::int64_t>::max();
      s->walk(t == 2 ? 0u : 1u, nullptr, nullptr, t == 3, [&](const IntStore::Entry& x) {
        if (t == 2 ? x.id <= last : x.val >= last) bad->fetch_add(1);
        last = t == 2 ? x.id : x.val;
        return true;
      });
    }
  });
  CHECK_EQ(bad->load(), 0);
  CHECK_EQ(taken->load(), n);
  const std::int64_t back = 2 * ((n / 2 + 3) / 4);
  CHECK_EQ(s->size(), back);
  CHECK_EQ(static_cast<std::int64_t>(keys_in_order(*s, 0, true).size()), back);
  CHECK_EQ(static_cast<std::int64_t>(keys_in_order(*s, 1, false).size()), back);
  CHECK_EQ(s->chunks(0).second, static_cast<std::size_t>(back));
  CHECK_EQ(s->chunks(1).second, static_cast<std::size_t>(back));
  const std::size_t headers = s->chunks(0).first;
  while (s->pop(0, true).has_value()) {
  }
  CHECK_EQ(s->size(), 0);
  CHECK_EQ(s->chunks(0).second, 0u);
  CHECK_EQ(s->chunks(1).second, 0u);
  CHECK(s->chunks(0).first < headers);  // emptied chunks took their headers out
  for (std::int64_t k = 0; k < 1000; ++k) (void)s->put(env, k, k, true, done);
  CHECK_EQ(keys_in_order(*s, 0, false).size(), 1000u);
}

TEST(par, a_rising_run_of_keys_fills_each_chunk) {
  auto s = int_map(false);
  NoEnv env;
  bool done = false;
  for (std::int64_t k = 0; k < 64 * 100; ++k) (void)s->put(env, k, k, true, done);
  const auto [headers, cells] = s->chunks(0);
  CHECK_EQ(cells, 6400u);
  CHECK(headers <= 101u);
  std::vector<std::int64_t> down = keys_in_order(*s, 0, true);
  CHECK_EQ(down.size(), 6400u);
  CHECK(down.front() == 6399 && down.back() == 0);
}

TEST(par, four_threads_put_rising_runs_in_blocks_while_they_walk) {
  // Blocks of 1000 rising keys handed out in turn to four threads (as par_for shares out a
  // range), in a map with an index by value: each thread's keys go in after its last one, by
  // appends to the end of a chunk, next to another thread's block. Walks along the way see
  // each order rise, once; at the end each order holds every key and the first is in chunks
  // that runs filled.
  auto s = int_map(true);
  auto bad = std::make_shared<std::atomic<int>>(0);
  auto next = std::make_shared<std::atomic<std::int64_t>>(0);
  constexpr std::int64_t n = 40000;
  constexpr std::int64_t block = 1000;
  on_threads(4, [s, bad, next](unsigned) {
    NoEnv env;
    bool done = false;
    for (;;) {
      const std::int64_t b = next->fetch_add(block);
      if (b >= n) break;
      for (std::int64_t k = b; k < b + block; ++k) (void)s->put(env, k, k * 3, true, done);
      for (unsigned index = 0; index < 2; ++index) {
        std::int64_t last = std::numeric_limits<std::int64_t>::min();
        s->walk(index, nullptr, nullptr, index == 1, [&](const IntStore::Entry& e) {
          const std::int64_t at = index == 0 ? e.id : -e.val;
          if (at <= last || e.val != e.id * 3) bad->fetch_add(1);
          last = at;
          return true;
        });
      }
    }
  });
  CHECK_EQ(bad->load(), 0);
  CHECK_EQ(s->size(), n);
  const std::vector<std::int64_t> up = keys_in_order(*s, 0, false);
  bool all = static_cast<std::int64_t>(up.size()) == n;
  for (std::int64_t k = 0; all && k < n; ++k) all = up[k] == k;
  CHECK(all);
  CHECK(keys_in_order(*s, 1, false) == up);
  const auto [headers, cells] = s->chunks(0);
  CHECK_EQ(cells, static_cast<std::size_t>(n));
  CHECK(headers <= static_cast<std::size_t>(n / 64 + 3 * (n / block) + 4));
  CHECK_EQ(s->chunks(1).second, static_cast<std::size_t>(n));
}

TEST(par, four_threads_append_at_one_end_at_once) {
  // Every key goes after the last one, from four threads at once (thread t puts the keys t,
  // t + 4, ...): they claim the same next cell of the same chunk, and the ones that lose copy
  // the chunk or look again. Then the same threads take out every third key while they walk.
  auto s = int_map(false);
  auto bad = std::make_shared<std::atomic<int>>(0);
  auto put = std::make_shared<std::atomic<int>>(4);
  constexpr std::int64_t n = 40000;
  on_threads(4, [s, bad, put](unsigned t) {
    NoEnv env;
    bool done = false;
    for (std::int64_t k = t; k < n; k += 4) {
      (void)s->put(env, k, -k, true, done);
      if (!done) bad->fetch_add(1);
    }
    put->fetch_sub(1);
    while (put->load() > 0) spin_pause();
    for (std::int64_t k = t; k < n; k += 4) {
      if (k % 3 == 0 && !s->remove(key_of(k)).has_value()) bad->fetch_add(1);
      if (k % 1000 < 4) {
        std::int64_t last = std::numeric_limits<std::int64_t>::max();
        s->walk(0, nullptr, nullptr, true, [&](const IntStore::Entry& e) {
          if (e.id >= last || e.val != -e.id) bad->fetch_add(1);
          last = e.id;
          return true;
        });
      }
    }
  });
  CHECK_EQ(bad->load(), 0);
  const std::vector<std::int64_t> up = keys_in_order(*s, 0, false);
  std::vector<std::int64_t> want;
  for (std::int64_t k = 0; k < n; ++k) {
    if (k % 3 != 0) want.push_back(k);
  }
  CHECK(up == want);
  CHECK_EQ(s->size(), static_cast<std::int64_t>(want.size()));
  CHECK_EQ(s->chunks(0).second, want.size());
}

TEST(par, z_order_heads_keep_the_order_of_the_points) {
  // Points of 2, 3 and 16 coordinates over the whole 64-bit range: an index in Z order walks
  // them in the order z_compare gives (the head of each key, the first 64 bits of its
  // interleaved coordinates, decides first), and `within` finds what a scan of every point
  // finds.
  for (const unsigned d : {2u, 3u, 16u}) {
    auto points = std::make_shared<std::vector<std::vector<std::uint64_t>>>();
    std::uint64_t r = 88172645463325252ull + d;
    const auto next = [&r] {
      r ^= r << 13;
      r ^= r >> 7;
      r ^= r << 17;
      return r;
    };
    constexpr std::int64_t n = 3000;
    for (std::int64_t i = 0; i < n; ++i) {
      std::vector<std::uint64_t> p(d);
      // Half the points share their high bits, so heads are often equal and the whole key decides.
      for (unsigned j = 0; j < d; ++j) p[j] = i % 2 == 0 ? next() : (next() & 0xffffull) | 0x8000000000000000ull;
      points->push_back(p);
    }
    auto s = int_map(false);
    const unsigned z = s->add_order(par::Order::Z, d, [points](NoEnv&, const std::int64_t& k, const std::int64_t&, std::string& out) {
      par::put_z_key(out, (*points)[static_cast<std::size_t>(k)]);
    });
    NoEnv env;
    bool done = false;
    for (std::int64_t i = 0; i < n; ++i) (void)s->put(env, i, i, true, done);
    const std::vector<std::int64_t> order = keys_in_order(*s, z, false);
    CHECK_EQ(static_cast<std::int64_t>(order.size()), n);
    bool rising = true;
    for (std::size_t i = 1; i < order.size(); ++i) {
      const auto& a = (*points)[static_cast<std::size_t>(order[i - 1])];
      const auto& b = (*points)[static_cast<std::size_t>(order[i])];
      rising = rising && par::z_compare(a.data(), b.data(), d) <= 0;
    }
    CHECK(rising);
    CHECK(keys_in_order(*s, z, true) == std::vector<std::int64_t>(order.rbegin(), order.rend()));
    for (int box = 0; box < 20; ++box) {
      std::vector<std::uint64_t> lo(d);
      std::vector<std::uint64_t> hi(d);
      for (unsigned j = 0; j < d; ++j) {
        const std::uint64_t a = box % 2 == 0 ? next() : (next() & 0xffffull) | 0x8000000000000000ull;
        const std::uint64_t b = box % 2 == 0 ? next() : (next() & 0xffffull) | 0x8000000000000000ull;
        lo[j] = std::min(a, b);
        hi[j] = std::max(a, b);
      }
      std::set<std::int64_t> seen;
      s->within(z, lo, hi, [&](const IntStore::Entry& e) {
        seen.insert(e.id);
        return true;
      });
      std::set<std::int64_t> want;
      for (std::int64_t i = 0; i < n; ++i) {
        if (par::inside((*points)[static_cast<std::size_t>(i)].data(), lo.data(), hi.data(), d)) want.insert(i);
      }
      CHECK(seen == want);
    }
  }
}
