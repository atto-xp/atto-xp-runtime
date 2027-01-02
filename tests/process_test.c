/* An app process as text lines, against recorded widgets. No Atto runtime: the test plays
 * the app, so it can also be slow, late, wrong and hostile. */
#include "../include/attoxp_process.h"
#include "attoxp_wire_v1.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- recorded windows ---- */
typedef struct widget { int live; uint32_t kind, parent; char text[1024]; axp_ui_handle_v1 token; int made; } widget;
typedef struct window {
  int used, focused, closed, quarantined, commits, creates, sets, removes;
  char name[80], title[600];
  axp_app *app;
  widget w[AXP_UI_MAX_NODES + 1];
  int64_t report_on_remove; /* a field that reports its text while its widget goes away */
} window;
static window wins[64];
static char logged[512];
static int logs, refuse_open;

static int on_ui(void *c) { (void)c; return 1; }
static axp_ui_result w_create(void *c, uint32_t id, uint32_t kind, uint32_t parent, const char *text,
                              const axp_ui_handle_v1 *token) {
  window *win = c;
  assert(!win->w[id].live && (parent == 0 || win->w[parent].live));
  widget *w = &win->w[id];
  memset(w, 0, sizeof *w);
  w->live = 1; w->kind = kind; w->parent = parent; w->made = ++win->creates;
  strcpy(w->text, text);
  if (token) w->token = *token;
  return AXP_UI_OK;
}
/* What a real field does: typed text stays unless the revision changed. */
static axp_ui_result w_set(void *c, uint32_t id, const char *text) {
  window *win = c;
  widget *w = &win->w[id];
  assert(w->live);
  win->sets++;
  strcpy(w->text, text);
  return AXP_UI_OK;
}
static axp_ui_result w_remove(void *c, uint32_t id) {
  window *win = c;
  assert(win->w[id].live);
  win->removes++;
  if (win->w[id].kind == AXP_NODE_FIELD && win->report_on_remove)
    assert(axp_app_edit(win->app, win->w[id].token, 0, "last words", 10) != AXP_UI_QUEUED);
  win->w[id].live = 0;
  return AXP_UI_OK;
}
static void w_committed(void *c, uint64_t r) { (void)r; ((window *)c)->commits++; }
static void w_quarantined(void *c, axp_ui_result why) { ((window *)c)->quarantined = (int)why; }

static axp_ui_result h_open(void *c, const char *name, const char *title, axp_adapter_v1 *a) {
  (void)c;
  if (refuse_open) return AXP_UI_UNSUPPORTED;
  window *win = wins;
  while (win->used) ++win;
  assert(win < wins + 64);
  memset(win, 0, sizeof *win);
  win->used = 1;
  strcpy(win->name, name);
  strcpy(win->title, title);
  a->ctx = win; a->is_ui_thread = on_ui; a->create_node = w_create; a->set_text = w_set;
  a->remove_node = w_remove; a->committed = w_committed; a->quarantined = w_quarantined;
  return AXP_UI_OK;
}
static void h_opened(void *c, void *s, axp_app *app) { (void)c; ((window *)s)->app = app; }
static void h_focus(void *c, void *s) { (void)c; ((window *)s)->focused++; }
static void h_close(void *c, void *s) {
  (void)c;
  window *win = s;
  assert(win->used && !win->closed);
  if (win->app) assert(axp_app_press(win->app, win->w[2].token) == AXP_UI_CLOSED_SCENE);
  win->closed = 1;
  win->used = 0;
}
static void h_log(void *c, const char *line, size_t len) {
  (void)c;
  snprintf(logged, sizeof logged, "%.*s", (int)(len < 500 ? len : 500), line);
  logs++;
}

static axp_process *make(void) {
  memset(wins, 0, sizeof wins);
  logs = refuse_open = 0;
  logged[0] = 0;
  const axp_process_host_v1 host = {sizeof host, 0, NULL, h_open, h_opened, h_focus, h_close, h_log, NULL};
  axp_process *p;
  assert(axp_process_create(&host, &p) == AXP_UI_OK);
  return p;
}
static axp_ui_result say(axp_process *p, const char *line) {
  const axp_ui_result r = axp_process_output(p, line, strlen(line));
  return r == AXP_UI_OK ? axp_process_output(p, "\n", 1) : r;
}
/* Takes everything that waits for the app. */
static const char *hear(axp_process *p) {
  static char text[1 << 16];
  const char *bytes = NULL;
  const size_t n = axp_process_input(p, &bytes);
  assert(n < sizeof text);
  if (n) memcpy(text, bytes, n);
  text[n] = 0;
  assert(axp_process_input_taken(p, n) == AXP_UI_OK);
  return text;
}
#define HEARD(p, text) do { const char *h_ = hear(p); if (strcmp(h_, text)) { \
  fprintf(stderr, "line %d: heard:\n%swanted:\n%s", __LINE__, h_, text); abort(); } } while (0)

static window *win(const char *name) {
  for (window *w = wins; w < wins + 64; ++w)
    if (w->used && !strcmp(w->name, name)) return w;
  return NULL;
}
static axp_wire_field field(const window *w, uint32_t id) {
  axp_wire_field f;
  assert(w->w[id].live && w->w[id].kind == AXP_NODE_FIELD);
  assert(axp_wire_parse_field((const uint8_t *)w->w[id].text, strlen(w->w[id].text), &f));
  return f;
}
static int shows(const window *w, uint32_t id, const char *text) {
  const axp_wire_field f = field(w, id);
  return f.contents_len == strlen(text) && !memcmp(f.contents, text, f.contents_len);
}
/* The user changes a field: the widget shows it at once. */
static axp_ui_result type(window *w, uint32_t id, const char *text) {
  const axp_wire_field f = field(w, id);
  const axp_ui_result r = axp_app_edit(w->app, w->w[id].token, f.revision, text, strlen(text));
  if (r == AXP_UI_QUEUED) {
    char now[1024];
    snprintf(now, sizeof now, "%.*s\n%" PRId64 "\n%s", (int)f.label_len, (const char *)f.label, f.revision, text);
    strcpy(w->w[id].text, now);
  }
  return r;
}

/* ---- tests ---- */
#define LIST "axp1\tshow\tlist\t%d\trow\t2\tfield\tdraft\t0\tNew\t%s\tbutton\tadd\t0\tAdd"
static axp_ui_result list(axp_process *p, int answers, const char *draft) {
  char line[2048];
  snprintf(line, sizeof line, LIST, answers, draft);
  return say(p, line);
}

static void test_happy_path(void) {
  axp_process *p = make();
  /* Lines may arrive in any pieces. */
  const char open[] = "hello from the app\naxp1\topen\tlist\tTo%09do 100%25\n";
  for (const char *c = open; *c; ++c) assert(axp_process_output(p, c, 1) == AXP_UI_OK);
  assert(logs == 2);
  window *w = win("list");
  assert(w && w->title[0] == 0); /* a tab is not allowed in a title, so it is empty */
  assert(strstr(logged, "wrong title"));
  HEARD(p, "axp1\t1\tlist\topened\n");
  assert(list(p, 1, "") == AXP_UI_OK && w->commits == 1 && w->creates == 4);
  assert(!strcmp(w->w[4].text, "Add") && w->w[4].parent == 2 && w->w[2].kind == AXP_NODE_ROW);
  assert(type(w, 3, "Mi\xc3\xb6 50%") == AXP_UI_QUEUED);
  HEARD(p, "axp1\t2\tlist\ttyped\tdraft\t0\tMi\xc3\xb6 50%25\n");
  /* The app repeats the text: no widget changes. */
  assert(list(p, 2, "Mi\xc3\xb6 50%25") == AXP_UI_OK && w->commits == 2 && w->sets == 1 && shows(w, 3, "Mi\xc3\xb6 50%"));
  assert(field(w, 3).revision == 0);
  assert(axp_app_press(w->app, w->w[3].token) == AXP_UI_QUEUED);
  assert(axp_app_press(w->app, w->w[4].token) == AXP_UI_QUEUED);
  HEARD(p, "axp1\t3\tlist\tentered\tdraft\t0\naxp1\t4\tlist\tpressed\tadd\t0\n");
  assert(list(p, 3, "") == AXP_UI_OK && shows(w, 3, "") && field(w, 3).revision == 1);
  /* The same view again is no commit at all. */
  const int commits = w->commits;
  assert(list(p, 4, "") == AXP_UI_OK && w->commits == commits);
  assert(say(p, "axp1\topen\tlist\tTo-do") == AXP_UI_OK && w->focused == 1);
  HEARD(p, "");
  assert(say(p, "axp1\tclose\tlist") == AXP_UI_OK && w->closed && axp_process_open_screens(p) == 0);
  HEARD(p, "axp1\t5\tlist\tclosed\n");
  assert(say(p, "axp1\tclose\tlist") == AXP_UI_OK);
  HEARD(p, "");
  axp_process_destroy(p);
}

static window *opened_list(axp_process *p) {
  assert(say(p, "axp1\topen\tlist\tTo-do") == AXP_UI_OK);
  HEARD(p, "axp1\t1\tlist\topened\n");
  assert(list(p, 1, "") == AXP_UI_OK);
  return win("list");
}

static void test_typing_ahead(void) {
  axp_process *p = make();
  window *w = opened_list(p);
  assert(type(w, 3, "a") == AXP_UI_QUEUED);
  HEARD(p, "axp1\t2\tlist\ttyped\tdraft\t0\ta\n");
  /* Nobody reads for a while: only the newest text waits. */
  assert(type(w, 3, "ab") == AXP_UI_QUEUED && type(w, 3, "abc") == AXP_UI_QUEUED);
  HEARD(p, "axp1\t4\tlist\ttyped\tdraft\t0\tabc\n");
  /* Answers to older text leave the newer text alone, whatever they say. */
  assert(list(p, 2, "A") == AXP_UI_OK && shows(w, 3, "abc") && field(w, 3).revision == 0);
  assert(list(p, 0, "") == AXP_UI_OK && shows(w, 3, "abc"));
  /* The answer to the newest text counts, and the app may change it. */
  assert(list(p, 4, "ABC") == AXP_UI_OK && shows(w, 3, "ABC") && field(w, 3).revision == 1);
  /* An older answer after a newer one is dropped. */
  assert(list(p, 2, "old") == AXP_UI_OK && shows(w, 3, "ABC") && axp_process_late_shows(p) == 1);
  /* A press in between keeps both texts: it must act on the first. */
  assert(type(w, 3, "x") == AXP_UI_QUEUED && axp_app_press(w->app, w->w[4].token) == AXP_UI_QUEUED &&
         type(w, 3, "xy") == AXP_UI_QUEUED);
  HEARD(p, "axp1\t5\tlist\ttyped\tdraft\t0\tx\naxp1\t6\tlist\tpressed\tadd\t0\naxp1\t7\tlist\ttyped\tdraft\t0\txy\n");
  /* Part of a line is written: that line may not change any more. */
  assert(type(w, 3, "xyz") == AXP_UI_QUEUED);
  const char *bytes;
  assert(axp_process_input(p, &bytes) > 0 && axp_process_input_taken(p, 1) == AXP_UI_OK);
  assert(type(w, 3, "xyzz") == AXP_UI_QUEUED);
  HEARD(p, "xp1\t8\tlist\ttyped\tdraft\t0\txyz\naxp1\t9\tlist\ttyped\tdraft\t0\txyzz\n");
  /* Most of what waits is written, so the rest moves. Its last line can still change. */
  assert(type(w, 3, "12345678901234567890123456789012345678901234567890") == AXP_UI_QUEUED &&
         axp_app_press(w->app, w->w[4].token) == AXP_UI_QUEUED && type(w, 3, "1") == AXP_UI_QUEUED);
  const size_t all = axp_process_input(p, &bytes);
  const size_t last = strlen("axp1\t12\tlist\ttyped\tdraft\t0\t1\n");
  assert(axp_process_input_taken(p, all - last) == AXP_UI_OK && type(w, 3, "2") == AXP_UI_QUEUED);
  HEARD(p, "axp1\t13\tlist\ttyped\tdraft\t0\t2\n");
  axp_process_destroy(p);
}

static void test_rows(void) {
  axp_process *p = make();
  assert(say(p, "axp1\topen\tl\tL") == AXP_UI_OK);
#define ROW(n, t) "\trow\t2\tswitch\tdone\t" n "\t0\ttext\t" t
  assert(say(p, "axp1\tshow\tl\t1" ROW("1", "one") ROW("2", "two") ROW("3", "three") "\tslider\tvol\t0\t5\t0\t10") == AXP_UI_OK);
  window *w = win("l");
  hear(p);
  const axp_ui_handle_v1 first = w->w[3].token, second = w->w[6].token;
  assert(axp_app_press(w->app, second) == AXP_UI_QUEUED);
  HEARD(p, "axp1\t2\tl\tpressed\tdone\t2\n");
  assert(axp_app_press_slider(w->app, w->w[11].token, 7) == AXP_UI_QUEUED);
  assert(axp_app_press_slider(w->app, w->w[11].token, 11) == AXP_UI_STALE);
  HEARD(p, "axp1\t3\tl\tpicked\tvol\t0\t7\n");
  /* Row 1 goes. A finger that is still down on its switch must not toggle row 2, which is
   * in the same place now, and row 1 never comes back under the old token. */
  assert(say(p, "axp1\tshow\tl\t2" ROW("2", "two") ROW("3", "three") "\tslider\tvol\t0\t7\t0\t10") == AXP_UI_OK);
  assert(axp_app_press(w->app, first) == AXP_UI_STALE && axp_app_press(w->app, second) == AXP_UI_STALE);
  assert(axp_app_press(w->app, w->w[3].token) == AXP_UI_QUEUED);
  HEARD(p, "axp1\t4\tl\tpressed\tdone\t2\n");
  /* Only the changed text is touched. */
  const int creates = w->creates, sets = w->sets;
  assert(say(p, "axp1\tshow\tl\t4" ROW("2", "TWO") ROW("3", "three") "\tslider\tvol\t0\t7\t0\t10") == AXP_UI_OK);
  assert(w->creates == creates && w->sets == sets + 1 && !strcmp(w->w[4].text, "TWO"));
  axp_process_destroy(p);
}

static void test_field_moves_and_returns(void) {
  axp_process *p = make();
  window *w = opened_list(p);
  assert(type(w, 3, "kept") == AXP_UI_QUEUED);
  hear(p);
  const int64_t number = axp_app_field(w->app, w->w[3].token);
  /* A row above it: the field is a new node, but the same field with the same text. */
  assert(say(p, "axp1\tshow\tlist\t1\ttext\thi\tfield\tdraft\t0\tNew\t") == AXP_UI_OK);
  assert(w->w[3].kind == AXP_NODE_FIELD && axp_app_field(w->app, w->w[3].token) == number && shows(w, 3, "kept"));
  /* It goes away and comes back: then the app's text counts. */
  w->report_on_remove = 1;
  assert(say(p, "axp1\tshow\tlist\t2\ttext\thi") == AXP_UI_OK && !w->w[3].live);
  HEARD(p, "");
  assert(say(p, "axp1\tshow\tlist\t2\ttext\thi\tfield\tdraft\t0\tNew\tfrom the app") == AXP_UI_OK);
  assert(shows(w, 3, "from the app") && axp_app_field(w->app, w->w[3].token) != number);
  /* Many different fields over time, 16 at once. */
  for (int round = 0; round < 50; ++round) {
    char line[4096];
    int n = snprintf(line, sizeof line, "axp1\tshow\tlist\t2");
    for (int i = 0; i < 16; ++i) n += snprintf(line + n, sizeof line - (size_t)n, "\tfield\tf\t%d\tL\t", round * 16 + i);
    assert(say(p, line) == AXP_UI_OK && !w->quarantined);
    for (uint32_t id = 2; id < 18; ++id) assert(type(w, id, "typed") == AXP_UI_QUEUED);
    /* An answer that is too late for all of them changes none. */
    assert(say(p, line) == AXP_UI_OK);
    for (uint32_t id = 2; id < 18; ++id) assert(shows(w, id, "typed"));
  }
  axp_process_destroy(p);
}

static void test_closing(void) {
  axp_process *p = make();
  window *w = opened_list(p);
  assert(say(p, "axp1\topen\tsettings\tSettings") == AXP_UI_OK && axp_process_open_screens(p) == 2);
  HEARD(p, "axp1\t2\tsettings\topened\n");
  window *s = win("settings");
  assert(axp_process_close_screen(p, s) == AXP_UI_OK && s->closed);
  assert(axp_process_close_screen(p, s) == AXP_UI_STALE);
  HEARD(p, "axp1\t3\tsettings\tclosed\n");
  /* A view that was on its way is dropped, also when the screen is open again. */
  assert(say(p, "axp1\tshow\tsettings\t2\ttext\told") == AXP_UI_OK && axp_process_late_shows(p) == 1);
  assert(say(p, "axp1\topen\tsettings\tSettings") == AXP_UI_OK);
  HEARD(p, "axp1\t4\tsettings\topened\n");
  s = win("settings");
  assert(say(p, "axp1\tshow\tsettings\t2\ttext\told") == AXP_UI_OK && s->commits == 0 && axp_process_late_shows(p) == 2);
  assert(say(p, "axp1\tshow\tsettings\t4\ttext\tnew") == AXP_UI_OK && s->commits == 1);
  /* The process ends: everything closes and nothing more is sent. */
  axp_process_ended(p);
  assert(w->closed && s->closed && axp_process_input(p, NULL) == 0);
  assert(say(p, "axp1\topen\tx\tX") == AXP_UI_CLOSED_SCENE);
  axp_process_destroy(p);

  p = make();
  refuse_open = 1;
  assert(say(p, "axp1\topen\ta\tA") == AXP_UI_OK && axp_process_open_screens(p) == 0);
  HEARD(p, "axp1\t1\ta\tclosed\n"); /* the app doesn't wait for a screen that never comes */
  refuse_open = 0;
  for (int i = 0; i < 17; ++i) {
    char line[64];
    snprintf(line, sizeof line, "axp1\topen\ts%d\tS", i);
    assert(say(p, line) == AXP_UI_OK);
  }
  assert(axp_process_open_screens(p) == 16 && strstr(hear(p), "axp1\t18\ts16\tclosed\n"));
  axp_process_destroy(p);
}

/* A text of 512 bytes fits. A field has its label, its text and a number in those. */
static void long_texts(void) {
  char x[600], line[1300];
  memset(x, 'x', sizeof x);
  for (int over = 0; over < 2; ++over) {
    for (int is_field = 0; is_field < 2; ++is_field) {
      axp_process *p = make();
      window *w = opened_list(p);
      if (is_field) snprintf(line, sizeof line, "axp1\tshow\tlist\t1\tfield\tf\t0\t%.*s\t%.256s", 235 + over, x, x);
      else snprintf(line, sizeof line, "axp1\tshow\tlist\t1\ttext\t%.*s", 512 + over, x);
      assert(say(p, line) == AXP_UI_OK && !w->quarantined == !over);
      axp_process_destroy(p);
    }
  }
}

/* A label that is accepted stays accepted, however much the user types, and one that is too
 * long is refused at once and not in the middle of a word. */
static void label_and_typing(void) {
  char label[AXP_PROCESS_MAX_LABEL_BYTES + 2], typed[AXP_UI_MAX_FIELD_BYTES + 1], line[700];
  memset(label, 'L', sizeof label);
  for (int over = 0; over < 2; ++over) {
    axp_process *p = make();
    window *w = opened_list(p);
    const int size = (int)AXP_PROCESS_MAX_LABEL_BYTES + over;
    snprintf(line, sizeof line, "axp1\tshow\tlist\t1\tfield\tf\t0\t%.*s\t", size, label);
    assert(say(p, line) == AXP_UI_OK && !w->quarantined == !over);
    if (over) assert(strstr(logged, "label is too long"));
    for (size_t n = 1; !over && n <= AXP_UI_MAX_FIELD_BYTES; ++n) {
      memset(typed, 'x', n);
      typed[n] = 0;
      assert(type(w, 2, typed) == AXP_UI_QUEUED);
      /* The app changes the text each time, so the revision grows too. */
      typed[n - 1] = 'y';
      snprintf(line, sizeof line, "axp1\tshow\tlist\t%zu\tfield\tf\t0\t%.*s\t%s", n + 1, size, label, typed);
      assert(say(p, line) == AXP_UI_OK && !w->quarantined && shows(w, 2, typed));
    }
    axp_process_destroy(p);
  }
}

static void test_wrong_shows(void) {
  static const char *const wrong[] = {
      "button\tb\t0", "button\tb\tx\tB", "button\tb\t01\tB", "button\t\t0\tB", "switch\ts\t0\t2",
      "slider\ts\t0\t11\t0\t10", "slider\ts\t0\t5\t10\t0", "row\t2\ttext\ta", "row\t-1", "row\t9223372036854775808",
      "button\tb\t18446744073709551617\tB", "slider\ts\t0\t1\t0\t18446744073709551626",
      "text\t%zz", "text\t%2", "text\t\xff", "text\ta%00", "picture\tx", "field\tf\t0\t\tx", "field\tf\t0\tL\ta%0Ab",
      "button\tb\t1\tB\tbutton\tb\t1\tC", "", "text\ta\t",
  };
  for (size_t i = 0; i < sizeof wrong / sizeof *wrong; ++i) {
    axp_process *p = make();
    window *w = opened_list(p);
    assert(say(p, "axp1\topen\tother\tO") == AXP_UI_OK);
    char line[256];
    snprintf(line, sizeof line, "axp1\tshow\tlist\t1\t%s", wrong[i]);
    assert(say(p, line) == AXP_UI_OK);
    if (!w->quarantined) { fprintf(stderr, "accepted: %s\n", wrong[i]); abort(); }
    assert(strstr(logged, "list stopped"));
    /* Only that screen stopped, and it can still close. */
    assert(say(p, "axp1\tshow\tother\t2\ttext\tfine") == AXP_UI_OK && win("other")->commits == 1);
    assert(axp_app_press(w->app, w->w[4].token) == AXP_UI_QUARANTINED);
    assert(list(p, 1, "") == AXP_UI_OK);
    hear(p);
    assert(axp_process_close_screen(p, w) == AXP_UI_OK);
    HEARD(p, "axp1\t3\tlist\tclosed\n");
    axp_process_destroy(p);
  }
  long_texts();
  label_and_typing();
  axp_process *p = make();
  window *w = opened_list(p);
  assert(list(p, 99, "") == AXP_UI_OK && w->quarantined); /* an event that never was */
  assert(say(p, "axp1\tshow\tnowhere\t1\ttext\ta") == AXP_UI_OK && axp_process_late_shows(p) == 1);
  const int before = logs;
  assert(say(p, "axp1\tdance\tlist") == AXP_UI_OK && say(p, "axp1\tshow") == AXP_UI_OK && say(p, "axp1\t") == AXP_UI_OK &&
         say(p, "axp1\topen\t\tT") == AXP_UI_OK && say(p, "axp1\tshow\tlist\t-1\ttext\ta") == AXP_UI_OK);
  assert(logs == before + 5);
  axp_process_destroy(p);
}

static void huge_label(void) {
  axp_process *p = make();
  window *w = opened_list(p);
  const size_t size = 700000;
  char *line = malloc(size + 64);
  const int n = snprintf(line, size + 64, "axp1\tshow\tlist\t1\tfield\tf\t0\t");
  memset(line + n, 'x', size);
  strcpy(line + n + size, "\ttext");
  assert(say(p, line) == AXP_UI_OK && w->quarantined == AXP_UI_QUOTA);
  free(line);
  axp_process_destroy(p);
}

static void test_limits(void) {
  huge_label();
  axp_process *p = make();
  window *w = opened_list(p);
  /* A line without an end costs 1 MiB at most, and the next line works. */
  char *big = malloc(1 << 16);
  memset(big, 'x', 1 << 16);
  for (int i = 0; i < 40; ++i) assert(axp_process_output(p, big, 1 << 16) == AXP_UI_OK);
  free(big);
  assert(strstr(logged, "too long") && axp_process_output(p, "\n", 1) == AXP_UI_OK);
  assert(list(p, 1, "still here") == AXP_UI_OK && shows(w, 3, "still here"));
  /* The app doesn't read: presses stop, typing waits, closing works. */
  int presses = 0;
  while (axp_app_press(w->app, w->w[4].token) == AXP_UI_QUEUED) ++presses;
  assert(presses > 10000 && type(w, 3, "later") == AXP_UI_QUOTA);
  assert(axp_process_close_screen(p, w) == AXP_UI_OK);
  /* And one that only opens and closes is ended. */
  axp_ui_result r = AXP_UI_OK;
  int rounds = 0;
  for (; r == AXP_UI_OK && rounds < 200000; ++rounds) r = say(p, "axp1\topen\tx\tX\naxp1\tclose\tx");
  assert(r == AXP_UI_QUOTA && axp_process_open_screens(p) == 0);
  axp_process_destroy(p);
}

/* xorshift, so that every platform runs the same cases. */
static uint64_t seed = 88172645463325252ull;
static uint32_t pick(uint32_t n) {
  seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
  return (uint32_t)(seed >> 33) % n;
}

/* A user who types, and an app that answers each event after a random time. What the user
 * typed never changes, except that Add clears it, and in the end both sides agree. */
static void test_random_typing(void) {
  for (int round = 0; round < 300; ++round) {
    axp_process *p = make();
    window *w = opened_list(p);
    char app_text[300] = "", typed[300] = "", inbox[1 << 16] = "";
    int presses = 0;
    for (int step = 0; step < 200 || inbox[0] || axp_process_input(p, NULL); ++step) {
      const uint32_t what = step < 200 ? pick(8) : 7;
      if (what < 3 && strlen(typed) < 60) {
        const size_t n = strlen(typed);
        typed[n] = (char)('a' + pick(26));
        typed[n + 1] = 0;
        assert(type(w, 3, typed) == AXP_UI_QUEUED);
      } else if (what == 3 && typed[0]) {
        typed[strlen(typed) - 1] = 0;
        assert(type(w, 3, typed) == AXP_UI_QUEUED);
      } else if (what == 4 && !presses && typed[0]) {
        assert(axp_app_press(w->app, w->w[4].token) == AXP_UI_QUEUED);
        presses = 1;
        /* This user waits for the field to clear before typing again. */
        while (presses) {
          strcat(inbox, hear(p));
          char *end = strchr(inbox, '\n');
          int number;
          char kind[16], rest[300] = "";
          assert(end && sscanf(inbox, "axp1\t%d\tlist\t%15[a-z]\t%*[a-z]\t0%*[\t]%299[a-z]", &number, kind, rest) >= 2);
          if (!strcmp(kind, "typed")) strcpy(app_text, rest);
          else { app_text[0] = 0; presses = 0; }
          memmove(inbox, end + 1, strlen(end + 1) + 1);
          assert(list(p, number, app_text) == AXP_UI_OK);
          if (presses) assert(shows(w, 3, typed));
        }
        typed[0] = 0;
      } else if (what >= 5) {
        strcat(inbox, hear(p));
        char *end = strchr(inbox, '\n');
        if (end) {
          int number;
          char rest[300] = "";
          assert(sscanf(inbox, "axp1\t%d\tlist\ttyped\tdraft\t0%*[\t]%299[a-z]", &number, rest) >= 1);
          strcpy(app_text, rest);
          memmove(inbox, end + 1, strlen(end + 1) + 1);
          assert(list(p, pick(10) ? number : 0, app_text) == AXP_UI_OK);
        }
      }
      if (!shows(w, 3, typed)) { fprintf(stderr, "round %d step %d: %s, typed %s\n", round, step, w->w[3].text, typed); abort(); }
    }
    assert(!strcmp(app_text, typed) && !w->quarantined);
    axp_process_destroy(p);
  }
}

/* Lines put together from real pieces and noise. The checks are the asserts in the widgets
 * above and the sanitizers. */
static void test_random_lines(void) {
  static const char *const words[] = {"open", "close", "show", "list", "b", "text", "row", "column", "button", "switch",
      "slider", "field", "0", "1", "2", "3", "-1", "99999999999999999999", "L", "", "%25", "%", "%0A", "\xe7\x89\x9b", "\xff", "hi"};
  axp_process *p = make();
  int stopped = 0, shown = 0;
  for (int i = 0; i < 200000; ++i) {
    char line[1024] = "axp1";
    if (pick(3) == 0) strcat(line, pick(2) ? "\topen\tlist\tL" : "\topen\tb\tB");
    else {
      if (pick(3)) {
        const uint64_t newest = 1 + pick(9);
        snprintf(line, sizeof line, "axp1\tshow\t%s\t%d", pick(2) ? "list" : "b", pick(2) ? 0 : (int)newest);
      }
      for (uint32_t n = pick(12); n > 0; --n) { strcat(line, "\t"); strcat(line, words[pick(sizeof words / sizeof *words)]); }
    }
    if (say(p, line) != AXP_UI_OK) { axp_process_destroy(p); p = make(); }
    for (window *w = wins; w < wins + 64; ++w) {
      if (!w->used) continue;
      shown += w->commits > 0;
      const uint32_t id = 1 + pick(8);
      if (w->w[id].live && w->w[id].kind == AXP_NODE_FIELD && !w->quarantined) type(w, id, "q");
      else if (w->w[id].live) axp_app_press(w->app, w->w[id].token);
      if (w->quarantined) { stopped++; assert(axp_process_close_screen(p, w) == AXP_UI_OK); }
    }
    if (pick(4) == 0) hear(p);
  }
  assert(stopped > 1000 && shown > 1000);
  axp_process_destroy(p);
}

/* A host that writes events out as soon as they exist. */
static char written[1 << 16];
static void write_now(void *c, axp_process *p) {
  (void)c;
  const char *bytes;
  const size_t n = axp_process_input(p, &bytes), had = strlen(written);
  assert(n > 0 && had + n < sizeof written);
  memcpy(written + had, bytes, n);
  written[had + n] = 0;
  assert(axp_process_input_taken(p, n) == AXP_UI_OK);
}
static void test_writing_at_once(void) {
  memset(wins, 0, sizeof wins);
  const axp_process_host_v1 host = {sizeof host, 0, NULL, h_open, h_opened, h_focus, h_close, h_log, write_now};
  axp_process *p;
  assert(axp_process_create(&host, &p) == AXP_UI_OK);
  assert(say(p, "axp1\topen\tlist\tTo-do") == AXP_UI_OK && list(p, 1, "") == AXP_UI_OK);
  window *w = win("list");
  assert(type(w, 3, "a") == AXP_UI_QUEUED && type(w, 3, "ab") == AXP_UI_QUEUED);
  assert(list(p, 2, "a") == AXP_UI_OK && shows(w, 3, "ab"));
  assert(axp_app_press(w->app, w->w[4].token) == AXP_UI_QUEUED && axp_process_close_screen(p, w) == AXP_UI_OK);
  assert(!strcmp(written, "axp1\t1\tlist\topened\naxp1\t2\tlist\ttyped\tdraft\t0\ta\naxp1\t3\tlist\ttyped\tdraft\t0\tab\n"
                          "axp1\t4\tlist\tpressed\tadd\t0\naxp1\t5\tlist\tclosed\n"));
  axp_process_destroy(p);
}

static void test_arguments(void) {
  axp_process *p = (axp_process *)1;
  assert(axp_process_create(NULL, &p) == AXP_UI_BAD_ARGUMENT && !p);
  p = make();
  window *w = opened_list(p);
  /* A screen takes its views from axp_app_show alone. */
  assert(axp_app_start(w->app) == AXP_UI_BAD_ARGUMENT && axp_app_submit(w->app, NULL) == AXP_UI_UNSUPPORTED);
  assert(axp_app_edit(w->app, w->w[4].token, 0, "a", 1) == AXP_UI_BAD_ARGUMENT);
  assert(axp_process_input_taken(p, 1) == AXP_UI_BAD_ARGUMENT);
  axp_process_destroy(p);
  axp_process_destroy(NULL);
}

int main(void) {
  test_happy_path();
  test_typing_ahead();
  test_rows();
  test_field_moves_and_returns();
  test_closing();
  test_wrong_shows();
  test_limits();
  test_random_typing();
  test_random_lines();
  test_writing_at_once();
  test_arguments();
  puts("app process tests: PASS");
  return 0;
}
