// Conforma - the threads a compiled program shares the parts of one loop out among.
//
// `par_collect` of std:list calls a function once for each item of a list. In a compiled
// program with a pool of threads (`system { threads: 4 }`) the calls run on a KernelPool:
// the thread that starts the loop and the pool's own threads claim parts of it, a few
// items at a time, until none is left. Each call writes the place of its own item, so the
// result is the same list, in the same order, whichever thread ran which part.
//
// No lock and no blocking: a loop takes the pool by compare-exchange, a part is claimed by
// fetch-add, a thread with nothing to do spins on a Signal until a loop opens, the thread
// that started a loop spins until the pool's threads have left it, and the pool is closed
// by spinning until its threads have left, not by joining them.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <thread>
#include <utility>
#include <vector>

#include "conforma/common.hpp"

namespace conforma {

class KernelPool {
 public:
  /// The part of a loop that one thread runs: the items [begin, end), on thread `who` (0 is
  /// the thread that started the loop, 1 .. threads() - 1 the pool's own).
  using Part = std::function<void(unsigned who, std::size_t begin, std::size_t end)>;

  /// A pool for `threads` threads in all: the one that starts a loop and threads - 1 of
  /// its own, started here.
  explicit KernelPool(unsigned threads);
  ~KernelPool();
  KernelPool(const KernelPool&) = delete;
  KernelPool& operator=(const KernelPool&) = delete;

  unsigned threads() const noexcept { return threads_; }

  /// Runs `part` over the items [0, n), `grain` items a part (0: a size chosen here), on
  /// the pool's threads and the calling one, and returns once every part has run.
  ///
  /// Returns false, having run nothing, when the pool has no threads of its own or is
  /// running another loop - one started on another thread, or from inside a part: the
  /// caller then runs the loop itself.
  ///
  /// A part that throws keeps the parts after it from starting. Once every thread has left
  /// the loop, the exception of the part that comes first is thrown here: the one the loop
  /// would have stopped at had it run on one thread.
  bool run(std::size_t n, std::size_t grain, const Part& part);

 private:
  void serve(unsigned who);
  void take_parts(unsigned who);

  unsigned threads_;
  std::vector<std::thread> workers_;
  std::atomic<bool> busy_{false};        ///< a loop holds the pool
  std::atomic<std::uint64_t> epoch_{0};  ///< odd while a loop is open to the pool's threads
  std::atomic<unsigned> inside_{0};      ///< the pool's threads in the open loop
  std::atomic<bool> quit_{false};
  Signal wake_;  ///< raised when a loop opens, and when the pool closes
  Signal left_;  ///< raised when the last of the pool's threads leaves a loop
  std::atomic<unsigned> running_{0};  ///< the pool's threads that have not ended their loop

  // The open loop, written by the thread that holds the pool before it opens the loop.
  const Part* part_ = nullptr;
  std::size_t n_ = 0;
  std::size_t grain_ = 1;
  std::atomic<std::size_t> next_{0};  ///< the first item no thread has claimed
  std::atomic<std::size_t> stop_{0};  ///< the first item of the earliest part that threw; n_ while none has
  /// For each thread, the first item of the earliest part it saw throw, and the exception.
  std::vector<std::pair<std::size_t, std::exception_ptr>> thrown_;
};

}  // namespace conforma
