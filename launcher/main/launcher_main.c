/* Esplay Launcher Main File */
#include "esp_err.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal_audio.h"
#include "hal_display.h"
#include "hal_input.h"
#include "hal_power.h"
#include "hal_settings.h"
#include "hal_storage.h"
#include "input_bridge.h"
#include "platform_mem.h"
#include "platform_log.h"
#include "preview_audio.h"
#include "preview_image_decode.h"
#include "lvgl.h"
#include "ui_app.h"
#include "ui_home.h"
#include "ui_chrome.h"
#include "ui_settings.h"
#include "ui_font.h"
#include "ui_theme.h"
#include "ui_backlight.h"

static const char *TAG = "launcher";

ui_state_t g_ui = {0};
#if CONFIG_PM_ENABLE
static esp_pm_lock_handle_t s_display_no_sleep_lock;
static bool s_display_no_sleep_lock_held;
#endif

#ifdef __GNUC__
__attribute__((weak)) void app_init(void) {
}

__attribute__((weak)) void app_tick(void) {
}
#else
void app_init(void) {
}

void app_tick(void) {
}
#endif

#define MAIN_LOOP_MAX_DELAY_ACTIVE_MS 20
#define MAIN_LOOP_MAX_DELAY_SEMI_MS   50
#define MAIN_LOOP_MAX_DELAY_OFF_MS    50

void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map) {
  if (!ui_backlight_is_off())
    hal_display_flush(area->x1, area->y1, area->x2, area->y2, px_map);
  lv_display_flush_ready(disp);
}

static uint32_t lvgl_get_tick_ms(void) {
  return (uint32_t)(esp_timer_get_time() / 1000);
}

static void init_power_management(void) {
#if CONFIG_PM_ENABLE
  const esp_pm_config_t pm_config = {
      .max_freq_mhz = 160,
      .min_freq_mhz = 80,
      .light_sleep_enable = true,
  };
  ESP_ERROR_CHECK(esp_pm_configure(&pm_config));
  ESP_ERROR_CHECK(esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "lcd_visible",
                                     &s_display_no_sleep_lock));
  ESP_ERROR_CHECK(esp_pm_lock_acquire(s_display_no_sleep_lock));
  s_display_no_sleep_lock_held = true;
#endif
}

static void sync_display_light_sleep_lock(void) {
#if CONFIG_PM_ENABLE
  bool display_is_truly_off = ui_backlight_is_off();
  if (display_is_truly_off && s_display_no_sleep_lock_held) {
    ESP_ERROR_CHECK(esp_pm_lock_release(s_display_no_sleep_lock));
    s_display_no_sleep_lock_held = false;
  } else if (!display_is_truly_off && !s_display_no_sleep_lock_held) {
    ESP_ERROR_CHECK(esp_pm_lock_acquire(s_display_no_sleep_lock));
    s_display_no_sleep_lock_held = true;
  }
#endif
}

static void init_system_components(void) {
  ESP_LOGI(TAG, "Hardware init start");
  init_power_management();
  hal_settings_init();
  hal_power_init();
  hal_display_init();
  hal_input_init();
  hal_audio_init();
  ESP_LOGI(TAG, "Hardware init ok: psram=%uKB free_heap=%uKB",
           (unsigned)(platform_psram_size() / 1024),
           (unsigned)(platform_free_heap() / 1024));
}

static void init_lvgl_display(void) {
  ESP_LOGI(TAG, "Initializing LVGL library");
  lv_init();
  ui_theme_init();
  ui_settings_load_persisted();

  lv_display_t *disp = lv_display_create(HAL_DISPLAY_WIDTH, HAL_DISPLAY_HEIGHT);

  static lv_color_t buf1[HAL_DISPLAY_HEIGHT * HAL_DISPLAY_WIDTH / 10];
  static lv_color_t buf2[HAL_DISPLAY_HEIGHT * HAL_DISPLAY_WIDTH / 10];
  lv_display_set_buffers(disp, buf1, buf2, sizeof(buf1),
                         LV_DISPLAY_RENDER_MODE_PARTIAL);

  lv_display_set_flush_cb(disp, lvgl_flush_cb);
  lv_display_set_default(disp);
  ui_font_apply_display(disp);
  image_decode_init();

  lv_indev_t *indev = lv_indev_create();
  if (!indev) {
    ESP_LOGE(TAG, "Failed to create LVGL input device");
    return;
  }
  lv_indev_set_type(indev, LV_INDEV_TYPE_KEYPAD);
  lv_indev_set_read_cb(indev, input_bridge_lvgl_read);
  g_ui.input_device = indev;

  lv_tick_set_cb(lvgl_get_tick_ms);

  g_ui.screen = lv_obj_create(NULL);
  lv_screen_load(g_ui.screen);

  g_ui.input_group = lv_group_create();
  lv_group_set_default(g_ui.input_group);
  lv_indev_set_group(g_ui.input_device, g_ui.input_group);

  ui_backlight_init();
  input_bridge_init();
}

static void init_ui(void) {
  bool sd_ok = hal_storage_mount();
  if (sd_ok && ui_settings_sd_log_enabled() &&
      !platform_log_set_sd_enabled(true))
    ESP_LOGW(TAG, "SD logging enabled in settings, but log file could not open");
  ESP_LOGI(TAG, "Storage %s", sd_ok ? "mounted" : "mount failed");
  preview_audio_restore_persisted_session();
  ui_home_create();
}

static uint32_t main_loop_max_delay_ms(void) {
  if (ui_backlight_is_off())
    return MAIN_LOOP_MAX_DELAY_OFF_MS;
  if (ui_backlight_is_semi_off())
    return MAIN_LOOP_MAX_DELAY_SEMI_MS;
  return MAIN_LOOP_MAX_DELAY_ACTIVE_MS;
}

static void run_main_loop(void) {
  TickType_t xLast = xTaskGetTickCount();
  while (1) {
    app_tick();
    input_bridge_poll();
    sync_display_light_sleep_lock();
    hal_power_set_screen_off(ui_backlight_is_off());

    uint32_t delay = main_loop_max_delay_ms();
    if (!ui_backlight_is_off()) {
      uint32_t time_till_next = lv_timer_handler();
      if (time_till_next != 0 && time_till_next < delay)
        delay = time_till_next;
    }
    if (delay == 0)
      delay = 1;
    vTaskDelay(pdMS_TO_TICKS(delay));

    if (!ui_backlight_is_on())
      continue;

    TickType_t xNow = xTaskGetTickCount();
    if ((xNow - xLast) > pdMS_TO_TICKS(2000)) {
      ui_chrome_update_battery();
      xLast = xNow;
    }
  }
}

void app_main(void) {
  init_system_components();
  init_lvgl_display();
  init_ui();
  app_init();
  ESP_LOGI(TAG, "LAUNCHER_READY page=%d free_heap=%uKB psram=%uKB",
           (int)g_ui.current_page, (unsigned)(platform_free_heap() / 1024),
           (unsigned)(platform_psram_size() / 1024));
  run_main_loop();
}
