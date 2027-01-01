#include "../include/attoxp_smoke.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static axp_smoke_status fail(axp_smoke *s, const char *why, const char *detail) {
  s->status = AXP_SMOKE_FAIL;
  /* A clipped diagnostic is acceptable; a missing one is not. */
  if (snprintf(s->message, sizeof s->message, "step=%zu %s %s", s->step, why, detail ? detail : "") < 0)
    s->message[0] = '\0';
  return s->status;
}

void axp_smoke_begin(axp_smoke *s, const axp_smoke_script *script) {
  memset(s, 0, sizeof *s);
  s->script = script;
}

axp_smoke_status axp_smoke_tick(axp_smoke *s, axp_app *app, const axp_smoke_driver *d) {
  if (s->status != AXP_SMOKE_RUNNING) return s->status;
  if (axp_app_quarantined(app)) return fail(s, "quarantined", NULL);
  if (d->ready && s->step == 0 && !d->ready(d->ctx)) {
    if (++s->waited_ticks >= AXP_SMOKE_READY_TICKS) return fail(s, "never became visible", NULL);
    return AXP_SMOKE_RUNNING;
  }
  /* Only the native click is asynchronous; wait for it to commit. */
  if (axp_app_pending_events(app) != 0) return AXP_SMOKE_RUNNING;

  const axp_smoke_step *step = &s->script->steps[s->step];
  switch (step->op) {
    case AXP_SMOKE_EXPECT: {
      char text[1024];
      if (!d->read_text(d->ctx, step->node, text, sizeof text))
        return fail(s, "missing widget for", step->text);
      if (strcmp(text, step->text) != 0) {
        char detail[160];
        if (snprintf(detail, sizeof detail, "want=\"%s\" got=\"%s\"", step->text, text) < 0) detail[0] = '\0';
        return fail(s, "text mismatch", detail);
      }
      s->step++;
      return AXP_SMOKE_RUNNING;
    }
    case AXP_SMOKE_PRESS:
      if (!d->press(d->ctx, step->node)) return fail(s, "cannot press", NULL);
      s->step++;
      return AXP_SMOKE_RUNNING;
    case AXP_SMOKE_PICK:
      if (!d->pick || !d->pick(d->ctx, step->node, strtoll(step->text, NULL, 10)))
        return fail(s, "cannot pick", step->text);
      s->step++;
      return AXP_SMOKE_RUNNING;
    case AXP_SMOKE_TYPE:
      if (!d->type || !d->type(d->ctx, step->node, step->text))
        return fail(s, "cannot type", step->text);
      s->step++;
      return AXP_SMOKE_RUNNING;
    case AXP_SMOKE_END: {
      if (axp_app_revision(app) != s->script->final_revision) {
        char detail[80];
        snprintf(detail, sizeof detail, "want=%" PRIu64 " got=%" PRIu64,
                 s->script->final_revision, axp_app_revision(app));
        return fail(s, "revision mismatch", detail);
      }
      if (axp_app_trace(app) != s->script->final_trace) {
        char detail[80];
        snprintf(detail, sizeof detail, "want=%016" PRIx64 " got=%016" PRIx64,
                 s->script->final_trace, axp_app_trace(app));
        return fail(s, "trace mismatch", detail);
      }
      s->status = AXP_SMOKE_PASS;
      return s->status;
    }
    default:
      return fail(s, "bad script", NULL);
  }
}

void axp_smoke_report(const axp_smoke *s, const axp_app *app, const char *target,
                      char *out, size_t capacity) {
  if (s->status == AXP_SMOKE_PASS) {
    snprintf(out, capacity, "AXP_SMOKE PASS app=%s target=%s revision=%" PRIu64 " trace=%016" PRIx64,
             s->script->app_name, target, axp_app_revision(app), axp_app_trace(app));
  } else {
    snprintf(out, capacity, "AXP_SMOKE FAIL app=%s target=%s %s", s->script->app_name, target,
             s->message);
  }
}
