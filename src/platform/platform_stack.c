// pthread_getattr_np is a GNU extension.
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "platform/platform_stack.h"

#if defined(_WIN32)
#include <windows.h>

uintptr_t platform_stack_low_limit(void) {
    // The reserved region, including the guard pages at its bottom. Those
    // are only a few pages, far less than stack_guard.c's reserve.
    ULONG_PTR low = 0, high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    return (uintptr_t)low;
}

#elif defined(__APPLE__)
#include <pthread.h>

uintptr_t platform_stack_low_limit(void) {
    // pthread_get_stackaddr_np returns the *top* (highest address).
    pthread_t self = pthread_self();
    uintptr_t top = (uintptr_t)pthread_get_stackaddr_np(self);
    size_t size = pthread_get_stacksize_np(self);
    return top > size ? top - size : 0;
}

#elif defined(__linux__)
#include <pthread.h>

uintptr_t platform_stack_low_limit(void) {
    // For the main thread glibc derives this from RLIMIT_STACK and
    // /proc/self/maps. With an unlimited rlimit it still reports a finite
    // region, which at worst makes the guard trip early on absurdly deep
    // recursion rather than not at all.
    pthread_attr_t attr;
    if (pthread_getattr_np(pthread_self(), &attr) != 0) {
        return 0;
    }
    void *addr = NULL;
    size_t size = 0;
    int err = pthread_attr_getstack(&attr, &addr, &size);
    pthread_attr_destroy(&attr);
    return err == 0 ? (uintptr_t)addr : 0;
}

#else

uintptr_t platform_stack_low_limit(void) {
    return 0;  // Unknown platform: the stack guard stays disabled.
}

#endif
