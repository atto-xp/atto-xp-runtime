#ifndef ATTOXP_APP_H
#define ATTOXP_APP_H
/* The AttoXP application runtime: drives a compiled .atto guest and commits its
 * view to a platform adapter.
 *
 *   guest (pure i64 exports) -> pull view -> diff -> wire batch
 *     -> copy + validate whole batch -> commit on UI thread -> adapter widgets
 *   native press -> token check -> bounded queue -> recheck on UI thread
 *     -> guest update -> render
 *
 * Threading: everything except axp_app_press, axp_app_press_slider, axp_dispatch_cancel and
 * axp_app_pending_dispatches runs on the UI thread. Adapters must not call
 * back into the app except axp_app_press, axp_app_press_slider and axp_app_edit, or consume
 * v2 dispatch tickets by settle/cancel. Producer threads must be stopped and joined before destroy.
 * Legacy v1 post_drain(raw app*) remains caller-quiescence-only; prefer
 * v3 for retry-safe and duplicate-safe value-ticket callbacks. */
#include <stddef.h>
#include <stdint.h>
#include "attoxp_guest_abi_v1.h"
#include "attoxp_ui_abi_v1.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct axp_app axp_app;
/* One owned callback claim. A successful settlement or cancellation consumes
 * the ticket exactly once; never use a consumed pointer again. */
typedef struct axp_dispatch_ticket axp_dispatch_ticket;

typedef struct axp_adapter_v1 {
  uint32_t struct_size;
  uint32_t reserved_zero;
  void *ctx;
  int (*is_ui_thread)(void *ctx);
  /* Schedule axp_app_drain on the UI thread. May be called from any thread and
   * must not run the drain synchronously. */
  void (*post_drain)(void *ctx, axp_app *app);
  /* `text` is NUL-terminated valid UTF-8, borrowed for this call. Append to
   * `parent` (0 = scene root). `press_token` is non-NULL only for buttons,
   * switches, sliders and fields. Keep its value and hand it to axp_app_press from the
   * native callback, or to axp_app_press_slider for a slider. A switch's `text`
   * is "0" or "1"; read a slider's with axp_wire_parse_slider. The guest decides
   * the new state, which comes back through set_text. Read a field's with
   * axp_wire_parse_field: show its contents at create, and after set_text only if
   * the revision changed. They are what the user should see, including typing the
   * guest has not handled yet. Report typing with axp_app_edit. Return AXP_UI_UNSUPPORTED for a kind the
   * adapter cannot draw. */
  axp_ui_result (*create_node)(void *ctx, uint32_t id, uint32_t kind, uint32_t parent,
                               const char *text, const axp_ui_handle_v1 *press_token);
  axp_ui_result (*set_text)(void *ctx, uint32_t id, const char *text);
  axp_ui_result (*remove_node)(void *ctx, uint32_t id);
  void (*committed)(void *ctx, uint64_t revision);
  /* The app is dead from here on. Show an error state; do not call back. */
  void (*quarantined)(void *ctx, axp_ui_result why);
} axp_adapter_v1;

/* Opt-in asynchronous lifetime-safe scheduler. Keep the v1 prefix binary
 * identical. A v2 adapter MUST set base.struct_size = sizeof(axp_adapter_v2),
 * and provide post_drain_ticket; base.post_drain is ignored. The posted ticket
 * pins the application until the adapter calls settle or cancel exactly once.
 * A callback MUST NOT run synchronously inside post_drain_ticket. */
typedef struct axp_adapter_v2 {
  axp_adapter_v1 base;
  void (*post_drain_ticket)(void *ctx, axp_dispatch_ticket *ticket);
} axp_adapter_v2;

/* Process-owned, generation-fenced value ticket. No native address or app
 * pointer is exposed to scheduler queues. Never interpret these numbers as
 * pointers, and reject an all-zero token. */
typedef struct axp_dispatch_value_v3 {
  uint64_t nonce_hi, nonce_lo, generation;
} axp_dispatch_value_v3;

typedef struct axp_adapter_v3 {
  axp_adapter_v2 base; /* full v1/v2 ABI prefix remains byte-for-byte */
  /* Must acknowledge ownership with AXP_UI_OK; a non-OK result causes
   * automatic event withdrawal and claim retirement. */
  axp_ui_result (*post_drain_value)(void *ctx, axp_dispatch_value_v3 token);
} axp_adapter_v3;

/* Exactly one caller may win a terminal transition on any v3 token.
 * SUCCESS consumes the token; all subsequent uses return AXP_UI_STALE,
 * including after the native app allocation has been reclaimed. No v3
 * operation dereferences a pointer supplied by a scheduler callback.
 * WRONG_THREAD/REENTRANT and AXP_UI_QUEUED from settle leave the token
 * pending for retry. QUEUED means an earlier press on this scene has not
 * settled/cancelled. V3 guest effects execute in admission FIFO order,
 * regardless of native callback delivery order. Native adapters must
 * retry deferred values asynchronously after predecessors advance; do
 * not spin/reenter the event loop synchronously. */
axp_ui_result axp_dispatch_value_settle(axp_dispatch_value_v3 token);
axp_ui_result axp_dispatch_value_cancel(axp_dispatch_value_v3 token);

/* Called by an owned asynchronous ticket on the UI thread. Consumes the
 * ticket on OK, CLOSED_SCENE or QUARANTINED. Wrong-thread leaves it owned,
 * so the caller can retry on the UI thread or cancel from any thread. */
axp_ui_result axp_dispatch_settle(axp_dispatch_ticket *ticket);
/* Any thread; consumes one pending ticket without running guest callbacks. */
void axp_dispatch_cancel(axp_dispatch_ticket *ticket);
/* Any thread, before axp_app_destroy. Counts outstanding v2 callback claims. */
uint32_t axp_app_pending_dispatches(axp_app *app);

/* Negotiates the guest ABI and allocates. Does not call the guest's init.
 * If out is non-NULL, it is set to NULL before validation; every failure
 * leaves it NULL and releases each successfully initialized native resource. */
axp_ui_result axp_app_create(const axp_guest_v1 *guest, const axp_adapter_v1 *adapter,
                             axp_app **out);
/* Runs guest init and commits the first view. */
axp_ui_result axp_app_start(axp_app *app);
/* Any thread. Returns AXP_UI_QUEUED once admitted; the token is checked again
 * on the UI thread because the button may be gone by then. */
axp_ui_result axp_app_press(axp_app *app, axp_ui_handle_v1 token);
/* The same for a slider, with the value the user picked. Call it when the user
 * lets go, not during the drag. A slider refuses axp_app_press and every other
 * kind refuses this, with AXP_UI_BAD_ARGUMENT. AXP_UI_STALE also covers a value
 * outside the slider's current range. */
axp_ui_result axp_app_press_slider(axp_app *app, axp_ui_handle_v1 token, int64_t value);
/* UI thread. Call it after every change the user makes to a field, with the whole
 * text and the revision the widget shows. Also call it before a press, so a button
 * never acts on old text. Enter is axp_app_press with the field's token. Returns
 * AXP_UI_QUEUED, or AXP_UI_OK if the text is not new. AXP_UI_STALE means the guest
 * has replaced the text. On AXP_UI_QUOTA keep the text on screen and call again
 * after the next commit. The text must pass axp_wire_valid_line and fit in
 * AXP_UI_MAX_FIELD_BYTES. */
axp_ui_result axp_app_edit(axp_app *app, axp_ui_handle_v1 token, int64_t revision,
                           const char *text, size_t len);
/* UI thread, also from create_node. A number that names the token's field and stays
 * the same when its node is rebuilt, or 0 if the token is not a live field's. An
 * adapter uses it to keep the same native widget, and so the cursor, the keyboard
 * and unfinished input, when a commit removes a field and creates it again. */
int64_t axp_app_field(axp_app *app, axp_ui_handle_v1 token);
axp_ui_result axp_app_drain(axp_app *app);
/* Applies an externally encoded batch. Needs the host's app pointer: the bare
 * axp_ui_submit_v1 has no trusted caller context and stays fail-closed in atto-xp-abi. */
axp_ui_result axp_app_submit(axp_app *app, const axp_ui_batch_v1 *batch);
/* Invalidates every token before the adapter tears down native views. */
axp_ui_result axp_app_close(axp_app *app);
/* Owner-thread destruction, only after close and after the adapter has
 * detached external callback sources (so no *new* caller can enter an app
 * pointer). Legacy v1 post_drain callbacks hold an in-flight reservation
 * through the call, so destruction blocks until those return; such callbacks
 * MUST be bounded/nonblocking and MUST NOT synchronously wait for this same
 * owner thread. v2 dispatch tickets instead relinquish the owner's app
 * reference immediately and the allocation is reclaimed automatically by the
 * final ticket settlement. v3 value tickets carry no app pointer at all.
 * Do NOT use app after this call, even if outstanding tickets remain. */
void axp_app_destroy(axp_app *app);

/* ---- screens of an app process ----
 *
 * An app can also be a whole Atto process that shows one or more screens. Such an axp_app
 * has no guest. It is one screen: axp_app_show gives it the next view, and what the user
 * does goes to `event`. Everything here runs on the UI thread, an event is passed on
 * inside the native callback, and nothing waits for the process, so axp_app_drain and
 * post_drain are not used. attoxp_process.h builds on this. */
typedef struct axp_screen_node {
  uint32_t kind;   /* axp_node_kind */
  uint32_t parent; /* 0 for the first node, else the place of an earlier node from 1 */
  /* Names an interactive node, 0 for the others. The same number means the same control
   * in the next view. Fields and sliders follow the rules of the guest ABI for blocks. */
  int64_t action;
  const uint8_t *text; /* as in the guest ABI; borrowed for the call */
  uint32_t text_len;
} axp_screen_node;

typedef enum axp_screen_event_kind {
  AXP_SCREEN_PRESSED = 1, /* a button, a switch, or Enter in a field */
  AXP_SCREEN_PICKED = 2,  /* a slider; `value` is what the user picked */
  AXP_SCREEN_TYPED = 3    /* a field; `text` is all of its text */
} axp_screen_event_kind;

typedef struct axp_screen_event {
  axp_screen_event_kind kind;
  int64_t action;
  int64_t value;
  const uint8_t *text; /* borrowed, not NUL-terminated */
  size_t text_len;
} axp_screen_event;

typedef struct axp_screen_v1 {
  uint32_t struct_size;
  uint32_t reserved_zero;
  void *ctx;
  /* Return AXP_UI_QUEUED if the event is on its way, or AXP_UI_QUOTA to have the field
   * keep its text and report it again after the next commit. Must not call the app. */
  axp_ui_result (*event)(void *ctx, const axp_screen_event *event);
} axp_screen_v1;

axp_ui_result axp_app_create_screen(const axp_screen_v1 *screen, const axp_adapter_v1 *adapter,
                                    axp_app **out);
/* Changes only what differs from the view on screen. A bad view stops this screen. */
axp_ui_result axp_app_show(axp_app *app, const axp_screen_node *nodes, uint32_t count);
/* Stops a screen whose app did something wrong; the adapter shows an error. */
axp_ui_result axp_app_stop(axp_app *app, axp_ui_result why);
/* What the user sees in a field of the last view: 1 and the text, or 0 if there is no such
 * field. The text is borrowed until the next call on the app. */
int axp_app_field_text(const axp_app *app, int64_t field, int64_t *revision,
                       const uint8_t **text, size_t *len);

/* Read-only accessors, UI thread. */
uint64_t axp_app_revision(const axp_app *app);
int64_t axp_app_state(const axp_app *app);
/* FNV-1a over each committed (revision, wire bytes). Excludes random tokens, so
 * the same guest and inputs must give the same value on every platform. A label
 * that shows a field's text puts that text in the trace, so use it in tests only. */
uint64_t axp_app_trace(const axp_app *app);
int axp_app_quarantined(const axp_app *app);
axp_ui_result axp_app_failure(const axp_app *app);
uint32_t axp_app_stale_presses(const axp_app *app);
uint32_t axp_app_pending_events(axp_app *app); /* any thread */
axp_ui_handle_v1 axp_app_scene(const axp_app *app);

#ifdef __cplusplus
}
#endif
#endif
