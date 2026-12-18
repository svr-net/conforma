#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

#include "conforma/common.hpp"
#include "test_framework.hpp"

using conforma::Rng;

TEST(common, rng_same_seed_same_stream) {
  Rng a(1234);
  Rng b(1234);
  for (int i = 0; i < 1000; ++i) CHECK(a.next() == b.next());
  Rng c(1235);
  bool differs = false;
  Rng d(1234);
  for (int i = 0; i < 16; ++i) differs = differs || (c.next() != d.next());
  CHECK(differs);
}

TEST(common, rng_uniform_range_and_mean) {
  Rng r(7);
  double sum = 0.0;
  const int n = 200000;
  for (int i = 0; i < n; ++i) {
    const double u = r.uniform();
    CHECK(u >= 0.0 && u < 1.0);
    sum += u;
  }
  CHECK_NEAR(sum / n, 0.5, 0.01);
}

TEST(common, rng_below_is_in_range) {
  Rng r(99);
  int counts[5] = {0, 0, 0, 0, 0};
  for (int i = 0; i < 50000; ++i) {
    const auto v = r.below(5);
    CHECK(v < 5);
    ++counts[v];
  }
  for (const int c : counts) CHECK_NEAR(c / 50000.0, 0.2, 0.02);
  CHECK(r.below(0) == 0);
  CHECK(r.below(1) == 0);
}

TEST(common, rng_state_roundtrip) {
  Rng a(5);
  for (int i = 0; i < 10; ++i) a.next();
  Rng b(0);
  b.set_state(a.state());
  for (int i = 0; i < 100; ++i) CHECK(a.next() == b.next());
}

TEST(common, json_escape_and_format) {
  CHECK_EQ(conforma::json_escape("a\"b\\c\n"), std::string("a\\\"b\\\\c\\n"));
  CHECK_EQ(conforma::format_double(0.5), std::string("0.5"));
  CHECK_EQ(conforma::format_double(1.0 / 3.0, 4), std::string("0.3333"));
}

// --- waiting without locks ---------------------------------------------------------

TEST(common, a_parked_thread_sleeps_until_the_word_changes) {
  using namespace std::chrono_literals;
  // The word no longer holds what was seen: park returns at once.
  std::atomic<std::uint32_t> word{1};
  const auto t0 = std::chrono::steady_clock::now();
  conforma::park(word, 0, 10s);
  CHECK(std::chrono::steady_clock::now() - t0 < 5s);
  // Nobody changes the word: park ends when its time is over.
  const auto t1 = std::chrono::steady_clock::now();
  conforma::park(word, 1, 30ms);
  CHECK(std::chrono::steady_clock::now() - t1 >= 20ms);
  // Another thread changes the word and wakes the sleeper.
  std::atomic<bool> woke{false};
  std::thread sleeper([&] {
    while (word.load() == 1) conforma::park(word, 1);
    woke.store(true);
  });
  std::this_thread::sleep_for(20ms);
  CHECK(!woke.load());
  word.store(2);
  conforma::unpark_all(word);
  sleeper.join();
  CHECK(woke.load());
}

TEST(common, a_signal_never_loses_a_wake_up) {
  // Producers hand out `total` units of work and raise the signal for each;
  // consumers sleep on the signal when they find none. Every unit must be
  // taken, and every consumer must come back: a lost wake-up would leave one
  // asleep for ever, and the join below would not return.
  conforma::Signal signal;
  std::atomic<int> work{0};
  std::atomic<int> taken{0};
  std::atomic<bool> closed{false};
  const int producers = 3;
  const int consumers = 3;
  const int each = 20000;
  const int total = producers * each;
  std::vector<std::thread> threads;
  for (int c = 0; c < consumers; ++c) {
    threads.emplace_back([&] {
      for (;;) {
        const std::uint32_t seen = signal.seen();
        int have = work.load();
        bool took = false;
        while (have > 0 && !took) took = work.compare_exchange_weak(have, have - 1);
        if (took) {
          taken.fetch_add(1);
          continue;
        }
        if (closed.load()) return;
        signal.wait(seen);
      }
    });
  }
  for (int p = 0; p < producers; ++p) {
    threads.emplace_back([&] {
      for (int i = 0; i < each; ++i) {
        work.fetch_add(1);
        signal.raise_one();
      }
    });
  }
  for (int p = 0; p < producers; ++p) threads[static_cast<std::size_t>(consumers + p)].join();
  while (taken.load() < total) std::this_thread::yield();
  closed.store(true);
  signal.raise_all();
  for (int c = 0; c < consumers; ++c) threads[static_cast<std::size_t>(c)].join();
  CHECK_EQ(taken.load(), total);
  CHECK_EQ(work.load(), 0);
}

TEST(common, a_spin_word_admits_one_thread_at_a_time) {
  conforma::SpinWord word;
  long long plain = 0;  // not atomic: only the word keeps the threads apart
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 50000; ++i) {
        const conforma::SpinHold hold(word);
        ++plain;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK_EQ(plain, 200000ll);
}
