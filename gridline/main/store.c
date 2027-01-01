// store.c -- settings kept through a power cut, in the ESP32's NVS.
#include "store.h"
#include "nvs.h"
#include "nvs_flash.h"

esp_err_t store_start(void)
{
    esp_err_t r = nvs_flash_init();
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) { nvs_flash_erase(); r = nvs_flash_init(); }
    return r;
}

void keep(const char *key, const void *d, size_t n)
{
    nvs_handle_t h;
    if (nvs_open("gridline", NVS_READWRITE, &h) != ESP_OK) return;
    if (d) nvs_set_blob(h, key, d, n); else nvs_erase_key(h, key);
    nvs_commit(h);
    nvs_close(h);
}

int kept(const char *key, void *d, size_t n)
{
    nvs_handle_t h;
    size_t m = n;
    if (nvs_open("gridline", NVS_READONLY, &h) != ESP_OK) return 0;
    int ok = nvs_get_blob(h, key, d, &m) == ESP_OK && m == n;
    nvs_close(h);
    return ok;
}
