#include "power.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "gamepad.h"
#include "sdkconfig.h"

// New ADC headers for 5.x
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"

static const char *TAG = "power";

static bool input_battery_initialized = false;
static float adc_value = 0.0f;
static volatile float forced_adc_value = 0.0f;
static volatile bool battery_monitor_enabled = true;
static volatile bool s_screen_off = false;

static battery_state s_cached_battery;
static TickType_t s_cached_tick;
static volatile bool s_cached_valid = false;
static SemaphoreHandle_t s_battery_lock = NULL;
static TaskHandle_t s_battery_monitor_task = NULL;

/* Debounced/latched charger status. The Li-ion charger can drop back from
 * FULL_CHARGED to CHARGING for a while when the device load keeps the cell
 * near the recharge threshold. Latch FULL until USB is unplugged so the UI
 * and status LED do not oscillate at end of charge. */
static charging_state s_charge_status = NO_CHRG;
static charging_state s_charge_candidate = NO_CHRG;
static int s_charge_candidate_count = 0;
static int s_full_streak = 0;
static bool s_charge_status_valid = false;
static bool s_full_latched = false;
/* Debounced USB VBUS presence, independent of charger state. */
static volatile bool s_usb_present = false;
static bool s_usb_candidate = false;
static int s_usb_candidate_count = 0;
static bool s_usb_present_valid = false;
static charging_state s_logged_raw = NO_CHRG;
static charging_state s_logged_final = NO_CHRG;
static bool s_logged_usb = false;
static bool s_logged_valid = false;

/* Activity/BUSY indication (e.g. SD card transactions). */
static volatile bool s_activity_seen = false;
static volatile uint32_t s_activity_last_ms = 0;
#define ACTIVITY_HOLD_MS 250u
#define ACTIVITY_BLINK_HALF_MS 125u
#define LOW_BATT_BLINK_HALF_MS 500u

static uint32_t power_now_ms(void) {
  return (uint32_t)(esp_timer_get_time() / 1000);
}

void system_activity_notify(void) {
  s_activity_last_ms = power_now_ms();
  s_activity_seen = true;
  if (s_battery_monitor_task)
    xTaskNotifyGive(s_battery_monitor_task);
}

// ADC Handles for 5.5.1
static adc_oneshot_unit_handle_t adc1_handle;
static adc_cali_handle_t adc1_cali_handle = NULL;
static bool do_calibration = false;

/**
 * @brief Enter Deep Sleep. Wakes up on MENU button press.
 */
void system_sleep() {
  ESP_LOGI(TAG, "Preparing for deep sleep...");

  input_gamepad_state joystick;
  gamepad_read(&joystick);

  // Wait for MENU button release to avoid immediate wakeup
  while (joystick.values[GAMEPAD_INPUT_MENU]) {
    vTaskDelay(pdMS_TO_TICKS(10));
    gamepad_read(&joystick);
  }

  // Configure wakeup: MENU button pulls to GND (0)
  // Ensure MENU is defined as an RTC_GPIO in your config
  esp_err_t err = esp_sleep_enable_ext0_wakeup(MENU, 0);

  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Sleep config failed: %s", esp_err_to_name(err));
    return;
  }

  vTaskDelay(pdMS_TO_TICKS(100));
  esp_deep_sleep_start();
}

void esplay_system_init() {
  if (rtc_gpio_is_valid_gpio(MENU)) {
    rtc_gpio_deinit(MENU);
  }
}

void system_led_set(int state) { gpio_set_level(LED1, state); }

bool usb_present_raw(void) {
  // Keep the board's existing polarity: high means USB/VBUS is present.
  return gpio_get_level(USB_PLUG_PIN) != 0;
}

charging_state getChargeStatus() {
  if (!usb_present_raw())
    return NO_CHRG;

  if (!gpio_get_level(CHRG_STATE_PIN))
    return CHARGING;

  return FULL_CHARGED;
}

static void battery_update_charge_status(void) {
  bool raw_usb = usb_present_raw();
  bool raw_chrg_low = gpio_get_level(CHRG_STATE_PIN) == 0;

  if (!s_usb_present_valid) {
    s_usb_present = false;
    s_usb_candidate = raw_usb;
    s_usb_candidate_count = raw_usb ? 1 : 0;
    s_usb_present_valid = true;
  } else if (raw_usb == s_usb_present) {
    s_usb_candidate = raw_usb;
    s_usb_candidate_count = 0;
  } else if (raw_usb == s_usb_candidate) {
    if (++s_usb_candidate_count >= 2) {
      s_usb_present = raw_usb;
      s_usb_candidate_count = 0;
    }
  } else {
    s_usb_candidate = raw_usb;
    s_usb_candidate_count = 1;
  }

  charging_state raw;
  if (!s_usb_present)
    raw = NO_CHRG;
  else
    raw = raw_chrg_low ? CHARGING : FULL_CHARGED;

  charging_state next = s_charge_status;

  if (raw == FULL_CHARGED)
    s_full_streak++;
  else
    s_full_streak = 0;

  if (!s_charge_status_valid) {
    next = raw;
    s_charge_candidate = raw;
    s_charge_candidate_count = 0;
    s_charge_status_valid = true;
  } else if (raw == s_charge_status) {
    s_charge_candidate = raw;
    s_charge_candidate_count = 0;
  } else if (raw == s_charge_candidate) {
    if (++s_charge_candidate_count >= 2) {
      next = raw;
      s_charge_candidate_count = 0;
    }
  } else {
    s_charge_candidate = raw;
    s_charge_candidate_count = 1;
  }

  if (next == NO_CHRG)
    s_full_latched = false;
  if (s_full_latched) {
    next = FULL_CHARGED;
  } else if (s_full_streak >= 2) {
    /* Two consecutive FULL seconds: charger has finished charging; ignore
     * subsequent FULL/CHARGING bounce until unplug. */
    next = FULL_CHARGED;
    s_full_latched = true;
  }

  s_charge_status = next;

  if (!s_logged_valid || raw != s_logged_raw ||
      s_usb_present != s_logged_usb ||
      s_charge_status != s_logged_final) {
    ESP_LOGI(TAG, "charger usb=%d chrg=%d stable_usb=%d raw=%d final=%d",
             raw_usb ? 1 : 0, raw_chrg_low ? 1 : 0,
             s_usb_present ? 1 : 0, (int)raw, (int)s_charge_status);
    s_logged_raw = raw;
    s_logged_final = s_charge_status;
    s_logged_usb = s_usb_present;
    s_logged_valid = true;
  }
}

static void battery_monitor_task(void *pvParameters) {
  (void)pvParameters;
  bool low_batt = false;
  uint32_t last_batt_read = power_now_ms() - 1000u;

  while (true) {
    uint32_t now = power_now_ms();
    if (battery_monitor_enabled && (uint32_t)(now - last_batt_read) >= 1000u) {
      last_batt_read = now;
      battery_update_charge_status();
      battery_state battery;
      battery_level_read(&battery);

      /* Low-battery warning with hysteresis; charging/full is shown instead
       * while plugged in. */
      if (s_charge_status == NO_CHRG) {
        if (!low_batt) {
          if (battery.percentage <= 2)
            low_batt = true;
        } else if (battery.percentage >= 5) {
          low_batt = false;
        }
      } else {
        low_batt = false;
      }
    }

    bool busy = false;
    if (s_activity_seen) {
      uint32_t last = s_activity_last_ms;
      busy = (uint32_t)(now - last) <= ACTIVITY_HOLD_MS;
    }

    bool led;
    if (busy) {
      /* Regular 4 Hz blink while disk/system activity is recent. */
      led = ((now / ACTIVITY_BLINK_HALF_MS) & 1u) != 0;
    } else if (s_charge_status_valid && s_charge_status == CHARGING) {
      led = true;
    } else if (low_batt) {
      /* Regular 1 Hz low-battery blink. */
      led = ((now / LOW_BATT_BLINK_HALF_MS) & 1u) != 0;
    } else {
      led = false;
    }
    system_led_set(led ? 1 : 0);
    /* SD activity is brief and can happen between the slow battery checks.
     * Wake promptly on activity, then keep the LED phase accurate while busy. */
    uint32_t poll_ms = busy ? 50u
                            : (s_screen_off ? (s_usb_present ? 1000u : 5000u)
                                            : 1000u);
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(poll_ms));
  }
}

void battery_level_init() {
  // 1. GPIO Configuration
  gpio_config_t power_io_cfg = {
      .pin_bit_mask = (1ULL << LED1),
      .mode = GPIO_MODE_OUTPUT,
      .pull_up_en = 0,
      .pull_down_en = 0,
  };
  gpio_config(&power_io_cfg);

  /* USB detect is active-high and already biased by the external VBUS
   * divider/pulldown. Keep the internal pull-up off: it raises the unplugged
   * level near the logic threshold and causes intermittent false "plugged"
   * readings (and false dark-screen wakes). */
  gpio_config_t usb_io_cfg = {
      .pin_bit_mask = (1ULL << USB_PLUG_PIN),
      .mode = GPIO_MODE_INPUT,
      .pull_up_en = 0,
      .pull_down_en = 0,
  };
  gpio_config(&usb_io_cfg);

  /* CHRG is an active-low open-drain charger output and needs a pull-up. */
  gpio_config_t chrg_io_cfg = {
      .pin_bit_mask = (1ULL << CHRG_STATE_PIN),
      .mode = GPIO_MODE_INPUT,
      .pull_up_en = 1,
      .pull_down_en = 0,
  };
  gpio_config(&chrg_io_cfg);

  // 2. ADC Oneshot Unit Init
  adc_oneshot_unit_init_cfg_t init_config1 = {
      .unit_id = ADC_UNIT_1,
      .ulp_mode = ADC_ULP_MODE_DISABLE,
  };
  ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_config1, &adc1_handle));

  // 3. ADC Channel Config
  adc_oneshot_chan_cfg_t config = {
      .bitwidth = ADC_BITWIDTH_DEFAULT,
      .atten = ADC_ATTEN_DB_12,
  };
  ESP_ERROR_CHECK(adc_oneshot_config_channel(adc1_handle, ADC_PIN, &config));

  // 4. Calibration Init (Line Fitting is standard for ESP32/ESP32-S3)
  adc_cali_line_fitting_config_t cali_config = {
      .unit_id = ADC_UNIT_1,
      .atten = ADC_ATTEN_DB_12,
      .bitwidth = ADC_BITWIDTH_DEFAULT,
#if CONFIG_IDF_TARGET_ESP32
      .default_vref = 1100,
#endif
  };

  if (adc_cali_create_scheme_line_fitting(&cali_config, &adc1_cali_handle) ==
      ESP_OK) {
    do_calibration = true;
  }

  s_battery_lock = xSemaphoreCreateMutex();
  if (!s_battery_lock) {
    ESP_LOGE(TAG, "Failed to create battery lock");
    return;
  }

  input_battery_initialized = true;
  xTaskCreatePinnedToCore(&battery_monitor_task, "bat_task", 3072, NULL, 5,
                          &s_battery_monitor_task, 1);
}

void battery_level_read(battery_state *out_state) {
  if (!input_battery_initialized || !out_state || !s_battery_lock)
    return;
  if (xSemaphoreTake(s_battery_lock, portMAX_DELAY) != pdTRUE)
    return;

  TickType_t now = xTaskGetTickCount();
  if (s_cached_valid &&
      (TickType_t)(now - s_cached_tick) < pdMS_TO_TICKS(1000)) {
    *out_state = s_cached_battery;
    xSemaphoreGive(s_battery_lock);
    return;
  }

  const int sampleCount = 4;
  int total_voltage_mv = 0;
  int valid_samples = 0;

  for (int i = 0; i < sampleCount; ++i) {
    int raw = 0, voltage_mv = 0;
    if (adc_oneshot_read(adc1_handle, ADC_PIN, &raw) != ESP_OK)
      continue;

    if (do_calibration) {
      if (adc_cali_raw_to_voltage(adc1_cali_handle, raw, &voltage_mv) != ESP_OK)
        continue;
    } else {
      voltage_mv = (raw * 3300) / 4095;
    }
    total_voltage_mv += voltage_mv;
    valid_samples++;
  }

  if (valid_samples == 0) {
    if (s_cached_valid)
      *out_state = s_cached_battery;
    else
      *out_state = (battery_state){0};
    xSemaphoreGive(s_battery_lock);
    return;
  }

  float adcSample =
      (total_voltage_mv / (float)valid_samples) / 1000.0f;

  // Rolling average filter
  if (adc_value == 0.0f)
    adc_value = adcSample;
  else
    adc_value = (adc_value * 0.9f) + (adcSample * 0.1f);

  // Voltage Divider Calculation (Assuming R1=100k, R2=100k)
  const float Vs =
      (forced_adc_value > 0.0f) ? forced_adc_value : (adc_value * 2.0f);

  const float FullVoltage = 4.1f;
  const float EmptyVoltage = 3.4f;

  battery_state result = {0};
  result.millivolts = (int)(Vs * 1000);
  result.percentage =
      (int)((Vs - EmptyVoltage) / (FullVoltage - EmptyVoltage) * 100.0f);

  if (result.percentage > 100)
    result.percentage = 100;
  if (result.percentage < 0)
    result.percentage = 0;

  result.state = s_charge_status_valid ? s_charge_status : getChargeStatus();
  result.usb_present = s_usb_present;
  s_cached_battery = result;
  s_cached_tick = now;
  s_cached_valid = true;
  *out_state = result;
  xSemaphoreGive(s_battery_lock);
}

void battery_level_force_voltage(float volts) { forced_adc_value = volts; }

void battery_monitor_screen_off_set(bool screen_off) {
  if (s_screen_off == screen_off)
    return;
  s_screen_off = screen_off;
  if (s_battery_monitor_task)
    xTaskNotifyGive(s_battery_monitor_task);
}

void battery_monitor_enabled_set(int value) {
  battery_monitor_enabled = (bool)value;
}
