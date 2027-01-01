#include "platform_thread.h"

#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <stdlib.h>

typedef struct {
  platform_thread_fn fn;
  void *arg;
} thread_start_t;

static int SDLCALL thread_trampoline(void *arg) {
  thread_start_t *start = (thread_start_t *)arg;
  platform_thread_fn fn = start->fn;
  void *fn_arg = start->arg;
  free(start);
  if (fn)
    fn(fn_arg);
  return 0;
}

bool platform_thread_start(const char *name, platform_thread_fn fn, void *arg,
                           uint32_t stack_bytes, int priority) {
  (void)stack_bytes;
  (void)priority;
  if (!fn)
    return false;
  thread_start_t *start = (thread_start_t *)malloc(sizeof(*start));
  if (!start)
    return false;
  start->fn = fn;
  start->arg = arg;
  SDL_Thread *thread =
      SDL_CreateThread(thread_trampoline, name ? name : "worker", start);
  if (!thread) {
    free(start);
    return false;
  }
  SDL_DetachThread(thread);
  return true;
}

void *platform_mutex_create(void) {
  return (void *)SDL_CreateMutex();
}

void platform_mutex_lock(void *mutex) {
  if (mutex)
    SDL_LockMutex((SDL_mutex *)mutex);
}

void platform_mutex_unlock(void *mutex) {
  if (mutex)
    SDL_UnlockMutex((SDL_mutex *)mutex);
}

void platform_mutex_destroy(void *mutex) {
  if (mutex)
    SDL_DestroyMutex((SDL_mutex *)mutex);
}

void *platform_event_create(void) { return (void *)SDL_CreateSemaphore(0); }

void platform_event_signal(void *event) {
  if (event)
    SDL_SemPost((SDL_sem *)event);
}

bool platform_event_wait(void *event, uint32_t timeout_ms) {
  if (!event)
    return false;
  int result = timeout_ms == UINT32_MAX
                   ? SDL_SemWait((SDL_sem *)event)
                   : SDL_SemWaitTimeout((SDL_sem *)event, timeout_ms);
  return result == 0;
}
