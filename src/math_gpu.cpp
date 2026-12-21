// Conforma - the GPU simulated on the CPU: the last level of the chain `gpu` (conforma/math.h).
//
// What the compute shader of the Vulkan level (src/math_gpu.comp) does, done on the CPU,
// invocation by invocation, in the same order: an invocation of a map works out one item; an
// invocation of a sum adds one lane of one block of one result, in order from +0.0; then
// join_lanes joins the eight lanes of each block, and the blocks, in the order of math.h, as
// the Vulkan level does. Each operation on an item is one double operation, rounded on its own
// (the engine is built with -ffp-contract=off). So it gives the GPU level's digits, which are
// the CPU's. The operations on one value are math.hpp's apply, what the CPU computes; the
// Vulkan level runs NEG and ABS and hands back a kernel with SQRT, EXP, ACOS or ASIN (a GPU's
// doubles have no such functions rounded as the CPU's are), which this level then runs. An
// accurate sum (math.h) runs here as on the CPU: each lane a pair, each product taken exactly
// by std::fma; the Vulkan level hands it back.
//
// The invocations are shared out among threads of the CPU when there is enough work: helper
// threads are started for the call and detached; each takes the next run of invocations by
// fetch_add, and the calling thread works too, then spins until every helper has counted
// itself out. No lock, no join.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <thread>
#include <vector>

#include "conforma/common.hpp"
#include "math_levels.hpp"

namespace conforma::math {

namespace {

constexpr std::size_t kMaxStack = 64;
/// Invocations a thread takes at a time.
constexpr std::size_t kRun = 64;
/// Below this many items worked out (over every result), one thread does it all.
constexpr std::size_t kThreadedItems = 1u << 16;

/// Item i at (r, c): the first `size` operations of the description run on a stack, one
/// operation at a time, as the shader runs them; the stack is left in `stack`.
double item(const conforma_math_kernel& k, std::size_t r, std::size_t c, std::size_t i, std::size_t size, double* stack) {
  std::size_t sp = 0;
  for (std::size_t p = 0; p < size; ++p) {
    const std::uint8_t op = k.code[p];
    if (op == CONFORMA_MATH_INPUT) {
      const conforma_math_input& in = k.inputs[k.code[++p]];
      const double* base = in.axis == CONFORMA_MATH_VECTOR ? in.data : in.axis == CONFORMA_MATH_BY_ROW ? in.rows[r] : in.rows[c];
      stack[sp++] = base[i];
    } else if (op == CONFORMA_MATH_SCALAR) {
      stack[sp++] = k.scalars[k.code[++p]];
    } else if (one_value(op)) {
      stack[sp - 1] = apply(op, stack[sp - 1]);  // NEG, ABS, SQRT, EXP, ACOS, ASIN: the CPU's
    } else {
      --sp;
      const double a = stack[sp - 1];
      const double b = stack[sp];
      stack[sp - 1] = op == CONFORMA_MATH_ADD ? a + b : op == CONFORMA_MATH_SUB ? a - b : op == CONFORMA_MATH_MUL ? a * b : a / b;
    }
  }
  return stack[0];
}

double item(const conforma_math_kernel& k, std::size_t r, std::size_t c, std::size_t i) {
  double stack[kMaxStack];
  return item(k, r, c, i, k.code_size, stack);
}

/// Item i of an accurate sum (math.h): the product x * y of the two values under a final MUL,
/// or the value times 1.0.
Two accurate_item(const conforma_math_kernel& k, std::size_t r, std::size_t c, std::size_t i) {
  double stack[kMaxStack];
  if (k.code[k.code_size - 1] == CONFORMA_MATH_MUL) {
    (void)item(k, r, c, i, k.code_size - 1, stack);
    return Two{stack[0], stack[1]};
  }
  return Two{item(k, r, c, i, k.code_size, stack), 1.0};
}

/// The invocations [0, count) shared out among threads; body(w) runs each once.
template <class Body>
void invocations(std::size_t count, bool threaded, const Body& body) {
  std::atomic<std::size_t> next{0};
  const auto work = [&] {
    for (;;) {
      const std::size_t first = next.fetch_add(kRun, std::memory_order_relaxed);
      if (first >= count) return;
      const std::size_t last = std::min(count, first + kRun);
      for (std::size_t w = first; w < last; ++w) body(w);
    }
  };
  std::size_t helpers = 0;
  if (threaded) {
    const unsigned cores = std::thread::hardware_concurrency();
    helpers = std::min<std::size_t>(cores > 1 ? cores - 1 : 0, (count + kRun - 1) / kRun);
    helpers = std::min<std::size_t>(helpers, 7);
  }
  std::atomic<std::size_t> out{0};  // helpers that have stopped
  std::size_t started = 0;
  for (; started < helpers; ++started) {
    try {
      std::thread([&work, &out] {
        work();
        out.fetch_add(1, std::memory_order_release);
      }).detach();
    } catch (const std::exception&) {  // GCOVR_EXCL_LINE: reached only when the system refuses a thread
      break;  // GCOVR_EXCL_LINE: no more threads: the ones there are, and this one, do the rest
    }
  }
  work();
  Backoff backoff;
  while (out.load(std::memory_order_acquire) != started) backoff.pause();
}

}  // namespace

std::size_t gpu_work(const conforma_math_kernel& k) {
  if (k.shape == CONFORMA_MATH_MAP) return k.n;
  return k.rows * k.cols * std::max<std::size_t>(blocks_of(k.n), 1) * kLanes;
}

void gpu_invocation(const conforma_math_kernel& k, std::size_t w, double* result) {
  if (k.shape == CONFORMA_MATH_MAP) {
    result[w] = item(k, 0, 0, w);
    return;
  }
  const std::size_t blocks = std::max<std::size_t>(blocks_of(k.n), 1);
  const std::size_t lane = w % kLanes;
  const std::size_t rest = w / kLanes;
  const std::size_t b = rest % blocks;
  const std::size_t rc = rest / blocks;
  const std::size_t r = rc / k.cols;
  const std::size_t c = rc % k.cols;
  const std::size_t end = std::min(k.n, (b + 1) * kBlock);
  double sum = 0.0;
  for (std::size_t i = b * kBlock + lane; i < end; i += kLanes) sum += item(k, r, c, i);
  result[w] = sum;
}

void join_lanes(const double* lanes, std::size_t results, std::size_t blocks, bool root, double* out) {
  for (std::size_t rc = 0; rc < results; ++rc) {
    double total = 0.0;
    for (std::size_t b = 0; b < blocks; ++b) {
      const double* l = lanes + (rc * blocks + b) * kLanes;
      total += ((l[0] + l[1]) + (l[2] + l[3])) + ((l[4] + l[5]) + (l[6] + l[7]));
    }
    out[rc] = root ? std::sqrt(total) : total;
  }
}

namespace {

/// One invocation of an accurate sum: the pair (s, c) of one lane of one block of one
/// result, into pairs[2w] and pairs[2w + 1].
void accurate_invocation(const conforma_math_kernel& k, std::size_t w, double* pairs) {
  const std::size_t blocks = std::max<std::size_t>(blocks_of(k.n), 1);
  const std::size_t lane = w % kLanes;
  const std::size_t rest = w / kLanes;
  const std::size_t b = rest % blocks;
  const std::size_t rc = rest / blocks;
  const std::size_t r = rc / k.cols;
  const std::size_t c = rc % k.cols;
  const std::size_t end = std::min(k.n, (b + 1) * kBlock);
  Pair p;
  for (std::size_t i = b * kBlock + lane; i < end; i += kLanes) {
    const Two v = accurate_item(k, r, c, i);
    add_product(p, v.x, v.y);
  }
  pairs[2 * w] = p.s;
  pairs[2 * w + 1] = p.c;
}

/// The lanes' pairs of an accurate sum joined in the order of math.h, then rounded once.
void join_accurate_lanes(const double* pairs, std::size_t results, std::size_t blocks, bool root, double* out) {
  for (std::size_t rc = 0; rc < results; ++rc) {
    Pair total;
    for (std::size_t b = 0; b < blocks; ++b) {
      const double* l = pairs + (rc * blocks + b) * kLanes * 2;
      const auto at = [l](std::size_t j) { return Pair{l[2 * j], l[2 * j + 1]}; };
      total = join(total, join(join(join(at(0), at(1)), join(at(2), at(3))), join(join(at(4), at(5)), join(at(6), at(7)))));
    }
    const double t = value_of(total);
    out[rc] = root ? std::sqrt(t) : t;
  }
}

}  // namespace

bool gpu_layout(const conforma_math_kernel& k, GpuLayout& layout) {
  if (accurate(k.shape)) return false;
  layout.map = k.shape == CONFORMA_MATH_MAP;
  layout.results = layout.map ? k.n : std::uint64_t{k.rows} * k.cols;
  if (layout.results == 0) return true;
  layout.blocks = std::max<std::uint64_t>(blocks_of(k.n), 1);
  layout.work = gpu_work(k);
  // Indices are 32-bit in the shaders.
  if (k.n >= (std::uint64_t{1} << 31) || layout.work >= (std::uint64_t{1} << 32)) return false;
  for (std::size_t p = 0; p < k.code_size; ++p) {
    const std::uint8_t op = k.code[p];
    if (op == CONFORMA_MATH_INPUT || op == CONFORMA_MATH_SCALAR) {
      ++p;
    } else if (op >= CONFORMA_MATH_SQRT && op <= CONFORMA_MATH_ASIN) {
      return false;
    }
  }
  layout.code.assign(k.code, k.code + k.code_size);
  // The items of every input one after the other; meta says where each starts.
  layout.meta.assign(2 * k.n_inputs, 0);
  std::vector<std::uint32_t> tables;
  std::uint64_t at = 0;
  for (std::size_t j = 0; j < k.n_inputs; ++j) {
    const conforma_math_input& in = k.inputs[j];
    layout.meta[2 * j] = in.axis;
    if (in.axis == CONFORMA_MATH_VECTOR) {
      layout.meta[2 * j + 1] = static_cast<std::uint32_t>(at);
      at += k.n;
    } else {
      const std::size_t rows = in.axis == CONFORMA_MATH_BY_ROW ? k.rows : k.cols;
      layout.meta[2 * j + 1] = static_cast<std::uint32_t>(2 * k.n_inputs + tables.size());
      for (std::size_t r = 0; r < rows; ++r) {
        tables.push_back(static_cast<std::uint32_t>(at));
        at += k.n;
      }
    }
  }
  layout.meta.insert(layout.meta.end(), tables.begin(), tables.end());
  layout.items = at;
  return at < (std::uint64_t{1} << 32);
}

void gpu_fill(const conforma_math_kernel& k, const GpuLayout& layout, double* data) {
  if (k.n == 0) return;
  for (std::size_t j = 0; j < k.n_inputs; ++j) {
    const conforma_math_input& in = k.inputs[j];
    if (in.axis == CONFORMA_MATH_VECTOR) {
      std::memcpy(data + layout.meta[2 * j + 1], in.data, k.n * sizeof(double));
    } else {
      const std::size_t rows = in.axis == CONFORMA_MATH_BY_ROW ? k.rows : k.cols;
      for (std::size_t r = 0; r < rows; ++r) std::memcpy(data + layout.meta[layout.meta[2 * j + 1] + r], in.rows[r], k.n * sizeof(double));
    }
  }
}

void gpu_finish(const conforma_math_kernel& k, const GpuLayout& layout, const double* got, double* out) {
  if (layout.map) {
    std::memcpy(out, got, k.n * sizeof(double));
  } else {
    join_lanes(got, static_cast<std::size_t>(layout.results), static_cast<std::size_t>(layout.blocks), k.shape == CONFORMA_MATH_SUM_SQRT, out);
  }
}

bool simulated_gpu_run(const conforma_math_kernel& k, double* out) {
  const std::size_t work = gpu_work(k);
  const std::size_t results = k.shape == CONFORMA_MATH_MAP ? k.n : k.rows * k.cols;
  if (results == 0) return true;
  const bool threaded = std::max<std::size_t>(k.n, 1) * (k.shape == CONFORMA_MATH_MAP ? 1 : results) >= kThreadedItems;
  if (k.shape == CONFORMA_MATH_MAP) {
    invocations(work, threaded, [&](std::size_t w) { gpu_invocation(k, w, out); });
    return true;
  }
  if (accurate(k.shape)) {
    std::vector<double> pairs(2 * work, 0.0);
    invocations(work, threaded, [&](std::size_t w) { accurate_invocation(k, w, pairs.data()); });
    join_accurate_lanes(pairs.data(), results, std::max<std::size_t>(blocks_of(k.n), 1), rooted(k.shape), out);
    return true;
  }
  std::vector<double> lanes(work, 0.0);
  invocations(work, threaded, [&](std::size_t w) { gpu_invocation(k, w, lanes.data()); });
  join_lanes(lanes.data(), results, std::max<std::size_t>(blocks_of(k.n), 1), k.shape == CONFORMA_MATH_SUM_SQRT, out);
  return true;
}

}  // namespace conforma::math
