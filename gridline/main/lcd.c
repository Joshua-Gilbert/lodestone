// lcd.c -- see lcd.h.  The usual backpack wiring: PCF8574 P0 RS, P1 RW, P2 E, P3 backlight, P4-P7 D4-D7, so the
// HD44780 runs in 4-bit mode, one nibble per E pulse.
#include "lcd.h"
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "gridline.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#if CONFIG_GRIDLINE_LCD

#define RS 0x01
#define EN 0x04
#define BL 0x08

static i2c_master_bus_handle_t bus;
static i2c_master_dev_handle_t dev;
static uint8_t addr;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static lcd_status_t shown, latest;

static esp_err_t nibble(uint8_t nib, uint8_t rs)
{
    uint8_t b = (uint8_t)((nib << 4) | BL | rs);
    uint8_t seq[2] = {(uint8_t)(b | EN), b};       // E high, then low: the falling edge latches the nibble
    return i2c_master_transmit(dev, seq, 2, 50);
}

static esp_err_t byte_out(uint8_t v, uint8_t rs)
{
    esp_err_t r = nibble(v >> 4, rs);
    r |= nibble(v & 0x0F, rs);
    return r;
}

static esp_err_t cmd(uint8_t c)
{
    esp_err_t r = byte_out(c, 0);
    if (c == 0x01 || c == 0x02) vTaskDelay(pdMS_TO_TICKS(3));
    return r;
}

static esp_err_t put_row(int row, const char *s)   // stops at the first failed write
{
    char line[17];
    snprintf(line, sizeof line, "%-16.16s", s);
    if (cmd((uint8_t)(0x80 | (row ? 0x40 : 0x00))) != ESP_OK) return ESP_FAIL;
    for (int i = 0; i < 16; i++)
        if (byte_out((uint8_t)line[i], RS) != ESP_OK) return ESP_FAIL;
    return ESP_OK;
}

static esp_err_t lcd_init(void)
{
    vTaskDelay(pdMS_TO_TICKS(50));                 // power-on: > 40 ms after VCC
    uint8_t off = BL;
    i2c_master_transmit(dev, &off, 1, 50);
    for (int i = 0; i < 3; i++) {                  // into 8-bit mode whatever state it was left in ...
        if (nibble(0x3, 0) != ESP_OK) return ESP_FAIL;
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    nibble(0x2, 0);                                // ... then 4-bit
    vTaskDelay(pdMS_TO_TICKS(1));
    cmd(0x28);                                     // 4-bit, 2 lines, 5x8
    cmd(0x0C);                                     // display on, no cursor
    cmd(0x06);                                     // left to right, no shift
    cmd(0x01);                                     // clear
    return ESP_OK;
}

static void describe(const lcd_status_t *s, char *top, char *bottom)
{
    route_t r;
    const char *what = "";
    bottom[0] = 0;
    if (s->bt.pairing && (s->state == LS_IDLE || s->state == LS_LOCKOUT)) {
        strcpy(top, s->bt.code ? "Same number?" : "Pair GRIDLINE");
        if (s->bt.code) snprintf(bottom, 17, "%06u", (unsigned)(s->bt.code % 1000000));
        else strcpy(bottom, "in BT settings");
        return;
    }
    switch (s->state) {
    case LS_IDLE: strcpy(top, s->slic_on ? "GRIDLINE    idle" : "GRIDLINE     off");
        if (s->missed) strcpy(bottom, "Claude called");
        else if (s->bt.cell || s->bt.port) snprintf(bottom, 17, "BT:%s%s", s->bt.cell ? " cell" : "", s->bt.port ? " Pi" : "");
        break;
    case LS_RINGING:
        snprintf(top, 17, "%-12s%4d", s->rings_for == LS_CELL ? "Cell call" : s->rings_for == LS_VOICE ? "Claude" : "Ringing", s->ring_burst);
        if (s->rings_for == LS_CELL) snprintf(bottom, 17, "%.16s", s->bt.caller);
        break;
    case LS_DIALTONE: strcpy(top, "Dial tone"); break;
    case LS_DIGITS: strcpy(top, "Dialing"); snprintf(bottom, 17, "%.16s", s->digits); break;
    case LS_RINGBACK: case LS_BUSY: case LS_REORDER:
        line_plan_match(line_default_plan, s->digits, &r, &what);
        strcpy(top, s->state == LS_RINGBACK ? "Ringback" : s->state == LS_BUSY ? "Busy" : "Reorder");
        snprintf(bottom, 17, "%.16s", s->digits);
        if (*what && strlen(s->digits) < 15) snprintf(bottom + strlen(bottom), 17 - strlen(bottom), " %s", what);
        break;
    case LS_DATA:
        if (s->baud) snprintf(top, 17, "Modem %4d baud", s->baud); else strcpy(top, "Modem answering");
        break;
    case LS_VOICE: strcpy(top, "Claude"); break;
    case LS_CELL: strcpy(top, "Cell call"); snprintf(bottom, 17, "%.16s", s->digits); break;
    case LS_ANSWERED: strcpy(top, "Answered"); break;
    case LS_LOCKOUT: strcpy(top, "Please hang up"); break;
    default: strcpy(top, "?"); break;
    }
}

// The display runs from the same 5 V rail as the SLIC, so its PCF8574 answering is the firmware's only view of
// that rail: with the barrel jack out or JP1 pulled it stops answering (the level shifter's body diodes also hold
// the bus low), and line_power stays 0 until it answers.  A build with the display enabled starts with line_power
// 0 and only rings once the display has been found; a build without one (GRIDLINE_LCD off) never blocks.
static int find(void)
{
    const uint8_t tries[] = {0x27, 0x3F};
    for (unsigned i = 0; i < sizeof tries; i++)
        if (i2c_master_probe(bus, tries[i], 20) == ESP_OK) {
            if (!dev) {
                addr = tries[i];
                i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr,
                                          .scl_speed_hz = 100000};
                if (i2c_master_bus_add_device(bus, &dc, &dev) != ESP_OK) return 0;
            }
            return tries[i] == addr;
        }
    return 0;
}

#define MISSES_OFF 3                                // three misses in a row (about 1.5 s): not a glitch

static int misses;

static void lost(void)
{
    if (++misses >= MISSES_OFF && line_power && !line_power_forced) {
        line_power = 0;
        say("line power off (display not answering): ringing and tones blocked\n");
    }
}

static void power_check(int *first)
{
    if (dev && i2c_master_probe(bus, addr, 20) == ESP_OK) {
        if (!line_power) {
            lcd_init();                            // it lost its setup while the rail was down
            *first = 1;
            say("line power on (display at 0x%02X answering)\n", addr);
        }
        misses = 0;
        line_power = 1;
    } else if (!dev && find()) {
        lcd_init();
        *first = 1;
        misses = 0;
        line_power = 1;
        say("display found at 0x%02X: line power on\n", addr);
    } else {
        lost();
    }
}

static void lcd_task(void *arg)
{
    char top[17], bottom[17];
    int first = 1;
    TickType_t next = xTaskGetTickCount();
    for (;;) {
        if ((int32_t)(xTaskGetTickCount() - next) >= 0) {     // every 500 ms of real time, however long a redraw took
            next = xTaskGetTickCount() + pdMS_TO_TICKS(500);
            power_check(&first);
        }
        if (line_power && dev) {
            lcd_status_t now;
            portENTER_CRITICAL(&mux);
            now = latest;
            portEXIT_CRITICAL(&mux);
            if (first || memcmp(&now, &shown, sizeof now)) {
                describe(&now, top, bottom);
                if (put_row(0, top) == ESP_OK && put_row(1, bottom) == ESP_OK) {
                    shown = now;
                    first = 0;
                } else {
                    first = 1;                      // redrawn once the bus answers; only the probes count misses
                    vTaskDelay(pdMS_TO_TICKS(400));
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

esp_err_t lcd_start(void)
{
    i2c_master_bus_config_t c = {
        .i2c_port = I2C_NUM_1,
        .sda_io_num = board.lcd_sda,
        .scl_io_num = board.lcd_scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = false,     // the carrier's 10 k pull-ups, both sides of the shifter
    };
    line_power = 0;                                 // until the display answers
    esp_log_level_set("i2c.master", ESP_LOG_NONE);  // a missing display NACKs every probe: don't fill the console
    if (i2c_new_master_bus(&c, &bus) != ESP_OK) return ESP_FAIL;
    memset(&shown, 0xFF, sizeof shown);
    xTaskCreate(lcd_task, "lcd", 3072, NULL, 2, NULL);
    return ESP_OK;
}

void lcd_publish(const lcd_status_t *s)
{
    portENTER_CRITICAL(&mux);
    latest = *s;
    portEXIT_CRITICAL(&mux);
}

uint8_t lcd_address(void) { return addr; }

#else

esp_err_t lcd_start(void) { return ESP_ERR_NOT_SUPPORTED; }
void lcd_publish(const lcd_status_t *s) { (void)s; }
uint8_t lcd_address(void) { return 0; }

#endif
