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

/* Operations on one value (math part three): what the elliptic geometry needs (the angle
 * acos(|<u, v>|), the chord angle 2 asin(c / 2), the field's exp(-d^2 / (2 sigma^2))) and
 * elementwise math on vectors (`abs(v)`, `sqrt(v)`, `exp(v)`, `acos(v)`, `asin(v)`). Each
 * pops one value and pushes one. ABS and SQRT are exact or correctly rounded; EXP, ACOS and
 * ASIN are the C library's std::exp, std::acos and std::asin, so a backend gives the CPU's
 * digits when it calls the same functions (another library may differ in the last place).
 * ACOS and ASIN first clip the value to [-1, 1]: -1 below -1, 1 above 1, a NaN stays NaN. */
enum {
  CONFORMA_MATH_ABS = 8,   /* a -> |a| */
  CONFORMA_MATH_SQRT = 9,  /* a -> sqrt(a) */
  CONFORMA_MATH_EXP = 10,  /* a -> exp(a) */
  CONFORMA_MATH_ACOS = 11, /* a -> acos(clip(a, -1, 1)) */
  CONFORMA_MATH_ASIN = 12  /* a -> asin(clip(a, -1, 1)) */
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
  CONFORMA_MATH_MAP = 0,      /* out[i] = item i, i < n (rows and cols are 1) */
  CONFORMA_MATH_SUM = 1,      /* out[r * cols + c] = the sum of the items i < n at (r, c) */
  CONFORMA_MATH_SUM_SQRT = 2, /* the same, then its square root */
  CONFORMA_MATH_SUM_ACCURATE = 3,     /* the sum, compensated (below) */
  CONFORMA_MATH_SUM_ACCURATE_SQRT = 4 /* the same, then its square root */
};

/* The accurate sums: the digits of a sum done in about twice the precision of a double,
 * rounded once (Ogita, Rump and Oishi's Dot2 and Sum2), in the order of a sum above.
 *  - When the description ends with MUL, the item is the product x * y of the two values
 *    under it, taken exactly: h = x * y and e = fma(x, y, -h), the C library's correctly
 *    rounded fused multiply-add. Otherwise the item is its value v, taken as v * 1.0
 *    (h = v, e = 0).
 *  - Each lane holds a pair (s, c), from (+0.0, +0.0): for each item, in order,
 *    s' = s + h and t = the rounding error of that addition (TwoSum: z = s' - s,
 *    t = (s - (s' - z)) + (h - z)), then c' = c + (t + e).
 *  - Pairs join as (a.s, a.c) + (b.s, b.c) = (a.s + b.s, (a.c + b.c) + t), t the rounding
 *    error of a.s + b.s: the lanes of a block in the tree of a sum, then the blocks in
 *    order, from (+0.0, +0.0).
 *  - The result is s + c (s itself when s is an infinity or a NaN, so that a sum that
 *    overflows is infinite as a plain sum is), then its square root for ACCURATE_SQRT.
 * A backend that cannot promise these digits (a GPU whose fma is not correctly rounded)
 * hands such a kernel back. */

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

/* The engine's own backends `gpu` and `qpu` are chains, resolved when a program names one
 * (`math { backend: qpu }`), each level giving way to the next when it is not available:
 *   gpu: the host's GPU device (below) -> the engine's Vulkan GPU (a build with CONFORMA_GPU,
 *        on a device that does 64-bit floats) -> the GPU's shader work simulated on the CPU;
 *   qpu: the host's QPU device -> the QPU's circuit simulated on the level `gpu` resolves to.
 * Every level runs the same kernels in the order of math.h, so `gpu` gives the CPU's digits
 * at every level, and `qpu` the same digits at every simulated level (those of its circuit).
 * The program asks which level it got with `math_backend()`. */
typedef struct conforma_math_device {
  /* 1 when the device can take kernels now: asked each time a program names its kind. */
  int (*available)(void* user);
  /* As conforma_math_vtable.run: 1 when it ran the kernel, 0 to hand it back to the CPU. */
  int (*run)(void* user, const conforma_math_kernel* kernel, double* out);
} conforma_math_device;

/* Puts a device of the host at the head of a chain: `kind` is "qpu" or "gpu". One device of
 * each kind: 1 on success, 0 if the kind is neither, a function is missing, or it is taken. */
int conforma_register_math_device(const char* kind, const conforma_math_device* device, void* user);

/* 0 keeps the chain `gpu` off the engine's own Vulkan GPU from then on (a program that names
 * `gpu` or `qpu` gets the next level); 1 lets it use it again, the default. Returns 1 when
 * this build and this machine have a Vulkan GPU the chain can use, else 0. */
int conforma_math_use_vulkan(int use);

/* The host's choice of backend: every program started from then on in this process offers its
 * kernels to it, in place of the one it names in `math { backend }`. The name is "cpu",
 * "shared", "gpu", "qpu" (a chain, resolved when each program starts) or a registered
 * backend's. NULL or "" withdraws the choice. Without a choice, the environment variable
 * CONFORMA_MATH chooses when it is set and not empty; without that, the program does.
 * Returns 1, or 0 (changing nothing) when the name is none of those. */
int conforma_math_choose(const char* name);

/* Runs a kernel on the CPU, from its description: what a backend calls for a kernel it
 * hands back, or to compare. Returns 1, or 0 if the description is not well formed (an
 * input or a scalar that is not there, an operation the stack cannot do, a shape that
 * does not fit the inputs). */
int conforma_math_cpu(const conforma_math_kernel* kernel, double* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* CONFORMA_MATH_H */
