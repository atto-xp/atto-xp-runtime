#include "../include/attoxp_wire_v1.h"
#include <string.h>

static uint32_t read_u32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}
static int64_t read_i64(const uint8_t *p) {
  uint64_t v = 0;
  for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
  return (int64_t)v;
}
static void put_bytes(axp_wire_writer *w, const void *src, size_t n) {
  if (!w) return;
  /* Refuse corrupted size/capacity and invalid backing storage *before*
   * subtracting sizes or writing. A failed writer stays poisoned. */
  if (w->overflowed || w->size > w->capacity ||
      (n && (!src || !w->data)) || n > w->capacity - w->size) {
    w->overflowed = 1;
    return;
  }
  if (n) memcpy(w->data + w->size, src, n);
  w->size += n;
}
static void put_u8(axp_wire_writer *w, uint8_t v) { put_bytes(w, &v, 1); }
static void put_u32(axp_wire_writer *w, uint32_t v) {
  const uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16),
                        (uint8_t)(v >> 24)};
  put_bytes(w, b, 4);
}
static void put_i64(axp_wire_writer *w, int64_t value) {
  uint64_t v = (uint64_t)value;
  uint8_t b[8];
  for (int i = 0; i < 8; ++i) b[i] = (uint8_t)(v >> (8 * i));
  put_bytes(w, b, 8);
}

void axp_wire_tree_init(axp_wire_tree *tree) {
  if (!tree) return;
  memset(tree, 0, sizeof(*tree));
}

int axp_wire_valid_text(const uint8_t *s, size_t len) {
  /* Public entrypoint: invalid text pointers must not be dereferenced. */
  if (!s && len != 0) return 0;
  size_t i = 0;
  while (i < len) {
    const uint8_t c = s[i];
    if (c == 0) return 0;
    if (c < 0x80) {
      i += 1;
      continue;
    }
    size_t need;
    uint32_t cp, min;
    if (c >= 0xC2 && c <= 0xDF) {
      need = 1; cp = c & 0x1Fu; min = 0x80;
    } else if (c >= 0xE0 && c <= 0xEF) {
      need = 2; cp = c & 0x0Fu; min = 0x800;
    } else if (c >= 0xF0 && c <= 0xF4) {
      need = 3; cp = c & 0x07u; min = 0x10000;
    } else {
      return 0;
    }
    if (need > len - i - 1) return 0;
    for (size_t k = 1; k <= need; ++k) {
      if ((s[i + k] & 0xC0u) != 0x80u) return 0;
      cp = (cp << 6) | (s[i + k] & 0x3Fu);
    }
    if (cp < min || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) return 0;
    i += need + 1;
  }
  return 1;
}

int axp_wire_valid_line(const uint8_t *s, size_t len) {
  if (!axp_wire_valid_text(s, len)) return 0;
  for (size_t i = 0; i < len; ++i) {
    if (s[i] < 0x20 || s[i] == 0x7F) return 0;
    /* C1 controls are C2 80..C2 9F. C2 is always a lead byte in valid UTF-8. */
    if (s[i] == 0xC2 && s[i + 1] < 0xA0) return 0;
    /* U+2028 and U+2029 are E2 80 A8 and E2 80 A9. */
    if (s[i] == 0xE2 && s[i + 1] == 0x80 && (s[i + 2] == 0xA8 || s[i + 2] == 0xA9))
      return 0;
  }
  return 1;
}

/* Canonical only: no plus sign, leading zeros or "-0", so equal values always
 * have equal bytes. */
static int parse_i64(const uint8_t *s, size_t len, size_t *at, int64_t *out) {
  size_t i = *at;
  const int negative = i < len && s[i] == '-';
  if (negative) i++;
  const size_t first = i;
  const uint64_t limit = (uint64_t)INT64_MAX + (negative ? 1u : 0u);
  uint64_t magnitude = 0;
  while (i < len && s[i] >= '0' && s[i] <= '9') {
    const uint64_t digit = (uint64_t)(s[i] - '0');
    if (magnitude > (limit - digit) / 10u) return 0;
    magnitude = magnitude * 10u + digit;
    i++;
  }
  if (i == first || (s[first] == '0' && (i - first > 1 || negative))) return 0;
  if (!negative) *out = (int64_t)magnitude;
  else *out = magnitude > (uint64_t)INT64_MAX ? INT64_MIN : -(int64_t)magnitude;
  *at = i;
  return 1;
}

int axp_wire_parse_slider(const uint8_t *text, size_t len, axp_wire_slider *slider) {
  if (!text || !slider) return 0;
  axp_wire_slider s;
  size_t at = 0;
  if (!parse_i64(text, len, &at, &s.value) || at >= len || text[at++] != ' ' ||
      !parse_i64(text, len, &at, &s.min) || at >= len || text[at++] != ' ' ||
      !parse_i64(text, len, &at, &s.max) || at != len)
    return 0;
  if (s.min >= s.max || s.value < s.min || s.value > s.max ||
      (uint64_t)s.max - (uint64_t)s.min > AXP_UI_MAX_SLIDER_STEPS)
    return 0;
  *slider = s;
  return 1;
}

int axp_wire_parse_field(const uint8_t *text, size_t len, axp_wire_field *field) {
  if (!text || !field) return 0;
  axp_wire_field f;
  size_t at = 0;
  while (at < len && text[at] != '\n') at++;
  f.label = text;
  f.label_len = at;
  if (at == 0 || at == len) return 0;
  at++;
  if (!parse_i64(text, len, &at, &f.revision) || f.revision < 0 || at >= len ||
      text[at++] != '\n')
    return 0;
  f.contents = text + at;
  f.contents_len = len - at;
  if (f.contents_len > AXP_UI_MAX_FIELD_BYTES ||
      !axp_wire_valid_line(f.label, f.label_len) ||
      !axp_wire_valid_line(f.contents, f.contents_len))
    return 0;
  *field = f;
  return 1;
}

void axp_wire_cursor_init(axp_wire_cursor *c, const uint8_t *data, size_t size) {
  if (!c) return;
  c->data = data;
  c->size = size;
  c->offset = 0;
}

int axp_wire_next(axp_wire_cursor *c, axp_wire_op *op) {
  /* Check bounds *before* subtraction or pointer arithmetic. A damaged
   * cursor is a malformed input, never clean end-of-stream. */
  if (!c || !op || c->offset > c->size || (c->size && !c->data)) return -1;
  if (c->offset == c->size) return 0;
  const size_t left = c->size - c->offset;
  const uint8_t *p = c->data + c->offset;
  if (left < 8) return -1;
  memset(op, 0, sizeof(*op));
  op->code = p[0];
  size_t used;
  switch (p[0]) {
    case AXP_WIRE_CREATE: {
      if (left < 24 || p[2] != 0 || p[3] != 0) return -1;
      op->kind = p[1];
      op->id = read_u32(p + 4);
      op->parent = read_u32(p + 8);
      op->action = read_i64(p + 12);
      op->text_len = read_u32(p + 20);
      if (op->text_len > left - 24) return -1;
      op->text = p + 24;
      used = 24u + op->text_len;
      break;
    }
    case AXP_WIRE_SET_TEXT: {
      if (left < 12 || p[1] || p[2] || p[3]) return -1;
      op->id = read_u32(p + 4);
      op->text_len = read_u32(p + 8);
      if (op->text_len > left - 12) return -1;
      op->text = p + 12;
      used = 12u + op->text_len;
      break;
    }
    case AXP_WIRE_SET_ACTION: {
      if (left < 16 || p[1] || p[2] || p[3]) return -1;
      op->id = read_u32(p + 4);
      op->action = read_i64(p + 8);
      used = 16;
      break;
    }
    case AXP_WIRE_REMOVE: {
      if (p[1] || p[2] || p[3]) return -1;
      op->id = read_u32(p + 4);
      used = 8;
      break;
    }
    default:
      return -1;
  }
  c->offset += used;
  return 1;
}

static int known_kind(uint8_t kind) {
  return kind == AXP_NODE_COLUMN || kind == AXP_NODE_ROW ||
         kind == AXP_NODE_TEXT || kind == AXP_NODE_BUTTON ||
         kind == AXP_NODE_SWITCH || kind == AXP_NODE_SLIDER ||
         kind == AXP_NODE_FIELD;
}
static int is_container(uint8_t kind) {
  return kind == AXP_NODE_COLUMN || kind == AXP_NODE_ROW;
}
/* Interactive kinds carry a nonzero action and open a press token in the
 * runtime; the guest reducer, not the host, gives the action meaning. */
static int is_interactive(uint8_t kind) {
  return kind == AXP_NODE_BUTTON || kind == AXP_NODE_SWITCH ||
         kind == AXP_NODE_SLIDER || kind == AXP_NODE_FIELD;
}
static int has_text(uint8_t kind) {
  return kind == AXP_NODE_TEXT || kind == AXP_NODE_BUTTON ||
         kind == AXP_NODE_SWITCH || kind == AXP_NODE_SLIDER ||
         kind == AXP_NODE_FIELD;
}
static int valid_id(uint32_t id) { return id >= 1 && id <= AXP_UI_MAX_NODES; }

/* Every action in a slider's block must be positive and fit in an i64. */
static int valid_slider_action(const axp_wire_node *n) {
  return n->action == 0 ||
         (n->action > 0 && n->action <= INT64_MAX - (n->slider.max - n->slider.min));
}

/* Checks the text of kinds whose text has a structure, and keeps what it says. */
static int accept_text(axp_wire_node *n, uint8_t kind, const axp_wire_op *op) {
  if (kind == AXP_NODE_SLIDER)
    return axp_wire_parse_slider(op->text, op->text_len, &n->slider);
  if (kind == AXP_NODE_FIELD) {
    axp_wire_field field;
    if (!axp_wire_parse_field(op->text, op->text_len, &field)) return 0;
    n->field_revision = field.revision;
  }
  return 1;
}

/* A field's action names the field, so blocks must be positive, fit in an i64
 * and not overlap. Other kinds may use a field's actions, for example a button
 * that does the same as Enter. */
static axp_ui_result check_fields(const axp_wire_tree *t) {
  int64_t actions[AXP_UI_MAX_FIELDS];
  uint32_t count = 0;
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id) {
    const axp_wire_node *n = &t->nodes[id];
    if (!n->live || n->kind != AXP_NODE_FIELD) continue;
    if (n->action < 1 || n->action > INT64_MAX - (AXP_FIELD_ACTIONS - 1))
      return AXP_UI_BAD_ARGUMENT;
    if (count == AXP_UI_MAX_FIELDS) return AXP_UI_QUOTA;
    for (uint32_t i = 0; i < count; ++i) {
      const int64_t gap = n->action - actions[i];
      if (gap > -AXP_FIELD_ACTIONS && gap < AXP_FIELD_ACTIONS)
        return AXP_UI_BAD_ARGUMENT;
    }
    actions[count++] = n->action;
  }
  return AXP_UI_OK;
}

/* Treat both trees and the wire byte span as disjoint address ranges.
 * Comparing only tree pointer equality misses partially overlapping buffers;
 * memcpy on them is undefined, and a wire buffer inside the output gets
 * overwritten before parsing. Subtraction avoids address-end overflow. */
static int ranges_overlap(const void *a, size_t an,
                          const void *b, size_t bn) {
  const uintptr_t ai = (uintptr_t)a, bi = (uintptr_t)b;
  if (an == 0 || bn == 0) return 0;
  return ai <= bi ? bi - ai < an : ai - bi < bn;
}

axp_ui_result axp_wire_validate(const axp_wire_tree *before, const uint8_t *data,
                                size_t size, uint32_t operation_count,
                                axp_wire_tree *t) {
  if (!before || !data || !t || size == 0 || size > ATTOXP_UI_MAX_BYTES)
    return AXP_UI_BAD_ARGUMENT;
  if (ranges_overlap(before, sizeof(*before), t, sizeof(*t)) ||
      ranges_overlap(data, size, t, sizeof(*t)))
    return AXP_UI_BAD_ARGUMENT;
  if (operation_count == 0 || operation_count > ATTOXP_UI_MAX_OPS)
    return AXP_UI_QUOTA;
  /* Validate against a private staged copy. A rejected batch leaves the
   * caller's output tree untouched instead of exposing partial mutation. */
  axp_wire_tree staged;
  memcpy(&staged, before, sizeof(staged));

  axp_wire_cursor cursor;
  axp_wire_cursor_init(&cursor, data, size);
  axp_wire_op op;
  uint32_t seen = 0;
  for (;;) {
    const int more = axp_wire_next(&cursor, &op);
    if (more < 0) return AXP_UI_BAD_ARGUMENT;
    if (more == 0) break;
    if (++seen > operation_count) return AXP_UI_BAD_ARGUMENT;
    if (!valid_id(op.id)) return AXP_UI_BAD_ARGUMENT;
    axp_wire_node *n = &staged.nodes[op.id];
    switch (op.code) {
      case AXP_WIRE_CREATE: {
        if (n->live || !known_kind(op.kind)) return AXP_UI_BAD_ARGUMENT;
        if (op.parent == 0) {
          if (op.id != 1) return AXP_UI_BAD_ARGUMENT;
        } else {
          if (!valid_id(op.parent) || !staged.nodes[op.parent].live ||
              !is_container(staged.nodes[op.parent].kind))
            return AXP_UI_BAD_ARGUMENT;
        }
        if (op.id == 1 && op.parent != 0) return AXP_UI_BAD_ARGUMENT;
        if (op.action != 0 && !is_interactive(op.kind)) return AXP_UI_BAD_ARGUMENT;
        if (op.text_len > AXP_UI_MAX_TEXT_BYTES) return AXP_UI_QUOTA;
        if (op.text_len != 0 && !has_text(op.kind)) return AXP_UI_BAD_ARGUMENT;
        if (!axp_wire_valid_text(op.text, op.text_len)) return AXP_UI_BAD_ARGUMENT;
        if (!accept_text(n, op.kind, &op)) return AXP_UI_BAD_ARGUMENT;
        n->live = 1;
        n->kind = op.kind;
        n->parent = op.parent;
        n->children = 0;
        n->action = op.action;
        staged.live_count++;
        if (op.parent) staged.nodes[op.parent].children++;
        break;
      }
      case AXP_WIRE_SET_TEXT:
        if (!n->live || !has_text(n->kind)) return AXP_UI_BAD_ARGUMENT;
        if (op.text_len > AXP_UI_MAX_TEXT_BYTES) return AXP_UI_QUOTA;
        if (!axp_wire_valid_text(op.text, op.text_len)) return AXP_UI_BAD_ARGUMENT;
        if (!accept_text(n, n->kind, &op)) return AXP_UI_BAD_ARGUMENT;
        break;
      case AXP_WIRE_SET_ACTION:
        /* Another action would be another field: it must be a new node. */
        if (!n->live || !is_interactive(n->kind) || n->kind == AXP_NODE_FIELD)
          return AXP_UI_BAD_ARGUMENT;
        n->action = op.action;
        break;
      case AXP_WIRE_REMOVE:
        /* Leaves first, so a native toolkit never sees a live orphan. */
        if (!n->live || n->children != 0) return AXP_UI_BAD_ARGUMENT;
        if (n->parent) staged.nodes[n->parent].children--;
        memset(n, 0, sizeof(*n));
        staged.live_count--;
        break;
      default:
        return AXP_UI_BAD_ARGUMENT;
    }
  }
  if (seen != operation_count) return AXP_UI_BAD_ARGUMENT;
  /* A committed scene always has a root. */
  if (staged.live_count == 0 || !staged.nodes[1].live) return AXP_UI_BAD_ARGUMENT;
  /* Checked on the finished tree: one batch may change a range and its action. */
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id) {
    const axp_wire_node *n = &staged.nodes[id];
    if (n->live && n->kind == AXP_NODE_SLIDER && !valid_slider_action(n))
      return AXP_UI_BAD_ARGUMENT;
  }
  const axp_ui_result fields = check_fields(&staged);
  if (fields != AXP_UI_OK) return fields;
  memcpy(t, &staged, sizeof(*t));
  return AXP_UI_OK;
}

void axp_wire_writer_init(axp_wire_writer *w, uint8_t *data, size_t capacity) {
  if (!w) return;
  w->data = data;
  w->capacity = capacity;
  w->size = 0;
  w->op_count = 0;
  w->overflowed = 0;
}
static void finish_op(axp_wire_writer *w) {
  if (w && !w->overflowed) w->op_count++;
}
void axp_wire_write_create(axp_wire_writer *w, uint8_t kind, uint32_t id,
                           uint32_t parent, int64_t action, const uint8_t *text,
                           uint32_t text_len) {
  if (!w) return;
  put_u8(w, AXP_WIRE_CREATE);
  put_u8(w, kind);
  put_u8(w, 0);
  put_u8(w, 0);
  put_u32(w, id);
  put_u32(w, parent);
  put_i64(w, action);
  put_u32(w, text_len);
  put_bytes(w, text, text_len);
  finish_op(w);
}
static void put_op_header(axp_wire_writer *w, uint8_t code, uint32_t id) {
  put_u8(w, code);
  put_u8(w, 0);
  put_u8(w, 0);
  put_u8(w, 0);
  put_u32(w, id);
}
void axp_wire_write_set_text(axp_wire_writer *w, uint32_t id, const uint8_t *text,
                             uint32_t text_len) {
  if (!w) return;
  put_op_header(w, AXP_WIRE_SET_TEXT, id);
  put_u32(w, text_len);
  put_bytes(w, text, text_len);
  finish_op(w);
}
void axp_wire_write_set_action(axp_wire_writer *w, uint32_t id, int64_t action) {
  if (!w) return;
  put_op_header(w, AXP_WIRE_SET_ACTION, id);
  put_i64(w, action);
  finish_op(w);
}
void axp_wire_write_remove(axp_wire_writer *w, uint32_t id) {
  if (!w) return;
  put_op_header(w, AXP_WIRE_REMOVE, id);
  finish_op(w);
}
