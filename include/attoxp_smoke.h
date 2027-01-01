#ifndef ATTOXP_SMOKE_H
#define ATTOXP_SMOKE_H
/* Drives a real app through real widgets: the adapter clicks the native button
 * and reads back the native label, so a pass covers the whole loop on that
 * platform. Each script also pins the trace hash, which makes the same run on
 * two platforms a parity check on the committed wire bytes. */
#include <stddef.h>
#include <stdint.h>
#include "attoxp_app.h"
#ifdef __cplusplus
extern "C" {
#endif

#define AXP_SMOKE_READY_TICKS 6000u /* two minutes at the adapters' 20 ms tick */

typedef enum axp_smoke_op {
  AXP_SMOKE_END = 0,
  AXP_SMOKE_EXPECT = 1,
  AXP_SMOKE_PRESS = 2,
  AXP_SMOKE_PICK = 3, /* move a slider to the integer in `text` */
  AXP_SMOKE_TYPE = 4  /* replace a field's text with `text`; PRESS a field for Enter */
} axp_smoke_op;

typedef struct axp_smoke_step {
  axp_smoke_op op;
  uint32_t node;
  const char *text; /* EXPECT, PICK and TYPE */
} axp_smoke_step;

typedef struct axp_smoke_script {
  const char *app_name;
  const axp_smoke_step *steps;
  uint64_t final_revision;
  uint64_t final_trace;
} axp_smoke_script;

/* Defined per application; see atto-xp-examples/apps/<app>/smoke.c. */
const axp_smoke_script *axp_smoke_linked(void);

typedef struct axp_smoke_driver {
  void *ctx;
  /* Fire the native widget's own click path. Return 0 if the node is missing. */
  int (*press)(void *ctx, uint32_t node);
  /* Copy the text the native widget displays. Return 0 if the node is missing. */
  int (*read_text)(void *ctx, uint32_t node, char *out, size_t capacity);
  /* Optional. Return 1 once the app is really on screen; the script waits for it, so
   * a pass cannot come from widgets no one could see. NULL means no gate (host tests). */
  int (*ready)(void *ctx);
  /* Optional. Move the native slider to `value` as if the user had let go there. */
  int (*pick)(void *ctx, uint32_t node, int64_t value);
  /* Optional. Replace the native field's text through its own editing path. */
  int (*type)(void *ctx, uint32_t node, const char *text);
} axp_smoke_driver;

typedef enum axp_smoke_status { AXP_SMOKE_RUNNING = 0, AXP_SMOKE_PASS = 1, AXP_SMOKE_FAIL = 2 } axp_smoke_status;

typedef struct axp_smoke {
  const axp_smoke_script *script;
  size_t step;
  uint32_t waited_ticks;
  axp_smoke_status status;
  char message[256];
} axp_smoke;

void axp_smoke_begin(axp_smoke *smoke, const axp_smoke_script *script);
/* Call repeatedly from the UI loop until it stops returning RUNNING. Fails if the
 * driver is still not ready after AXP_SMOKE_READY_TICKS calls. */
axp_smoke_status axp_smoke_tick(axp_smoke *smoke, axp_app *app, const axp_smoke_driver *driver);
/* Fixed one-line result, which CI greps for: "AXP_SMOKE PASS app=... target=...". */
void axp_smoke_report(const axp_smoke *smoke, const axp_app *app, const char *target,
                      char *out, size_t capacity);

#ifdef __cplusplus
}
#endif
#endif
