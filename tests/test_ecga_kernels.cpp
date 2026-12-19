// The kernels of geometric algebra (src/ecga.cpp) and the accurate sums of math.h: the
// accurate sum shape (CONFORMA_MATH_SUM_ACCURATE) on every level, sparse products, bases up to
// ecga::kMaxDim, and batches (one versor applied to many multivectors in one kernel).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "conforma/common.hpp"
#include "conforma/ecga.hpp"
#include "conforma/engine.hpp"
#include "conforma/math.h"
#include "conforma/math.hpp"
#include "test_framework.hpp"

using namespace conforma;

namespace {

#if defined(__SIZEOF_FLOAT128__)
__extension__ typedef __float128 Wide;  // 113 bits: the exact sums of the tests below fit in it
#else
using Wide = long double;
#endif

constexpr double kU = 1.1102230246251565e-16;  // 2^-53, the unit roundoff of a double
constexpr double kPi = 3.14159265358979323846;

bool same_bits(double a, double b) { return std::memcmp(&a, &b, sizeof a) == 0; }
double wide_abs(Wide x) { return static_cast<double>(x < 0 ? -x : x); }

/// Numbers of every size that make every order of a sum give different digits.
std::vector<double> numbers(std::size_t n, std::uint64_t seed) {
  std::vector<double> out(n);
  Rng rng(seed);
  for (double& x : out) x = (rng.uniform() - 0.5) * std::pow(10.0, static_cast<double>(rng.below(12)) - 6.0);
  return out;
}

/// n numbers in [-2, 2).
std::vector<double> small(std::size_t n, std::uint64_t seed) {
  std::vector<double> out(n);
  Rng rng(seed);
  for (double& x : out) x = 4.0 * rng.uniform() - 2.0;
  return out;
}

/// Runs ranges of the work in the reverse order: what a pool of threads may do.
struct Backwards {
  template <class Body>
  void operator()(std::size_t count, Body&& body) const {
    for (std::size_t at = count; at > 0; --at) body(at - 1, at);
  }
};

struct Sink {
  SpinWord word;
  std::vector<std::string> lines;
};

struct Run {
  bool ok = false;
  std::vector<std::string> lines;
  std::vector<Diagnostic> diagnostics;
  std::string errors() const {
    std::string out;
    for (const Diagnostic& d : diagnostics) out += d.code + " line " + std::to_string(d.span.line) + ": " + d.message + "\n";
    return out;
  }
};

Run run(const std::string& source) {
  Sink sink;
  Run out;
  {
    EngineOptions options;
    options.out = [&sink](std::string_view line) {
      const SpinHold hold(sink.word);
      sink.lines.emplace_back(line);
    };
    Engine engine(std::move(options));
    out.ok = engine.run(source, out.diagnostics);
  }
  out.lines = sink.lines;
  return out;
}

Run run_ok(const std::string& source) {
  Run out = run(source);
  CHECK_MSG(out.ok, "the program failed:\n" << out.errors());
  return out;
}

bool has_error(const Run& out, const std::string& code, const std::string& part) {
  for (const Diagnostic& d : out.diagnostics) {
    if (d.code == code && d.message.find(part) != std::string::npos) return true;
  }
  return false;
}

/// A backend that counts the kernels it is offered and hands every one back to the CPU.
std::atomic<int> offered{0};
int count_and_decline(void*, const conforma_math_kernel*, double*) {
  offered.fetch_add(1);
  return 0;
}
const math::Backend* counting() {
  static const bool done = [] {
    const conforma_math_vtable vtable{&count_and_decline};
    return conforma_register_math("counts_ecga_kernels", &vtable, nullptr) == 1;
  }();
  CHECK(done);
  bool known = false;
  return math::find_backend("counts_ecga_kernels", &known);
}

/// The chain `gpu` and `qpu` with Vulkan off: the GPU simulated on the CPU, and the QPU on it.
struct NoVulkan {
  NoVulkan() { (void)conforma_math_use_vulkan(0); }
  ~NoVulkan() { (void)conforma_math_use_vulkan(1); }
};

/// A multivector of a base of n with `count` coordinates other than 0, at random blades.
ecga::Vec sparse(std::size_t n, std::size_t count, Rng& rng) {
  ecga::Vec v(std::size_t{1} << (n + 2), 0.0);
  for (std::size_t k = 0; k < count; ++k) v[rng.below(v.size())] = (rng.uniform() - 0.5) * std::pow(10.0, static_cast<double>(rng.below(6)) - 3.0);
  return v;
}

/// The product of the given kind of the coordinates as they are, every pair, in Wide.
std::vector<Wide> wide_product(ecga::Product kind, const ecga::Vec& a, const ecga::Vec& b) {
  const std::size_t n = ecga::base_dim(a.size());
  std::vector<Wide> out(a.size(), 0);
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (a[i] == 0.0) continue;
    for (std::size_t j = 0; j < b.size(); ++j) {
      if (b[j] == 0.0) continue;
      const bool kept = kind == ecga::Product::Geometric || (kind == ecga::Product::Outer && (i & j) == 0) ||
                        (kind == ecga::Product::Inner && (i & j) == i);
      if (kept) out[i ^ j] += static_cast<Wide>(a[i]) * b[j] * ecga::blade_factor(n, i, j);
    }
  }
  return out;
}

/// The sum of |a_i b_j| of the pairs that give coordinate k: the size the error is measured by.
std::vector<double> magnitudes(ecga::Product kind, const ecga::Vec& a, const ecga::Vec& b) {
  std::vector<double> out(a.size(), 0.0);
  for (std::size_t i = 0; i < a.size(); ++i) {
    for (std::size_t j = 0; j < b.size(); ++j) {
      const bool kept = kind == ecga::Product::Geometric || (kind == ecga::Product::Outer && (i & j) == 0) ||
                        (kind == ecga::Product::Inner && (i & j) == i);
      if (kept) out[i ^ j] += std::fabs(a[i] * b[j]);
    }
  }
  return out;
}

/// The kernels the levels are compared on, all of the accurate shapes.
struct AccurateKernels {
  std::vector<std::vector<double>> vectors;
  std::vector<std::vector<const double*>> rows;
  std::vector<std::vector<conforma_math_input>> inputs;
  std::vector<std::vector<std::uint8_t>> codes;
  std::vector<conforma_math_kernel> all;
  std::vector<std::string> names;
  std::vector<double> scalars{2.5, -0.75};
  const double* vec(std::vector<double> v) {
    vectors.push_back(std::move(v));
    return vectors.back().data();
  }
  void add(const std::string& name, std::uint32_t shape, std::vector<std::uint8_t> code, std::vector<conforma_math_input> in,
           std::size_t n, std::size_t r, std::size_t c) {
    codes.push_back(std::move(code));
    inputs.push_back(std::move(in));
    all.push_back(conforma_math_kernel{shape, codes.back().data(), codes.back().size(), inputs.back().data(), inputs.back().size(),
                                       scalars.data(), scalars.size(), n, r, c});
    names.push_back(name);
  }
  AccurateKernels() {
    vectors.reserve(64);
    rows.reserve(8);
    inputs.reserve(64);
    codes.reserve(64);
    using V = std::vector<std::uint8_t>;
    const std::uint8_t I = CONFORMA_MATH_INPUT;
    const std::uint8_t S = CONFORMA_MATH_SCALAR;
    const V product = {I, 0, I, 1, CONFORMA_MATH_MUL};
    const V square = {I, 0, I, 0, CONFORMA_MATH_MUL};
    const V value = {I, 0, S, 0, I, 1, CONFORMA_MATH_MUL, CONFORMA_MATH_ADD};  // no product last: the item is the value
    const V distance = {I, 0, I, 1, CONFORMA_MATH_SUB, I, 0, I, 1, CONFORMA_MATH_SUB, CONFORMA_MATH_MUL};
    const V clipped = {I, 1, CONFORMA_MATH_ABS, CONFORMA_MATH_SQRT, I, 0, CONFORMA_MATH_MUL};
    for (const std::size_t n : {std::size_t{0}, std::size_t{1}, std::size_t{5}, std::size_t{4096}, std::size_t{4097},
                                std::size_t{70000}}) {
      const double* a = vec(numbers(n, 21 + n));
      const double* b = vec(numbers(n, 22 + n));
      const conforma_math_input va{CONFORMA_MATH_VECTOR, a, nullptr};
      const conforma_math_input vb{CONFORMA_MATH_VECTOR, b, nullptr};
      add("accurate dot n=" + std::to_string(n), CONFORMA_MATH_SUM_ACCURATE, product, {va, vb}, n, 1, 1);
      add("accurate norm n=" + std::to_string(n), CONFORMA_MATH_SUM_ACCURATE_SQRT, square, {va}, n, 1, 1);
      add("accurate sum of values n=" + std::to_string(n), CONFORMA_MATH_SUM_ACCURATE, value, {va, vb}, n, 1, 1);
      add("accurate sum of a one-value item n=" + std::to_string(n), CONFORMA_MATH_SUM_ACCURATE, clipped, {va, vb}, n, 1, 1);
    }
    const std::size_t n = 5000;
    std::vector<const double*> m;
    for (std::size_t r = 0; r < 7; ++r) m.push_back(vec(numbers(n, 300 + r)));
    std::vector<const double*> t;
    for (std::size_t c = 0; c < 3; ++c) t.push_back(vec(numbers(n, 400 + c)));
    rows.push_back(m);
    rows.push_back(t);
    const double* q = vec(numbers(n, 399));
    const conforma_math_input by_row{CONFORMA_MATH_BY_ROW, nullptr, rows[0].data()};
    const conforma_math_input by_col{CONFORMA_MATH_BY_COL, nullptr, rows[1].data()};
    const conforma_math_input vq{CONFORMA_MATH_VECTOR, q, nullptr};
    add("accurate matvec 7x5000", CONFORMA_MATH_SUM_ACCURATE, product, {by_row, vq}, n, 7, 1);
    add("accurate distances 7x5000", CONFORMA_MATH_SUM_ACCURATE_SQRT, distance, {by_row, vq}, n, 7, 1);
    add("accurate dots 7x3x5000", CONFORMA_MATH_SUM_ACCURATE, product, {by_row, by_col}, n, 7, 3);
    // Cancellation, numbers below the normal range and infinities (no NaN: its bits are not
    // the same from one machine to the next).
    const double tiny = 4.9406564584124654e-324;
    const double* d = vec({1e17, 1.0, -1e17, 3 * tiny, 2.2250738585072009e-308, -1e-310, 7.0, -7.0});
    const double* e = vec({1.0, 1.0, 1.0, 0.5, 0.5, 1e-10, 1.0, 1.0});
    const conforma_math_input vd{CONFORMA_MATH_VECTOR, d, nullptr};
    const conforma_math_input ve{CONFORMA_MATH_VECTOR, e, nullptr};
    add("accurate dot that cancels", CONFORMA_MATH_SUM_ACCURATE, product, {vd, ve}, 8, 1, 1);
    const double* big = vec({1e300, 1e300, 1.0});
    const conforma_math_input vbig{CONFORMA_MATH_VECTOR, big, nullptr};
    add("accurate sum to infinity", CONFORMA_MATH_SUM_ACCURATE, product, {vbig, vbig}, 3, 1, 1);
  }
  std::size_t results(std::size_t at) const { return all[at].rows * all[at].cols; }
};

}  // namespace

// --- the accurate sum of math.h -----------------------------------------------------------------

TEST(ecga_kernels, an_accurate_dot_is_the_exact_dot_rounded_once) {
  // 1e17 + 1 - 1e17 in the lanes of a sum is 0; taken in about twice the precision, it is 1.
  const std::vector<double> x = {1e17, 1.0, -1e17};
  const std::vector<double> ones = {1.0, 1.0, 1.0};
  const std::uint8_t code[] = {CONFORMA_MATH_INPUT, 0, CONFORMA_MATH_INPUT, 1, CONFORMA_MATH_MUL};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, x.data(), nullptr}, {CONFORMA_MATH_VECTOR, ones.data(), nullptr}};
  conforma_math_kernel k{CONFORMA_MATH_SUM, code, sizeof code, in, 2, nullptr, 0, 3, 1, 1};
  double plain = -1.0;
  double accurate = -1.0;
  CHECK_EQ(conforma_math_cpu(&k, &plain), 1);
  k.shape = CONFORMA_MATH_SUM_ACCURATE;
  CHECK_EQ(conforma_math_cpu(&k, &accurate), 1);
  CHECK_EQ(plain, 0.0);
  CHECK_EQ(accurate, 1.0);
  // The product of an item is taken exactly: (1 + 2^-30)^2 - 1 - 2^-29 = 2^-60.
  const double h = 1.0 + std::ldexp(1.0, -30);
  const std::vector<double> p = {h, -1.0, -std::ldexp(1.0, -29)};
  const std::vector<double> q = {h, 1.0, 1.0};
  const conforma_math_input in2[] = {{CONFORMA_MATH_VECTOR, p.data(), nullptr}, {CONFORMA_MATH_VECTOR, q.data(), nullptr}};
  const conforma_math_kernel exact{CONFORMA_MATH_SUM_ACCURATE, code, sizeof code, in2, 2, nullptr, 0, 3, 1, 1};
  double got = 0.0;
  CHECK_EQ(conforma_math_cpu(&exact, &got), 1);
  CHECK_EQ(got, std::ldexp(1.0, -60));
  // Ill-conditioned dots of every length: within 2 u of the exact value plus (n u)^2 of the
  // sum of |x_i y_i| (Dot2's bound), against a sum in 113 bits.
  Rng rng(5);
  for (const std::size_t n : {std::size_t{2}, std::size_t{9}, std::size_t{100}, std::size_t{4097}, std::size_t{20000}}) {
    std::vector<double> a(n), b(n);
    Wide exact_sum = 0;
    double size = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
      a[i] = (rng.uniform() - 0.5) * std::pow(2.0, static_cast<double>(rng.below(60)));
      b[i] = (rng.uniform() - 0.5) * std::pow(2.0, static_cast<double>(rng.below(60)));
    }
    // The last items cancel the rest down to a small number.
    double plain_sum = 0.0;
    for (std::size_t i = 0; i + 1 < n; ++i) plain_sum += a[i] * b[i];
    b[n - 1] = 1.0;
    a[n - 1] = -plain_sum;
    for (std::size_t i = 0; i < n; ++i) {
      exact_sum += static_cast<Wide>(a[i]) * b[i];
      size += std::fabs(a[i] * b[i]);
    }
    const double value = math::value_of(math::accurate_sum(n, [&](std::size_t i) { return math::Two{a[i], b[i]}; }, math::OneThread{}));
    const double nu = static_cast<double>(n) * kU;
    CHECK_MSG(wide_abs(static_cast<Wide>(value) - exact_sum) <= 2.0 * kU * wide_abs(exact_sum) + 4.0 * nu * nu * size,
              "n " << n << ": " << value << " against " << static_cast<double>(exact_sum));
  }
}

TEST(ecga_kernels, every_cpu_path_gives_the_digits_of_the_accurate_sum) {
  // The description run by the CPU, the compiled loops with the work in any order, and the
  // header's definition written out item by item.
  const AccurateKernels kernels;
  for (std::size_t at = 0; at < kernels.all.size(); ++at) {
    const conforma_math_kernel& k = kernels.all[at];
    std::vector<double> described(kernels.results(at), 0.0);
    CHECK_EQ(conforma_math_cpu(&k, described.data()), 1);
    if (kernels.names[at].find("accurate dot n=") == 0 || kernels.names[at].find("accurate norm n=") == 0) {
      const double* a = k.inputs[0].data;
      const double* b = k.inputs[k.n_inputs > 1 ? 1 : 0].data;
      const bool norm = k.shape == CONFORMA_MATH_SUM_ACCURATE_SQRT;
      const auto item = [a, b, norm](std::size_t i) { return norm ? math::Two{a[i], a[i]} : math::Two{a[i], b[i]}; };
      double compiled = math::value_of(math::accurate_sum(k.n, item, Backwards{}));
      if (norm) compiled = std::sqrt(compiled);
      CHECK_MSG(same_bits(compiled, described[0]), kernels.names[at] << ": the compiled loop gives other digits");
      // The definition of math.h, one item at a time: lanes i mod 8, pairs joined in a tree,
      // blocks joined in order from (0, 0), then s + c.
      math::Pair total;
      for (std::size_t block = 0; block * CONFORMA_MATH_BLOCK < k.n; ++block) {
        math::Pair lane[8];
        const std::size_t begin = block * CONFORMA_MATH_BLOCK;
        const std::size_t end = std::min(k.n, begin + CONFORMA_MATH_BLOCK);
        for (std::size_t i = begin; i < end; ++i) {
          const math::Two v = item(i);
          math::add_product(lane[i % 8], v.x, v.y);
        }
        const math::Pair left = math::join(math::join(lane[0], lane[1]), math::join(lane[2], lane[3]));
        const math::Pair right = math::join(math::join(lane[4], lane[5]), math::join(lane[6], lane[7]));
        total = math::join(total, math::join(left, right));
      }
      double written = math::value_of(total);
      if (norm) written = std::sqrt(written);
      CHECK_MSG(same_bits(written, described[0]), kernels.names[at] << ": the definition gives other digits");
    }
    if (kernels.names[at] == "accurate dots 7x3x5000") {
      const double* const* r = k.inputs[0].rows;
      const double* const* c = k.inputs[1].rows;
      std::vector<double> compiled(21, 0.0);
      const auto pair = [r, c](std::size_t i, std::size_t j, std::size_t t) { return math::Two{r[i][t], c[j][t]}; };
      const auto keep = [](double v) { return v; };
      math::accurate_grid(7, 3, k.n, compiled.data(), pair, keep, Backwards{});
      for (std::size_t i = 0; i < compiled.size(); ++i) CHECK(same_bits(compiled[i], described[i]));
      // The first column alone, by the loop of one column: the same digits.
      std::vector<double> column(7, 0.0);
      math::accurate_grid(7, 1, k.n, column.data(), pair, keep, Backwards{});
      for (std::size_t i = 0; i < column.size(); ++i) CHECK(same_bits(column[i], described[i * 3]));
    }
  }
}

TEST(ecga_kernels, the_levels_run_the_accurate_sums) {
  const NoVulkan no_vulkan;
  bool known = false;
  const AccurateKernels kernels;
  const math::Backend* shared = math::find_backend("shared", &known);
  const math::Backend* gpu = math::find_backend("gpu", &known);
  const math::Backend* qpu = math::find_backend("qpu", &known);
  CHECK(math::level_of(gpu).find("simulated") != std::string::npos);
  for (std::size_t at = 0; at < kernels.all.size(); ++at) {
    const std::size_t count = kernels.results(at);
    std::vector<double> cpu(count, 0.0);
    CHECK_EQ(conforma_math_cpu(&kernels.all[at], cpu.data()), 1);
    // `shared` and the GPU simulated on the CPU run it, with the CPU's digits.
    for (const math::Backend* level : {shared, gpu}) {
      std::vector<double> got(count, 0.0);
      const bool ran = math::offer(level, kernels.all[at], got.data());
      CHECK_MSG(ran, math::level_of(level) << " handed back " << kernels.names[at]);
      for (std::size_t i = 0; ran && i < count; ++i) {
        CHECK_MSG(same_bits(got[i], cpu[i]), math::level_of(level) << ", " << kernels.names[at] << ", result " << i << ": "
                                                                   << got[i] << " against the CPU's " << cpu[i]);
      }
    }
    // The QPU's circuit has no accurate sum: it hands the kernel back to the CPU.
    std::vector<double> got(count, 0.0);
    CHECK_MSG(!math::offer(qpu, kernels.all[at], got.data()), "the simulated QPU ran " << kernels.names[at]);
  }
  // The engine's Vulkan GPU hands an accurate sum back: its doubles do not promise a
  // correctly rounded fma.
  if (conforma_math_use_vulkan(1) == 1) {
    const math::Backend* vulkan = math::find_backend("gpu", &known);
    std::vector<double> got(kernels.results(0) + 1, 0.0);
    CHECK_MSG(!math::offer(vulkan, kernels.all[0], got.data()), math::level_of(vulkan) << " ran an accurate sum");
    std::printf("  measured: %s handed back the accurate sums\n", math::level_of(vulkan).c_str());
  }
}

TEST(ecga_kernels, dot_accurate_and_norm_accurate_in_the_language) {
  // On every backend: the QPU hands an accurate sum back to the CPU. (Its circuit's plain
  // `dot` of these items is far from 0, so the plain dot is printed on the others only.)
  for (const char* backend : {"cpu", "shared", "gpu", "qpu"}) {
    const bool circuit = std::string(backend) == "qpu";
    const Run out = run_ok(std::string("math {\n  backend: ") + backend + ",\n}\n" +
                           "let x = [1e17, 1.0, -1e17];\n"
                           "let ones = [1.0, 1.0, 1.0];\n" +
                           (circuit ? "print(0.0, " : "print(dot(x, ones), ") +
                           "dot_accurate(x, ones), dot_accurate(x + ones, ones - x * 0.0));\n"
                           "print(norm_accurate([3.0, 4.0]), norm_accurate([1e200, 1e200]) > 1e200, dot_accurate([], []));\n");
    CHECK_EQ(out.lines.size(), 2u);
    if (out.lines.size() == 2) {
      CHECK_EQ(out.lines[0], "0 1 2");  // x + ones is [1e17, 2, -1e17]: 1e17 + 1 rounds to 1e17
      CHECK_EQ(out.lines[1], "5 true 0");
    }
  }
  const Run sizes = run("print(dot_accurate([1.0, 2.0], [1.0]));\n");
  CHECK(!sizes.ok);
  const Run types = run("print(norm_accurate(3.0));\n");
  CHECK(!types.ok);
}

// --- sparse products ----------------------------------------------------------------------------

TEST(ecga_kernels, a_sparse_product_is_every_pair_summed_accurately) {
  using namespace ecga;
  Rng rng(11);
  for (const std::size_t n : {std::size_t{1}, std::size_t{3}, std::size_t{6}, std::size_t{8}, std::size_t{10}}) {
    const std::size_t size = std::size_t{1} << (n + 2);
    for (int trial = 0; trial < 6; ++trial) {
      const std::size_t fill = trial == 0 ? size : std::min<std::size_t>(size, 3 + rng.below(12));
      const Vec a = n <= 6 || trial > 0 ? sparse(n, fill, rng) : sparse(n, 40, rng);
      const Vec b = sparse(n, n <= 6 && trial == 0 ? size : 5 + rng.below(10), rng);
      for (const Product kind : {Product::Geometric, Product::Outer, Product::Inner}) {
        const Vec got = product(kind, a, b, nullptr);
        const std::vector<Wide> ref = wide_product(kind, a, b);
        const std::vector<double> size_of = magnitudes(kind, a, b);
        const double terms = static_cast<double>(size);
        for (std::size_t k = 0; k < size; ++k) {
          // Dot2's bound for the pairs of coordinate k, and never -0.
          const double bound = 2.0 * kU * wide_abs(ref[k]) + 4.0 * (terms * kU) * (terms * kU) * size_of[k];
          CHECK_MSG(wide_abs(static_cast<Wide>(got[k]) - ref[k]) <= bound,
                    "n " << n << " coordinate " << k << ": " << got[k] << " against " << static_cast<double>(ref[k]));
          if (got[k] == 0.0) CHECK(!std::signbit(got[k]));
          if (size_of[k] == 0.0) CHECK(same_bits(got[k], 0.0));
        }
      }
    }
  }
  // Integers: every coordinate exact.
  const std::size_t n = 3;
  Vec a(32, 0.0), b(32, 0.0);
  for (std::size_t i = 0; i < 32; ++i) {
    a[i] = static_cast<double>(static_cast<int>(i % 7) - 3);
    b[i] = static_cast<double>(static_cast<int>(i % 5) - 2);
  }
  const Vec got = product(Product::Geometric, a, b, nullptr);
  const std::vector<Wide> ref = wide_product(Product::Geometric, a, b);
  for (std::size_t k = 0; k < 32; ++k) CHECK_EQ(got[k], static_cast<double>(ref[k]));
  // e_a e_b = s e_(a xor b): the table of a base of n, read off the products of blades.
  for (std::size_t i = 0; i < 32; ++i) {
    for (std::size_t j = 0; j < 32; ++j) {
      const Vec e = product(Product::Geometric, blade(n, i), blade(n, j), nullptr);
      CHECK_EQ(e[i ^ j], blade_factor(n, i, j));
    }
  }
}

TEST(ecga_kernels, a_product_gives_its_digits_on_every_level) {
  using namespace ecga;
  const NoVulkan no_vulkan;
  bool known = false;
  Rng rng(12);
  const std::vector<const math::Backend*> levels = {math::find_backend("shared", &known), math::find_backend("gpu", &known),
                                                    math::find_backend("qpu", &known), counting()};
  for (const std::size_t n : {std::size_t{3}, std::size_t{6}}) {
    const std::size_t size = std::size_t{1} << (n + 2);
    const Vec a = sparse(n, size, rng);
    const Vec b = sparse(n, size, rng);
    const Vec x = point(numbers(n, 40 + n), nullptr);
    const Vec R = rotor(blade(n, 3), 0.9, nullptr);
    const Vec cpu = product(Product::Geometric, a, b, nullptr);
    const Vec moved = apply(R, x, nullptr);
    const Vec met = meet(sphere(numbers(n, 50), 1.0, nullptr), sphere(numbers(n, 51), 1.5, nullptr), nullptr);
    for (const math::Backend* level : levels) {
      const Vec got = product(Product::Geometric, a, b, level);
      for (std::size_t k = 0; k < size; ++k) CHECK_MSG(same_bits(got[k], cpu[k]), math::level_of(level) << " coordinate " << k);
      const Vec m2 = apply(R, x, level);
      for (std::size_t k = 0; k < size; ++k) CHECK(same_bits(m2[k], moved[k]));
      const Vec t2 = meet(sphere(numbers(n, 50), 1.0, level), sphere(numbers(n, 51), 1.5, level), level);
      for (std::size_t k = 0; k < size; ++k) CHECK(same_bits(t2[k], met[k]));
    }
  }
}

TEST(ecga_kernels, a_dense_product_runs_in_runs_of_rows) {
  using namespace ecga;
  // 256 by 256 pairs: more than one kernel's table holds, so several kernels, each a run of
  // rows, the same digits as one; nothing as large as size^2 is kept.
  Rng rng(13);
  const std::size_t n = 6;
  const Vec a = sparse(n, 256, rng);
  const Vec b = sparse(n, 256, rng);
  offered.store(0);
  const Vec got = product(Product::Geometric, a, b, counting());
  CHECK(offered.load() > 1);
  const Vec cpu = product(Product::Geometric, a, b, nullptr);
  for (std::size_t k = 0; k < got.size(); ++k) CHECK(same_bits(got[k], cpu[k]));
  // Two points: one kernel.
  offered.store(0);
  (void)product(Product::Geometric, point(numbers(n, 1), nullptr), point(numbers(n, 2), nullptr), counting());
  CHECK_EQ(offered.load(), 1);
  // A product with a zero multivector runs no kernel and gives zeros.
  offered.store(0);
  const Vec zero = product(Product::Geometric, a, Vec(256, 0.0), counting());
  CHECK_EQ(offered.load(), 0);
  for (const double v : zero) CHECK(same_bits(v, 0.0));
}

TEST(ecga_kernels, bases_go_up_to_the_largest_dimension) {
  using namespace ecga;
  CHECK_EQ(kMaxDim, std::size_t{10});
  CHECK_EQ(base_dim(std::size_t{1} << 12), std::size_t{10});
  CHECK_EQ(base_dim(std::size_t{1} << 13), std::size_t{0});
  const std::size_t n = 10;
  const Vec x = {0.5, -0.25, 0.75, 1.0, -1.0, 0.125, 0.0, 0.5, -0.5, 0.25};
  Vec y = x;
  y[3] += 0.25;
  y[7] -= 0.5;
  const Vec X = point(x, nullptr);
  const Vec Y = point(y, nullptr);
  CHECK_EQ(X.size(), std::size_t{4096});
  // X . Y = -|x - y|^2 / 2; a rotor turns a point and keeps its distances; a translator moves it.
  CHECK_NEAR(product(Product::Inner, X, Y, nullptr)[0], -(0.0625 + 0.25) / 2.0, 1e-12);
  const Vec R = rotor(product(Product::Outer, blade(n, 1), blade(n, 512), nullptr), kPi / 2.0, nullptr);
  const Vec turned = unpoint(apply(R, point(Vec{1.0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, nullptr), nullptr), nullptr);
  CHECK_NEAR(turned[9], 1.0, 1e-15);
  CHECK_NEAR(turned[0], 0.0, 1e-15);
  CHECK_NEAR(product(Product::Inner, apply(R, X, nullptr), apply(R, Y, nullptr), nullptr)[0], -(0.0625 + 0.25) / 2.0, 1e-12);
  const Vec moved = unpoint(apply(translator(Vec(n, 1.0), nullptr), X, nullptr), nullptr);
  for (std::size_t k = 0; k < n; ++k) CHECK_NEAR(moved[k], x[k] + 1.0, 1e-12);
  // Two spheres of a base of 10 meet in a circle (a sphere of one dimension less) whose points
  // are on both.
  const Vec S1 = sphere(Vec(n, 0.0), 1.0, nullptr);
  const Vec S2 = sphere(Vec{1.0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, 1.0, nullptr);
  const Vec circle = meet(undual(S1, nullptr), undual(S2, nullptr), nullptr);
  Vec on(n, 0.0);
  on[0] = 0.5;
  on[4] = std::sqrt(0.75);
  double largest = 0.0;
  for (const double v : product(Product::Outer, point(on, nullptr), circle, nullptr)) largest = std::max(largest, std::fabs(v));
  CHECK(largest < 1e-12);
  CHECK_THROWS(point(Vec(11, 0.0), nullptr));
  CHECK_THROWS(product(Product::Geometric, Vec(8192, 0.0), Vec(8192, 0.0), nullptr));
}

// --- batches --------------------------------------------------------------------------------------

TEST(ecga_kernels, a_batch_applies_one_versor_to_many_multivectors) {
  using namespace ecga;
  for (const std::size_t n : {std::size_t{3}, std::size_t{6}}) {
    std::vector<Vec> xs;
    for (std::size_t i = 0; i < 300; ++i) xs.push_back(point(small(n, 100 + i), nullptr));
    xs.push_back(sphere(small(n, 99), 2.0, nullptr));
    xs.push_back(Vec(std::size_t{1} << (n + 2), 0.0));
    const Vec R = rotor(blade(n, 3), 0.8, nullptr);
    const Vec T = translator(small(n, 98), nullptr);
    const Vec V = product(Product::Geometric, T, R, nullptr);
    double size_v = 0.0;
    for (const double v : V) size_v += std::fabs(v);
    // One kernel for the batch (the matrix's columns are a few products of their own).
    offered.store(0);
    const std::vector<Vec> moved = apply_all(V, xs, counting());
    CHECK_EQ(moved.size(), xs.size());
    const int images = offered.load();
    offered.store(0);
    for (const Vec& x : xs) (void)apply(V, x, counting());
    CHECK_MSG(images < offered.load(), images << " kernels for the batch, " << offered.load() << " one by one");
    for (std::size_t i = 0; i < xs.size(); ++i) {
      const Vec one = apply(V, xs[i], nullptr);
      CHECK(moved[i].size() == one.size());
      // The two round differently (apply rounds V X, then the product by ~V): within a few
      // units of 2^-53 of |V|^2 |x|, the size of the terms (the grade-3 parts of a moved
      // vector are rounding errors, 0 in exact arithmetic).
      double largest = 1.0;
      for (const double v : xs[i]) largest = std::max(largest, std::fabs(v));
      for (std::size_t k = 0; k < one.size(); ++k) {
        CHECK_MSG(std::fabs(moved[i][k] - one[k]) <= 64.0 * kU * size_v * size_v * largest,
                  "multivector " << i << " coordinate " << k << ": " << moved[i][k] << " against " << one[k]);
        if (moved[i][k] == 0.0) CHECK(!std::signbit(moved[i][k]));
      }
    }
    // The geometric product of one multivector by each: one kernel.
    offered.store(0);
    const std::vector<Vec> products = product_all(V, xs, counting());
    CHECK_EQ(offered.load(), 1);
    for (std::size_t i = 0; i < xs.size(); ++i) {
      const std::vector<Wide> ref = wide_product(Product::Geometric, V, xs[i]);
      const std::vector<double> size_of = magnitudes(Product::Geometric, V, xs[i]);
      for (std::size_t k = 0; k < ref.size(); ++k) {
        const double terms = static_cast<double>(ref.size());
        CHECK(wide_abs(static_cast<Wide>(products[i][k]) - ref[k]) <= 2.0 * kU * wide_abs(ref[k]) + 4.0 * (terms * kU) * (terms * kU) * size_of[k]);
      }
    }
  }
  // An empty list, and a multivector of another size.
  CHECK(apply_all(blade(3, 0), {}, nullptr).empty());
  CHECK(product_all(blade(3, 0), {}, nullptr).empty());
  CHECK_THROWS(apply_all(blade(3, 0), {Vec(64, 0.0)}, nullptr));
  CHECK_THROWS(product_all(Vec(30, 0.0), {Vec(30, 0.0)}, nullptr));
  // A map too large to keep as a matrix (dense multivectors of a base of 10) applies to each
  // multivector on its own: the digits of apply.
  Rng rng(14);
  const Vec R = rotor(blade(10, 3), 0.3, nullptr);
  const std::vector<Vec> dense = {sparse(10, 4096, rng)};
  const std::vector<Vec> big = apply_all(R, dense, nullptr);
  const Vec one = apply(R, dense[0], nullptr);
  for (std::size_t k = 0; k < one.size(); ++k) CHECK(same_bits(big[0][k], one[k]));
}

TEST(ecga_kernels, batches_in_the_language) {
  const Run out = run_ok(
      "let e1 = ga_blade(3, 1);\n"
      "let e2 = ga_blade(3, 2);\n"
      "let quarter = ga_rotor(ga_outer(e1, e2), pi / 2.0);\n"
      "let points = [ga_point([2.0, 0.0, 0.0]), ga_point([0.0, 3.0, 0.0]), ga_point([1.0, 1.0, 1.0])];\n"
      "let moved = ga_apply_all(quarter, points);\n"
      "print(len(moved));\n"
      "for p in moved {\n"
      "  let q = ga_unpoint(p);\n"
      "  print(round(q[0], 9) + 0.0, round(q[1], 9) + 0.0, round(q[2], 9) + 0.0);\n"
      "}\n"
      "let products = ga_gp_all(e1, [e1, e2, ga_gp(e1, e2)]);\n"
      "print(products[0][0], products[1][3], products[2][2], len(ga_gp_all(e1, [])));\n");
  CHECK_EQ(out.lines.size(), 5u);
  if (out.lines.size() == 5) {
    CHECK_EQ(out.lines[0], "3");
    CHECK_EQ(out.lines[1], "0 2 0");
    CHECK_EQ(out.lines[2], "-3 0 0");
    CHECK_EQ(out.lines[3], "-1 1 1");
    CHECK_EQ(out.lines[4], "1 1 1 0");
  }
  const Run type = run("let x = ga_apply_all(ga_blade(3, 0), ga_blade(3, 1));\n");
  CHECK(!type.ok);
  CHECK_MSG(has_error(type, "E0302", "ga_apply_all"), type.errors());
  const Run size = run("let x = ga_gp_all(ga_blade(3, 0), [ga_blade(2, 1)]);\n");
  CHECK(!size.ok);
  CHECK_MSG(has_error(size, "E0900", "multivector 0 of the list has 16 coordinates"), size.errors());
}

// --- measurements -----------------------------------------------------------------------------------

BENCH(ecga_products_batches_and_accuracy) {
  using namespace ecga;
  using Clock = std::chrono::steady_clock;
  const auto per_op = [](auto&& f, int reps) {
    std::vector<double> t;
    for (int k = 0; k < 5; ++k) {
      const auto a = Clock::now();
      for (int i = 0; i < reps; ++i) f();
      t.push_back(std::chrono::duration<double, std::micro>(Clock::now() - a).count() / reps);
    }
    std::sort(t.begin(), t.end());
    return t[2];
  };
  volatile double sink = 0.0;
  std::printf("    per operation, microseconds (median of 5)\n");
  for (const std::size_t n : {std::size_t{3}, std::size_t{6}, std::size_t{8}, std::size_t{10}}) {
    const Vec x = numbers(n, 1), y = numbers(n, 2), c = numbers(n, 3);
    const Vec X = point(x, nullptr), Y = point(y, nullptr);
    const Vec R = rotor(blade(n, 3), 0.7, nullptr);
    const Vec S1 = sphere(x, 1.0, nullptr), S2 = sphere(c, 1.0, nullptr);
    const int reps = n <= 6 ? 2000 : 200;
    const double gp = per_op([&] { sink = sink + product(Product::Geometric, X, Y, nullptr)[0]; }, reps);
    const double ap = per_op([&] { sink = sink + apply(R, X, nullptr)[1]; }, reps);
    const double mt = per_op([&] { sink = sink + meet(S1, S2, nullptr)[3]; }, reps);
    std::printf("    n = %2zu (%4zu coordinates)  point * point %8.2f   rotor applied to a point %8.2f   meet of two spheres %8.2f\n", n,
                X.size(), gp, ap, mt);
  }
  {
    const std::size_t n = 3;
    std::vector<Vec> xs;
    for (std::size_t i = 0; i < 100000; ++i) xs.push_back(point(numbers(n, 1000 + i), nullptr));
    const Vec R = rotor(blade(n, 3), 0.7, nullptr);
    std::vector<double> one_by_one, batch;
    for (int k = 0; k < 3; ++k) {
      auto a = Clock::now();
      for (const Vec& p : xs) sink = sink + apply(R, p, nullptr)[1];
      one_by_one.push_back(std::chrono::duration<double, std::milli>(Clock::now() - a).count());
      a = Clock::now();
      sink = sink + apply_all(R, xs, nullptr)[7][1];
      batch.push_back(std::chrono::duration<double, std::milli>(Clock::now() - a).count());
    }
    std::sort(one_by_one.begin(), one_by_one.end());
    std::sort(batch.begin(), batch.end());
    std::printf("    a rotor applied to 100000 points of a base of 3: ga_apply one by one %.1f ms, ga_apply_all %.1f ms (median of 3)\n",
                one_by_one[1], batch[1]);
  }
  {
    // X . Y of points 1e-8 apart: the error of the sum against the exact inner product of
    // the coordinates as stored, relative to |x - y|^2 / 2.
    Rng rng(9);
    double worst = 0.0;
    double worst_true = 0.0;
    for (int t = 0; t < 1000; ++t) {
      const std::size_t n = 3;
      Vec x(n), y(n);
      for (std::size_t k = 0; k < n; ++k) {
        x[k] = rng.uniform() * 2.0 - 1.0;
        y[k] = x[k] + 1e-8 * (rng.uniform() - 0.5);
      }
      const Vec X = point(x, nullptr), Y = point(y, nullptr);
      const double got = product(Product::Inner, X, Y, nullptr)[0];
      Wide stored = 0, exact = 0;
      for (std::size_t k = 0; k < n; ++k) {
        stored += static_cast<Wide>(X[std::size_t{1} << k]) * Y[std::size_t{1} << k];
        const Wide d = static_cast<Wide>(x[k]) - y[k];
        exact += d * d;
      }
      stored += static_cast<Wide>(X[8]) * Y[8] - static_cast<Wide>(X[16]) * Y[16];
      exact = -exact / 2;
      worst = std::max(worst, wide_abs(static_cast<Wide>(got) - stored) / wide_abs(exact));
      worst_true = std::max(worst_true, wide_abs(static_cast<Wide>(got) - exact) / wide_abs(exact));
    }
    std::printf("    X . Y of points 1e-8 apart (1000 pairs, n = 3): error of the sum %.3g of |x - y|^2 / 2 at most; against the true -|x - y|^2 / 2 %.3g (the coordinates as stored carry it)\n",
                worst, worst_true);
  }
  (void)sink;
}
