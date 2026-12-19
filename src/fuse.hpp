// Conforma - which arithmetic on vectors and matrices becomes one fused kernel.
//
// The interpreter (src/ir.cpp, OpCode::Fused) and the C++ back end (src/codegen.cpp) plan a
// kernel the same way, here: a tree of `+ - * /`, unary `-` and the built-ins abs, sqrt, exp,
// acos and asin of a Vec, whose value is a Vec, and the built-ins dot, norm, dot_accurate,
// norm_accurate (an accurate sum, math.h), matvec, dots and distances (over such trees),
// become one description
// (conforma/math.h). What is not arithmetic on vectors - a variable, a call, a scalar worked
// out of numbers - is a leaf: it is worked out first, in the order the program has it, and
// the kernel reads it.
#pragma once

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <string>
#include <vector>

#include "conforma/ast.hpp"
#include "conforma/math.h"

namespace conforma::fuse {

/// What a leaf is: a vector (one item per i), a number, or a list of vectors that the
/// result's rows (or columns) follow.
enum class Leaf : std::uint8_t { Vector, Scalar, Rows, Cols };

/// What the kernel gives: a Vec, a Float, or a list of Vecs (`dots`).
enum class Gives : std::uint8_t { Vec, Float, Matrix };

/// Two vectors an operation joins: input `left` and input `right` (each the first vector of
/// its side) must have one size, or the operation at `span` fails.
struct Join {
  std::size_t left = 0;
  std::size_t right = 0;
  Span span;
};

/// A planned kernel: everything but the expressions of its leaves.
struct Kernel {
  std::string name;  ///< the operator, or the built-in: dot, norm, matvec, dots, distances
  std::uint32_t shape = CONFORMA_MATH_MAP;
  Gives gives = Gives::Vec;
  std::vector<std::uint8_t> code;
  std::vector<Leaf> leaves;  ///< in the order they are worked out; inputs and scalars are numbered apart
  std::vector<Join> joins;   ///< in the order the program does the operations
  std::size_t first = 0;     ///< the input whose size is the number of items (map, dot, norm)
  Span span;
};

/// A kernel and the expressions of its leaves.
struct Plan {
  Kernel kernel;
  std::vector<const ast::Expr*> exprs;
};

using TypeOf = std::function<Type(const ast::Expr&)>;
/// True when a call names a built-in (no function, actor, struct or variant of the program).
using Builtin = std::function<bool(const ast::Expr&)>;

/// The operation of the built-in `fn` on each item of a Vec (abs, sqrt, exp, acos, asin;
/// math part three), or 0.
inline std::uint8_t elementwise(const std::string& fn) {
  if (fn == "abs") return CONFORMA_MATH_ABS;
  if (fn == "sqrt") return CONFORMA_MATH_SQRT;
  if (fn == "exp") return CONFORMA_MATH_EXP;
  if (fn == "acos") return CONFORMA_MATH_ACOS;
  if (fn == "asin") return CONFORMA_MATH_ASIN;
  return 0;
}

namespace detail {

/// A call of abs, sqrt, exp, acos or asin of one Vec that names the built-in.
inline bool elementwise_call(const ast::Expr& e, const TypeOf& type_of, const Builtin& builtin) {
  return e.kind == ast::Expr::Kind::Call && e.args.size() == 1 && elementwise(e.text) != 0 &&
         type_of(*e.args[0]).kind == Type::Kind::Vec && builtin(e);
}

inline bool vector_op(const ast::Expr& e, const TypeOf& type_of, const Builtin& builtin) {
  if (type_of(e).kind != Type::Kind::Vec) return false;
  if (e.kind == ast::Expr::Kind::Binary) return e.text == "+" || e.text == "-" || e.text == "*" || e.text == "/";
  if (e.kind == ast::Expr::Kind::Unary) return e.text == "-";
  return elementwise_call(e, type_of, builtin);
}

/// A node of the tree: an input, a scalar, or an operation on one or two nodes.
struct Node {
  enum class Kind { Input, Scalar, Op } kind = Kind::Input;
  std::size_t index = 0;  ///< Input, Scalar: its number
  std::uint8_t op = 0;
  int a = -1, b = -1;
  bool vector = false;    ///< its value has one item per i
  std::size_t first = 0;  ///< a vector node: the first input under it
};

class Builder {
 public:
  Builder(Plan& plan, const TypeOf& type_of, const Builtin& builtin) : plan_(plan), type_of_(type_of), builtin_(builtin) {}

  int leaf(const ast::Expr& e, Leaf kind) {
    plan_.exprs.push_back(&e);
    plan_.kernel.leaves.push_back(kind);
    Node n;
    if (kind == Leaf::Scalar) {
      n.kind = Node::Kind::Scalar;
      n.index = scalars_++;
    } else {
      n.kind = Node::Kind::Input;
      n.index = inputs_++;
      n.vector = true;
      n.first = n.index;
    }
    nodes_.push_back(n);
    return static_cast<int>(nodes_.size() - 1);
  }

  int op(std::uint8_t code, int a, int b, Span span) {
    Node n;
    n.kind = Node::Kind::Op;
    n.op = code;
    n.a = a;
    n.b = b;
    const Node& x = nodes_[static_cast<std::size_t>(a)];
    if (b < 0) {
      n.vector = x.vector;
      n.first = x.first;
    } else {
      const Node& y = nodes_[static_cast<std::size_t>(b)];
      if (x.vector && y.vector) plan_.kernel.joins.push_back(Join{x.first, y.first, span});
      n.vector = x.vector || y.vector;
      n.first = x.vector ? x.first : y.first;
    }
    nodes_.push_back(n);
    return static_cast<int>(nodes_.size() - 1);
  }

  /// The tree of a Vec expression: its operations, down to its leaves.
  int tree(const ast::Expr& e) {
    if (!vector_op(e, type_of_, builtin_)) return leaf(e, Leaf::Vector);
    if (e.kind == ast::Expr::Kind::Unary) return op(CONFORMA_MATH_NEG, tree(*e.args[0]), -1, e.span);
    if (e.kind == ast::Expr::Kind::Call) return op(elementwise(e.text), tree(*e.args[0]), -1, e.span);
    const int a = side(*e.args[0]);
    const int b = side(*e.args[1]);
    const std::uint8_t code = e.text == "+"   ? CONFORMA_MATH_ADD
                              : e.text == "-" ? CONFORMA_MATH_SUB
                              : e.text == "*" ? CONFORMA_MATH_MUL
                                              : CONFORMA_MATH_DIV;
    return op(code, a, b, e.span);
  }

  /// A side of an operation: a vector tree, or a number worked out once.
  int side(const ast::Expr& e) { return type_of_(e).kind == Type::Kind::Vec ? tree(e) : leaf(e, Leaf::Scalar); }

  void emit(int at) {
    const Node& n = nodes_[static_cast<std::size_t>(at)];
    std::vector<std::uint8_t>& code = plan_.kernel.code;
    switch (n.kind) {
      case Node::Kind::Input:
        code.push_back(CONFORMA_MATH_INPUT);
        code.push_back(static_cast<std::uint8_t>(n.index));
        break;
      case Node::Kind::Scalar:
        code.push_back(CONFORMA_MATH_SCALAR);
        code.push_back(static_cast<std::uint8_t>(n.index));
        break;
      case Node::Kind::Op:
        emit(n.a);
        if (n.b >= 0) emit(n.b);
        code.push_back(n.op);
        break;
    }
  }

  std::size_t first(int at) const { return nodes_[static_cast<std::size_t>(at)].first; }
  bool fits() const { return inputs_ <= 256 && scalars_ <= 256; }

 private:
  Plan& plan_;
  const TypeOf& type_of_;
  const Builtin& builtin_;
  std::vector<Node> nodes_;
  std::size_t inputs_ = 0;
  std::size_t scalars_ = 0;
};

/// The stack a description needs stays within what math.h allows (64 places).
inline bool shallow(const std::vector<std::uint8_t>& code) {
  std::size_t depth = 0;
  for (std::size_t pc = 0; pc < code.size(); ++pc) {
    if (code[pc] == CONFORMA_MATH_INPUT || code[pc] == CONFORMA_MATH_SCALAR) {
      ++pc;
      if (++depth > 64) return false;
    } else if (code[pc] != CONFORMA_MATH_NEG && (code[pc] < CONFORMA_MATH_ABS || code[pc] > CONFORMA_MATH_ASIN)) {
      --depth;  // an operation on two values
    }
  }
  return true;
}

}  // namespace detail

namespace detail {

/// A call of a built-in: each Vec argument a tree of its own when `trees`, else a leaf.
inline bool call(const ast::Expr& e, const TypeOf& type_of, const Builtin& builtin, bool trees, Plan& out) {
  out = Plan{};
  Kernel& k = out.kernel;
  k.span = e.span;
  k.name = e.text;
  Builder b(out, type_of, builtin);
  const std::string& fn = e.text;
  // An argument taken as a Vec (a List<Float> is one): a tree when it is arithmetic on vectors.
  const auto vector = [&](std::size_t i) {
    return trees && type_of(*e.args[i]).kind == Type::Kind::Vec ? b.tree(*e.args[i]) : b.leaf(*e.args[i], Leaf::Vector);
  };
  if ((fn == "dot" || fn == "dot_accurate") && e.args.size() == 2) {
    const int x = vector(0);
    const int y = vector(1);
    const int root = b.op(CONFORMA_MATH_MUL, x, y, e.span);
    k.shape = fn == "dot" ? CONFORMA_MATH_SUM : CONFORMA_MATH_SUM_ACCURATE;
    k.gives = Gives::Float;
    k.first = b.first(root);
    b.emit(root);
  } else if ((fn == "norm" || fn == "norm_accurate") && e.args.size() == 1) {
    const int x = vector(0);
    k.shape = fn == "norm" ? CONFORMA_MATH_SUM_SQRT : CONFORMA_MATH_SUM_ACCURATE_SQRT;
    k.gives = Gives::Float;
    k.first = b.first(x);
    b.emit(x);  // x * x: the tree twice, its leaves worked out once
    b.emit(x);
    k.code.push_back(CONFORMA_MATH_MUL);
  } else if ((fn == "matvec" || fn == "distances") && e.args.size() == 2) {
    const int m = b.leaf(*e.args[0], Leaf::Rows);
    const int x = vector(1);
    k.gives = Gives::Vec;
    k.first = b.first(x);
    if (fn == "matvec") {
      k.shape = CONFORMA_MATH_SUM;
      b.emit(m);
      b.emit(x);
      k.code.push_back(CONFORMA_MATH_MUL);
    } else {  // (m_r - q) * (m_r - q), the square root of its sum
      k.shape = CONFORMA_MATH_SUM_SQRT;
      for (int twice = 0; twice < 2; ++twice) {
        b.emit(m);
        b.emit(x);
        k.code.push_back(CONFORMA_MATH_SUB);
      }
      k.code.push_back(CONFORMA_MATH_MUL);
    }
  } else if (elementwise_call(e, type_of, builtin)) {  // the argument a leaf: always fits
    const int x = vector(0);
    const int root = b.op(elementwise(fn), x, -1, e.span);
    k.shape = CONFORMA_MATH_MAP;
    k.gives = Gives::Vec;
    k.first = b.first(root);
    b.emit(root);
  } else if (fn == "dots" && e.args.size() == 2) {
    const int x = b.leaf(*e.args[0], Leaf::Rows);
    const int y = b.leaf(*e.args[1], Leaf::Cols);
    k.shape = CONFORMA_MATH_SUM;
    k.gives = Gives::Matrix;
    b.emit(x);
    b.emit(y);
    k.code.push_back(CONFORMA_MATH_MUL);
  } else {
    return false;
  }
  return b.fits() && k.code.size() <= 4096 && shallow(k.code);
}

}  // namespace detail

/// The plan for `e` when it is arithmetic on vectors that a kernel runs: an operation whose
/// value is a Vec (abs, sqrt, exp, acos and asin of a Vec among them), or a call of the
/// built-in dot, norm, matvec, dots or distances (`builtin(e)`: the call names no function of
/// the program). False otherwise. An operation too large for one description (more than 256
/// inputs or scalars, or a stack deeper than 64) is left to its parts; a call of a built-in
/// always has a plan, its arguments leaves when need be.
inline bool plan(const ast::Expr& e, const TypeOf& type_of, const Builtin& builtin, Plan& out) {
  if (detail::vector_op(e, type_of, builtin)) {
    out = Plan{};
    Kernel& k = out.kernel;
    k.span = e.span;
    k.name = e.text;
    detail::Builder b(out, type_of, builtin);
    const int root = b.tree(e);
    k.shape = CONFORMA_MATH_MAP;
    k.gives = Gives::Vec;
    k.first = b.first(root);
    b.emit(root);
    if (b.fits() && k.code.size() <= 4096 && detail::shallow(k.code)) return true;
    if (e.kind != ast::Expr::Kind::Call) return false;  // an elementwise call: its argument a leaf
  }
  if (e.kind != ast::Expr::Kind::Call || !builtin(e)) return false;
  return detail::call(e, type_of, builtin, true, out) || detail::call(e, type_of, builtin, false, out);
}

/// The kernel of a call of the built-in `fn` whose arguments are values already (a call the
/// interpreter's built-ins get: from a compiled program that holds the arguments boxed).
/// False when `fn` is none of dot, norm, dot_accurate, norm_accurate, matvec, dots, distances,
/// or `arity` is not its own.
inline bool leaf_call(const std::string& fn, std::size_t arity, Span span, Kernel& k) {
  k = Kernel{};
  k.name = fn;
  k.span = span;
  using L = Leaf;
  const auto code = [&](std::initializer_list<std::uint8_t> ops) { k.code.assign(ops); };
  if ((fn == "dot" || fn == "dot_accurate") && arity == 2) {
    k.leaves = {L::Vector, L::Vector};
    k.joins = {Join{0, 1, span}};
    k.shape = fn == "dot" ? CONFORMA_MATH_SUM : CONFORMA_MATH_SUM_ACCURATE;
    k.gives = Gives::Float;
    code({CONFORMA_MATH_INPUT, 0, CONFORMA_MATH_INPUT, 1, CONFORMA_MATH_MUL});
  } else if ((fn == "norm" || fn == "norm_accurate") && arity == 1) {
    k.leaves = {L::Vector};
    k.shape = fn == "norm" ? CONFORMA_MATH_SUM_SQRT : CONFORMA_MATH_SUM_ACCURATE_SQRT;
    k.gives = Gives::Float;
    code({CONFORMA_MATH_INPUT, 0, CONFORMA_MATH_INPUT, 0, CONFORMA_MATH_MUL});
  } else if ((fn == "matvec" || fn == "distances") && arity == 2) {
    k.leaves = {L::Rows, L::Vector};
    k.first = 1;
    k.gives = Gives::Vec;
    if (fn == "matvec") {
      k.shape = CONFORMA_MATH_SUM;
      code({CONFORMA_MATH_INPUT, 0, CONFORMA_MATH_INPUT, 1, CONFORMA_MATH_MUL});
    } else {
      k.shape = CONFORMA_MATH_SUM_SQRT;
      code({CONFORMA_MATH_INPUT, 0, CONFORMA_MATH_INPUT, 1, CONFORMA_MATH_SUB, CONFORMA_MATH_INPUT, 0, CONFORMA_MATH_INPUT, 1,
            CONFORMA_MATH_SUB, CONFORMA_MATH_MUL});
    }
  } else if (fn == "dots" && arity == 2) {
    k.leaves = {L::Rows, L::Cols};
    k.shape = CONFORMA_MATH_SUM;
    k.gives = Gives::Matrix;
    code({CONFORMA_MATH_INPUT, 0, CONFORMA_MATH_INPUT, 1, CONFORMA_MATH_MUL});
  } else {
    return false;
  }
  return true;
}

/// How many inputs and scalars a kernel has.
inline std::size_t inputs_of(const Kernel& k) {
  std::size_t n = 0;
  for (const Leaf leaf : k.leaves) n += leaf == Leaf::Scalar ? 0 : 1;
  return n;
}

}  // namespace conforma::fuse
