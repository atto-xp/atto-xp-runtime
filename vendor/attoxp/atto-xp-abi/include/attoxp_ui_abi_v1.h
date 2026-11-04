#ifndef ATTOXP_UI_ABI_V1_H
#define ATTOXP_UI_ABI_V1_H
/* Versioned C ABI. A linked native headless host engine lives in native/. */
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define ATTOXP_UI_MAJOR 1u
#define ATTOXP_UI_MINOR 0u
#define ATTOXP_UI_MAX_BYTES 65536u
#define ATTOXP_UI_MAX_OPS 256u

typedef enum axp_ui_result {
  AXP_UI_OK = 0,
  AXP_UI_QUEUED = 1,
  AXP_UI_BAD_ABI = 100,
  AXP_UI_BAD_ARGUMENT = 101,
  AXP_UI_STALE = 102,
  AXP_UI_WRONG_OWNER = 103,
  AXP_UI_WRONG_THREAD = 104,
  AXP_UI_CLOSED_SCENE = 105,
  AXP_UI_DENIED_CAPABILITY = 106,
  AXP_UI_QUOTA = 107,
  AXP_UI_REVISION = 108,
  AXP_UI_REENTRANT = 109,
  AXP_UI_QUARANTINED = 110,
  AXP_UI_UNSUPPORTED = 111
} axp_ui_result;

/* Never reinterpret as a pointer or as proof of actor capability.
 * Only the native table may bind nonce, generation, app, scene and actor. */
typedef struct axp_ui_handle_v1 {
  uint64_t nonce_hi;
  uint64_t nonce_lo;
  uint64_t generation;
} axp_ui_handle_v1;

typedef struct axp_ui_abi_v1 {
  uint32_t struct_size;
  uint16_t major;
  uint16_t minor;
  uint32_t reserved_zero;
} axp_ui_abi_v1;

typedef struct axp_ui_batch_v1 {
  uint32_t struct_size;
  uint32_t reserved_zero;
  axp_ui_handle_v1 scene;
  uint64_t expected_revision;
  uint64_t request_id;
  const uint8_t *encoded_data; /* borrowed during this call ONLY */
  uint32_t encoded_size;
  uint32_t operation_count;
} axp_ui_batch_v1;

/* Restrict M1 to explicit v1.0, not unreviewed minor-version assumptions. */
static inline int axp_ui_valid_version(const axp_ui_abi_v1 *abi) {
  return abi != 0 && abi->struct_size == sizeof(axp_ui_abi_v1) &&
    abi->major == ATTOXP_UI_MAJOR && abi->minor == ATTOXP_UI_MINOR &&
    abi->reserved_zero == 0;
}
static inline int axp_ui_valid_batch_shape(const axp_ui_batch_v1 *batch) {
  return batch != 0 && batch->struct_size == sizeof(axp_ui_batch_v1) &&
    batch->reserved_zero == 0 &&
    batch->scene.generation != 0 &&
    (batch->scene.nonce_hi != 0 || batch->scene.nonce_lo != 0) &&
    batch->encoded_data != 0 &&
    batch->encoded_size > 0 && batch->encoded_size <= ATTOXP_UI_MAX_BYTES &&
    batch->operation_count > 0 && batch->operation_count <= ATTOXP_UI_MAX_OPS;
}

/* Legacy unbound entrypoint is linked but always returns DENIED_CAPABILITY.
 * Working caller-authenticated native counter entrypoint: axp_host_apply_v1.
 * See attoxp_counter_engine_v1.h. Real UIKit/Android adapters remain separate. */
axp_ui_result axp_ui_submit_v1(const axp_ui_batch_v1 *batch);

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(axp_ui_handle_v1) == 24, "handle ABI changed");
_Static_assert(sizeof(axp_ui_abi_v1) == 12, "version ABI changed");
_Static_assert(sizeof(axp_ui_batch_v1) == 64, "batch ABI changed");
#endif
#ifdef __cplusplus
}
#endif
#endif
