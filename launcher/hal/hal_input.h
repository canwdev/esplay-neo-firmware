#pragma once

#include <stdint.h>
#include "input_types.h"

void hal_input_init(void);
void hal_input_read(input_gamepad_state *out);
void hal_input_poll(void);
void hal_input_set_poll_period_ms(uint32_t period_ms);
