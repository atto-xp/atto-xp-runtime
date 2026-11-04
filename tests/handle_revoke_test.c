#include "../include/attoxp_handle_table.h"
#include <assert.h>
#if defined(NDEBUG)
#error "AttoXP security tests require active assertions; compile with -UNDEBUG"
#endif
#include <stdio.h>
int main(void) {
  axp_handle_table t;
  assert(axp_table_init(&t)==AXP_H_OK);
  axp_principal owner={101,202,303}, other={101,202,304};
  axp_handle h={0};
  assert(axp_table_open(&t,owner,7,15,25,&h)==AXP_H_OK);
  axp_pin_ticket ticket={0};
  assert(axp_table_pin(&t,owner,7,h,&ticket)==AXP_H_OK);
  assert(axp_table_revoke(&t,other,7,h)==AXP_H_DENIED);
  assert(axp_table_check(&t,owner,7,h)==AXP_H_OK);
  assert(axp_table_revoke(&t,owner,7,h)==AXP_H_OK);
  assert(axp_table_revoke(&t,owner,7,h)==AXP_H_STALE);
  assert(axp_table_pin(&t,owner,7,h,&ticket)==AXP_H_STALE);
  assert(axp_table_check(&t,owner,7,h)==AXP_H_STALE);
  assert(axp_table_unpin(&t,ticket)==AXP_H_OK);
  assert(axp_table_unpin(&t,ticket)==AXP_H_STALE);
  assert(axp_table_open(&t,owner,7,15,25,&(axp_handle){0})==AXP_H_COLLISION);
  assert(axp_table_close_scene(&t,owner.app,owner.scene)==AXP_H_OK);
  assert(axp_table_open(&t,owner,7,16,26,&(axp_handle){0})==AXP_H_CLOSED);
  assert(axp_table_destroy(&t)==AXP_H_OK);
  puts("native handle-level revocation: PASS");
  return 0;
}
