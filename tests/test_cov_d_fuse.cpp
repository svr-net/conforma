// The plans of fused kernels (src/fuse.hpp) on expressions built by hand: an operation too
// deep for one description is left to its parts, an elementwise call of one takes its
// argument as a leaf, and the kernels of built-ins called on values already made.
#include <memory>
#include <string>

#include "conforma/ast.hpp"
#include "fuse.hpp"
#include "test_framework.hpp"

using namespace conforma;
using ast::Expr;
using ast::ExprPtr;

namespace {

ExprPtr ident(const std::string& name) {
  auto e = std::make_unique<Expr>();
  e->kind = Expr::Kind::Ident;
  e->text = name;
  return e;
}

ExprPtr binary(const std::string& op, ExprPtr a, ExprPtr b) {
  auto e = std::make_unique<Expr>();
  e->kind = Expr::Kind::Binary;
  e->text = op;
  e->args.push_back(std::move(a));
  e->args.push_back(std::move(b));
  return e;
}

ExprPtr call(const std::string& fn, ExprPtr arg) {
  auto e = std::make_unique<Expr>();
  e->kind = Expr::Kind::Call;
  e->text = fn;
  e->args.push_back(std::move(arg));
  return e;
}

/// a + (a + (a + ...)): `depth` additions nested to the right, each `a` an input of its own,
/// so that the stack of one description would need depth + 1 places.
ExprPtr deep_sum(int depth) {
  ExprPtr e = ident("a");
  for (int i = 0; i < depth; ++i) e = binary("+", ident("a"), std::move(e));
  return e;
}

Type vec_type() {
  Type t;
  t.kind = Type::Kind::Vec;
  return t;
}

const fuse::TypeOf every_vec = [](const Expr&) { return vec_type(); };
const fuse::Builtin every_builtin = [](const Expr& e) { return e.kind == Expr::Kind::Call; };

}  // namespace

TEST(cov_d_fuse, an_operation_too_deep_for_one_description_is_left_to_its_parts) {
  const ExprPtr shallow = deep_sum(10);
  fuse::Plan plan;
  CHECK(fuse::plan(*shallow, every_vec, every_builtin, plan));
  CHECK_EQ(plan.kernel.leaves.size(), std::size_t{11});
  const ExprPtr deep = deep_sum(70);
  CHECK(!fuse::plan(*deep, every_vec, every_builtin, plan));
}

TEST(cov_d_fuse, an_elementwise_call_of_a_deep_operation_takes_it_as_one_leaf) {
  const ExprPtr e = call("sqrt", deep_sum(70));
  fuse::Plan plan;
  CHECK(fuse::plan(*e, every_vec, every_builtin, plan));
  CHECK_EQ(plan.kernel.leaves.size(), std::size_t{1});
  CHECK(plan.kernel.leaves[0] == fuse::Leaf::Vector);
  CHECK_EQ(plan.kernel.shape, std::uint32_t{CONFORMA_MATH_MAP});
  CHECK(plan.kernel.gives == fuse::Gives::Vec);
  CHECK_EQ(plan.kernel.code.size(), std::size_t{3});  // INPUT 0, SQRT
  CHECK_EQ(plan.kernel.code[2], std::uint8_t{CONFORMA_MATH_SQRT});
}

TEST(cov_d_fuse, the_kernels_of_builtins_called_on_values) {
  fuse::Kernel k;
  const Span span{};
  CHECK(fuse::leaf_call("dot", 2, span, k));
  CHECK_EQ(k.shape, std::uint32_t{CONFORMA_MATH_SUM});
  CHECK(k.gives == fuse::Gives::Float);
  CHECK_EQ(k.joins.size(), std::size_t{1});
  CHECK(fuse::leaf_call("dot_accurate", 2, span, k));
  CHECK_EQ(k.shape, std::uint32_t{CONFORMA_MATH_SUM_ACCURATE});
  CHECK(fuse::leaf_call("norm", 1, span, k));
  CHECK_EQ(k.shape, std::uint32_t{CONFORMA_MATH_SUM_SQRT});
  CHECK(fuse::leaf_call("norm_accurate", 1, span, k));
  CHECK_EQ(k.shape, std::uint32_t{CONFORMA_MATH_SUM_ACCURATE_SQRT});
  CHECK(fuse::leaf_call("matvec", 2, span, k));
  CHECK_EQ(k.shape, std::uint32_t{CONFORMA_MATH_SUM});
  CHECK(k.gives == fuse::Gives::Vec);
  CHECK_EQ(k.first, std::size_t{1});
  CHECK(fuse::leaf_call("distances", 2, span, k));
  CHECK_EQ(k.shape, std::uint32_t{CONFORMA_MATH_SUM_SQRT});
  CHECK_EQ(k.code.size(), std::size_t{11});
  CHECK(fuse::leaf_call("dots", 2, span, k));
  CHECK(k.gives == fuse::Gives::Matrix);
  CHECK(k.leaves[1] == fuse::Leaf::Cols);
  CHECK_EQ(fuse::inputs_of(k), std::size_t{2});
  CHECK(!fuse::leaf_call("dot", 3, span, k));
  CHECK(!fuse::leaf_call("norm", 2, span, k));
  CHECK(!fuse::leaf_call("sum", 1, span, k));
}
