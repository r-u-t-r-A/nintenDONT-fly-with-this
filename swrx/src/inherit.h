// A lock whose holder runs with the priority of whoever waits for it: else the radio thread waits until a pushed-aside worker gets a
// processor again (1-5 ms, one field in ten lost its top rows).
#pragma once
#include <mutex>
#include <pthread.h>
struct Mutex : std::mutex {
  Mutex() { pthread_mutexattr_t a; pthread_mutexattr_init(&a); if (!pthread_mutexattr_setprotocol(&a, PTHREAD_PRIO_INHERIT)) { pthread_mutex_destroy(native_handle()); if (pthread_mutex_init(native_handle(), &a)) pthread_mutex_init(native_handle(), nullptr); } pthread_mutexattr_destroy(&a); }
};
