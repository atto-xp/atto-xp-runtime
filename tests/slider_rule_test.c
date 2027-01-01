/* Compares the compiled Atto slider rule with the C expression it replaced. */
#include "../include/atto/slider_rule.c"
#include <assert.h>
#include <stdio.h>

static long compared;

static void compare(int64_t value, int64_t min, int64_t max) {
  const bool expected = !(value < min || value > max);
  assert(atto_attoxp_slider_rule_accepts(value, min, max) == expected);
  ++compared;
}

int main(void) {
  /* Every small case, also with min > max, which the wire check refuses. */
  for (int64_t min = -60; min <= 60; ++min)
    for (int64_t max = -60; max <= 60; ++max)
      for (int64_t value = -62; value <= 62; ++value) compare(value, min, max);
  /* Every combination of the values near a limit. */
  const int64_t edges[] = {
    INT64_MIN, INT64_MIN + 1, INT64_MIN + 1000000, (int64_t)INT32_MIN - 1, INT32_MIN,
    -1000001, -1000000, -1, 0, 1, 1000000, 1000001, INT32_MAX, (int64_t)INT32_MAX + 1,
    UINT32_MAX, (int64_t)UINT32_MAX + 1, INT64_MAX - 1000000, INT64_MAX - 1, INT64_MAX,
  };
  const size_t count = sizeof edges / sizeof edges[0];
  for (size_t v = 0; v < count; ++v)
    for (size_t lo = 0; lo < count; ++lo)
      for (size_t hi = 0; hi < count; ++hi) compare(edges[v], edges[lo], edges[hi]);
  printf("ATTOXP_SLIDER_RULE_MATCHES_C=PASS compared=%ld\n", compared);
  return 0;
}
