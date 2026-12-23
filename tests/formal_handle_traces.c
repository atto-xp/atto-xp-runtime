/* Bounded trace refinement against the REAL host handle table implementation.
 * Seven actions to depth five: 7^5 = 16,807 ordered traces.
 * This is not a native UI/AttoLang guest, adversarial sandbox or scheduler proof. */
#include "../include/attoxp_handle_table.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#if defined(NDEBUG)
#error "Formal trace checker requires assertions enabled"
#endif

enum { CHECK_OWNER, CHECK_FOREIGN, PIN, UNPIN, REVOKE, CLOSE_SCENE, REISSUE_NONCE, ACTIONS = 7 };
enum { DEPTH = 5, TRACE_COUNT = 16807 };

static void check_trace(unsigned encoded) {
  axp_handle_table table;
  const axp_principal owner = {1, 11, 7}, foreign = {1, 11, 8};
  const uint64_t nonce_hi = 1001, nonce_lo = 2002;
  axp_handle handle = {0};
  axp_pin_ticket claims[DEPTH]; /* Each ticket is assigned before use. */
  unsigned pins = 0;
  int live = 1, closed = 0;
  assert(axp_table_init(&table) == AXP_H_OK);
  assert(axp_table_open(&table, owner, 1, nonce_hi, nonce_lo, &handle) == AXP_H_OK);
  assert(handle.generation > 0);

  for (unsigned step = 0; step < DEPTH; ++step) {
    const unsigned action = encoded % ACTIONS;
    encoded /= ACTIONS;
    axp_h_status status;
    switch (action) {
      case CHECK_OWNER:
        assert(axp_table_check(&table, owner, 1, handle) ==
               (live ? AXP_H_OK : AXP_H_STALE));
        break;
      case CHECK_FOREIGN:
        assert(axp_table_check(&table, foreign, 1, handle) ==
               (live ? AXP_H_DENIED : AXP_H_STALE));
        break;
      case PIN: {
        axp_pin_ticket claim = {0};
        status = axp_table_pin(&table, owner, 1, handle, &claim);
        assert(status == (live ? AXP_H_OK : AXP_H_STALE));
        if (live) {
          assert(pins < DEPTH);
          assert(claim.serial != 0);
          claims[pins++] = claim;
        }
        break;
      }
      case UNPIN:
        if (pins) {
          axp_pin_ticket claim = claims[--pins];
          assert(axp_table_unpin(&table, claim) == AXP_H_OK);
          assert(axp_table_unpin(&table, claim) == AXP_H_STALE);
        } else {
          axp_pin_ticket never_issued = {handle, UINT64_MAX};
          assert(axp_table_unpin(&table, never_issued) == AXP_H_STALE);
        }
        break;
      case REVOKE:
        status = axp_table_revoke(&table, owner, 1, handle);
        assert(status == (live ? AXP_H_OK : AXP_H_STALE));
        live = 0;
        break;
      case CLOSE_SCENE:
        status = axp_table_close_scene(&table, owner.app, owner.scene);
        assert(status == (closed ? AXP_H_CLOSED : AXP_H_OK));
        closed = 1;
        live = 0;
        break;
      case REISSUE_NONCE: {
        axp_handle ignored = {0};
        status = axp_table_open(&table, owner, 1, nonce_hi, nonce_lo, &ignored);
        assert(status == (closed ? AXP_H_CLOSED : AXP_H_COLLISION));
        break;
      }
      default:
        assert(0 && "invalid action");
    }
    /* Check invariant AFTER each atomic API step, not only on final states. */
    assert(axp_table_check(&table, owner, 1, handle) ==
           (live ? AXP_H_OK : AXP_H_STALE));
    assert(axp_table_check(&table, foreign, 1, handle) ==
           (live ? AXP_H_DENIED : AXP_H_STALE));
    unsigned observed_pins = 0;
    for (unsigned i = 0; i < AXP_TABLE_CAPACITY; ++i)
      observed_pins += table.slots[i].pins;
    assert(observed_pins == pins);
    if (closed) {
      axp_handle ignored = {0};
      assert(axp_table_open(&table, owner, 1, nonce_hi + 1, nonce_lo,
                            &ignored) == AXP_H_CLOSED);
    }
  }

  if (!closed) assert(axp_table_close_scene(&table, owner.app, owner.scene) == AXP_H_OK);
  while (pins) {
    axp_pin_ticket claim = claims[--pins];
    assert(axp_table_unpin(&table, claim) == AXP_H_OK);
    assert(axp_table_unpin(&table, claim) == AXP_H_STALE);
  }
  assert(axp_table_destroy(&table) == AXP_H_OK);
}

int main(void) {
  for (unsigned n = 0; n < TRACE_COUNT; ++n) check_trace(n);
  puts("PASS: 16807 depth-5 host handle-table traces; not UI/device/AttoLang evidence");
  return 0;
}
