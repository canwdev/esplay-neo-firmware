/**
 * @file settings.c
 * @brief Settings and System Utilities for ESP-IDF 5.5.1
 */

/*********************
 * INCLUDES
 *********************/
#include "settings.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <string.h>

/*********************
 * DEFINES
 *********************/
static const char *TAG = "settings";
#define NVS_NAMESPACE "esplay"

/**********************
 * TYPEDEFS
 **********************/
typedef enum {
  TypeInt,
  TypeStr,
} KeyType;

/**********************
 * STATIC VARIABLES
 **********************/
static nvs_handle_t handle; // Handle type changed to nvs_handle_t in modern IDF

#define SETTINGS_COMMIT_DELAY_MS 800
#define SETTINGS_STR_CACHE_MAX   320

static int32_t s_int_cache[SettingMax];
static bool s_int_cache_valid[SettingMax];
static char s_last_str[SETTINGS_STR_CACHE_MAX];
static int s_last_str_setting = -1;
static bool s_dirty;
static esp_timer_handle_t s_commit_timer;

static KeyType settings_types[SettingMax] = {
    TypeInt, TypeInt, TypeInt, TypeStr, TypeInt, TypeInt,
    TypeInt, TypeInt, TypeInt, TypeInt, TypeStr, TypeInt,
    TypeInt, TypeInt, TypeInt, TypeInt};

static const char *settings_keys[SettingMax] = {
    "volume",      "backlight", "playmode", "rom_name",
    "scale",       "wifi",      "scale_alg","ui_theme",
    "bl_timeout",  "music_arm", "music_path", "eq_preset",
    "music_meta",  "keep_chg_on", "sd_log",   "contrast"};

/**********************
 * GLOBAL FUNCTIONS
 **********************/

/**
 * @brief Initialize NVS settings
 */
static void settings_commit_timer_cb(void *arg) {
  (void)arg;
  settings_flush();
}

void settings_flush(void) {
  if (!s_dirty)
    return;
  if (nvs_commit(handle) == ESP_OK)
    s_dirty = false;
}

int settings_factory_reset(void) {
  if (s_commit_timer)
    esp_timer_stop(s_commit_timer);
  settings_flush();

  esp_err_t err = nvs_erase_all(handle);
  if (err != ESP_OK)
    return -1;
  err = nvs_commit(handle);
  if (err != ESP_OK)
    return -1;

  s_dirty = false;
  memset(s_int_cache_valid, 0, sizeof(s_int_cache_valid));
  memset(s_last_str, 0, sizeof(s_last_str));
  s_last_str_setting = -1;
  return 0;
}

static void settings_mark_dirty(void) {
  s_dirty = true;
  if (!s_commit_timer)
    return;
  esp_timer_stop(s_commit_timer);
  esp_timer_start_once(s_commit_timer,
                       (uint64_t)SETTINGS_COMMIT_DELAY_MS * 1000ULL);
}

int settings_init(void) {
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES ||
      err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    err = nvs_flash_init();
  }

  if (err != ESP_OK) {
    ESP_LOGE(TAG, "NVS Init failed: %s", esp_err_to_name(err));
    return -1;
  }

  err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "NVS Open failed: %s", esp_err_to_name(err));
    return -1;
  }

  memset(s_int_cache_valid, 0, sizeof(s_int_cache_valid));
  s_dirty = false;
  s_last_str_setting = -1;

  if (!s_commit_timer) {
    const esp_timer_create_args_t args = {
        .callback = settings_commit_timer_cb,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "settings_commit",
    };
    if (esp_timer_create(&args, &s_commit_timer) != ESP_OK)
      s_commit_timer = NULL;
  }

  return 0;
}

void settings_deinit(void) {
  if (s_commit_timer) {
    esp_timer_stop(s_commit_timer);
    esp_timer_delete(s_commit_timer);
    s_commit_timer = NULL;
  }
  settings_flush();
  nvs_close(handle);
  nvs_flash_deinit();
}

int settings_load(Setting setting, int32_t *value_out) {
  assert(setting < SettingMax && setting >= 0);
  assert(settings_types[setting] == TypeInt);

  esp_err_t err = nvs_get_i32(handle, settings_keys[setting], value_out);
  if (err == ESP_ERR_NVS_NOT_FOUND)
    return -1;
  if (err != ESP_OK)
    return -1;
  s_int_cache[setting] = *value_out;
  s_int_cache_valid[setting] = true;
  return 0;
}

int settings_save(Setting setting, int32_t value) {
  assert(setting < SettingMax && setting >= 0);
  assert(settings_types[setting] == TypeInt);

  if (s_int_cache_valid[setting] && s_int_cache[setting] == value)
    return 0;

  esp_err_t err = nvs_set_i32(handle, settings_keys[setting], value);
  if (err != ESP_OK)
    return -1;

  s_int_cache[setting] = value;
  s_int_cache_valid[setting] = true;

  if (s_commit_timer) {
    settings_mark_dirty();
    return 0;
  }
  return (nvs_commit(handle) == ESP_OK) ? 0 : -1;
}

char *settings_load_str(Setting setting) {
  size_t len;
  assert(setting < SettingMax && setting >= 0);
  assert(settings_types[setting] == TypeStr);

  // Get length
  if (nvs_get_str(handle, settings_keys[setting], NULL, &len) != ESP_OK) {
    return NULL;
  }

  char *value_out = malloc(len);
  if (!value_out)
    return NULL;

  if (nvs_get_str(handle, settings_keys[setting], value_out, &len) != ESP_OK) {
    free(value_out);
    return NULL;
  }

  return value_out;
}

int settings_save_str(Setting setting, const char *value) {
  assert(setting < SettingMax && setting >= 0);
  assert(settings_types[setting] == TypeStr);

  if (!value)
    return -1;
  if (setting == s_last_str_setting && strcmp(s_last_str, value) == 0)
    return 0;

  esp_err_t err = nvs_set_str(handle, settings_keys[setting], value);
  if (err != ESP_OK)
    return -1;

  if (setting == SettingMusicSessionPath && strlen(value) < sizeof(s_last_str)) {
    strcpy(s_last_str, value);
    s_last_str_setting = setting;
  }

  if (s_commit_timer) {
    settings_mark_dirty();
    return 0;
  }
  return (nvs_commit(handle) == ESP_OK) ? 0 : -1;
}

void system_application_set(int slot) {
  const esp_partition_t *partition = esp_partition_find_first(
      ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_MIN + slot, NULL);

  if (partition != NULL) {
    esp_err_t err = esp_ota_set_boot_partition(partition);
    if (err != ESP_OK) {
      ESP_LOGE(TAG, "OTA Boot Partition set failed: %s", esp_err_to_name(err));
      abort();
    }
  }
}

/**********************
 * UTIL FUNCTIONS
 **********************/

/**
 * @brief Get filename from path using standard string functions
 */
char *system_util_GetFileName(const char *path) {
  const char *last_slash = strrchr(path, '/');
  const char *start = (last_slash) ? last_slash + 1 : path;
  return strdup(start);
}

/**
 * @brief Get file extension (including '.')
 */
char *system_util_GetFileExtenstion(const char *path) {
  const char *last_dot = strrchr(path, '.');
  if (!last_dot)
    return strdup("");
  return strdup(last_dot);
}

/**
 * @brief Get filename without extension
 */
char *system_util_GetFileNameWithoutExtension(const char *path) {
  char *full_name = system_util_GetFileName(path);
  char *last_dot = strrchr(full_name, '.');

  if (last_dot) {
    *last_dot = '\0'; // Terminate string at the dot
  }

  // We re-strdup to shrink the allocation to the new size
  char *result = strdup(full_name);
  free(full_name);
  return result;
}
