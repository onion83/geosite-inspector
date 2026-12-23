#ifndef GEOSITE_TEST_THREADS_H
#define GEOSITE_TEST_THREADS_H
#include "../src/platform.h"
typedef struct {
#ifdef _WIN32
    HANDLE handle;
#else
    pthread_t handle;
#endif
    void *(*function)(void *);
    void *argument;
} test_thread;
#ifdef _WIN32
static DWORD WINAPI test_thread_entry(LPVOID data) {
    test_thread *thread = data;
    thread->function(thread->argument);
    return 0;
}
#endif
static int test_thread_start(test_thread *thread, void *(*function)(void *), void *argument) {
    thread->function = function;
    thread->argument = argument;
#ifdef _WIN32
    thread->handle = CreateThread(NULL, 0, test_thread_entry, thread, 0, NULL);
    return thread->handle ? 0 : -1;
#else
    return pthread_create(&thread->handle, NULL, function, argument);
#endif
}
static int test_thread_join(test_thread *thread) {
#ifdef _WIN32
    DWORD result = WaitForSingleObject(thread->handle, INFINITE);
    BOOL closed = CloseHandle(thread->handle);
    return result == WAIT_OBJECT_0 && closed ? 0 : -1;
#else
    return pthread_join(thread->handle, NULL);
#endif
}
#endif
