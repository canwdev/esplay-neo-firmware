#pragma once

#include "input_types.h"

void hal_input_init(void);
void hal_input_read(input_gamepad_state *out);
void hal_input_poll(void);
