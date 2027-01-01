#ifndef GAMEPAD_H
#define GAMEPAD_H

#include <stdbool.h>
#include <stdint.h>
#include "input_types.h"

#ifdef CONFIG_ESPLAY20_HW
#define A 32
#define B 33
#define START 36
#define SELECT 0
#define IO_Y ADC1_CHANNEL_7
#define IO_X ADC1_CHANNEL_6
#define MENU 13
#endif

#define L_BTN 36
#define R_BTN 34
#define MENU 35

// I2C Configuration
#define I2C_SDA 21
#define I2C_SCL 22
#define I2C_MASTER_FREQUENCY 100000
#define I2C_PORT I2C_NUM_0
#define I2C_ADDR_KEYPAD 0x20

void gamepad_init();
void input_gamepad_terminate();
void gamepad_read(input_gamepad_state *out_state);
void gamepad_set_poll_period_ms(uint32_t period_ms);
input_gamepad_state gamepad_input_read_raw();

#endif
