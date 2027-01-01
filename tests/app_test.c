/* Runs the runtime against hostile C guests and a recording adapter. Everything
 * a real guest or native callback could do wrong has a case here. */
#include "../include/attoxp_app.h"
#include "../include/attoxp_smoke.h"
#include "attoxp_wire_v1.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <errno.h>
#include <time.h>
#include <stdio.h>
#include <string.h>

/* ---- recording adapter ---- */
typedef struct post_gate {
  pthread_mutex_t mu;
  pthread_cond_t cv;
  int entered, release, callback_done, owner_at_destroy, destroy_returned;
} post_gate;
typedef struct rec_node { int live; uint32_t kind, parent; char text[1024]; axp_ui_handle_v1 token; } rec_node;
typedef struct rec {
  rec_node nodes[AXP_UI_MAX_NODES + 1];
  int on_ui, commits, creates, removes, sets, quarantines;
  atomic_int drains;
  axp_ui_result last_quarantine;
  int fail_create_at; /* nth create fails, to force a mid-commit failure */
  axp_app *reenter;
  post_gate *block_post;
  axp_ui_result reenter_drain, reenter_close, reenter_submit;
} rec;
static int rec_is_ui(void *c) { return ((rec *)c)->on_ui; }
static void rec_post(void *c, axp_app *a) {
  (void)a;
  rec *r = c;
  if (r->block_post) {
    post_gate *g = r->block_post;
    pthread_mutex_lock(&g->mu);
    g->entered++;
    pthread_cond_broadcast(&g->cv);
    while (!g->release) pthread_cond_wait(&g->cv, &g->mu);
    g->callback_done++;
    atomic_fetch_add_explicit(&r->drains, 1, memory_order_relaxed);
    pthread_mutex_unlock(&g->mu);
    return;
  }
  atomic_fetch_add_explicit(&r->drains, 1, memory_order_relaxed);
}
static axp_ui_result rec_create(void *c, uint32_t id, uint32_t kind, uint32_t parent, const char *text,
                                const axp_ui_handle_v1 *token) {
  rec *r = c;
  r->creates++;
  if (r->fail_create_at && r->creates == r->fail_create_at) return AXP_UI_UNSUPPORTED;
  assert(id >= 1 && id <= AXP_UI_MAX_NODES && !r->nodes[id].live);
  if (parent) assert(r->nodes[parent].live);
  rec_node *n = &r->nodes[id];
  n->live = 1; n->kind = kind; n->parent = parent;
  strcpy(n->text, text);
  assert((token != NULL) == (kind == AXP_NODE_BUTTON || kind == AXP_NODE_SWITCH ||
                              kind == AXP_NODE_SLIDER || kind == AXP_NODE_FIELD));
  if (token) n->token = *token;
  return AXP_UI_OK;
}
static axp_ui_result rec_set(void *c, uint32_t id, const char *text) {
  rec *r = c; r->sets++;
  if (r->reenter) {
    r->reenter_drain = axp_app_drain(r->reenter);
    r->reenter_close = axp_app_close(r->reenter);
    const uint8_t bytes[8] = {4, 0, 0, 0, 2, 0, 0, 0};
    axp_ui_batch_v1 b; memset(&b, 0, sizeof b);
    b.struct_size = sizeof b; b.scene = axp_app_scene(r->reenter);
    b.expected_revision = axp_app_revision(r->reenter);
    b.encoded_data = bytes; b.encoded_size = 8; b.operation_count = 1;
    r->reenter_submit = axp_app_submit(r->reenter, &b);
  }
  assert(r->nodes[id].live);
  strcpy(r->nodes[id].text, text);
  return AXP_UI_OK;
}
static axp_ui_result rec_remove(void *c, uint32_t id) {
  rec *r = c; r->removes++;
  assert(r->nodes[id].live);
  for (uint32_t i = 1; i <= AXP_UI_MAX_NODES; ++i)
    assert(!(r->nodes[i].live && r->nodes[i].parent == id)); /* leaves first */
  memset(&r->nodes[id], 0, sizeof r->nodes[id]);
  return AXP_UI_OK;
}
static void rec_commit(void *c, uint64_t rev) { (void)rev; ((rec *)c)->commits++; }
static void rec_q(void *c, axp_ui_result why) { rec *r = c; r->quarantines++; r->last_quarantine = why; }
static axp_adapter_v1 adapter_for(rec *r) {
  axp_adapter_v1 a = {sizeof a, 0, r, rec_is_ui, rec_post, rec_create, rec_set, rec_remove, rec_commit, rec_q};
  return a;
}

/* ---- a well-behaved guest: state selects the shape ----
 * state 0..99: column[text "n=<state>", button "inc"(action 1), button "drop"(action 2)]
 * state 100+ : column[text "gone"], so the buttons disappear. */
static int64_t g_major(void) { return 1; }
static int64_t g_minor(void) { return 0; }
static int64_t g_init(void) { return 0; }
static int64_t g_update(int64_t s, int64_t action) { return action == 1 ? s + 1 : action == 2 ? 100 : s; }
static int64_t g_count(int64_t s) { return s >= 100 ? 2 : 4; }
static int64_t g_kind(int64_t s, int64_t n) { (void)s; return n == 0 ? AXP_NODE_COLUMN : n == 1 ? AXP_NODE_TEXT : AXP_NODE_BUTTON; }
static int64_t g_parent(int64_t s, int64_t n) { (void)s; return n == 0 ? -1 : 0; }
static int64_t g_action(int64_t s, int64_t n) { (void)s; return n == 2 ? 1 : n == 3 ? 2 : 0; }
static char g_text_buf[32];
static const char *g_text(int64_t s, int64_t n) {
  if (n == 0) return "";
  if (n == 2) return "inc";
  if (n == 3) return "drop";
  if (s >= 100) return "gone";
  snprintf(g_text_buf, sizeof g_text_buf, "n=%lld", (long long)s);
  return g_text_buf;
}
static int64_t g_len(int64_t s, int64_t n) { return (int64_t)strlen(g_text(s, n)); }
static int64_t g_byte(int64_t s, int64_t n, int64_t p) { return (uint8_t)g_text(s, n)[p]; }
static const axp_guest_v1 GOOD = {g_major, g_minor, g_init, g_update, g_count, g_kind, g_parent, g_action, g_len, g_byte};

static axp_app *make(rec *r, const axp_guest_v1 *g) {
  memset(r, 0, sizeof *r);
  atomic_init(&r->drains, 0);
  r->on_ui = 1;
  axp_adapter_v1 ad = adapter_for(r);
  axp_app *a = NULL;
  assert(axp_app_create(g, &ad, &a) == AXP_UI_OK);
  return a;
}
static void finish(axp_app *a) { axp_app_close(a); axp_app_destroy(a); }

static void test_happy_path(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  assert(r.commits == 1 && axp_app_revision(a) == 1);
  assert(!strcmp(r.nodes[2].text, "n=0") && !strcmp(r.nodes[3].text, "inc"));
  const uint64_t trace0 = axp_app_trace(a);
  assert(axp_app_press(a, r.nodes[3].token) == AXP_UI_QUEUED && r.drains == 1);
  assert(axp_app_pending_events(a) == 1);
  assert(!strcmp(r.nodes[2].text, "n=0")); /* nothing happens until the drain */
  assert(axp_app_drain(a) == AXP_UI_OK);
  assert(!strcmp(r.nodes[2].text, "n=1") && axp_app_state(a) == 1);
  assert(axp_app_revision(a) == 2 && axp_app_trace(a) != trace0);
  assert(r.creates == 4 && r.sets == 1); /* minimal diff: only the label moved */
  finish(a);
}

static void test_trace_is_deterministic_despite_random_tokens(void) {
  uint64_t traces[2];
  uint64_t first_nonce = 0;
  for (int i = 0; i < 2; ++i) {
    rec r; axp_app *a = make(&r, &GOOD);
    assert(axp_app_start(a) == AXP_UI_OK);
    assert(axp_app_press(a, r.nodes[3].token) == AXP_UI_QUEUED);
    assert(axp_app_drain(a) == AXP_UI_OK);
    if (i == 0) first_nonce = r.nodes[3].token.nonce_hi;
    else assert(r.nodes[3].token.nonce_hi != first_nonce);
    traces[i] = axp_app_trace(a);
    finish(a);
  }
  assert(traces[0] == traces[1]);
}

static void test_stale_and_forged_tokens(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  const axp_ui_handle_v1 inc = r.nodes[3].token, drop = r.nodes[4].token;
  /* Forgeries: wrong nonce, wrong generation, the scene's own handle. */
  axp_ui_handle_v1 bad = inc; bad.nonce_lo ^= 1;
  assert(axp_app_press(a, bad) == AXP_UI_STALE);
  bad = inc; bad.generation += 1;
  assert(axp_app_press(a, bad) == AXP_UI_STALE);
  assert(axp_app_press(a, axp_app_scene(a)) == AXP_UI_STALE); /* a scene handle is not a press token */
  assert(axp_app_pending_events(a) == 0);
  /* Press drop then inc; drop removes inc, so inc must die at the recheck even
   * though it was valid when admitted. */
  assert(axp_app_press(a, drop) == AXP_UI_QUEUED);
  assert(axp_app_press(a, inc) == AXP_UI_QUEUED);
  assert(axp_app_drain(a) == AXP_UI_OK);
  assert(axp_app_state(a) == 100 && axp_app_stale_presses(a) == 1);
  assert(!r.nodes[3].live && r.removes == 2);
  /* And it stays dead on any later attempt (callback after dispose). */
  assert(axp_app_press(a, inc) == AXP_UI_STALE);
  finish(a);
}

/* As when an Android screen starts again: the next app often gets the closed one's address,
 * and a late press from the old screen still has the old token. */
static void test_closed_apps_token_is_stale_in_the_next_app(void) {
  axp_ui_handle_v1 old = {0, 0, 0};
  for (int i = 0; i < 50; ++i) {
    rec r; axp_app *a = make(&r, &GOOD);
    assert(axp_app_start(a) == AXP_UI_OK);
    if (i > 0) assert(axp_app_press(a, old) == AXP_UI_STALE);
    assert(axp_app_pending_events(a) == 0);
    old = r.nodes[3].token;
    assert(axp_app_press(a, old) == AXP_UI_QUEUED);
    assert(axp_app_drain(a) == AXP_UI_OK && axp_app_state(a) == 1);
    finish(a);
  }
}

static void test_wrong_thread(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  r.on_ui = 0;
  assert(axp_app_start(a) == AXP_UI_WRONG_THREAD);
  assert(r.creates == 0);
  r.on_ui = 1;
  assert(axp_app_start(a) == AXP_UI_OK);
  assert(axp_app_press(a, r.nodes[3].token) == AXP_UI_QUEUED);
  r.on_ui = 0;
  assert(axp_app_drain(a) == AXP_UI_WRONG_THREAD);
  assert(axp_app_state(a) == 0 && axp_app_pending_events(a) == 1);
  assert(axp_app_close(a) == AXP_UI_WRONG_THREAD);
  r.on_ui = 1;
  finish(a);
}

static void test_abi_negotiation(void) {
  rec r; memset(&r, 0, sizeof r); r.on_ui = 1;
  axp_adapter_v1 ad = adapter_for(&r);
  axp_app *a = NULL;
  axp_guest_v1 g = GOOD;
  g.abi_major = g_minor; /* reports 0 */
  assert(axp_app_create(&g, &ad, &a) == AXP_UI_BAD_ABI);
  g = GOOD;
  g.abi_minor = g_major; /* reports 1 */
  assert(axp_app_create(&g, &ad, &a) == AXP_UI_BAD_ABI);
  g = GOOD; g.update = NULL;
  assert(axp_app_create(&g, &ad, &a) == AXP_UI_BAD_ARGUMENT);
  axp_adapter_v1 bad = ad; bad.reserved_zero = 1;
  assert(axp_app_create(&GOOD, &bad, &a) == AXP_UI_BAD_ARGUMENT);
  bad = ad; bad.struct_size = 4;
  assert(axp_app_create(&GOOD, &bad, &a) == AXP_UI_BAD_ARGUMENT);
  assert(a == NULL);
}

/* ---- hostile guests: each must quarantine with nothing on screen ---- */
static int64_t h_count_zero(int64_t s) { (void)s; return 0; }
static int64_t h_count_neg(int64_t s) { (void)s; return -1; }
static int64_t h_count_huge(int64_t s) { (void)s; return INT64_MAX; }
static int64_t h_count_over(int64_t s) { (void)s; return AXP_UI_MAX_NODES + 1; }
static int64_t h_kind_bad(int64_t s, int64_t n) { (void)s; (void)n; return 99; }
static int64_t h_kind_above(int64_t s, int64_t n) { (void)s; return n == 0 ? AXP_NODE_COLUMN : AXP_NODE_FIELD + 1; }
static int64_t h_parent_self(int64_t s, int64_t n) { (void)s; return n; }
static int64_t h_parent_forward(int64_t s, int64_t n) { (void)s; return n == 0 ? -1 : n + 1; }
static int64_t h_parent_neg(int64_t s, int64_t n) { (void)s; return n == 0 ? -1 : -5; }
static int64_t h_parent_leaf(int64_t s, int64_t n) { (void)s; return n == 0 ? -1 : n == 1 ? 0 : 1; }
static int64_t h_len_neg(int64_t s, int64_t n) { (void)s; (void)n; return -1; }
static int64_t h_len_huge(int64_t s, int64_t n) { (void)s; (void)n; return INT64_MAX; }
static int64_t h_len_over(int64_t s, int64_t n) { (void)s; return n == 1 ? AXP_UI_MAX_TEXT_BYTES + 1 : 0; }
static int64_t h_len_one(int64_t s, int64_t n) { (void)s; return n == 1 ? 1 : 0; }
static int64_t h_len_two(int64_t s, int64_t n) { (void)s; return n == 1 ? 2 : 0; }
static int64_t h_byte_range(int64_t s, int64_t n, int64_t p) { (void)s; (void)n; (void)p; return 256; }
static int64_t h_byte_neg(int64_t s, int64_t n, int64_t p) { (void)s; (void)n; (void)p; return -1; }
static int64_t h_byte_nul(int64_t s, int64_t n, int64_t p) { (void)s; (void)n; (void)p; return 0; }
static int64_t h_byte_overlong(int64_t s, int64_t n, int64_t p) { (void)s; (void)n; return p == 0 ? 0xC0 : 0x80; }
static int64_t h_action_on_text(int64_t s, int64_t n) { (void)s; return n == 1 ? 7 : 0; }
static int64_t h_text_on_col(int64_t s, int64_t n) { (void)s; return n == 0 ? 1 : 0; }
static int64_t h_byte_a(int64_t s, int64_t n, int64_t p) { (void)s; (void)n; (void)p; return 'a'; }

static void expect_quarantine(const axp_guest_v1 *g) {
  rec r; axp_app *a = make(&r, g);
  assert(axp_app_start(a) != AXP_UI_OK);
  assert(axp_app_quarantined(a) && r.quarantines == 1 && r.commits == 0);
  assert(r.creates == 0); /* validation precedes any native mutation */
  assert(axp_app_press(a, (axp_ui_handle_v1){1, 1, 1}) == AXP_UI_QUARANTINED);
  finish(a);
}
#define HOSTILE(field, fn) do { axp_guest_v1 g = GOOD; g.field = fn; expect_quarantine(&g); } while (0)
static void test_hostile_guests(void) {
  HOSTILE(node_count, h_count_zero);
  HOSTILE(node_count, h_count_neg);
  HOSTILE(node_count, h_count_huge);
  HOSTILE(node_count, h_count_over);
  HOSTILE(node_kind, h_kind_bad);
  HOSTILE(node_kind, h_kind_above); /* first kind past the last known one */
  HOSTILE(node_parent, h_parent_self);
  HOSTILE(node_parent, h_parent_forward);
  HOSTILE(node_parent, h_parent_neg);
  HOSTILE(node_parent, h_parent_leaf); /* text/button cannot have children */
  HOSTILE(node_text_len, h_len_neg);
  HOSTILE(node_text_len, h_len_huge);
  HOSTILE(node_text_len, h_len_over);
  HOSTILE(node_action, h_action_on_text);
  { axp_guest_v1 g = GOOD; g.node_text_len = h_len_one; g.node_text_byte = h_byte_range; expect_quarantine(&g); }
  { axp_guest_v1 g = GOOD; g.node_text_len = h_len_one; g.node_text_byte = h_byte_neg; expect_quarantine(&g); }
  { axp_guest_v1 g = GOOD; g.node_text_len = h_len_one; g.node_text_byte = h_byte_nul; expect_quarantine(&g); }
  { axp_guest_v1 g = GOOD; g.node_text_len = h_len_two; g.node_text_byte = h_byte_overlong; expect_quarantine(&g); }
  { axp_guest_v1 g = GOOD; g.node_text_len = h_text_on_col; g.node_text_byte = h_byte_a; expect_quarantine(&g); }
}

/* ---- switch and slider ----
 * state = level * 2 + on: column[switch "0"/"1" (action 1), slider "<level> 0 500"
 * (actions 10..510), button "swap" (action 3)]. Action 3 sets state 1000, where
 * the switch's slot becomes a button. */
static int64_t c_update(int64_t s, int64_t action) {
  return action == 1 ? s ^ 1 : action == 3 ? 1000 : action >= 10 ? (action - 10) * 2 + (s & 1) : s;
}
static int64_t c_count(int64_t s) { (void)s; return 4; }
static int64_t c_kind(int64_t s, int64_t n) {
  if (n == 0) return AXP_NODE_COLUMN;
  if (n == 1) return s == 1000 ? AXP_NODE_BUTTON : AXP_NODE_SWITCH;
  return n == 2 ? AXP_NODE_SLIDER : AXP_NODE_BUTTON;
}
static int64_t c_action(int64_t s, int64_t n) { (void)s; return n == 2 ? 10 : n; }
static const char *c_text(int64_t s, int64_t n) {
  if (n == 0) return "";
  if (n == 1) return s & 1 ? "1" : "0";
  if (n == 3) return "swap";
  snprintf(g_text_buf, sizeof g_text_buf, "%lld 0 500", (long long)(s / 2));
  return g_text_buf;
}
static int64_t c_len(int64_t s, int64_t n) { return (int64_t)strlen(c_text(s, n)); }
static int64_t c_byte(int64_t s, int64_t n, int64_t p) { return (uint8_t)c_text(s, n)[p]; }
static const axp_guest_v1 CONTROLS = {g_major, g_minor, g_init, c_update, c_count, c_kind, g_parent, c_action, c_len, c_byte};

static void test_switch_and_slider_presses(void) {
  rec r; axp_app *a = make(&r, &CONTROLS);
  assert(axp_app_start(a) == AXP_UI_OK);
  assert(r.nodes[2].kind == AXP_NODE_SWITCH && !strcmp(r.nodes[2].text, "0"));
  assert(r.nodes[3].kind == AXP_NODE_SLIDER && !strcmp(r.nodes[3].text, "0 0 500"));
  assert(axp_app_press(a, r.nodes[2].token) == AXP_UI_QUEUED);
  assert(axp_app_drain(a) == AXP_UI_OK);
  assert(!strcmp(r.nodes[2].text, "1") && !strcmp(r.nodes[3].text, "0 0 500"));
  assert(axp_app_press_slider(a, r.nodes[3].token, 1) == AXP_UI_QUEUED);
  assert(axp_app_press(a, r.nodes[2].token) == AXP_UI_QUEUED);
  assert(axp_app_drain(a) == AXP_UI_OK);
  assert(!strcmp(r.nodes[2].text, "0") && !strcmp(r.nodes[3].text, "1 0 500"));
  assert(r.creates == 4 && r.removes == 0); /* updated in place */
  finish(a);
}

/* A press admitted for a switch must not reach the button that replaced it. */
static void test_switch_token_dies_when_its_kind_changes(void) {
  rec r; axp_app *a = make(&r, &CONTROLS);
  assert(axp_app_start(a) == AXP_UI_OK);
  const axp_ui_handle_v1 sw = r.nodes[2].token, slider = r.nodes[3].token;
  assert(axp_app_press(a, r.nodes[4].token) == AXP_UI_QUEUED);
  assert(axp_app_press(a, sw) == AXP_UI_QUEUED);
  assert(axp_app_press_slider(a, slider, 9) == AXP_UI_QUEUED);
  assert(axp_app_drain(a) == AXP_UI_OK);
  assert(r.nodes[2].kind == AXP_NODE_BUTTON);
  assert(axp_app_state(a) == 1000 && axp_app_stale_presses(a) == 2);
  assert(axp_app_press(a, sw) == AXP_UI_STALE);
  finish(a);
}

/* Like a button, neither control may have children. */
static int64_t c_parent_switch(int64_t s, int64_t n) { (void)s; return n == 0 ? -1 : n == 3 ? 1 : 0; }
static int64_t c_parent_slider(int64_t s, int64_t n) { (void)s; return n == 0 ? -1 : n == 3 ? 2 : 0; }
static void test_controls_cannot_have_children(void) {
  axp_guest_v1 g = CONTROLS;
  g.node_parent = c_parent_switch; expect_quarantine(&g);
  g.node_parent = c_parent_slider; expect_quarantine(&g);
}

/* ---- slider values ----
 * State is the value. The slider owns actions 1000 + (v - min); a "narrow"
 * button (action 1) sets state 5 and shrinks the range from -10..100 to 0..10. */
static int64_t v_update(int64_t s, int64_t action) {
  if (action == 1) return 5 + 1000000;
  const int narrow = s >= 1000000;
  return narrow ? 1000000 + (action - 1000) : action - 1000 - 10;
}
static int64_t v_count(int64_t s) { (void)s; return 3; }
static int64_t v_kind(int64_t s, int64_t n) { (void)s; return n == 0 ? AXP_NODE_COLUMN : n == 1 ? AXP_NODE_SLIDER : AXP_NODE_BUTTON; }
static int64_t v_action(int64_t s, int64_t n) { (void)s; return n == 1 ? 1000 : n == 2 ? 1 : 0; }
static const char *v_text(int64_t s, int64_t n) {
  if (n == 0) return "";
  if (n == 2) return "narrow";
  if (s >= 1000000) snprintf(g_text_buf, sizeof g_text_buf, "%lld 0 10", (long long)(s - 1000000));
  else snprintf(g_text_buf, sizeof g_text_buf, "%lld -10 100", (long long)s);
  return g_text_buf;
}
static int64_t v_len(int64_t s, int64_t n) { return (int64_t)strlen(v_text(s, n)); }
static int64_t v_byte(int64_t s, int64_t n, int64_t p) { return (uint8_t)v_text(s, n)[p]; }
static const axp_guest_v1 SLIDER = {g_major, g_minor, g_init, v_update, v_count, v_kind, g_parent, v_action, v_len, v_byte};

static void test_slider_reports_the_picked_value(void) {
  rec r; axp_app *a = make(&r, &SLIDER);
  assert(axp_app_start(a) == AXP_UI_OK);
  const axp_ui_handle_v1 slider = r.nodes[2].token, button = r.nodes[3].token;
  static const int64_t picks[] = {42, -10, 100, 0, 0};
  for (size_t i = 0; i < sizeof picks / sizeof picks[0]; ++i) {
    assert(axp_app_press_slider(a, slider, picks[i]) == AXP_UI_QUEUED);
    assert(axp_app_drain(a) == AXP_UI_OK);
    assert(axp_app_state(a) == picks[i]);
  }
  assert(!strcmp(r.nodes[2].text, "0 -10 100"));
  /* Each kind takes only its own call, and nothing is queued on refusal. */
  assert(axp_app_press(a, slider) == AXP_UI_BAD_ARGUMENT);
  assert(axp_app_press_slider(a, button, 1) == AXP_UI_BAD_ARGUMENT);
  assert(axp_app_press_slider(a, slider, -11) == AXP_UI_STALE);
  assert(axp_app_press_slider(a, slider, 101) == AXP_UI_STALE);
  assert(axp_app_press_slider(a, slider, INT64_MIN) == AXP_UI_STALE);
  axp_ui_handle_v1 forged = slider; forged.nonce_lo ^= 1;
  assert(axp_app_press_slider(a, forged, 1) == AXP_UI_STALE);
  assert(axp_app_press_slider(NULL, slider, 1) == AXP_UI_BAD_ARGUMENT);
  assert(axp_app_pending_events(a) == 0 && axp_app_state(a) == 0);
  finish(a);
}

/* Values stay with their own events, and one that no longer fits is dropped. */
static void test_slider_range_is_rechecked_when_it_runs(void) {
  rec r; axp_app *a = make(&r, &SLIDER);
  assert(axp_app_start(a) == AXP_UI_OK);
  const axp_ui_handle_v1 slider = r.nodes[2].token;
  assert(axp_app_press_slider(a, slider, 77) == AXP_UI_QUEUED);
  assert(axp_app_press(a, r.nodes[3].token) == AXP_UI_QUEUED);
  assert(axp_app_press_slider(a, slider, 50) == AXP_UI_QUEUED); /* fits only -10..100 */
  assert(axp_app_press_slider(a, slider, 7) == AXP_UI_QUEUED);
  assert(axp_app_drain(a) == AXP_UI_OK);
  assert(axp_app_state(a) == 1000007 && axp_app_stale_presses(a) == 1);
  assert(!strcmp(r.nodes[2].text, "7 0 10"));
  assert(axp_app_press_slider(a, slider, 11) == AXP_UI_STALE); /* new range at the door too */
  finish(a);
}

static const char *bad_slider_text;
static int64_t bad_slider_len(int64_t s, int64_t n) { return n == 1 ? (int64_t)strlen(bad_slider_text) : v_len(s, n); }
static int64_t bad_slider_byte(int64_t s, int64_t n, int64_t p) { return n == 1 ? (uint8_t)bad_slider_text[p] : v_byte(s, n, p); }
static int64_t v_action_overflow(int64_t s, int64_t n) { return n == 1 ? INT64_MAX - 109 : v_action(s, n); }
static int64_t v_action_negative(int64_t s, int64_t n) { return n == 1 ? -1 : v_action(s, n); }
static int64_t v_action_none(int64_t s, int64_t n) { return n == 1 ? 0 : v_action(s, n); }
static void test_slider_bad_views(void) {
  axp_guest_v1 g = SLIDER;
  g.node_text_len = bad_slider_len; g.node_text_byte = bad_slider_byte;
  static const char *const bad[] = {"", "5", "5 0 4", "0 0 0", "0 0 1000001", "0 0 x"};
  for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) { bad_slider_text = bad[i]; expect_quarantine(&g); }
  g = SLIDER; g.node_action = v_action_overflow; expect_quarantine(&g);
  g = SLIDER; g.node_action = v_action_negative; expect_quarantine(&g);
  /* Action 0 is a read-only slider, not an error. */
  g = SLIDER; g.node_action = v_action_none;
  rec r; axp_app *a = make(&r, &g);
  assert(axp_app_start(a) == AXP_UI_OK);
  assert(axp_app_press_slider(a, r.nodes[2].token, 42) == AXP_UI_QUEUED);
  assert(axp_app_drain(a) == AXP_UI_OK && axp_app_state(a) == 0);
  finish(a);
}

/* The v2 and v3 adapters settle one event at a time, in any order for v2. */
static axp_dispatch_ticket *tickets[4];
static axp_dispatch_value_v3 values[4];
static int posted;
static void post_ticket(void *c, axp_dispatch_ticket *t) { (void)c; tickets[posted++] = t; }
static axp_ui_result post_value(void *c, axp_dispatch_value_v3 v) { (void)c; values[posted++] = v; return AXP_UI_OK; }
static void test_slider_values_follow_their_tickets(void) {
  rec r; memset(&r, 0, sizeof r); atomic_init(&r.drains, 0); r.on_ui = 1;
  axp_adapter_v2 v2 = {adapter_for(&r), post_ticket};
  v2.base.struct_size = sizeof v2;
  axp_app *a = NULL;
  posted = 0;
  assert(axp_app_create(&SLIDER, &v2.base, &a) == AXP_UI_OK && axp_app_start(a) == AXP_UI_OK);
  for (int i = 0; i < 3; ++i) assert(axp_app_press_slider(a, r.nodes[2].token, 10 * (i + 1)) == AXP_UI_QUEUED);
  assert(axp_dispatch_settle(tickets[1]) == AXP_UI_OK && axp_app_state(a) == 20);
  assert(axp_dispatch_settle(tickets[2]) == AXP_UI_OK && axp_app_state(a) == 30);
  axp_dispatch_cancel(tickets[0]);
  assert(axp_app_state(a) == 30);
  finish(a);

  memset(&r, 0, sizeof r); atomic_init(&r.drains, 0); r.on_ui = 1;
  axp_adapter_v3 v3 = {{adapter_for(&r), NULL}, post_value};
  v3.base.base.struct_size = sizeof v3;
  posted = 0;
  assert(axp_app_create(&SLIDER, &v3.base.base, &a) == AXP_UI_OK && axp_app_start(a) == AXP_UI_OK);
  for (int i = 0; i < 3; ++i) assert(axp_app_press_slider(a, r.nodes[2].token, 10 * (i + 1)) == AXP_UI_QUEUED);
  assert(axp_dispatch_value_cancel(values[0]) == AXP_UI_OK);
  assert(axp_dispatch_value_settle(values[1]) == AXP_UI_OK && axp_app_state(a) == 20);
  assert(axp_dispatch_value_settle(values[2]) == AXP_UI_OK && axp_app_state(a) == 30);
  assert(axp_app_press(a, r.nodes[2].token) == AXP_UI_BAD_ARGUMENT);
  finish(a);
}

/* A later hostile view must not disturb what is already on screen. */
static int64_t turn_count(int64_t s) { return s == 0 ? 4 : INT64_MAX; }
static void test_quarantine_after_good_commit(void) {
  axp_guest_v1 g = GOOD; g.node_count = turn_count;
  rec r; axp_app *a = make(&r, &g);
  assert(axp_app_start(a) == AXP_UI_OK);
  const axp_ui_handle_v1 inc = r.nodes[3].token;
  assert(axp_app_press(a, inc) == AXP_UI_QUEUED);
  assert(axp_app_drain(a) == AXP_UI_QUARANTINED);
  assert(r.commits == 1 && !strcmp(r.nodes[2].text, "n=0"));
  assert(axp_app_failure(a) == AXP_UI_QUOTA);
  assert(axp_app_press(a, inc) == AXP_UI_QUARANTINED);
  finish(a);
}

static void test_mid_commit_adapter_failure(void) {
  rec r; memset(&r, 0, sizeof r); r.on_ui = 1; r.fail_create_at = 3;
  axp_adapter_v1 ad = adapter_for(&r);
  axp_app *a = NULL;
  assert(axp_app_create(&GOOD, &ad, &a) == AXP_UI_OK);
  assert(axp_app_start(a) == AXP_UI_QUARANTINED);
  assert(r.commits == 0 && r.quarantines == 1 && r.last_quarantine == AXP_UI_UNSUPPORTED);
  assert(axp_app_revision(a) == 0);
  finish(a);
}

static void test_reentry_from_inside_a_commit_denied(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  assert(axp_app_press(a, r.nodes[3].token) == AXP_UI_QUEUED);
  r.reenter = a; /* the commit's set_text calls back into the app */
  assert(axp_app_drain(a) == AXP_UI_OK);
  r.reenter = NULL;
  assert(r.reenter_drain == AXP_UI_REENTRANT);
  assert(r.reenter_close == AXP_UI_REENTRANT);
  assert(r.reenter_submit == AXP_UI_REENTRANT);
  assert(axp_app_revision(a) == 2 && !strcmp(r.nodes[2].text, "n=1"));
  finish(a);
}

static void test_queue_quota(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  int queued = 0;
  axp_ui_result last = AXP_UI_QUEUED;
  while ((last = axp_app_press(a, r.nodes[3].token)) == AXP_UI_QUEUED) queued++;
  assert(last == AXP_UI_QUOTA && queued == 64);
  assert(axp_app_drain(a) == AXP_UI_OK);
  assert(axp_app_state(a) == 64 && axp_app_pending_events(a) == 0);
  finish(a);
}

static void test_close_revokes(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  const axp_ui_handle_v1 inc = r.nodes[3].token, scene = axp_app_scene(a);
  assert(axp_app_press(a, inc) == AXP_UI_QUEUED);
  assert(axp_app_close(a) == AXP_UI_OK);
  assert(axp_app_pending_events(a) == 0);
  assert(axp_app_press(a, inc) == AXP_UI_CLOSED_SCENE);
  assert(axp_app_close(a) == AXP_UI_CLOSED_SCENE);
  axp_ui_batch_v1 b; memset(&b, 0, sizeof b);
  const uint8_t bytes[8] = {4, 0, 0, 0, 2, 0, 0, 0};
  b.struct_size = sizeof b; b.scene = scene; b.encoded_data = bytes; b.encoded_size = 8; b.operation_count = 1;
  assert(axp_app_submit(a, &b) == AXP_UI_CLOSED_SCENE);
  axp_app_destroy(a);
}

/* A worker has already entered post_drain but the owner closes the app.
 * Destruction must wait for the admitted callback, without asking it to
 * synchronously execute an event drain on the UI thread. */
typedef struct press_worker {
  axp_app *app;
  axp_ui_handle_v1 token;
  axp_ui_result result;
} press_worker;
static void *press_while_closing(void *ctx) {
  press_worker *w = ctx;
  w->result = axp_app_press(w->app, w->token);
  return NULL;
}
typedef struct destroy_worker {
  axp_app *app;
  post_gate *gate;
  axp_ui_result close_result;
} destroy_worker;
static void *close_and_destroy_on_owner(void *ctx) {
  destroy_worker *owner = ctx;
  post_gate *g = owner->gate;
  owner->close_result = axp_app_close(owner->app);
  pthread_mutex_lock(&g->mu);
  g->owner_at_destroy = 1;
  pthread_cond_broadcast(&g->cv);
  pthread_mutex_unlock(&g->mu);
  axp_app_destroy(owner->app);
  pthread_mutex_lock(&g->mu);
  g->destroy_returned = 1;
  pthread_cond_broadcast(&g->cv);
  pthread_mutex_unlock(&g->mu);
  return NULL;
}
static void test_destroy_waits_for_admitted_post(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  post_gate g = {0};
  assert(!pthread_mutex_init(&g.mu, NULL));
  assert(!pthread_cond_init(&g.cv, NULL));
  r.block_post = &g;
  enum { POST_WORKERS = 4 };
  press_worker workers[POST_WORKERS];
  pthread_t pressers[POST_WORKERS];
  for (int i = 0; i < POST_WORKERS; ++i) {
    workers[i] = (press_worker){a, r.nodes[3].token, AXP_UI_BAD_ARGUMENT};
    assert(!pthread_create(&pressers[i], NULL, press_while_closing, &workers[i]));
  }
  destroy_worker owner = {a, &g, AXP_UI_BAD_ARGUMENT};
  pthread_t destroyer;

  /* Barrier 1: worker admitted the callback and is blocked inside it. */
  pthread_mutex_lock(&g.mu);
  while (g.entered != POST_WORKERS) pthread_cond_wait(&g.cv, &g.mu);
  pthread_mutex_unlock(&g.mu);
  assert(!pthread_create(&destroyer, NULL, close_and_destroy_on_owner, &owner));

  /* Barrier 2: owner has completed close and is about to call destroy.
   * The timed wait checks for premature return (not sleep-based polling).
   * Its timeout is a watchdog, not a statement of real-time performance. */
  pthread_mutex_lock(&g.mu);
  while (!g.owner_at_destroy) pthread_cond_wait(&g.cv, &g.mu);
  struct timespec until;
  assert(timespec_get(&until, TIME_UTC) == TIME_UTC);
  until.tv_nsec += 500000000L;
  if (until.tv_nsec >= 1000000000L) {
    until.tv_sec++; until.tv_nsec -= 1000000000L;
  }
  int wait_result = 0;
  while (!g.destroy_returned && wait_result != ETIMEDOUT)
    wait_result = pthread_cond_timedwait(&g.cv, &g.mu, &until);
  assert(wait_result == 0 || wait_result == ETIMEDOUT);
  /* A source mutant that omits the in-flight wait can finish here while
   * the callback is still held. The negative control must detect this. */
  if (g.destroy_returned) fputs("ATTOXP_POST_QUIESCENCE_VIOLATION\n", stderr);
  assert(!g.destroy_returned);
  g.release = 1;
  pthread_cond_broadcast(&g.cv);
  pthread_mutex_unlock(&g.mu);

  for (int i = 0; i < POST_WORKERS; ++i) {
    assert(!pthread_join(pressers[i], NULL));
    assert(workers[i].result == AXP_UI_QUEUED);
  }
  assert(!pthread_join(destroyer, NULL));
  assert(owner.close_result == AXP_UI_OK);
  assert(g.entered == POST_WORKERS && g.callback_done == POST_WORKERS);
  assert(g.destroy_returned && r.drains == POST_WORKERS);
  assert(!pthread_cond_destroy(&g.cv));
  assert(!pthread_mutex_destroy(&g.mu));
}

/* The batch entry, exercised the way an external caller would use it. */
/* Moves between two trees the way screens do: state 0 is a button at id 3, state 1
 * is a row at id 3 holding a button at id 4, so every press rebuilds the buttons.
 * The handle table could not back this: it keeps retired identities for a scene's
 * whole life. Tokens must not run out however long the app runs. */
static int64_t toggle_update(int64_t s, int64_t action) { (void)action; return s == 0 ? 1 : 0; }
static int64_t toggle_count(int64_t s) { return s == 0 ? 3 : 4; }
static int64_t toggle_kind(int64_t s, int64_t n) {
  if (n == 0) return AXP_NODE_COLUMN;
  if (n == 1) return AXP_NODE_TEXT;
  return (n == 2 && s == 1) ? AXP_NODE_ROW : AXP_NODE_BUTTON;
}
static int64_t toggle_parent(int64_t s, int64_t n) { (void)s; return n == 0 ? -1 : n == 3 ? 2 : 0; }
static int64_t toggle_action(int64_t s, int64_t n) { return (s == 0 && n == 2) || (s == 1 && n == 3) ? 1 : 0; }
static int64_t toggle_len(int64_t s, int64_t n) { return n == 0 || (n == 2 && s == 1) ? 0 : 1; }
static int64_t toggle_byte(int64_t s, int64_t n, int64_t p) { (void)s; (void)n; (void)p; return 'x'; }

static void test_long_running_scene_rebuilds_buttons(void) {
  const axp_guest_v1 g = {g_major, g_minor, g_init, toggle_update, toggle_count, toggle_kind,
                          toggle_parent, toggle_action, toggle_len, toggle_byte};
  rec r; axp_app *a = make(&r, &g);
  assert(axp_app_start(a) == AXP_UI_OK);
  uint64_t last_generation = 0;
  for (int i = 0; i < 40000; ++i) {
    const axp_ui_handle_v1 live = r.nodes[axp_app_state(a) == 0 ? 3 : 4].token;
    assert(live.generation > last_generation); /* never reused */
    last_generation = live.generation;
    assert(axp_app_press(a, live) == AXP_UI_QUEUED);
    assert(axp_app_drain(a) == AXP_UI_OK);
    assert(axp_app_press(a, live) == AXP_UI_STALE); /* its button is gone */
  }
  assert(!axp_app_quarantined(a) && axp_app_revision(a) == 40001);
  finish(a);
}

static void test_submit_abi(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  uint8_t bytes[256];
  axp_wire_writer w; axp_wire_writer_init(&w, bytes, sizeof bytes);
  axp_wire_write_set_text(&w, 2, (const uint8_t *)"hello", 5);
  axp_ui_batch_v1 b; memset(&b, 0, sizeof b);
  b.struct_size = sizeof b; b.scene = axp_app_scene(a); b.expected_revision = 1;
  b.encoded_data = bytes; b.encoded_size = (uint32_t)w.size; b.operation_count = w.op_count;

  assert(axp_app_submit(NULL, &b) == AXP_UI_BAD_ARGUMENT);
  assert(axp_app_submit(a, NULL) == AXP_UI_BAD_ARGUMENT);
  axp_ui_batch_v1 x = b; x.struct_size = 8;
  assert(axp_app_submit(a, &x) == AXP_UI_BAD_ARGUMENT);
  x = b; x.scene.nonce_lo ^= 1;
  assert(axp_app_submit(a, &x) == AXP_UI_STALE); /* forged scene */
  x = b; x.scene.generation += 1;
  assert(axp_app_submit(a, &x) == AXP_UI_STALE); /* stale generation */
  x = b; x.expected_revision = 7;
  assert(axp_app_submit(a, &x) == AXP_UI_REVISION);
  x = b; x.operation_count = 2;
  assert(axp_app_submit(a, &x) == AXP_UI_BAD_ARGUMENT); /* lied about op count */
  r.on_ui = 0;
  assert(axp_app_submit(a, &b) == AXP_UI_WRONG_THREAD);
  r.on_ui = 1;
  assert(!strcmp(r.nodes[2].text, "n=0") && axp_app_revision(a) == 1); /* all rejected */

  assert(axp_app_submit(a, &b) == AXP_UI_OK);
  assert(!strcmp(r.nodes[2].text, "hello") && axp_app_revision(a) == 2);
  assert(axp_app_submit(a, &b) == AXP_UI_REVISION); /* no replay */

  /* A rejected batch touching a removed node leaves the UI and revision alone. */
  axp_wire_writer_init(&w, bytes, sizeof bytes);
  axp_wire_write_set_text(&w, 2, (const uint8_t *)"partial", 7);
  axp_wire_write_set_text(&w, 99, (const uint8_t *)"nope", 4);
  b.expected_revision = 2; b.encoded_size = (uint32_t)w.size; b.operation_count = w.op_count;
  assert(axp_app_submit(a, &b) == AXP_UI_BAD_ARGUMENT);
  assert(!strcmp(r.nodes[2].text, "hello") && axp_app_revision(a) == 2);

  /* The next guest render still converges from the externally committed text. */
  assert(axp_app_press(a, r.nodes[3].token) == AXP_UI_QUEUED);
  assert(axp_app_drain(a) == AXP_UI_OK);
  assert(!strcmp(r.nodes[2].text, "n=1"));
  finish(a);
}

/* Concurrent admission from many threads; run under TSan. */
static void *hammer(void *ctx) {
  void **args = ctx;
  axp_app *a = args[0];
  const axp_ui_handle_v1 *token = args[1];
  for (int i = 0; i < 2000; ++i) {
    const axp_ui_result s = axp_app_press(a, *token);
    assert(s == AXP_UI_QUEUED || s == AXP_UI_QUOTA);
  }
  return NULL;
}
static void test_concurrent_press(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  const axp_ui_handle_v1 token = r.nodes[3].token;
  void *args[2] = {a, (void *)&token};
  pthread_t threads[4];
  for (int i = 0; i < 4; ++i) assert(!pthread_create(&threads[i], NULL, hammer, args));
  for (int i = 0; i < 4; ++i) assert(!pthread_join(threads[i], NULL));
  assert(axp_app_pending_events(a) == 64);
  finish(a);
}

/* A run may not begin until the platform says the app is on screen. */
static int ready_after;
static int fake_ready(void *ctx) { (void)ctx; return ready_after-- <= 0; }
static int no_press(void *ctx, uint32_t node) { (void)ctx; (void)node; return 0; }
static int reads_seen;
static int count_read(void *ctx, uint32_t node, char *out, size_t cap) {
  (void)ctx; (void)node; (void)cap; reads_seen++; strcpy(out, "n=0"); return 1;
}
static void test_smoke_waits_for_visibility(void) {
  static const axp_smoke_step steps[] = {{AXP_SMOKE_EXPECT, 2, "n=0"}, {AXP_SMOKE_END, 0, 0}};
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  const axp_smoke_script script = {"t", steps, 1, axp_app_trace(a)};
  axp_smoke_driver d = {NULL, no_press, count_read, fake_ready, NULL, NULL};
  axp_smoke smoke;

  /* Becomes visible on the fourth tick: nothing is read before that. */
  ready_after = 3; reads_seen = 0;
  axp_smoke_begin(&smoke, &script);
  for (int i = 0; i < 3; ++i) {
    assert(axp_smoke_tick(&smoke, a, &d) == AXP_SMOKE_RUNNING);
    assert(reads_seen == 0);
  }
  axp_smoke_status status;
  while ((status = axp_smoke_tick(&smoke, a, &d)) == AXP_SMOKE_RUNNING) {}
  assert(status == AXP_SMOKE_PASS && reads_seen == 1);

  /* Never visible: fails instead of passing or hanging. */
  ready_after = 1 << 30; reads_seen = 0;
  axp_smoke_begin(&smoke, &script);
  uint32_t ticks = 0;
  while ((status = axp_smoke_tick(&smoke, a, &d)) == AXP_SMOKE_RUNNING) ticks++;
  assert(status == AXP_SMOKE_FAIL && reads_seen == 0 && ticks == AXP_SMOKE_READY_TICKS - 1);
  assert(strstr(smoke.message, "never became visible"));

  /* No gate, as in host harnesses, starts straight away. */
  d.ready = NULL; reads_seen = 0;
  axp_smoke_begin(&smoke, &script);
  while ((status = axp_smoke_tick(&smoke, a, &d)) == AXP_SMOKE_RUNNING) {}
  assert(status == AXP_SMOKE_PASS && reads_seen == 1);
  finish(a);
}

/* ---- text fields ----
 * column[field (action 1000), text "Hi <field>!", text "len=<n> enters=<n>",
 *        button "clear" (1), button "hide" (2), button "nothing" (3)]
 * At three bytes an empty text appears before the field, which rebuilds every
 * node after it. "hide" swaps the field for a text. */
typedef struct form { int len, revision, hidden, enters; } form;
static form form_of(int64_t s) {
  return (form){(int)(s & 1023), (int)(s >> 10 & 1023), (int)(s >> 20 & 1), (int)(s >> 21)};
}
static int64_t form_state(form f) {
  return (int64_t)f.enters << 21 | (int64_t)f.hidden << 20 | (int64_t)f.revision << 10 | f.len;
}
static int64_t field_actions[2048];
static int field_action_count;
static int64_t f_update(int64_t s, int64_t action) {
  form f = form_of(s);
  field_actions[field_action_count++ % 2048] = action;
  if (action == 1) { f.revision++; f.len = 0; }
  else if (action == 2) f.hidden = !f.hidden;
  else if (action == 1000 + AXP_FIELD_START) f.len = 0;
  else if (action == 1000 + AXP_FIELD_ENTER) f.enters++;
  else if (action > 1000 && action < 1000 + AXP_FIELD_END) f.len++;
  return form_state(f);
}
/* Maps a view index to the roles listed above; -1 is the extra text. */
static int64_t f_role(int64_t s, int64_t n) {
  if (form_of(s).len < 3 || n == 0) return n;
  return n == 1 ? -1 : n - 1;
}
static int64_t f_count(int64_t s) { return form_of(s).len < 3 ? 7 : 8; }
static int64_t f_kind(int64_t s, int64_t n) {
  const int64_t role = f_role(s, n);
  if (role == 0) return AXP_NODE_COLUMN;
  if (role == 1) return form_of(s).hidden ? AXP_NODE_TEXT : AXP_NODE_FIELD;
  return role < 4 ? AXP_NODE_TEXT : AXP_NODE_BUTTON;
}
static int64_t f_action(int64_t s, int64_t n) {
  const int64_t role = f_role(s, n);
  return role == 1 && !form_of(s).hidden ? 1000 : role >= 4 ? role - 3 : 0;
}
static const char *f_text(int64_t s, int64_t n) {
  static char out[64];
  const form f = form_of(s);
  const int64_t role = f_role(s, n);
  if (role <= 0) return "";
  if (role == 1 && f.hidden) return "gone";
  if (role == 1) snprintf(out, sizeof out, "Your name\n%d\n", f.revision);
  else if (role == 2) return "Hi \x01!"; /* 1 stands for the insert */
  else if (role == 3) snprintf(out, sizeof out, "len=%d enters=%d", f.len, f.enters);
  else return role == 4 ? "clear" : role == 5 ? "hide" : "nothing";
  return out;
}
static int64_t f_len(int64_t s, int64_t n) { return (int64_t)strlen(f_text(s, n)); }
static int64_t f_byte(int64_t s, int64_t n, int64_t p) {
  const uint8_t byte = (uint8_t)f_text(s, n)[p];
  return byte == 1 ? -1000 : byte;
}
static const axp_guest_v1 FORM = {g_major, g_minor, g_init, f_update, f_count, f_kind, g_parent, f_action, f_len, f_byte};

static axp_ui_result type(axp_app *a, const rec *r, uint32_t id, int64_t revision, const char *text) {
  return axp_app_edit(a, r->nodes[id].token, revision, text, strlen(text));
}
static axp_app *start_form(rec *r) {
  axp_app *a = make(r, &FORM);
  field_action_count = 0;
  assert(axp_app_start(a) == AXP_UI_OK);
  assert(!strcmp(r->nodes[2].text, "Your name\n0\n") && !strcmp(r->nodes[3].text, "Hi !"));
  return a;
}

static void test_field_sends_the_whole_text(void) {
  rec r; axp_app *a = start_form(&r);
  assert(type(a, &r, 2, 0, "\xC3\xA9") == AXP_UI_QUEUED);
  assert(!strcmp(r.nodes[3].text, "Hi !")); /* nothing happens until the drain */
  const int sets = r.sets;
  assert(axp_app_drain(a) == AXP_UI_OK);
  const int64_t want[] = {1000, 1001 + 0xC3, 1001 + 0xA9, 1257};
  assert(field_action_count == 4 && !memcmp(field_actions, want, sizeof want));
  /* One commit, and the widget the user is typing in is left alone. */
  assert(r.commits == 2 && r.sets == sets + 2 && !strcmp(r.nodes[2].text, "Your name\n0\n"));
  assert(!strcmp(r.nodes[3].text, "Hi \xC3\xA9!") && !strcmp(r.nodes[4].text, "len=2 enters=0"));

  /* The same text again is not news. Emptying the field is. */
  assert(type(a, &r, 2, 0, "\xC3\xA9") == AXP_UI_OK && axp_app_pending_events(a) == 0);
  assert(axp_app_edit(a, r.nodes[2].token, 0, NULL, 0) == AXP_UI_QUEUED);
  assert(axp_app_drain(a) == AXP_UI_OK);
  assert(field_action_count == 6 && !strcmp(r.nodes[3].text, "Hi !"));

  /* Enter is a press of the field. */
  assert(axp_app_press(a, r.nodes[2].token) == AXP_UI_QUEUED && axp_app_drain(a) == AXP_UI_OK);
  assert(field_actions[6] == 1258 && !strcmp(r.nodes[4].text, "len=0 enters=1"));
  assert(axp_app_press_slider(a, r.nodes[2].token, 0) == AXP_UI_BAD_ARGUMENT);
  finish(a);
}

static void test_fast_typing_shares_one_event(void) {
  rec r; axp_app *a = start_form(&r);
  char text[AXP_UI_MAX_FIELD_BYTES + 1] = "";
  for (size_t i = 0; i < AXP_UI_MAX_FIELD_BYTES; ++i) { /* far more than the queue holds */
    strcat(text, "a");
    assert(type(a, &r, 2, 0, text) == AXP_UI_QUEUED);
  }
  assert(axp_app_pending_events(a) == 1 && r.drains == 1);
  assert(type(a, &r, 2, 0, text) == AXP_UI_OK);
  assert(axp_app_drain(a) == AXP_UI_OK && field_action_count == 258);
  assert(form_of(axp_app_state(a)).len == 256);
  finish(a);

  /* A press between two edits keeps all three, in order. */
  a = start_form(&r);
  assert(type(a, &r, 2, 0, "a") == AXP_UI_QUEUED);
  assert(axp_app_press(a, r.nodes[7].token) == AXP_UI_QUEUED);
  assert(type(a, &r, 2, 0, "ab") == AXP_UI_QUEUED && axp_app_pending_events(a) == 3);
  assert(axp_app_drain(a) == AXP_UI_OK);
  const int64_t want[] = {1000, 1001 + 'a', 1257, 3, 1000, 1001 + 'a', 1001 + 'b', 1257};
  assert(field_action_count == 8 && !memcmp(field_actions, want, sizeof want));
  finish(a);
}

static void test_guest_replaces_field_text(void) {
  rec r; axp_app *a = start_form(&r);
  assert(type(a, &r, 2, 0, "Al") == AXP_UI_QUEUED && axp_app_drain(a) == AXP_UI_OK);
  const int commits = r.commits;
  assert(axp_app_press(a, r.nodes[5].token) == AXP_UI_QUEUED);
  /* Typed after the press but before it ran: the guest's new text wins. */
  assert(type(a, &r, 2, 0, "Ali") == AXP_UI_QUEUED);
  assert(axp_app_drain(a) == AXP_UI_OK && axp_app_stale_presses(a) == 1);
  assert(!strcmp(r.nodes[2].text, "Your name\n1\n") && !strcmp(r.nodes[3].text, "Hi !"));
  assert(r.commits == commits + 1); /* field and label change together */
  assert(type(a, &r, 2, 0, "x") == AXP_UI_STALE && type(a, &r, 2, 2, "x") == AXP_UI_STALE);
  assert(type(a, &r, 2, 1, "x") == AXP_UI_QUEUED && axp_app_drain(a) == AXP_UI_OK);
  assert(!strcmp(r.nodes[3].text, "Hi x!"));
  finish(a);
}

static void test_rebuilt_field_keeps_what_was_typed(void) {
  rec r; axp_app *a = start_form(&r);
  const axp_ui_handle_v1 old = r.nodes[2].token;
  const int64_t field = axp_app_field(a, old);
  assert(field != 0);
  assert(type(a, &r, 2, 0, "abc") == AXP_UI_QUEUED);
  assert(axp_app_press(a, r.nodes[7].token) == AXP_UI_QUEUED);
  assert(type(a, &r, 2, 0, "abcd") == AXP_UI_QUEUED);
  /* "abc" rebuilds the field as node 3 while "abcd" still waits. */
  assert(axp_app_drain(a) == AXP_UI_OK);
  assert(r.nodes[3].kind == AXP_NODE_FIELD && !strcmp(r.nodes[3].text, "Your name\n0\nabcd"));
  assert(!strcmp(r.nodes[4].text, "Hi abcd!"));
  assert(axp_app_stale_presses(a) == 1); /* only the button press was lost */
  assert(axp_app_edit(a, old, 0, "z", 1) == AXP_UI_STALE);
  /* An adapter can tell that the new widget is the same field. */
  assert(axp_app_field(a, r.nodes[3].token) == field && axp_app_field(a, old) == 0);
  assert(axp_app_field(a, r.nodes[6].token) == 0 && axp_app_field(NULL, old) == 0);

  /* Off screen the text stays, and labels can still show it. */
  assert(axp_app_press(a, r.nodes[7].token) == AXP_UI_QUEUED && axp_app_drain(a) == AXP_UI_OK);
  assert(r.nodes[3].kind == AXP_NODE_TEXT && !strcmp(r.nodes[4].text, "Hi abcd!"));
  assert(axp_app_press(a, r.nodes[7].token) == AXP_UI_QUEUED && axp_app_drain(a) == AXP_UI_OK);
  assert(!strcmp(r.nodes[3].text, "Your name\n0\nabcd"));

  /* Typing in a field that an earlier event hid is dropped. */
  assert(axp_app_press(a, r.nodes[7].token) == AXP_UI_QUEUED);
  assert(type(a, &r, 3, 0, "late") == AXP_UI_QUEUED);
  assert(axp_app_drain(a) == AXP_UI_OK && !strcmp(r.nodes[4].text, "Hi abcd!"));
  finish(a);
}

static void test_bad_edits(void) {
  rec r; axp_app *a = start_form(&r);
  char longest[AXP_UI_MAX_FIELD_BYTES + 2];
  memset(longest, 'a', sizeof longest); longest[sizeof longest - 1] = '\0';
  const axp_ui_handle_v1 field = r.nodes[2].token;
  assert(type(a, &r, 2, 0, longest) == AXP_UI_BAD_ARGUMENT);
  const char *const bad[] = {"a\nb", "a\tb", "\x7F", "\xC2\x85", "\xE2\x80\xA8", "\xC3", "\xC0\x80"};
  for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i)
    assert(type(a, &r, 2, 0, bad[i]) == AXP_UI_BAD_ARGUMENT);
  assert(axp_app_edit(a, field, 0, "a\0b", 3) == AXP_UI_BAD_ARGUMENT);
  assert(axp_app_edit(a, field, 0, NULL, 1) == AXP_UI_BAD_ARGUMENT);
  assert(axp_app_edit(NULL, field, 0, "a", 1) == AXP_UI_BAD_ARGUMENT);
  assert(type(a, &r, 5, 0, "a") == AXP_UI_BAD_ARGUMENT); /* a button */
  axp_ui_handle_v1 forged = field; forged.nonce_hi ^= 1;
  assert(axp_app_edit(a, forged, 0, "a", 1) == AXP_UI_STALE);
  assert(axp_app_edit(a, (axp_ui_handle_v1){0, 0, 0}, 0, "a", 1) == AXP_UI_STALE);
  r.on_ui = 0;
  assert(type(a, &r, 2, 0, "a") == AXP_UI_WRONG_THREAD);
  r.on_ui = 1;
  assert(axp_app_pending_events(a) == 0 && field_action_count == 0);

  /* A full queue refuses a new edit; the adapter sends it again later. */
  while (axp_app_press(a, r.nodes[7].token) == AXP_UI_QUEUED) {}
  assert(type(a, &r, 2, 0, "a") == AXP_UI_QUOTA);
  assert(axp_app_drain(a) == AXP_UI_OK && !strcmp(r.nodes[3].text, "Hi !"));
  assert(type(a, &r, 2, 0, "a") == AXP_UI_QUEUED);
  assert(axp_app_close(a) == AXP_UI_OK && type(a, &r, 2, 0, "b") == AXP_UI_CLOSED_SCENE);
  axp_app_destroy(a);
}

/* A label next to a field, with any label bytes; values below 0 are inserts. */
static int64_t label_bytes[600];
static int64_t label_len, label_kind, field_kind_action, label_field_len = 5;
static int64_t l_count(int64_t s) { (void)s; return 3; }
static int64_t l_kind(int64_t s, int64_t n) { (void)s; return n == 0 ? AXP_NODE_COLUMN : n == 1 ? label_kind : AXP_NODE_FIELD; }
static int64_t l_action(int64_t s, int64_t n) { (void)s; return n == 2 ? field_kind_action : 0; }
static int64_t l_len(int64_t s, int64_t n) { (void)s; return n == 0 ? 0 : n == 1 ? label_len : label_field_len; }
static int64_t l_byte(int64_t s, int64_t n, int64_t p) { (void)s; return n == 1 ? label_bytes[p] : "N\n0\nZ"[p]; }
static int64_t l_update(int64_t s, int64_t action) { (void)action; field_kind_action = 5000; return s; }
static const axp_guest_v1 LABEL = {g_major, g_minor, g_init, l_update, l_count, l_kind, g_parent, l_action, l_len, l_byte};
static axp_ui_result label_fails(void) {
  rec r; axp_app *a = make(&r, &LABEL);
  const axp_ui_result started = axp_app_start(a);
  assert((started == AXP_UI_OK) == (r.quarantines == 0) && r.creates == (r.quarantines ? 0 : 3));
  finish(a);
  return r.last_quarantine;
}
static void test_inserts(void) {
  label_kind = AXP_NODE_TEXT; field_kind_action = 1000;
  /* The field comes after the label and its first contents still show. */
  label_len = 3; label_bytes[0] = '<'; label_bytes[1] = -1000; label_bytes[2] = '>';
  rec r; axp_app *a = make(&r, &LABEL);
  assert(axp_app_start(a) == AXP_UI_OK && !strcmp(r.nodes[2].text, "<Z>"));
  /* A field that changes its action is a new field, so its node is rebuilt. */
  const int creates = r.creates;
  label_bytes[1] = '-';
  assert(axp_app_press(a, r.nodes[3].token) == AXP_UI_QUEUED && axp_app_drain(a) == AXP_UI_OK);
  assert(r.creates == creates + 1 && r.removes == 1 && !strcmp(r.nodes[2].text, "<->"));
  finish(a);
  field_kind_action = 1000;

  label_bytes[1] = -999; assert(label_fails() == AXP_UI_BAD_ARGUMENT); /* never shown */
  label_bytes[1] = -1001; assert(label_fails() == AXP_UI_BAD_ARGUMENT);
  label_bytes[1] = INT64_MIN; assert(label_fails() == AXP_UI_BAD_ARGUMENT);
  label_bytes[1] = -1000; label_kind = AXP_NODE_BUTTON; assert(label_fails() == AXP_UI_BAD_ARGUMENT);
  label_kind = AXP_NODE_TEXT;

  /* An insert counts as 256 bytes whatever the field holds. */
  for (int i = 0; i < 600; ++i) label_bytes[i] = 'a';
  label_bytes[0] = -1000;
  label_len = 257; assert(label_fails() == 0);
  label_len = 258; assert(label_fails() == AXP_UI_QUOTA);
  label_bytes[1] = -1000; label_len = 2; assert(label_fails() == 0);
  label_len = 3; assert(label_fails() == AXP_UI_QUOTA);
  label_bytes[2] = -1000; assert(label_fails() == AXP_UI_QUOTA);

  /* Half a character on each side would be valid only until someone types. */
  label_field_len = 4;
  label_len = 3; label_bytes[0] = 0xC3; label_bytes[1] = -1000; label_bytes[2] = 0xA9;
  assert(label_fails() == AXP_UI_BAD_ARGUMENT);
  label_field_len = 5;
}

/* Shows one field per state, each with its own action. */
static int64_t m_update(int64_t s, int64_t action) { (void)action; return s + 1; }
static int64_t m_count(int64_t s) { (void)s; return 2; }
static int64_t m_kind(int64_t s, int64_t n) { (void)s; return n == 0 ? AXP_NODE_COLUMN : AXP_NODE_FIELD; }
static int64_t m_action(int64_t s, int64_t n) { return n == 0 ? 0 : 1 + s * AXP_FIELD_ACTIONS; }
static int64_t m_len(int64_t s, int64_t n) { (void)s; return n == 0 ? 0 : 4; }
static int64_t m_byte(int64_t s, int64_t n, int64_t p) { (void)s; (void)n; return "N\n0\n"[p]; }
static const axp_guest_v1 MANY = {g_major, g_minor, g_init, m_update, m_count, m_kind, g_parent, m_action, m_len, m_byte};
static void test_field_limit(void) {
  rec r; axp_app *a = make(&r, &MANY);
  assert(axp_app_start(a) == AXP_UI_OK);
  for (uint32_t i = 1; i < AXP_UI_MAX_FIELDS; ++i)
    assert(axp_app_press(a, r.nodes[2].token) == AXP_UI_QUEUED && axp_app_drain(a) == AXP_UI_OK);
  /* An outside batch with one field too many is refused and changes nothing. */
  uint8_t bytes[128];
  axp_wire_writer w; axp_wire_writer_init(&w, bytes, sizeof bytes);
  axp_wire_write_create(&w, AXP_NODE_FIELD, 3, 1, 900000, (const uint8_t *)"N\n0\n", 4);
  axp_ui_batch_v1 b; memset(&b, 0, sizeof b);
  b.struct_size = sizeof b; b.scene = axp_app_scene(a); b.expected_revision = axp_app_revision(a);
  b.encoded_data = bytes; b.encoded_size = (uint32_t)w.size; b.operation_count = w.op_count;
  const int creates = r.creates;
  assert(axp_app_submit(a, &b) == AXP_UI_QUOTA && r.creates == creates && !axp_app_quarantined(a));
  /* One of the sixteen may return. */
  axp_wire_writer_init(&w, bytes, sizeof bytes);
  axp_wire_write_create(&w, AXP_NODE_FIELD, 3, 1, 1, (const uint8_t *)"N\n1\nhey", 7);
  axp_wire_write_set_text(&w, 3, (const uint8_t *)"N\n2\nyou", 7);
  b.encoded_size = (uint32_t)w.size; b.operation_count = w.op_count;
  assert(axp_app_submit(a, &b) == AXP_UI_OK && !strcmp(r.nodes[3].text, "N\n2\nyou"));
  assert(type(a, &r, 3, 2, "you") == AXP_UI_OK && type(a, &r, 3, 2, "me") == AXP_UI_QUEUED);
  finish(a);

  a = make(&r, &MANY);
  assert(axp_app_start(a) == AXP_UI_OK);
  for (uint32_t i = 1; i < AXP_UI_MAX_FIELDS; ++i)
    assert(axp_app_press(a, r.nodes[2].token) == AXP_UI_QUEUED && axp_app_drain(a) == AXP_UI_OK);
  assert(axp_app_press(a, r.nodes[2].token) == AXP_UI_QUEUED);
  assert(axp_app_drain(a) == AXP_UI_QUARANTINED && r.last_quarantine == AXP_UI_QUOTA);
  finish(a);
}

/* Two fields, actions 1000 and 2000, with a label showing both. */
static int64_t p_count(int64_t s) { (void)s; return 4; }
static int64_t p_kind(int64_t s, int64_t n) { (void)s; return n == 0 ? AXP_NODE_COLUMN : n == 3 ? AXP_NODE_TEXT : AXP_NODE_FIELD; }
static int64_t p_action(int64_t s, int64_t n) { (void)s; return n == 1 || n == 2 ? n * 1000 : 0; }
static int64_t p_len(int64_t s, int64_t n) { (void)s; return n == 0 ? 0 : n == 3 ? 2 : 4; }
static int64_t p_byte(int64_t s, int64_t n, int64_t p) { (void)s; return n == 3 ? -1000 * (p + 1) : "N\n0\n"[p]; }
static const axp_guest_v1 PAIR = {g_major, g_minor, g_init, g_update, p_count, p_kind, g_parent, p_action, p_len, p_byte};
static void test_two_fields_are_separate(void) {
  rec r; axp_app *a = make(&r, &PAIR);
  assert(axp_app_start(a) == AXP_UI_OK);
  assert(type(a, &r, 2, 0, "same") == AXP_UI_QUEUED && type(a, &r, 3, 0, "same") == AXP_UI_QUEUED);
  assert(type(a, &r, 2, 0, "one") == AXP_UI_QUEUED && axp_app_pending_events(a) == 3);
  assert(axp_app_drain(a) == AXP_UI_OK && !strcmp(r.nodes[4].text, "onesame"));
  finish(a);
}

static void test_edits_follow_their_tickets(void) {
  rec r; memset(&r, 0, sizeof r); atomic_init(&r.drains, 0); r.on_ui = 1;
  axp_adapter_v2 v2 = {adapter_for(&r), post_ticket};
  v2.base.struct_size = sizeof v2;
  axp_app *a = NULL;
  posted = 0;
  assert(axp_app_create(&FORM, &v2.base, &a) == AXP_UI_OK && axp_app_start(a) == AXP_UI_OK);
  assert(type(a, &r, 2, 0, "a") == AXP_UI_QUEUED);
  assert(axp_app_press(a, r.nodes[7].token) == AXP_UI_QUEUED);
  assert(type(a, &r, 2, 0, "b") == AXP_UI_QUEUED && type(a, &r, 2, 0, "bc") == AXP_UI_QUEUED);
  assert(posted == 3); /* "b" and "bc" share a ticket */
  assert(axp_dispatch_settle(tickets[2]) == AXP_UI_OK && !strcmp(r.nodes[3].text, "Hi bc!"));
  assert(axp_dispatch_settle(tickets[0]) == AXP_UI_OK && !strcmp(r.nodes[3].text, "Hi bc!"));
  assert(axp_app_stale_presses(a) == 1);
  axp_dispatch_cancel(tickets[1]);
  finish(a);

  memset(&r, 0, sizeof r); atomic_init(&r.drains, 0); r.on_ui = 1;
  axp_adapter_v3 v3 = {{adapter_for(&r), NULL}, post_value};
  v3.base.base.struct_size = sizeof v3;
  posted = 0;
  assert(axp_app_create(&FORM, &v3.base.base, &a) == AXP_UI_OK && axp_app_start(a) == AXP_UI_OK);
  assert(type(a, &r, 2, 0, "a") == AXP_UI_QUEUED && type(a, &r, 2, 0, "ab") == AXP_UI_QUEUED);
  assert(posted == 1 && axp_dispatch_value_settle(values[0]) == AXP_UI_OK);
  assert(!strcmp(r.nodes[3].text, "Hi ab!"));
  assert(type(a, &r, 2, 0, "abx") == AXP_UI_QUEUED && axp_dispatch_value_cancel(values[1]) == AXP_UI_OK);
  assert(axp_app_pending_events(a) == 0 && type(a, &r, 2, 0, "ab") == AXP_UI_OK);
  finish(a);
}

typedef struct field_hammer { axp_app *app; axp_ui_handle_v1 token; } field_hammer;
static void *hammer_while_typing(void *ctx) {
  const field_hammer *h = ctx;
  for (int i = 0; i < 2000; ++i) (void)axp_app_press(h->app, h->token);
  return NULL;
}
static void test_typing_while_others_press(void) {
  rec r; axp_app *a = start_form(&r);
  field_hammer h = {a, r.nodes[7].token};
  pthread_t threads[2];
  for (int i = 0; i < 2; ++i) assert(pthread_create(&threads[i], NULL, hammer_while_typing, &h) == 0);
  char text[2] = "a";
  for (int i = 0; i < 2000; ++i) {
    text[0] = (char)('a' + i % 26);
    const axp_ui_result typed = type(a, &r, 2, 0, text);
    assert(typed == AXP_UI_QUEUED || typed == AXP_UI_QUOTA || typed == AXP_UI_OK);
    if (i % 3 == 0) assert(axp_app_drain(a) == AXP_UI_OK);
  }
  for (int i = 0; i < 2; ++i) pthread_join(threads[i], NULL);
  assert(axp_app_drain(a) == AXP_UI_OK);
  assert(type(a, &r, 2, 0, "ok") == AXP_UI_QUEUED && axp_app_drain(a) == AXP_UI_OK);
  assert(!strcmp(r.nodes[3].text, "Hi ok!"));
  finish(a);
}

static rec *smoke_rec;
static axp_app *smoke_app;
static int smoke_read(void *ctx, uint32_t node, char *out, size_t cap) {
  (void)ctx; (void)cap; strcpy(out, smoke_rec->nodes[node].text); return 1;
}
static int smoke_press(void *ctx, uint32_t node) {
  (void)ctx; return axp_app_press(smoke_app, smoke_rec->nodes[node].token) == AXP_UI_QUEUED;
}
static int smoke_type(void *ctx, uint32_t node, const char *text) {
  (void)ctx; return type(smoke_app, smoke_rec, node, 0, text) == AXP_UI_QUEUED;
}
static void test_smoke_types(void) {
  static const axp_smoke_step steps[] = {
      {AXP_SMOKE_TYPE, 2, "Al"}, {AXP_SMOKE_EXPECT, 3, "Hi Al!"}, {AXP_SMOKE_PRESS, 2, 0},
      {AXP_SMOKE_EXPECT, 4, "len=2 enters=1"}, {AXP_SMOKE_END, 0, 0}};
  rec r; axp_app *a = start_form(&r);
  smoke_rec = &r; smoke_app = a;
  axp_smoke_script script = {"form", steps, 3, 0};
  axp_smoke_driver d = {NULL, smoke_press, smoke_read, NULL, NULL, smoke_type};
  axp_smoke smoke;
  axp_smoke_begin(&smoke, &script);
  axp_smoke_status status;
  while ((status = axp_smoke_tick(&smoke, a, &d)) == AXP_SMOKE_RUNNING) {
    script.final_trace = axp_app_trace(a);
    assert(axp_app_drain(a) == AXP_UI_OK);
  }
  assert(status == AXP_SMOKE_PASS);
  d.type = NULL;
  axp_smoke_begin(&smoke, &script);
  assert(axp_smoke_tick(&smoke, a, &d) == AXP_SMOKE_FAIL && strstr(smoke.message, "cannot type"));
  finish(a);
}

int main(void) {
  test_happy_path();
  test_trace_is_deterministic_despite_random_tokens();
  test_stale_and_forged_tokens();
  test_closed_apps_token_is_stale_in_the_next_app();
  test_wrong_thread();
  test_abi_negotiation();
  test_hostile_guests();
  test_switch_and_slider_presses();
  test_switch_token_dies_when_its_kind_changes();
  test_controls_cannot_have_children();
  test_slider_reports_the_picked_value();
  test_slider_range_is_rechecked_when_it_runs();
  test_slider_bad_views();
  test_slider_values_follow_their_tickets();
  test_quarantine_after_good_commit();
  test_mid_commit_adapter_failure();
  test_reentry_from_inside_a_commit_denied();
  test_queue_quota();
  test_close_revokes();
  test_destroy_waits_for_admitted_post();
  test_long_running_scene_rebuilds_buttons();
  test_submit_abi();
  test_concurrent_press();
  test_smoke_waits_for_visibility();
  test_field_sends_the_whole_text();
  test_fast_typing_shares_one_event();
  test_guest_replaces_field_text();
  test_rebuilt_field_keeps_what_was_typed();
  test_bad_edits();
  test_inserts();
  test_field_limit();
  test_two_fields_are_separate();
  test_edits_follow_their_tickets();
  test_typing_while_others_press();
  test_smoke_types();
  /* Destroying a live, unclosed app must still release its scene cleanly. */
  {
    rec r; axp_app *a = make(&r, &GOOD);
    assert(axp_app_start(a) == AXP_UI_OK);
    assert(axp_app_press(a, r.nodes[3].token) == AXP_UI_QUEUED);
    axp_app_destroy(a);
  }
  puts("app runtime tests: PASS");
  return 0;
}
