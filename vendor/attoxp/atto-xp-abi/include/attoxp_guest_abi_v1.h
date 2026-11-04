#ifndef ATTOXP_GUEST_ABI_V1_H
#define ATTOXP_GUEST_ABI_V1_H
/* Guest ABI v1: what a compiled .atto application exports to the host.
 *
 * Every export takes and returns i64 scalars. A guest cannot hand the host a
 * pointer, closure, native view or string, so nothing it returns can be used
 * as authority: the runtime treats every value as untrusted and bounds-checks
 * it before use. Text crosses one byte at a time for the same reason.
 *
 * State is one i64 owned by the host and threaded through the pure reducer. */
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define AXP_GUEST_ABI_MAJOR 1
#define AXP_GUEST_ABI_MINOR 0

typedef enum axp_node_kind {
  AXP_NODE_COLUMN = 1,
  AXP_NODE_ROW = 2,
  AXP_NODE_TEXT = 3,
  AXP_NODE_BUTTON = 4
} axp_node_kind;

/* Function table over the guest's exports. A table rather than direct calls
 * keeps the runtime testable with hostile guests written in C. */
typedef struct axp_guest_v1 {
  int64_t (*abi_major)(void);
  int64_t (*abi_minor)(void);
  int64_t (*init)(void);
  int64_t (*update)(int64_t state, int64_t action);
  int64_t (*node_count)(int64_t state);
  int64_t (*node_kind)(int64_t state, int64_t node);
  /* Index of the parent, or -1 for the root. Must be less than `node`. */
  int64_t (*node_parent)(int64_t state, int64_t node);
  /* Action sent to update() when pressed; 0 means none. */
  int64_t (*node_action)(int64_t state, int64_t node);
  int64_t (*node_text_len)(int64_t state, int64_t node);
  int64_t (*node_text_byte)(int64_t state, int64_t node, int64_t pos);
} axp_guest_v1;

/* Provided by native/attoxp_guest_glue.c when linked against a compiled guest. */
const axp_guest_v1 *axp_guest_linked(void);

#ifdef __cplusplus
}
#endif
#endif
