// store.h -- settings kept through a power cut.
#pragma once
#include <stddef.h>
#include "esp_err.h"

esp_err_t store_start(void);                            // before the others; again does no harm
void keep(const char *key, const void *d, size_t n);    // d NULL: forget it
int kept(const char *key, void *d, size_t n);           // 1 if it was there, and n bytes
