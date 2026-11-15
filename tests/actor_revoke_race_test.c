/* Actor shutdown, concurrent check/pin, and scene isolation regression.
 * Must be run with assertions enabled and ASan/UBSan; TSan when available. */
#include "../include/attoxp_handle_table.h"
#include <assert.h>
#if defined(NDEBUG)
#error "Concurrency security tests require active assertions"
#endif
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <sched.h>

enum { WORKERS = 4, ATTEMPTS = 18000 };
typedef struct {
  axp_handle_table *table;
  axp_principal actor, peer;
  axp_handle actor_handle, peer_handle;
  atomic_uint *progress;
  atomic_int *start;
  atomic_int *revoked;
} race_context;

static void *exercise(void *ptr) {
  race_context *c = (race_context *)ptr;
  while (!atomic_load_explicit(c->start, memory_order_acquire))
    sched_yield();
  for (int i = 0; i < ATTEMPTS; ++i) {
    axp_h_status s = axp_table_check(c->table, c->actor, 7, c->actor_handle);
    assert(s == AXP_H_OK || s == AXP_H_STALE);
    axp_pin_ticket ticket = {0};
    s = axp_table_pin(c->table, c->actor, 7, c->actor_handle, &ticket);
    assert(s == AXP_H_OK || s == AXP_H_STALE || s == AXP_H_QUOTA);
    if (s == AXP_H_OK)
      assert(axp_table_unpin(c->table, ticket) == AXP_H_OK);
    if (atomic_load_explicit(c->revoked, memory_order_acquire)) {
      /* This lookup starts after the revocation's linearization point. */
      assert(axp_table_check(c->table, c->actor, 7, c->actor_handle) ==
             AXP_H_STALE);
    }
    assert(axp_table_check(c->table, c->peer, 7, c->peer_handle) ==
           AXP_H_OK);
    axp_pin_ticket other = {0};
    s = axp_table_pin(c->table, c->peer, 7, c->peer_handle, &other);
    assert(s == AXP_H_OK || s == AXP_H_QUOTA);
    if (s == AXP_H_OK)
      assert(axp_table_unpin(c->table, other) == AXP_H_OK);
    atomic_fetch_add_explicit(c->progress, 1, memory_order_relaxed);
  }
  return NULL;
}

int main(void) {
  axp_handle_table table;
  assert(axp_table_init(&table) == AXP_H_OK);
  const axp_principal actor = {7, 11, 20};
  const axp_principal peer = {7, 11, 21};
  const axp_principal other_scene = {7, 12, 20};
  const axp_principal invalid_actor = {7, 11, 0};
  axp_handle a = {0}, a_second = {0}, b = {0}, different_scene = {0};
  assert(axp_table_open(&table, actor, 7, 1, 1, &a) == AXP_H_OK);
  assert(axp_table_open(&table, actor, 7, 1, 2, &a_second) == AXP_H_OK);
  assert(axp_table_open(&table, peer, 7, 1, 3, &b) == AXP_H_OK);
  assert(axp_table_open(&table, other_scene, 7, 1, 4, &different_scene) ==
         AXP_H_OK);
  assert(axp_table_revoke_actor(&table, invalid_actor) == AXP_H_INVALID);
  assert(axp_table_revoke_actor(&table, (axp_principal){9, 9, 9}) ==
         AXP_H_STALE);

  axp_pin_ticket outstanding = {0};
  assert(axp_table_pin(&table, actor, 7, a_second, &outstanding) == AXP_H_OK);

  atomic_uint progress = ATOMIC_VAR_INIT(0);
  atomic_int start = ATOMIC_VAR_INIT(0), revoked = ATOMIC_VAR_INIT(0);
  race_context ctx = {&table, actor, peer, a, b, &progress, &start, &revoked};
  pthread_t threads[WORKERS];
  for (int i = 0; i < WORKERS; ++i)
    assert(pthread_create(&threads[i], NULL, exercise, &ctx) == 0);
  atomic_store_explicit(&start, 1, memory_order_release);
  while (atomic_load_explicit(&progress, memory_order_acquire) < 50)
    sched_yield();

  assert(axp_table_revoke_actor(&table, actor) == AXP_H_OK);
  atomic_store_explicit(&revoked, 1, memory_order_release);
  assert(axp_table_revoke_actor(&table, actor) == AXP_H_STALE);
  assert(axp_table_check(&table, actor, 7, a) == AXP_H_STALE);
  assert(axp_table_check(&table, actor, 7, a_second) == AXP_H_STALE);
  assert(axp_table_pin(&table, actor, 7, a, &(axp_pin_ticket){0}) ==
         AXP_H_STALE);
  assert(axp_table_check(&table, peer, 7, b) == AXP_H_OK);
  assert(axp_table_check(&table, other_scene, 7, different_scene) == AXP_H_OK);
  /* A new nonce cannot resurrect an actor after supervisor teardown.
   * Other actors, and the same numeric actor in another scene, remain valid. */
  axp_handle rejected = {0}, peer_new = {0}, other_scene_new = {0};
  assert(axp_table_open(&table, actor, 7, 1, 5, &rejected) == AXP_H_CLOSED);
  assert(rejected.generation == 0);
  assert(axp_table_open(&table, peer, 7, 1, 6, &peer_new) == AXP_H_OK);
  assert(axp_table_open(&table, other_scene, 7, 1, 7, &other_scene_new) ==
         AXP_H_OK);

  /* A one-handle revoke permits a fresh grant to a still-live actor,
   * while subsequent supervisor revocation permanently fences it. */
  const axp_principal single = {7, 11, 22};
  axp_handle first = {0}, second = {0}, denied = {0};
  assert(axp_table_open(&table, single, 7, 1, 8, &first) == AXP_H_OK);
  assert(axp_table_revoke(&table, single, 7, first) == AXP_H_OK);
  assert(axp_table_open(&table, single, 7, 1, 9, &second) == AXP_H_OK);
  assert(axp_table_revoke_actor(&table, single) == AXP_H_OK);
  assert(axp_table_open(&table, single, 7, 1, 10, &denied) == AXP_H_CLOSED);

  /* Even when every handle was individually revoked, a later supervisor
   * teardown must terminally fence that actor's occupied identity. */
  const axp_principal only_revoked = {7, 11, 23};
  axp_handle retired = {0};
  assert(axp_table_open(&table, only_revoked, 7, 1, 11, &retired) == AXP_H_OK);
  assert(axp_table_revoke(&table, only_revoked, 7, retired) == AXP_H_OK);
  assert(axp_table_revoke_actor(&table, only_revoked) == AXP_H_STALE);
  assert(axp_table_open(&table, only_revoked, 7, 1, 12, &denied) == AXP_H_CLOSED);

  for (int i = 0; i < WORKERS; ++i)
    assert(pthread_join(threads[i], NULL) == 0);
  assert(axp_table_unpin(&table, outstanding) == AXP_H_OK);
  assert(axp_table_unpin(&table, outstanding) == AXP_H_STALE);
  assert(axp_table_destroy(&table) == AXP_H_BUSY);
  assert(axp_table_close_scene(&table, actor.app, actor.scene) == AXP_H_OK);
  assert(axp_table_close_scene(&table, other_scene.app, other_scene.scene) ==
         AXP_H_OK);
  assert(axp_table_destroy(&table) == AXP_H_OK);
  printf("AXP_ACTOR_REVOKE_CONCURRENT_PASS attempts=%u\n",
         (unsigned)(WORKERS * ATTEMPTS));
  return 0;
}
