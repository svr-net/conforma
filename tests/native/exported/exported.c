/* Calls the functions exported.conforma exports, from C: tests/native.sh builds the
 * program with `conforma build --lib` (exported.a, exported.h), compiles this file and
 * links the two. It prints what exported.js prints, the lines of exported.expected. */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "exported.h"

/* What went wrong in the last call, or "ok". */
static void report(void) {
  const char* error = conforma_error();
  fputs(error != NULL ? error : "ok\n", stdout);
}

int main(void) {
  printf("add: %" PRId64 "\n", add(40, 2));

  const char* name = "world";
  size_t n = greet(name, strlen(name));
  printf("greet: %.*s\n", (int)n, (const char*)conforma_result());

  const double xs[] = {1.0, 2.0, 3.0, 4.0};
  printf("mean: %g\n", mean(xs, 4));

  const float fs[] = {0.5f, 1.5f, 2.25f};
  n = scaled(fs, 3, 2.0f);
  const float* out = (const float*)conforma_result();
  printf("scaled:");
  for (size_t i = 0; i < n; ++i) printf(" %g", out[i]);
  printf("\n");

  const uint8_t data[] = {1, 2, 3, 250};
  printf("sum: %" PRIu32 "\n", sum(data, 4));

  n = utf8("hé", strlen("hé"));
  const uint8_t* bytes = (const uint8_t*)conforma_result();
  printf("utf8:");
  for (size_t i = 0; i < n; ++i) printf(" %u", bytes[i]);
  printf("\n");

  printf("is_even: %s %s\n", is_even(-4) ? "true" : "false", is_even(7) ? "true" : "false");
  printf("next: %" PRIu64 "\n", next(UINT64_C(9223372036854775807)));
  int64_t first = deposit(5);
  printf("deposit: %" PRId64 " %" PRId64 "\n", first, deposit(7));
  note("from the host", strlen("from the host"));

  const int64_t two[] = {1, 2};
  printf("third: %" PRId64 "\n", third(two, 2));
  report();
  const int64_t again = add(1, 2);
  report();
  printf("add again: %" PRId64 "\n", again);

  conforma_close();
  report();
  printf("after close: %" PRId64 "\n", deposit(1));
  conforma_close();
  return 0;
}
