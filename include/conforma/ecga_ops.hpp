// Conforma - the rest of elliptic conformal geometric algebra (ECGA) on the fused kernels:
// the objects a meaning engine reads (spheres and caps as scopes, the relations between
// them, point pairs, flats), the conformal maps, every grade and involution, the products
// left out of conforma/ecga.hpp, inverses, and the exponential and logarithm of versors.
//
// The layout of a multivector is conforma/ecga.hpp's: a Vec of 2^(n+2) coordinates, n from 1
// to ecga::kMaxDim, coordinate i the blade of the vectors whose bits are set in i (bit n is
// e+, bit n + 1 is e-). Every function here is made of the kernels of conforma/ecga.hpp's
// products and of map and sum kernels (conforma/math.h), each offered first to the program's
// math backend; what is left on the CPU is the arithmetic of a few single numbers (a square
// root, an arc cosine, the choice between cases).
//
// Objects come in two forms. The dual form is a vector X whose points P are those with
// P . X = 0: ga_sphere, ga_plane and ga_cap make them, and each one is also a region, the
// points with P . X >= 0 (the inside of a sphere, the side of a plane its normal points to,
// a cap of the unit sphere). The direct form is the outer product of points (ga_round,
// ga_flat): a point pair, a circle, a line, a plane... A point is both: a vector of a sphere
// of radius 0.
//
// Each function throws std::invalid_argument, with the reason, for a multivector whose size
// is not 2^(n+2) (n in 1 .. kMaxDim), for two of different sizes, and for an object it has no
// answer for (a centre of a plane, the ends of an imaginary point pair...).
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "conforma/ecga.hpp"

namespace conforma::ecga {

// --- objects of a meaning engine: scopes, relations, point pairs, flats -------------------

/// The cap of the unit sphere about the direction u (normalised) of angular radius alpha
/// (0 .. pi): the vector u + cos(alpha) e-, a sphere at right angles to the unit sphere that
/// meets it on the cap's rim. A point x of the unit sphere is in the cap when x . u >=
/// cos(alpha), that is when P . A >= 0.
Vec cap(const Vec& u, double alpha, const math::Backend* backend);
/// The centre (a unit vector of n coordinates) and the angular radius of a cap.
Vec cap_center(const Vec& a, const math::Backend* backend);
double cap_radius(const Vec& a, const math::Backend* backend);
/// alpha - (the angle between x and the cap's centre): above 0 inside the cap, 0 on its rim.
double cap_distance(const Vec& x, const Vec& a, const math::Backend* backend);

/// The direct round through k points (n coordinates each, k from 1 to n + 1): P1 ^ ... ^ Pk,
/// a point (k = 1), a point pair (2), a circle (3), a sphere (4 in three dimensions).
Vec round_through(const std::vector<Vec>& points, const math::Backend* backend);
/// The direct flat through k points (k from 1 to n): P1 ^ ... ^ Pk ^ einf, a flat point
/// (k = 1), a line (2), a plane (3).
Vec flat_through(const std::vector<Vec>& points, const math::Backend* backend);

/// The centre of a round, as a point of n coordinates: a sphere in dual form (a vector), or a
/// direct round of any grade (X einf X).
Vec center(const Vec& x, const math::Backend* backend);
/// The signed squared radius of a round: below 0 for an imaginary one. A dual sphere S gives
/// S^2 / (S . einf)^2, a direct round X gives <X X^>_0 / (einf _| X)^2.
double radius2(const Vec& x, const math::Backend* backend);
/// The direction of a flat: for the direct flat through p, q, r, ... the blade (q - p) ^
/// (r - p) ^ ...; for a dual plane (a vector with X . einf = 0) its normal.
Vec direction(const Vec& x, const math::Backend* backend);
/// The point of a flat nearest the origin (n coordinates); the centre of a round.
Vec location(const Vec& x, const math::Backend* backend);
/// The coordinates of e1 .. en of a multivector (n of them).
Vec euclid(const Vec& x, const math::Backend* backend);
/// The two points of a direct point pair P ^ Q, in that order (n coordinates each).
std::vector<Vec> ends(const Vec& t, const math::Backend* backend);
/// The end of the point pair that is not p (the one farther from it).
Vec other_end(const Vec& t, const Vec& p, const math::Backend* backend);
/// What the multivector is: "zero", "scalar", "point", "sphere", "imaginary sphere", "plane",
/// "infinity", "point pair", "circle", "imaginary point pair", ..., "flat point", "line",
/// "flat of dimension 3", "tangent", "direction", "pseudoscalar", or "mixed grades".
std::string kind(const Vec& x, const math::Backend* backend);

/// <a ~b>_0 / sqrt(|<a ~a>_0 <b ~b>_0|): the cosine of the angle between two objects of one
/// grade (planes, spheres, caps, lines, circles). It is kept by every conformal map. Between
/// two spheres, below -1 they are apart and above 1 one holds the other (Coxeter's inversive
/// product).
double inversive(const Vec& a, const Vec& b, const math::Backend* backend);
/// The angle between two objects: acos of the inversive product clipped to [-1, 1].
double angle(const Vec& a, const Vec& b, const math::Backend* backend);
/// How the regions of two dual objects (spheres, caps, planes, points) lie: "equal",
/// "inside" (a's region in b's), "contains", "overlap" (their boundaries cross: some a are b),
/// "cover" (they overlap and every point is in one of them), "disjoint"; "inside touching",
/// "contains touching", "disjoint touching" and "cover touching" when the boundaries touch.
std::string relation(const Vec& a, const Vec& b, const math::Backend* backend);
/// Where the boundaries of two dual objects meet, as a direct round (the rim of the lens of
/// two overlapping spheres, a circle with a centre and a radius; imaginary when they do not
/// meet).
Vec lens(const Vec& a, const Vec& b, const math::Backend* backend);
/// The radical plane of two spheres or caps (a dual plane of unit normal): the points of
/// equal power to both. It separates two disjoint spheres and holds the rim of the lens of
/// two that overlap; P . X > 0 on a's side.
Vec radical(const Vec& a, const Vec& b, const math::Backend* backend);
/// The distance from the point p to the boundary of the region of a dual object (a sphere or a
/// plane), above 0 inside the region and below 0 outside.
double signed_distance(const Vec& p, const Vec& x, const math::Backend* backend);
/// |c_a - c_b| - r_a - r_b of two real spheres: the space between them, or below 0 how far
/// they reach into each other.
double gap(const Vec& a, const Vec& b, const math::Backend* backend);

// --- conformal maps -------------------------------------------------------------------------

/// v^ x v^-1: the versor v (even or odd, of any size) applied to x; v^ is the grade involution.
Vec sandwich(const Vec& v, const Vec& x, const math::Backend* backend);
/// The dilation by s about the point c: T_c D_s ~T_c.
Vec dilator_at(const Vec& c, double s, const math::Backend* backend);
/// The inversion in the sphere of centre c and radius r: the sphere's vector over r.
Vec inversion(const Vec& c, double r, const math::Backend* backend);
/// The reflection in the plane normal . x = d: the plane's vector over |normal|.
Vec reflection(const Vec& normal, double d, const math::Backend* backend);
/// The transversion (special conformal map) 1 - b e0: x -> (x + b |x|^2) / (1 + 2 b.x + |b|^2 |x|^2),
/// the inversion in the unit sphere, the translation by b, and the inversion again.
Vec transversor(const Vec& b, const math::Backend* backend);
/// The rotation by angle in the plane of the bivector b about the point c: T_c R ~T_c.
Vec motor(const Vec& c, const Vec& b, double angle, const math::Backend* backend);
/// The rotor of the unit sphere that takes the direction u to the direction v along the great
/// circle through them: (1 + v u) / |u + v| of the unit vectors (refused for opposite ones,
/// which every great circle through them joins).
Vec sphere_rotor(const Vec& u, const Vec& v, const math::Backend* backend);
/// The boost of the unit sphere toward the direction d by t: cosh(t/2) - sinh(t/2) d e-, a
/// conformal (Moebius) map of the sphere onto itself; a point at right angles to d goes to
/// the point whose coordinate along d is tanh(t).
Vec boost(const Vec& d, double t, const math::Backend* backend);

// --- grades, involutions and products ----------------------------------------------------

/// The grade involution (blades of grade g times (-1)^g) and the Clifford conjugate
/// (times (-1)^(g (g + 1) / 2)).
Vec involute(const Vec& a, const math::Backend* backend);
Vec conjugate(const Vec& a, const math::Backend* backend);
/// The scalar part, and the grades with a coordinate that is not 0, in increasing order.
double scalar(const Vec& a);
std::vector<int> grades(const Vec& a);
/// The parts of even and of odd grade.
Vec even(const Vec& a, const math::Backend* backend);
Vec odd(const Vec& a, const math::Backend* backend);
/// The right contraction a |_ b (e_A |_ e_B = e_A e_B when B is a part of A, else 0).
Vec right_contract(const Vec& a, const Vec& b, const math::Backend* backend);
/// The scalar product <a b>_0.
double scalar_product(const Vec& a, const Vec& b, const math::Backend* backend);
/// The commutator product (a b - b a) / 2.
Vec commutator(const Vec& a, const Vec& b, const math::Backend* backend);
/// The regressive product a v b = undual(dual(a) ^ dual(b)).
Vec vee(const Vec& a, const Vec& b, const math::Backend* backend);
/// ~v / <v ~v>_0: the inverse of a versor or a blade (refused when v ~v is not a number).
Vec versor_inverse(const Vec& v, const math::Backend* backend);
/// The inverse of any multivector that has one: the x with a x = 1, from the matrix of a's
/// left product, by LU with partial pivoting, then one step of refinement.
Vec inverse(const Vec& a, const math::Backend* backend);
/// a / sqrt(|<a ~a>_0|).
Vec normalize(const Vec& a, const math::Backend* backend);
/// The projection (a _| B) _| B^-1 of a onto the blade B, and the rejection a - projection.
Vec project(const Vec& a, const Vec& b, const math::Backend* backend);
Vec reject(const Vec& a, const Vec& b, const math::Backend* backend);

// --- exponential and logarithm -----------------------------------------------------------

/// exp(B) of a bivector: closed forms when B splits into at most two commuting planes
/// (rotations, boosts, translations, dilations, transversions, screws, a rotation with a
/// boost), else scaling and squaring of the series.
Vec exp_bivector(const Vec& b, const math::Backend* backend);
/// A bivector B with exp(B) = v, of the smallest angle, for a rotor, translator, dilator, boost
/// or motor (grades 0, 2 and 4: one rotation, boost or dilation plane with a commuting
/// translation) or two commuting planes of number squares (a turn with a scaling or a boost, two
/// turns at right angles, isoclinic turns included). Refused at a half turn in a plane (many
/// logarithms) and for any other versor (checked: exp(B) must give v back).
Vec log_versor(const Vec& v, const math::Backend* backend);
/// exp(log(v) / 2).
Vec sqrt_versor(const Vec& v, const math::Backend* backend);
/// exp(t log(v2 v1^-1)) v1: v1 at t = 0, v2 at t = 1.
Vec interpolate(const Vec& v1, const Vec& v2, double t, const math::Backend* backend);

}  // namespace conforma::ecga
