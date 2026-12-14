// es8388.h -- the ES8388 codec on the A1S module, set up for the phone line: I2S slave, 16-bit, MCLK = 256 fs,
// ADC from the line-in jack (LIN2/RIN2), DAC to the headphone outputs (LOUT1/ROUT1); the speaker outputs
// (LOUT2/ROUT2, behind the amplifier) are powered down.
#pragma once
#include "driver/i2c_master.h"
#include "esp_err.h"

esp_err_t es8388_probe(i2c_master_bus_handle_t bus, uint8_t addr);
esp_err_t es8388_init(i2c_master_bus_handle_t bus, uint8_t addr);   // with MCLK and LRCK already running
esp_err_t es8388_set_out_volume(int vol);     // 0..33: 30 = 0 dB, 1.5 dB steps
esp_err_t es8388_set_in_gain(int pga);        // 0..8: 0..24 dB
esp_err_t es8388_set_input(int line);         // 1: LIN1/RIN1, 2: LIN2/RIN2 (the default)
void es8388_dump(void);
