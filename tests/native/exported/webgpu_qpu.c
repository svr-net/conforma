/* Calls the functions webgpu_qpu.conforma exports, from C: tests/native.sh builds the library
 * (conforma build --lib), compiles this file and links the two. It prints what webgpu_qpu.js
 * prints in Node.js, the lines of webgpu_qpu.expected: its kernels on the level the program names,
 * then on the CPU, the host's choice. */
#include <stdint.h>
#include <stdio.h>

#include "webgpu_qpu.h"

/* The host's choice of math backend (conforma/math.h), in the library beside the program's
 * functions. */
int conforma_math_choose(const char* name);

static void calls(void) {
  size_t n = level();
  printf("level: %.*s\n", (int)n, (const char*)conforma_result());
  const int64_t sizes[] = {1, 9, 4097, 9001};
  for (int i = 0; i < 4; ++i) {
    n = kernels(sizes[i]);
    printf("%.*s\n", (int)n, (const char*)conforma_result());
  }
}

int main(void) {
  calls();
  /* The same kernels where the host chooses the CPU's compiled loops, the digits the other
   * levels are held to: the program ends, and the next call starts it on the host's choice. */
  conforma_close();
  if (!conforma_math_choose("cpu")) return 1;
  calls();
  conforma_close();
  return 0;
}
