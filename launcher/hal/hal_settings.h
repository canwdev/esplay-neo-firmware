#pragma once

#include <stdint.h>
#include "settings_types.h"

int hal_settings_init(void);
int hal_settings_load(Setting id, int32_t *v);
int hal_settings_save(Setting id, int32_t v);
char *hal_settings_load_str(Setting id);
int hal_settings_save_str(Setting id, const char *value);
void hal_settings_flush(void);
int hal_settings_factory_reset(void);
