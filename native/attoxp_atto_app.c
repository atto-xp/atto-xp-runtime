#include "../include/attoxp_atto_app.h"
#include "AttoAppHostV1.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* One call handles this much of the app's output, so that an app that never stops printing
 * can't stop the user interface. */
#define MAX_READ (256u * 1024u)

struct axp_atto_app {
  axp_process_host_v1 host;
  axp_process *process;
  AttoAppV1 *atto;
  int output_open, errors_open;
  char error_line[512]; /* the start of a line on the app's error stream */
  size_t error_len;
};

/* Runs inside widget callbacks too, so an event is on its way before the callback returns. */
static void write_events(void *ctx, axp_process *process) {
  axp_atto_app *a = (axp_atto_app *)ctx;
  const char *bytes;
  for (size_t n = axp_process_input(process, &bytes); n > 0; n = axp_process_input(process, &bytes)) {
    const int64_t taken = atto_app_write_v1(a->atto, bytes, n);
    if (taken <= 0) { /* full, or the app has ended, which axp_atto_app_run sees */
      if (taken == 0 && a->host.events_waiting) a->host.events_waiting(a->host.ctx, process);
      return;
    }
    axp_process_input_taken(process, (size_t)taken);
  }
}

/* The host's own ctx can't be used above, so its callbacks go through here. */
static axp_ui_result open_screen(void *ctx, const char *name, const char *title, axp_adapter_v1 *adapter) {
  const axp_process_host_v1 *h = &((axp_atto_app *)ctx)->host;
  return h->open_screen(h->ctx, name, title, adapter);
}
static void opened(void *ctx, void *screen, axp_app *app) {
  const axp_process_host_v1 *h = &((axp_atto_app *)ctx)->host;
  if (h->opened) h->opened(h->ctx, screen, app);
}
static void focus_screen(void *ctx, void *screen) {
  const axp_process_host_v1 *h = &((axp_atto_app *)ctx)->host;
  if (h->focus_screen) h->focus_screen(h->ctx, screen);
}
static void close_screen(void *ctx, void *screen) {
  const axp_process_host_v1 *h = &((axp_atto_app *)ctx)->host;
  h->close_screen(h->ctx, screen);
}
static void log_line(void *ctx, const char *line, size_t len) {
  const axp_process_host_v1 *h = &((axp_atto_app *)ctx)->host;
  if (h->log) h->log(h->ctx, line, len);
}

axp_ui_result axp_atto_app_start(const axp_process_host_v1 *host, int argc, const char *const *argv,
                                 axp_atto_app **out) {
  if (!out) return AXP_UI_BAD_ARGUMENT;
  *out = NULL;
  if (!host || host->struct_size != sizeof *host || !host->open_screen || !host->close_screen)
    return AXP_UI_BAD_ARGUMENT;
  axp_atto_app *a = (axp_atto_app *)calloc(1, sizeof *a);
  if (!a) return AXP_UI_QUOTA;
  a->host = *host;
  const axp_process_host_v1 mine = {
      sizeof mine, 0, a, open_screen, opened, focus_screen, close_screen, log_line, write_events,
  };
  const axp_ui_result made = axp_process_create(&mine, &a->process);
  if (made != AXP_UI_OK) {
    free(a);
    return made;
  }
  char error[256] = "";
  if (atto_app_start_v1(argc, argv, &a->atto, error, sizeof error) != 0) {
    log_line(a, error, strlen(error));
    axp_process_destroy(a->process);
    free(a);
    return AXP_UI_UNSUPPORTED;
  }
  a->output_open = a->errors_open = 1;
  *out = a;
  return AXP_UI_OK;
}

/* Makes the folder and those above it, for this user only. */
static int make_folder(const char *path) {
  char part[1024];
  const size_t size = strlen(path);
  if (path[0] != '/' || size >= sizeof part) return 0;
  for (size_t i = 1; i <= size; ++i) {
    if (path[i] != '/' && path[i] != '\0') continue;
    memcpy(part, path, i);
    part[i] = '\0';
    if (mkdir(part, 0700) != 0 && errno != EEXIST && errno != EISDIR) {
      struct stat there; /* a folder above may be one that nobody may write, and exist */
      if (stat(part, &there) != 0) return 0;
    }
  }
  struct stat made;
  return stat(path, &made) == 0 && S_ISDIR(made.st_mode);
}

axp_ui_result axp_atto_app_start_with_data(const axp_process_host_v1 *host, const char *folder,
                                           axp_atto_app **out) {
  if (!out) return AXP_UI_BAD_ARGUMENT;
  *out = NULL;
  if (!folder || !make_folder(folder)) return AXP_UI_BAD_ARGUMENT;
  const char *const options[] = {"--folder", folder, "--allow-read=.", "--allow-write=.", "--"};
  return axp_atto_app_start(host, 5, options, out);
}

int axp_atto_app_output(const axp_atto_app *a) { return atto_app_output_v1(a->atto); }
int axp_atto_app_errors(const axp_atto_app *a) { return atto_app_errors_v1(a->atto); }
int axp_atto_app_blocked_input(const axp_atto_app *a) {
  return a->output_open && axp_process_input(a->process, NULL) ? atto_app_input_v1(a->atto) : -1;
}
axp_process *axp_atto_app_process(const axp_atto_app *a) { return a->process; }

static void log_errors(axp_atto_app *a, const char *bytes, size_t n) {
  for (size_t i = 0; i < n; ++i) {
    if (bytes[i] != '\n') a->error_line[a->error_len++] = bytes[i];
    if (a->error_len && (bytes[i] == '\n' || a->error_len == sizeof a->error_line)) {
      log_line(a, a->error_line, a->error_len);
      a->error_len = 0;
    }
  }
}

/* Reads once. Returns the number of bytes, 0 if there is nothing now, and -1 at the end. */
static ssize_t read_some(int fd, char *bytes, size_t size) {
  ssize_t n;
  do n = read(fd, bytes, size);
  while (n < 0 && errno == EINTR);
  if (n > 0) return n;
  return n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
}

int axp_atto_app_run(axp_atto_app *a) {
  char bytes[16384];
  size_t done = 0;
  write_events(a, a->process);
  while (a->output_open && done < MAX_READ) {
    const ssize_t n = read_some(axp_atto_app_output(a), bytes, sizeof bytes);
    if (n == 0) break;
    if (n < 0) a->output_open = 0;
    else if (axp_process_output(a->process, bytes, (size_t)n) == AXP_UI_QUOTA) {
      atto_app_stop_v1(a->atto);
      a->output_open = 0;
    }
    done += n > 0 ? (size_t)n : 0;
  }
  for (done = 0; a->errors_open && done < MAX_READ;) {
    const ssize_t n = read_some(axp_atto_app_errors(a), bytes, sizeof bytes);
    if (n == 0) break;
    if (n < 0) {
      a->errors_open = 0;
      log_errors(a, "\n", 1);
    } else {
      log_errors(a, bytes, (size_t)n);
      done += (size_t)n;
    }
  }
  if (a->output_open) return 1;
  axp_process_ended(a->process);
  return 0;
}

int axp_atto_app_stop(axp_atto_app *a, int wait_ms) {
  int32_t code = -1;
  if (!a) return -1;
  int ended = atto_app_wait_v1(a->atto, 0, &code);
  if (!ended) {
    /* Without more input an app ends by itself, after it has saved what it wants to keep. What
     * it prints is taken meanwhile, or it could wait for that. */
    int finished = 0;
    for (int left = wait_ms / 2; left > 0 && !ended; left -= 10) {
      (void)axp_atto_app_run(a);
      if (!finished && !axp_process_input(a->process, NULL)) {
        (void)atto_app_finish_input_v1(a->atto);
        finished = 1;
      }
      ended = atto_app_wait_v1(a->atto, 10, &code);
    }
  }
  if (!ended) {
    atto_app_stop_v1(a->atto);
    if (!atto_app_wait_v1(a->atto, wait_ms - wait_ms / 2, &code)) return -1;
  }
  (void)axp_atto_app_run(a); /* its last words */
  axp_process_destroy(a->process);
  (void)atto_app_close_v1(a->atto);
  free(a);
  return code;
}
