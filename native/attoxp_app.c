#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* getentropy on glibc */
#endif
#include "../include/attoxp_app.h"
#include "../include/attoxp_handle_table.h"
#include "../include/attoxp_cond.h"
#include "attoxp_wire_v1.h"
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <bcrypt.h>
#else
#include <unistd.h>
#endif

enum { HANDLE_KIND_SCENE = 1 };
#define QUEUE_CAPACITY 64u
/* Max outstanding independent schedule claims per scene. */
#define MAX_DISPATCH_CLAIMS 128u
/* Global process registry is bounded and recycled using a process-wide
 * monotonic generation. A historical value is never revived by slot reuse. */
#define VALUE_REGISTRY_SLOTS 256u
/* Stops a guest from spending unbounded time building one view. */
#define MAX_TEXT_BYTES AXP_UI_MAX_TEXT_BYTES

/* Each insert counts as a full field, so two already use the whole limit. */
#define MAX_TEXT_INSERTS (MAX_TEXT_BYTES / AXP_UI_MAX_FIELD_BYTES)

typedef struct staged_node {
  uint8_t kind;
  uint32_t parent; /* wire id; 0 = scene root */
  int64_t action;
  uint32_t text_len;
  uint8_t text[MAX_TEXT_BYTES];
  /* A TEXT node's inserts, in order: where in `text`, and which field. */
  uint32_t insert_count;
  uint32_t insert_at[MAX_TEXT_INSERTS];
  int64_t insert_field[MAX_TEXT_INSERTS];
} staged_node;

typedef struct retained_node {
  uint32_t text_len;
  uint8_t text[MAX_TEXT_BYTES];
  int64_t field_action; /* 0 unless the node is a field */
  int64_t action; /* the one the node was created with */
} retained_node;

/* What the user sees in a field. Kept until the app closes, also while the field
 * is off screen. `action` names the field; 0 marks a free slot. */
typedef struct field_text {
  int64_t action;
  int64_t revision;
  uint64_t last_edit;
  uint32_t len;
  uint8_t text[AXP_UI_MAX_FIELD_BYTES];
} field_text;

typedef enum event_kind { EVENT_PRESS = 0, EVENT_PICK = 1, EVENT_EDIT = 2 } event_kind;
typedef struct event_input {
  event_kind kind;
  int64_t value; /* PICK: the slider value */
  /* EDIT: the whole new text, for the field and revision the user saw. Edits
   * name the field and not its token, so typing survives a rebuilt widget. */
  int64_t field;
  int64_t revision;
  uint64_t number;
  uint32_t len;
  uint8_t text[AXP_UI_MAX_FIELD_BYTES];
} event_input;

struct axp_dispatch_ticket { axp_app *app; uint64_t sequence; };

struct axp_app {
  axp_guest_v1 guest;
  axp_screen_v1 screen; /* `event` is NULL for an app with a guest */
  axp_adapter_v1 adapter;
  void (*post_drain_ticket)(void *ctx, axp_dispatch_ticket *ticket);
  axp_ui_result (*post_drain_value)(void *ctx, axp_dispatch_value_v3 token);
  uint32_t dispatch_claims; /* under queue_mu */
  int destroy_requested; /* under queue_mu */
  axp_handle_table table;
  axp_principal principal;
  axp_handle scene;
  int64_t state;
  uint64_t revision;
  uint64_t trace;
  uint32_t stale_presses;
  axp_ui_result failure;
  int started, starting, closed, quarantined, committing, draining;

  axp_wire_tree tree;
  axp_wire_tree stage;
  retained_node retained[AXP_UI_MAX_NODES + 1u];
  staged_node view[AXP_UI_MAX_NODES];
  field_text fields[AXP_UI_MAX_FIELDS]; /* UI thread only */
  uint64_t edit_count;
  uint8_t encoded[ATTOXP_UI_MAX_BYTES];
  uint8_t copied[ATTOXP_UI_MAX_BYTES];

  axp_mutex queue_mu; /* guards the queue, tokens and callback reservations */
  axp_cond posts_idle;
  size_t inflight_posts; /* reservations made before queue_mu is released */
  axp_handle queue[QUEUE_CAPACITY];
  /* 0 denotes v1 callback; each v2 event has a unique scene-local sequence.
   * Cancel and settle target exactly their own queued event, not all events. */
  uint64_t queue_dispatch_sequences[QUEUE_CAPACITY];
  event_input queue_inputs[QUEUE_CAPACITY];
  uint64_t next_dispatch_sequence;
  uint32_t queue_head, queue_count;
  /* Live press tokens by node id; all zero when the node has none. These are not
   * table handles: the table retires identities for a scene's whole life, while a
   * long-running scene rebuilds buttons without limit. Each token gets fresh random
   * nonces and a generation that never repeats, so a stale one can never match. */
  axp_handle press_tokens[AXP_UI_MAX_NODES + 1u];
  /* Slider ranges by node id, all zero for other kinds. The tree has them too,
   * but only the UI thread may read the tree and presses come from any thread. */
  axp_wire_slider press_ranges[AXP_UI_MAX_NODES + 1u];
  uint64_t next_press_generation;
};

static int random_bytes(void *out, size_t n) {
#if defined(_WIN32)
  return BCryptGenRandom(NULL, (PUCHAR)out, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#elif defined(__APPLE__) || defined(__ANDROID__)
  arc4random_buf(out, n);
  return 1;
#else
  return getentropy(out, n) == 0;
#endif
}
static int random_u64(uint64_t *out) {
  /* CSPRNG failure or a broken host entropy provider must not spin forever
   * producing an invalid nonce. Four independent zero draws are an admission
   * failure; zero is reserved by every scene/token ABI. */
  for (unsigned attempt=0; attempt<4u; ++attempt) {
    if (!random_bytes(out, sizeof *out)) return 0;
    if (*out != 0) return 1;
  }
  return 0;
}

static axp_handle from_ui(axp_ui_handle_v1 h) {
  axp_handle r = {h.nonce_hi, h.nonce_lo, h.generation};
  return r;
}
static axp_ui_handle_v1 to_ui(axp_handle h) {
  axp_ui_handle_v1 r = {h.nonce_hi, h.nonce_lo, h.generation};
  return r;
}
static axp_ui_result map_table(axp_h_status s) {
  switch (s) {
    case AXP_H_OK: return AXP_UI_OK;
    case AXP_H_STALE: return AXP_UI_STALE;
    case AXP_H_DENIED: return AXP_UI_WRONG_OWNER;
    case AXP_H_CLOSED: return AXP_UI_CLOSED_SCENE;
    case AXP_H_QUOTA: return AXP_UI_QUOTA;
    default: return AXP_UI_BAD_ARGUMENT;
  }
}

/* Terminal. Revokes every token first so no late click reaches a dead tree. */
static void quarantine(axp_app *a, axp_ui_result why) {
  if (a->quarantined) return;
  axp_mutex_lock(&a->queue_mu);
  a->quarantined = 1;
  a->queue_count = 0;
  memset(a->press_tokens, 0, sizeof a->press_tokens);
  axp_mutex_unlock(&a->queue_mu);
  a->failure = why;
  axp_table_close_scene(&a->table, a->principal.app, a->principal.scene);
  if (a->adapter.quarantined) a->adapter.quarantined(a->adapter.ctx, why);
}

static void trace_mix(uint64_t *hash, const uint8_t *data, size_t size) {
  uint64_t h = *hash;
  for (size_t i = 0; i < size; ++i) {
    h ^= data[i];
    h *= 1099511628211ull;
  }
  *hash = h;
}

static axp_ui_result open_press_token(axp_app *a, uint32_t id, axp_handle *out) {
  uint64_t hi, lo;
  if (!random_u64(&hi) || !random_u64(&lo)) return AXP_UI_QUOTA;
  axp_mutex_lock(&a->queue_mu);
  /* A generation must never wrap: 0 is invalid and a reused value could
   * eventually revive a retired action token. Quarantine the scene when its
   * finite generation space is exhausted, before publishing a new token. */
  if (a->next_press_generation == UINT64_MAX) {
    axp_mutex_unlock(&a->queue_mu);
    return AXP_UI_QUOTA;
  }
  const axp_handle token = {hi, lo, ++a->next_press_generation};
  a->press_tokens[id] = token;
  axp_mutex_unlock(&a->queue_mu);
  *out = token;
  return AXP_UI_OK;
}
static void revoke_press_token(axp_app *a, uint32_t id) {
  axp_mutex_lock(&a->queue_mu);
  memset(&a->press_tokens[id], 0, sizeof a->press_tokens[id]);
  memset(&a->press_ranges[id], 0, sizeof a->press_ranges[id]);
  axp_mutex_unlock(&a->queue_mu);
}
static axp_ui_result set_press_range(axp_app *a, uint32_t id, const axp_wire_op *op) {
  axp_wire_slider range;
  if (!axp_wire_parse_slider(op->text, op->text_len, &range)) return AXP_UI_BAD_ARGUMENT;
  axp_mutex_lock(&a->queue_mu);
  a->press_ranges[id] = range;
  axp_mutex_unlock(&a->queue_mu);
  return AXP_UI_OK;
}
/* Caller holds queue_mu. Returns the node id, or 0 if no live token matches. */
static uint32_t find_press_token(const axp_app *a, axp_handle token) {
  if (token.generation == 0) return 0;
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id) {
    const axp_handle *live = &a->press_tokens[id];
    if (live->generation == token.generation && live->nonce_hi == token.nonce_hi &&
        live->nonce_lo == token.nonce_lo)
      return id;
  }
  return 0;
}

/* Caller holds queue_mu. Returns AXP_UI_QUEUED if the event may be queued. */
static axp_ui_result admit_press(const axp_app *a, axp_handle token, const event_input *in) {
  const uint32_t id = find_press_token(a, token);
  if (id == 0) return AXP_UI_STALE;
  const axp_wire_slider *range = &a->press_ranges[id];
  const int is_slider = range->min < range->max;
  const int is_pick = in->kind == EVENT_PICK;
  if (is_slider != is_pick) return AXP_UI_BAD_ARGUMENT;
  /* The guest may have narrowed the range while the user was dragging. */
  if (is_pick && (in->value < range->min || in->value > range->max)) return AXP_UI_STALE;
  return AXP_UI_QUEUED;
}

/* Kinds whose native widget gets a press token. Mirrors is_interactive() in the
 * vendored attoxp_wire.c, which is static there. */
static int interactive_kind(uint8_t kind) {
  return kind == AXP_NODE_BUTTON || kind == AXP_NODE_SWITCH ||
         kind == AXP_NODE_SLIDER || kind == AXP_NODE_FIELD;
}

static field_text *find_field(field_text *fields, int64_t action) {
  for (uint32_t i = 0; action > 0 && i < AXP_UI_MAX_FIELDS; ++i)
    if (fields[i].action == action) return &fields[i];
  return NULL;
}

/* Applies the guest's side of a field: its contents count when the field first
 * appears and when the revision changes. Repeating a call changes nothing. */
static axp_ui_result sync_field(field_text *fields, int64_t action, const uint8_t *text,
                                size_t len) {
  axp_wire_field from_guest;
  if (action < 1 || !axp_wire_parse_field(text, len, &from_guest)) return AXP_UI_BAD_ARGUMENT;
  field_text *f = find_field(fields, action);
  if (f && f->revision == from_guest.revision) return AXP_UI_OK;
  for (uint32_t i = 0; !f && i < AXP_UI_MAX_FIELDS; ++i)
    if (fields[i].action == 0) f = &fields[i];
  if (!f) return AXP_UI_QUOTA;
  f->action = action;
  f->revision = from_guest.revision;
  f->len = (uint32_t)from_guest.contents_len;
  memcpy(f->text, from_guest.contents, from_guest.contents_len);
  return AXP_UI_OK;
}

/* Runs sync_field for every field text in a validated batch, in order. `fields`
 * is a copy, so a batch with one field too many is refused before anything changes. */
static axp_ui_result sync_batch_fields(const axp_app *a, size_t size, field_text *fields) {
  int64_t actions[AXP_UI_MAX_NODES + 1u];
  for (uint32_t id = 0; id <= AXP_UI_MAX_NODES; ++id)
    actions[id] = a->tree.nodes[id].kind == AXP_NODE_FIELD ? a->tree.nodes[id].action : 0;
  axp_wire_cursor cursor;
  axp_wire_cursor_init(&cursor, a->copied, size);
  axp_wire_op op;
  while (axp_wire_next(&cursor, &op) == 1) {
    if (op.code == AXP_WIRE_CREATE)
      actions[op.id] = op.kind == AXP_NODE_FIELD ? op.action : 0;
    if ((op.code == AXP_WIRE_CREATE || op.code == AXP_WIRE_SET_TEXT) && actions[op.id] != 0) {
      const axp_ui_result synced = sync_field(fields, actions[op.id], op.text, op.text_len);
      if (synced != AXP_UI_OK) return synced;
    }
  }
  return AXP_UI_OK;
}

/* Caller holds queue_mu. The newest edit that has not run yet, or NULL. */
static event_input *newest_edit(axp_app *a, int64_t field, int64_t revision) {
  for (uint32_t pos = a->queue_count; pos > 0; --pos) {
    event_input *in = &a->queue_inputs[(a->queue_head + pos - 1) % QUEUE_CAPACITY];
    if (in->kind == EVENT_EDIT && in->field == field && in->revision == revision) return in;
  }
  return NULL;
}

/* Copies a node's text for the adapter. A field's contents become what the user
 * should see: a queued edit, else the stored text. The guest's own contents may be
 * older than either. */
static void adapter_text(axp_app *a, const axp_wire_op *op, int64_t field_action, char *out) {
  size_t len = op->text_len;
  memcpy(out, op->text, len);
  axp_wire_field f;
  if (field_action != 0 && axp_wire_parse_field(op->text, op->text_len, &f)) {
    len -= f.contents_len;
    axp_mutex_lock(&a->queue_mu);
    const event_input *typed = newest_edit(a, field_action, f.revision);
    const field_text *stored = find_field(a->fields, field_action);
    if (typed) {
      memcpy(out + len, typed->text, typed->len);
      len += typed->len;
    } else if (stored && stored->revision == f.revision) {
      memcpy(out + len, stored->text, stored->len);
      len += stored->len;
    } else {
      len += f.contents_len;
    }
    axp_mutex_unlock(&a->queue_mu);
  }
  out[len] = '\0';
}

static axp_ui_result apply_op(axp_app *a, const axp_wire_op *op) {
  char text[MAX_TEXT_BYTES + AXP_UI_MAX_FIELD_BYTES + 1u];
  retained_node *r = &a->retained[op->id];
  void *ctx = a->adapter.ctx;
  switch (op->code) {
    case AXP_WIRE_CREATE: {
      memset(r, 0, sizeof *r);
      r->action = op->action;
      if (op->kind == AXP_NODE_FIELD) r->field_action = op->action;
      adapter_text(a, op, r->field_action, text);
      memcpy(r->text, op->text, op->text_len);
      r->text_len = op->text_len;
      axp_ui_handle_v1 ui_token;
      const axp_ui_handle_v1 *token = NULL;
      if (interactive_kind(op->kind)) {
        /* Range first: a published slider token must never lack one. */
        if (op->kind == AXP_NODE_SLIDER) {
          const axp_ui_result ranged = set_press_range(a, op->id, op);
          if (ranged != AXP_UI_OK) return ranged;
        }
        axp_handle opened_token;
        const axp_ui_result opened = open_press_token(a, op->id, &opened_token);
        if (opened != AXP_UI_OK) return opened;
        ui_token = to_ui(opened_token);
        token = &ui_token;
      }
      return a->adapter.create_node(ctx, op->id, op->kind, op->parent, text, token);
    }
    case AXP_WIRE_SET_TEXT:
      adapter_text(a, op, r->field_action, text);
      memcpy(r->text, op->text, op->text_len);
      r->text_len = op->text_len;
      if (a->stage.nodes[op->id].kind == AXP_NODE_SLIDER) {
        const axp_ui_result ranged = set_press_range(a, op->id, op);
        if (ranged != AXP_UI_OK) return ranged;
      }
      return a->adapter.set_text(ctx, op->id, text);
    case AXP_WIRE_SET_ACTION:
      return AXP_UI_OK; /* Lives in the tree; the widget never sees actions. */
    case AXP_WIRE_REMOVE:
      /* Revoke before the native view goes, so a racing click reads as stale. */
      revoke_press_token(a, op->id);
      memset(r, 0, sizeof *r);
      return a->adapter.remove_node(ctx, op->id);
    default:
      return AXP_UI_BAD_ARGUMENT;
  }
}

/* All-or-nothing up to the point native mutation starts; quarantine after it. */
static axp_ui_result app_submit(axp_app *a, const axp_ui_batch_v1 *b) {
  if (!axp_ui_valid_batch_shape(b)) return AXP_UI_BAD_ARGUMENT;
  if (a->closed) return AXP_UI_CLOSED_SCENE;
  if (a->quarantined) return AXP_UI_QUARANTINED;
  if (!a->adapter.is_ui_thread(a->adapter.ctx)) return AXP_UI_WRONG_THREAD;
  if (a->committing) return AXP_UI_REENTRANT;
  const axp_h_status scene =
      axp_table_check(&a->table, a->principal, HANDLE_KIND_SCENE, from_ui(b->scene));
  if (scene != AXP_H_OK) return map_table(scene);
  if (b->expected_revision != a->revision) return AXP_UI_REVISION;
  if (a->revision == UINT64_MAX) return AXP_UI_QUOTA;

  /* The batch is borrowed: copy first so the caller cannot change it between
   * validation and commit. */
  memcpy(a->copied, b->encoded_data, b->encoded_size);
  const axp_ui_result valid = axp_wire_validate(&a->tree, a->copied, b->encoded_size,
                                                b->operation_count, &a->stage);
  if (valid != AXP_UI_OK) return valid;
  field_text fields[AXP_UI_MAX_FIELDS];
  memcpy(fields, a->fields, sizeof fields);
  const axp_ui_result synced = sync_batch_fields(a, b->encoded_size, fields);
  if (synced != AXP_UI_OK) return synced;
  memcpy(a->fields, fields, sizeof fields);

  a->committing = 1;
  axp_wire_cursor cursor;
  axp_wire_cursor_init(&cursor, a->copied, b->encoded_size);
  axp_wire_op op;
  while (axp_wire_next(&cursor, &op) == 1) {
    const axp_ui_result applied = apply_op(a, &op);
    if (applied != AXP_UI_OK) {
      a->committing = 0;
      quarantine(a, applied);
      return AXP_UI_QUARANTINED;
    }
  }
  memcpy(&a->tree, &a->stage, sizeof a->tree);
  a->revision++;
  uint8_t rev[8];
  for (int i = 0; i < 8; ++i) rev[i] = (uint8_t)(a->revision >> (8 * i));
  trace_mix(&a->trace, rev, sizeof rev);
  trace_mix(&a->trace, a->copied, b->encoded_size);
  /* The committed() callback is still an adapter callback: do not permit it
   * to recursively submit, drain or close the scene during publication. */
  if (a->adapter.committed) a->adapter.committed(a->adapter.ctx, a->revision);
  a->committing = 0;
  return AXP_UI_OK;
}

axp_ui_result axp_app_submit(axp_app *a, const axp_ui_batch_v1 *batch) {
  if (!a) return AXP_UI_BAD_ARGUMENT;
  if (a->screen.event) return AXP_UI_UNSUPPORTED;
  /* The trusted native caller cannot re-enter while guest or adapter code
   * holds a provisional view; the internal render() uses app_submit(). */
  if (a->starting || a->draining || a->committing) return AXP_UI_REENTRANT;
  if (!a->started) return AXP_UI_BAD_ARGUMENT;
  return app_submit(a, batch);
}

/* Each piece of text between inserts must be valid on its own. Otherwise an empty
 * field could join two halves of a character, and typing would stop the app. */
static axp_ui_result check_inserts(const staged_node *n) {
  if (n->text_len + n->insert_count * AXP_UI_MAX_FIELD_BYTES > MAX_TEXT_BYTES)
    return AXP_UI_QUOTA;
  uint32_t from = 0;
  for (uint32_t i = 0; i < n->insert_count; ++i) {
    if (!axp_wire_valid_text(n->text + from, n->insert_at[i] - from)) return AXP_UI_BAD_ARGUMENT;
    from = n->insert_at[i];
  }
  return axp_wire_valid_text(n->text + from, n->text_len - from) ? AXP_UI_OK
                                                                 : AXP_UI_BAD_ARGUMENT;
}
static axp_ui_result fill_inserts(axp_app *a, staged_node *n) {
  uint8_t text[MAX_TEXT_BYTES];
  uint32_t len = 0, from = 0;
  for (uint32_t i = 0; i < n->insert_count; ++i) {
    const field_text *f = find_field(a->fields, n->insert_field[i]);
    if (!f) return AXP_UI_BAD_ARGUMENT; /* never shown */
    memcpy(text + len, n->text + from, n->insert_at[i] - from);
    len += n->insert_at[i] - from;
    from = n->insert_at[i];
    memcpy(text + len, f->text, f->len);
    len += f->len;
  }
  memcpy(text + len, n->text + from, n->text_len - from);
  len += n->text_len - from;
  memcpy(n->text, text, len);
  n->text_len = len;
  return AXP_UI_OK;
}

/* Reads the whole view through the untrusted scalar boundary. */
static axp_ui_result pull_view(axp_app *a, uint32_t *out_count) {
  const axp_guest_v1 *g = &a->guest;
  const int64_t state = a->state;
  const int64_t count = g->node_count(state);
  if (count < 1 || count > (int64_t)AXP_UI_MAX_NODES) return AXP_UI_QUOTA;
  for (int64_t i = 0; i < count; ++i) {
    staged_node *n = &a->view[i];
    const int64_t kind = g->node_kind(state, i);
    if (kind < AXP_NODE_COLUMN || kind > AXP_NODE_FIELD) return AXP_UI_BAD_ARGUMENT;
    const int64_t parent = g->node_parent(state, i);
    /* parent < node makes a cycle unrepresentable. */
    if (i == 0 ? parent != -1 : (parent < 0 || parent >= i)) return AXP_UI_BAD_ARGUMENT;
    const int64_t len = g->node_text_len(state, i);
    if (len < 0) return AXP_UI_BAD_ARGUMENT;
    if (len > (int64_t)MAX_TEXT_BYTES) return AXP_UI_QUOTA;
    n->text_len = 0;
    n->insert_count = 0;
    for (int64_t p = 0; p < len; ++p) {
      const int64_t byte = g->node_text_byte(state, i, p);
      if (byte < 0 && byte != INT64_MIN && kind == AXP_NODE_TEXT) {
        if (n->insert_count == MAX_TEXT_INSERTS) return AXP_UI_QUOTA;
        n->insert_at[n->insert_count] = n->text_len;
        n->insert_field[n->insert_count++] = -byte;
        continue;
      }
      if (byte < 0 || byte > 255) return AXP_UI_BAD_ARGUMENT;
      n->text[n->text_len++] = (uint8_t)byte;
    }
    if (n->insert_count != 0) {
      const axp_ui_result checked = check_inserts(n);
      if (checked != AXP_UI_OK) return checked;
    }
    n->kind = (uint8_t)kind;
    n->parent = (uint32_t)(parent + 1);
    n->action = g->node_action(state, i);
  }
  /* All fields first, so a label is right in the commit that clears its field. */
  for (int64_t i = 0; i < count; ++i) {
    const staged_node *n = &a->view[i];
    if (n->kind != AXP_NODE_FIELD) continue;
    const axp_ui_result synced = sync_field(a->fields, n->action, n->text, n->text_len);
    if (synced != AXP_UI_OK) return synced;
  }
  for (int64_t i = 0; i < count; ++i) {
    if (a->view[i].insert_count == 0) continue;
    const axp_ui_result filled = fill_inserts(a, &a->view[i]);
    if (filled != AXP_UI_OK) return filled;
  }
  *out_count = (uint32_t)count;
  return AXP_UI_OK;
}

/* Sibling order is index order, so a structural change at index m rebuilds the
 * suffix from m: remove then append keeps every sibling list ordered. */
static void diff_view(axp_app *a, uint32_t count, axp_wire_writer *w) {
  uint32_t m = 0;
  while (m < count) {
    const axp_wire_node *old = &a->tree.nodes[m + 1];
    if (!old->live || old->kind != a->view[m].kind || old->parent != a->view[m].parent) break;
    /* Another action is another field. On a screen it is another control of any kind,
     * and a new widget, so a click that is under way can't land on the wrong one. */
    if ((old->kind == AXP_NODE_FIELD || (a->screen.event && interactive_kind(old->kind))) &&
        old->action != a->view[m].action)
      break;
    m++;
  }
  /* Leaves first. Ids above m never parent ids at or below m in a guest tree. */
  uint32_t children[AXP_UI_MAX_NODES + 1u];
  uint8_t live[AXP_UI_MAX_NODES + 1u];
  for (uint32_t id = 0; id <= AXP_UI_MAX_NODES; ++id) {
    children[id] = a->tree.nodes[id].children;
    live[id] = a->tree.nodes[id].live;
  }
  for (int progressed = 1; progressed;) {
    progressed = 0;
    for (uint32_t id = AXP_UI_MAX_NODES; id > m; --id) {
      if (!live[id] || children[id] != 0) continue;
      axp_wire_write_remove(w, id);
      live[id] = 0;
      const uint32_t parent = a->tree.nodes[id].parent;
      if (parent) children[parent]--;
      progressed = 1;
    }
  }
  for (uint32_t i = 0; i < m; ++i) {
    const staged_node *n = &a->view[i];
    const retained_node *r = &a->retained[i + 1];
    if (n->text_len != r->text_len || memcmp(n->text, r->text, n->text_len) != 0)
      axp_wire_write_set_text(w, i + 1, n->text, n->text_len);
    if (n->action != a->tree.nodes[i + 1].action)
      axp_wire_write_set_action(w, i + 1, n->action);
  }
  for (uint32_t i = m; i < count; ++i) {
    const staged_node *n = &a->view[i];
    axp_wire_write_create(w, n->kind, i + 1, n->parent, n->action, n->text, n->text_len);
  }
}

/* Takes a screen's nodes as the next view. A field that is no longer in it is forgotten:
 * the app process has its text and sends it along if the field comes back. */
static axp_ui_result take_view(axp_app *a, const axp_screen_node *nodes, uint32_t count) {
  if (count < 1 || count > AXP_UI_MAX_NODES) return AXP_UI_QUOTA;
  for (uint32_t i = 0; i < count; ++i) {
    staged_node *n = &a->view[i];
    const axp_screen_node *from = &nodes[i];
    if (from->kind < AXP_NODE_COLUMN || from->kind > AXP_NODE_FIELD) return AXP_UI_BAD_ARGUMENT;
    if (i == 0 ? from->parent != 0 : (from->parent < 1 || from->parent > i)) return AXP_UI_BAD_ARGUMENT;
    if (from->text_len > MAX_TEXT_BYTES) return AXP_UI_QUOTA;
    n->kind = (uint8_t)from->kind;
    n->parent = from->parent;
    n->action = from->action;
    n->insert_count = 0;
    n->text_len = from->text_len;
    if (from->text_len) memcpy(n->text, from->text, from->text_len);
  }
  for (uint32_t f = 0; f < AXP_UI_MAX_FIELDS; ++f) {
    int shown = 0;
    for (uint32_t i = 0; i < count && !shown; ++i)
      shown = a->view[i].kind == AXP_NODE_FIELD && a->view[i].action == a->fields[f].action;
    if (!shown) memset(&a->fields[f], 0, sizeof a->fields[f]);
  }
  return AXP_UI_OK;
}

static axp_ui_result commit_view(axp_app *a, uint32_t count);

/* A bad view is a guest bug, so it kills the app rather than half-rendering. */
static axp_ui_result render(axp_app *a) {
  uint32_t count = 0;
  const axp_ui_result pulled = pull_view(a, &count);
  if (pulled != AXP_UI_OK) {
    quarantine(a, pulled);
    return AXP_UI_QUARANTINED;
  }
  return commit_view(a, count);
}

static axp_ui_result commit_view(axp_app *a, uint32_t count) {
  axp_wire_writer w;
  axp_wire_writer_init(&w, a->encoded, sizeof a->encoded);
  diff_view(a, count, &w);
  if (w.op_count == 0) return AXP_UI_OK;
  if (w.overflowed || w.op_count > ATTOXP_UI_MAX_OPS) {
    quarantine(a, AXP_UI_QUOTA);
    return AXP_UI_QUARANTINED;
  }
  axp_ui_batch_v1 batch;
  memset(&batch, 0, sizeof batch);
  batch.struct_size = sizeof batch;
  batch.scene = to_ui(a->scene);
  batch.expected_revision = a->revision;
  batch.request_id = a->revision + 1;
  batch.encoded_data = a->encoded;
  batch.encoded_size = (uint32_t)w.size;
  batch.operation_count = w.op_count;
  const axp_ui_result submitted = app_submit(a, &batch);
  if (submitted != AXP_UI_OK && !a->quarantined) quarantine(a, submitted);
  return submitted;
}

/* Exactly one of `guest` and `screen` is given. */
static axp_ui_result create_app(const axp_guest_v1 *guest, const axp_screen_v1 *screen,
                                const axp_adapter_v1 *adapter, axp_app **out) {
  if (!out) return AXP_UI_BAD_ARGUMENT;
  /* On every failure, the caller must never retain a stale app pointer.
   * Do this before guest/adapter validation and before allocating resources. */
  *out = NULL;
  if ((!guest && !screen) || !adapter ||
      (adapter->struct_size != sizeof *adapter &&
       adapter->struct_size != sizeof(axp_adapter_v2) &&
       adapter->struct_size != sizeof(axp_adapter_v3)) ||
      adapter->reserved_zero != 0)
    return AXP_UI_BAD_ARGUMENT;
  /* A v2 is explicitly opt-in. Never inspect the tail of a v1 adapter. */
  const int is_v2 = adapter->struct_size == sizeof(axp_adapter_v2);
  const int is_v3 = adapter->struct_size == sizeof(axp_adapter_v3);
  const axp_adapter_v2 *v2 = is_v2 ? (const axp_adapter_v2 *)adapter : NULL;
  const axp_adapter_v3 *v3 = is_v3 ? (const axp_adapter_v3 *)adapter : NULL;
  if ((is_v2 && !v2->post_drain_ticket) ||
      (is_v3 && !v3->post_drain_value) ||
      (!is_v2 && !is_v3 && !screen && !adapter->post_drain) ||
      !adapter->is_ui_thread || !adapter->create_node ||
      !adapter->set_text || !adapter->remove_node)
    return AXP_UI_BAD_ARGUMENT;
  if (screen && (screen->struct_size != sizeof *screen || screen->reserved_zero != 0 || !screen->event))
    return AXP_UI_BAD_ARGUMENT;
  if (guest && (!guest->abi_major || !guest->abi_minor || !guest->init || !guest->update ||
      !guest->node_count || !guest->node_kind || !guest->node_parent ||
      !guest->node_action || !guest->node_text_len || !guest->node_text_byte))
    return AXP_UI_BAD_ARGUMENT;
  if (guest && (guest->abi_major() != AXP_GUEST_ABI_MAJOR || guest->abi_minor() != AXP_GUEST_ABI_MINOR))
    return AXP_UI_BAD_ABI;
  axp_app *a = (axp_app *)calloc(1, sizeof *a);
  if (!a) return AXP_UI_QUOTA;
  if (guest) a->guest = *guest;
  else a->screen = *screen;
  a->adapter = *adapter;
  a->post_drain_ticket = is_v2 ? v2->post_drain_ticket : NULL;
  a->post_drain_value = is_v3 ? v3->post_drain_value : NULL;
  a->trace = 14695981039346656037ull;
  a->principal.actor = 1;
  if (axp_mutex_init(&a->queue_mu) != 0) {
    free(a);
    return AXP_UI_QUOTA;
  }
  if (axp_cond_init(&a->posts_idle) != 0) {
    axp_mutex_destroy(&a->queue_mu);
    free(a);
    return AXP_UI_QUOTA;
  }
  if (axp_table_init(&a->table) != AXP_H_OK) {
    axp_cond_destroy(&a->posts_idle);
    axp_mutex_destroy(&a->queue_mu);
    free(a);
    return AXP_UI_QUOTA;
  }
  uint64_t scene_hi, scene_lo;
  if (!random_u64(&a->principal.app) || !random_u64(&a->principal.scene) ||
      !random_u64(&scene_hi) || !random_u64(&scene_lo) ||
      axp_table_open(&a->table, a->principal, HANDLE_KIND_SCENE, scene_hi, scene_lo,
                     &a->scene) != AXP_H_OK) {
    axp_table_destroy(&a->table);
    axp_cond_destroy(&a->posts_idle);
    axp_mutex_destroy(&a->queue_mu);
    free(a);
    return AXP_UI_QUOTA;
  }
  axp_wire_tree_init(&a->tree);
  *out = a;
  return AXP_UI_OK;
}

axp_ui_result axp_app_create(const axp_guest_v1 *guest, const axp_adapter_v1 *adapter,
                             axp_app **out) {
  return create_app(guest, NULL, adapter, out);
}
axp_ui_result axp_app_create_screen(const axp_screen_v1 *screen, const axp_adapter_v1 *adapter,
                                    axp_app **out) {
  return create_app(NULL, screen, adapter, out);
}

/* The checks that axp_app_show and axp_app_stop share. */
static axp_ui_result screen_ready(const axp_app *a) {
  if (!a || !a->screen.event) return AXP_UI_BAD_ARGUMENT;
  if (!a->adapter.is_ui_thread(a->adapter.ctx)) return AXP_UI_WRONG_THREAD;
  if (a->closed) return AXP_UI_CLOSED_SCENE;
  if (a->quarantined) return AXP_UI_QUARANTINED;
  return a->committing ? AXP_UI_REENTRANT : AXP_UI_OK;
}
axp_ui_result axp_app_show(axp_app *a, const axp_screen_node *nodes, uint32_t count) {
  const axp_ui_result ready = screen_ready(a);
  if (ready != AXP_UI_OK) return ready;
  if (!nodes) return AXP_UI_BAD_ARGUMENT;
  a->started = 1;
  const axp_ui_result taken = take_view(a, nodes, count);
  if (taken != AXP_UI_OK) {
    quarantine(a, taken);
    return AXP_UI_QUARANTINED;
  }
  return commit_view(a, count);
}
axp_ui_result axp_app_stop(axp_app *a, axp_ui_result why) {
  const axp_ui_result ready = screen_ready(a);
  if (ready == AXP_UI_OK) quarantine(a, why);
  return ready;
}

axp_ui_result axp_app_start(axp_app *a) {
  if (!a || a->screen.event) return AXP_UI_BAD_ARGUMENT;
  if (!a->adapter.is_ui_thread(a->adapter.ctx)) return AXP_UI_WRONG_THREAD;
  if (a->closed) return AXP_UI_CLOSED_SCENE;
  if (a->started) return AXP_UI_BAD_ARGUMENT;
  a->started = 1;
  a->starting = 1;
  a->state = a->guest.init();
  const axp_ui_result result = render(a);
  a->starting = 0;
  return result;
}

typedef struct axp_value_entry {
  axp_dispatch_value_v3 value;
  axp_app *app;
  uint64_t sequence;
  unsigned state; /* 0=vacant/reusable, 1=pending, 2=claimed */
} axp_value_entry;
static axp_mutex value_registry_mu = AXP_MUTEX_STATIC_INIT;
static axp_value_entry value_registry[VALUE_REGISTRY_SLOTS];
static uint64_t value_next_generation;

static int value_same(axp_dispatch_value_v3 l, axp_dispatch_value_v3 r) {
  return l.generation != 0 && l.generation == r.generation &&
         l.nonce_hi == r.nonce_hi && l.nonce_lo == r.nonce_lo;
}
static axp_value_entry *value_find(axp_dispatch_value_v3 token) {
  for (uint32_t i = 0; i < VALUE_REGISTRY_SLOTS; ++i) {
    axp_value_entry *e = &value_registry[i];
    if (e->state != 0 && value_same(token, e->value)) return e;
  }
  return NULL;
}

/* Lock order on admission: value_registry_mu -> app.queue_mu; every other
 * operation releases value_registry_mu before touching app.queue_mu.
 * Never call a guest or adapter while either mutex is held. */
static axp_ui_result app_press_value(axp_app *a, axp_ui_handle_v1 token,
                                     const event_input *in) {
  /* Reject obvious invalid admissions before requesting OS entropy. These
   * checks are only advisory: close, quarantine, revocation and queue quotas
   * MUST be revalidated after random draws under the final registry/scene
   * locks. A producer's raw app pointer remains caller-owned until joined. */
  axp_mutex_lock(&a->queue_mu);
  axp_ui_result preliminary = AXP_UI_QUEUED;
  if (a->closed || a->destroy_requested) preliminary = AXP_UI_CLOSED_SCENE;
  else if (a->quarantined) preliminary = AXP_UI_QUARANTINED;
  else if ((preliminary = admit_press(a, from_ui(token), in)) != AXP_UI_QUEUED) {}
  else if (a->queue_count == QUEUE_CAPACITY ||
           a->dispatch_claims == MAX_DISPATCH_CLAIMS ||
           a->next_dispatch_sequence == UINT64_MAX)
    preliminary = AXP_UI_QUOTA;
  axp_mutex_unlock(&a->queue_mu);
  if (preliminary != AXP_UI_QUEUED) return preliminary;

  /* Never run getentropy/BCryptGenRandom while holding global registry or
   * scene locks. A blocking entropy provider may delay this producer, but
   * must not stall admission or settlement for independent scenes. */
  axp_dispatch_value_v3 value = {0};
  if (!random_u64(&value.nonce_hi) || !random_u64(&value.nonce_lo))
    return AXP_UI_QUOTA;

  axp_mutex_lock(&value_registry_mu);
  axp_value_entry *entry = NULL;
  for (uint32_t i = 0; i < VALUE_REGISTRY_SLOTS; ++i) {
    if (!value_registry[i].state) { entry = &value_registry[i]; break; }
  }
  axp_mutex_lock(&a->queue_mu);
  axp_ui_result result = AXP_UI_QUEUED;
  if (a->closed || a->destroy_requested) result = AXP_UI_CLOSED_SCENE;
  else if (a->quarantined) result = AXP_UI_QUARANTINED;
  else if ((result = admit_press(a, from_ui(token), in)) != AXP_UI_QUEUED) {}
  else if (!entry || a->queue_count == QUEUE_CAPACITY ||
           a->dispatch_claims == MAX_DISPATCH_CLAIMS ||
           a->next_dispatch_sequence == UINT64_MAX ||
           value_next_generation == UINT64_MAX) result = AXP_UI_QUOTA;
  /* Final admission recheck handles concurrent close/cancel/quota
   * changes while OS entropy was fetched without locks. */
  if (result == AXP_UI_QUEUED) {
    value.generation = ++value_next_generation;
    const uint64_t sequence = ++a->next_dispatch_sequence;
    const uint32_t slot = (a->queue_head + a->queue_count) % QUEUE_CAPACITY;
    a->queue[slot] = from_ui(token);
    a->queue_dispatch_sequences[slot] = sequence;
    a->queue_inputs[slot] = *in;
    ++a->queue_count;
    ++a->dispatch_claims; /* strong claim before any posted callback */
    entry->value = value;
    entry->sequence = sequence;
    entry->app = a;
    entry->state = 1; /* publish authenticated ticket atomically */
  }
  axp_mutex_unlock(&a->queue_mu);
  axp_mutex_unlock(&value_registry_mu);
  if (result == AXP_UI_QUEUED) {
    const axp_ui_result posted = a->post_drain_value(a->adapter.ctx, value);
    if (posted != AXP_UI_OK) {
      /* A rejecting scheduler MUST NOT leak the queue event or the pin. */
      (void)axp_dispatch_value_cancel(value);
      return posted;
    }
  }
  return result;
}

static axp_ui_result app_press(axp_app *a, axp_ui_handle_v1 token, const event_input *in);

axp_ui_result axp_app_press(axp_app *a, axp_ui_handle_v1 token) {
  const event_input in = {.kind = EVENT_PRESS};
  return app_press(a, token, &in);
}
axp_ui_result axp_app_press_slider(axp_app *a, axp_ui_handle_v1 token, int64_t value) {
  const event_input in = {.kind = EVENT_PICK, .value = value};
  return app_press(a, token, &in);
}
int64_t axp_app_field(axp_app *a, axp_ui_handle_v1 token) {
  if (!a) return 0;
  axp_mutex_lock(&a->queue_mu);
  const uint32_t id = find_press_token(a, from_ui(token));
  axp_mutex_unlock(&a->queue_mu);
  return a->retained[id].field_action; /* 0 for id 0, which is unused */
}
axp_ui_result axp_app_edit(axp_app *a, axp_ui_handle_v1 token, int64_t revision,
                           const char *text, size_t len) {
  if (!a || len > AXP_UI_MAX_FIELD_BYTES || !axp_wire_valid_line((const uint8_t *)text, len))
    return AXP_UI_BAD_ARGUMENT;
  if (!a->adapter.is_ui_thread(a->adapter.ctx)) return AXP_UI_WRONG_THREAD;
  if (a->closed) return AXP_UI_CLOSED_SCENE;
  if (a->quarantined) return AXP_UI_QUARANTINED;
  event_input in = {.kind = EVENT_EDIT, .revision = revision, .len = (uint32_t)len};
  if (len) memcpy(in.text, text, len);

  axp_mutex_lock(&a->queue_mu);
  const uint32_t id = find_press_token(a, from_ui(token));
  in.field = a->retained[id].field_action;
  const field_text *f = find_field(a->fields, in.field);
  axp_ui_result result = AXP_UI_QUEUED;
  if (id == 0) {
    result = AXP_UI_STALE;
  } else if (!f) {
    result = AXP_UI_BAD_ARGUMENT; /* not a field */
  } else if (f->revision != revision) {
    result = AXP_UI_STALE; /* the guest has replaced this text */
  } else {
    event_input *typed = newest_edit(a, in.field, revision);
    const uint8_t *now = typed ? typed->text : f->text;
    if ((typed ? typed->len : f->len) == in.len && memcmp(now, in.text, in.len) == 0) {
      result = AXP_UI_OK;
    } else if (typed && typed == &a->queue_inputs[(a->queue_head + a->queue_count - 1) %
                                                  QUEUE_CAPACITY]) {
      /* Nothing was queued after that edit, so fast typing shares its slot and
       * its scheduled drain. */
      typed->len = in.len;
      memcpy(typed->text, in.text, in.len);
      axp_mutex_unlock(&a->queue_mu);
      return AXP_UI_QUEUED;
    }
  }
  axp_mutex_unlock(&a->queue_mu);
  if (result != AXP_UI_QUEUED) return result;
  in.number = ++a->edit_count;
  return app_press(a, token, &in);
}

/* Tells the owner of a screen at once. That only sends a message to another process, so
 * unlike a guest's update it can't change a widget that is still handling the event, and
 * no later view can change what the user pressed. */
static axp_ui_result send_screen_event(axp_app *a, axp_ui_handle_v1 token, const event_input *in) {
  if (!a->adapter.is_ui_thread(a->adapter.ctx)) return AXP_UI_WRONG_THREAD;
  if (a->closed) return AXP_UI_CLOSED_SCENE;
  if (a->quarantined) return AXP_UI_QUARANTINED;
  axp_mutex_lock(&a->queue_mu);
  const axp_ui_result admitted = admit_press(a, from_ui(token), in);
  const uint32_t id = find_press_token(a, from_ui(token));
  axp_mutex_unlock(&a->queue_mu);
  if (admitted != AXP_UI_QUEUED) return admitted;
  const axp_screen_event event = {
      .kind = in->kind == EVENT_EDIT ? AXP_SCREEN_TYPED
              : in->kind == EVENT_PICK ? AXP_SCREEN_PICKED : AXP_SCREEN_PRESSED,
      .action = a->retained[id].action,
      .value = in->value,
      .text = in->text,
      .text_len = in->len,
  };
  const axp_ui_result sent = a->screen.event(a->screen.ctx, &event);
  field_text *f = in->kind == EVENT_EDIT ? find_field(a->fields, event.action) : NULL;
  if (sent == AXP_UI_QUEUED && f) {
    f->len = in->len;
    memcpy(f->text, in->text, in->len);
  }
  return sent;
}

static axp_ui_result app_press(axp_app *a, axp_ui_handle_v1 token, const event_input *in) {
  if (a && a->screen.event) return send_screen_event(a, token, in);
  if (a && a->post_drain_value) return app_press_value(a, token, in);
  if (!a) return AXP_UI_BAD_ARGUMENT;
  /* v2 has one heap-owned claim per successful post. Allocate BEFORE
   * queue_mu and before publishing an event so OOM cannot leave a ghost
   * queued event without a corresponding scheduler ownership claim. */
  axp_dispatch_ticket *ticket = NULL;
  if (a->post_drain_ticket) {
    ticket = (axp_dispatch_ticket *)calloc(1, sizeof *ticket);
    if (!ticket) return AXP_UI_QUOTA;
    ticket->app = a;
  }
  axp_mutex_lock(&a->queue_mu);
  axp_ui_result result = AXP_UI_QUEUED;
  if (a->closed || a->destroy_requested) {
    result = AXP_UI_CLOSED_SCENE;
  } else if (a->quarantined) {
    result = AXP_UI_QUARANTINED;
  } else if ((result = admit_press(a, from_ui(token), in)) != AXP_UI_QUEUED) {
    /* `result` says why */
  } else if (a->queue_count == QUEUE_CAPACITY || a->inflight_posts == SIZE_MAX ||
             (ticket && (a->dispatch_claims == MAX_DISPATCH_CLAIMS ||
                         a->next_dispatch_sequence == UINT64_MAX))) {
    result = AXP_UI_QUOTA;
  } else {
    const uint32_t slot = (a->queue_head + a->queue_count) % QUEUE_CAPACITY;
    a->queue[slot] = from_ui(token);
    if (ticket) ticket->sequence = ++a->next_dispatch_sequence;
    a->queue_dispatch_sequences[slot] = ticket ? ticket->sequence : 0;
    a->queue_inputs[slot] = *in;
    a->queue_count++;
    /* The reservation protects the app through the complete post_drain call.
     * Destruction waits for it after close revokes new admissions. */
    if (ticket) ++a->dispatch_claims;
    else ++a->inflight_posts;  }
  /* The ticket holds a strong claim before the mutex is released. A UI
   * close/destroy cannot free the app while post_drain_ticket is in flight. */
  void (*schedule)(void *, axp_dispatch_ticket *) = a->post_drain_ticket;
  void *ctx = a->adapter.ctx;
  axp_mutex_unlock(&a->queue_mu);
  if (result == AXP_UI_QUEUED) {
    if (ticket) schedule(ctx, ticket);
    else {
      a->adapter.post_drain(ctx, a); /* documented legacy v1 path */
      axp_mutex_lock(&a->queue_mu);
      if (--a->inflight_posts == 0) axp_cond_signal(&a->posts_idle);
      axp_mutex_unlock(&a->queue_mu);
    }
  } else {
    free(ticket);  }
  return result;
}

/* queue_mu required. Remove exactly one v2 event; preserve the relative
 * order of all surviving v1/v2 events even when the ring has wrapped.
 * A cancellation MUST withdraw its pending event before releasing the
 * lifetime claim, or another ticket could accidentally run that action. */
static int queue_take_dispatch(axp_app *a, uint64_t sequence,
                               axp_handle *token) {
  if (sequence == 0) return 0;
  for (uint32_t pos = 0; pos < a->queue_count; ++pos) {
    const uint32_t slot = (a->queue_head + pos) % QUEUE_CAPACITY;
    if (a->queue_dispatch_sequences[slot] != sequence) continue;
    if (token) *token = a->queue[slot];
    for (uint32_t j = pos + 1; j < a->queue_count; ++j) {
      const uint32_t from = (a->queue_head + j) % QUEUE_CAPACITY;
      const uint32_t to = (a->queue_head + j - 1) % QUEUE_CAPACITY;
      a->queue[to] = a->queue[from];
      a->queue_dispatch_sequences[to] = a->queue_dispatch_sequences[from];
      a->queue_inputs[to] = a->queue_inputs[from];
    }
    --a->queue_count;
    return 1;
  }
  return 0;
}

/* queue_mu required. The input of a queued v2/v3 event; read it before
 * queue_take_dispatch removes the event. */
static event_input queued_input(const axp_app *a, uint64_t sequence) {
  for (uint32_t pos = 0; pos < a->queue_count; ++pos) {
    const uint32_t slot = (a->queue_head + pos) % QUEUE_CAPACITY;
    if (a->queue_dispatch_sequences[slot] == sequence) return a->queue_inputs[slot];
  }
  return (event_input){.kind = EVENT_PRESS};
}

/* queue_mu required, UI thread. The node an event is for, or 0 if it is gone. */
static uint32_t find_event_node(const axp_app *a, axp_handle token, const event_input *in) {
  if (in->kind != EVENT_EDIT) return find_press_token(a, token);
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id) {
    const axp_wire_node *n = &a->tree.nodes[id];
    if (n->live && n->kind == AXP_NODE_FIELD && n->action == in->field &&
        n->field_revision == in->revision)
      return id;
  }
  return 0;
}

/* Sends the guest the whole new text, then renders once. */
static axp_ui_result run_edit(axp_app *a, const event_input *in) {
  field_text *f = find_field(a->fields, in->field);
  /* A v2 adapter may settle an older edit last; the newer text stays. */
  if (!f || in->number < f->last_edit) {
    ++a->stale_presses;
    return AXP_UI_OK;
  }
  f->last_edit = in->number;
  f->len = in->len;
  memcpy(f->text, in->text, in->len);
  a->state = a->guest.update(a->state, in->field + AXP_FIELD_START);
  for (uint32_t i = 0; i < in->len; ++i)
    a->state = a->guest.update(a->state, in->field + AXP_FIELD_BYTE + in->text[i]);
  a->state = a->guest.update(a->state, in->field + AXP_FIELD_END);
  return render(a);
}

/* Runs one admitted event on the UI thread. An earlier event may have changed a
 * slider's range since this one was queued, so check it again. */
static axp_ui_result run_event(axp_app *a, uint32_t id, const event_input *in) {
  if (in->kind == EVENT_EDIT) return run_edit(a, in);
  const axp_wire_node *n = &a->tree.nodes[id];
  int64_t action = n->action;
  if (action == 0) return AXP_UI_OK;
  if (n->kind == AXP_NODE_FIELD) action += AXP_FIELD_ENTER;
  if (n->kind == AXP_NODE_SLIDER) {
    if (in->value < n->slider.min || in->value > n->slider.max) {
      ++a->stale_presses;
      return AXP_UI_OK;
    }
    action += in->value - n->slider.min; /* cannot overflow: axp_wire_validate */
  }
  a->state = a->guest.update(a->state, action);
  return render(a);
}

/* Reclaim only after both the owner and every v2 scheduler claim relinquish
 * their references. This function is never called with queue_mu held. */
static void app_reclaim(axp_app *a) {
  axp_table_close_scene(&a->table, a->principal.app, a->principal.scene);
  const axp_h_status destroyed = axp_table_destroy(&a->table);
  if (destroyed == AXP_H_OK) {
    axp_cond_destroy(&a->posts_idle);
    axp_mutex_destroy(&a->queue_mu);
  }
  free(a);
}

/* Ticket owner must settle/cancel exactly once, after its scheduler is done
 * using it. No mutex is held while invoking native callbacks or guest code. */
static void release_app_claim(axp_app *a) {
  axp_mutex_lock(&a->queue_mu);
  --a->dispatch_claims;
  const int reclaim = a->destroy_requested && a->dispatch_claims == 0;
  axp_mutex_unlock(&a->queue_mu);
  if (reclaim) app_reclaim(a);
}
static void release_dispatch_claim(axp_dispatch_ticket *ticket) {
  axp_app *a = ticket->app;
  free(ticket);
  release_app_claim(a);
}

axp_ui_result axp_dispatch_settle(axp_dispatch_ticket *ticket) {
  if (!ticket) return AXP_UI_BAD_ARGUMENT;
  axp_app *a = ticket->app;
  if (!a->adapter.is_ui_thread(a->adapter.ctx)) return AXP_UI_WRONG_THREAD;
  /* The caller retains its ticket for a later attempt if we cannot enter
   * the UI's non-reentrant guest transaction. */
  if (a->starting || a->committing || a->draining) return AXP_UI_REENTRANT;
  a->draining = 1;
  axp_mutex_lock(&a->queue_mu);
  const int closed = a->closed || a->destroy_requested;
  const int quarantined = a->quarantined;
  axp_handle token = {0};
  const event_input in = queued_input(a, ticket->sequence);
  const int found = !closed && !quarantined &&
      queue_take_dispatch(a, ticket->sequence, &token);
  const uint32_t node_id = found ? find_event_node(a, token, &in) : 0;
  axp_mutex_unlock(&a->queue_mu);

  axp_ui_result result = AXP_UI_OK;
  if (closed) result = AXP_UI_CLOSED_SCENE;
  else if (quarantined) result = AXP_UI_QUARANTINED;
  else if (!found) result = AXP_UI_STALE;
  else if (node_id == 0) ++a->stale_presses;
  else result = run_event(a, node_id, &in);
  a->draining = 0;
  release_dispatch_claim(ticket);
  return result;
}

void axp_dispatch_cancel(axp_dispatch_ticket *ticket) {
  if (!ticket) return;
  axp_app *a = ticket->app;
  axp_mutex_lock(&a->queue_mu);
  (void)queue_take_dispatch(a, ticket->sequence, NULL);
  axp_mutex_unlock(&a->queue_mu);
  release_dispatch_claim(ticket);
}

/* A terminal operation reserves registry ownership BEFORE touching app
 * memory. A competing operation sees state=2 and gets STALE; after release,
 * any replay sees missing key or a new generation and gets STALE. */
static axp_ui_result value_claim(axp_dispatch_value_v3 token,
                                 axp_app **app, uint64_t *sequence) {
  axp_mutex_lock(&value_registry_mu);
  axp_value_entry *e = value_find(token);
  if (!e || e->state != 1) {
    axp_mutex_unlock(&value_registry_mu);
    return AXP_UI_STALE;
  }
  e->state = 2;
  *app = e->app;
  *sequence = e->sequence;
  axp_mutex_unlock(&value_registry_mu);
  return AXP_UI_OK;
}

static void value_restore(axp_dispatch_value_v3 token) {
  axp_mutex_lock(&value_registry_mu);
  axp_value_entry *e = value_find(token);
  if (e && e->state == 2) e->state = 1;
  axp_mutex_unlock(&value_registry_mu);
}
static void value_retire(axp_dispatch_value_v3 token, axp_app *a) {
  axp_mutex_lock(&value_registry_mu);
  axp_value_entry *e = value_find(token);
  /* Only the winner of value_claim is allowed to retire this entry. */
  if (e && e->state == 2 && e->app == a) {
    e->state = 0;
    e->app = NULL;
    e->sequence = 0;
  }
  axp_mutex_unlock(&value_registry_mu);
  release_app_claim(a); /* keep app alive through final user callback */
}

axp_ui_result axp_dispatch_value_cancel(axp_dispatch_value_v3 token) {
  axp_app *a = NULL; uint64_t sequence = 0;
  axp_ui_result admitted = value_claim(token, &a, &sequence);
  if (admitted != AXP_UI_OK) return admitted;
  axp_mutex_lock(&a->queue_mu);
  (void)queue_take_dispatch(a, sequence, NULL);
  axp_mutex_unlock(&a->queue_mu);
  value_retire(token, a);
  return AXP_UI_OK;
}

axp_ui_result axp_dispatch_value_settle(axp_dispatch_value_v3 token) {
  axp_app *a = NULL; uint64_t sequence = 0;
  axp_ui_result admitted = value_claim(token, &a, &sequence);
  if (admitted != AXP_UI_OK) return admitted;
  /* A UI scheduler may deliver a value after the owner has destroyed the
   * scene and retired its platform adapter context. Detect terminal state
   * from native-owned memory BEFORE calling is_ui_thread(ctx); no guest or
   * adapter callback is needed to retire a closed/quarantined value. */
  axp_mutex_lock(&a->queue_mu);
  const int already_closed = a->closed || a->destroy_requested;
  const int already_quarantined = a->quarantined;
  axp_mutex_unlock(&a->queue_mu);
  if (already_closed || already_quarantined) {
    value_retire(token, a);
    return already_closed ? AXP_UI_CLOSED_SCENE : AXP_UI_QUARANTINED;
  }
  if (!a->adapter.is_ui_thread(a->adapter.ctx)) {
    value_restore(token);
    return AXP_UI_WRONG_THREAD;
  }
  if (a->starting || a->committing || a->draining) {
    value_restore(token);
    return AXP_UI_REENTRANT;
  }
  a->draining = 1;
  axp_mutex_lock(&a->queue_mu);
  const int closed = a->closed || a->destroy_requested;
  const int quarantined = a->quarantined;
  /* V3 effect order follows press admission, NOT delivery order of native
   * scheduler callbacks. A later value cannot consume an earlier event.
   * QUEUED is nonterminal here: adapter must retry it asynchronously after
   * preceding values settle/cancel. Do not block a UI thread or hold locks
   * waiting for an earlier callback. V1/V2 semantics remain unchanged. */
  const int fifo_deferred = !closed && !quarantined &&
      a->queue_count != 0 &&
      a->queue_dispatch_sequences[a->queue_head] != sequence;
  if (fifo_deferred) {
    axp_mutex_unlock(&a->queue_mu);
    a->draining = 0;
    value_restore(token); /* claim stays live: no event/pin consumed */
    return AXP_UI_QUEUED;
  }
  axp_handle pressed = {0};
  const event_input in = queued_input(a, sequence);
  const int found = !closed && !quarantined &&
      queue_take_dispatch(a, sequence, &pressed);
  const uint32_t id = found ? find_event_node(a, pressed, &in) : 0;
  axp_mutex_unlock(&a->queue_mu);
  axp_ui_result result = AXP_UI_OK;
  if (closed) result = AXP_UI_CLOSED_SCENE;
  else if (quarantined) result = AXP_UI_QUARANTINED;
  else if (!found) result = AXP_UI_STALE;
  else if (id == 0) ++a->stale_presses;
  else result = run_event(a, id, &in);
  a->draining = 0;
  value_retire(token, a);
  return result;
}

uint32_t axp_app_pending_dispatches(axp_app *a) {
  if (!a) return 0;
  axp_mutex_lock(&a->queue_mu);
  const uint32_t count = a->dispatch_claims;
  axp_mutex_unlock(&a->queue_mu);
  return count;
}

axp_ui_result axp_app_drain(axp_app *a) {
  if (!a) return AXP_UI_BAD_ARGUMENT;
  if (!a->adapter.is_ui_thread(a->adapter.ctx)) return AXP_UI_WRONG_THREAD;
  /* v2 settlement is per-ticket; a bulk drain could execute events whose
   * owners later cancel, violating cancellation semantics. */
  if (a->post_drain_ticket || a->post_drain_value) return AXP_UI_UNSUPPORTED;
  if (a->starting || a->committing || a->draining) return AXP_UI_REENTRANT;
  a->draining = 1;
  axp_ui_result result = AXP_UI_OK;
  for (;;) {
    axp_mutex_lock(&a->queue_mu);
    if (a->queue_count == 0 || a->closed || a->quarantined) {
      axp_mutex_unlock(&a->queue_mu);
      break;
    }
    const axp_handle token = a->queue[a->queue_head];
    const event_input in = a->queue_inputs[a->queue_head];
    a->queue_head = (a->queue_head + 1) % QUEUE_CAPACITY;
    a->queue_count--;
    /* The earlier event in this drain may have removed this button. */
    const uint32_t id = find_event_node(a, token, &in);
    axp_mutex_unlock(&a->queue_mu);

    if (id == 0) {
      a->stale_presses++;
      continue;
    }
    result = run_event(a, id, &in);
    if (result != AXP_UI_OK) break;
  }
  a->draining = 0;
  return result;
}

axp_ui_result axp_app_close(axp_app *a) {
  if (!a) return AXP_UI_BAD_ARGUMENT;
  if (!a->adapter.is_ui_thread(a->adapter.ctx)) return AXP_UI_WRONG_THREAD;
  /* A guest reducer, initializer, or adapter callback must not close its
   * own scene mid-transaction and then resume mutating the retired view. */
  if (a->committing || a->starting || a->draining) return AXP_UI_REENTRANT;
  if (a->closed) return AXP_UI_CLOSED_SCENE;
  axp_mutex_lock(&a->queue_mu);
  a->closed = 1;
  a->queue_count = 0;
  memset(a->press_tokens, 0, sizeof a->press_tokens);
  axp_mutex_unlock(&a->queue_mu);
  /* Already revoked if quarantined; AXP_H_CLOSED is then expected. */
  axp_table_close_scene(&a->table, a->principal.app, a->principal.scene);
  return AXP_UI_OK;
}

void axp_app_destroy(axp_app *a) {
  if (!a) return;
  /* Destruction is terminal even when the caller forgot an explicit close.
   * Revoke queued work and close the scene before tearing down the table;
   * otherwise a live handle would make table destruction fail busy while
   * its mutex is still discarded with the enclosing allocation. Legacy
   * post_drain callbacks hold an in-flight reservation through the call,
   * so wait for those to drain before freeing the app. v2 dispatch tickets
   * instead defer reclamation to the final ticket settlement. */
  axp_mutex_lock(&a->queue_mu);
  a->destroy_requested = 1;
  if (!a->closed) {
    a->closed = 1;
    a->queue_head = 0;
    a->queue_count = 0;
    memset(a->press_tokens, 0, sizeof a->press_tokens);
  }
  while (a->inflight_posts != 0) axp_cond_wait(&a->posts_idle, &a->queue_mu);
  const int reclaim = a->dispatch_claims == 0;
  axp_mutex_unlock(&a->queue_mu);
  if (reclaim) app_reclaim(a);
}

int axp_app_field_text(const axp_app *a, int64_t field, int64_t *revision, const uint8_t **text,
                       size_t *len) {
  if (!a || field < 1) return 0;
  for (uint32_t i = 0; i < AXP_UI_MAX_FIELDS; ++i) {
    const field_text *f = &a->fields[i];
    if (f->action != field) continue;
    *revision = f->revision;
    *text = f->text;
    *len = f->len;
    return 1;
  }
  return 0;
}

uint64_t axp_app_revision(const axp_app *a) { return a->revision; }
int64_t axp_app_state(const axp_app *a) { return a->state; }
uint64_t axp_app_trace(const axp_app *a) { return a->trace; }
int axp_app_quarantined(const axp_app *a) { return a->quarantined; }
axp_ui_result axp_app_failure(const axp_app *a) { return a->failure; }
uint32_t axp_app_stale_presses(const axp_app *a) { return a->stale_presses; }
uint32_t axp_app_pending_events(axp_app *a) {
  axp_mutex_lock(&a->queue_mu);
  const uint32_t count = a->queue_count;
  axp_mutex_unlock(&a->queue_mu);
  return count;
}
axp_ui_handle_v1 axp_app_scene(const axp_app *a) { return to_ui(a->scene); }
