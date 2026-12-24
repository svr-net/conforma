// Conforma - the loops of a compiled program, shared out among its threads. See
// conforma/kernel.hpp.
//
// A loop goes through these steps, each made visible by the one after it:
//
//   1. the thread that starts it takes a place (busy, compare-exchange), writes the loop
//      (part, n, grain, next, stop, thrown) and opens it: epoch becomes odd;
//   2. a helper that sees an odd epoch and a part left counts itself in (inside), and looks
//      at the epoch again: only if it is still the same does it claim a part, else it counts
//      itself out without touching the loop;
//   3. the starting thread claims parts too, and when none is left it closes the loop
//      (epoch even again) and spins until inside is 0.
//
// Steps 2 and 3 are sequentially consistent: a helper counts itself in and then reads the
// epoch; the starting thread closes the epoch and then reads the count. One of the two sees
// the other, so the starting thread never leaves while a helper works on its loop, and a
// helper that comes too late never reads a loop that is gone.
//
// A part never waits for an actor, only for the loops it starts itself, and a helper takes a
// part only when it has nothing on its stack: the waits form a tree, so none is for ever.
#include "conforma/kernel.hpp"

#include <algorithm>

namespace conforma {

KernelPool::KernelPool(unsigned helpers, Signal& wake) : helpers_(helpers), wake_(wake) {
  for (Loop& loop : loops_) loop.thrown.resize(std::size_t{helpers} + 1);
}

bool KernelPool::take_part(Loop& loop, unsigned who) {
  const std::size_t begin = loop.next.fetch_add(loop.grain, std::memory_order_relaxed);
  // Past the end, or after a part that threw: the loop would have stopped before this one.
  if (begin >= loop.stop.load(std::memory_order_relaxed)) return false;
  const std::size_t end = std::min(loop.n, begin + loop.grain);
  try {
    (*loop.part)(who, begin, end);
  } catch (...) {
    std::pair<std::size_t, std::exception_ptr>& slot = loop.thrown[who];
    if (!slot.second || begin < slot.first) slot = {begin, std::current_exception()};
    std::size_t stop = loop.stop.load(std::memory_order_relaxed);
    while (begin < stop && !loop.stop.compare_exchange_weak(stop, begin, std::memory_order_relaxed)) {
    }
  }
  return true;
}

bool KernelPool::help(unsigned who) {
  for (Loop& loop : loops_) {
    const std::uint64_t epoch = loop.epoch.load(std::memory_order_seq_cst);
    if ((epoch & 1) == 0 || loop.next.load(std::memory_order_relaxed) >= loop.stop.load(std::memory_order_relaxed)) continue;
    loop.inside.fetch_add(1, std::memory_order_seq_cst);
    const bool ran = loop.epoch.load(std::memory_order_seq_cst) == epoch && take_part(loop, who);
    if (loop.inside.fetch_sub(1, std::memory_order_seq_cst) == 1) loop.left.raise();
    if (ran) return true;
  }
  return false;
}

bool KernelPool::run(std::size_t n, std::size_t grain, const Part& part) {
  if (helpers_ == 0) return false;
  Loop* place = nullptr;
  for (Loop& loop : loops_) {
    bool free = false;
    if (!loop.busy.load(std::memory_order_relaxed) &&
        loop.busy.compare_exchange_strong(free, true, std::memory_order_acquire, std::memory_order_relaxed)) {
      place = &loop;
      break;
    }
  }
  if (place == nullptr) return false;
  Loop& loop = *place;
  loop.part = &part;
  loop.n = n;
  // Some parts for each thread, so that a thread whose items take longer is caught up with.
  loop.grain = grain != 0 ? grain : std::max<std::size_t>(1, n / ((std::size_t{helpers_} + 1) * 8));
  loop.next.store(0, std::memory_order_relaxed);
  loop.stop.store(n, std::memory_order_relaxed);

  loop.epoch.fetch_add(1, std::memory_order_seq_cst);  // open
  wake_.raise();
  while (take_part(loop, 0)) {
  }
  loop.epoch.fetch_add(1, std::memory_order_seq_cst);  // closed: no helper joins it any more
  for (int spins = 0; spins < 256 && loop.inside.load(std::memory_order_seq_cst) != 0; ++spins) spin_pause();
  for (;;) {
    const std::uint32_t seen = loop.left.seen();
    if (loop.inside.load(std::memory_order_seq_cst) == 0) break;
    loop.left.wait(seen);
  }

  std::exception_ptr first;
  std::size_t at = n;
  for (std::pair<std::size_t, std::exception_ptr>& slot : loop.thrown) {
    if (slot.second && slot.first < at) {
      at = slot.first;
      first = slot.second;
    }
    slot = {0, nullptr};
  }
  loop.part = nullptr;
  loop.busy.store(false, std::memory_order_release);
  if (first) std::rethrow_exception(first);
  return true;
}

}  // namespace conforma
