/* Calls the functions webgpu_qpu.conforma exports, from C: tests/native.sh builds the library
 * (conforma build --lib), compiles this file and links the two. It prints what webgpu_qpu.js
 * prints in Node.js, the lines of webgpu_qpu.expected. */
#include <stdint.h>
#include <stdio.h>

#include "webgpu_qpu.h"

int main(void) {
  size_t n = level();
  printf("level: %.*s\n", (int)n, (const char*)conforma_result());
  const int64_t sizes[] = {1, 9, 4097, 9001};
  for (int i = 0; i < 4; ++i) {
    n = kernels(sizes[i]);
    printf("%.*s\n", (int)n, (const char*)conforma_result());
  }
  return 0;
}
