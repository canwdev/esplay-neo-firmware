#include "preview.h"
#include "preview_audio.h"
#include "preview_bmp.h"
#ifdef TARGET_ESP32
#include "preview_emulator.h"
#endif
#include "preview_text.h"

static const preview_app_t *s_apps[] = {
    &preview_audio_app,
    &preview_bmp_app,
#ifdef TARGET_ESP32
    &preview_emulator_app,
#endif
    &preview_text_app,
};

static const preview_app_t *s_active;

const preview_app_t *preview_app_for_path(const char *path) {
  if (!path)
    return NULL;
  for (size_t i = 0; i < sizeof(s_apps) / sizeof(s_apps[0]); i++) {
    if (s_apps[i]->can_open(path))
      return s_apps[i];
  }
  return NULL;
}

bool preview_can_open(const char *path) {
  return preview_app_for_path(path) != NULL;
}

bool preview_open_for_path(const char *path, preview_open_args_t *args) {
  const preview_app_t *app = preview_app_for_path(path);
  if (!app)
    return false;
  if (app->open(path, args)) {
    s_active = app;
    return true;
  }
  return false;
}

void preview_close(void) {
  if (!s_active)
    return;
  s_active->close();
  s_active = NULL;
}

bool preview_is_active(void) { return s_active != NULL; }

void preview_set_active(const preview_app_t *app) { s_active = app; }

bool preview_on_key(const input_gamepad_state *gp, const bool edge[]) {
  if (!s_active || !s_active->on_key)
    return false;
  return s_active->on_key(gp, edge);
}

void preview_on_timer(void) {
  if (s_active && s_active->on_timer)
    s_active->on_timer();
}

const char *preview_current_path(void) {
  if (!s_active || !s_active->current_path)
    return NULL;
  return s_active->current_path();
}
