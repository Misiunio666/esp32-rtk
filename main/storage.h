#pragma once

#include <stdbool.h>
#include "esp_err.h"

#define STORAGE_MOUNT_POINT "/sdcard"

esp_err_t storage_mount(void);
bool storage_is_mounted(void);
