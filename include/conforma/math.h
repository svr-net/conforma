/* Conforma - fused math kernels: one description of a kernel that every backend runs.
 *
 * A program's arithmetic on vectors and matrices (`a * x + y`, `dot`, `norm`, `matvec`,
 * `dots`, `distances`) is compiled into kernels. A kernel is one pass over its items that
 * makes no list in between, and it is described in the same way for every backend: its
 * inputs, its scalars, and what is done to one item, as operations in postfix order. The
 * built-in CPU backend runs it; a backend registered by name (`math { backend: name }` in
 * the program) is offered every kernel first and may run it on a GPU, a QPU or another
 * CPU, or hand it back to the CPU.
 *
 * The order of a sum is part of the language, so that a backend that keeps it gives the
 * same digits as the CPU:
 *  - the items 0 .. n-1 are taken in blocks of CONFORMA_MATH_BLOCK items, in order;
 *  - in a block, item i goes to lane i mod CONFORMA_MATH_LANES (8); each lane adds its
 *    items in order, starting from +0.0, and the block's sum is
 *    ((lane0 + lane1) + (lane2 + lane3)) + ((lane4 + lane5) + (lane6 + lane7));
 *  - the sum is +0.0, plus the sum of block 0, plus that of block 1, ... in order.
 * An item is computed with the operations of the description, in their order, each
 * rounded to a double (no fused multiply-add).
 */
#ifndef CONFORMA_MATH_H
#define CONFORMA_MATH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The operations on one item, in postfix order, on a stack of doubles. */
enum {
  CONFORMA_MATH_INPUT = 1,  /* followed by one byte k: pushes the item of input k */
  CONFORMA_MATH_SCALAR = 2, /* followed by one byte k: pushes scalar k */
  CONFORMA_MATH_ADD = 3,    /* a b -> a + b */
  CONFORMA_MATH_SUB = 4,    /* a b -> a - b */
  CONFORMA_MATH_MUL = 5,    /* a b -> a * b */
  CONFORMA_MATH_DIV = 6,    /* a b -> a / b */
  CONFORMA_MATH_NEG = 7     /* a -> -a */
};

/* The index an input follows: i (along a vector), r (the rows of the result) or c (its
 * columns). */
enum {
  CONFORMA_MATH_VECTOR = 0, /* data[i] */
  CONFORMA_MATH_BY_ROW = 1, /* rows[r][i]: a matrix, one pointer per row of the result */
  CONFORMA_MATH_BY_COL = 2  /* rows[c][i]: a matrix, one pointer per column of the result */
};

/* What is made of the items. */
enum {
  CONFORMA_MATH_MAP = 0,     /* out[i] = item i, i < n (rows and cols are 1) */
  CONFORMA_MATH_SUM = 1,     /* out[r * cols + c] = the sum of the items i < n at (r, c) */
  CONFORMA_MATH_SUM_SQRT = 2 /* the same, then its square root */
};

#define CONFORMA_MATH_LANES 8
#define CONFORMA_MATH_BLOCK 4096

typedef struct conforma_math_input {
  uint32_t axis;             /* CONFORMA_MATH_VECTOR, _BY_ROW or _BY_COL */
  const double* data;        /* VECTOR: n items */
  const double* const* rows; /* BY_ROW: `rows` pointers, BY_COL: `cols` pointers, each to n items */
} conforma_math_input;

typedef struct conforma_math_kernel {
  uint32_t shape; /* CONFORMA_MATH_MAP, _SUM or _SUM_SQRT */
  const uint8_t* code;
  size_t code_size;
  const conforma_math_input* inputs;
  size_t n_inputs;
  const double* scalars;
  size_t n_scalars;
  size_t n;    /* items along i */
  size_t rows; /* 1 when no input is BY_ROW */
  size_t cols; /* 1 when no input is BY_COL */
} conforma_math_kernel;

typedef struct conforma_math_vtable {
  /* Runs the kernel into out: n items for MAP, rows * cols for a sum. Returns 1 when it ran
   * it, 0 to hand it back to the CPU (having written nothing that matters). Called from the
   * thread that runs the code, and from several threads at once when several actors
   * compute: it must be re-entrant. */
  int (*run)(void* user, const conforma_math_kernel* kernel, double* out);
} conforma_math_vtable;

/* Registers a backend. 1 on success; 0 if the name is empty, is not a name (letters,
 * digits, `_`), is `cpu` or `shared`, or is taken. */
int conforma_register_math(const char* name, const conforma_math_vtable* vtable, void* user);

/* Runs a kernel on the CPU, from its description: what a backend calls for a kernel it
 * hands back, or to compare. Returns 1, or 0 if the description is not well formed (an
 * input or a scalar that is not there, an operation the stack cannot do, a shape that
 * does not fit the inputs). */
int conforma_math_cpu(const conforma_math_kernel* kernel, double* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* CONFORMA_MATH_H */
