#include "hal_input.h"
#include "gamepad.h"

void hal_input_init(void) {
  gamepad_init();
}

void hal_input_read(input_gamepad_state *out) {
  gamepad_read(out);
}

void hal_input_poll(void) {
}

void hal_input_set_poll_period_ms(uint32_t period_ms) {
  gamepad_set_poll_period_ms(period_ms);
}
