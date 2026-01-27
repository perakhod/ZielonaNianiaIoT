#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void ble_config_start(void);
void ble_config_stop(void);
bool ble_config_is_running(void);

#ifdef __cplusplus
}
#endif
