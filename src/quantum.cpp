#include "conforma/quantum.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>

namespace conforma::quantum {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr Complex kI{0.0, 1.0};
constexpr std::size_t kMaxStatevectorQubits = 26;
constexpr std::size_t kMaxDensityQubits = 12;
double clamp01(double x) noexcept { return x < 0.0 ? 0.0 : (x > 1.0 ? 1.0 : x); }
}  // namespace

// ---------------------------------------------------------------------------
// units
// ---------------------------------------------------------------------------
const char* unit_name(TimeUnit unit) noexcept {
  switch (unit) {
    case TimeUnit::ns: return "ns";
    case TimeUnit::us: return "us";
    case TimeUnit::ms: return "ms";
    case TimeUnit::s: return "s";
    case TimeUnit::dt: break;
  }
  return "dt";
}

bool parse_time_unit(std::string_view text, TimeUnit& unit) noexcept {
  if (text == "ns") unit = TimeUnit::ns;
  else if (text == "us") unit = TimeUnit::us;
  else if (text == "ms") unit = TimeUnit::ms;
  else if (text == "s") unit = TimeUnit::s;
  else if (text == "dt") unit = TimeUnit::dt;
  else return false;
  return true;
}

double Duration::seconds(double dt_seconds) const noexcept {
  switch (unit) {
    case TimeUnit::ns: return value * 1e-9;
    case TimeUnit::us: return value * 1e-6;
    case TimeUnit::ms: return value * 1e-3;
    case TimeUnit::s: return value;
    case TimeUnit::dt: break;
  }
  return value * dt_seconds;
}

// ---------------------------------------------------------------------------
// Matrix
// ---------------------------------------------------------------------------
Matrix::Matrix(std::size_t dim, std::initializer_list<Complex> row_major) : dim_(dim), a_(row_major) {
  if (a_.size() != dim * dim) throw std::invalid_argument("matrix initialiser has the wrong number of entries");
}

Matrix Matrix::identity(std::size_t dim) {
  Matrix m(dim);
  for (std::size_t i = 0; i < dim; ++i) m(i, i) = 1.0;
  return m;
}

Matrix Matrix::operator*(const Matrix& rhs) const {
  if (dim_ != rhs.dim_) throw std::invalid_argument("matrix dimensions differ");
  Matrix out(dim_);
  for (std::size_t r = 0; r < dim_; ++r) {
    for (std::size_t k = 0; k < dim_; ++k) {
      const Complex x = (*this)(r, k);
      if (x == Complex{}) continue;
      for (std::size_t c = 0; c < dim_; ++c) out(r, c) += x * rhs(k, c);
    }
  }
  return out;
}

Matrix Matrix::dagger() const {
  Matrix out(dim_);
  for (std::size_t r = 0; r < dim_; ++r) {
    for (std::size_t c = 0; c < dim_; ++c) out(c, r) = std::conj((*this)(r, c));
  }
  return out;
}

Matrix Matrix::conj() const {
  Matrix out(dim_);
  for (std::size_t i = 0; i < a_.size(); ++i) out.a_[i] = std::conj(a_[i]);
  return out;
}

double Matrix::distance(const Matrix& other) const noexcept {
  if (dim_ != other.dim_) return std::numeric_limits<double>::infinity();
  double worst = 0.0;
  for (std::size_t i = 0; i < a_.size(); ++i) worst = std::max(worst, std::abs(a_[i] - other.a_[i]));
  return worst;
}

double Matrix::distance_up_to_phase(const Matrix& other) const noexcept {
  if (dim_ != other.dim_) return std::numeric_limits<double>::infinity();
  Complex overlap{};
  for (std::size_t i = 0; i < a_.size(); ++i) overlap += std::conj(other.a_[i]) * a_[i];
  const double mag = std::abs(overlap);
  if (mag < 1e-300) return distance(other);
  const Complex phase = overlap / mag;
  double worst = 0.0;
  for (std::size_t i = 0; i < a_.size(); ++i) worst = std::max(worst, std::abs(a_[i] - phase * other.a_[i]));
  return worst;
}

bool Matrix::is_unitary(double tol) const { return (dagger() * (*this)).distance(identity(dim_)) <= tol; }

namespace {

/// Cyclic complex Jacobi iteration for a Hermitian matrix. On return `h` is
/// numerically diagonal and the columns of `v` are orthonormal eigenvectors.
bool jacobi_hermitian(Matrix& h, Matrix& v) {
  const std::size_t n = h.dim();
  v = Matrix::identity(n);
  for (int sweep = 0; sweep < 200; ++sweep) {
    double off = 0.0;
    double total = 0.0;
    for (std::size_t r = 0; r < n; ++r) {
      for (std::size_t c = 0; c < n; ++c) {
        const double m = std::norm(h(r, c));
        total += m;
        if (r != c) off += m;
      }
    }
    if (off <= 1e-30 * std::max(total, 1e-300)) return true;
    for (std::size_t p = 0; p + 1 < n; ++p) {
      for (std::size_t q = p + 1; q < n; ++q) {
        const Complex apq = h(p, q);
        const double beta = std::abs(apq);
        if (beta < 1e-300) continue;
        const Complex phase = apq / beta;  // e^{i phi}
        const double tau = (h(q, q).real() - h(p, p).real()) / (2.0 * beta);
        const double t = (tau >= 0.0 ? 1.0 : -1.0) / (std::fabs(tau) + std::sqrt(1.0 + tau * tau));
        const double c = 1.0 / std::sqrt(1.0 + t * t);
        const double s = t * c;
        // J = [[c, s], [-s e^{-i phi}, c e^{-i phi}]] on the (p, q) plane.
        const Complex jqp = -s * std::conj(phase);
        const Complex jqq = c * std::conj(phase);
        for (std::size_t i = 0; i < n; ++i) {  // h <- h J, v <- v J
          const Complex hp = h(i, p);
          const Complex hq = h(i, q);
          h(i, p) = c * hp + jqp * hq;
          h(i, q) = s * hp + jqq * hq;
          const Complex vp = v(i, p);
          const Complex vq = v(i, q);
          v(i, p) = c * vp + jqp * vq;
          v(i, q) = s * vp + jqq * vq;
        }
        for (std::size_t j = 0; j < n; ++j) {  // h <- J^dagger h
          const Complex hp = h(p, j);
          const Complex hq = h(q, j);
          h(p, j) = c * hp + std::conj(jqp) * hq;
          h(q, j) = s * hp + std::conj(jqq) * hq;
        }
      }
    }
  }
  return false;
}

}  // namespace

bool eigen_unitary(const Matrix& u, std::vector<Complex>& values, Matrix& vectors) {
  const std::size_t n = u.dim();
  const Matrix ud = u.dagger();
  // u = A + iB with commuting Hermitian A, B. A generic real combination
  // cos(t) A + sin(t) B has the same eigenvectors as u unless two distinct
  // eigenvalues of u happen to map to the same real number; then another
  // angle t is tried.
  for (const double t : {0.7391, 1.9173, 2.6457, 0.1234, 3.0001}) {
    Matrix h(n);
    for (std::size_t r = 0; r < n; ++r) {
      for (std::size_t c = 0; c < n; ++c) {
        const Complex herm = 0.5 * (u(r, c) + ud(r, c));
        const Complex anti = (u(r, c) - ud(r, c)) / (2.0 * kI);
        h(r, c) = std::cos(t) * herm + std::sin(t) * anti;
      }
    }
    Matrix v;
    if (!jacobi_hermitian(h, v)) continue;
    std::vector<Complex> lambda(n);
    const Matrix uv = u * v;
    double residual = 0.0;
    for (std::size_t j = 0; j < n; ++j) {
      Complex rayleigh{};
      for (std::size_t r = 0; r < n; ++r) rayleigh += std::conj(v(r, j)) * uv(r, j);
      lambda[j] = rayleigh;
      for (std::size_t r = 0; r < n; ++r) residual = std::max(residual, std::abs(uv(r, j) - rayleigh * v(r, j)));
    }
    if (residual < 1e-8) {
      values = std::move(lambda);
      vectors = std::move(v);
      return true;
    }
  }
  return false;
}

Matrix matrix_power(const Matrix& u, double k) {
  const double rounded = std::round(k);
  if (std::fabs(k - rounded) < 1e-12 && std::fabs(rounded) <= 1e6) {
    // Integer power: repeated multiplication (square and multiply).
    Matrix base = rounded < 0.0 ? u.dagger() : u;
    auto n = static_cast<std::uint64_t>(std::fabs(rounded));
    Matrix result = Matrix::identity(u.dim());
    while (n > 0) {
      if ((n & 1u) != 0) result = result * base;
      n >>= 1;
      if (n > 0) base = base * base;
    }
    return result;
  }
  std::vector<Complex> values;
  Matrix v;
  if (!eigen_unitary(u, values, v)) {
    throw std::runtime_error("pow: eigendecomposition failed (the matrix is not unitary?)");
  }
  const std::size_t n = u.dim();
  Matrix scaled(n);  // V * diag(lambda^k)
  for (std::size_t j = 0; j < n; ++j) {
    double arg = std::arg(values[j]);
    if (arg < -kPi + 1e-9) arg += 2.0 * kPi;  // principal branch (-pi, pi]
    const Complex powered = std::polar(std::pow(std::abs(values[j]), k), k * arg);
    for (std::size_t r = 0; r < n; ++r) scaled(r, j) = v(r, j) * powered;
  }
  return scaled * v.dagger();
}

Matrix controlled(const Matrix& u, const std::vector<bool>& polarities) {
  const std::size_t nc = polarities.size();
  const std::size_t inner = u.dim();
  Matrix out = Matrix::identity(inner << nc);
  std::size_t pattern = 0;
  for (std::size_t i = 0; i < nc; ++i) {
    if (polarities[i]) pattern |= std::size_t{1} << (nc - 1 - i);
  }
  const std::size_t base = pattern * inner;
  for (std::size_t r = 0; r < inner; ++r) {
    for (std::size_t c = 0; c < inner; ++c) out(base + r, base + c) = u(r, c);
  }
  return out;
}

// ---------------------------------------------------------------------------
// native gates
// ---------------------------------------------------------------------------
std::string canonical_gate_name(std::string_view name) {
  if (name == "cnot") return "cx";
  if (name == "toffoli") return "ccx";
  return std::string(name);
}

const std::vector<BuiltinInfo>& builtin_gates() noexcept {
  static const std::vector<BuiltinInfo> table = {
      {"h", 0, 1},  {"x", 0, 1},  {"y", 0, 1},  {"z", 0, 1},      {"s", 0, 1},  {"sdg", 0, 1}, {"t", 0, 1},
      {"tdg", 0, 1}, {"id", 0, 1}, {"rx", 1, 1}, {"ry", 1, 1},     {"rz", 1, 1}, {"p", 1, 1},   {"u", 3, 1},
      {"gphase", 1, 0}, {"cx", 0, 2}, {"cz", 0, 2}, {"swap", 0, 2}, {"iswap", 0, 2}, {"ccx", 0, 3},
  };
  return table;
}

const BuiltinInfo* find_builtin(std::string_view canonical_name) noexcept {
  for (const auto& info : builtin_gates()) {
    if (canonical_name == info.name) return &info;
  }
  return nullptr;
}

std::optional<Matrix> builtin_gate(std::string_view name, std::span<const double> params) {
  const BuiltinInfo* info = find_builtin(name);
  if (info == nullptr || static_cast<std::size_t>(info->nparams) != params.size()) return std::nullopt;
  const double r = 0.70710678118654752440;
  if (name == "h") return Matrix(2, {r, r, r, -r});
  if (name == "x") return Matrix(2, {0.0, 1.0, 1.0, 0.0});
  if (name == "y") return Matrix(2, {0.0, -kI, kI, 0.0});
  if (name == "z") return Matrix(2, {1.0, 0.0, 0.0, -1.0});
  if (name == "s") return Matrix(2, {1.0, 0.0, 0.0, kI});
  if (name == "sdg") return Matrix(2, {1.0, 0.0, 0.0, -kI});
  if (name == "t") return Matrix(2, {1.0, 0.0, 0.0, std::polar(1.0, kPi / 4)});
  if (name == "tdg") return Matrix(2, {1.0, 0.0, 0.0, std::polar(1.0, -kPi / 4)});
  if (name == "id") return Matrix::identity(2);
  if (name == "rx") {
    const double c = std::cos(params[0] / 2);
    const double s = std::sin(params[0] / 2);
    return Matrix(2, {c, -kI * s, -kI * s, c});
  }
  if (name == "ry") {
    const double c = std::cos(params[0] / 2);
    const double s = std::sin(params[0] / 2);
    return Matrix(2, {c, -s, s, c});
  }
  if (name == "rz") return Matrix(2, {std::polar(1.0, -params[0] / 2), 0.0, 0.0, std::polar(1.0, params[0] / 2)});
  if (name == "p") return Matrix(2, {1.0, 0.0, 0.0, std::polar(1.0, params[0])});
  if (name == "u") {
    const double c = std::cos(params[0] / 2);
    const double s = std::sin(params[0] / 2);
    return Matrix(2, {c, -std::polar(1.0, params[2]) * s, std::polar(1.0, params[1]) * s,
                      std::polar(1.0, params[1] + params[2]) * c});
  }
  if (name == "gphase") return Matrix(1, {std::polar(1.0, params[0])});
  if (name == "cx") {
    return Matrix(4, {1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 0.0});
  }
  if (name == "cz") {
    return Matrix(4, {1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, -1.0});
  }
  if (name == "swap") {
    return Matrix(4, {1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0});
  }
  if (name == "iswap") {
    return Matrix(4, {1.0, 0.0, 0.0, 0.0, 0.0, 0.0, kI, 0.0, 0.0, kI, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0});
  }
  // Every other name of the table (builtin_gates) has its matrix above: the last is ccx.
  assert(name == "ccx");
  Matrix m = Matrix::identity(8);
  m(6, 6) = 0.0;
  m(7, 7) = 0.0;
  m(6, 7) = 1.0;
  m(7, 6) = 1.0;
  return m;
}

// ---------------------------------------------------------------------------
// GateTable
// ---------------------------------------------------------------------------
void GateTable::define(GateDef def) {
  if (find_builtin(canonical_gate_name(def.name)) != nullptr) {
    throw std::invalid_argument("gate '" + def.name + "' is a native gate and cannot be redefined");
  }
  if (gates_.count(def.name) != 0) throw std::invalid_argument("gate '" + def.name + "' is already defined");
  std::string key = def.name;
  gates_.emplace(std::move(key), std::move(def));
}

const GateDef* GateTable::find(std::string_view name) const noexcept {
  const auto it = gates_.find(name);
  return it == gates_.end() ? nullptr : &it->second;
}

void GateTable::calibrate(std::string name, Calibration calibration) {
  cals_[canonical_gate_name(name)] = std::move(calibration);
}

const Calibration* GateTable::calibration(std::string_view name) const noexcept {
  const auto it = cals_.find(name);
  return it == cals_.end() ? nullptr : &it->second;
}

// ---------------------------------------------------------------------------
// state kernels
// ---------------------------------------------------------------------------
namespace {

/// Applies u to the amplitudes: `bits` are the bit positions of u's operands
/// (bits[0] = most significant local bit); only basis states with
/// (index & cmask) == cval are touched.
void apply_matrix(std::vector<Complex>& amp, const Matrix& u, std::span<const std::uint32_t> bits,
                  std::uint64_t cmask, std::uint64_t cval) {
  const std::size_t size = amp.size();
  const std::size_t k = bits.size();
  if (k == 0) {
    const Complex phase = u(0, 0);
    for (std::size_t i = 0; i < size; ++i) {
      if ((i & cmask) == cval) amp[i] *= phase;
    }
    return;
  }
  if (k == 1) {
    const std::size_t bit = std::size_t{1} << bits[0];
    const Complex u00 = u(0, 0);
    const Complex u01 = u(0, 1);
    const Complex u10 = u(1, 0);
    const Complex u11 = u(1, 1);
    for (std::size_t i = 0; i < size; ++i) {
      if ((i & bit) != 0 || (i & cmask) != cval) continue;
      const Complex a0 = amp[i];
      const Complex a1 = amp[i | bit];
      amp[i] = u00 * a0 + u01 * a1;
      amp[i | bit] = u10 * a0 + u11 * a1;
    }
    return;
  }
  const std::size_t dim = std::size_t{1} << k;
  std::vector<std::size_t> offset(dim, 0);
  std::size_t tmask = 0;
  for (std::size_t m = 0; m < k; ++m) tmask |= std::size_t{1} << bits[m];
  for (std::size_t j = 0; j < dim; ++j) {
    for (std::size_t m = 0; m < k; ++m) {
      if (((j >> (k - 1 - m)) & 1u) != 0) offset[j] |= std::size_t{1} << bits[m];
    }
  }
  std::vector<Complex> in(dim);
  for (std::size_t i = 0; i < size; ++i) {
    if ((i & tmask) != 0 || (i & cmask) != cval) continue;
    for (std::size_t j = 0; j < dim; ++j) in[j] = amp[i | offset[j]];
    for (std::size_t r = 0; r < dim; ++r) {
      Complex sum{};
      for (std::size_t c = 0; c < dim; ++c) sum += u(r, c) * in[c];
      amp[i | offset[r]] = sum;
    }
  }
}

void control_masks(std::span<const Control> controls, std::size_t shift, std::uint64_t& mask, std::uint64_t& value) {
  mask = 0;
  value = 0;
  for (const Control& c : controls) {
    const std::uint64_t bit = std::uint64_t{1} << (c.qubit + shift);
    mask |= bit;
    if (c.positive) value |= bit;
  }
}

Matrix pauli_matrix(char p) {
  switch (p) {
    case 'I': return Matrix::identity(2);
    case 'X': return Matrix(2, {0.0, 1.0, 1.0, 0.0});
    case 'Y': return Matrix(2, {0.0, -kI, kI, 0.0});
    case 'Z': return Matrix(2, {1.0, 0.0, 0.0, -1.0});
    default: throw std::invalid_argument(std::string("unknown Pauli '") + p + "' (use I, X, Y, Z)");
  }
}

template <class T>
void put(std::string& out, const T& value) {
  out.append(reinterpret_cast<const char*>(&value), sizeof(T));
}

template <class T>
T take(std::string_view& in) {
  if (in.size() < sizeof(T)) throw std::runtime_error("truncated quantum snapshot");
  T value;
  std::memcpy(&value, in.data(), sizeof(T));
  in.remove_prefix(sizeof(T));
  return value;
}

std::string save_amplitudes(std::size_t n, const std::vector<Complex>& data) {
  std::string out;
  put(out, static_cast<std::uint64_t>(n));
  put(out, static_cast<std::uint64_t>(data.size()));
  for (const Complex& c : data) {
    put(out, c.real());
    put(out, c.imag());
  }
  return out;
}

void load_amplitudes(std::string_view bytes, std::size_t& n, std::vector<Complex>& data, bool density) {
  const auto qubits = take<std::uint64_t>(bytes);
  const auto count = take<std::uint64_t>(bytes);
  const std::uint64_t expected = std::uint64_t{1} << (density ? 2 * qubits : qubits);
  if (qubits > kMaxStatevectorQubits || count != expected) throw std::runtime_error("corrupt quantum snapshot");
  std::vector<Complex> loaded(count);
  for (auto& c : loaded) {
    const double re = take<double>(bytes);
    const double im = take<double>(bytes);
    c = Complex{re, im};
  }
  n = qubits;
  data = std::move(loaded);
}

}  // namespace

// --- statevector -----------------------------------------------------------------
void StatevectorBackend::grow(std::size_t n) {
  if (n_ + n > kMaxStatevectorQubits) throw std::runtime_error("statevector backend: too many qubits");
  n_ += n;
  amp_.resize(std::size_t{1} << n_, Complex{});
}

void StatevectorBackend::apply(const Matrix& u, std::span<const std::uint32_t> targets,
                               std::span<const Control> controls) {
  std::uint64_t mask = 0;
  std::uint64_t value = 0;
  control_masks(controls, 0, mask, value);
  apply_matrix(amp_, u, targets, mask, value);
}

double StatevectorBackend::prob_one(std::uint32_t q) const {
  const std::size_t bit = std::size_t{1} << q;
  double p = 0.0;
  for (std::size_t i = 0; i < amp_.size(); ++i) {
    if ((i & bit) != 0) p += std::norm(amp_[i]);
  }
  return p;
}

void StatevectorBackend::collapse(std::uint32_t q, int outcome) {
  const std::size_t bit = std::size_t{1} << q;
  const double p1 = prob_one(q);
  const double p = outcome != 0 ? p1 : 1.0 - p1;
  if (!(p > 0.0)) throw std::runtime_error("collapse onto an outcome of probability zero");
  const double scale = 1.0 / std::sqrt(p);
  for (std::size_t i = 0; i < amp_.size(); ++i) {
    if (((i & bit) != 0) == (outcome != 0)) {
      amp_[i] *= scale;
    } else {
      amp_[i] = Complex{};
    }
  }
}

void StatevectorBackend::apply_kraus(std::span<const Matrix> ops, std::uint32_t q) {
  (void)ops;
  (void)q;
  throw std::runtime_error("noise channels need the density-matrix backend (the statevector backend is pure-state only)");
}

double StatevectorBackend::expect_pauli(std::string_view paulis, std::span<const std::uint32_t> qubits) const {
  std::vector<Complex> transformed = amp_;
  for (std::size_t i = 0; i < paulis.size(); ++i) {
    if (paulis[i] == 'I') continue;
    const std::uint32_t bit[1] = {qubits[i]};
    apply_matrix(transformed, pauli_matrix(paulis[i]), bit, 0, 0);
  }
  Complex sum{};
  for (std::size_t i = 0; i < amp_.size(); ++i) sum += std::conj(amp_[i]) * transformed[i];
  return sum.real();
}

std::string StatevectorBackend::save() const { return save_amplitudes(n_, amp_); }
void StatevectorBackend::load(std::string_view bytes) { load_amplitudes(bytes, n_, amp_, false); }

// --- density matrix ----------------------------------------------------------------
void DensityMatrixBackend::grow(std::size_t n) {
  if (n_ + n > kMaxDensityQubits) throw std::runtime_error("density-matrix backend: too many qubits");
  const std::size_t old_n = n_;
  const std::size_t new_n = n_ + n;
  std::vector<Complex> grown(std::size_t{1} << (2 * new_n), Complex{});
  const std::size_t old_dim = std::size_t{1} << old_n;
  for (std::size_t c = 0; c < old_dim; ++c) {
    for (std::size_t r = 0; r < old_dim; ++r) grown[r | (c << new_n)] = rho_[r | (c << old_n)];
  }
  rho_ = std::move(grown);
  n_ = new_n;
}

void DensityMatrixBackend::apply(const Matrix& u, std::span<const std::uint32_t> targets,
                                 std::span<const Control> controls) {
  // rho -> U rho U^dagger: U on the row index, conj(U) on the column index.
  std::uint64_t mask = 0;
  std::uint64_t value = 0;
  control_masks(controls, 0, mask, value);
  apply_matrix(rho_, u, targets, mask, value);
  std::vector<std::uint32_t> shifted(targets.begin(), targets.end());
  for (auto& b : shifted) b += static_cast<std::uint32_t>(n_);
  control_masks(controls, n_, mask, value);
  apply_matrix(rho_, u.conj(), shifted, mask, value);
}

double DensityMatrixBackend::prob_one(std::uint32_t q) const {
  const std::size_t dim = std::size_t{1} << n_;
  const std::size_t bit = std::size_t{1} << q;
  double p = 0.0;
  for (std::size_t r = 0; r < dim; ++r) {
    if ((r & bit) != 0) p += rho_[r | (r << n_)].real();
  }
  return p;
}

void DensityMatrixBackend::collapse(std::uint32_t q, int outcome) {
  const std::size_t dim = std::size_t{1} << n_;
  const std::size_t bit = std::size_t{1} << q;
  const double p1 = prob_one(q);
  const double p = outcome != 0 ? p1 : 1.0 - p1;
  if (!(p > 0.0)) throw std::runtime_error("collapse onto an outcome of probability zero");
  const double scale = 1.0 / p;
  for (std::size_t c = 0; c < dim; ++c) {
    for (std::size_t r = 0; r < dim; ++r) {
      Complex& e = rho_[r | (c << n_)];
      if ((((r & bit) != 0) == (outcome != 0)) && (((c & bit) != 0) == (outcome != 0))) {
        e *= scale;
      } else {
        e = Complex{};
      }
    }
  }
}

void DensityMatrixBackend::apply_kraus(std::span<const Matrix> ops, std::uint32_t q) {
  std::vector<Complex> sum(rho_.size(), Complex{});
  const std::uint32_t row_bit[1] = {q};
  const std::uint32_t col_bit[1] = {q + static_cast<std::uint32_t>(n_)};
  for (const Matrix& k : ops) {
    std::vector<Complex> term = rho_;
    apply_matrix(term, k, row_bit, 0, 0);
    apply_matrix(term, k.conj(), col_bit, 0, 0);
    for (std::size_t i = 0; i < sum.size(); ++i) sum[i] += term[i];
  }
  rho_ = std::move(sum);
}

double DensityMatrixBackend::expect_pauli(std::string_view paulis, std::span<const std::uint32_t> qubits) const {
  std::vector<Complex> transformed = rho_;  // P rho
  for (std::size_t i = 0; i < paulis.size(); ++i) {
    if (paulis[i] == 'I') continue;
    const std::uint32_t bit[1] = {qubits[i]};
    apply_matrix(transformed, pauli_matrix(paulis[i]), bit, 0, 0);
  }
  const std::size_t dim = std::size_t{1} << n_;
  Complex trace{};
  for (std::size_t r = 0; r < dim; ++r) trace += transformed[r | (r << n_)];
  return trace.real();
}

double DensityMatrixBackend::purity() const noexcept {
  double sum = 0.0;
  for (const Complex& e : rho_) sum += std::norm(e);  // Tr(rho^2) = sum |rho_ij|^2 for Hermitian rho
  return sum;
}

std::string DensityMatrixBackend::save() const { return save_amplitudes(n_, rho_); }
void DensityMatrixBackend::load(std::string_view bytes) { load_amplitudes(bytes, n_, rho_, true); }

// ---------------------------------------------------------------------------
// modifier expansion
// ---------------------------------------------------------------------------
namespace {

struct Sink {
  virtual ~Sink() = default;
  virtual void apply(const Matrix& u, std::span<const std::uint32_t> targets, std::span<const Control> controls) = 0;
};

/// A sink that also plays calibrations (a machine's backend); a unitary ignores them.
struct CalibratedSink : Sink {
  virtual void begin_calibrated(const std::string& name, std::span<const std::uint32_t> qubits,
                                const Calibration& cal) = 0;
  virtual void end_calibrated(const std::string& name, std::span<const std::uint32_t> qubits,
                              const Calibration& cal) = 0;
};

/// Accumulates the unitary of an operation over n local operands
/// (operand i is bit n-1-i of the matrix index).
struct MatrixSink final : Sink {
  explicit MatrixSink(std::size_t n) : n_(n), columns_(std::size_t{1} << n) {
    for (std::size_t c = 0; c < columns_.size(); ++c) {
      columns_[c].assign(columns_.size(), Complex{});
      columns_[c][c] = 1.0;
    }
  }
  void apply(const Matrix& u, std::span<const std::uint32_t> targets, std::span<const Control> controls) override {
    std::vector<std::uint32_t> bits;
    for (const std::uint32_t t : targets) bits.push_back(static_cast<std::uint32_t>(n_ - 1 - t));
    std::uint64_t mask = 0;
    std::uint64_t value = 0;
    for (const Control& c : controls) {
      const std::uint64_t bit = std::uint64_t{1} << (n_ - 1 - c.qubit);
      mask |= bit;
      if (c.positive) value |= bit;
    }
    for (auto& column : columns_) apply_matrix(column, u, bits, mask, value);
  }
  Matrix result() const {
    Matrix m(columns_.size());
    for (std::size_t c = 0; c < columns_.size(); ++c) {
      for (std::size_t r = 0; r < columns_.size(); ++r) m(r, c) = columns_[c][r];
    }
    return m;
  }

 private:
  std::size_t n_;
  std::vector<std::vector<Complex>> columns_;
};

struct Expander {
  const GateTable* table;
  Sink* sink;
  CalibratedSink* calibrated = nullptr;  ///< the same sink when it plays calibrations, else null

  void run_body(const GateDef& def, std::span<const double> args, std::span<const std::uint32_t> qubits,
                const std::vector<Control>& controls, bool inverse, bool allow_cal, int depth) const {
    const std::size_t count = def.body.size();
    for (std::size_t step = 0; step < count; ++step) {
      // inv @ reverses the order of the body and inverts every operation.
      const GateBodyOp& op = def.body[inverse ? count - 1 - step : step];
      std::vector<double> params;
      for (const ParamExpr& p : op.params) params.push_back(p.eval(args));
      std::vector<Modifier> mods;
      for (const BodyModifier& bm : op.mods) {
        Modifier m;
        m.kind = bm.kind;
        m.n = bm.n;
        m.k = (bm.kind == Modifier::Kind::Pow && bm.k.eval) ? bm.k.eval(args) : 1.0;
        mods.push_back(m);
      }
      std::vector<std::uint32_t> mapped;
      for (const std::uint32_t local : op.qubits) {
        if (local >= qubits.size()) throw std::invalid_argument("gate '" + def.name + "': operand index out of range");
        mapped.push_back(qubits[local]);
      }
      expand(op.name, params, mods, mapped, controls, inverse, allow_cal, depth + 1);
    }
  }

  void expand(std::string_view name, std::span<const double> params, std::span<const Modifier> mods,
              std::span<const std::uint32_t> qubits, std::vector<Control> controls, bool inverse, bool allow_cal,
              int depth) const {
    if (depth > 64) throw std::runtime_error("gate expansion is nested too deeply (recursive gate?)");
    if (!mods.empty()) {
      const Modifier& m = mods.front();
      const auto rest = mods.subspan(1);
      switch (m.kind) {
        case Modifier::Kind::Ctrl:
        case Modifier::Kind::NegCtrl: {
          if (qubits.size() < m.n) throw std::invalid_argument("not enough operands for the control modifier");
          for (std::uint32_t i = 0; i < m.n; ++i) {
            controls.push_back(Control{qubits[i], m.kind == Modifier::Kind::Ctrl});
          }
          expand(name, params, rest, qubits.subspan(m.n), std::move(controls), inverse, false, depth + 1);
          return;
        }
        case Modifier::Kind::Inv:
          expand(name, params, rest, qubits, std::move(controls), !inverse, false, depth + 1);
          return;
        case Modifier::Kind::Pow: {
          const double rounded = std::round(m.k);
          if (std::fabs(m.k - rounded) < 1e-12 && std::fabs(rounded) <= 4096.0) {
            // Integer power: repeated application (of the inverse when negative).
            const bool inv = inverse != (rounded < 0.0);
            const auto times = static_cast<std::uint32_t>(std::fabs(rounded));
            for (std::uint32_t i = 0; i < times; ++i) expand(name, params, rest, qubits, controls, inv, false, depth + 1);
            return;
          }
          // Fractional power: spectral power of the inner unitary.
          Matrix inner = gate_unitary(table, name, params, rest, qubits.size());
          Matrix powered = matrix_power(inner, m.k);
          if (inverse) powered = powered.dagger();
          sink->apply(powered, qubits, controls);
          return;
        }
      }
    }
    const std::string canon = canonical_gate_name(name);
    const Calibration* cal =
        (allow_cal && calibrated != nullptr && table != nullptr) ? table->calibration(canon) : nullptr;
    if (cal != nullptr) calibrated->begin_calibrated(canon, qubits, *cal);
    if (cal != nullptr && cal->body.has_value()) {
      if (cal->body->arity() != qubits.size() || cal->body->nparams() != params.size()) {
        throw std::invalid_argument("defcal '" + canon + "': operand or parameter count mismatch");
      }
      run_body(*cal->body, params, qubits, controls, inverse, false, depth);
    } else if (const BuiltinInfo* info = find_builtin(canon)) {
      if (static_cast<std::size_t>(info->arity) != qubits.size()) {
        throw std::invalid_argument("gate '" + canon + "' expects " + std::to_string(info->arity) +
                                    " qubit operand(s) after the controls, got " + std::to_string(qubits.size()));
      }
      std::optional<Matrix> u = builtin_gate(canon, params);
      if (!u) {
        throw std::invalid_argument("gate '" + canon + "' expects " + std::to_string(info->nparams) +
                                    " parameter(s), got " + std::to_string(params.size()));
      }
      sink->apply(inverse ? u->dagger() : *u, qubits, controls);
    } else {
      const GateDef* def = table != nullptr ? table->find(canon) : nullptr;
      if (def == nullptr) throw std::invalid_argument("unknown gate '" + canon + "'");
      if (def->arity() != qubits.size() || def->nparams() != params.size()) {
        throw std::invalid_argument("gate '" + canon + "' expects " + std::to_string(def->nparams()) +
                                    " parameter(s) and " + std::to_string(def->arity()) + " qubit operand(s)");
      }
      run_body(*def, params, qubits, controls, inverse, allow_cal && cal == nullptr, depth);
    }
    if (cal != nullptr) calibrated->end_calibrated(canon, qubits, *cal);
  }
};

double duration_rec(const GateTable* table, const TimingModel& timing, std::string_view name, std::size_t n_ctrl,
                    std::size_t n_operands, int depth) {
  if (depth > 64) throw std::runtime_error("gate duration: nesting too deep (recursive gate?)");
  const std::string canon = canonical_gate_name(name);
  if (table != nullptr && n_ctrl == 0) {
    const Calibration* cal = table->calibration(canon);
    if (cal != nullptr && cal->duration >= 0.0) return cal->duration;
  }
  if (find_builtin(canon) != nullptr) return timing.for_arity(n_operands);
  const GateDef* def = table != nullptr ? table->find(canon) : nullptr;
  if (def == nullptr) throw std::invalid_argument("unknown gate '" + canon + "'");
  // As-soon-as-possible schedule of the body. Outer controls take part in
  // every body operation, so they behave like one extra shared line.
  std::vector<double> cursor(def->arity(), 0.0);
  double control_cursor = 0.0;
  for (const GateBodyOp& op : def->body) {
    std::size_t own_ctrl = 0;
    for (const BodyModifier& m : op.mods) {
      if (m.kind == Modifier::Kind::Ctrl || m.kind == Modifier::Kind::NegCtrl) own_ctrl += m.n;
    }
    const double d = duration_rec(table, timing, op.name, own_ctrl + n_ctrl, op.qubits.size() + n_ctrl, depth + 1);
    double start = n_ctrl > 0 ? control_cursor : 0.0;
    for (const std::uint32_t q : op.qubits) start = std::max(start, cursor.at(q));
    for (const std::uint32_t q : op.qubits) cursor.at(q) = start + d;
    if (n_ctrl > 0) control_cursor = start + d;
  }
  double end = control_cursor;
  for (const double c : cursor) end = std::max(end, c);
  return end;
}

std::string describe_gate(std::string_view name, std::span<const double> params, std::span<const Modifier> mods) {
  std::string out;
  for (const Modifier& m : mods) out += qasm::modifier_prefix(m.kind, m.n, qasm::number(m.k));
  out += std::string(name);
  if (!params.empty()) {
    out += "(";
    for (std::size_t i = 0; i < params.size(); ++i) out += (i > 0 ? ", " : "") + format_double(params[i], 9);
    out += ")";
  }
  return out;
}

}  // namespace

Matrix gate_unitary(const GateTable* table, std::string_view name, std::span<const double> params,
                    std::span<const Modifier> mods, std::size_t n_operands) {
  if (n_operands > 10) throw std::invalid_argument("gate_unitary: too many operands for a dense matrix");
  MatrixSink sink(n_operands);
  std::vector<std::uint32_t> operands(n_operands);
  for (std::size_t i = 0; i < n_operands; ++i) operands[i] = static_cast<std::uint32_t>(i);
  const Expander expander{table, &sink};
  expander.expand(name, params, mods, operands, {}, false, false, 0);
  return sink.result();
}

double TimingModel::for_arity(std::size_t n) const noexcept {
  if (n == 0) return 0.0;
  if (n == 1) return gate_1q;
  if (n == 2) return gate_2q;
  return gate_3q;
}

std::size_t control_count(std::span<const Modifier> mods) noexcept {
  std::size_t n = 0;
  for (const Modifier& m : mods) {
    if (m.kind == Modifier::Kind::Ctrl || m.kind == Modifier::Kind::NegCtrl) n += m.n;
  }
  return n;
}

double gate_duration(const GateTable* table, const TimingModel& timing, std::string_view name, std::size_t n_ctrl,
                     std::size_t n_operands) {
  return duration_rec(table, timing, name, n_ctrl, n_operands, 0);
}

std::vector<Matrix> kraus_operators(std::string_view name, double p) {
  if (!(p >= 0.0 && p <= 1.0)) throw std::invalid_argument("channel parameter must lie in [0, 1]");
  if (name == "depolarizing") {
    const double a = std::sqrt(1.0 - p);
    const double b = std::sqrt(p / 3.0);
    return {Matrix(2, {a, 0.0, 0.0, a}), Matrix(2, {0.0, b, b, 0.0}), Matrix(2, {0.0, -kI * b, kI * b, 0.0}),
            Matrix(2, {b, 0.0, 0.0, -b})};
  }
  if (name == "amplitude_damping") {
    return {Matrix(2, {1.0, 0.0, 0.0, std::sqrt(1.0 - p)}), Matrix(2, {0.0, std::sqrt(p), 0.0, 0.0})};
  }
  if (name == "phase_damping") {
    return {Matrix(2, {1.0, 0.0, 0.0, std::sqrt(1.0 - p)}), Matrix(2, {0.0, 0.0, 0.0, std::sqrt(p)})};
  }
  throw std::invalid_argument("unknown noise channel '" + std::string(name) + "'");
}

// ---------------------------------------------------------------------------
// QuantumMachine
// ---------------------------------------------------------------------------
struct QuantumMachine::BackendSink final : CalibratedSink {
  explicit BackendSink(QuantumMachine* machine) : m(machine) {}
  void apply(const Matrix& u, std::span<const std::uint32_t> targets, std::span<const Control> controls) override {
    m->backend_->apply(u, targets, controls);
  }
  void begin_calibrated(const std::string& name, std::span<const std::uint32_t> qubits,
                        const Calibration& cal) override {
    if (!m->pulse_hook_) return;
    double t0 = 0.0;
    for (const std::uint32_t q : qubits) t0 = std::max(t0, m->time_[q]);
    const double duration = cal.duration >= 0.0 ? cal.duration : m->config_.timing.for_arity(qubits.size());
    m->pulse_hook_(name, qubits, t0, duration);
  }
  void end_calibrated(const std::string&, std::span<const std::uint32_t> qubits, const Calibration& cal) override {
    for (const std::uint32_t q : qubits) {
      if (cal.depolarizing > 0.0) m->apply_channel_checked("depolarizing", cal.depolarizing, q);
      if (cal.amplitude_damping > 0.0) m->apply_channel_checked("amplitude_damping", cal.amplitude_damping, q);
      if (cal.phase_damping > 0.0) m->apply_channel_checked("phase_damping", cal.phase_damping, q);
    }
  }
  QuantumMachine* m;
};

QuantumMachine::QuantumMachine(MachineConfig config, std::shared_ptr<const GateTable> gates)
    : QuantumMachine(config, std::move(gates),
                     config.backend == BackendKind::DensityMatrix
                         ? std::unique_ptr<IQuantumBackend>(std::make_unique<DensityMatrixBackend>())
                         : std::unique_ptr<IQuantumBackend>(std::make_unique<StatevectorBackend>())) {}

QuantumMachine::QuantumMachine(MachineConfig config, std::shared_ptr<const GateTable> gates,
                               std::unique_ptr<IQuantumBackend> backend)
    : config_(config), gates_(std::move(gates)), backend_(std::move(backend)), rng_(config.seed) {
  if (!backend_) throw std::invalid_argument("QuantumMachine needs a backend");
  if (config_.noise.needs_density() && !backend_->supports_channels()) {
    throw std::invalid_argument("the configured noise model needs the density-matrix backend");
  }
  const std::size_t existing = backend_->num_qubits();
  allocated_.assign(existing, 1);
  measured_.assign(existing, 0);
  time_.assign(existing, 0.0);
}

void QuantumMachine::notify(ExecRecord record) const {
  if (observer_) observer_(record);
}

std::uint32_t QuantumMachine::allocate() {
  for (std::uint32_t q = 0; q < allocated_.size(); ++q) {
    if (allocated_[q] == 0) {
      allocate_at(q);
      return q;
    }
  }
  const auto q = static_cast<std::uint32_t>(allocated_.size());
  allocate_at(q);
  return q;
}

void QuantumMachine::allocate_at(std::uint32_t q) {
  if (q < allocated_.size()) {
    if (allocated_[q] != 0) throw std::logic_error("qubit " + std::to_string(q) + " is already allocated");
    allocated_[q] = 1;
    measured_[q] = 0;
    return;
  }
  if (q != allocated_.size()) throw std::logic_error("qubit indices must be allocated without gaps");
  if (allocated_.size() + 1 > config_.max_qubits) {
    throw std::runtime_error("qubit limit exceeded: this program needs more than " +
                             std::to_string(config_.max_qubits) + " simultaneously live qubits (quantum { max_qubits })");
  }
  backend_->grow(1);
  allocated_.push_back(1);
  measured_.push_back(0);
  time_.push_back(0.0);
}

void QuantumMachine::release(std::uint32_t q) {
  if (!is_allocated(q)) throw std::logic_error("release of a qubit that is not allocated");
  if (backend_->supports_channels()) {
    // Reset channel: K0 = |0><0|, K1 = |0><1|. Deterministic, no Rng draw.
    const std::vector<Matrix> reset_ops = {Matrix(2, {1.0, 0.0, 0.0, 0.0}), Matrix(2, {0.0, 1.0, 0.0, 0.0})};
    backend_->apply_kraus(reset_ops, q);
  } else {
    const double p1 = backend_->prob_one(q);
    if (p1 > 1e-12) {
      const int outcome = p1 >= 1.0 - 1e-12 ? 1 : (rng_.uniform() < p1 ? 1 : 0);
      backend_->collapse(q, outcome);
      if (outcome == 1) {
        const std::uint32_t target[1] = {q};
        backend_->apply(*builtin_gate("x", {}), target, {});
      }
    }
  }
  allocated_[q] = 0;
  measured_[q] = 0;
}

bool QuantumMachine::is_allocated(std::uint32_t q) const noexcept { return q < allocated_.size() && allocated_[q] != 0; }
bool QuantumMachine::is_measured(std::uint32_t q) const noexcept { return q < measured_.size() && measured_[q] != 0; }

std::size_t QuantumMachine::live_qubits() const noexcept {
  std::size_t n = 0;
  for (const auto a : allocated_) n += a != 0 ? 1 : 0;
  return n;
}

void QuantumMachine::check_operands(std::span<const std::uint32_t> qubits, bool reject_measured) const {
  for (std::size_t i = 0; i < qubits.size(); ++i) {
    const std::uint32_t q = qubits[i];
    if (!is_allocated(q)) throw std::logic_error("qubit " + std::to_string(q) + " is not allocated");
    for (std::size_t j = i + 1; j < qubits.size(); ++j) {
      if (qubits[j] == q) throw std::logic_error("qubit " + std::to_string(q) + " appears twice in one operation");
    }
    if (reject_measured && config_.enforce_measured && measured_[q] != 0) {
      throw std::logic_error("qubit " + std::to_string(q) + " is used after measurement without reset");
    }
  }
}

double QuantumMachine::advance(std::span<const std::uint32_t> qubits, double duration) {
  double start = 0.0;
  for (const std::uint32_t q : qubits) start = std::max(start, time_[q]);
  for (const std::uint32_t q : qubits) time_[q] = start + duration;
  return start;
}

void QuantumMachine::apply_channel_checked(std::string_view name, double p, std::uint32_t q) {
  if (!backend_->supports_channels()) {
    throw std::runtime_error("noise channel '" + std::string(name) +
                             "' needs the density-matrix backend (quantum { backend: density })");
  }
  const std::vector<Matrix> ops = kraus_operators(name, p);
  backend_->apply_kraus(ops, q);
}

void QuantumMachine::gate(std::string_view name, std::span<const double> params, std::span<const Modifier> mods,
                          std::span<const std::uint32_t> qubits) {
  check_operands(qubits, true);
  const std::string canon = canonical_gate_name(name);
  const std::size_t n_ctrl = control_count(mods);
  if (n_ctrl > qubits.size()) throw std::invalid_argument("not enough operands for the control modifiers");
  BackendSink sink(this);
  const Expander expander{gates_.get(), &sink, &sink};
  expander.expand(canon, params, mods, qubits, {}, false, mods.empty(), 0);
  const double duration = gate_duration(gates_.get(), config_.timing, canon, n_ctrl, qubits.size());
  const double t0 = advance(qubits, duration);
  if (config_.noise.gate_depolarizing > 0.0) {
    for (const std::uint32_t q : qubits) apply_channel_checked("depolarizing", config_.noise.gate_depolarizing, q);
  }
  if (observer_) {
    ExecRecord record;
    record.op = "gate";
    record.detail = describe_gate(canon, params, mods);
    record.qubits.assign(qubits.begin(), qubits.end());
    record.t0 = t0;
    record.duration = duration;
    notify(std::move(record));
  }
}

void QuantumMachine::apply(std::string_view name, std::initializer_list<std::uint32_t> qubits,
                           std::initializer_list<double> params, std::initializer_list<Modifier> mods) {
  const std::vector<std::uint32_t> q(qubits);
  const std::vector<double> p(params);
  const std::vector<Modifier> m(mods);
  gate(name, p, m, q);
}

int QuantumMachine::measure(std::uint32_t q) {
  const std::uint32_t operand[1] = {q};
  check_operands(operand, true);
  const double p1 = backend_->prob_one(q);
  const int outcome = rng_.uniform() < p1 ? 1 : 0;
  backend_->collapse(q, outcome);
  int reported = outcome;
  if (config_.noise.readout_p01 > 0.0 || config_.noise.readout_p10 > 0.0) {
    const double r = rng_.uniform();
    if (outcome == 0 && r < config_.noise.readout_p01) reported = 1;
    if (outcome == 1 && r < config_.noise.readout_p10) reported = 0;
  }
  measured_[q] = 1;
  const double t0 = advance(operand, config_.timing.measure);
  if (observer_) {
    ExecRecord record;
    record.op = "measure";
    record.detail = "p1=" + format_double(p1, 6);
    record.qubits = {q};
    record.t0 = t0;
    record.duration = config_.timing.measure;
    record.outcome = reported;
    notify(std::move(record));
  }
  return reported;
}

void QuantumMachine::reset(std::uint32_t q) {
  const std::uint32_t operand[1] = {q};
  check_operands(operand, false);
  if (backend_->supports_channels()) {
    const std::vector<Matrix> reset_ops = {Matrix(2, {1.0, 0.0, 0.0, 0.0}), Matrix(2, {0.0, 1.0, 0.0, 0.0})};
    backend_->apply_kraus(reset_ops, q);
  } else {
    const double p1 = backend_->prob_one(q);
    if (p1 > 1e-15) {
      const int outcome = p1 >= 1.0 - 1e-15 ? 1 : (rng_.uniform() < p1 ? 1 : 0);
      backend_->collapse(q, outcome);
      if (outcome == 1) backend_->apply(*builtin_gate("x", {}), operand, {});
    }
  }
  measured_[q] = 0;
  const double t0 = advance(operand, config_.timing.reset);
  if (observer_) {
    ExecRecord record;
    record.op = "reset";
    record.qubits = {q};
    record.t0 = t0;
    record.duration = config_.timing.reset;
    notify(std::move(record));
  }
}

void QuantumMachine::delay(double seconds, std::span<const std::uint32_t> qubits) {
  check_operands(qubits, false);
  if (!(seconds >= 0.0)) throw std::invalid_argument("delay duration must be >= 0");
  double t0 = 0.0;
  for (const std::uint32_t q : qubits) {
    t0 = std::max(t0, time_[q]);
    time_[q] += seconds;
    if (config_.noise.t1 > 0.0) {
      apply_channel_checked("amplitude_damping", 1.0 - std::exp(-seconds / config_.noise.t1), q);
    }
    if (config_.noise.t2 > 0.0) {
      apply_channel_checked("phase_damping", 1.0 - std::exp(-seconds / config_.noise.t2), q);
    }
  }
  if (observer_) {
    ExecRecord record;
    record.op = "delay";
    record.qubits.assign(qubits.begin(), qubits.end());
    record.t0 = t0;
    record.duration = seconds;
    notify(std::move(record));
  }
}

void QuantumMachine::barrier(std::span<const std::uint32_t> qubits) {
  check_operands(qubits, false);
  const double t0 = advance(qubits, 0.0);
  if (observer_) {
    ExecRecord record;
    record.op = "barrier";
    record.qubits.assign(qubits.begin(), qubits.end());
    record.t0 = t0;
    notify(std::move(record));
  }
}

void QuantumMachine::box_begin(std::span<const std::uint32_t> qubits) {
  check_operands(qubits, false);
  OpenBox box;
  box.qubits.assign(qubits.begin(), qubits.end());
  box.start = advance(qubits, 0.0);
  if (observer_) {
    ExecRecord record;
    record.op = "box_begin";
    record.qubits = box.qubits;
    record.t0 = box.start;
    notify(std::move(record));
  }
  boxes_.push_back(std::move(box));
}

void QuantumMachine::box_end(double seconds) {
  if (boxes_.empty()) throw std::logic_error("box_end without box_begin");
  const OpenBox box = std::move(boxes_.back());
  boxes_.pop_back();
  const double end = box.start + seconds;
  for (const std::uint32_t q : box.qubits) {
    if (time_[q] > end + 1e-15) {
      throw std::runtime_error("box overflow: the content takes " + format_double((time_[q] - box.start) * 1e9, 9) +
                               "ns but the box is " + format_double(seconds * 1e9, 9) + "ns long");
    }
    time_[q] = end;
  }
  if (observer_) {
    ExecRecord record;
    record.op = "box_end";
    record.qubits = box.qubits;
    record.t0 = box.start;
    record.duration = seconds;
    notify(std::move(record));
  }
}

void QuantumMachine::channel(std::string_view name, double p, std::uint32_t q) {
  const std::uint32_t operand[1] = {q};
  check_operands(operand, false);
  apply_channel_checked(name, p, q);
  if (observer_) {
    ExecRecord record;
    record.op = "channel";
    record.detail = std::string(name) + "(" + format_double(p, 9) + ")";
    record.qubits = {q};
    record.t0 = time_[q];
    notify(std::move(record));
  }
}

double QuantumMachine::expect(std::string_view paulis, std::span<const std::uint32_t> qubits) const {
  if (paulis.size() != qubits.size()) {
    throw std::invalid_argument("expect: the observable has " + std::to_string(paulis.size()) +
                                " Pauli factor(s) but " + std::to_string(qubits.size()) + " qubit(s) were given");
  }
  check_operands(qubits, false);
  for (const char p : paulis) (void)pauli_matrix(p);  // validates the characters
  const double value = backend_->expect_pauli(paulis, qubits);
  if (observer_) {
    ExecRecord record;
    record.op = "expect";
    record.detail = std::string(paulis);
    record.qubits.assign(qubits.begin(), qubits.end());
    record.has_value = true;
    record.value = value;
    notify(std::move(record));
  }
  return value;
}

double QuantumMachine::swap_test(std::span<const std::uint32_t> a, std::span<const std::uint32_t> b,
                                 std::uint32_t shots) {
  if (a.empty() || a.size() != b.size()) {
    throw std::invalid_argument("swap test needs two registers of the same non-zero size");
  }
  std::vector<std::uint32_t> all(a.begin(), a.end());
  all.insert(all.end(), b.begin(), b.end());
  check_operands(all, true);
  const std::uint32_t ancilla = allocate();
  BackendSink sink(this);
  const Expander expander{gates_.get(), &sink, &sink};
  const Modifier ctrl{Modifier::Kind::Ctrl, 1.0, 1};
  const auto run = [&]() {
    // H, controlled swaps, H. The sequence is its own inverse.
    const std::uint32_t anc[1] = {ancilla};
    expander.expand("h", {}, {}, anc, {}, false, false, 0);
    for (std::size_t i = 0; i < a.size(); ++i) {
      const std::uint32_t operands[3] = {ancilla, a[i], b[i]};
      expander.expand("swap", {}, std::span<const Modifier>(&ctrl, 1), operands, {}, false, false, 0);
    }
    expander.expand("h", {}, {}, anc, {}, false, false, 0);
  };
  run();
  const double p1 = clamp01(backend_->prob_one(ancilla));
  run();  // uncompute: the ancilla returns to |0> and the registers are restored
  release(ancilla);
  double value = 1.0 - 2.0 * p1;
  if (shots > 0) {
    std::uint32_t zeros = 0;
    for (std::uint32_t s = 0; s < shots; ++s) zeros += rng_.uniform() >= p1 ? 1u : 0u;
    value = 2.0 * static_cast<double>(zeros) / static_cast<double>(shots) - 1.0;
  }
  value = clamp01(value);
  const double duration = 2.0 * config_.timing.gate_1q + static_cast<double>(a.size()) * config_.timing.for_arity(3);
  const double t0 = advance(all, duration);
  if (observer_) {
    ExecRecord record;
    record.op = "swap_test";
    record.detail = "shots=" + std::to_string(shots);
    record.qubits = all;
    record.t0 = t0;
    record.duration = duration;
    record.has_value = true;
    record.value = value;
    notify(std::move(record));
  }
  return value;
}

void QuantumMachine::prepare_real_amplitudes(const std::vector<double>& amps, std::span<const std::uint32_t> reg,
                                             bool inverse, const std::uint32_t* control, bool control_one) {
  // Multiplexed RY tree: on level j the rotation of reg[j] is chosen by the
  // values of reg[0..j) (ctrl for bit 1, negctrl for bit 0). Signs are
  // carried by the last level, where atan2 sees the signed amplitudes.
  const std::size_t n = reg.size();
  struct Step {
    std::size_t level;
    std::size_t prefix;
    double theta;
  };
  std::vector<Step> steps;
  for (std::size_t j = 0; j < n; ++j) {
    const std::size_t block = std::size_t{1} << (n - j);
    const std::size_t half = block / 2;
    for (std::size_t prefix = 0; prefix < (std::size_t{1} << j); ++prefix) {
      const std::size_t base = prefix * block;
      double theta = 0.0;
      if (j + 1 == n) {
        if (amps[base] == 0.0 && amps[base + 1] == 0.0) continue;
        theta = 2.0 * std::atan2(amps[base + 1], amps[base]);
      } else {
        double left = 0.0;
        double right = 0.0;
        for (std::size_t i = 0; i < half; ++i) {
          left += amps[base + i] * amps[base + i];
          right += amps[base + half + i] * amps[base + half + i];
        }
        if (left == 0.0 && right == 0.0) continue;
        theta = 2.0 * std::atan2(std::sqrt(right), std::sqrt(left));
      }
      steps.push_back(Step{j, prefix, theta});
    }
  }
  BackendSink sink(this);
  const Expander expander{gates_.get(), &sink, &sink};
  for (std::size_t s = 0; s < steps.size(); ++s) {
    const Step& step = steps[inverse ? steps.size() - 1 - s : s];
    std::vector<Modifier> mods;
    std::vector<std::uint32_t> operands;
    if (control != nullptr) {
      mods.push_back(Modifier{control_one ? Modifier::Kind::Ctrl : Modifier::Kind::NegCtrl, 1.0, 1});
      operands.push_back(*control);
    }
    for (std::size_t i = 0; i < step.level; ++i) {
      const bool one = ((step.prefix >> (step.level - 1 - i)) & 1u) != 0;
      mods.push_back(Modifier{one ? Modifier::Kind::Ctrl : Modifier::Kind::NegCtrl, 1.0, 1});
      operands.push_back(reg[i]);
    }
    operands.push_back(reg[step.level]);
    const double theta[1] = {inverse ? -step.theta : step.theta};
    expander.expand("ry", theta, mods, operands, {}, false, false, 0);
  }
}

double QuantumMachine::swap_kernel(const std::vector<double>& u, const std::vector<double>& v, std::uint32_t shots) {
  if (u.empty() || u.size() != v.size()) {
    throw std::invalid_argument("swap kernel needs two vectors of the same non-zero dimension");
  }
  std::size_t n = 1;
  while ((std::size_t{1} << n) < u.size()) ++n;
  const auto encode = [n](const std::vector<double>& x) {
    std::vector<double> a(std::size_t{1} << n, 0.0);
    double norm2 = 0.0;
    for (const double c : x) norm2 += c * c;
    if (!(norm2 > 1e-24) || !std::isfinite(norm2)) {
      a[0] = 1.0;  // same deterministic fallback as geometry: e_0
      return a;
    }
    const double inv = 1.0 / std::sqrt(norm2);
    for (std::size_t i = 0; i < x.size(); ++i) a[i] = x[i] * inv;
    return a;
  };
  const std::vector<double> amps_u = encode(u);
  const std::vector<double> amps_v = encode(v);
  std::vector<std::uint32_t> reg_a;
  std::vector<std::uint32_t> reg_b;
  for (std::size_t i = 0; i < n; ++i) reg_a.push_back(allocate());
  for (std::size_t i = 0; i < n; ++i) reg_b.push_back(allocate());
  prepare_real_amplitudes(amps_u, reg_a, false);
  prepare_real_amplitudes(amps_v, reg_b, false);
  const double value = swap_test(reg_a, reg_b, shots);
  prepare_real_amplitudes(amps_v, reg_b, true);  // uncompute both encodings
  prepare_real_amplitudes(amps_u, reg_a, true);
  for (const std::uint32_t q : reg_b) release(q);
  for (const std::uint32_t q : reg_a) release(q);
  return value;
}

double QuantumMachine::hadamard_kernel(const std::vector<double>& u, const std::vector<double>& v, std::uint32_t shots) {
  if (u.empty() || u.size() != v.size()) {
    throw std::invalid_argument("Hadamard test needs two vectors of the same non-zero dimension");
  }
  std::size_t n = 1;
  while ((std::size_t{1} << n) < u.size()) ++n;
  const auto encode = [n](const std::vector<double>& x) {
    std::vector<double> a(std::size_t{1} << n, 0.0);
    double norm2 = 0.0;
    for (const double c : x) norm2 += c * c;
    if (!(norm2 > 1e-300) || !std::isfinite(norm2)) {
      a[0] = 1.0;  // as swap_kernel: e_0
      return a;
    }
    const double inv = 1.0 / std::sqrt(norm2);
    for (std::size_t i = 0; i < x.size(); ++i) a[i] = x[i] * inv;
    return a;
  };
  const std::vector<double> amps_u = encode(u);
  const std::vector<double> amps_v = encode(v);
  const std::uint32_t ancilla = allocate();
  std::vector<std::uint32_t> reg;
  for (std::size_t i = 0; i < n; ++i) reg.push_back(allocate());
  BackendSink sink(this);
  const Expander expander{gates_.get(), &sink, &sink};
  const std::uint32_t anc[1] = {ancilla};
  expander.expand("h", {}, {}, anc, {}, false, false, 0);
  prepare_real_amplitudes(amps_u, reg, false, &ancilla, false);
  prepare_real_amplitudes(amps_v, reg, false, &ancilla, true);
  expander.expand("h", {}, {}, anc, {}, false, false, 0);
  const double p1 = clamp01(backend_->prob_one(ancilla));
  // Uncompute, in the reverse order: the ancilla and the register return to |0>.
  expander.expand("h", {}, {}, anc, {}, false, false, 0);
  prepare_real_amplitudes(amps_v, reg, true, &ancilla, true);
  prepare_real_amplitudes(amps_u, reg, true, &ancilla, false);
  expander.expand("h", {}, {}, anc, {}, false, false, 0);
  for (std::size_t i = reg.size(); i > 0; --i) release(reg[i - 1]);
  release(ancilla);
  double value = 1.0 - 2.0 * p1;
  if (shots > 0) {
    std::uint32_t zeros = 0;
    for (std::uint32_t s = 0; s < shots; ++s) zeros += rng_.uniform() >= p1 ? 1u : 0u;
    value = 2.0 * static_cast<double>(zeros) / static_cast<double>(shots) - 1.0;
  }
  return std::max(-1.0, std::min(1.0, value));
}

InstrResult QuantumMachine::execute(const Instr& instr) {
  InstrResult result;
  switch (instr.kind) {
    case Instr::Kind::Alloc:
      for (const std::uint32_t q : instr.qubits) allocate_at(q);
      break;
    case Instr::Kind::Release:
      for (const std::uint32_t q : instr.qubits) release(q);
      break;
    case Instr::Kind::Gate:
      gate(instr.name, instr.params, instr.mods, instr.qubits);
      break;
    case Instr::Kind::Measure:
      for (const std::uint32_t q : instr.qubits) result.bits.push_back(static_cast<std::uint8_t>(measure(q)));
      break;
    case Instr::Kind::Reset:
      for (const std::uint32_t q : instr.qubits) reset(q);
      break;
    case Instr::Kind::Delay:
      delay(instr.params.empty() ? 0.0 : instr.params[0], instr.qubits);
      break;
    case Instr::Kind::Barrier:
      barrier(instr.qubits);
      break;
    case Instr::Kind::BoxBegin:
      box_begin(instr.qubits);
      break;
    case Instr::Kind::BoxEnd:
      box_end(instr.params.empty() ? 0.0 : instr.params[0]);
      break;
    case Instr::Kind::Channel:
      for (const std::uint32_t q : instr.qubits) channel(instr.name, instr.params.empty() ? 0.0 : instr.params[0], q);
      break;
    case Instr::Kind::Expect:
      result.has_value = true;
      result.value = expect(instr.name, instr.qubits);
      break;
    case Instr::Kind::SwapTest: {
      const std::size_t half = instr.qubits.size() / 2;
      const std::span<const std::uint32_t> all(instr.qubits);
      result.has_value = true;
      result.value = swap_test(all.subspan(0, half), all.subspan(half), instr.shots);
      break;
    }
    case Instr::Kind::SwapKernel:
      result.has_value = true;
      result.value = swap_kernel(instr.vec_u, instr.vec_v, instr.shots);
      break;
  }
  return result;
}

double QuantumMachine::prob_one(std::uint32_t q) const {
  if (!is_allocated(q)) throw std::logic_error("qubit " + std::to_string(q) + " is not allocated");
  return backend_->prob_one(q);
}

double QuantumMachine::time_of(std::uint32_t q) const {
  if (q >= time_.size()) throw std::logic_error("qubit " + std::to_string(q) + " does not exist");
  return time_[q];
}

std::string QuantumMachine::save() const {
  std::string out = "CQM1";
  const std::string state = backend_->save();
  put(out, static_cast<std::uint64_t>(state.size()));
  out += state;
  put(out, static_cast<std::uint64_t>(allocated_.size()));
  for (std::size_t i = 0; i < allocated_.size(); ++i) {
    put(out, allocated_[i]);
    put(out, measured_[i]);
    put(out, time_[i]);
  }
  for (const std::uint64_t word : rng_.state()) put(out, word);
  return out;
}

void QuantumMachine::load(std::string_view bytes) {
  if (bytes.substr(0, 4) != "CQM1") throw std::runtime_error("not a quantum machine snapshot");
  bytes.remove_prefix(4);
  const auto state_size = take<std::uint64_t>(bytes);
  if (bytes.size() < state_size) throw std::runtime_error("truncated quantum snapshot");
  backend_->load(bytes.substr(0, state_size));
  bytes.remove_prefix(state_size);
  const auto count = take<std::uint64_t>(bytes);
  if (count != backend_->num_qubits()) throw std::runtime_error("corrupt quantum snapshot");
  allocated_.resize(count);
  measured_.resize(count);
  time_.resize(count);
  for (std::size_t i = 0; i < count; ++i) {
    allocated_[i] = take<std::uint8_t>(bytes);
    measured_[i] = take<std::uint8_t>(bytes);
    time_[i] = take<double>(bytes);
  }
  std::array<std::uint64_t, 4> rng_state{};
  for (auto& word : rng_state) word = take<std::uint64_t>(bytes);
  rng_.set_state(rng_state);
  boxes_.clear();
}

// ---------------------------------------------------------------------------
// OpenQASM 3 export
// ---------------------------------------------------------------------------
namespace qasm {

std::string number(double value) {
  char buf[64];
  for (const int digits : {15, 16, 17}) {
    std::snprintf(buf, sizeof(buf), "%.*g", digits, value);
    if (std::strtod(buf, nullptr) == value) break;
  }
  std::string text = buf;
  // OpenQASM float literals need a '.', an exponent, or to be integers; keep
  // integers as they are and leave everything else untouched.
  return text;
}

std::string duration_ns(double seconds) { return number(std::round(seconds * 1e15) / 1e6) + "ns"; }

std::string gate_name(std::string_view name) {
  const std::string canon = canonical_gate_name(name);
  return canon == "u" ? "U" : canon;
}

std::string modifier_prefix(Modifier::Kind kind, std::uint32_t n, const std::string& k_text) {
  switch (kind) {
    case Modifier::Kind::Ctrl: return n == 1 ? "ctrl @ " : "ctrl(" + std::to_string(n) + ") @ ";
    case Modifier::Kind::NegCtrl: return n == 1 ? "negctrl @ " : "negctrl(" + std::to_string(n) + ") @ ";
    case Modifier::Kind::Inv: return "inv @ ";
    case Modifier::Kind::Pow: break;
  }
  return "pow(" + k_text + ") @ ";
}

bool needs_definition(std::string_view canonical_name) noexcept { return canonical_name == "iswap"; }

std::string builtin_definition(std::string_view canonical_name) {
  if (canonical_name == "iswap") {
    // Verified numerically against the native iswap matrix in the test suite.
    return "gate iswap a, b { s a; s b; h a; cx a, b; cx b, a; h b; }\n";
  }
  return "";
}

std::string gate_definition(const GateDef& def) {
  std::ostringstream os;
  os << "gate " << def.name;
  if (!def.param_names.empty()) {
    os << "(";
    for (std::size_t i = 0; i < def.param_names.size(); ++i) os << (i > 0 ? ", " : "") << def.param_names[i];
    os << ")";
  }
  for (std::size_t i = 0; i < def.qubit_names.size(); ++i) os << (i > 0 ? ", " : " ") << def.qubit_names[i];
  os << " {\n";
  for (const GateBodyOp& op : def.body) {
    os << "  ";
    for (const BodyModifier& m : op.mods) {
      if (m.kind == Modifier::Kind::Pow && m.k.text.empty()) {
        throw std::runtime_error("gate '" + def.name + "' has a pow exponent without source text; it cannot be exported");
      }
      os << modifier_prefix(m.kind, m.n, m.k.text);
    }
    os << gate_name(op.name);
    if (!op.params.empty()) {
      os << "(";
      for (std::size_t i = 0; i < op.params.size(); ++i) {
        if (op.params[i].text.empty()) {
          throw std::runtime_error("gate '" + def.name + "' has a parameter without source text; it cannot be exported");
        }
        os << (i > 0 ? ", " : "") << op.params[i].text;
      }
      os << ")";
    }
    for (std::size_t i = 0; i < op.qubits.size(); ++i) {
      os << (i > 0 ? ", " : " ") << def.qubit_names.at(op.qubits[i]);
    }
    os << ";\n";
  }
  os << "}\n";
  return os.str();
}

}  // namespace qasm

namespace {

void collect_gates(const GateTable* table, const std::string& name, std::set<std::string>& seen,
                   std::vector<std::string>& order, bool& uses_iswap) {
  const std::string canon = canonical_gate_name(name);
  if (canon == "iswap") uses_iswap = true;
  if (find_builtin(canon) != nullptr || table == nullptr) return;
  const GateDef* def = table->find(canon);
  if (def == nullptr || !seen.insert(canon).second) return;
  for (const GateBodyOp& op : def->body) collect_gates(table, op.name, seen, order, uses_iswap);
  order.push_back(canon);  // dependencies first
}

std::string qubit_list(const std::vector<std::uint32_t>& qubits) {
  std::string out;
  for (std::size_t i = 0; i < qubits.size(); ++i) out += (i > 0 ? ", q[" : "q[") + std::to_string(qubits[i]) + "]";
  return out;
}

}  // namespace

std::string OpenQasm3Exporter::export_instrs(std::span<const Instr> instrs, std::size_t n_qubits,
                                             const GateTable* table) const {
  std::set<std::string> seen;
  std::vector<std::string> order;
  bool uses_iswap = false;
  std::size_t n_bits = 0;
  for (const Instr& in : instrs) {
    if (in.kind == Instr::Kind::Gate) collect_gates(table, in.name, seen, order, uses_iswap);
    if (in.kind == Instr::Kind::Measure) n_bits += in.qubits.size();
  }
  std::ostringstream os;
  os << "OPENQASM 3.0;\ninclude \"stdgates.inc\";\n";
  if (uses_iswap) os << qasm::builtin_definition("iswap");
  for (const std::string& name : order) os << qasm::gate_definition(*table->find(name));
  os << "qubit[" << std::max<std::size_t>(n_qubits, 1) << "] q;\n";
  if (n_bits > 0) os << "bit[" << n_bits << "] c;\n";
  std::size_t next_bit = 0;
  std::string indent;
  for (std::size_t idx = 0; idx < instrs.size(); ++idx) {
    const Instr& in = instrs[idx];
    switch (in.kind) {
      case Instr::Kind::Gate: {
        os << indent;
        for (const Modifier& m : in.mods) os << qasm::modifier_prefix(m.kind, m.n, qasm::number(m.k));
        os << qasm::gate_name(in.name);
        if (!in.params.empty()) {
          os << "(";
          for (std::size_t i = 0; i < in.params.size(); ++i) os << (i > 0 ? ", " : "") << qasm::number(in.params[i]);
          os << ")";
        }
        if (!in.qubits.empty()) os << " " << qubit_list(in.qubits);
        os << ";\n";
        break;
      }
      case Instr::Kind::Measure:
        for (const std::uint32_t q : in.qubits) os << indent << "c[" << next_bit++ << "] = measure q[" << q << "];\n";
        break;
      case Instr::Kind::Reset:
        for (const std::uint32_t q : in.qubits) os << indent << "reset q[" << q << "];\n";
        break;
      case Instr::Kind::Delay:
        os << indent << "delay[" << qasm::duration_ns(in.params.empty() ? 0.0 : in.params[0]) << "] "
           << qubit_list(in.qubits) << ";\n";
        break;
      case Instr::Kind::Barrier:
        os << indent << "barrier " << qubit_list(in.qubits) << ";\n";
        break;
      case Instr::Kind::BoxBegin: {
        // The duration is carried by the matching BoxEnd.
        double seconds = 0.0;
        int depth = 0;
        for (std::size_t j = idx + 1; j < instrs.size(); ++j) {
          if (instrs[j].kind == Instr::Kind::BoxBegin) ++depth;
          if (instrs[j].kind == Instr::Kind::BoxEnd) {
            if (depth == 0) {
              seconds = instrs[j].params.empty() ? 0.0 : instrs[j].params[0];
              break;
            }
            --depth;
          }
        }
        os << indent << "box[" << qasm::duration_ns(seconds) << "] {\n";
        indent += "  ";
        break;
      }
      case Instr::Kind::BoxEnd:
        if (indent.size() >= 2) indent.resize(indent.size() - 2);
        os << indent << "}\n";
        break;
      case Instr::Kind::Channel:
        os << indent << "// conforma: noise channel " << in.name << "("
           << qasm::number(in.params.empty() ? 0.0 : in.params[0]) << ") " << qubit_list(in.qubits)
           << " (not expressible in OpenQASM 3)\n";
        break;
      case Instr::Kind::Expect:
        os << indent << "// conforma: expect(\"" << in.name << "\") on " << qubit_list(in.qubits) << "\n";
        break;
      case Instr::Kind::SwapTest:
        os << indent << "// conforma: swap test on " << qubit_list(in.qubits) << "\n";
        break;
      case Instr::Kind::SwapKernel:
        os << indent << "// conforma: amplitude-encoded swap kernel (dimension " << in.vec_u.size() << ")\n";
        break;
      case Instr::Kind::Alloc:
        break;
      case Instr::Kind::Release:
        for (const std::uint32_t q : in.qubits) os << indent << "reset q[" << q << "];\n";
        break;
    }
  }
  return os.str();
}

}  // namespace conforma::quantum
