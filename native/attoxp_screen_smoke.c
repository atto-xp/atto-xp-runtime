#include "../include/attoxp_screen_smoke.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static axp_smoke_status fail(axp_screen_smoke *s, const char *why, const char *got) {
  const axp_screen_step *step = &s->script->steps[s->step];
  s->status = AXP_SMOKE_FAIL;
  if (snprintf(s->message, sizeof s->message, "step=%zu screen=%s node=%u %s want=\"%.120s\" got=\"%.120s\"", s->step,
               step->screen ? step->screen : "", (unsigned)step->node, why, step->text ? step->text : "", got) < 0)
    s->message[0] = '\0';
  return s->status;
}

void axp_screen_smoke_begin(axp_screen_smoke *s, const axp_screen_script *script) {
  memset(s, 0, sizeof *s);
  s->script = script;
}

axp_smoke_status axp_screen_smoke_tick(axp_screen_smoke *s, const axp_screen_driver *d) {
  if (s->status != AXP_SMOKE_RUNNING) return s->status;
  const axp_screen_step *step = &s->script->steps[s->step];
  void *screen = step->screen ? d->screen(d->ctx, step->screen) : NULL;
  const int on = screen && (!d->widgets.ready || d->widgets.ready(screen));
  char text[1024] = "";
  int done = 0;
  switch (step->op) {
    case AXP_SCREEN_DONE: break; /* axp_screen_smoke_ended finishes it */
    case AXP_SCREEN_GONE: done = !screen; break;
    case AXP_SCREEN_EXPECT:
      done = on && d->widgets.read_text(screen, step->node, text, sizeof text) && strcmp(text, step->text) == 0;
      break;
    case AXP_SCREEN_EXPECT_NOT: done = on && !d->widgets.read_text(screen, step->node, text, sizeof text); break;
    /* A screen that is still sliding into place gets these once it is there. */
    case AXP_SCREEN_PRESS:
      if (screen && !on) break;
      if (!on || !d->widgets.press(screen, step->node)) return fail(s, "cannot press", "");
      done = 1;
      break;
    case AXP_SCREEN_PICK:
      if (screen && !on) break;
      if (!on || !d->widgets.pick || !d->widgets.pick(screen, step->node, strtoll(step->text, NULL, 10)))
        return fail(s, "cannot pick", "");
      done = 1;
      break;
    case AXP_SCREEN_TYPE:
      if (screen && !on) break;
      if (!on || !d->widgets.type || !d->widgets.type(screen, step->node, step->text)) return fail(s, "cannot type", "");
      done = 1;
      break;
    case AXP_SCREEN_CLOSE:
      if (screen && !on) break;
      if (!on) return fail(s, "cannot close", "");
      d->close(d->ctx, screen);
      done = 1;
      break;
    default: return fail(s, "bad script", "");
  }
  if (done) {
    ++s->step;
    s->waited_ticks = 0;
  } else if (++s->waited_ticks >= AXP_SCREEN_SMOKE_WAIT_TICKS) {
    return fail(s, on ? "waited too long" : "the screen is not there", text);
  }
  return s->status;
}

axp_smoke_status axp_screen_smoke_ended(axp_screen_smoke *s, int exit_code) {
  if (s->status != AXP_SMOKE_RUNNING) return s->status;
  char code[32];
  snprintf(code, sizeof code, "exit code %d", exit_code);
  /* The last steps may only wait for a screen to go, and now every screen is gone. */
  while (s->script->steps[s->step].op == AXP_SCREEN_GONE) ++s->step;
  if (s->script->steps[s->step].op != AXP_SCREEN_DONE || exit_code != 0) return fail(s, "the app ended", code);
  return s->status = AXP_SMOKE_PASS;
}

void axp_screen_smoke_report(const axp_screen_smoke *s, const char *target, char *out, size_t capacity) {
  if (s->status == AXP_SMOKE_PASS)
    snprintf(out, capacity, "AXP_SMOKE PASS app=%s target=%s steps=%zu", s->script->app_name, target, s->step);
  else
    snprintf(out, capacity, "AXP_SMOKE FAIL app=%s target=%s %s", s->script->app_name, target, s->message);
}
