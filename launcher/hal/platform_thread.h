#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef void (*platform_thread_fn)(void *arg);

bool platform_thread_start(const char *name, platform_thread_fn fn, void *arg,
                           uint32_t stack_bytes, int priority);
void *platform_mutex_create(void);
void platform_mutex_lock(void *mutex);
void platform_mutex_unlock(void *mutex);
void platform_mutex_destroy(void *mutex);
void *platform_event_create(void);
void platform_event_signal(void *event);
bool platform_event_wait(void *event, uint32_t timeout_ms);
