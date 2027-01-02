#include "../include/attoxp_process.h"
#include "attoxp_wire_v1.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Every interactive node gets a block that is big enough for the longest slider. Numbers
 * are never used twice, and a screen would need centuries to run out. */
#define ACTION_BLOCK ((int64_t)AXP_UI_MAX_SLIDER_STEPS + 1)
#define PREFIX "axp1\t"

/* A piece of a line, or a name or text in a screen's memory. */
typedef struct piece {
  const char *at;
  size_t len;
} piece;

typedef struct control {
  uint32_t kind;
  piece name;
  int64_t row;
  int64_t action;
} control;

/* The controls of one view. Their names are in `text`. */
typedef struct view {
  char *text;
  uint32_t count;
  control controls[AXP_UI_MAX_NODES];
} view;

typedef struct screen {
  axp_process *process;
  char name[AXP_PROCESS_MAX_NAME_BYTES + 1u];
  void *host;
  axp_app *app;
  uint64_t first;    /* the number of its `opened` event */
  uint64_t answered; /* the newest event that a show has answered, or 0 */
  int64_t next_action;
  view now;
  /* The newest `typed` event of each field, by action. 0 marks a free slot. */
  struct { int64_t action; uint64_t number; } typed[AXP_UI_MAX_FIELDS];
} screen;

typedef struct bytes {
  char *at;
  size_t len, room;
} bytes;

struct axp_process {
  axp_process_host_v1 host;
  screen *screens[AXP_PROCESS_MAX_SCREENS];
  bytes line;    /* the start of a line that hasn't ended */
  int skip_line; /* the line is too long: drop the rest of it */
  bytes out;     /* events; the first out_taken bytes are written */
  size_t out_taken;
  /* The last event in `out` if it is a `typed` one, so that fast typing takes one line. */
  const screen *last_screen;
  int64_t last_action;
  size_t last_start;
  uint64_t number;
  uint32_t late;
  int busy, ended;
};

static int reserve(bytes *b, size_t more) {
  if (b->room - b->len >= more) return 1;
  size_t room = b->room ? b->room : 256;
  while (room - b->len < more) room *= 2;
  char *at = (char *)realloc(b->at, room);
  if (!at) return 0;
  b->at = at;
  b->room = room;
  return 1;
}
static int append(bytes *b, const char *text, size_t len) {
  if (!reserve(b, len)) return 0;
  if (len) memcpy(b->at + b->len, text, len);
  b->len += len;
  return 1;
}
static int append_escaped(bytes *b, const char *text, size_t len) {
  for (size_t i = 0; i < len; ++i) {
    const char *escaped = text[i] == '%'    ? "%25"
                          : text[i] == '\t' ? "%09"
                          : text[i] == '\n' ? "%0A"
                          : text[i] == '\r' ? "%0D" : NULL;
    if (!append(b, escaped ? escaped : &text[i], escaped ? 3 : 1)) return 0;
  }
  return 1;
}

static void log_line(axp_process *p, const char *line, size_t len) {
  if (p->host.log) p->host.log(p->host.ctx, line, len);
}
static void complain(axp_process *p, const char *format, ...) {
  char line[256];
  va_list args;
  va_start(args, format);
  const int len = vsnprintf(line, sizeof line, format, args);
  va_end(args);
  if (len > 0) log_line(p, line, (size_t)len < sizeof line ? (size_t)len : sizeof line - 1);
}

/* ---- events to the app ---- */

static int same(piece a, piece b) { return a.len == b.len && (a.len == 0 || memcmp(a.at, b.at, a.len) == 0); }

static size_t waiting(const axp_process *p) { return p->out.len - p->out_taken; }

/* Adds an event, all of it or nothing. With `replace` it takes the place of the last one.
 * `opened` and `closed` have no control and always go in, because the app can't do without
 * them; axp_process_output ends an app that makes too many of them. */
static axp_ui_result send(axp_process *p, const screen *s, const char *what, const control *c,
                          const char *rest, size_t rest_len, int replace) {
  if (c && !replace && waiting(p) > AXP_PROCESS_MAX_WAITING_BYTES) return AXP_UI_QUOTA;
  const size_t name_len = strlen(s->name);
  /* Make room first, so that nothing below can fail. Escaping triples a byte at most. */
  if (!reserve(&p->out, 96 + 3 * (name_len + (c ? c->name.len : 0) + rest_len))) return AXP_UI_QUOTA;
  if (replace) p->out.len = p->last_start;
  p->last_start = p->out.len;
  p->last_screen = NULL;
  char number[48];
  int len = snprintf(number, sizeof number, PREFIX "%" PRIu64 "\t", ++p->number);
  append(&p->out, number, (size_t)len);
  append_escaped(&p->out, s->name, name_len);
  append(&p->out, "\t", 1);
  append(&p->out, what, strlen(what));
  if (c) {
    append(&p->out, "\t", 1);
    append_escaped(&p->out, c->name.at, c->name.len);
    len = snprintf(number, sizeof number, "\t%" PRId64, c->row);
    append(&p->out, number, (size_t)len);
    if (rest) {
      append(&p->out, "\t", 1);
      append_escaped(&p->out, rest, rest_len);
    }
  }
  append(&p->out, "\n", 1);
  return AXP_UI_QUEUED;
}

/* After the event is complete in every way, because the host may write it out at once. */
static void announce(axp_process *p) {
  if (p->host.events_waiting && !p->ended && waiting(p)) p->host.events_waiting(p->host.ctx, p);
}

static axp_ui_result queue_event(screen *s, const axp_screen_event *event) {
  axp_process *p = s->process;
  const control *c = NULL;
  for (uint32_t i = 0; i < s->now.count && !c; ++i)
    if (s->now.controls[i].action == event->action) c = &s->now.controls[i];
  if (!c) return AXP_UI_STALE;
  char value[32];
  int len;
  switch (event->kind) {
    case AXP_SCREEN_PRESSED:
      return send(p, s, c->kind == AXP_NODE_FIELD ? "entered" : "pressed", c, NULL, 0, 0);
    case AXP_SCREEN_PICKED:
      len = snprintf(value, sizeof value, "%" PRId64, event->value);
      return send(p, s, "picked", c, value, (size_t)len, 0);
    case AXP_SCREEN_TYPED: break;
    default: return AXP_UI_BAD_ARGUMENT;
  }
  /* An app that reads more slowly than the user types gets only the newest text. */
  const int replace = p->last_screen == s && p->last_action == c->action && p->last_start >= p->out_taken;
  const axp_ui_result sent = send(p, s, "typed", c, (const char *)event->text, event->text_len, replace);
  if (sent != AXP_UI_QUEUED) return sent;
  p->last_screen = s;
  p->last_action = c->action;
  uint32_t slot = 0; /* there are as many slots as fields, and show_line frees old ones */
  for (uint32_t i = AXP_UI_MAX_FIELDS; i-- > 0;)
    if (s->typed[i].action == 0) slot = i;
  for (uint32_t i = 0; i < AXP_UI_MAX_FIELDS; ++i)
    if (s->typed[i].action == c->action) slot = i;
  s->typed[slot].action = c->action;
  s->typed[slot].number = p->number;
  return sent;
}

static axp_ui_result on_event(void *ctx, const axp_screen_event *event) {
  screen *s = (screen *)ctx;
  const axp_ui_result sent = queue_event(s, event);
  if (sent == AXP_UI_QUEUED) announce(s->process);
  return sent;
}

/* ---- lines from the app ---- */

/* The parts of a line between tabs. `next` is NULL after the last one. */
typedef struct parts {
  const char *next, *end;
} parts;

static int next_part(parts *from, piece *out) {
  if (!from->next) return 0;
  const char *tab = (const char *)memchr(from->next, '\t', (size_t)(from->end - from->next));
  out->at = from->next;
  out->len = (size_t)((tab ? tab : from->end) - from->next);
  from->next = tab ? tab + 1 : NULL;
  return 1;
}
static int is(piece p, const char *word) { return p.len == strlen(word) && memcmp(p.at, word, p.len) == 0; }

/* Undoes append_escaped into `out`, which has room for in.len bytes. */
static int unescape(piece in, char *out, size_t *len) {
  size_t n = 0;
  for (size_t i = 0; i < in.len; ++i) {
    char c = in.at[i];
    if (c == '%') {
      if (in.len - i < 3) return 0;
      const char *code = in.at + i + 1;
      if (memcmp(code, "25", 2) == 0) c = '%';
      else if (memcmp(code, "09", 2) == 0) c = '\t';
      else if (memcmp(code, "0A", 2) == 0) c = '\n';
      else if (memcmp(code, "0D", 2) == 0) c = '\r';
      else return 0;
      i += 2;
    }
    out[n++] = c;
  }
  *len = n;
  return 1;
}

/* A whole number the way Atto prints it: no plus sign, no leading zeros. */
static int parse_int(piece in, int64_t *out) {
  const int negative = in.len > 0 && in.at[0] == '-';
  size_t i = negative ? 1 : 0;
  if (i == in.len || (in.at[i] == '0' && in.len > 1)) return 0;
  int64_t value = 0;
  for (; i < in.len; ++i) {
    const int digit = in.at[i] - '0';
    if (digit < 0 || digit > 9) return 0;
    /* Count down, because INT64_MIN has no positive twin. */
    if (value < (INT64_MIN + digit) / 10) return 0;
    value = value * 10 - digit;
  }
  if (!negative && value == INT64_MIN) return 0;
  *out = negative ? value : -value;
  return 1;
}

static int valid_line(piece p) { return axp_wire_valid_line((const uint8_t *)p.at, p.len); }

/* What is wrong with a show, for the log. */
typedef struct problem {
  axp_ui_result why;
  const char *what;
} problem;
static int fail(problem *out, axp_ui_result why, const char *what) {
  out->why = why;
  out->what = what;
  return 0;
}

/* Everything one show needs. Texts go to `text`, which is as long as the line and has room
 * for the numbers that are added to each slider and field. */
typedef struct draft {
  screen *s;
  parts from;
  char *text;
  size_t used;
  view next;
  axp_screen_node nodes[AXP_UI_MAX_NODES];
  uint32_t count;
  problem bad;
} draft;

static int take_text(draft *d, piece *out) {
  piece raw;
  if (!next_part(&d->from, &raw)) return fail(&d->bad, AXP_UI_BAD_ARGUMENT, "the line ends too early");
  out->at = d->text + d->used;
  if (!unescape(raw, d->text + d->used, &out->len)) return fail(&d->bad, AXP_UI_BAD_ARGUMENT, "a wrong % code");
  d->used += out->len;
  return 1;
}
static int take_int(draft *d, int64_t *out) {
  piece raw;
  if (!next_part(&d->from, &raw)) return fail(&d->bad, AXP_UI_BAD_ARGUMENT, "the line ends too early");
  return parse_int(raw, out) || fail(&d->bad, AXP_UI_BAD_ARGUMENT, "a wrong whole number");
}

/* Reads the name and row of a control and finds out if it was in the view before. */
static int take_control(draft *d, uint32_t kind, control **out) {
  control *c = &d->next.controls[d->next.count];
  c->kind = kind;
  if (!take_text(d, &c->name) || !take_int(d, &c->row)) return 0;
  if (c->name.len == 0 || !valid_line(c->name)) return fail(&d->bad, AXP_UI_BAD_ARGUMENT, "a wrong control name");
  for (uint32_t i = 0; i < d->next.count; ++i)
    if (d->next.controls[i].row == c->row && same(d->next.controls[i].name, c->name))
      return fail(&d->bad, AXP_UI_BAD_ARGUMENT, "two controls with the same name and row");
  c->action = 0;
  for (uint32_t i = 0; i < d->s->now.count && !c->action; ++i) {
    const control *old = &d->s->now.controls[i];
    if (old->kind == kind && old->row == c->row && same(old->name, c->name)) c->action = old->action;
  }
  if (!c->action) {
    c->action = d->s->next_action;
    d->s->next_action += ACTION_BLOCK;
  }
  ++d->next.count;
  *out = c;
  return 1;
}

static uint64_t last_typed(const screen *s, int64_t action) {
  for (uint32_t i = 0; i < AXP_UI_MAX_FIELDS; ++i)
    if (s->typed[i].action == action) return s->typed[i].number;
  return 0;
}

/* "label\nrevision\ncontents". The app's text counts only if the app had all of the user's
 * typing when it made this view. Otherwise it is an answer to older text, and what the user
 * sees stays. The same text again changes nothing either, so an app can repeat what it was
 * told while an input method is still working on a word. */
static int take_field(draft *d, const control *c, uint64_t answers, axp_screen_node *n) {
  piece label, contents;
  if (!take_text(d, &label) || !take_text(d, &contents)) return 0;
  if (label.len == 0 || !valid_line(label)) return fail(&d->bad, AXP_UI_BAD_ARGUMENT, "a wrong field label");
  if (label.len > AXP_PROCESS_MAX_LABEL_BYTES) return fail(&d->bad, AXP_UI_QUOTA, "a field's label is too long");
  if (contents.len > AXP_UI_MAX_FIELD_BYTES) return fail(&d->bad, AXP_UI_QUOTA, "a field's text is too long");
  if (!valid_line(contents)) return fail(&d->bad, AXP_UI_BAD_ARGUMENT, "a field's text is not one line");
  int64_t revision = 0;
  const uint8_t *shown;
  size_t shown_len;
  if (axp_app_field_text(d->s->app, c->action, &revision, &shown, &shown_len)) {
    const piece now = {(const char *)shown, shown_len};
    if (last_typed(d->s, c->action) > answers) contents = now;
    else if (!same(now, contents)) ++revision;
  }
  char *at = d->text + d->used;
  memcpy(at, label.at, label.len);
  size_t len = label.len;
  len += (size_t)snprintf(at + len, 32, "\n%" PRId64 "\n", revision);
  if (contents.len) memcpy(at + len, contents.at, contents.len);
  len += contents.len;
  d->used += len;
  n->text = (const uint8_t *)at;
  n->text_len = (uint32_t)len;
  return 1;
}

static int take_slider(draft *d, axp_screen_node *n) {
  int64_t value, min, max;
  if (!take_int(d, &value) || !take_int(d, &min) || !take_int(d, &max)) return 0;
  char *at = d->text + d->used;
  n->text = (const uint8_t *)at;
  n->text_len = (uint32_t)snprintf(at, 80, "%" PRId64 " %" PRId64 " %" PRId64, value, min, max);
  d->used += n->text_len;
  axp_wire_slider checked;
  return axp_wire_parse_slider(n->text, n->text_len, &checked) ||
         fail(&d->bad, AXP_UI_BAD_ARGUMENT, "a slider's value or range is wrong");
}

/* Reads all nodes. Rows and columns hold the nodes that follow them. */
static int take_nodes(draft *d, uint64_t answers) {
  int64_t left[AXP_UI_MAX_NODES]; /* how many children a row or column still needs */
  d->nodes[0] = (axp_screen_node){.kind = AXP_NODE_COLUMN};
  d->count = 1;
  uint32_t parent = 1;
  while (parent != 1 || d->from.next) {
    if (d->count == AXP_UI_MAX_NODES) return fail(&d->bad, AXP_UI_QUOTA, "more than 127 nodes");
    piece word, text;
    if (!next_part(&d->from, &word)) return fail(&d->bad, AXP_UI_BAD_ARGUMENT, "a row or column has too few nodes");
    axp_screen_node *n = &d->nodes[d->count];
    *n = (axp_screen_node){.parent = parent};
    control *c = NULL;
    int64_t size = 0;
    if (is(word, "row") || is(word, "column")) {
      n->kind = is(word, "row") ? AXP_NODE_ROW : AXP_NODE_COLUMN;
      if (!take_int(d, &size)) return 0;
      if (size < 0) return fail(&d->bad, AXP_UI_BAD_ARGUMENT, "a row or column with a negative size");
    } else if (is(word, "text")) {
      n->kind = AXP_NODE_TEXT;
      if (!take_text(d, &text)) return 0;
    } else if (is(word, "button")) {
      n->kind = AXP_NODE_BUTTON;
      if (!take_control(d, n->kind, &c) || !take_text(d, &text)) return 0;
    } else if (is(word, "switch")) {
      n->kind = AXP_NODE_SWITCH;
      if (!take_control(d, n->kind, &c) || !take_text(d, &text)) return 0;
      if (!is(text, "0") && !is(text, "1")) return fail(&d->bad, AXP_UI_BAD_ARGUMENT, "a switch is 0 or 1");
    } else if (is(word, "slider")) {
      n->kind = AXP_NODE_SLIDER;
      if (!take_control(d, n->kind, &c) || !take_slider(d, n)) return 0;
    } else if (is(word, "field")) {
      n->kind = AXP_NODE_FIELD;
      if (!take_control(d, n->kind, &c) || !take_field(d, c, answers, n)) return 0;
    } else {
      return fail(&d->bad, AXP_UI_UNSUPPORTED, "an unknown kind of node");
    }
    if (n->kind == AXP_NODE_TEXT || n->kind == AXP_NODE_BUTTON || n->kind == AXP_NODE_SWITCH) {
      if (text.len > AXP_UI_MAX_TEXT_BYTES) return fail(&d->bad, AXP_UI_QUOTA, "a text is too long");
      if (!axp_wire_valid_text((const uint8_t *)text.at, text.len))
        return fail(&d->bad, AXP_UI_BAD_ARGUMENT, "a text is not UTF-8");
      n->text = (const uint8_t *)text.at;
      n->text_len = (uint32_t)text.len;
    }
    if (c) n->action = c->action;
    const uint32_t place = ++d->count; /* from 1 */
    if (parent != 1) --left[parent - 1];
    if (size > 0) {
      left[place - 1] = size;
      parent = place;
    }
    while (parent != 1 && left[parent - 1] == 0) parent = d->nodes[parent - 1].parent;
  }
  return 1;
}

static void set_view(screen *s, view *next) {
  free(s->now.text);
  s->now = *next;
  memset(next, 0, sizeof *next);
  for (uint32_t t = 0; t < AXP_UI_MAX_FIELDS; ++t) {
    int shown = 0;
    for (uint32_t i = 0; i < s->now.count && !shown; ++i) shown = s->now.controls[i].action == s->typed[t].action;
    if (!shown) s->typed[t].action = 0;
  }
}

static uint32_t find_name(const axp_process *p, piece name) {
  for (uint32_t i = 0; i < AXP_PROCESS_MAX_SCREENS; ++i)
    if (p->screens[i] && is(name, p->screens[i]->name)) return i;
  return AXP_PROCESS_MAX_SCREENS;
}

static void show_line(axp_process *p, parts from, size_t line_len) {
  char name[AXP_PROCESS_MAX_NAME_BYTES * 3];
  piece raw, number;
  size_t name_len;
  int64_t answers;
  if (!next_part(&from, &raw) || raw.len > sizeof name || !unescape(raw, name, &name_len) ||
      !next_part(&from, &number) || !parse_int(number, &answers) || answers < 0) {
    complain(p, "app: a show without a screen or a number");
    return;
  }
  const uint32_t at = find_name(p, (piece){name, name_len});
  screen *s = at < AXP_PROCESS_MAX_SCREENS ? p->screens[at] : NULL;
  if (s && axp_app_quarantined(s->app)) return;
  /* The screen is gone, or this answers something older than what the screen shows. */
  if (!s || (answers != 0 && ((uint64_t)answers < s->first || (uint64_t)answers < s->answered))) {
    ++p->late;
    return;
  }
  draft *d = (draft *)calloc(1, sizeof *d);
  /* Escaped text only gets shorter. Each field repeats its label and contents. */
  char *text = (char *)malloc(line_len * 2 + AXP_UI_MAX_NODES * (AXP_UI_MAX_FIELD_BYTES + 96));
  if (!d || !text) {
    free(d);
    free(text);
    complain(p, "app: no memory for a show");
    axp_app_stop(s->app, AXP_UI_QUOTA);
    return;
  }
  d->s = s;
  d->from = from;
  d->text = d->next.text = text;
  int ok = (uint64_t)answers <= p->number || fail(&d->bad, AXP_UI_BAD_ARGUMENT, "it answers an event that never was");
  if (ok && answers != 0) s->answered = (uint64_t)answers;
  ok = ok && take_nodes(d, s->answered);
  if (ok) {
    /* First, because a widget that goes away may still report its last text. */
    set_view(s, &d->next);
    const axp_ui_result shown = axp_app_show(s->app, d->nodes, d->count);
    if (shown != AXP_UI_OK) complain(p, "app: screen %s stopped: error %d", s->name, axp_app_failure(s->app));
  } else {
    complain(p, "app: screen %s stopped: %s (node %" PRIu32 ")", s->name, d->bad.what, d->count);
    axp_app_stop(s->app, d->bad.why);
    free(text);
  }
  free(d);
}

/* ---- opening and closing ---- */

static void free_screen(axp_process *p, uint32_t at) {
  screen *s = p->screens[at];
  p->screens[at] = NULL;
  if (s->app) axp_app_close(s->app);
  p->host.close_screen(p->host.ctx, s->host);
  axp_app_destroy(s->app);
  free(s->now.text);
  free(s);
}
static void close_at(axp_process *p, uint32_t at) {
  (void)send(p, p->screens[at], "closed", NULL, NULL, 0, 0);
  free_screen(p, at);
}

static void open_line(axp_process *p, parts from) {
  char name[AXP_PROCESS_MAX_NAME_BYTES * 3], title[AXP_UI_MAX_TEXT_BYTES * 3 + 1];
  piece raw_name, raw_title;
  size_t name_len, title_len;
  if (!next_part(&from, &raw_name) || raw_name.len > sizeof name || !unescape(raw_name, name, &name_len) ||
      name_len == 0 || name_len > AXP_PROCESS_MAX_NAME_BYTES || !valid_line((piece){name, name_len})) {
    complain(p, "app: open with a wrong screen name");
    return;
  }
  const uint32_t open = find_name(p, (piece){name, name_len});
  if (open < AXP_PROCESS_MAX_SCREENS) {
    if (p->host.focus_screen) p->host.focus_screen(p->host.ctx, p->screens[open]->host);
    return;
  }
  screen *s = (screen *)calloc(1, sizeof *s);
  if (!s) return;
  s->process = p;
  s->next_action = 1;
  memcpy(s->name, name, name_len);
  if (!next_part(&from, &raw_title) || from.next || raw_title.len >= sizeof title ||
      !unescape(raw_title, title, &title_len) || title_len > AXP_UI_MAX_TEXT_BYTES ||
      !valid_line((piece){title, title_len})) {
    complain(p, "app: screen %s has a wrong title", s->name);
    title_len = 0;
  }
  title[title_len] = '\0';

  uint32_t at = 0;
  while (at < AXP_PROCESS_MAX_SCREENS && p->screens[at]) ++at;
  axp_adapter_v1 adapter;
  memset(&adapter, 0, sizeof adapter);
  adapter.struct_size = sizeof adapter;
  axp_ui_result made = at == AXP_PROCESS_MAX_SCREENS
      ? AXP_UI_QUOTA : p->host.open_screen(p->host.ctx, s->name, title, &adapter);
  if (made == AXP_UI_OK) {
    s->host = adapter.ctx;
    const axp_screen_v1 events = {.struct_size = sizeof events, .ctx = s, .event = on_event};
    made = axp_app_create_screen(&events, &adapter, &s->app);
    if (made != AXP_UI_OK) p->host.close_screen(p->host.ctx, s->host);
  }
  if (made != AXP_UI_OK) {
    /* The app must not wait for a screen that never comes. */
    complain(p, "app: screen %s can't open: error %d", s->name, made);
    (void)send(p, s, "closed", NULL, NULL, 0, 0);
    free(s);
    return;
  }
  p->screens[at] = s;
  if (p->host.opened) p->host.opened(p->host.ctx, s->host, s->app);
  (void)send(p, s, "opened", NULL, NULL, 0, 0);
  s->first = p->number;
}

static void close_line(axp_process *p, parts from) {
  char name[AXP_PROCESS_MAX_NAME_BYTES * 3];
  piece raw;
  size_t len;
  if (!next_part(&from, &raw) || raw.len > sizeof name || !unescape(raw, name, &len)) return;
  const uint32_t at = find_name(p, (piece){name, len});
  if (at < AXP_PROCESS_MAX_SCREENS) close_at(p, at);
}

static void run_line(axp_process *p, const char *line, size_t len) {
  const size_t prefix = sizeof PREFIX - 1;
  if (len < prefix || memcmp(line, PREFIX, prefix) != 0) {
    log_line(p, line, len);
    return;
  }
  parts from = {line + prefix, line + len};
  piece what;
  next_part(&from, &what);
  if (is(what, "show")) show_line(p, from, len);
  else if (is(what, "open")) open_line(p, from);
  else if (is(what, "close")) close_line(p, from);
  else complain(p, "app: an unknown line: %.*s", (int)(what.len < 64 ? what.len : 64), what.at);
}

axp_ui_result axp_process_output(axp_process *p, const char *bytes, size_t len) {
  if (!p || (!bytes && len)) return AXP_UI_BAD_ARGUMENT;
  if (p->busy) return AXP_UI_REENTRANT;
  if (p->ended) return AXP_UI_CLOSED_SCENE;
  p->busy = 1;
  while (len > 0 && !p->ended) {
    const char *end = (const char *)memchr(bytes, '\n', len);
    const size_t size = end ? (size_t)(end - bytes) : len;
    if (!p->skip_line && (p->line.len + size > AXP_PROCESS_MAX_LINE_BYTES || !append(&p->line, bytes, size))) {
      p->skip_line = 1;
      p->line.len = 0;
      complain(p, "app: a line that is too long was dropped");
    }
    if (end) {
      if (!p->skip_line) run_line(p, p->line.at, p->line.len);
      p->skip_line = 0;
      p->line.len = 0;
    }
    bytes += size + (end ? 1 : 0);
    len -= size + (end ? 1 : 0);
    if (waiting(p) > 2 * (size_t)AXP_PROCESS_MAX_WAITING_BYTES) {
      complain(p, "app: it opens and closes screens but doesn't read its events");
      axp_process_ended(p);
    }
  }
  p->busy = 0;
  announce(p);
  return p->ended ? AXP_UI_QUOTA : AXP_UI_OK;
}

size_t axp_process_input(const axp_process *p, const char **bytes) {
  if (!p || p->ended) return 0;
  if (bytes) *bytes = waiting(p) ? p->out.at + p->out_taken : NULL;
  return waiting(p);
}
axp_ui_result axp_process_input_taken(axp_process *p, size_t len) {
  if (!p || len > waiting(p)) return AXP_UI_BAD_ARGUMENT;
  p->out_taken += len;
  if (p->out_taken == p->out.len) {
    p->out.len = p->out_taken = 0;
    p->last_screen = NULL;
  } else if (p->out_taken > p->out.len / 2) {
    memmove(p->out.at, p->out.at + p->out_taken, waiting(p));
    p->out.len -= p->out_taken;
    if (p->last_start >= p->out_taken) p->last_start -= p->out_taken;
    else p->last_screen = NULL;
    p->out_taken = 0;
  }
  return AXP_UI_OK;
}

axp_ui_result axp_process_close_screen(axp_process *p, void *host_screen) {
  if (!p) return AXP_UI_BAD_ARGUMENT;
  if (p->busy) return AXP_UI_REENTRANT;
  for (uint32_t i = 0; i < AXP_PROCESS_MAX_SCREENS; ++i) {
    if (!p->screens[i] || p->screens[i]->host != host_screen) continue;
    p->busy = 1;
    close_at(p, i);
    p->busy = 0;
    announce(p);
    return AXP_UI_OK;
  }
  return AXP_UI_STALE;
}

void axp_process_ended(axp_process *p) {
  if (!p) return;
  p->ended = 1;
  for (uint32_t i = 0; i < AXP_PROCESS_MAX_SCREENS; ++i)
    if (p->screens[i]) free_screen(p, i);
}

uint32_t axp_process_open_screens(const axp_process *p) {
  uint32_t count = 0;
  for (uint32_t i = 0; p && i < AXP_PROCESS_MAX_SCREENS; ++i) count += p->screens[i] != NULL;
  return count;
}
axp_app *axp_process_screen(const axp_process *p, const char *name) {
  if (!p || !name) return NULL;
  const uint32_t at = find_name(p, (piece){name, strlen(name)});
  return at < AXP_PROCESS_MAX_SCREENS ? p->screens[at]->app : NULL;
}
uint32_t axp_process_late_shows(const axp_process *p) { return p ? p->late : 0; }

axp_ui_result axp_process_create(const axp_process_host_v1 *host, axp_process **out) {
  if (!out) return AXP_UI_BAD_ARGUMENT;
  *out = NULL;
  if (!host || host->struct_size != sizeof *host || host->reserved_zero != 0 || !host->open_screen ||
      !host->close_screen)
    return AXP_UI_BAD_ARGUMENT;
  axp_process *p = (axp_process *)calloc(1, sizeof *p);
  if (!p) return AXP_UI_QUOTA;
  p->host = *host;
  *out = p;
  return AXP_UI_OK;
}
void axp_process_destroy(axp_process *p) {
  if (!p) return;
  axp_process_ended(p);
  free(p->line.at);
  free(p->out.at);
  free(p);
}
