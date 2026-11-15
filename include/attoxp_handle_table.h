#ifndef ATTOXP_HANDLE_TABLE_H
#define ATTOXP_HANDLE_TABLE_H
/* HOST REFERENCE ONLY. No native UI adapter or guest ABI link is implied. */
#include "attoxp_mutex.h"
#include <stdint.h>
#define AXP_TABLE_CAPACITY 64u
#define AXP_CLOSED_SCENES 64u
#define AXP_PIN_CLAIMS 16u
#define AXP_NONCE_HISTORY 256u
#define AXP_TERMINATED_ACTORS 128u
typedef struct { uint64_t app, scene, actor; } axp_principal;
typedef struct { uint64_t nonce_hi, nonce_lo, generation; } axp_handle;
typedef enum {
  AXP_H_OK=0, AXP_H_INVALID=1, AXP_H_STALE=2, AXP_H_DENIED=3,
  AXP_H_QUOTA=4, AXP_H_COLLISION=5, AXP_H_BUSY=6, AXP_H_CLOSED=7
} axp_h_status;
typedef struct { axp_handle handle; uint64_t serial; } axp_pin_ticket;
typedef struct {
  axp_handle token;
  axp_principal owner;
  uint32_t kind;
  uint32_t pins;
  uint64_t next_pin_serial;
  uint64_t live_pin_serials[AXP_PIN_CLAIMS];
  int occupied;
  int live;
  int revoked;
  int actor_terminated; /* terminal actor fence; unlike one-handle revoke */
} axp_entry;
typedef struct { uint64_t app, scene; } axp_closed_scene;
typedef struct { uint64_t nonce_hi, nonce_lo; } axp_retired_identity;
typedef struct {
  axp_mutex mu;
  axp_entry slots[AXP_TABLE_CAPACITY];
  axp_closed_scene tombstones[AXP_CLOSED_SCENES];
  uint32_t closed_count;
  axp_retired_identity identities[AXP_NONCE_HISTORY];
  uint32_t identity_count;
  /* Actor revocation must work even before its first handle is issued. */
  axp_principal terminated_actors[AXP_TERMINATED_ACTORS];
  uint32_t terminated_count;
  int sealed;
} axp_handle_table;
/* IDs must be supplied by a trusted host CSPRNG, NEVER by guest input.
 * Entry creation never authorizes any OS capability by itself. */
axp_h_status axp_table_init(axp_handle_table *table);
axp_h_status axp_table_open(axp_handle_table *table, axp_principal owner,
                            uint32_t kind, uint64_t nonce_hi,
                            uint64_t nonce_lo, axp_handle *out);
axp_h_status axp_table_check(axp_handle_table *table, axp_principal owner,
                             uint32_t kind, axp_handle token);
axp_h_status axp_table_pin(axp_handle_table *table, axp_principal owner,
                           uint32_t kind, axp_handle token, axp_pin_ticket *out_pin);
axp_h_status axp_table_unpin(axp_handle_table *table, axp_pin_ticket pin);
/* Closing is terminal for an (app,scene) identity. Recreated scenes need new ID. */
/* Revoke a single handle synchronously, retaining its slot until scene close.
 * Existing pin tickets can settle; new pins/access are rejected. */
axp_h_status axp_table_revoke(axp_handle_table *table, axp_principal owner,
                              uint32_t kind, axp_handle token);
/* Trusted supervisor teardown: revoke all live handles for one actor without
 * retiring other actors' handles in the same scene. Pins can still settle.
 * Terminal fence is installed even when the actor has no issued handles.
 * First teardown returns OK; repeated teardown STALE, closed scenes CLOSED.
 * The bounded tombstone budget fails closed (AXP_H_QUOTA seals the table).
 * A fresh nonce cannot re-grant authority to that terminated actor. */
axp_h_status axp_table_revoke_actor(axp_handle_table *table, axp_principal owner);
axp_h_status axp_table_close_scene(axp_handle_table *table,
                                  uint64_t app, uint64_t scene);
axp_h_status axp_table_destroy(axp_handle_table *table);
#endif
