// Conforma - fused math kernels on the CPU, and the backends a program may name instead.
//
// A kernel's description (math.h) is the same for every backend. The CPU runs it in two
// ways that give the same digits:
//  - a compiled program runs its own compiled loop: the code generator writes, next to the
//    description, the item as a C++ expression (`p0[i] + s0 * p1[i]`), which the templates
//    below run over the items, unrolled by the number of lanes so that the C++ compiler
//    keeps the lanes in vector registers;
//  - the interpreter, and any backend that hands a kernel back, runs the description:
//    each operation is one loop over a tile of kTile items (`run_described`).
// A sum over a grid (the rows of one matrix against the rows of another, or against a
// vector) is tiled: kGridTile rows by kGridTile columns of the result at a time, and kTile
// items of each at a time, so that what a tile reads stays in the first-level cache; each
// result keeps its own lanes, so tiling does not change its digits.
//
// No lock: the registry of backends is a list that only grows, by compare-exchange.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

#include "conforma/math.h"

namespace conforma::math {

inline constexpr std::size_t kLanes = 8;
inline constexpr std::size_t kBlock = CONFORMA_MATH_BLOCK;
/// Items a tile holds: each operation of a description is one loop over them.
inline constexpr std::size_t kTile = 256;
/// Rows and columns of a grid's result walked together.
inline constexpr std::size_t kGridTile = 4;
/// Below this many items (summed over the grid) a kernel runs on the thread that asks.
inline constexpr std::size_t kParallelItems = 16 * kBlock;

static_assert(kLanes == CONFORMA_MATH_LANES, "math.h and math.hpp name one number of lanes");
static_assert(kBlock % kTile == 0 && kTile % kLanes == 0, "a tile starts on a lane 0 and ends with a block");

struct Counts;

/// A backend a program names in `math { backend: name }`.
struct Backend {
  std::string name;
  conforma_math_vtable vtable{};
  void* user = nullptr;
  bool described = false;  ///< the built-in `shared`: the description, run on the CPU
  std::string level;       ///< a level of a chain (math.h): what `math_backend()` says
  Counts* counts = nullptr;  ///< the engine's own levels count what they ran and handed back
};

/// How many kernels a backend ran, and how many it handed back to the CPU.
struct Counts {
  std::atomic<std::uint64_t> ran{0};
  std::atomic<std::uint64_t> handed_back{0};
};

/// The backend of that name: null for `cpu` (the compiled loops) with *known true, the
/// built-in `shared`, the level the chain `gpu` or `qpu` resolves to now (math.h), or a
/// registered one; null with *known false for any other name.
const Backend* find_backend(const std::string& name, bool* known);
/// Chooses the backend of every program started from then on, in place of its own (math.h,
/// conforma_math_choose); empty withdraws the choice. False, changing nothing, when the name
/// is not `cpu`, `shared`, `gpu`, `qpu` or a registered backend's.
bool choose_backend(const std::string& name);
/// The name of the backend a host chose for the programs it starts: the last choice of
/// choose_backend, else the environment's CONFORMA_MATH; empty when there is neither.
std::string chosen_backend();
/// False if the name is not a name, is built in (`cpu`, `shared`, `gpu`, `qpu`) or is taken.
bool register_backend(const std::string& name, const conforma_math_vtable& vtable, void* user);
/// What a program's backend is, as `math_backend()` gives it: "cpu" for null, "shared", a
/// registered backend's name, or the level of a chain, e.g. "gpu (Vulkan: <device>)",
/// "gpu simulated on the CPU", "qpu simulated on the gpu simulated on the CPU".
std::string level_of(const Backend* backend);
/// Empty when the kernel is well formed, else what is wrong with it.
std::string check(const conforma_math_kernel& kernel);
/// Runs a well-formed kernel from its description, on this thread.
void run_described(const conforma_math_kernel& kernel, double* out);
/// Offers the kernel to `backend` (null: to none, false). True when it ran it: `shared`
/// always does; a registered backend may hand it back.
bool offer(const Backend* backend, const conforma_math_kernel& kernel, double* out);

/// The running sums of one result: item i goes to lane i mod kLanes.
struct Lanes {
  double l0 = 0.0, l1 = 0.0, l2 = 0.0, l3 = 0.0, l4 = 0.0, l5 = 0.0, l6 = 0.0, l7 = 0.0;

  /// Adds f(i) for i in [begin, end); begin is a multiple of kLanes.
  template <class F>
  void add(std::size_t begin, std::size_t end, F&& f) {
    std::size_t i = begin;
    for (; i + kLanes <= end; i += kLanes) {
      l0 += f(i);
      l1 += f(i + 1);
      l2 += f(i + 2);
      l3 += f(i + 3);
      l4 += f(i + 4);
      l5 += f(i + 5);
      l6 += f(i + 6);
      l7 += f(i + 7);
    }
    // The last items, fewer than kLanes: lane by lane, so that no lane's address is taken and
    // all eight stay in registers in the loop above.
    if (i < end) l0 += f(i++);
    if (i < end) l1 += f(i++);
    if (i < end) l2 += f(i++);
    if (i < end) l3 += f(i++);
    if (i < end) l4 += f(i++);
    if (i < end) l5 += f(i++);
    if (i < end) l6 += f(i++);
  }
  double total() const noexcept { return ((l0 + l1) + (l2 + l3)) + ((l4 + l5) + (l6 + l7)); }
};

/// The sum of f(i) over the block [begin, end), begin a multiple of kBlock.
template <class F>
double block_sum(std::size_t begin, std::size_t end, F&& f) {
  Lanes lanes;
  lanes.add(begin, end, f);
  return lanes.total();
}

/// The sum of a[i] * b[i] over the items [0, n) of one block (n <= kBlock), in its lanes: the
/// block's sum of a SUM kernel whose item is a product, in the order of math.h. An item past n
/// counts as +0.0, which leaves a lane as it is (a lane starts at +0.0 and, rounding to
/// nearest, never becomes -0.0), so the last items are taken as a whole group of kLanes.
inline double dot_block(const double* a, const double* b, std::size_t n) noexcept {
  double l0 = 0.0, l1 = 0.0, l2 = 0.0, l3 = 0.0, l4 = 0.0, l5 = 0.0, l6 = 0.0, l7 = 0.0;
  std::size_t i = 0;
  for (; i + kLanes <= n; i += kLanes) {
    l0 += a[i] * b[i];
    l1 += a[i + 1] * b[i + 1];
    l2 += a[i + 2] * b[i + 2];
    l3 += a[i + 3] * b[i + 3];
    l4 += a[i + 4] * b[i + 4];
    l5 += a[i + 5] * b[i + 5];
    l6 += a[i + 6] * b[i + 6];
    l7 += a[i + 7] * b[i + 7];
  }
  if (i < n) {
    double t[kLanes] = {};
    for (std::size_t k = 0; i + k < n; ++k) t[k] = a[i + k] * b[i + k];
    l0 += t[0];
    l1 += t[1];
    l2 += t[2];
    l3 += t[3];
    l4 += t[4];
    l5 += t[5];
    l6 += t[6];
    l7 += t[7];
  }
  return ((l0 + l1) + (l2 + l3)) + ((l4 + l5) + (l6 + l7));
}

/// Asks for the memory of the `bytes` from p to be brought into the cache (a hint; no effect
/// where the compiler has none).
inline void prefetch(const void* p, std::size_t bytes) noexcept {
#if defined(__GNUC__) || defined(__clang__)
  const char* c = static_cast<const char*>(p);
  for (std::size_t at = 0; at < bytes; at += 64) __builtin_prefetch(c + at);
#else
  (void)p;
  (void)bytes;
#endif
}

/// out[r] = the sum of rows[r][i] * u[i], i < n, for each r < count: the SUM kernel of one column
/// whose item is a product (a matrix by a vector, the dot products of a batch of distances),
/// with grid's digits, one row after another, the rows a few ahead asked into the cache.
inline void dot_rows(const double* u, std::size_t n, const double* const* rows, std::size_t count, double* out) noexcept {
  constexpr std::size_t kAhead = 4;
  const std::size_t ahead_bytes = std::min<std::size_t>(n, 64) * sizeof(double);
  for (std::size_t r = 0; r < count && r < kAhead; ++r) prefetch(rows[r], ahead_bytes);
  for (std::size_t r = 0; r < count; ++r) {
    if (r + kAhead < count) prefetch(rows[r + kAhead], ahead_bytes);
    const double* v = rows[r];
    double total = 0.0;
    for (std::size_t b = 0; b < n; b += kBlock) total += dot_block(v + b, u + b, std::min(kBlock, n - b));
    out[r] = total;
  }
}

/// Calls body(first, last) for ranges of the blocks [0, blocks): `split` runs them on
/// threads (split(count, body) must call body over ranges covering [0, count)).
inline std::size_t blocks_of(std::size_t n) noexcept { return (n + kBlock - 1) / kBlock; }

/// The split of library code: everything on the calling thread (the geometry of a space
/// and an index are each one actor's; a multivector is one call's). It is never called: the
/// templates below run the whole range at once when they are given it.
struct OneThread {};

/// True when `Split` may hand the ranges of a kernel to other threads.
template <class Split>
inline constexpr bool kSplits = !std::is_same_v<std::remove_cvref_t<Split>, OneThread>;

/// body(0, count) on this thread, or body over ranges of [0, count) on the threads of `split`
/// when the kernel has `items` items (summed over its grid) or more.
template <class Split, class Body>
void run_split(std::size_t count, std::size_t items, Split&& split, Body&& body) {
  if constexpr (kSplits<Split>) {
    if (items >= kParallelItems) return split(count, body);
  }
  body(std::size_t{0}, count);
}

/// out[i] = f(i), i < n.
template <class F, class Split>
void map(std::size_t n, double* out, F&& f, Split&& split) {
  const auto run = [&](std::size_t begin, std::size_t end) {
    std::size_t i = begin;
    for (; i + 4 <= end; i += 4) {
      out[i] = f(i);
      out[i + 1] = f(i + 1);
      out[i + 2] = f(i + 2);
      out[i + 3] = f(i + 3);
    }
    for (; i < end; ++i) out[i] = f(i);
  };
  run_split(blocks_of(n), n, split, [&](std::size_t b0, std::size_t b1) { run(b0 * kBlock, std::min(n, b1 * kBlock)); });
}

/// The sum of f(i), i < n, in the order of math.h.
template <class F, class Split>
double sum(std::size_t n, F&& f, Split&& split) {
  // One block (or none) is summed into `one`, with no allocation; 0.0 + its sum is its sum
  // (a block's sum is never -0.0).
  const std::size_t blocks = std::max<std::size_t>(blocks_of(n), 1);
  double one = 0.0;
  std::vector<double> many(blocks > 1 ? blocks : 0, 0.0);
  double* parts = blocks > 1 ? many.data() : &one;
  const auto run = [&](std::size_t b0, std::size_t b1) {
    for (std::size_t b = b0; b < b1; ++b) parts[b] = block_sum(b * kBlock, std::min(n, (b + 1) * kBlock), f);
  };
  run_split(blocks, n, split, run);
  double total = 0.0;
  for (std::size_t b = 0; b < blocks; ++b) total += parts[b];
  return total;
}

/// out[r] = the sum of f(r, 0, i), i < n, for each r < rows, then its square root if `root`:
/// one column (a matrix by a vector: the distances of an index), kGridTile rows at a time,
/// each result's lanes and blocks in the order of grid's tiles, so the same digits.
template <class F, class Root, class Split>
void grid_column(std::size_t rows, std::size_t n, double* out, F&& f, Root&& root, Split&& split) {
  const std::size_t blocks = blocks_of(n);
  const std::size_t row_tiles = (rows + kGridTile - 1) / kGridTile;
  const auto run = [&](std::size_t t0, std::size_t t1) {
    for (std::size_t t = t0; t < t1; ++t) {
      const std::size_t r0 = t * kGridTile;
      const std::size_t r1 = std::min(rows, r0 + kGridTile);
      double total[kGridTile] = {};
      for (std::size_t b = 0; b < blocks; ++b) {
        const std::size_t b_end = std::min(n, (b + 1) * kBlock);
        Lanes lanes[kGridTile];
        for (std::size_t i0 = b * kBlock; i0 < b_end; i0 += kTile) {
          const std::size_t i1 = std::min(b_end, i0 + kTile);
          for (std::size_t r = r0; r < r1; ++r) lanes[r - r0].add(i0, i1, [&](std::size_t i) { return f(r, std::size_t{0}, i); });
        }
        for (std::size_t r = r0; r < r1; ++r) total[r - r0] += lanes[r - r0].total();
      }
      for (std::size_t r = r0; r < r1; ++r) out[r] = root(total[r - r0]);
    }
  };
  run_split(row_tiles, rows * n, split, run);
}

/// out[r * cols + c] = the sum of f(r, c, i), i < n, for each r < rows and c < cols, in the
/// order of math.h; then its square root if `root`. Tiled: kGridTile by kGridTile results
/// at a time, kTile items at a time.
template <class F, class Root, class Split>
void grid(std::size_t rows, std::size_t cols, std::size_t n, double* out, F&& f, Root&& root, Split&& split) {
  if (cols == 1) return grid_column(rows, n, out, f, root, split);
  const std::size_t blocks = blocks_of(n);
  const std::size_t row_tiles = (rows + kGridTile - 1) / kGridTile;
  const std::size_t col_tiles = (cols + kGridTile - 1) / kGridTile;
  const auto tile = [&](std::size_t t) {
    const std::size_t r0 = (t / col_tiles) * kGridTile;
    const std::size_t c0 = (t % col_tiles) * kGridTile;
    const std::size_t r1 = std::min(rows, r0 + kGridTile);
    const std::size_t c1 = std::min(cols, c0 + kGridTile);
    double total[kGridTile][kGridTile] = {};
    for (std::size_t b = 0; b < blocks; ++b) {
      const std::size_t b_end = std::min(n, (b + 1) * kBlock);
      Lanes lanes[kGridTile][kGridTile];
      for (std::size_t i0 = b * kBlock; i0 < b_end; i0 += kTile) {
        const std::size_t i1 = std::min(b_end, i0 + kTile);
        for (std::size_t r = r0; r < r1; ++r) {
          for (std::size_t c = c0; c < c1; ++c) {
            lanes[r - r0][c - c0].add(i0, i1, [&](std::size_t i) { return f(r, c, i); });
          }
        }
      }
      for (std::size_t r = r0; r < r1; ++r) {
        for (std::size_t c = c0; c < c1; ++c) total[r - r0][c - c0] += lanes[r - r0][c - c0].total();
      }
    }
    for (std::size_t r = r0; r < r1; ++r) {
      for (std::size_t c = c0; c < c1; ++c) out[r * cols + c] = root(total[r - r0][c - c0]);
    }
  };
  const std::size_t tiles = row_tiles * col_tiles;
  const auto run = [&](std::size_t t0, std::size_t t1) {
    for (std::size_t t = t0; t < t1; ++t) tile(t);
  };
  run_split(tiles, rows * cols * n, split, run);
}

// --- the accurate sums (math.h: CONFORMA_MATH_SUM_ACCURATE) -----------------------------------
/// An item of an accurate sum: the product x * y, taken exactly (a value v is {v, 1.0}).
struct Two {
  double x;
  double y;
};

/// A value s + c held in two doubles: c the rounding errors that s left out.
struct Pair {
  double s = 0.0;
  double c = 0.0;
};

/// s = a + b, and t = the rounding error of that addition (Knuth's TwoSum), exactly.
inline void two_sum(double a, double b, double& s, double& t) noexcept {
  s = a + b;
  const double z = s - a;
  t = (a - (s - z)) + (b - z);
}

/// The product x * y added to p (Dot2's step): h = x * y, e = fma(x, y, -h), exactly.
inline void add_product(Pair& p, double x, double y) noexcept {
  const double h = x * y;
  const double e = std::fma(x, y, -h);
  double s = 0.0;
  double t = 0.0;
  two_sum(p.s, h, s, t);
  p.s = s;
  p.c = p.c + (t + e);
}

/// Two pairs joined: (a.s + b.s, (a.c + b.c) + t), t the rounding error of a.s + b.s.
inline Pair join(const Pair& a, const Pair& b) noexcept {
  Pair out;
  double t = 0.0;
  two_sum(a.s, b.s, out.s, t);
  out.c = (a.c + b.c) + t;
  return out;
}

/// The running pairs of one result of an accurate sum: item i goes to lane i mod kLanes.
struct AccurateLanes {
  Pair lane[kLanes];

  /// Adds f(i) (a Two) for i in [begin, end); begin is a multiple of kLanes.
  template <class F>
  void add(std::size_t begin, std::size_t end, F&& f) {
    std::size_t i = begin;
    for (; i + kLanes <= end; i += kLanes) {
      for (std::size_t l = 0; l < kLanes; ++l) {
        const Two v = f(i + l);
        add_product(lane[l], v.x, v.y);
      }
    }
    for (std::size_t l = 0; i < end; ++i, ++l) {
      const Two v = f(i);
      add_product(lane[l], v.x, v.y);
    }
  }
  Pair total() const noexcept {
    return join(join(join(lane[0], lane[1]), join(lane[2], lane[3])), join(join(lane[4], lane[5]), join(lane[6], lane[7])));
  }
};

/// True for the shapes whose sum is accurate.
inline bool accurate(std::uint32_t shape) noexcept {
  return shape == CONFORMA_MATH_SUM_ACCURATE || shape == CONFORMA_MATH_SUM_ACCURATE_SQRT;
}
/// True for the shapes that end with a square root.
inline bool rooted(std::uint32_t shape) noexcept {
  return shape == CONFORMA_MATH_SUM_SQRT || shape == CONFORMA_MATH_SUM_ACCURATE_SQRT;
}
/// The value of a pair, rounded once: s + c, or s itself when s is not finite (a sum that
/// overflows is the infinity of a plain sum, not the NaN its rounding errors give).
inline double value_of(const Pair& p) noexcept { return std::isfinite(p.s) ? p.s + p.c : p.s; }

/// The accurate sum of f(i) (a Two), i < n, in the order of math.h, as a pair.
template <class F, class Split>
Pair accurate_sum(std::size_t n, F&& f, Split&& split) {
  const std::size_t blocks = blocks_of(n);
  const auto block = [&](std::size_t b) {
    AccurateLanes lanes;
    lanes.add(b * kBlock, std::min(n, (b + 1) * kBlock), f);
    return lanes.total();
  };
  // One block (or none) is summed into `one`, with no allocation.
  const std::size_t count = std::max<std::size_t>(blocks, 1);
  Pair one;
  std::vector<Pair> many(count > 1 ? count : 0);
  Pair* parts = count > 1 ? many.data() : &one;
  const auto run = [&](std::size_t b0, std::size_t b1) {
    for (std::size_t b = b0; b < b1; ++b) parts[b] = block(b);
  };
  run_split(count, n, split, run);
  Pair total;
  for (std::size_t b = 0; b < count; ++b) total = join(total, parts[b]);
  return total;
}

/// out[r] = root(the accurate sum of f(r, 0, i) (a Two), i < n), for each r < rows: one column
/// (the rows of a product of multivectors), with accurate_grid's digits.
template <class F, class Root, class Split>
void accurate_column(std::size_t rows, std::size_t n, double* out, F&& f, Root&& root, Split&& split) {
  const std::size_t blocks = blocks_of(n);
  const std::size_t row_tiles = (rows + kGridTile - 1) / kGridTile;
  const auto run = [&](std::size_t t0, std::size_t t1) {
    for (std::size_t t = t0; t < t1; ++t) {
      const std::size_t r0 = t * kGridTile;
      const std::size_t r1 = std::min(rows, r0 + kGridTile);
      Pair total[kGridTile] = {};
      for (std::size_t b = 0; b < blocks; ++b) {
        const std::size_t b_end = std::min(n, (b + 1) * kBlock);
        AccurateLanes lanes[kGridTile] = {};
        for (std::size_t i0 = b * kBlock; i0 < b_end; i0 += kTile) {
          const std::size_t i1 = std::min(b_end, i0 + kTile);
          for (std::size_t r = r0; r < r1; ++r) lanes[r - r0].add(i0, i1, [&](std::size_t i) { return f(r, std::size_t{0}, i); });
        }
        for (std::size_t r = r0; r < r1; ++r) total[r - r0] = join(total[r - r0], lanes[r - r0].total());
      }
      for (std::size_t r = r0; r < r1; ++r) out[r] = root(value_of(total[r - r0]));
    }
  };
  run_split(row_tiles, rows * n, split, run);
}

/// out[r * cols + c] = the accurate sum of f(r, c, i) (a Two), i < n, then root(value); tiled
/// as grid is.
template <class F, class Root, class Split>
void accurate_grid(std::size_t rows, std::size_t cols, std::size_t n, double* out, F&& f, Root&& root, Split&& split) {
  if (cols == 1) return accurate_column(rows, n, out, f, root, split);
  const std::size_t blocks = blocks_of(n);
  const std::size_t row_tiles = (rows + kGridTile - 1) / kGridTile;
  const std::size_t col_tiles = (cols + kGridTile - 1) / kGridTile;
  const auto tile = [&](std::size_t t) {
    const std::size_t r0 = (t / col_tiles) * kGridTile;
    const std::size_t c0 = (t % col_tiles) * kGridTile;
    const std::size_t r1 = std::min(rows, r0 + kGridTile);
    const std::size_t c1 = std::min(cols, c0 + kGridTile);
    Pair total[kGridTile][kGridTile] = {};
    for (std::size_t b = 0; b < blocks; ++b) {
      const std::size_t b_end = std::min(n, (b + 1) * kBlock);
      AccurateLanes lanes[kGridTile][kGridTile] = {};
      for (std::size_t i0 = b * kBlock; i0 < b_end; i0 += kTile) {
        const std::size_t i1 = std::min(b_end, i0 + kTile);
        for (std::size_t r = r0; r < r1; ++r) {
          for (std::size_t c = c0; c < c1; ++c) {
            lanes[r - r0][c - c0].add(i0, i1, [&](std::size_t i) { return f(r, c, i); });
          }
        }
      }
      for (std::size_t r = r0; r < r1; ++r) {
        for (std::size_t c = c0; c < c1; ++c) total[r - r0][c - c0] = join(total[r - r0][c - c0], lanes[r - r0][c - c0].total());
      }
    }
    for (std::size_t r = r0; r < r1; ++r) {
      for (std::size_t c = c0; c < c1; ++c) out[r * cols + c] = root(value_of(total[r - r0][c - c0]));
    }
  };
  const std::size_t tiles = row_tiles * col_tiles;
  const auto run = [&](std::size_t t0, std::size_t t1) {
    for (std::size_t t = t0; t < t1; ++t) tile(t);
  };
  run_split(tiles, rows * cols * n, split, run);
}

// --- operations on one value (math part three) -------------------------------------------
/// clip(a, -1, 1): -1 below -1, 1 above 1; a NaN stays NaN.
inline double unit_clip(double a) noexcept { return a < -1.0 ? -1.0 : (a > 1.0 ? 1.0 : a); }
/// CONFORMA_MATH_ACOS: acos of the value clipped to [-1, 1].
inline double acos_clip(double a) noexcept { return std::acos(unit_clip(a)); }
/// CONFORMA_MATH_ASIN: asin of the value clipped to [-1, 1].
inline double asin_clip(double a) noexcept { return std::asin(unit_clip(a)); }
/// True for an operation that pops one value and pushes one: NEG, and ABS to ASIN.
inline bool one_value(std::uint8_t op) noexcept {
  return op == CONFORMA_MATH_NEG || (op >= CONFORMA_MATH_ABS && op <= CONFORMA_MATH_ASIN);
}
/// The operation `op` (one_value(op)) on a: what every CPU path of this file computes.
inline double apply(std::uint8_t op, double a) noexcept {
  switch (op) {
    case CONFORMA_MATH_NEG: return -a;
    case CONFORMA_MATH_ABS: return std::fabs(a);
    case CONFORMA_MATH_SQRT: return std::sqrt(a);
    case CONFORMA_MATH_EXP: return std::exp(a);
    case CONFORMA_MATH_ACOS: return acos_clip(a);
    default: return asin_clip(a);
  }
}

// --- one kernel, from library code ---------------------------------------------------------
// The description is offered to `backend` first; else the CPU runs the same item, written as
// a lambda f, in the compiled loops above, on the calling thread (the geometry of a space
// and an index are each one actor's; a multivector is one call's).

/// A MAP kernel: out[i] = f(i), i < k.n.
template <class F>
void offer_map(const Backend* backend, const conforma_math_kernel& k, double* out, F&& f) {
  if (!offer(backend, k, out)) map(k.n, out, f, OneThread{});
}

/// A SUM kernel of one result: the sum of f(i), i < k.n.
template <class F>
double offer_sum(const Backend* backend, const conforma_math_kernel& k, F&& f) {
  double out = 0.0;
  if (offer(backend, k, &out)) return out;
  return sum(k.n, f, OneThread{});
}

/// A SUM or SUM_SQRT kernel of one column (k.cols == 1): out[r] from f(r, 0, i).
template <class F>
void offer_column(const Backend* backend, const conforma_math_kernel& k, double* out, F&& f) {
  if (offer(backend, k, out)) return;
  const bool root = k.shape == CONFORMA_MATH_SUM_SQRT;
  grid_column(k.rows, k.n, out, f, [root](double t) { return root ? std::sqrt(t) : t; }, OneThread{});
}

/// A SUM_ACCURATE or SUM_ACCURATE_SQRT kernel of one column (k.cols == 1): f(r, 0, i) gives a Two.
template <class F>
void offer_accurate_column(const Backend* backend, const conforma_math_kernel& k, double* out, F&& f) {
  if (offer(backend, k, out)) return;
  const bool root = rooted(k.shape);
  accurate_column(k.rows, k.n, out, f, [root](double t) { return root ? std::sqrt(t) : t; }, OneThread{});
}

/// A SUM_ACCURATE or SUM_ACCURATE_SQRT kernel over its grid: f(r, c, i) gives a Two.
template <class F>
void offer_accurate_grid(const Backend* backend, const conforma_math_kernel& k, double* out, F&& f) {
  if (offer(backend, k, out)) return;
  const bool root = rooted(k.shape);
  accurate_grid(k.rows, k.cols, k.n, out, f, [root](double t) { return root ? std::sqrt(t) : t; }, OneThread{});
}

/// A SUM_ACCURATE (or _SQRT) kernel of one result: f(i) gives a Two.
template <class F>
double offer_accurate_sum(const Backend* backend, const conforma_math_kernel& k, F&& f) {
  double out = 0.0;
  if (offer(backend, k, &out)) return out;
  const double total = value_of(accurate_sum(k.n, f, OneThread{}));
  return rooted(k.shape) ? std::sqrt(total) : total;
}

}  // namespace conforma::math
