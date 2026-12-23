#ifndef GEOSITE_PLATFORM_H
#define GEOSITE_PLATFORM_H
/* Private platform types never cross the public C ABI. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
typedef SRWLOCK gs_rwlock;
typedef SRWLOCK gs_mutex;
typedef volatile LONG gs_atomic_uint;
static inline int gs_rwlock_init(gs_rwlock *p) {
    InitializeSRWLock(p);
    return 0;
}
static inline void gs_rwlock_destroy(gs_rwlock *p) { (void)p; }
static inline void gs_rwlock_read(gs_rwlock *p) { AcquireSRWLockShared(p); }
static inline void gs_rwlock_read_unlock(gs_rwlock *p) { ReleaseSRWLockShared(p); }
static inline void gs_rwlock_write(gs_rwlock *p) { AcquireSRWLockExclusive(p); }
static inline void gs_rwlock_write_unlock(gs_rwlock *p) { ReleaseSRWLockExclusive(p); }
static inline int gs_mutex_init(gs_mutex *p) {
    InitializeSRWLock(p);
    return 0;
}
static inline void gs_mutex_destroy(gs_mutex *p) { (void)p; }
static inline void gs_mutex_lock(gs_mutex *p) { AcquireSRWLockExclusive(p); }
static inline void gs_mutex_unlock(gs_mutex *p) { ReleaseSRWLockExclusive(p); }
static inline void gs_atomic_init(gs_atomic_uint *p, unsigned n) { *p = (LONG)n; }
static inline unsigned gs_atomic_load(const gs_atomic_uint *p) {
    return (unsigned)InterlockedCompareExchange((volatile LONG *)p, 0, 0);
}
static inline unsigned gs_atomic_add(gs_atomic_uint *p) {
    return (unsigned)InterlockedIncrement(p) - 1u;
}
static inline unsigned gs_atomic_sub(gs_atomic_uint *p) {
    return (unsigned)InterlockedDecrement(p) + 1u;
}
static inline void gs_atomic_store(gs_atomic_uint *p, unsigned n) {
    InterlockedExchange(p, (LONG)n);
}
static inline FILE *gs_fopen_utf8(const char *path) {
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (count <= 0) {
        errno = EINVAL;
        return NULL;
    }
    wchar_t *wide = malloc((size_t)count * sizeof(*wide));
    if (!wide) {
        errno = ENOMEM;
        return NULL;
    }
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, count)) {
        free(wide);
        errno = EINVAL;
        return NULL;
    }
    FILE *file = _wfopen(wide, L"rb");
    int saved = errno;
    free(wide);
    errno = saved;
    return file;
}
#else
#include <pthread.h>
#include <stdatomic.h>
typedef pthread_rwlock_t gs_rwlock;
typedef pthread_mutex_t gs_mutex;
typedef atomic_uint gs_atomic_uint;
static inline int gs_rwlock_init(gs_rwlock *p) { return pthread_rwlock_init(p, NULL); }
static inline void gs_rwlock_destroy(gs_rwlock *p) { pthread_rwlock_destroy(p); }
static inline void gs_rwlock_read(gs_rwlock *p) { pthread_rwlock_rdlock(p); }
static inline void gs_rwlock_read_unlock(gs_rwlock *p) { pthread_rwlock_unlock(p); }
static inline void gs_rwlock_write(gs_rwlock *p) { pthread_rwlock_wrlock(p); }
static inline void gs_rwlock_write_unlock(gs_rwlock *p) { pthread_rwlock_unlock(p); }
static inline int gs_mutex_init(gs_mutex *p) { return pthread_mutex_init(p, NULL); }
static inline void gs_mutex_destroy(gs_mutex *p) { pthread_mutex_destroy(p); }
static inline void gs_mutex_lock(gs_mutex *p) { pthread_mutex_lock(p); }
static inline void gs_mutex_unlock(gs_mutex *p) { pthread_mutex_unlock(p); }
static inline void gs_atomic_init(gs_atomic_uint *p, unsigned n) { atomic_init(p, n); }
static inline unsigned gs_atomic_load(const gs_atomic_uint *p) {
    return atomic_load_explicit(p, memory_order_acquire);
}
static inline unsigned gs_atomic_add(gs_atomic_uint *p) {
    return atomic_fetch_add_explicit(p, 1, memory_order_relaxed);
}
static inline unsigned gs_atomic_sub(gs_atomic_uint *p) {
    return atomic_fetch_sub_explicit(p, 1, memory_order_acq_rel);
}
static inline void gs_atomic_store(gs_atomic_uint *p, unsigned n) {
    atomic_store_explicit(p, n, memory_order_release);
}
static inline FILE *gs_fopen_utf8(const char *path) { return fopen(path, "rb"); }
#endif
#endif
