#ifndef ATTOXP_UI_INTENT_QUEUE_H
#define ATTOXP_UI_INTENT_QUEUE_H
/*
 * M0 HOST-ONLY bounded data transport, not an AttoLang guest ABI.
 * The host must supply an independently authenticated principal. Never expose
 * owner, kind, handle, or this queue's pointer to untrusted guest calls.
 * Pop returns a CANDIDATE: the platform adapter MUST recheck owner, live
 * generation, actor grant, permission, scene revision and UI thread immediately
 * before making a native UI mutation. Never transport callbacks or pointers.
 */
#include "attoxp_handle_table.h"
#include <pthread.h>
#include <stdint.h>

#define AXP_UI_INTENT_CAPACITY 16u
#define AXP_UI_INTENT_COUNTER_KIND 1u
#define AXP_UI_INTENT_MAX_ABS_DELTA 1000000

typedef enum {
  AXP_Q_OK=0, AXP_Q_INVALID=1, AXP_Q_DENIED=2,
  AXP_Q_STALE=3, AXP_Q_FULL=4, AXP_Q_EMPTY=5,
  AXP_Q_CLOSED=6, AXP_Q_WRONG_THREAD=7, AXP_Q_BUSY=8
} axp_q_status;

typedef struct {
  axp_principal owner;
  axp_handle handle;
  uint32_t kind;
  uint64_t request_id;
  int32_t delta;
} axp_ui_counter_intent;

typedef struct {
  pthread_mutex_t mu;
  pthread_t ui_thread;
  axp_ui_counter_intent items[AXP_UI_INTENT_CAPACITY];
  uint32_t head;
  uint32_t count;
  int closed;
} axp_ui_intent_queue;

/* Call init/close/destroy on the designated native UI thread. */
axp_q_status axp_q_init(axp_ui_intent_queue *queue);
axp_q_status axp_q_enqueue(axp_ui_intent_queue *queue,
                            axp_handle_table *table,
                            axp_ui_counter_intent intent);
/* Drops stale candidates while returning STALE. Does not perform UI work. */
axp_q_status axp_q_take_candidate(axp_ui_intent_queue *queue,
                                   axp_handle_table *table,
                                   axp_ui_counter_intent *out);
/* Idempotent cancellation of all pending data for an app/scene. */
axp_q_status axp_q_cancel_scene(axp_ui_intent_queue *queue,
                                 uint64_t app, uint64_t scene,
                                 uint32_t *removed);
axp_q_status axp_q_close(axp_ui_intent_queue *queue);
axp_q_status axp_q_destroy(axp_ui_intent_queue *queue);
#endif
