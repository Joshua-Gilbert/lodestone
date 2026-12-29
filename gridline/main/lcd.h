// lcd.h -- the carrier's 16x2 character display: an HD44780 behind a PCF8574 I2C backpack (address 0x27, or 0x3F
// for the PCF8574A), on its own I2C port through the carrier's 2N7000 level shifter.  It shows the line's state on
// the top row and the number being dialed (or what it reached) on the bottom.
#pragma once
#include "esp_err.h"
#include "bt.h"
#include "line.h"

typedef struct {                // what the display shows; the line tick fills it in
    line_state_t state;
    int baud;                   // a data call: 0 till the caller's carrier
    char digits[24];
    int ring_burst;             // the burst under way while ringing (from 1)
    int slic_on;
    line_state_t rings_for;
    int missed;                 // Claude rang and nobody answered
    bt_state_t bt;
} lcd_status_t;

esp_err_t lcd_start(void);              // finds the display and starts its task; ESP_ERR_NOT_FOUND if none
void lcd_publish(const lcd_status_t *s);
uint8_t lcd_address(void);              // 0: none found
