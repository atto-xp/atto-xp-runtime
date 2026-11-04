#include "../include/attoxp_ui_intent_queue.h"
#include <string.h>

static int owner_valid(axp_principal p) {
  return p.app != 0 && p.scene != 0 && p.actor != 0;
}
static int ui_thread(const axp_ui_intent_queue *q) {
  return pthread_equal(pthread_self(), q->ui_thread) != 0;
}
static axp_q_status from_handle(axp_h_status status) {
  switch (status) {
    case AXP_H_OK: return AXP_Q_OK;
    case AXP_H_INVALID: return AXP_Q_INVALID;
    case AXP_H_DENIED: return AXP_Q_DENIED;
    case AXP_H_CLOSED:
    case AXP_H_STALE: return AXP_Q_STALE;
    default: return AXP_Q_BUSY;
  }
}
axp_q_status axp_q_init(axp_ui_intent_queue *q) {
  if (!q) return AXP_Q_INVALID;
  memset(q,0,sizeof(*q));
  if (pthread_mutex_init(&q->mu,0)) return AXP_Q_BUSY;
  q->ui_thread=pthread_self();
  return AXP_Q_OK;
}
axp_q_status axp_q_enqueue(axp_ui_intent_queue *q,axp_handle_table *table,
                            axp_ui_counter_intent intent) {
  if (!q || !table || !owner_valid(intent.owner) ||
      intent.kind!=AXP_UI_INTENT_COUNTER_KIND || !intent.request_id ||
      intent.delta < -AXP_UI_INTENT_MAX_ABS_DELTA ||
      intent.delta > AXP_UI_INTENT_MAX_ABS_DELTA)
    return AXP_Q_INVALID;
  /*
   * The first lookup rejects stale/forged handle claims before queueing.
   * This is NOT a lasting authority grant: take and final UI commit recheck.
   * No queue lock is held while taking the handle table lock.
   */
  const axp_q_status admission=from_handle(axp_table_check(
    table,intent.owner,intent.kind,intent.handle));
  if (admission!=AXP_Q_OK) return admission;
  pthread_mutex_lock(&q->mu);
  if(q->closed) {
    pthread_mutex_unlock(&q->mu); return AXP_Q_CLOSED;
  }
  if(q->count==AXP_UI_INTENT_CAPACITY) {
    pthread_mutex_unlock(&q->mu); return AXP_Q_FULL;
  }
  const uint32_t tail=(q->head+q->count)%AXP_UI_INTENT_CAPACITY;
  q->items[tail]=intent;
  q->count++;
  pthread_mutex_unlock(&q->mu);
  return AXP_Q_OK;
}
axp_q_status axp_q_take_candidate(axp_ui_intent_queue *q,
                                   axp_handle_table *table,
                                   axp_ui_counter_intent *out) {
  if(!q || !table || !out) return AXP_Q_INVALID;
  if(!ui_thread(q)) return AXP_Q_WRONG_THREAD;
  pthread_mutex_lock(&q->mu);
  if(q->closed) {
    pthread_mutex_unlock(&q->mu); return AXP_Q_CLOSED;
  }
  if(!q->count) {
    pthread_mutex_unlock(&q->mu); return AXP_Q_EMPTY;
  }
  axp_ui_counter_intent item=q->items[q->head];
  memset(&q->items[q->head],0,sizeof(item));
  q->head=(q->head+1)%AXP_UI_INTENT_CAPACITY;
  q->count--;
  pthread_mutex_unlock(&q->mu);
  const axp_q_status fresh=from_handle(axp_table_check(
    table,item.owner,item.kind,item.handle));
  if(fresh!=AXP_Q_OK) return fresh; /* caller's out untouched on denial */
  *out=item; /* advisory only; final commit must still revalidate */
  return AXP_Q_OK;
}
axp_q_status axp_q_cancel_scene(axp_ui_intent_queue *q,
                                 uint64_t app,uint64_t scene,
                                 uint32_t *removed) {
  if(!q || !app || !scene || !removed) return AXP_Q_INVALID;
  pthread_mutex_lock(&q->mu);
  if(q->closed) {
    pthread_mutex_unlock(&q->mu); return AXP_Q_CLOSED;
  }
  /* Fixed-size stable compaction, retaining FIFO of all surviving intents. */
  axp_ui_counter_intent kept[AXP_UI_INTENT_CAPACITY];
  uint32_t size=0;
  for(uint32_t i=0;i<q->count;i++){
    const axp_ui_counter_intent item=
      q->items[(q->head+i)%AXP_UI_INTENT_CAPACITY];
    if(item.owner.app!=app || item.owner.scene!=scene) kept[size++]=item;
  }
  const uint32_t dropped=q->count-size;
  memset(q->items,0,sizeof(q->items));
  for(uint32_t i=0;i<size;i++)q->items[i]=kept[i];
  q->head=0;
  q->count=size;
  *removed=dropped;
  pthread_mutex_unlock(&q->mu);
  return AXP_Q_OK;
}
axp_q_status axp_q_close(axp_ui_intent_queue *q) {
  if(!q) return AXP_Q_INVALID;
  if(!ui_thread(q)) return AXP_Q_WRONG_THREAD;
  pthread_mutex_lock(&q->mu);
  q->closed=1;
  q->head=0;
  q->count=0;
  memset(q->items,0,sizeof(q->items));
  pthread_mutex_unlock(&q->mu);
  return AXP_Q_OK;
}
axp_q_status axp_q_destroy(axp_ui_intent_queue *q) {
  if(!q) return AXP_Q_INVALID;
  if(!ui_thread(q)) return AXP_Q_WRONG_THREAD;
  /* Trusted host must quiesce and join ALL producer threads before destroy. */
  pthread_mutex_lock(&q->mu);
  const int closed=q->closed;
  pthread_mutex_unlock(&q->mu);
  if(!closed) return AXP_Q_BUSY;
  return pthread_mutex_destroy(&q->mu)==0?AXP_Q_OK:AXP_Q_BUSY;
}
