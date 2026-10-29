/*
 * ThreadSanitizer workaround for GCC 11 (Ubuntu 22.04). Linked ONLY into
 * -DGMSL_ENABLE_TSAN=ON builds.
 *
 * libstdc++ implements condition_variable::wait_for/wait_until on
 * steady_clock with pthread_cond_clockwait (glibc >= 2.30), but GCC 11's
 * libtsan does not intercept that function. TSan then never sees the mutex
 * being released inside the wait and reports "double lock of a mutex" plus
 * data races on correctly locked data (repro: docs/DEVLOG.md section 6).
 *
 * This definition interposes the glibc symbol and forwards to
 * pthread_cond_timedwait, which TSan does intercept. The CLOCK_MONOTONIC
 * deadline is converted to the CLOCK_REALTIME deadline timedwait expects;
 * the approximation (a wall-clock jump during the wait) is irrelevant for a
 * test-only build. GCC >= 12 / Clang have the interceptor and need no shim.
 */
#include <errno.h>
#include <pthread.h>
#include <time.h>

int pthread_cond_clockwait(pthread_cond_t* cond, pthread_mutex_t* mutex, clockid_t clock,
                           const struct timespec* abstime) {
    struct timespec now_clock, now_real, deadline;
    if (clock == CLOCK_REALTIME) return pthread_cond_timedwait(cond, mutex, abstime);
    clock_gettime(clock, &now_clock);
    clock_gettime(CLOCK_REALTIME, &now_real);
    long long remaining_ns = (long long)(abstime->tv_sec - now_clock.tv_sec) * 1000000000LL +
                             (abstime->tv_nsec - now_clock.tv_nsec);
    if (remaining_ns < 0) remaining_ns = 0;
    long long target = (long long)now_real.tv_nsec + remaining_ns;
    deadline.tv_sec = now_real.tv_sec + (time_t)(target / 1000000000LL);
    deadline.tv_nsec = (long)(target % 1000000000LL);
    return pthread_cond_timedwait(cond, mutex, &deadline);
}
