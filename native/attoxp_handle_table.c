#include "../include/attoxp_handle_table.h"
#include <limits.h>
#include <string.h>
static int principal_valid(axp_principal p) {
  return p.app != 0 && p.scene != 0 && p.actor != 0;
}
static int same_handle(axp_handle a, axp_handle b) {
  return a.nonce_hi == b.nonce_hi && a.nonce_lo == b.nonce_lo &&
    a.generation == b.generation;
}
static int is_closed(const axp_handle_table *t, uint64_t app, uint64_t scene) {
  for (uint32_t i=0; i<t->closed_count; ++i) {
    if (t->tombstones[i].app == app && t->tombstones[i].scene == scene)
      return 1;
  }
  return 0;
}
/* Supervisor termination is permanent within the scene even if an actor
 * never received a handle. Under the table lock, registry admission and
 * handle retirement form one linearizable operation. */
static int is_actor_terminated(const axp_handle_table *t, axp_principal owner) {
  for (uint32_t i=0; i<t->terminated_count; ++i) {
    const axp_principal *p = &t->terminated_actors[i];
    if (p->app == owner.app && p->scene == owner.scene &&
        p->actor == owner.actor)
      return 1;
  }
  return 0;
}
static axp_entry *find_slot(axp_handle_table *t, axp_handle token) {
  for (uint32_t i=0; i<AXP_TABLE_CAPACITY; ++i) {
    axp_entry *e = &t->slots[i];
    if (e->occupied && same_handle(e->token, token)) return e;
  }
  return 0;
}
static axp_h_status check_locked(axp_handle_table *t, axp_principal owner,
                                  uint32_t kind, axp_handle token) {
  if (t->sealed) return AXP_H_CLOSED;
  if (!principal_valid(owner) || kind == 0) return AXP_H_INVALID;
  axp_entry *e = find_slot(t, token);
  if (!e || !e->live) return AXP_H_STALE;
  if (e->kind != kind || e->owner.app != owner.app ||
      e->owner.scene != owner.scene || e->owner.actor != owner.actor)
    return AXP_H_DENIED;
  return AXP_H_OK;
}
axp_h_status axp_table_init(axp_handle_table *t) {
  if (!t) return AXP_H_INVALID;
  memset(t, 0, sizeof(*t));
  return axp_mutex_init(&t->mu) == 0 ? AXP_H_OK : AXP_H_BUSY;
}
axp_h_status axp_table_open(axp_handle_table *t, axp_principal owner,
                            uint32_t kind, uint64_t hi, uint64_t lo,
                            axp_handle *out) {
  if (!t || !out || !principal_valid(owner) || !kind || (!hi && !lo))
    return AXP_H_INVALID;
  axp_mutex_lock(&t->mu);
  if (t->sealed || is_closed(t, owner.app, owner.scene) ||
      is_actor_terminated(t, owner)) {
    axp_mutex_unlock(&t->mu); return AXP_H_CLOSED;
  }
  /* Check EVERY issued nonce, not only active slots. A reused retired
   * identity could otherwise acquire another actor's stale authority. */
  if (t->identity_count == AXP_NONCE_HISTORY) {
    axp_mutex_unlock(&t->mu); return AXP_H_QUOTA;
  }
  for (uint32_t i=0; i<t->identity_count; ++i) {
    if (t->identities[i].nonce_hi == hi &&
        t->identities[i].nonce_lo == lo) {
      axp_mutex_unlock(&t->mu); return AXP_H_COLLISION;
    }
  }
  axp_entry *free_entry=0;
  for (uint32_t i=0; i<AXP_TABLE_CAPACITY; ++i) {
    axp_entry *e=&t->slots[i];
    if (e->occupied && e->token.nonce_hi == hi && e->token.nonce_lo == lo) {
      axp_mutex_unlock(&t->mu); return AXP_H_COLLISION;
    }
    if (!e->occupied && e->token.generation < UINT64_MAX && !free_entry)
      free_entry=e;
  }
  if (!free_entry) { axp_mutex_unlock(&t->mu); return AXP_H_QUOTA; }
  const uint64_t new_generation=free_entry->token.generation + 1;
  free_entry->token=(axp_handle){hi,lo,new_generation};
  free_entry->owner=owner;
  free_entry->kind=kind;
  free_entry->pins=0;
  free_entry->next_pin_serial=1;
  memset(free_entry->live_pin_serials,0,sizeof(free_entry->live_pin_serials));
  free_entry->occupied=1;
  free_entry->live=1;
  free_entry->revoked=0;
  free_entry->actor_terminated=0;
  t->identities[t->identity_count++]=(axp_retired_identity){hi,lo};
  *out=free_entry->token;
  axp_mutex_unlock(&t->mu);
  return AXP_H_OK;
}
axp_h_status axp_table_check(axp_handle_table *t, axp_principal owner,
                             uint32_t kind, axp_handle token) {
  if (!t) return AXP_H_INVALID;
  axp_mutex_lock(&t->mu);
  const axp_h_status s=check_locked(t,owner,kind,token);
  axp_mutex_unlock(&t->mu); return s;
}
axp_h_status axp_table_pin(axp_handle_table *t, axp_principal owner,
                           uint32_t kind, axp_handle token,
                           axp_pin_ticket *out_pin) {
  if (!t || !out_pin) return AXP_H_INVALID;
  axp_mutex_lock(&t->mu);
  axp_h_status s=check_locked(t,owner,kind,token);
  if (s == AXP_H_OK) {
    axp_entry *e=find_slot(t,token);
    if (e->pins >= AXP_PIN_CLAIMS || e->next_pin_serial == UINT64_MAX) {
      s=AXP_H_QUOTA;
    } else {
      uint32_t slot=0;
      while (slot<AXP_PIN_CLAIMS && e->live_pin_serials[slot]!=0) slot++;
      if (slot==AXP_PIN_CLAIMS) s=AXP_H_QUOTA;
      else {
        const uint64_t serial=e->next_pin_serial++;
        e->live_pin_serials[slot]=serial;
        e->pins++;
        *out_pin=(axp_pin_ticket){token,serial};
      }
    }
  }
  axp_mutex_unlock(&t->mu); return s;
}
axp_h_status axp_table_unpin(axp_handle_table *t, axp_pin_ticket pin) {
  if (!t || pin.serial == 0) return AXP_H_INVALID;
  axp_mutex_lock(&t->mu);
  axp_entry *e=find_slot(t,pin.handle);
  axp_h_status s=AXP_H_STALE;
  /* Each host-only ticket can settle exactly once, including after close. */
  if (e && e->pins) {
    for (uint32_t i=0; i<AXP_PIN_CLAIMS; ++i) {
      if (e->live_pin_serials[i]==pin.serial) {
        e->live_pin_serials[i]=0;
        e->pins--;
        if (!e->pins && !e->live && !e->revoked) e->occupied=0;
        s=AXP_H_OK;
        break;
      }
    }
  }
  axp_mutex_unlock(&t->mu); return s;
}
axp_h_status axp_table_revoke(axp_handle_table *t, axp_principal owner,
                              uint32_t kind, axp_handle token) {
  if (!t) return AXP_H_INVALID;
  axp_mutex_lock(&t->mu);
  const axp_h_status status=check_locked(t,owner,kind,token);
  if (status==AXP_H_OK) {
    axp_entry *e=find_slot(t,token);
    /* Retain occupied identity to allow eventual scene-wide tombstone.
     * In-flight pin tickets still settle, but access is immediately fenced. */
    e->live=0;
    e->revoked=1;
  }
  axp_mutex_unlock(&t->mu);
  return status;
}
axp_h_status axp_table_revoke_actor(axp_handle_table *t, axp_principal owner) {
  if (!t || !principal_valid(owner)) return AXP_H_INVALID;
  axp_mutex_lock(&t->mu);
  if (t->sealed || is_closed(t,owner.app,owner.scene)) {
    axp_mutex_unlock(&t->mu);
    return AXP_H_CLOSED;
  }
  if (is_actor_terminated(t,owner)) {
    axp_mutex_unlock(&t->mu);
    return AXP_H_STALE;
  }
  if (t->terminated_count == AXP_TERMINATED_ACTORS) {
    /* A full registry must never silently admit new grants for a killed
     * actor. Seal all grants and checks until the entire table is retired. */
    t->sealed=1;
    for (uint32_t i=0; i<AXP_TABLE_CAPACITY; ++i)
      t->slots[i].live=0;
    axp_mutex_unlock(&t->mu);
    return AXP_H_QUOTA;
  }
  t->terminated_actors[t->terminated_count++]=owner;
  for (uint32_t i=0; i<AXP_TABLE_CAPACITY; ++i) {
    axp_entry *e=&t->slots[i];
    if (e->occupied && e->owner.app==owner.app &&
        e->owner.scene==owner.scene && e->owner.actor==owner.actor) {
      /* Even previously individually revoked handles inherit terminal
       * actor authority. Outstanding pin tickets can still settle. */
      e->actor_terminated=1;
      if (e->live) {
        e->live=0;
        e->revoked=1;
      }
    }
  }
  axp_mutex_unlock(&t->mu);
  return AXP_H_OK;
}
axp_h_status axp_table_close_scene(axp_handle_table *t,
                                    uint64_t app, uint64_t scene) {
  if (!t || !app || !scene) return AXP_H_INVALID;
  axp_mutex_lock(&t->mu);
  if (is_closed(t,app,scene)) {
    axp_mutex_unlock(&t->mu); return AXP_H_CLOSED;
  }
  /* Unknown scene closures must not consume irreversible tombstones:
   * otherwise one hostile caller can exhaust the entire close budget. */
  int known_scene=0;
  for (uint32_t i=0; i<AXP_TABLE_CAPACITY; ++i) {
    if (t->slots[i].occupied &&
        t->slots[i].owner.app == app &&
        t->slots[i].owner.scene == scene) {
      known_scene=1;
      break;
    }
  }
  /* A trusted supervisor may have terminated an actor before that scene
   * issued its first handle. The terminal fence also establishes its scene
   * as known for irreversible scene closure. */
  if (!known_scene) {
    for (uint32_t i=0; i<t->terminated_count; ++i) {
      if (t->terminated_actors[i].app==app &&
          t->terminated_actors[i].scene==scene) {
        known_scene=1;
        break;
      }
    }
  }
  if (!known_scene) {
    axp_mutex_unlock(&t->mu);
    return AXP_H_STALE;
  }
  if (t->closed_count == AXP_CLOSED_SCENES) {
    /* Deny new grants if the permanent scene-fence budget is exhausted. */
    t->sealed=1;
    for (uint32_t i=0; i<AXP_TABLE_CAPACITY; ++i) t->slots[i].live=0;
    axp_mutex_unlock(&t->mu); return AXP_H_QUOTA;
  }
  t->tombstones[t->closed_count++]=(axp_closed_scene){app,scene};
  /* The stronger permanent scene tombstone now replaces any actor-level
   * tombstones for this scene, recovering their bounded registry slots. */
  uint32_t keep=0;
  for (uint32_t i=0; i<t->terminated_count; ++i) {
    const axp_principal p=t->terminated_actors[i];
    if (p.app!=app || p.scene!=scene)
      t->terminated_actors[keep++]=p;
  }
  t->terminated_count=keep;
  for (uint32_t i=0; i<AXP_TABLE_CAPACITY; ++i) {
    axp_entry *e=&t->slots[i];
    if (e->occupied && e->owner.app==app && e->owner.scene==scene) {
      e->live=0; /* invalidates callbacks before any view/object disposal */
      e->revoked=0; /* scene tombstone now owns the revocation fence */
      if (!e->pins) e->occupied=0;
    }
  }
  axp_mutex_unlock(&t->mu); return AXP_H_OK;
}
axp_h_status axp_table_destroy(axp_handle_table *t) {
  if (!t) return AXP_H_INVALID;
  axp_mutex_lock(&t->mu);
  for (uint32_t i=0; i<AXP_TABLE_CAPACITY; ++i) {
    if (t->slots[i].pins || t->slots[i].live || t->slots[i].revoked) {
      axp_mutex_unlock(&t->mu); return AXP_H_BUSY;
    }
  }
  t->sealed=1;
  axp_mutex_unlock(&t->mu);
  return axp_mutex_destroy(&t->mu)==0 ? AXP_H_OK : AXP_H_BUSY;
}
