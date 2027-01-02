#ifndef ATTOXP_ATTO_APP_H
#define ATTOXP_ATTO_APP_H
/* Runs the app's Atto process in this program and joins it to its screens: the process of
 * AttoAppHostV1.h (atto-source.llvm) and the screens of attoxp_process.h. Not for Windows,
 * where the Atto runtime doesn't run actors yet.
 *
 * Everything runs on the UI thread and nothing waits, except axp_atto_app_stop. */
#include "attoxp_process.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct axp_atto_app axp_atto_app;

/* `host` as for axp_process_create. This layer writes the events itself, so events_waiting
 * only tells that the app reads too slowly: watch axp_atto_app_blocked_input then. Call
 * axp_atto_app_run once after this. */
axp_ui_result axp_atto_app_start(const axp_process_host_v1 *host, int argc,
                                 const char *const *argv, axp_atto_app **out);
/* The same, for an app that keeps data. `folder` is an absolute path, and is made if it
 * doesn't exist. The app reads and writes files there with std.fs, and nowhere else. */
axp_ui_result axp_atto_app_start_with_data(const axp_process_host_v1 *host, const char *folder,
                                           axp_atto_app **out);
/* Watch these in the UI loop and call axp_atto_app_run when one can be read. */
int axp_atto_app_output(const axp_atto_app *app);
int axp_atto_app_errors(const axp_atto_app *app);
/* -1, or a descriptor to watch until it can be written. Call axp_atto_app_run then. */
int axp_atto_app_blocked_input(const axp_atto_app *app);
/* Shows what the app printed and sends it what the user did. Does a limited amount of work,
 * so call it again while it returns 1 and there is more to read. Returns 0 when the app has
 * ended; its screens are closed then. */
int axp_atto_app_run(axp_atto_app *app);
axp_process *axp_atto_app_process(const axp_atto_app *app);
/* Ends the app's input and waits for half of `wait_ms`, so that the app can save its data. An
 * app that still runs is stopped, and has the other half for its cleanup. Then frees it.
 * Returns the exit code, which is 143 after a stop, or -1 if the app is still busy; then it
 * is not freed and the program should exit. */
int axp_atto_app_stop(axp_atto_app *app, int wait_ms);

#ifdef __cplusplus
}
#endif
#endif
