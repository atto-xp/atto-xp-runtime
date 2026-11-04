#ifndef ATTOXP_MUTEX_H
#define ATTOXP_MUTEX_H
/* Smallest portable mutex: pthreads, or SRW locks where pthreads are absent. */
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
typedef SRWLOCK axp_mutex;
#define AXP_MUTEX_STATIC_INIT SRWLOCK_INIT
static inline int axp_mutex_init(axp_mutex *m) { InitializeSRWLock(m); return 0; }
static inline void axp_mutex_lock(axp_mutex *m) { AcquireSRWLockExclusive(m); }
static inline void axp_mutex_unlock(axp_mutex *m) { ReleaseSRWLockExclusive(m); }
static inline int axp_mutex_destroy(axp_mutex *m) { (void)m; return 0; }
#else
#include <pthread.h>
typedef pthread_mutex_t axp_mutex;
#define AXP_MUTEX_STATIC_INIT PTHREAD_MUTEX_INITIALIZER
static inline int axp_mutex_init(axp_mutex *m) { return pthread_mutex_init(m, 0); }
static inline void axp_mutex_lock(axp_mutex *m) { pthread_mutex_lock(m); }
static inline void axp_mutex_unlock(axp_mutex *m) { pthread_mutex_unlock(m); }
static inline int axp_mutex_destroy(axp_mutex *m) { return pthread_mutex_destroy(m); }
#endif
#endif
