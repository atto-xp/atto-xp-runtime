/* Linux native failure-injection proof against production axp_app_create().
 * Link the REAL app and handle table source with GNU --wrap controls. */
#if !defined(__linux__) || defined(__ANDROID__)
#error "Linux-only fault-injection test; do not use for other platform parity"
#endif
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../include/attoxp_app.h"
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

#if defined(NDEBUG)
#error "Security assertions must never be disabled"
#endif

static int fail_entropy_on_call, fail_allocation, fail_mutex_on_call;
static unsigned mutex_created, mutex_destroyed, injected_entropy_failures;
extern int __real_getentropy(void *buf, size_t len);
extern void *__real_calloc(size_t n, size_t size);
extern int __real_pthread_mutex_init(pthread_mutex_t *, const pthread_mutexattr_t *);
extern int __real_pthread_mutex_destroy(pthread_mutex_t *);

int __wrap_getentropy(void *buf, size_t len) {
  if (fail_entropy_on_call > 0 && --fail_entropy_on_call == 0) {
    injected_entropy_failures++;
    errno = EIO;
    return -1;
  }
  return __real_getentropy(buf, len);
}
void *__wrap_calloc(size_t n, size_t size) {
  if (fail_allocation) {
    fail_allocation = 0;
    return NULL;
  }
  return __real_calloc(n, size);
}
int __wrap_pthread_mutex_init(pthread_mutex_t *mu, const pthread_mutexattr_t *attr) {
  if (fail_mutex_on_call > 0 && --fail_mutex_on_call == 0) return EAGAIN;
  const int status = __real_pthread_mutex_init(mu, attr);
  if (status == 0) mutex_created++;
  return status;
}
int __wrap_pthread_mutex_destroy(pthread_mutex_t *mu) {
  const int status = __real_pthread_mutex_destroy(mu);
  if (status == 0) mutex_destroyed++;
  return status;
}
static void check_balance(const char *phase) {
  if (mutex_created != mutex_destroyed) {
    fprintf(stderr, "ATTOXP_NATIVE_CREATE_MUTEX_LEAK_DETECTED phase=%s init=%u destroy=%u\n",
            phase, mutex_created, mutex_destroyed);
    exit(93);
  }
}
static int64_t major(void) { return AXP_GUEST_ABI_MAJOR; }
static int64_t wrong_major(void) { return AXP_GUEST_ABI_MAJOR + 1; }
static int64_t minor(void) { return AXP_GUEST_ABI_MINOR; }
static int64_t init(void) { return 0; }
static int64_t update(int64_t s, int64_t a) { (void)a; return s; }
static int64_t count(int64_t s) { (void)s; return 1; }
static int64_t kind(int64_t s, int64_t i) { (void)s; (void)i; return AXP_NODE_COLUMN; }
static int64_t parent(int64_t s, int64_t i) { (void)s; (void)i; return -1; }
static int64_t action(int64_t s, int64_t i) { (void)s; (void)i; return 0; }
static int64_t text_len(int64_t s, int64_t i) { (void)s; (void)i; return 0; }
static int64_t text_byte(int64_t s, int64_t i, int64_t p) {
  (void)s; (void)i; (void)p; return 0;
}
static const axp_guest_v1 GUEST = {
  major, minor, init, update, count, kind,
  parent, action, text_len, text_byte
};
static int ui_thread(void *ctx) { (void)ctx; return 1; }
static void post_drain(void *ctx, axp_app *a) { (void)ctx; (void)a; }
static axp_ui_result create(void *ctx, uint32_t id, uint32_t kind,
                            uint32_t parent_id, const char *text,
                            const axp_ui_handle_v1 *token) {
  (void)ctx; (void)id; (void)kind; (void)parent_id; (void)text; (void)token;
  return AXP_UI_OK;
}
static axp_ui_result set_text(void *ctx, uint32_t id, const char *text) {
  (void)ctx; (void)id; (void)text; return AXP_UI_OK;
}
static axp_ui_result remove_node(void *ctx, uint32_t id) {
  (void)ctx; (void)id; return AXP_UI_OK;
}
static const axp_adapter_v1 ADAPTER = {
  sizeof(axp_adapter_v1), 0, NULL, ui_thread, post_drain,
  create, set_text, remove_node, NULL, NULL
};
int main(void) {
  /* Even invalid guest/adapter shape must clear a reusable output slot. */
  axp_app *app=(axp_app *)(uintptr_t)1;
  assert(axp_app_create(NULL, &ADAPTER, &app) == AXP_UI_BAD_ARGUMENT);
  assert(app == NULL);
  app=(axp_app *)(uintptr_t)1;
  assert(axp_app_create(&GUEST, NULL, &app) == AXP_UI_BAD_ARGUMENT);
  assert(app == NULL);
  app=(axp_app *)(uintptr_t)1;
  axp_adapter_v1 malformed=ADAPTER;
  malformed.struct_size=0;
  assert(axp_app_create(&GUEST, &malformed, &app) == AXP_UI_BAD_ARGUMENT);
  assert(app == NULL);
  assert(axp_app_create(&GUEST, &ADAPTER, NULL) == AXP_UI_BAD_ARGUMENT);
  axp_guest_v1 mismatched=GUEST;
  mismatched.abi_major=wrong_major;
  app=(axp_app *)(uintptr_t)1;
  assert(axp_app_create(&mismatched, &ADAPTER, &app) == AXP_UI_BAD_ABI);
  assert(app == NULL);
  malformed=ADAPTER;
  malformed.post_drain=NULL;
  app=(axp_app *)(uintptr_t)1;
  assert(axp_app_create(&GUEST, &malformed, &app) == AXP_UI_BAD_ARGUMENT);
  assert(app == NULL);
  check_balance("bad descriptor");

  /* Allocation denial must also clear the caller's output slot. */
  fail_allocation=1;
  app=(axp_app *)(uintptr_t)1;
  assert(axp_app_create(&GUEST, &ADAPTER, &app) == AXP_UI_QUOTA);
  if (app != NULL) {
    fputs("ATTOXP_NATIVE_CREATE_OUTPUT_NOT_CLEARED\n", stderr);
    return 94;
  }
  check_balance("allocation");
  for (int failing_call = 1; failing_call <= 2; ++failing_call) {
    app = (axp_app *)(uintptr_t)1;
    fail_mutex_on_call = failing_call;
    assert(axp_app_create(&GUEST, &ADAPTER, &app) == AXP_UI_QUOTA);
    assert(app == NULL);
    assert(fail_mutex_on_call == 0);
    check_balance(failing_call == 1 ? "queue mutex init" : "table mutex init");
  }
  /* Exercise each of the FOUR random identity generation stages, not
   * 32 repeats of only the first getentropy call. */
  for (int stage = 1; stage <= 4; ++stage) {
    for (int repetition = 0; repetition < 8; ++repetition) {
      fail_entropy_on_call=stage;
      app=(axp_app *)(uintptr_t)1;
      assert(axp_app_create(&GUEST, &ADAPTER, &app) == AXP_UI_QUOTA);
      if (app != NULL) {
        fputs("ATTOXP_NATIVE_CREATE_OUTPUT_NOT_CLEARED\n", stderr);
        return 94;
      }
      assert(fail_entropy_on_call == 0);
      assert(injected_entropy_failures == (unsigned)((stage-1)*8+repetition+1));
      check_balance("entropy stage");
    }
  }
  /* After repeated failures, a new app must still acquire/retire a scene. */
  assert(axp_app_create(&GUEST, &ADAPTER, &app) == AXP_UI_OK);
  assert(app != NULL);
  assert(axp_app_start(app) == AXP_UI_OK);
  assert(axp_app_revision(app) == 1);
  assert(axp_app_close(app) == AXP_UI_OK);
  axp_app_destroy(app);
  check_balance("success");
  printf("ATTOXP_NATIVE_CREATE_FAILURE_MUTEX_BALANCE=PASS init=%u destroy=%u\n",
         mutex_created, mutex_destroyed);
  puts("ATTOXP_NATIVE_CREATE_MUTEX_INIT_FAILURES=PASS");
  puts("ATTOXP_NATIVE_CREATE_FOUR_ENTROPY_STAGES=PASS");
  puts("ATTOXP_NATIVE_CREATE_OUTPUT_NULL_FAILURE=PASS");
  puts("ATTOXP_NATIVE_CREATE_SUCCESS_AFTER_ENTROPY_FAILURE=PASS");
  puts("ATTOXP_OFFICIAL_ATTO_COMPILER_GUEST=NOT_EXECUTED");
  return 0;
}
