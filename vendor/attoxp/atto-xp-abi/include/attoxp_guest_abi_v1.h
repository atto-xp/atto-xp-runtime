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

/* Node kinds. Kinds are additive within v1.0: hosts fail closed on unknown
 * kinds, old guests never emit the new ones, and `axp_app_create` keeps its
 * strict major/minor equality check, so no minor bump is required. */
typedef enum axp_node_kind {
  AXP_NODE_COLUMN = 1,
  AXP_NODE_ROW = 2,
  AXP_NODE_TEXT = 3,
  AXP_NODE_BUTTON = 4,
  /* Interactive like BUTTON: text carries "0" or "1"; a press sends the
   * node's action to update() and the guest reducer decides the toggle. */
  AXP_NODE_SWITCH = 5,
  /* Text carries "value min max" as decimal integers, for example "42 0 100".
   * The action is the first of a block with one action per value: when the
   * user picks v, update() gets action + (v - min). An action of 0 makes the
   * slider read-only. See docs/SLIDER.md. */
  AXP_NODE_SLIDER = 6,
  /* One line of text the user can edit. The host keeps what the user types.
   * Text carries "label\nrevision\ncontents"; the host shows `contents` when
   * the field first appears and when the revision changes. The action is the
   * first of a block of AXP_FIELD_ACTIONS. See docs/TEXT_FIELD.md. */
  AXP_NODE_FIELD = 7
} axp_node_kind;

/* A field whose action is A sends update() these actions. New text arrives as
 * A + AXP_FIELD_START, then A + AXP_FIELD_BYTE + b for each byte b (1 to 255),
 * then A + AXP_FIELD_END. Enter is A + AXP_FIELD_ENTER. */
#define AXP_FIELD_START 0
#define AXP_FIELD_BYTE 1
#define AXP_FIELD_END 257
#define AXP_FIELD_ENTER 258
#define AXP_FIELD_ACTIONS 259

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
