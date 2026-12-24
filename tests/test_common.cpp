#include <atomic>
#include <chrono>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "conforma/common.hpp"
#include "conforma/kernel.hpp"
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

TEST(common, a_spinning_thread_waits_until_the_word_changes) {
  using namespace std::chrono_literals;
  // The word no longer holds what was seen: spin_while returns at once, with true.
  std::atomic<std::uint32_t> word{1};
  const auto t0 = std::chrono::steady_clock::now();
  CHECK(conforma::spin_while(word, 0, 10s));
  CHECK(std::chrono::steady_clock::now() - t0 < 5s);
  // Nobody changes the word: spin_while ends when its time is over, with false.
  const auto t1 = std::chrono::steady_clock::now();
  CHECK(!conforma::spin_while(word, 1, 30ms));
  CHECK(std::chrono::steady_clock::now() - t1 >= 30ms);
  // Another thread changes the word: the spinner sees it, with nothing to wake it.
  std::atomic<bool> saw{false};
  std::atomic<bool> spinning{false};
  std::thread spinner([&] {
    spinning.store(true);
    if (conforma::spin_while(word, 1)) saw.store(true);
  });
  while (!spinning.load()) std::this_thread::yield();
  CHECK(!saw.load());
  word.store(2);
  spinner.join();
  CHECK(saw.load());
}

TEST(common, a_signal_never_loses_a_wake_up) {
  // Producers hand out `total` units of work and raise the signal for each;
  // consumers spin on the signal when they find none. Every unit must be
  // taken, and every consumer must come back: a lost wake-up would leave one
  // spinning for ever, and the join below would not return.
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
        signal.raise();
      }
    });
  }
  for (int p = 0; p < producers; ++p) threads[static_cast<std::size_t>(consumers + p)].join();
  while (taken.load() < total) std::this_thread::yield();
  closed.store(true);
  signal.raise();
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

TEST(common, the_processors_are_counted_from_one_to_256) {
  CHECK(conforma::processors() >= 1u);
  CHECK(conforma::processors() <= 256u);
}

// --- the threads a loop is shared out among (KernelPool) ---------------------------------

namespace {

/// Threads that do nothing but help with loops, as the idle threads of an actor system do.
struct Helpers {
  conforma::Signal wake;
  conforma::KernelPool pool;
  std::atomic<bool> quit{false};
  std::vector<std::thread> threads;

  explicit Helpers(unsigned n) : pool(n, wake) {
    for (unsigned who = 1; who <= n; ++who) {
      threads.emplace_back([this, who] {
        for (;;) {
          const std::uint32_t seen = wake.seen();
          if (pool.help(who)) continue;
          if (quit.load(std::memory_order_acquire)) return;
          wake.wait(seen);
        }
      });
    }
  }
  ~Helpers() {
    quit.store(true, std::memory_order_release);
    wake.raise();
    for (std::thread& thread : threads) thread.join();
  }
};

/// Waits until `count` is `wanted`, at most 60 s: whether it came to that.
bool comes_to(const std::atomic<int>& count, int wanted) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (count.load(std::memory_order_acquire) < wanted) {
    if (std::chrono::steady_clock::now() > end) return false;
    std::this_thread::yield();
  }
  return true;
}

}  // namespace

TEST(kernel, a_loop_is_shared_out_and_each_item_runs_once) {
  Helpers three(3);
  conforma::KernelPool& pool = three.pool;
  CHECK_EQ(pool.helpers(), 3u);
  for (int round = 0; round < 200; ++round) {
    const std::size_t n = 1000 + static_cast<std::size_t>(round) * 37;
    std::vector<std::atomic<int>> hits(n);
    const bool shared = pool.run(n, round % 3 == 0 ? 0 : static_cast<std::size_t>(round % 11 + 1),
                                 [&hits](unsigned who, std::size_t begin, std::size_t end) {
                                   CHECK(who < 4u);
                                   for (std::size_t i = begin; i < end; ++i) hits[i].fetch_add(1, std::memory_order_relaxed);
                                 });
    CHECK(shared);
    int wrong = 0;
    for (std::size_t i = 0; i < n; ++i) wrong += hits[i].load(std::memory_order_relaxed) == 1 ? 0 : 1;
    CHECK_EQ(wrong, 0);
  }
}

TEST(kernel, the_error_told_is_that_of_the_first_part_that_throws) {
  Helpers three(3);
  conforma::KernelPool& pool = three.pool;
  for (int round = 0; round < 50; ++round) {
    std::vector<std::atomic<int>> done(4000);
    std::string told;
    try {
      (void)pool.run(done.size(), 1, [&done](unsigned, std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
          if (i == 1500 || i == 3000) throw std::runtime_error("at " + std::to_string(i));
          done[i].fetch_add(1, std::memory_order_relaxed);
        }
      });
    } catch (const std::runtime_error& e) {
      told = e.what();
    }
    CHECK_EQ(told, std::string("at 1500"));
    int missing = 0;
    for (std::size_t i = 0; i < 1500; ++i) missing += done[i].load(std::memory_order_relaxed) == 1 ? 0 : 1;
    CHECK_EQ(missing, 0);
  }
  // The pool works on after a loop that threw.
  std::atomic<long> sum{0};
  CHECK(pool.run(100, 0, [&sum](unsigned, std::size_t begin, std::size_t end) {
    for (std::size_t i = begin; i < end; ++i) sum.fetch_add(static_cast<long>(i), std::memory_order_relaxed);
  }));
  CHECK_EQ(sum.load(), 4950L);
}

TEST(kernel, a_loop_inside_a_part_is_shared_out_too) {
  Helpers three(3);
  conforma::KernelPool& pool = three.pool;
  // One part, and in it a loop of four parts that wait for each other: it ends only when four
  // threads are in it at once, the one the outer part runs on and the three helpers.
  std::atomic<int> met{0};
  std::atomic<int> together{0};
  CHECK(pool.run(1, 1, [&](unsigned, std::size_t, std::size_t) {
    CHECK(pool.run(4, 1, [&](unsigned, std::size_t, std::size_t) {
      met.fetch_add(1, std::memory_order_acq_rel);
      if (comes_to(met, 4)) together.fetch_add(1, std::memory_order_relaxed);
    }));
  }));
  CHECK_EQ(together.load(), 4);
  // Loops three deep, each item once.
  std::atomic<long> sum{0};
  CHECK(pool.run(20, 1, [&](unsigned, std::size_t a, std::size_t) {
    CHECK(pool.run(20, 1, [&](unsigned, std::size_t b, std::size_t) {
      CHECK(pool.run(20, 3, [&](unsigned, std::size_t begin, std::size_t end) {
        for (std::size_t c = begin; c < end; ++c) sum.fetch_add(static_cast<long>(a * 400 + b * 20 + c), std::memory_order_relaxed);
      }));
    }));
  }));
  CHECK_EQ(sum.load(), 8000L * 7999 / 2);
  // What a part of the inner loop throws comes out of the outer one, of the first part that throws.
  std::string told;
  try {
    (void)pool.run(8, 1, [&](unsigned, std::size_t a, std::size_t) {
      (void)pool.run(8, 1, [&](unsigned, std::size_t b, std::size_t) {
        if (a >= 2 && b >= 3) throw std::runtime_error(std::to_string(a) + "." + std::to_string(b));
      });
    });
  } catch (const std::runtime_error& e) {
    told = e.what();
  }
  CHECK_EQ(told, std::string("2.3"));
}

TEST(kernel, loops_of_several_threads_are_open_at_once) {
  Helpers two(2);
  conforma::KernelPool& pool = two.pool;
  std::atomic<long> sum{0};
  std::vector<std::thread> callers;
  for (int t = 0; t < 4; ++t) {
    callers.emplace_back([&pool, &sum] {
      for (int k = 0; k < 100; ++k) {
        std::atomic<long> local{0};
        CHECK(pool.run(1000, 0, [&local](unsigned, std::size_t begin, std::size_t end) {
          for (std::size_t i = begin; i < end; ++i) local.fetch_add(static_cast<long>(i), std::memory_order_relaxed);
        }));
        sum.fetch_add(local.load(), std::memory_order_relaxed);
      }
    });
  }
  for (std::thread& caller : callers) caller.join();
  CHECK_EQ(sum.load(), 4L * 100 * 499500);
}

TEST(kernel, a_loop_without_a_place_or_a_helper_is_left_to_its_caller) {
  // Loops one inside the other until every place is taken: the next is left to its caller.
  Helpers one(1);
  int open = 0;
  const std::function<void()> deeper = [&] {
    if (one.pool.run(1, 1, [&](unsigned, std::size_t, std::size_t) {
          ++open;
          deeper();
        })) {
      return;
    }
    CHECK_EQ(open, static_cast<int>(conforma::KernelPool::kPlaces));
  };
  deeper();
  CHECK_EQ(open, static_cast<int>(conforma::KernelPool::kPlaces));
  // The places are free again.
  CHECK(one.pool.run(10, 0, [](unsigned, std::size_t, std::size_t) {}));
  // Without helpers every loop is left to its caller, and there is nothing to help with.
  conforma::Signal wake;
  conforma::KernelPool none(0, wake);
  CHECK(!none.run(10, 0, [](unsigned, std::size_t, std::size_t) {}));
  CHECK(!none.help(0));
}
