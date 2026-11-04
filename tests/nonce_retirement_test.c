#include "../include/attoxp_handle_table.h"
#include <assert.h>
#if defined(NDEBUG)
#error "Quota and retirement tests MUST execute assertions"
#endif
#include <stdint.h>
#include <stdio.h>

#if AXP_NONCE_HISTORY != 256u || AXP_CLOSED_SCENES != 64u
#error "Reevaluate this bounded exhaustion schedule when quotas change"
#endif

int main(void) {
  axp_handle_table table;
  assert(axp_table_init(&table)==AXP_H_OK);
  /* Exhaust each of 64 permanent closed-scene fences while using every
   * one of the 256 retired nonce identities. Open 4 slots per scene,
   * then close and reuse the freed slots with monotonically newer
   * generations. Old nonces must NEVER be reissued. */
  for(uint64_t scene=1;scene<=AXP_CLOSED_SCENES;scene++){
    axp_principal owner={1u,scene,7u};
    for(uint64_t serial=1;serial<=AXP_NONCE_HISTORY/AXP_CLOSED_SCENES;serial++){
      axp_handle issued={0};
      assert(axp_table_open(&table,owner,1u,scene,serial,&issued)==AXP_H_OK);
      assert(issued.generation!=0);
      assert(axp_table_check(&table,owner,1u,issued)==AXP_H_OK);
    }
    assert(axp_table_close_scene(&table,owner.app,owner.scene)==AXP_H_OK);
    assert(axp_table_close_scene(&table,owner.app,owner.scene)==AXP_H_CLOSED);
    assert(axp_table_open(&table,owner,1u,scene,55u,
                          &(axp_handle){0})==AXP_H_CLOSED);
  }
  assert(table.closed_count==AXP_CLOSED_SCENES);
  assert(table.identity_count==AXP_NONCE_HISTORY);
  const axp_principal fresh={1u,AXP_CLOSED_SCENES+1u,7u};
  axp_handle out={0};
  assert(axp_table_open(&table,fresh,1u,999u,888u,&out)==AXP_H_QUOTA);
  /* A previously issued nonce is rejected after retirement, and cannot
   * silently inherit a new actor's authority. */
  assert(axp_table_open(&table,fresh,1u,1u,1u,&out)==AXP_H_QUOTA);
  assert(axp_table_destroy(&table)==AXP_H_OK);
  puts("AXP_NONCE_HISTORY_AND_SCENE_RETIREMENT_EXHAUSTION_PASS");
  return 0;
}
