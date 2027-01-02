#ifndef ATTOXP_PROCESS_H
#define ATTOXP_PROCESS_H
/* The host's side of an app that is an Atto process with one or more screens.
 *
 *   the app's output -> axp_process_output -> open, close, show -> axp_app -> widgets
 *   widgets -> axp_app_press, _press_slider, _edit -> events -> axp_process_input -> the app
 *
 * This file knows nothing about actors or the Atto runtime. It reads and writes bytes, so
 * the process may run in this program, in another one, or be a test. How the app is divided
 * into actors is the app's own business. The lines are in docs/APP_PROCESS.md.
 *
 * Everything runs on the UI thread and nothing waits. The app is not trusted: a wrong line
 * stops one screen or is logged, and it can't make this side use unbounded memory. */
#include "attoxp_app.h"
#ifdef __cplusplus
extern "C" {
#endif

#define AXP_PROCESS_MAX_SCREENS 16u
#define AXP_PROCESS_MAX_NAME_BYTES 64u
#define AXP_PROCESS_MAX_LINE_BYTES (1u << 20)
/* A field's node holds its label, a revision of up to 19 digits, its text and two line ends.
 * The longest label leaves room for the longest text, so typing can't make a view too long. */
#define AXP_PROCESS_MAX_LABEL_BYTES (AXP_UI_MAX_TEXT_BYTES - AXP_UI_MAX_FIELD_BYTES - 19u - 2u)
/* The user can't add more events than this while the app isn't reading. */
#define AXP_PROCESS_MAX_WAITING_BYTES (1u << 20)

typedef struct axp_process axp_process;

typedef struct axp_process_host_v1 {
  uint32_t struct_size;
  uint32_t reserved_zero;
  void *ctx;
  /* Make a window, or push a view, and fill in the adapter that draws on it. The adapter's
   * ctx names this screen in the calls below. Its post_drain may be NULL. Any result but
   * AXP_UI_OK means that there is no screen. */
  axp_ui_result (*open_screen)(void *ctx, const char *name, const char *title,
                               axp_adapter_v1 *adapter);
  /* The app pointer for axp_app_press and the others. Valid until close_screen. */
  void (*opened)(void *ctx, void *screen, axp_app *app);
  /* The app opened a screen that is already open: bring it to the front. */
  void (*focus_screen)(void *ctx, void *screen);
  /* Take the screen away and free what belongs to it. Called once for each screen, also
   * when the user closes it. The axp_app is closed already and is freed after this. */
  void (*close_screen)(void *ctx, void *screen);
  /* One line, not NUL-terminated: what the app printed, or what it did wrong. */
  void (*log)(void *ctx, const char *line, size_t len);
  /* Optional. Events wait for the app. May be called inside a widget's callback, and may
   * only call axp_process_input and axp_process_input_taken. */
  void (*events_waiting)(void *ctx, axp_process *process);
} axp_process_host_v1;

axp_ui_result axp_process_create(const axp_process_host_v1 *host, axp_process **out);
/* Bytes from the app's output, in pieces of any size. Must not be called from a host
 * callback. */
axp_ui_result axp_process_output(axp_process *process, const char *bytes, size_t len);
/* The bytes that wait to be written to the app's input. Returns how many there are. They
 * are valid until the next call on this process or its screens. */
size_t axp_process_input(const axp_process *process, const char **bytes);
/* The app's input took the first `len` of them. */
axp_ui_result axp_process_input_taken(axp_process *process, size_t len);
/* The user closed a screen, with a window's close button or a back gesture. */
axp_ui_result axp_process_close_screen(axp_process *process, void *screen);
/* The app ended. Closes every screen; no event is sent. */
void axp_process_ended(axp_process *process);
uint32_t axp_process_open_screens(const axp_process *process);
/* The screen with this name, or NULL. For tests and for a host that looks one up. */
axp_app *axp_process_screen(const axp_process *process, const char *name);
/* How many shows were ignored because they came too late. */
uint32_t axp_process_late_shows(const axp_process *process);
/* axp_process_ended, then frees the process. */
void axp_process_destroy(axp_process *process);

#ifdef __cplusplus
}
#endif
#endif
