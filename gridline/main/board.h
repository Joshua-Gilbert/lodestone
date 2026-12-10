// board.h -- the Audio Kit's pins for the chosen A1S module, the SLIC's control lines, and the codec's I2C bus.
#pragma once
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_err.h"

typedef struct {
    const char *name;
    int mclk, bck, ws, dout, din;       // I2S
    int sda, scl;                       // codec control
    uint8_t codec_addr;
    int rm, fr, shk, pa;                // SLIC and amplifier
} board_t;

extern const board_t board;

esp_err_t board_check_pins(void);       // the SLIC's pins clear of the codec's and the strapping pins
void board_slic_init(int fr_rest);      // RM low and F/R at rest before they become outputs; SHK an input
int board_shk(void);
esp_err_t board_i2c_init(i2c_master_bus_handle_t *bus);
void board_codec_scan(void);            // look for every A1S variant's codec and say which menuconfig choice fits

static inline void board_slic_set(int rm, int fr)
{
    gpio_set_level(board.rm, rm);
    gpio_set_level(board.fr, fr);
}
