// Conforma - the loops of a compiled program, shared out among its threads.
//
// `par_collect` of std:list calls a function once for each item of a list. In a compiled
// program with a pool of threads (`system { threads: 4 }`) the calls run on a KernelPool:
// the thread that starts the loop and the program's threads that have nothing else to do
// claim parts of it, a few items at a time, until none is left. Each call writes the place
// of its own item, so the result is the same list, in the same order, whichever thread ran
// which part. Several loops may be open at once: those of several threads, and one started
// from inside a part of another, so that a thread that finds no part left of the outer loop
// takes parts of the inner one.
//
// A KernelPool has no threads of its own. The threads of the actor system (actor.hpp) that
// find no message to handle call `help`, a part at a time, and spin on the system's Signal
// when there is none: a program with N threads has N, not N that work and N that wait.
//
// No lock and no blocking: a loop takes a place by compare-exchange, a part is claimed by
// fetch-add, and the thread that started a loop spins until the others have left it.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <utility>
#include <vector>

#include "conforma/common.hpp"

namespace conforma {

class KernelPool {
 public:
  /// The part of a loop that one thread runs: the items [begin, end), on thread `who` (0 is
  /// the thread that started the loop, 1 .. helpers() those that call `help`).
  using Part = std::function<void(unsigned who, std::size_t begin, std::size_t end)>;

  /// Loops for `helpers` threads that call `help`, each with a number of its own from 1 on;
  /// `wake` is raised when a loop opens.
  KernelPool(unsigned helpers, Signal& wake);
  KernelPool(const KernelPool&) = delete;
  KernelPool& operator=(const KernelPool&) = delete;

  unsigned helpers() const noexcept { return helpers_; }

  /// Runs `part` over the items [0, n), `grain` items a part (0: a size chosen here), on
  /// the calling thread and those that help, and returns once every part has run. It may be
  /// called on several threads at once, and from inside a part of another loop.
  ///
  /// Returns false, having run nothing, when there are no helpers, or when as many loops are
  /// open as there are places (kPlaces): the caller then runs the loop itself.
  ///
  /// A part that throws keeps the parts after it from starting. Once every thread has left
  /// the loop, the exception of the part that comes first is thrown here: the one the loop
  /// would have stopped at had it run on one thread.
  bool run(std::size_t n, std::size_t grain, const Part& part);

  /// Runs one part of an open loop on the calling thread, helper number `who`: false when no
  /// open loop has a part left. The places are looked at in their order, and a loop takes the
  /// first that is free: as a rule an outer loop comes before those inside it, whose parts
  /// are smaller.
  bool help(unsigned who);

  static constexpr std::size_t kPlaces = 64;

 private:
  /// A place for a loop. The loop is written by the thread that holds the place before it
  /// opens the loop.
  struct alignas(64) Loop {
    std::atomic<bool> busy{false};        ///< a loop holds the place
    std::atomic<std::uint64_t> epoch{0};  ///< odd while the loop is open to helpers
    std::atomic<unsigned> inside{0};      ///< the helpers in the open loop
    Signal left;                          ///< raised when the last helper leaves
    const Part* part = nullptr;
    std::size_t n = 0;
    std::size_t grain = 1;
    std::atomic<std::size_t> next{0};  ///< the first item no thread has claimed
    std::atomic<std::size_t> stop{0};  ///< the first item of the earliest part that threw; n while none has
    /// For each thread, the first item of the earliest part it saw throw, and the exception.
    std::vector<std::pair<std::size_t, std::exception_ptr>> thrown;
  };

  static bool take_part(Loop& loop, unsigned who);

  unsigned helpers_;
  Signal& wake_;
  std::array<Loop, kPlaces> loops_;
};

}  // namespace conforma
