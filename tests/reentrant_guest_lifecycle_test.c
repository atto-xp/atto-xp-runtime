/* Native production-source proof of scene lifecycle and reentrant guest
 * admission. This test links actual attoxp_app.c, not an AttoLang compiler. */
#include "../include/attoxp_app.h"
#include "attoxp_wire_v1.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct view_record {
  int commits, creates, posts, sets;
  char text[64];
  axp_ui_handle_v1 button;
} view_record;
typedef struct adversary {
  axp_app *app;
  int mode;
  int calls;
  axp_ui_result close_status, drain_status, submit_status;
} adversary;
enum { PROBE_NONE, PROBE_INIT, PROBE_UPDATE, PROBE_COMMITTED };
static adversary probe;

static axp_ui_result submit_text(axp_app *app, int prestart) {
  uint8_t encoded[128];
  axp_wire_writer w;
  axp_wire_writer_init(&w, encoded, sizeof encoded);
  if (prestart)
    axp_wire_write_create(&w, AXP_NODE_COLUMN, 1, 0, 0,
                          (const uint8_t *)"", 0);
  else
    axp_wire_write_set_text(&w, 2, (const uint8_t *)"intruder", 8);
  assert(!w.overflowed && w.op_count == 1);
  axp_ui_batch_v1 b;
  memset(&b, 0, sizeof b);
  b.struct_size = sizeof b;
  b.scene = axp_app_scene(app);
  b.expected_revision = axp_app_revision(app);
  b.request_id = 123;
  b.encoded_data = encoded;
  b.encoded_size = (uint32_t)w.size;
  b.operation_count = w.op_count;
  return axp_app_submit(app, &b);
}
static void try_reentry(int prestart) {
  assert(probe.app != NULL);
  probe.calls++;
  probe.submit_status = submit_text(probe.app, prestart);
  probe.close_status = axp_app_close(probe.app);
  probe.drain_status = axp_app_drain(probe.app);
}
static int64_t guest_major(void) { return AXP_GUEST_ABI_MAJOR; }
static int64_t guest_minor(void) { return AXP_GUEST_ABI_MINOR; }
static int64_t guest_init(void) {
  if (probe.mode == PROBE_INIT) try_reentry(1);
  return 0;
}
static int64_t guest_update(int64_t state, int64_t action) {
  if (probe.mode == PROBE_UPDATE) try_reentry(0);
  return action == 1 ? state + 1 : state;
}
static int64_t guest_count(int64_t s) { (void)s; return 3; }
static int64_t guest_kind(int64_t s, int64_t i) {
  (void)s;
  return i == 0 ? AXP_NODE_COLUMN : i == 1 ? AXP_NODE_TEXT : AXP_NODE_BUTTON;
}
static int64_t guest_parent(int64_t s, int64_t i) {
  (void)s; return i == 0 ? -1 : 0;
}
static int64_t guest_action(int64_t s, int64_t i) {
  (void)s; return i == 2 ? 1 : 0;
}
static const char *guest_text(int64_t s, int64_t i) {
  static char state_text[64];
  if (i == 0) return "";
  if (i == 2) return "press";
  int len = snprintf(state_text, sizeof state_text, "n=%lld", (long long)s);
  assert(len > 0 && (size_t)len < sizeof state_text);
  return state_text;
}
static int64_t guest_len(int64_t s, int64_t i) {
  return (int64_t)strlen(guest_text(s,i));
}
static int64_t guest_byte(int64_t s, int64_t i, int64_t pos) {
  return (uint8_t)guest_text(s,i)[pos];
}
static const axp_guest_v1 GUEST = {
  guest_major, guest_minor, guest_init, guest_update, guest_count,
  guest_kind, guest_parent, guest_action, guest_len, guest_byte
};
static int ui_thread(void *ctx) { (void)ctx; return 1; }
static void post(void *ctx, axp_app *app) {
  (void)app; ((view_record *)ctx)->posts++;
}
static axp_ui_result create(void *ctx,uint32_t id,uint32_t kind,uint32_t parent,
                            const char *text,const axp_ui_handle_v1 *token) {
  view_record *r=ctx;
  (void)parent;
  r->creates++;
  if(id==2) { assert(kind==AXP_NODE_TEXT); strcpy(r->text,text); }
  if(id==3) { assert(kind==AXP_NODE_BUTTON && token); r->button=*token; }
  return AXP_UI_OK;
}
static axp_ui_result set_text(void *ctx,uint32_t id,const char *text) {
  view_record *r=ctx;
  assert(id==2);
  r->sets++; strcpy(r->text,text);
  return AXP_UI_OK;
}
static axp_ui_result remove_node(void *ctx,uint32_t id) {
  (void)ctx; (void)id; return AXP_UI_OK;
}
static void committed(void *ctx,uint64_t revision) {
  view_record *r=ctx;
  r->commits++;
  assert(revision==(uint64_t)r->commits);
  if(probe.mode==PROBE_COMMITTED) {
    probe.mode=PROBE_NONE; /* a broken implementation must not loop forever */
    try_reentry(0);
  }
}
static void quarantined(void *ctx,axp_ui_result failure) {
  (void)ctx; (void)failure; assert(0 && "host guest incorrectly quarantined");
}
static axp_app *make(view_record *r) {
  memset(r,0,sizeof *r);
  axp_adapter_v1 adapter={
    sizeof adapter,0,r,ui_thread,post,create,set_text,remove_node,committed,quarantined
  };
  axp_app *app=NULL;
  assert(axp_app_create(&GUEST,&adapter,&app)==AXP_UI_OK && app);
  return app;
}
static void check_reentry(void) {
  assert(probe.calls==1);
  assert(probe.close_status==AXP_UI_REENTRANT);
  assert(probe.submit_status==AXP_UI_REENTRANT);
  assert(probe.drain_status==AXP_UI_REENTRANT);
}
static void reset_probe(axp_app *app,int mode) {
  memset(&probe,0,sizeof probe);probe.app=app;probe.mode=mode;
}
static void end(axp_app *app) {
  assert(axp_app_close(app)==AXP_UI_OK);
  axp_app_destroy(app);
}
static void test_prestart_injection(void) {
  view_record r; axp_app *app=make(&r);reset_probe(app,PROBE_NONE);
  assert(submit_text(app,1)==AXP_UI_BAD_ARGUMENT);
  assert(r.creates==0 && r.commits==0 && axp_app_revision(app)==0);
  assert(axp_app_start(app)==AXP_UI_OK);
  assert(r.commits==1 && !strcmp(r.text,"n=0"));
  end(app);
}
static void test_initializer_reentry(void) {
  view_record r;axp_app *app=make(&r);reset_probe(app,PROBE_INIT);
  assert(axp_app_start(app)==AXP_UI_OK);
  check_reentry();
  assert(r.creates==3 && r.commits==1 && !strcmp(r.text,"n=0"));
  assert(axp_app_revision(app)==1 && !axp_app_quarantined(app));
  probe.mode=PROBE_NONE;
  end(app);
}
static void test_reducer_reentry(void) {
  view_record r;axp_app *app=make(&r);reset_probe(app,PROBE_NONE);
  assert(axp_app_start(app)==AXP_UI_OK);
  const axp_ui_handle_v1 token=r.button;
  probe.mode=PROBE_UPDATE;
  assert(axp_app_press(app,token)==AXP_UI_QUEUED);
  assert(axp_app_drain(app)==AXP_UI_OK);
  check_reentry();
  assert(axp_app_revision(app)==2 && axp_app_state(app)==1);
  assert(!strcmp(r.text,"n=1") && r.commits==2);
  probe.mode=PROBE_NONE;
  end(app);
}
static void test_committed_callback_reentry(void) {
  view_record r;axp_app *app=make(&r);reset_probe(app,PROBE_NONE);
  assert(axp_app_start(app)==AXP_UI_OK);
  probe.mode=PROBE_COMMITTED;
  assert(submit_text(app,0)==AXP_UI_OK);
  check_reentry();
  assert(axp_app_revision(app)==2 && r.commits==2);
  assert(!strcmp(r.text,"intruder"));
  end(app);
}
static void test_two_presses_then_close_and_stale_event(void) {
  view_record first,other;
  axp_app *app=make(&first);reset_probe(app,PROBE_NONE);
  assert(axp_app_start(app)==AXP_UI_OK);
  const axp_ui_handle_v1 token=first.button;
  const uint64_t initial=axp_app_trace(app);
  assert(axp_app_press(app,token)==AXP_UI_QUEUED);
  assert(axp_app_press(app,token)==AXP_UI_QUEUED);
  assert(!strcmp(first.text,"n=0"));
  assert(axp_app_pending_events(app)==2);
  assert(axp_app_drain(app)==AXP_UI_OK);
  assert(axp_app_revision(app)==3 && axp_app_state(app)==2);
  assert(!strcmp(first.text,"n=2") && first.commits==3);
  assert(axp_app_trace(app)!=initial && axp_app_stale_presses(app)==0);
  axp_app *app2=make(&other);
  assert(axp_app_start(app2)==AXP_UI_OK);
  assert(axp_app_press(app2,token)==AXP_UI_STALE);
  assert(axp_app_state(app2)==0 && axp_app_pending_events(app2)==0);
  end(app2);

  /* A click already enqueued cannot survive close, nor can a late callback. */
  assert(axp_app_press(app,token)==AXP_UI_QUEUED);
  assert(axp_app_pending_events(app)==1);
  assert(axp_app_close(app)==AXP_UI_OK);
  assert(axp_app_pending_events(app)==0);
  assert(axp_app_press(app,token)==AXP_UI_CLOSED_SCENE);
  assert(axp_app_drain(app)==AXP_UI_OK);
  assert(axp_app_state(app)==2 && axp_app_revision(app)==3);
  assert(axp_app_close(app)==AXP_UI_CLOSED_SCENE);
  axp_app_destroy(app);
}
int main(void) {
  test_prestart_injection();
  test_initializer_reentry();
  test_reducer_reentry();
  test_committed_callback_reentry();
  test_two_presses_then_close_and_stale_event();
  puts("ATTOXP_RUNTIME_GUEST_REENTRY_FENCED=PASS");
  puts("ATTOXP_HOST_TWO_PRESS_CLOSE_STALE_EVENT=PASS");
  puts("ATTOXP_OFFICIAL_ATTO_GUEST=NOT_EXECUTED");
  return 0;
}
