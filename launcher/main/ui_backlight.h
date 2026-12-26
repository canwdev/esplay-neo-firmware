#ifndef UI_BACKLIGHT_H
#define UI_BACKLIGHT_H

#include <stdbool.h>
#include <stdint.h>

/**
 * Initialize global backlight management.
 */
void ui_backlight_init(void);

/**
 * Periodic processing for auto-timeout.
 */
void ui_backlight_process(void);

/**
 * Reset the inactivity timer.
 */
void ui_backlight_refresh_timeout(void);

/**
 * Explicitly set backlight state.
 */
void ui_backlight_set_on(bool on);

/**
 * Check whether the backlight is fully on (not semi-off).
 */
bool ui_backlight_is_on(void);

/**
 * Check whether the backlight is in semi-off state (dimmed before off or
 * dimmed while plugged in).
 */
bool ui_backlight_is_semi_off(void);

/**
 * Check whether the backlight is fully off (screen completely dark).
 */
bool ui_backlight_is_off(void);

/**
 * Toggle backlight state manually.
 */
void ui_backlight_toggle(void);

/**
 * Set backlight timeout in seconds.
 */
void ui_backlight_set_timeout(int32_t seconds);

/** Update cached brightness without touching NVS (settings UI only). */
void ui_backlight_set_brightness_cache(uint8_t pct);

/** Keep the screen on while USB power is connected. */
void ui_backlight_set_keep_on_charging(bool enabled);

#endif
