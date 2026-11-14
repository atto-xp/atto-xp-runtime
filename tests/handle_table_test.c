#include "../include/attoxp_handle_table.h"
#include <assert.h>
#if defined(NDEBUG)
#error "AttoXP security tests require active assertions; compile with -UNDEBUG"
#endif
#include <stdio.h>
#include <pthread.h>
static void *concurrent_check(void *ctx) {
  axp_handle_table *t=(axp_handle_table *)ctx;
  axp_principal owner={2,11,7};
  for (int i=0;i<10000;i++) {
    /* Deliberately invalid token: concurrent lookups must remain safe. */
    axp_handle fake={88,99,1};
    assert(axp_table_check(t,owner,1,fake)==AXP_H_STALE);
  }
  return 0;
}
int main(void) {
  axp_handle_table t;
  assert(axp_table_init(&t)==AXP_H_OK);
  const axp_principal a={2,11,7}, other={2,11,8};
  axp_handle h={0};
  assert(axp_table_open(&t,a,1,88,99,&h)==AXP_H_OK);
  assert(h.generation==1);
  assert(axp_table_check(&t,a,1,h)==AXP_H_OK);
  assert(axp_table_check(&t,other,1,h)==AXP_H_DENIED);
  assert(axp_table_check(&t,a,2,h)==AXP_H_DENIED);
  assert(axp_table_open(&t,a,1,88,99,&(axp_handle){0})==AXP_H_COLLISION);
  axp_pin_ticket claim1={0}, claim2={0};
  assert(axp_table_destroy(&t)==AXP_H_BUSY);
  assert(axp_table_pin(&t,a,1,h,&claim1)==AXP_H_OK);
  assert(axp_table_pin(&t,a,1,h,&claim2)==AXP_H_OK);
  assert(claim1.serial != claim2.serial);
  axp_pin_ticket forged=claim1; forged.serial=999;
  assert(axp_table_unpin(&t,forged)==AXP_H_STALE);
  assert(axp_table_destroy(&t)==AXP_H_BUSY);
  const uint32_t original_closed=t.closed_count;
  for (uint32_t i=0; i<AXP_CLOSED_SCENES+10u; ++i) {
    assert(axp_table_close_scene(&t,7,1000u+i)==AXP_H_STALE);
  }
  assert(t.closed_count==original_closed);
  assert(axp_table_close_scene(&t,2,11)==AXP_H_OK);
  assert(t.closed_count==original_closed+1u);
  assert(axp_table_check(&t,a,1,h)==AXP_H_STALE);
  assert(axp_table_open(&t,a,1,55,66,&(axp_handle){0})==AXP_H_CLOSED);
  assert(axp_table_unpin(&t,claim1)==AXP_H_OK);
  assert(axp_table_unpin(&t,claim1)==AXP_H_STALE);
  assert(axp_table_unpin(&t,claim2)==AXP_H_OK);
  assert(axp_table_unpin(&t,claim2)==AXP_H_STALE);
  axp_principal next={2,12,7};
  axp_handle next_h={0};
  /* Closing cannot permit re-issuing a previous 128-bit identity. */
  assert(axp_table_open(&t,next,1,88,99,&next_h)==AXP_H_COLLISION);
  assert(axp_table_open(&t,next,1,88,100,&next_h)==AXP_H_OK);
  assert(next_h.generation>h.generation);
  assert(axp_table_check(&t,a,1,h)==AXP_H_STALE);
  assert(axp_table_check(&t,next,1,next_h)==AXP_H_OK);
  /* Pin capacity must be bounded and each claim must settle once. */
  axp_pin_ticket tickets[AXP_PIN_CLAIMS]={0};
  for (unsigned i=0; i<AXP_PIN_CLAIMS; ++i)
    assert(axp_table_pin(&t,next,1,next_h,&tickets[i])==AXP_H_OK);
  axp_pin_ticket overflow={0};
  assert(axp_table_pin(&t,next,1,next_h,&overflow)==AXP_H_QUOTA);
  for (unsigned i=0; i<AXP_PIN_CLAIMS; ++i) {
    assert(axp_table_unpin(&t,tickets[i])==AXP_H_OK);
    assert(axp_table_unpin(&t,tickets[i])==AXP_H_STALE);
  }
  pthread_t threads[2];
  assert(!pthread_create(&threads[0],0,concurrent_check,&t));
  assert(!pthread_create(&threads[1],0,concurrent_check,&t));
  assert(!pthread_join(threads[0],0));
  assert(!pthread_join(threads[1],0));
  /* A one-handle revocation must synchronously fence new access/pins,
   * without breaking completion of an already authorized in-flight pin. */
  assert(axp_table_revoke(&t,other,1,next_h)==AXP_H_DENIED);
  assert(axp_table_check(&t,next,1,next_h)==AXP_H_OK);
  axp_pin_ticket in_flight={0}, denied_pin={0};
  assert(axp_table_pin(&t,next,1,next_h,&in_flight)==AXP_H_OK);
  assert(axp_table_revoke(&t,next,1,next_h)==AXP_H_OK);
  assert(axp_table_revoke(&t,next,1,next_h)==AXP_H_STALE);
  assert(axp_table_check(&t,next,1,next_h)==AXP_H_STALE);
  assert(axp_table_pin(&t,next,1,next_h,&denied_pin)==AXP_H_STALE);
  assert(axp_table_unpin(&t,in_flight)==AXP_H_OK);
  assert(axp_table_unpin(&t,in_flight)==AXP_H_STALE);
  assert(axp_table_destroy(&t)==AXP_H_BUSY);
  /* Actor termination must not revoke unrelated actors sharing a scene. */
  const axp_principal actor_a={2,12,8}, actor_b={2,12,9};
  axp_handle a_handle={0}, b_handle={0};
  assert(axp_table_open(&t,actor_a,1,88,101,&a_handle)==AXP_H_OK);
  assert(axp_table_open(&t,actor_b,1,88,102,&b_handle)==AXP_H_OK);
  axp_pin_ticket outstanding={0};
  assert(axp_table_pin(&t,actor_a,1,a_handle,&outstanding)==AXP_H_OK);
  assert(axp_table_revoke_actor(&t,actor_a)==AXP_H_OK);
  assert(axp_table_check(&t,actor_a,1,a_handle)==AXP_H_STALE);
  assert(axp_table_revoke_actor(&t,actor_a)==AXP_H_STALE);
  assert(axp_table_check(&t,actor_b,1,b_handle)==AXP_H_OK);
  assert(axp_table_unpin(&t,outstanding)==AXP_H_OK);
  assert(axp_table_unpin(&t,outstanding)==AXP_H_STALE);
  assert(axp_table_close_scene(&t,2,12)==AXP_H_OK);
  assert(axp_table_destroy(&t)==AXP_H_OK);
  puts("handle-table host reference: PASS (not native UI or guest)");
  return 0;
}
