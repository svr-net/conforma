// Conforma - the threads a compiled program shares the parts of one loop out among. See
// conforma/kernel.hpp.
//
// A loop goes through these steps, each made visible by the one after it:
//
//   1. the thread that starts it takes the pool (busy_, compare-exchange), writes the loop
//      (part_, n_, grain_, next_, stop_, thrown_) and opens it: epoch_ becomes odd;
//   2. a thread of the pool that sees an odd epoch it has not taken part in counts itself
//      in (inside_), and looks at the epoch again: only if it is still the same does it
//      claim parts, else it counts itself out without touching the loop;
//   3. the starting thread claims parts too, and when none is left it closes the loop
//      (epoch_ even again) and spins until inside_ is 0.
//
// Steps 2 and 3 are sequentially consistent: a thread of the pool counts itself in and
// then reads the epoch; the starting thread closes the epoch and then reads the count. One
// of the two sees the other, so the starting thread never leaves while a thread of the
// pool works on its loop, and a thread that comes too late never reads a loop that is gone.
#include "conforma/kernel.hpp"

#include <algorithm>

namespace conforma {

KernelPool::KernelPool(unsigned threads) : threads_(threads == 0 ? 1 : threads), thrown_(threads_) {
  workers_.reserve(threads_ - 1);
  running_.store(threads_ - 1, std::memory_order_release);
  for (unsigned who = 1; who < threads_; ++who) {
    workers_.emplace_back([this, who] {
      serve(who);
      running_.fetch_sub(1, std::memory_order_acq_rel);  // the last thing it touches
    });
  }
}

KernelPool::~KernelPool() {
  quit_.store(true, std::memory_order_release);
  wake_.raise();
  // No join: spin until every thread has left its loop, then let them end on their own.
  Backoff backoff;
  while (running_.load(std::memory_order_acquire) != 0) backoff.pause();
  for (std::thread& worker : workers_) worker.detach();
}

void KernelPool::take_parts(unsigned who) {
  for (;;) {
    const std::size_t begin = next_.fetch_add(grain_, std::memory_order_relaxed);
    // Past the end, or after a part that threw: the loop would have stopped before this one.
    if (begin >= stop_.load(std::memory_order_relaxed)) return;
    const std::size_t end = std::min(n_, begin + grain_);
    try {
      (*part_)(who, begin, end);
    } catch (...) {
      std::pair<std::size_t, std::exception_ptr>& slot = thrown_[who];
      if (!slot.second || begin < slot.first) slot = {begin, std::current_exception()};
      std::size_t stop = stop_.load(std::memory_order_relaxed);
      while (begin < stop && !stop_.compare_exchange_weak(stop, begin, std::memory_order_relaxed)) {
      }
    }
  }
}

void KernelPool::serve(unsigned who) {
  std::uint64_t joined = 0;  // the last loop this thread took part in
  for (;;) {
    const std::uint32_t seen = wake_.seen();
    if (quit_.load(std::memory_order_acquire)) return;
    const std::uint64_t epoch = epoch_.load(std::memory_order_seq_cst);
    if ((epoch & 1) != 0 && epoch != joined) {
      inside_.fetch_add(1, std::memory_order_seq_cst);
      if (epoch_.load(std::memory_order_seq_cst) == epoch) {
        joined = epoch;
        take_parts(who);
      }
      if (inside_.fetch_sub(1, std::memory_order_seq_cst) == 1) left_.raise();
      continue;
    }
    wake_.wait(seen);
  }
}

bool KernelPool::run(std::size_t n, std::size_t grain, const Part& part) {
  if (workers_.empty()) return false;
  bool idle = false;
  if (!busy_.compare_exchange_strong(idle, true, std::memory_order_acquire, std::memory_order_relaxed)) return false;
  part_ = &part;
  n_ = n;
  // Some parts for each thread, so that a thread whose items take longer is caught up with.
  grain_ = grain != 0 ? grain : std::max<std::size_t>(1, n / (std::size_t{threads_} * 8));
  next_.store(0, std::memory_order_relaxed);
  stop_.store(n, std::memory_order_relaxed);
  for (std::pair<std::size_t, std::exception_ptr>& slot : thrown_) slot = {0, nullptr};

  epoch_.fetch_add(1, std::memory_order_seq_cst);  // open
  wake_.raise();
  take_parts(0);
  epoch_.fetch_add(1, std::memory_order_seq_cst);  // closed: no thread joins it any more
  for (int spins = 0; spins < 256 && inside_.load(std::memory_order_seq_cst) != 0; ++spins) spin_pause();
  for (;;) {
    const std::uint32_t seen = left_.seen();
    if (inside_.load(std::memory_order_seq_cst) == 0) break;
    left_.wait(seen);
  }

  std::exception_ptr first;
  std::size_t at = n;
  for (const std::pair<std::size_t, std::exception_ptr>& slot : thrown_) {
    if (slot.second && slot.first < at) {
      at = slot.first;
      first = slot.second;
    }
  }
  for (std::pair<std::size_t, std::exception_ptr>& slot : thrown_) slot = {0, nullptr};
  part_ = nullptr;
  busy_.store(false, std::memory_order_release);
  if (first) std::rethrow_exception(first);
  return true;
}

}  // namespace conforma
