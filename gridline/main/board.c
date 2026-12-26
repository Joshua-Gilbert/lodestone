// board.c -- see board.h.  Pin variants after pschatzmann/arduino-audiokit's board files (ai_thinker_es8388_5,
// _es8388_7); the header (IO0, IO5, IO18, IO19, IO21, IO22, IO23, TX0, RX0, 3V3, GND) after the V2.2 board.
#include "board.h"
#include <stdio.h>
#include "sdkconfig.h"

#if CONFIG_GRIDLINE_BOARD_AC101
#error "GRIDLINE stage 1 has no AC101 driver yet: choose an ES8388 module in menuconfig, or add one"
#endif

const board_t board = {
#if CONFIG_GRIDLINE_BOARD_ES8388_V7
    .name = "A1S ES8388 variant 7",
    .mclk = 0, .bck = 5, .ws = 25, .dout = 26, .din = 35,
    .sda = 18, .scl = 23,
#else
    .name = "A1S ES8388 variant 5",
    .mclk = 0, .bck = 27, .ws = 25, .dout = 26, .din = 35,
    .sda = 33, .scl = 32,
#endif
    .codec_addr = 0x10,
    .rm = CONFIG_GRIDLINE_PIN_RM,
    .fr = CONFIG_GRIDLINE_PIN_FR,
    .shk = CONFIG_GRIDLINE_PIN_SHK,
    .pa = CONFIG_GRIDLINE_PIN_PA,
    .pd = CONFIG_GRIDLINE_PIN_PD,
#if CONFIG_GRIDLINE_LCD
    .lcd_sda = CONFIG_GRIDLINE_PIN_SDA,
    .lcd_scl = CONFIG_GRIDLINE_PIN_SCL,
#else
    .lcd_sda = -1,
    .lcd_scl = -1,
#endif
};

esp_err_t board_check_pins(void)
{
    const int taken[] = {board.mclk, board.bck, board.ws, board.dout, board.din, board.sda, board.scl,
                         1, 3,                  // console UART
                         2, 12, 15,             // strapping (and the SD card's)
                         6, 7, 8, 9, 10, 11,    // flash
                         16, 17};               // PSRAM
    const int mine[] = {board.rm, board.fr, board.shk, board.pd, board.lcd_sda, board.lcd_scl, board.pa};
    const char *names[] = {"RM", "F/R", "SHK", "PD", "SDA", "SCL", "amplifier enable"};
    const int output[] = {1, 1, 0, 1, 1, 1, 1};
    const int n = sizeof mine / sizeof mine[0];
    esp_err_t r = ESP_OK;
    for (int i = 0; i < n; i++) {
        if (mine[i] < 0) continue;
        if (!GPIO_IS_VALID_GPIO(mine[i])) { printf("pin check: %s IO%d is not a GPIO\n", names[i], mine[i]); r = ESP_FAIL; }
        if (output[i] && !GPIO_IS_VALID_OUTPUT_GPIO(mine[i])) {
            printf("pin check: %s IO%d can't be an output\n", names[i], mine[i]);
            r = ESP_FAIL;
        }
        for (unsigned j = 0; j < sizeof taken / sizeof taken[0]; j++)
            if (mine[i] == taken[j]) { printf("pin check: %s IO%d is in use on this board\n", names[i], mine[i]); r = ESP_FAIL; }
        for (int j = 0; j < i; j++)
            if (mine[j] >= 0 && mine[i] == mine[j]) {
                printf("pin check: %s and %s share IO%d\n", names[j], names[i], mine[i]);
                r = ESP_FAIL;
            }
    }
    return r;
}

void board_slic_init(int fr_rest)
{
    gpio_set_level(board.rm, 0);                    // (the level is latched before the pin drives)
    gpio_set_level(board.fr, fr_rest);
    gpio_config_t out = {
        .pin_bit_mask = (1ULL << board.rm) | (1ULL << board.fr),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&out);
    gpio_set_level(board.rm, 0);
    gpio_set_level(board.fr, fr_rest);

    gpio_config_t in = {                            // pulled toward on-hook, so SHK unwired reads on-hook
        .pin_bit_mask = 1ULL << board.shk,
        .mode = GPIO_MODE_INPUT,
#if CONFIG_GRIDLINE_SHK_INVERTED
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
#else
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
#endif
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&in);

    if (board.pd >= 0) {                            // RM and F/R are driven low above, so now let the SLIC run:
                                                    // the carrier's R7 holds PD low (SLIC off) until IO18 goes low
        gpio_set_level(board.pd, 0);
        gpio_config_t pd = {.pin_bit_mask = 1ULL << board.pd, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&pd);
        gpio_set_level(board.pd, 0);
    }

    if (board.pa >= 0) {                            // the speaker amplifier off: nothing goes to the speakers
        gpio_set_level(board.pa, 0);
        gpio_config_t pa = {
            .pin_bit_mask = 1ULL << board.pa,
            .mode = GPIO_MODE_OUTPUT,
        };
        gpio_config(&pa);
        gpio_set_level(board.pa, 0);
    }
}

void board_slic_safe(void)                      // RM low and, where PD is wired, the SLIC powered down
{
    gpio_set_level(board.rm, 0);
    gpio_config_t rm = {.pin_bit_mask = 1ULL << board.rm, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&rm);
    gpio_set_level(board.rm, 0);
    if (board.pd >= 0) {
        gpio_set_level(board.pd, 1);
        gpio_config_t pd = {.pin_bit_mask = 1ULL << board.pd, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&pd);
        gpio_set_level(board.pd, 1);
    }
}

void board_slic_power(int on)
{
    if (board.pd >= 0) gpio_set_level(board.pd, on ? 0 : 1);
}

int board_shk(void)                             // 1 = off-hook
{
#if CONFIG_GRIDLINE_SHK_INVERTED
    return !gpio_get_level(board.shk);
#else
    return gpio_get_level(board.shk);
#endif
}

esp_err_t board_i2c_init(i2c_master_bus_handle_t *bus)
{
    i2c_master_bus_config_t c = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = board.sda,
        .scl_io_num = board.scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    return i2c_new_master_bus(&c, bus);
}

// The A1S label code isn't always printed, and the codec sits under the module's shield, so when the codec isn't
// where the chosen variant puts it, look where the other variants put theirs.  Runs only before the SLIC can ring.
void board_codec_scan(void)
{
    static const struct { int sda, scl; uint8_t addr; const char *what, *choice; } where[] = {
        {33, 32, 0x10, "ES8388 on IO33/IO32", "ES8388, variant 5"},
        {18, 23, 0x10, "ES8388 on IO18/IO23", "ES8388, variant 7"},
        {33, 32, 0x1A, "AC101 on IO33/IO32", "AC101 (needs a driver)"},
    };
    int found = 0;
    printf("looking for the codec on the other variants' pins:\n");
    for (unsigned i = 0; i < sizeof where / sizeof where[0]; i++) {
        i2c_master_bus_config_t c = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = where[i].sda,
            .scl_io_num = where[i].scl,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        i2c_master_bus_handle_t bus;
        if (i2c_new_master_bus(&c, &bus) != ESP_OK) continue;
        int ok = i2c_master_probe(bus, where[i].addr, 100) == ESP_OK;
        i2c_del_master_bus(bus);
        printf("  %-22s 0x%02X: %s\n", where[i].what, where[i].addr, ok ? "FOUND" : "no");
        if (ok) { printf("  -> menuconfig > GRIDLINE > A1S module: %s\n", where[i].choice); found = 1; }
    }
    if (!found) printf("  nothing: check the board's power and that nothing on the header holds IO18 or IO23\n");
}
