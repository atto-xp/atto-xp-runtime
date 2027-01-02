#ifndef ATTOXP_SCREEN_SMOKE_H
#define ATTOXP_SCREEN_SMOKE_H
/* Uses an app that is an Atto process through its real widgets. Like attoxp_smoke.h, but
 * the app has several screens and answers later, so a step that looks at the screen waits
 * until it shows what it should. */
#include "attoxp_process.h"
#include "attoxp_smoke.h"
#ifdef __cplusplus
extern "C" {
#endif

#define AXP_SCREEN_SMOKE_WAIT_TICKS 1500u /* 30 seconds at the adapters' 20 ms tick */

typedef enum axp_screen_op {
  AXP_SCREEN_DONE = 0,       /* the app must have ended by itself with exit code 0 */
  AXP_SCREEN_EXPECT = 1,     /* wait until the node shows `text` */
  AXP_SCREEN_EXPECT_NOT = 2, /* wait until the screen has no such node */
  AXP_SCREEN_GONE = 3,       /* wait until the screen is closed */
  AXP_SCREEN_PRESS = 4,
  AXP_SCREEN_PICK = 5,
  AXP_SCREEN_TYPE = 6,
  AXP_SCREEN_CLOSE = 7 /* what the window's close button does */
} axp_screen_op;

typedef struct axp_screen_step {
  axp_screen_op op;
  const char *screen;
  uint32_t node;
  const char *text;
} axp_screen_step;

typedef struct axp_screen_script {
  const char *app_name;
  const axp_screen_step *steps;
} axp_screen_script;

/* Defined per application. */
const axp_screen_script *axp_screen_smoke_linked(void);

typedef struct axp_screen_driver {
  /* As in attoxp_smoke.h. Its ctx is not used: each call gets the screen. */
  axp_smoke_driver widgets;
  void *ctx;
  /* The open screen with this name, or NULL. */
  void *(*screen)(void *ctx, const char *name);
  void (*close)(void *ctx, void *screen);
} axp_screen_driver;

typedef struct axp_screen_smoke {
  const axp_screen_script *script;
  size_t step;
  uint32_t waited_ticks;
  axp_smoke_status status;
  char message[512];
} axp_screen_smoke;

void axp_screen_smoke_begin(axp_screen_smoke *smoke, const axp_screen_script *script);
/* Call about every 20 ms from the UI loop until it stops returning RUNNING. */
axp_smoke_status axp_screen_smoke_tick(axp_screen_smoke *smoke, const axp_screen_driver *driver);
/* Call once when the app has ended. */
axp_smoke_status axp_screen_smoke_ended(axp_screen_smoke *smoke, int exit_code);
void axp_screen_smoke_report(const axp_screen_smoke *smoke, const char *target, char *out,
                             size_t capacity);

#ifdef __cplusplus
}
#endif
#endif
