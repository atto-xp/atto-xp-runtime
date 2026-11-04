#include "../include/attoxp_ui_intent_queue.h"
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#if defined(NDEBUG)
#error "AttoXP security tests require assertions enabled"
#endif

typedef struct {
  axp_ui_intent_queue *queue;
  axp_handle_table *table;
  axp_ui_counter_intent output;
  axp_q_status status;
} wrong_thread_args;
static void *wrong_thread_take(void *arg) {
  wrong_thread_args *a=(wrong_thread_args *)arg;
  a->status=axp_q_take_candidate(a->queue,a->table,&a->output);
  return 0;
}
static axp_ui_counter_intent make_intent(axp_principal p,axp_handle h,
                                         uint64_t request,int32_t delta) {
  axp_ui_counter_intent x={0};
  x.owner=p;x.handle=h;x.kind=AXP_UI_INTENT_COUNTER_KIND;
  x.request_id=request;x.delta=delta;
  return x;
}
int main(void) {
  axp_handle_table table;
  axp_ui_intent_queue q;
  assert(axp_table_init(&table)==AXP_H_OK);
  assert(axp_q_init(&q)==AXP_Q_OK);
  const axp_principal owner={1,2,3},other={1,2,4},sibling={1,3,3};
  axp_handle h={0},h2={0};
  assert(axp_table_open(&table,owner,1,10,20,&h)==AXP_H_OK);
  axp_ui_counter_intent x=make_intent(owner,h,1,40);
  assert(axp_q_enqueue(&q,&table,x)==AXP_Q_OK);
  x.owner=other;
  assert(axp_q_enqueue(&q,&table,x)==AXP_Q_DENIED);
  x.owner=owner;x.kind=2;
  assert(axp_q_enqueue(&q,&table,x)==AXP_Q_INVALID);
  x.kind=1;x.handle.generation++;
  assert(axp_q_enqueue(&q,&table,x)==AXP_Q_STALE);
  x.handle=h;x.request_id=0;
  assert(axp_q_enqueue(&q,&table,x)==AXP_Q_INVALID);
  x.request_id=2;x.delta=1000001;
  assert(axp_q_enqueue(&q,&table,x)==AXP_Q_INVALID);
  /* Only data is transported. Worker cannot drain or run a UI callback. */
  wrong_thread_args worker={0};
  worker.queue=&q;
  worker.table=&table;
  worker.status=AXP_Q_OK;
  pthread_t thread;
  assert(!pthread_create(&thread,0,wrong_thread_take,&worker));
  assert(!pthread_join(thread,0));
  assert(worker.status==AXP_Q_WRONG_THREAD);
  axp_ui_counter_intent out={0};
  assert(axp_q_take_candidate(&q,&table,&out)==AXP_Q_OK);
  assert(out.delta==40 && out.request_id==1);
  assert(axp_q_take_candidate(&q,&table,&out)==AXP_Q_EMPTY);

  /* Ring-buffer wrap, bounded backpressure and FIFO. */
  for(uint32_t i=0;i<AXP_UI_INTENT_CAPACITY;i++) {
    x=make_intent(owner,h,i+2,1);
    assert(axp_q_enqueue(&q,&table,x)==AXP_Q_OK);
  }
  assert(axp_q_enqueue(&q,&table,x)==AXP_Q_FULL);
  for(uint32_t i=0;i<AXP_UI_INTENT_CAPACITY/2;i++) {
    assert(axp_q_take_candidate(&q,&table,&out)==AXP_Q_OK);
    assert(out.request_id==i+2);
  }
  for(uint32_t i=0;i<AXP_UI_INTENT_CAPACITY/2;i++) {
    x=make_intent(owner,h,100+i,2);
    assert(axp_q_enqueue(&q,&table,x)==AXP_Q_OK);
  }
  uint32_t removed=999;
  assert(axp_q_cancel_scene(&q,99,100,&removed)==AXP_Q_OK);
  assert(removed==0);
  assert(axp_q_cancel_scene(&q,owner.app,owner.scene,&removed)==AXP_Q_OK);
  assert(removed==AXP_UI_INTENT_CAPACITY);
  assert(axp_q_take_candidate(&q,&table,&out)==AXP_Q_EMPTY);

  /* Cancellation must not disturb a sibling scene's queued intent. */
  assert(axp_table_open(&table,sibling,1,30,40,&h2)==AXP_H_OK);
  assert(axp_q_enqueue(&q,&table,make_intent(owner,h,200,1))==AXP_Q_OK);
  assert(axp_q_enqueue(&q,&table,make_intent(sibling,h2,1,2))==AXP_Q_OK);
  assert(axp_q_enqueue(&q,&table,make_intent(owner,h,201,3))==AXP_Q_OK);
  assert(axp_q_cancel_scene(&q,owner.app,owner.scene,&removed)==AXP_Q_OK);
  assert(removed==2);
  assert(axp_q_take_candidate(&q,&table,&out)==AXP_Q_OK);
  assert(out.owner.scene==sibling.scene && out.delta==2);
  assert(axp_q_take_candidate(&q,&table,&out)==AXP_Q_EMPTY);

  /* Generation/lifetime is rechecked AFTER data was queued. Denials must
   * not overwrite the destination or attempt native UI mutation. */
  assert(axp_q_enqueue(&q,&table,make_intent(owner,h,202,4))==AXP_Q_OK);
  assert(axp_table_close_scene(&table,owner.app,owner.scene)==AXP_H_OK);
  out.request_id=777;
  assert(axp_q_take_candidate(&q,&table,&out)==AXP_Q_STALE);
  assert(out.request_id==777);
  assert(axp_q_enqueue(&q,&table,make_intent(owner,h,203,5))==AXP_Q_STALE);
  assert(axp_q_enqueue(&q,&table,make_intent(sibling,h2,2,6))==AXP_Q_OK);
  assert(axp_q_close(&q)==AXP_Q_OK);
  assert(axp_q_enqueue(&q,&table,make_intent(sibling,h2,3,8))==AXP_Q_CLOSED);
  assert(axp_q_take_candidate(&q,&table,&out)==AXP_Q_CLOSED);
  assert(axp_q_destroy(&q)==AXP_Q_OK);
  assert(axp_table_close_scene(&table,sibling.app,sibling.scene)==AXP_H_OK);
  assert(axp_table_destroy(&table)==AXP_H_OK);
  puts("host-only bounded actor-to-UI data transport: PASS");
  return 0;
}
