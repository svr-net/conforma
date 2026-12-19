// Fused math kernels (conforma/math.h, conforma/math.hpp): the order of a sum, the CPU's two
// ways of running a kernel, the checks of a description, the registry of backends, and the
// language's vector arithmetic, dot, norm, matvec, dots and distances on top of them.
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "conforma/common.hpp"
#include "conforma/engine.hpp"
#include "conforma/geometry.hpp"
#include "conforma/math.hpp"
#include "test_framework.hpp"

using namespace conforma;

namespace {

/// Numbers that make every order of a sum give different digits.
std::vector<double> numbers(std::size_t n, std::uint64_t seed) {
  std::vector<double> out(n);
  Rng rng(seed);
  for (double& x : out) x = (rng.uniform() - 0.5) * std::pow(10.0, static_cast<double>(rng.below(12)) - 6.0);
  return out;
}

bool same_bits(double a, double b) { return std::memcmp(&a, &b, sizeof a) == 0; }

/// The sum of math.h written out as the header says it, one item at a time.
double sum_as_written(const std::vector<double>& x) {
  double total = 0.0;
  for (std::size_t block = 0; block * CONFORMA_MATH_BLOCK < x.size(); ++block) {
    double lane[8] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
    const std::size_t begin = block * CONFORMA_MATH_BLOCK;
    const std::size_t end = std::min(x.size(), begin + CONFORMA_MATH_BLOCK);
    for (std::size_t i = begin; i < end; ++i) lane[i % 8] += x[i];
    total += ((lane[0] + lane[1]) + (lane[2] + lane[3])) + ((lane[4] + lane[5]) + (lane[6] + lane[7]));
  }
  return total;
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
  std::string last() const { return lines.empty() ? std::string("<nothing printed>") : lines.back(); }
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

void expect_error(const std::string& source, const std::string& code, int line, const std::string& part) {
  const Run out = run(source);
  CHECK_MSG(!out.ok, "expected an error, the program printed its lines");
  bool found = false;
  for (const Diagnostic& d : out.diagnostics) {
    found = found || (d.code == code && d.span.line == line && d.message.find(part) != std::string::npos);
  }
  CHECK_MSG(found, "expected " << code << " on line " << line << " containing \"" << part << "\", found:\n" << out.errors());
}

/// A backend for the tests, registered through the C ABI: it counts what it is offered, runs
/// a map itself (each item negated, so that the test sees who ran it) and hands sums back.
struct Counted {
  std::atomic<int> offered{0};
  std::atomic<int> ran{0};
};
Counted counted;

int counted_run(void* user, const conforma_math_kernel* k, double* out) {
  auto* c = static_cast<Counted*>(user);
  c->offered.fetch_add(1);
  if (k->shape != CONFORMA_MATH_MAP) return 0;
  if (conforma_math_cpu(k, out) != 1) return 0;
  for (std::size_t i = 0; i < k->n; ++i) out[i] = -out[i];
  c->ran.fetch_add(1);
  return 1;
}

void register_counted() {
  static const bool done = [] {
    const conforma_math_vtable vtable{&counted_run};
    return conforma_register_math("counted_for_tests", &vtable, &counted) == 1;
  }();
  CHECK(done);
}

}  // namespace

// --- the order of a sum -----------------------------------------------------------------------

TEST(math, a_sum_takes_its_items_in_lanes_then_in_blocks) {
  for (const std::size_t n : {0u, 1u, 3u, 8u, 9u, 4095u, 4096u, 4097u, 20000u, 70001u}) {
    const std::vector<double> x = numbers(n, 7 + n);
    const double written = sum_as_written(x);
    const double one = math::sum(n, [&](std::size_t i) { return x[i]; }, math::OneThread{});
    const double backwards = math::sum(n, [&](std::size_t i) { return x[i]; }, Backwards{});
    CHECK_MSG(same_bits(one, written), "n = " << n << ": " << one << " against " << written);
    CHECK_MSG(same_bits(backwards, written), "n = " << n << ", ranges run backwards: " << backwards << " against " << written);
  }
}

TEST(math, the_dot_of_the_geometry_keeps_the_same_order) {
  const std::vector<double> a = numbers(1000, 3);
  const std::vector<double> b = numbers(1000, 4);
  std::vector<double> products(a.size());
  for (std::size_t i = 0; i < a.size(); ++i) products[i] = a[i] * b[i];
  CHECK(same_bits(kernels::dot(a.data(), b.data(), a.size()), sum_as_written(products)));
}

// --- the description and the compiled loops give the same digits ----------------------------

TEST(math, a_described_map_gives_the_digits_of_the_compiled_loop) {
  for (const std::size_t n : {0u, 1u, 5u, 256u, 257u, 4096u, 70000u}) {
    const std::vector<double> a = numbers(n, 11);
    const std::vector<double> b = numbers(n, 12);
    const double s[] = {2.5, -0.75};
    // (a + s0 * b) / s1 - -a
    const std::uint8_t code[] = {CONFORMA_MATH_INPUT,  0, CONFORMA_MATH_SCALAR, 0, CONFORMA_MATH_INPUT, 1, CONFORMA_MATH_MUL,
                                 CONFORMA_MATH_ADD,    CONFORMA_MATH_SCALAR, 1, CONFORMA_MATH_DIV,   CONFORMA_MATH_INPUT, 0,
                                 CONFORMA_MATH_NEG,    CONFORMA_MATH_SUB};
    const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, a.data(), nullptr}, {CONFORMA_MATH_VECTOR, b.data(), nullptr}};
    const conforma_math_kernel k{CONFORMA_MATH_MAP, code, sizeof code, in, 2, s, 2, n, 1, 1};
    CHECK_EQ(math::check(k), std::string());
    std::vector<double> described(n, 0.0);
    math::run_described(k, described.data());
    std::vector<double> compiled(n, 0.0);
    math::map(n, compiled.data(), [&](std::size_t i) { return ((a[i] + s[0] * b[i]) / s[1]) - (-a[i]); }, Backwards{});
    bool same = true;
    for (std::size_t i = 0; i < n; ++i) same = same && same_bits(described[i], compiled[i]);
    CHECK_MSG(same, "n = " << n);
  }
}

TEST(math, a_described_grid_gives_the_digits_of_the_tiled_loop) {
  // distances from each row of m to q: rows and columns not a multiple of a tile, items
  // across blocks.
  const std::size_t rows = 7;
  const std::size_t n = 5000;
  std::vector<std::vector<double>> m;
  std::vector<const double*> pm;
  for (std::size_t r = 0; r < rows; ++r) m.push_back(numbers(n, 100 + r));
  for (const auto& row : m) pm.push_back(row.data());
  const std::vector<double> q = numbers(n, 99);
  const std::uint8_t code[] = {CONFORMA_MATH_INPUT, 0, CONFORMA_MATH_INPUT, 1, CONFORMA_MATH_SUB, CONFORMA_MATH_INPUT, 0,
                               CONFORMA_MATH_INPUT, 1, CONFORMA_MATH_SUB,   CONFORMA_MATH_MUL};
  const conforma_math_input in[] = {{CONFORMA_MATH_BY_ROW, nullptr, pm.data()}, {CONFORMA_MATH_VECTOR, q.data(), nullptr}};
  const conforma_math_kernel k{CONFORMA_MATH_SUM_SQRT, code, sizeof code, in, 2, nullptr, 0, n, rows, 1};
  CHECK_EQ(math::check(k), std::string());
  std::vector<double> described(rows, 0.0);
  math::run_described(k, described.data());
  std::vector<double> tiled(rows, 0.0);
  math::grid(
      rows, 1, n, tiled.data(), [&](std::size_t r, std::size_t, std::size_t i) { return (pm[r][i] - q[i]) * (pm[r][i] - q[i]); },
      [](double t) { return std::sqrt(t); }, Backwards{});
  for (std::size_t r = 0; r < rows; ++r) {
    std::vector<double> squares(n);
    for (std::size_t i = 0; i < n; ++i) squares[i] = (m[r][i] - q[i]) * (m[r][i] - q[i]);
    const double written = std::sqrt(sum_as_written(squares));
    CHECK_MSG(same_bits(described[r], written), "row " << r << ", described");
    CHECK_MSG(same_bits(tiled[r], written), "row " << r << ", tiled");
  }
}

TEST(math, the_cpu_refuses_a_description_that_is_not_well_formed) {
  const double x[] = {1.0, 2.0};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, x, nullptr}};
  const auto refused = [&](std::vector<std::uint8_t> code, std::uint32_t shape, std::size_t rows, const std::string& part) {
    const conforma_math_kernel k{shape, code.data(), code.size(), in, 1, nullptr, 0, 2, rows, 1};
    const std::string why = math::check(k);
    CHECK_MSG(why.find(part) != std::string::npos, "expected \"" << part << "\", found \"" << why << "\"");
    double out[4] = {};
    CHECK_EQ(conforma_math_cpu(&k, out), 0);
  };
  refused({CONFORMA_MATH_INPUT, 0, CONFORMA_MATH_ADD}, CONFORMA_MATH_MAP, 1, "fewer");
  refused({CONFORMA_MATH_INPUT, 0, CONFORMA_MATH_INPUT, 0}, CONFORMA_MATH_MAP, 1, "leaves 2 values");
  refused({CONFORMA_MATH_INPUT, 1}, CONFORMA_MATH_MAP, 1, "input 1 is not there");
  refused({CONFORMA_MATH_SCALAR, 0}, CONFORMA_MATH_MAP, 1, "scalar 0 is not there");
  refused({CONFORMA_MATH_INPUT, 0, 42}, CONFORMA_MATH_MAP, 1, "operation 42");
  refused({CONFORMA_MATH_INPUT}, CONFORMA_MATH_MAP, 1, "lacks its index");
  refused({CONFORMA_MATH_INPUT, 0}, 9, 1, "shape");
  refused({CONFORMA_MATH_INPUT, 0}, CONFORMA_MATH_MAP, 2, "one row");
  std::vector<std::uint8_t> deep;
  for (int i = 0; i < 65; ++i) deep.insert(deep.end(), {CONFORMA_MATH_INPUT, 0});
  for (int i = 0; i < 64; ++i) deep.push_back(CONFORMA_MATH_ADD);
  refused(deep, CONFORMA_MATH_MAP, 1, "64 places");
}

// --- backends --------------------------------------------------------------------------------

TEST(math, a_backend_needs_a_free_name) {
  const conforma_math_vtable vtable{&counted_run};
  const conforma_math_vtable none{nullptr};
  CHECK_EQ(conforma_register_math("cpu", &vtable, nullptr), 0);
  CHECK_EQ(conforma_register_math("shared", &vtable, nullptr), 0);
  CHECK_EQ(conforma_register_math("", &vtable, nullptr), 0);
  CHECK_EQ(conforma_register_math("2fast", &vtable, nullptr), 0);
  CHECK_EQ(conforma_register_math("has space", &vtable, nullptr), 0);
  CHECK_EQ(conforma_register_math("no_run", &none, nullptr), 0);
  CHECK_EQ(conforma_register_math(nullptr, &vtable, nullptr), 0);
  CHECK_EQ(conforma_register_math("twice_for_tests", &vtable, nullptr), 1);
  CHECK_EQ(conforma_register_math("twice_for_tests", &vtable, nullptr), 0);
  bool known = true;
  CHECK(math::find_backend("not_registered", &known) == nullptr);
  CHECK(!known);
  CHECK(math::find_backend("cpu", &known) == nullptr);
  CHECK(known);
  CHECK(math::find_backend("shared", &known) != nullptr);
}

TEST(math, a_program_offers_every_kernel_to_the_backend_it_names) {
  register_counted();
  const int offered = counted.offered.load();
  const int ran = counted.ran.load();
  // The map is run by the backend (it negates each item, so its hand shows); the dot is
  // handed back and run on the CPU.
  const Run out = run_ok("math { backend: counted_for_tests }\n"
                         "let a = [1.0, 2.0, 3.0];\n"
                         "let b = [4.0, 5.0, 6.0];\n"
                         "print(a + b * 2.0);\n"
                         "print(dot(a, b));\n");
  CHECK_EQ(out.lines.size(), 2u);
  if (out.lines.size() == 2) {
    CHECK_EQ(out.lines[0], std::string("[-9, -12, -15]"));
    CHECK_EQ(out.lines[1], std::string("32"));
  }
  CHECK_EQ(counted.offered.load() - offered, 2);
  CHECK_EQ(counted.ran.load() - ran, 1);
}

TEST(math, the_shared_backend_runs_the_description) {
  const Run out = run_ok("math { backend: shared }\n"
                         "def a(x: Float) -> Vec { return [x, x] * 3.0 - [x, 0.0]; }\n"
                         "let m = [[1.0, 2.0], [3.0, 4.0]];\n"
                         "print(matvec(m, [1.0, 1.0]), dots(m, m), a(1.0));\n");
  CHECK_EQ(out.last(), std::string("[3, 7] [[5, 11], [11, 25]] [2, 3]"));
}

TEST(math, a_backend_that_is_not_registered_is_a_run_time_error) {
  expect_error("print(1);\nmath { backend: nowhere }\n", "E0900", 2, "no math backend named `nowhere` is registered");
}

TEST(math, the_math_settings_are_checked) {
  expect_error("math { backend: \"cpu\" }\n", "E0306", 1, "needs a name");
  expect_error("math { lanes: 4 }\n", "E0306", 1, "is not a setting of `math`");
}

// --- the language -------------------------------------------------------------------------------

TEST(math, arithmetic_on_vectors_is_one_kernel) {
  const Run out = run_ok("let a = [1.0, 2.0, 3.0];\n"
                         "let b = [4.0, 5.0, 6.0];\n"
                         "let k = 2;\n"
                         "print(a + b * 2.0 - -a / 2.0, k * a, (a - b) * 0.5);\n"
                         "var v = a;\n"
                         "v += b;\n"
                         "v /= 2.0;\n"
                         "print(v);\n");
  CHECK_EQ(out.lines.size(), 2u);
  if (out.lines.size() != 2) return;
  CHECK_EQ(out.lines[0], std::string("[9.5, 13, 16.5] [2, 4, 6] [-1.5, -1.5, -1.5]"));
  CHECK_EQ(out.lines[1], std::string("[2.5, 3.5, 4.5]"));
}

TEST(math, a_vector_divided_by_a_number_divides_each_item) {
  // Each item divided (not multiplied by 1 / s, which can differ in the last digit).
  const Run out = run_ok("let x = [0.1, 0.7, 1.0, 3.0, 1e300];\n"
                         "let s = 3.0;\n"
                         "let y = x / s;\n"
                         "var same = true;\n"
                         "for i in 0 .. 5 { same = same && y[i] == x[i] / s; }\n"
                         "var w = x;\n"
                         "w /= s;\n"
                         "for i in 0 .. 5 { same = same && w[i] == x[i] / s; }\n"
                         "print(same);\n");
  CHECK_EQ(out.last(), std::string("true"));
}

TEST(math, a_size_error_is_reported_at_its_own_operation) {
  expect_error("let a = [1.0, 2.0];\nlet b = [1.0];\nprint(a * 2.0 +\n  (b - a));\n", "E0900", 4, "the two vectors have different sizes");
  expect_error("let a = [1.0, 2.0];\nprint(dot(a,\n  [1.0]));\n", "E0900", 2, "the two vectors have different sizes");
  expect_error("let m = [[1.0, 2.0], [3.0]];\nprint(matvec(m, [1.0, 1.0]));\n", "E0900", 2,
               "row 1 of the matrix has 1 items, the vector 2");
  expect_error("let m = [[1.0, 2.0]];\nprint(distances(m, [1.0]));\n", "E0900", 2, "row 0 of the matrix has 2 items, the point 1");
  expect_error("print(dots([[1.0, 2.0]], [[1.0]]));\n", "E0900", 1, "row 0 of the second matrix has 1 items, not 2");
}

TEST(math, matvec_dots_and_distances) {
  const Run out = run_ok("let m = [[1.0, 2.0], [3.0, 4.0], [5.0, 6.0]];\n"
                         "print(matvec(m, [1.0, -1.0]));\n"
                         "print(dots(m, [[1.0, 0.0], [0.0, 1.0]]));\n"
                         "print(distances(m, [1.0, 2.0]) == [0.0, sqrt(8.0), sqrt(32.0)]);\n"
                         "print(matvec([], [1.0]), dots([], m), dots(m, []));\n"
                         "print(norm([3.0, 4.0] * 2.0), dot([1.0, 2.0] + [1.0, 1.0], [2.0, 2.0]));\n");
  CHECK_EQ(out.lines.size(), 5u);
  if (out.lines.size() != 5) return;
  CHECK_EQ(out.lines[0], std::string("[-1, -1, -1]"));
  CHECK_EQ(out.lines[1], std::string("[[1, 2], [3, 4], [5, 6]]"));
  CHECK_EQ(out.lines[2], std::string("true"));
  CHECK_EQ(out.lines[3], std::string("[] [] [[], [], []]"));
  CHECK_EQ(out.lines[4], std::string("10 10"));
}

TEST(math, dot_and_norm_sum_in_the_order_of_the_kernels) {
  const std::vector<double> a = numbers(37, 5);
  const std::vector<double> b = numbers(37, 6);
  std::string va = "[";
  std::string vb = "[";
  for (std::size_t i = 0; i < a.size(); ++i) {
    va += (i == 0 ? "" : ", ") + float_text(a[i], 17);
    vb += (i == 0 ? "" : ", ") + float_text(b[i], 17);
  }
  va += "]";
  vb += "]";
  const Run out = run_ok("let a = " + va + ";\nlet b = " + vb + ";\nprint(str(dot(a, b), 17), str(norm(a), 17));\n");
  std::vector<double> products(a.size());
  std::vector<double> squares(a.size());
  for (std::size_t i = 0; i < a.size(); ++i) {
    products[i] = a[i] * b[i];
    squares[i] = a[i] * a[i];
  }
  CHECK_EQ(out.last(), float_text(sum_as_written(products), 17) + " " + float_text(std::sqrt(sum_as_written(squares)), 17));
}
