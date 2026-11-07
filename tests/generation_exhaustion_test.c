/*
 * Native source-level adversarial boundary test. Import the actual C runtime
 * translation unit (including its private token issuer), not a reference mock.
 * In production the issuer is UI-thread-only; this single-thread test probes
 * values unreachable by normal 40,000-transition smoke tests.
 */
#include "../native/attoxp_app.c"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>

static int test_last_two_generations(void) {
  axp_app app = {0};
  assert(axp_mutex_init(&app.queue_mu) == 0);
  app.next_press_generation = UINT64_MAX - 1;
  axp_handle token = {0};
  assert(open_press_token(&app, 1, &token) == AXP_UI_OK);
  assert(token.generation == UINT64_MAX);
  assert(app.next_press_generation == UINT64_MAX);
  assert(find_press_token(&app, token) == 1);
  axp_handle sentinel = {12, 34, 56};
  const axp_handle expected_sentinel = sentinel;
  if (open_press_token(&app, 2, &sentinel) != AXP_UI_QUOTA) {
    fputs("GENERATION_WRAP_VIOLATION\n", stderr);
    return 99;
  }
  assert(app.next_press_generation == UINT64_MAX);
  assert(sentinel.nonce_hi == expected_sentinel.nonce_hi);
  assert(sentinel.nonce_lo == expected_sentinel.nonce_lo);
  assert(sentinel.generation == expected_sentinel.generation);
  assert(app.press_tokens[2].generation == 0);
  assert(find_press_token(&app, token) == 1);
  /* Every further issue remains denied, not reset to generation 1. */
  assert(open_press_token(&app, 2, &sentinel) == AXP_UI_QUOTA);
  assert(axp_mutex_destroy(&app.queue_mu) == 0);
  puts("ATTOXP_NATIVE_GENERATION_NO_WRAP_PASS");
  return 0;
}

int main(void) { return test_last_two_generations(); }
