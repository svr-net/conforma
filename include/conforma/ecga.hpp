// Conforma - elliptic conformal geometric algebra (ECGA) on the fused kernels.
//
// A multivector of the conformal model of n-dimensional Euclidean space (n = 1 .. kMaxDim)
// is a Vec of 2^(n+2) coordinates. Coordinate i is the basis blade e_S whose vectors are the
// set bits of i:
//   bit k (k < n)  e_(k+1), squares to +1
//   bit n          e+,      squares to +1
//   bit n + 1      e-,      squares to -1
// e_S is the product of its vectors in increasing bit order (i = 3 is e1 e2 = e1 ^ e2).
// Coordinate 0 is the scalar, coordinate 2^(n+2) - 1 the pseudoscalar I = e1 .. en e+ e-.
// The origin is e0 = (e- - e+) / 2 and infinity einf = e+ + e-: e0 . einf = -1, e0^2 = einf^2 = 0.
// A point x embeds as the null vector X = x + |x|^2 / 2 einf + e0, so X . Y = -|x - y|^2 / 2; a
// point of the unit sphere (the space of an elliptic manifold) has X . Y = cos(angle) - 1.
//
// Every product is one fused kernel (conforma/math.h): out[k] = the sum over i of
// a[i] * b[i xor k] * s_k[i], with s_k[i] the sign and metric of e_i e_(i xor k) (0 where the
// kind of product drops the pair), a grid of 2^(n+2) results by 2^(n+2) items, summed in the
// order of math.h. Reversion, grade projection and the constructors are map kernels; a norm is
// a sum kernel. Each kernel is offered first to the program's math backend. No coordinate of a
// result is -0.
#pragma once

#include <cstddef>
#include <vector>

namespace conforma {

namespace math {
struct Backend;
}

namespace ecga {

using Vec = std::vector<double>;

inline constexpr std::size_t kMaxDim = 6;

/// The base dimension n of a multivector of `size` = 2^(n+2) coordinates, n in 1 .. kMaxDim;
/// 0 for any other size.
std::size_t base_dim(std::size_t size) noexcept;
/// The number of vectors of blade i.
int grade_of(std::size_t i) noexcept;
/// e_a e_b = blade_factor(n, a, b) e_(a xor b): +1 or -1.
double blade_factor(std::size_t n, std::size_t a, std::size_t b) noexcept;

enum class Product { Geometric, Outer, Inner };

// Each function throws std::invalid_argument when a multivector has a size that is not
// 2^(n+2) for n in 1 .. kMaxDim, when two have different sizes, or when a point has more than
// kMaxDim coordinates.

/// The geometric product a b, the outer product a ^ b, or the left contraction a _| b
/// (the inner product: e_A _| e_B = e_A e_B when A is a part of B, else 0).
Vec product(Product kind, const Vec& a, const Vec& b, const math::Backend* backend);
/// The reverse ~a: the blades of grade g times (-1)^(g (g - 1) / 2).
Vec reverse(const Vec& a, const math::Backend* backend);
/// The part of grade k.
Vec grade(const Vec& a, int k, const math::Backend* backend);
/// a I^-1, and its inverse a I.
Vec dual(const Vec& a, const math::Backend* backend);
Vec undual(const Vec& a, const math::Backend* backend);
/// sqrt(|<a ~a>_0|).
double norm(const Vec& a, const math::Backend* backend);
/// The basis blade of coordinate `index` of an n-dimensional base.
Vec blade(std::size_t n, std::size_t index);
Vec e0(std::size_t n);
Vec einf(std::size_t n);
/// The null vector of the point x (n = x.size()).
Vec point(const Vec& x, const math::Backend* backend);
/// The Euclidean point of a null vector X: its e_k coordinates over -X . einf.
Vec unpoint(const Vec& X, const math::Backend* backend);
/// The sphere of centre c and radius r as a vector S (a point P is on it when P . S = 0).
Vec sphere(const Vec& c, double r, const math::Backend* backend);
/// The plane of unit normal n at distance d from the origin as a vector n + d einf.
Vec plane(const Vec& normal, double d, const math::Backend* backend);
/// The meet (intersection) undual(dual(a) ^ dual(b)) and the join a ^ b (the span of two
/// subspaces that share no direction; 0 when they share one).
Vec meet(const Vec& a, const Vec& b, const math::Backend* backend);
Vec join(const Vec& a, const Vec& b, const math::Backend* backend);
/// The rotor cos(angle / 2) - sin(angle / 2) B / |B| of the plane of the bivector B.
Vec rotor(const Vec& b, double angle, const math::Backend* backend);
/// The translator 1 - t einf / 2 (n = t.size()).
Vec translator(const Vec& t, const math::Backend* backend);
/// The dilator cosh(l / 2) - sinh(l / 2) e+ e-, l = ln s: it scales points by s about the origin.
Vec dilator(std::size_t n, double s, const math::Backend* backend);
/// v x ~v: the versor v applied to x.
Vec apply(const Vec& v, const Vec& x, const math::Backend* backend);
/// The elliptic geodesic distance between the points of the unit sphere that X and Y embed
/// (each Euclidean point normalised): the kernels of `dist` in an elliptic space of dim n.
double dist(const Vec& X, const Vec& Y, const math::Backend* backend);

}  // namespace ecga
}  // namespace conforma
