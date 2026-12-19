// Conforma - the QPU's circuit simulated on a level of the chain `gpu` (conforma/math.h).
//
// A kernel the simulation takes is a sum whose item is a product `X * Y`: `dot`, `norm`,
// `matvec`, `dots` and `distances` (`(P - Q) * (P - Q)`) all are. For each result (r, c):
//  - the items of X and of Y (vectors u and v) are maps, and |u|^2 and |v|^2 sums, run on the
//    level of `gpu`;
//  - <u|v> / (|u| |v|) is what a Hadamard test gives: an ancilla and a register of m qubits
//    (2^m >= the items); H on the ancilla; u / |u| amplitude-encoded on the register on the
//    ancilla's |0> branch and v / |v| on its |1> branch, each by a tree of RY rotations, level
//    j turning qubit j by an angle that the qubits before it choose (the encoding of
//    QuantumMachine::swap_kernel, controlled by the ancilla); H on the ancilla again; then
//    P(ancilla = 1) = (1 - <u|v> / (|u| |v|)) / 2. The state vector (2^(m+1) real
//    amplitudes: every gate here is real) is held on the CPU; each gate is applied to it as
//    two maps over its pairs of amplitudes, and the probability is a sum, all run on the level
//    of `gpu`. The angles are worked out on the CPU, as a QPU's compiler would;
//  - the result is |u| |v| times that; when X and Y are one description (`norm`, `distances`),
//    |u|^2 times the overlap of u with itself, which the circuit gives as exactly 1.
// Every kernel gives the same digits on every level of `gpu`, and the rest is the same code on
// the CPU, so every simulated level gives the same digits. Where X and Y are one description
// they are the CPU's. Otherwise they are the circuit's: the encoding goes through angles and
// back through their sines and cosines, so they differ from the CPU's sum by a few units in the
// last place (tests/test_math.cpp measures how many).
// A map, a sum of anything else, more than kItems items or kResults results is handed back.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <exception>
#include <vector>

#include "math_levels.hpp"

namespace conforma::math {

namespace {

constexpr std::size_t kItems = std::size_t{1} << 16;  // a register of 16 qubits
constexpr std::size_t kResults = 256;
constexpr double kHalf = 0.70710678118654752440;  // 1 / sqrt(2), the entries of H

/// Where the two values of the last operation of code[0, size) begin, when it is `op`:
/// [0, split) is the left value and [split, size - 1) the right one; 0 when it is not `op`.
std::size_t split_of(const std::uint8_t* code, std::size_t size, std::uint8_t op) {
  if (size < 3 || code[size - 1] != op) return 0;
  std::size_t depth = 0;
  std::size_t split = 0;
  for (std::size_t pc = 0; pc + 1 < size; ++pc) {
    const std::uint8_t at = code[pc];
    if (at == CONFORMA_MATH_INPUT || at == CONFORMA_MATH_SCALAR) {
      ++pc;
      ++depth;
    } else if (!one_value(at)) {  // an operation on two values; NEG, ABS ... ASIN take one
      --depth;
    }
    if (depth == 1) split = pc + 1;  // the left value ends here when the right one follows whole
  }
  return depth == 2 ? split : 0;
}

/// Runs kernels on the level of `gpu` the simulation was given.
class Device {
 public:
  explicit Device(GpuRun run) : run_(run) {}

  /// out[i] = the description `code` at item i, its inputs vectors of n items.
  bool map(const std::vector<std::uint8_t>& code, const std::vector<const double*>& inputs, const std::vector<double>& scalars,
           std::size_t n, double* out) const {
    std::vector<conforma_math_input> in;
    for (const double* p : inputs) in.push_back(conforma_math_input{CONFORMA_MATH_VECTOR, p, nullptr});
    const conforma_math_kernel k{CONFORMA_MATH_MAP, code.data(), code.size(), in.data(), in.size(), scalars.data(), scalars.size(),
                                 n,                 1,           1};
    return run_(k, out);
  }

  /// The sum of x[i] * x[i], i < n, in the order of math.h.
  bool squares(const double* x, std::size_t n, double* out) const {
    static const std::uint8_t code[] = {CONFORMA_MATH_INPUT, 0, CONFORMA_MATH_INPUT, 0, CONFORMA_MATH_MUL};
    const conforma_math_input in{CONFORMA_MATH_VECTOR, x, nullptr};
    const conforma_math_kernel k{CONFORMA_MATH_SUM, code, sizeof code, &in, 1, nullptr, 0, n, 1, 1};
    return run_(k, out);
  }

  /// A one-qubit gate [[a, b], [c, d]] on every pair (x0[j], x1[j]) of the state, its entries
  /// one per pair: x0' = a x0 + b x1, x1' = c x0 + d x1, as two maps.
  bool gate(const std::vector<double>& a, const std::vector<double>& b, const std::vector<double>& c, const std::vector<double>& d,
            std::vector<double>& x0, std::vector<double>& x1) const {
    static const std::vector<std::uint8_t> code = {CONFORMA_MATH_INPUT, 0, CONFORMA_MATH_INPUT, 2, CONFORMA_MATH_MUL,
                                                   CONFORMA_MATH_INPUT, 1, CONFORMA_MATH_INPUT, 3, CONFORMA_MATH_MUL,
                                                   CONFORMA_MATH_ADD};
    const std::size_t n = x0.size();
    std::vector<double> y0(n);
    std::vector<double> y1(n);
    if (!map(code, {a.data(), b.data(), x0.data(), x1.data()}, {}, n, y0.data())) return false;
    if (!map(code, {c.data(), d.data(), x0.data(), x1.data()}, {}, n, y1.data())) return false;
    x0.swap(y0);
    x1.swap(y1);
    return true;
  }

 private:
  GpuRun run_;
};

/// The angles of the RY tree that encodes `amps` (2^m of them, |amps| = 1) from |0...0>: on
/// level j, for each prefix p of the qubits before j, theta[j][p], as
/// QuantumMachine::prepare_real_amplitudes works them out.
std::vector<std::vector<double>> tree_angles(const std::vector<double>& amps, std::size_t m) {
  std::vector<std::vector<double>> theta(m);
  for (std::size_t j = 0; j < m; ++j) {
    const std::size_t block = std::size_t{1} << (m - j);
    const std::size_t half = block / 2;
    theta[j].assign(std::size_t{1} << j, 0.0);
    for (std::size_t p = 0; p < (std::size_t{1} << j); ++p) {
      const std::size_t base = p * block;
      if (j + 1 == m) {
        if (amps[base] == 0.0 && amps[base + 1] == 0.0) continue;
        theta[j][p] = 2.0 * std::atan2(amps[base + 1], amps[base]);
        continue;
      }
      double left = 0.0;
      double right = 0.0;
      for (std::size_t i = 0; i < half; ++i) {
        left += amps[base + i] * amps[base + i];
        right += amps[base + half + i] * amps[base + half + i];
      }
      if (left == 0.0 && right == 0.0) continue;
      theta[j][p] = 2.0 * std::atan2(std::sqrt(right), std::sqrt(left));
    }
  }
  return theta;
}

/// x / |x|, padded with zeros to 2^m items; |x|^2 is given.
std::vector<double> encoded(const std::vector<double>& x, double length2, std::size_t m) {
  std::vector<double> a(std::size_t{1} << m, 0.0);
  const double inv = 1.0 / std::sqrt(length2);
  for (std::size_t i = 0; i < x.size(); ++i) a[i] = x[i] * inv;
  return a;
}

/// <u|v> / (|u| |v|) from the Hadamard test, simulated: false when a kernel was handed back.
bool hadamard(const Device& gpu, const std::vector<double>& u, double uu, const std::vector<double>& v, double vv, double* cosine) {
  std::size_t m = 1;
  while ((std::size_t{1} << m) < u.size()) ++m;
  const std::size_t size = std::size_t{1} << m;  // amplitudes of the register; the ancilla doubles them
  const auto theta_u = tree_angles(encoded(u, uu, m), m);
  const auto theta_v = tree_angles(encoded(v, vv, m), m);
  // The state: psi[anc * size + x], qubit j of the register being bit (m - 1 - j) of x.
  std::vector<double> psi(2 * size, 0.0);
  psi[0] = 1.0;
  const std::vector<double> h(size, kHalf);
  const std::vector<double> minus_h(size, -kHalf);
  const auto ancilla_h = [&] {
    std::vector<double> x0(psi.begin(), psi.begin() + static_cast<std::ptrdiff_t>(size));
    std::vector<double> x1(psi.begin() + static_cast<std::ptrdiff_t>(size), psi.end());
    if (!gpu.gate(h, h, h, minus_h, x0, x1)) return false;
    std::copy(x0.begin(), x0.end(), psi.begin());
    std::copy(x1.begin(), x1.end(), psi.begin() + static_cast<std::ptrdiff_t>(size));
    return true;
  };
  if (!ancilla_h()) return false;
  // Level j of both trees at once: RY(theta) on qubit j, u's angle where the ancilla is 0 and
  // v's where it is 1 (the two trees act on parts of the state that do not meet).
  for (std::size_t j = 0; j < m; ++j) {
    const std::size_t bit = std::size_t{1} << (m - 1 - j);
    std::vector<std::size_t> at;  // the index of the first amplitude of each pair
    std::vector<double> cs;
    std::vector<double> sn;
    std::vector<double> minus_sn;
    for (std::size_t anc = 0; anc < 2; ++anc) {
      for (std::size_t x = 0; x < size; ++x) {
        if ((x & bit) != 0) continue;
        const double t = (anc == 0 ? theta_u : theta_v)[j][x >> (m - j)];
        at.push_back(anc * size + x);
        cs.push_back(std::cos(t / 2.0));
        sn.push_back(std::sin(t / 2.0));
        minus_sn.push_back(-sn.back());
      }
    }
    std::vector<double> x0(at.size());
    std::vector<double> x1(at.size());
    for (std::size_t p = 0; p < at.size(); ++p) {
      x0[p] = psi[at[p]];
      x1[p] = psi[at[p] + bit];
    }
    if (!gpu.gate(cs, minus_sn, sn, cs, x0, x1)) return false;
    for (std::size_t p = 0; p < at.size(); ++p) {
      psi[at[p]] = x0[p];
      psi[at[p] + bit] = x1[p];
    }
  }
  if (!ancilla_h()) return false;
  double p1 = 0.0;  // P(ancilla = 1): the sum of the squares of the ancilla's |1> half
  if (!gpu.squares(psi.data() + size, size, &p1)) return false;
  *cosine = std::max(-1.0, std::min(1.0, 1.0 - 2.0 * p1));
  return true;
}

}  // namespace

bool qpu_simulated_run(const conforma_math_kernel& k, double* out, GpuRun on_gpu) {
  // A map, an accurate sum (the circuit cannot promise its digits), an empty or too large sum
  // is handed back.
  if (k.shape == CONFORMA_MATH_MAP || accurate(k.shape) || k.n == 0 || k.n > kItems || k.rows * k.cols > kResults) return false;
  const std::size_t split = split_of(k.code, k.code_size, CONFORMA_MATH_MUL);
  if (split == 0) return false;
  const std::size_t y_end = k.code_size - 1;
  const bool same = y_end - split == split && std::equal(k.code, k.code + split, k.code + split);  // X * X
  const Device gpu(on_gpu);
  try {
    std::vector<double> u(k.n);
    std::vector<double> v(k.n);
    std::vector<conforma_math_input> inputs(k.inputs, k.inputs + k.n_inputs);
    const std::vector<double> scalars(k.scalars, k.scalars + k.n_scalars);
    // The items of code[begin, end) at (r, c), on the level of `gpu`.
    const auto items = [&](std::size_t begin, std::size_t end, std::size_t r, std::size_t c, std::vector<double>& to) {
      std::vector<const double*> in;
      for (const conforma_math_input& i : inputs) {
        in.push_back(i.axis == CONFORMA_MATH_VECTOR ? i.data : i.axis == CONFORMA_MATH_BY_ROW ? i.rows[r] : i.rows[c]);
      }
      const std::vector<std::uint8_t> code(k.code + begin, k.code + end);
      return gpu.map(code, in, scalars, k.n, to.data());
    };
    for (std::size_t r = 0; r < k.rows; ++r) {
      for (std::size_t c = 0; c < k.cols; ++c) {
        if (!items(0, split, r, c, u)) return false;
        if (!same && !items(split, y_end, r, c, v)) return false;
        const std::vector<double>& w = same ? u : v;
        double uu = 0.0;
        double vv = 0.0;
        if (!gpu.squares(u.data(), k.n, &uu)) return false;
        if (same) vv = uu;
        if (!same && !gpu.squares(w.data(), k.n, &vv)) return false;
        if (!std::isfinite(uu) || !std::isfinite(vv)) return false;  // infinities and NaNs: the CPU's digits
        double cosine = 0.0;  // a vector of zeros has no state: its inner product is 0
        if (uu > 0.0 && vv > 0.0 && !hadamard(gpu, u, uu, w, vv, &cosine)) return false;
        const double total = same ? uu * cosine : std::sqrt(uu) * std::sqrt(vv) * cosine;
        out[r * k.cols + c] = k.shape == CONFORMA_MATH_SUM_SQRT ? std::sqrt(total) : total;
      }
    }
  } catch (const std::exception&) {  // GCOVR_EXCL_LINE: reached only when the machine has no memory for the state
    return false;  // GCOVR_EXCL_LINE: no memory for the state: the CPU does it
  }
  return true;
}

}  // namespace conforma::math
