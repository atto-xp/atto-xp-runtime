/* Adversarial v2 ticket lifetime tests against actual production app code.
 * We reuse the hostile scalar C guest and recording adapter from the
 * production-native lifecycle test. This is NOT compiler-backed .atto proof.
 */
#define main existing_host_reentry_main
#include "reentrant_guest_lifecycle_test.c"
#undef main
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { MAX_TEST_POSTS = 64, PRODUCERS = 4, POSTS_EACH = 10 };
typedef struct {
  view_record recorder;
  pthread_t ui;
  pthread_mutex_t mu;
  axp_dispatch_ticket *scheduled[MAX_TEST_POSTS];
  unsigned posted;
  unsigned legacy_posts;
} ticket_host;

static int check_ui(void *ctx) {
  return pthread_equal(pthread_self(), ((ticket_host *)ctx)->ui) != 0;
}
static void post_legacy(void *ctx, axp_app *app) {
  (void)app;
  ((ticket_host *)ctx)->legacy_posts++;
}
static void post_ticket(void *ctx, axp_dispatch_ticket *ticket) {
  ticket_host *h = ctx;
  assert(pthread_mutex_lock(&h->mu) == 0);
  assert(h->posted < MAX_TEST_POSTS);
  h->scheduled[h->posted++] = ticket; /* accepts strong ownership */
  assert(pthread_mutex_unlock(&h->mu) == 0);
}
static axp_ui_result cnode(void *ctx,uint32_t id,uint32_t kind,
                           uint32_t parent,const char *value,
                           const axp_ui_handle_v1 *token) {
  return create(&((ticket_host *)ctx)->recorder,id,kind,parent,value,token);
}
static axp_ui_result stext(void *ctx,uint32_t id,const char *value) {
  return set_text(&((ticket_host *)ctx)->recorder,id,value);
}
static axp_ui_result rnode(void *ctx,uint32_t id) {
  return remove_node(&((ticket_host *)ctx)->recorder,id);
}
static void cdone(void *ctx,uint64_t revision) {
  committed(&((ticket_host *)ctx)->recorder,revision);
}
static void qdone(void *ctx,axp_ui_result why) {
  quarantined(&((ticket_host *)ctx)->recorder,why);
}
static void init_host(ticket_host *h) {
  memset(h,0,sizeof *h);
  h->ui = pthread_self();
  assert(pthread_mutex_init(&h->mu,NULL) == 0);
  probe.mode=PROBE_NONE;
}
static void drop_host(ticket_host *h) {
  assert(pthread_mutex_destroy(&h->mu) == 0);
}
static axp_adapter_v2 mk_adapter(ticket_host *h) {
  axp_adapter_v2 a;
  memset(&a,0,sizeof a);
  a.base.struct_size = sizeof a;
  a.base.ctx = h;
  a.base.is_ui_thread = check_ui;
  a.base.post_drain = NULL; /* v2 never permits raw-pointer legacy scheduling */
  a.base.create_node = cnode;
  a.base.set_text = stext;
  a.base.remove_node = rnode;
  a.base.committed = cdone;
  a.base.quarantined = qdone;
  a.post_drain_ticket = post_ticket;
  return a;
}
static axp_app *mk_app(ticket_host *h) {
  axp_adapter_v2 a=mk_adapter(h);
  axp_app *app=NULL;
  assert(axp_app_create(&GUEST,&a.base,&app)==AXP_UI_OK && app);
  return app;
}
typedef struct { axp_app *app; axp_ui_handle_v1 token; } producer;
static void *produce(void *p) {
  producer *args = p;
  for (unsigned i=0;i<POSTS_EACH;i++)
    assert(axp_app_press(args->app,args->token)==AXP_UI_QUEUED);
  return NULL;
}
typedef struct { axp_dispatch_ticket *ticket; axp_ui_result result; } wrong;
static void *wrong_thread_settle(void *p) {
  wrong *ctx=p;
  ctx->result=axp_dispatch_settle(ctx->ticket);
  return NULL;
}
typedef struct { axp_dispatch_ticket **tickets; unsigned first,last; } release_range;
static void *release_background(void *p) {
  release_range *r=p;
  for(unsigned i=r->first;i<r->last;i++)
    axp_dispatch_cancel(r->tickets[i]);
  return NULL;
}
static void test_deferred_close_then_settle(void) {
  ticket_host host;init_host(&host);
  axp_app *a=mk_app(&host);
  assert(axp_app_start(a)==AXP_UI_OK);
  assert(!strcmp(host.recorder.text,"n=0"));
  assert(axp_app_press(a,host.recorder.button)==AXP_UI_QUEUED);
  assert(host.posted==1 && axp_app_pending_dispatches(a)==1);
  const axp_ui_handle_v1 token=host.recorder.button;
  assert(axp_app_close(a)==AXP_UI_OK);
  assert(axp_app_pending_events(a)==0);
  assert(axp_app_press(a,token)==AXP_UI_CLOSED_SCENE);
  axp_app_destroy(a); /* owner gives up pointer while ticket pins allocation */
  assert(axp_dispatch_settle(host.scheduled[0])==AXP_UI_CLOSED_SCENE);
  /* app has been reclaimed: DO NOT dereference it. */
  assert(host.recorder.commits==1 && !strcmp(host.recorder.text,"n=0"));
  drop_host(&host);
}
static void test_wrong_thread_keeps_claim(void) {
  ticket_host host;init_host(&host);
  axp_app *a=mk_app(&host);
  assert(axp_app_start(a)==AXP_UI_OK);
  assert(axp_app_press(a,host.recorder.button)==AXP_UI_QUEUED);
  assert(axp_app_pending_dispatches(a)==1);
  wrong w={host.scheduled[0],AXP_UI_OK};
  pthread_t thread;
  assert(pthread_create(&thread,NULL,wrong_thread_settle,&w)==0);
  assert(pthread_join(thread,NULL)==0);
  assert(w.result==AXP_UI_WRONG_THREAD);
  assert(axp_app_pending_dispatches(a)==1);
  assert(axp_dispatch_settle(w.ticket)==AXP_UI_OK);
  assert(axp_app_state(a)==1 && axp_app_pending_dispatches(a)==0);
  assert(!strcmp(host.recorder.text,"n=1"));
  assert(axp_app_close(a)==AXP_UI_OK);
  axp_app_destroy(a);
  drop_host(&host);
}
static void test_parallel_posts_then_cancel_after_destroy(void) {
  ticket_host host;init_host(&host);
  axp_app *a=mk_app(&host);
  assert(axp_app_start(a)==AXP_UI_OK);
  producer p={a,host.recorder.button};
  pthread_t producers[PRODUCERS];
  for (unsigned i=0;i<PRODUCERS;i++)
    assert(pthread_create(&producers[i],NULL,produce,&p)==0);
  for (unsigned i=0;i<PRODUCERS;i++)
    assert(pthread_join(producers[i],NULL)==0);
  assert(host.posted==PRODUCERS*POSTS_EACH);
  assert(axp_app_pending_dispatches(a)==host.posted);
  assert(axp_app_pending_events(a)==host.posted);
  assert(host.recorder.commits==1);
  assert(axp_app_close(a)==AXP_UI_OK);
  assert(axp_app_pending_events(a)==0);
  axp_app_destroy(a);
  /* Cross-thread ticket cancellation must eventually reclaim app only
   * after the last strong claim has been dropped. */
  release_range ranges[PRODUCERS];
  pthread_t releasers[PRODUCERS];
  for (unsigned i=0;i<PRODUCERS;i++) {
    ranges[i]=(release_range){host.scheduled,i*POSTS_EACH,(i+1)*POSTS_EACH};
    assert(pthread_create(&releasers[i],NULL,release_background,&ranges[i])==0);
  }
  for (unsigned i=0;i<PRODUCERS;i++)
    assert(pthread_join(releasers[i],NULL)==0);
  assert(host.recorder.commits==1);
  assert(!strcmp(host.recorder.text,"n=0"));
  drop_host(&host);
}
static void test_v1_binary_compatibility(void) {
  ticket_host host;init_host(&host);
  axp_adapter_v2 v2=mk_adapter(&host);
  axp_adapter_v1 a=v2.base;
  a.struct_size=sizeof a;
  a.post_drain=post_legacy;
  axp_app *app=NULL;
  assert(axp_app_create(&GUEST,&a,&app)==AXP_UI_OK);
  assert(axp_app_start(app)==AXP_UI_OK);
  assert(axp_app_press(app,host.recorder.button)==AXP_UI_QUEUED);
  assert(host.legacy_posts==1 && axp_app_pending_dispatches(app)==0);
  assert(axp_app_drain(app)==AXP_UI_OK);
  assert(!strcmp(host.recorder.text,"n=1"));
  assert(axp_app_close(app)==AXP_UI_OK);
  axp_app_destroy(app);
  drop_host(&host);
}
static void test_reject_null_v2_post(void) {
  ticket_host host;init_host(&host);
  axp_adapter_v2 a=mk_adapter(&host);
  a.post_drain_ticket=NULL;
  axp_app *app=NULL;
  assert(axp_app_create(&GUEST,&a.base,&app)==AXP_UI_BAD_ARGUMENT);
  assert(app==NULL);
  drop_host(&host);
}
int main(void) {
  test_reject_null_v2_post();
  test_v1_binary_compatibility();
  test_wrong_thread_keeps_claim();
  test_deferred_close_then_settle();
  test_parallel_posts_then_cancel_after_destroy();
  puts("ATTOXP_V2_DISPATCH_LIFETIME_ASYNC_CLOSE_DESTROY=PASS");
  puts("ATTOXP_V2_DISPATCH_LIFETIME_PARALLEL_CANCEL=PASS");
  puts("ATTOXP_V1_POST_DRAIN_CALLER_QUIESCENCE_REQUIRED");
  puts("ATTOXP_COMPILER_PRODUCED_GUEST=NOT_EXECUTED");
  return 0;
}
