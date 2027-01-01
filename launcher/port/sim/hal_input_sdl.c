#include "hal_input.h"
#include "platform_log.h"

#include <SDL.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static input_gamepad_state s_state;

/* ---- optional scripted input for automated UI verification ----
 * LAUNCHER_SIM_AUTOPLAY=<file> with lines: <ms> <KEY> <down|up>
 * Key names: UP DOWN LEFT RIGHT A B MENU START SELECT L R
 */
typedef struct {
  uint32_t ms;
  uint8_t idx;
  uint8_t down;
} sim_auto_event_t;

#define SIM_AUTO_MAX_EVENTS 256

static sim_auto_event_t s_auto_events[SIM_AUTO_MAX_EVENTS];
static int s_auto_count;
static int s_auto_pos;
static bool s_auto_started;
static uint32_t s_auto_start_ms;
static int8_t s_auto_held[GAMEPAD_INPUT_MAX];

static int sim_auto_key_index(const char *name) {
  if (strcmp(name, "UP") == 0) return GAMEPAD_INPUT_UP;
  if (strcmp(name, "DOWN") == 0) return GAMEPAD_INPUT_DOWN;
  if (strcmp(name, "LEFT") == 0) return GAMEPAD_INPUT_LEFT;
  if (strcmp(name, "RIGHT") == 0) return GAMEPAD_INPUT_RIGHT;
  if (strcmp(name, "A") == 0) return GAMEPAD_INPUT_A;
  if (strcmp(name, "B") == 0) return GAMEPAD_INPUT_B;
  if (strcmp(name, "MENU") == 0) return GAMEPAD_INPUT_MENU;
  if (strcmp(name, "START") == 0) return GAMEPAD_INPUT_START;
  if (strcmp(name, "SELECT") == 0) return GAMEPAD_INPUT_SELECT;
  if (strcmp(name, "L") == 0) return GAMEPAD_INPUT_L;
  if (strcmp(name, "R") == 0) return GAMEPAD_INPUT_R;
  return -1;
}

static void sim_auto_load(void) {
  for (int i = 0; i < GAMEPAD_INPUT_MAX; i++)
    s_auto_held[i] = -1;
  s_auto_count = 0;
  s_auto_pos = 0;
  s_auto_started = false;

  const char *path = getenv("LAUNCHER_SIM_AUTOPLAY");
  if (!path || !path[0])
    return;
  FILE *f = fopen(path, "r");
  if (!f) {
    platform_log(PLATFORM_LOG_WARN, "input_sim", "cannot open autoplay script: %s", path);
    return;
  }

  char line[128];
  while (fgets(line, sizeof(line), f) && s_auto_count < SIM_AUTO_MAX_EVENTS) {
    unsigned ms = 0;
    char key[16] = {0};
    char action[16] = {0};
    if (sscanf(line, "%u %15s %15s", &ms, key, action) != 3)
      continue;
    int idx = sim_auto_key_index(key);
    if (idx < 0)
      continue;
    bool down = strcmp(action, "down") == 0;
    if (!down && strcmp(action, "up") != 0)
      continue;
    s_auto_events[s_auto_count].ms = (uint32_t)ms;
    s_auto_events[s_auto_count].idx = (uint8_t)idx;
    s_auto_events[s_auto_count].down = down ? 1 : 0;
    s_auto_count++;
  }
  fclose(f);

  /* Insertion sort by timestamp (scripts are small). */  for (int i = 1; i < s_auto_count; i++) {
    sim_auto_event_t ev = s_auto_events[i];
    int j = i - 1;
    while (j >= 0 && s_auto_events[j].ms > ev.ms) {
      s_auto_events[j + 1] = s_auto_events[j];
      j--;
    }
    s_auto_events[j + 1] = ev;
  }
  platform_log(PLATFORM_LOG_INFO, "input_sim", "autoplay loaded events=%d",
               s_auto_count);
}

static void sim_auto_apply(void) {
  if (s_auto_count <= 0)
    return;
  if (!s_auto_started) {
    s_auto_started = true;
    s_auto_start_ms = SDL_GetTicks();
  }
  uint32_t elapsed = SDL_GetTicks() - s_auto_start_ms;
  while (s_auto_pos < s_auto_count &&
         elapsed >= s_auto_events[s_auto_pos].ms) {
    const sim_auto_event_t *ev = &s_auto_events[s_auto_pos++];
    s_auto_held[ev->idx] = ev->down ? 1 : 0;
  }
  for (int i = 0; i < GAMEPAD_INPUT_MAX; i++) {
    if (s_auto_held[i] >= 0)
      s_state.values[i] = (uint8_t)s_auto_held[i];
  }
}

void hal_input_init(void) {
  memset(&s_state, 0, sizeof(s_state));
  sim_auto_load();
}

static uint8_t key_down(const uint8_t *keys, SDL_Scancode sc) {
  return keys[sc] ? 1 : 0;
}

void hal_input_poll(void) {
  SDL_PumpEvents();
  const uint8_t *keys = SDL_GetKeyboardState(NULL);

  s_state.values[GAMEPAD_INPUT_UP] = key_down(keys, SDL_SCANCODE_UP);
  s_state.values[GAMEPAD_INPUT_DOWN] = key_down(keys, SDL_SCANCODE_DOWN);
  s_state.values[GAMEPAD_INPUT_LEFT] = key_down(keys, SDL_SCANCODE_LEFT);
  s_state.values[GAMEPAD_INPUT_RIGHT] = key_down(keys, SDL_SCANCODE_RIGHT);

  s_state.values[GAMEPAD_INPUT_A] =
      (key_down(keys, SDL_SCANCODE_Z) || key_down(keys, SDL_SCANCODE_RETURN));
  s_state.values[GAMEPAD_INPUT_B] =
      (key_down(keys, SDL_SCANCODE_X) || key_down(keys, SDL_SCANCODE_BACKSPACE));

  s_state.values[GAMEPAD_INPUT_MENU] = key_down(keys, SDL_SCANCODE_M);
  s_state.values[GAMEPAD_INPUT_START] = key_down(keys, SDL_SCANCODE_S);
  s_state.values[GAMEPAD_INPUT_SELECT] = key_down(keys, SDL_SCANCODE_ESCAPE);

  s_state.values[GAMEPAD_INPUT_L] = key_down(keys, SDL_SCANCODE_Q);
  s_state.values[GAMEPAD_INPUT_R] = key_down(keys, SDL_SCANCODE_W);

  sim_auto_apply();
}

void hal_input_set_poll_period_ms(uint32_t period_ms) {
  (void)period_ms;
}

void hal_input_read(input_gamepad_state *out) {
  if (!out)
    return;
  *out = s_state;
}
