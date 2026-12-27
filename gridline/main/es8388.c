// es8388.c -- see es8388.h.  The register sequence follows Espressif's ESP-ADF es8388 driver (es8388_init and
// es8388_start), with the line input selected and the PGA at 0 dB.
#include "es8388.h"
#include <stdio.h>

enum {
    CONTROL1 = 0x00, CONTROL2 = 0x01, CHIPPOWER = 0x02, ADCPOWER = 0x03, DACPOWER = 0x04, MASTERMODE = 0x08,
    ADCCONTROL1 = 0x09, ADCCONTROL2 = 0x0A, ADCCONTROL3 = 0x0B, ADCCONTROL4 = 0x0C, ADCCONTROL5 = 0x0D,
    LADCVOL = 0x10, RADCVOL = 0x11, ADCCONTROL10 = 0x12,
    DACCONTROL1 = 0x17, DACCONTROL2 = 0x18, DACCONTROL3 = 0x19, LDACVOL = 0x1A, RDACVOL = 0x1B,
    DACCONTROL16 = 0x26, DACCONTROL17 = 0x27, DACCONTROL20 = 0x2A, DACCONTROL21 = 0x2B, DACCONTROL23 = 0x2D,
    LOUT1VOL = 0x2E, ROUT1VOL = 0x2F, LOUT2VOL = 0x30, ROUT2VOL = 0x31,
};

static i2c_master_dev_handle_t dev;

static esp_err_t wr(uint8_t reg, uint8_t val)
{
    uint8_t b[2] = {reg, val};
    return i2c_master_transmit(dev, b, 2, 100);
}

static esp_err_t rd(uint8_t reg, uint8_t *val)
{
    return i2c_master_transmit_receive(dev, &reg, 1, val, 1, 100);
}

esp_err_t es8388_probe(i2c_master_bus_handle_t bus, uint8_t addr)
{
    return i2c_master_probe(bus, addr, 100);
}

esp_err_t es8388_init(i2c_master_bus_handle_t bus, uint8_t addr)
{
    i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = 100000,
    };
    esp_err_t r = i2c_master_bus_add_device(bus, &dc, &dev);
    if (r != ESP_OK) return r;

    r |= wr(DACCONTROL3, 0x04);         // DAC muted while we set up
    r |= wr(CONTROL2, 0x50);
    r |= wr(CHIPPOWER, 0x00);
    r |= wr(0x35, 0xA0);                // internal DLL off: better at 8 kHz (ADF)
    r |= wr(0x37, 0xD0);
    r |= wr(0x39, 0xD0);
    r |= wr(MASTERMODE, 0x00);          // slave: the ESP32 drives MCLK, BCK and LRCK

    r |= wr(DACPOWER, 0xC0);            // DACs and outputs off for now
    r |= wr(CONTROL1, 0x12);            // play and record
    r |= wr(DACCONTROL1, 0x18);         // 16-bit I2S
    r |= wr(DACCONTROL2, 0x02);         // single speed, MCLK/LRCK 256
    r |= wr(DACCONTROL16, 0x00);
    r |= wr(DACCONTROL17, 0x90);        // left DAC to left mixer, 0 dB
    r |= wr(DACCONTROL20, 0x90);        // right DAC to right mixer, 0 dB
    r |= wr(DACCONTROL21, 0x80);        // ADC and DAC share LRCK
    r |= wr(DACCONTROL23, 0x00);
    r |= wr(LDACVOL, 0x00);             // digital volume 0 dB
    r |= wr(RDACVOL, 0x00);

    r |= wr(ADCPOWER, 0xFF);
    r |= wr(ADCCONTROL1, 0x00);         // PGA 0 dB
    r |= wr(ADCCONTROL2, 0x50);         // LIN2 / RIN2: the line-in jack
    r |= wr(ADCCONTROL3, 0x02);
    r |= wr(ADCCONTROL4, 0x0C);         // 16-bit I2S
    r |= wr(ADCCONTROL5, 0x02);         // single speed, MCLK/LRCK 256
    r |= wr(LADCVOL, 0x00);
    r |= wr(RADCVOL, 0x00);
    r |= wr(ADCCONTROL10, 0x00);        // ALC off: the DTMF receiver wants the line's real levels

    // start: restart the state machine, power the ADC and DAC paths, unmute
    r |= wr(CHIPPOWER, 0xF0);
    r |= wr(CHIPPOWER, 0x00);
    r |= wr(ADCPOWER, 0x00);
    r |= wr(DACPOWER, 0x3C);            // all four outputs: with 0x30 the EARPHONES jack is all but silent
    r |= wr(DACCONTROL3, 0x00);
    return r;
}

esp_err_t es8388_set_out_volume(int vol)
{
    if (vol < 0) vol = 0;
    if (vol > 33) vol = 33;
    esp_err_t r = wr(LOUT1VOL, (uint8_t)vol);
    r |= wr(ROUT1VOL, (uint8_t)vol);
    r |= wr(LOUT2VOL, (uint8_t)vol);    // which pair feeds the EARPHONES jack differs between kits: both alike
    r |= wr(ROUT2VOL, (uint8_t)vol);
    return r;
}

esp_err_t es8388_set_in_gain(int pga)
{
    if (pga < 0) pga = 0;
    if (pga > 8) pga = 8;
    return wr(ADCCONTROL1, (uint8_t)(pga << 4 | pga));
}

esp_err_t es8388_set_input(int line)
{
    return wr(ADCCONTROL2, line == 1 ? 0x00 : 0x50);
}

void es8388_dump(void)
{
    for (int reg = 0; reg <= 0x34; reg++) {
        uint8_t v = 0;
        esp_err_t r = rd((uint8_t)reg, &v);
        printf("%s%02X:%s%02X", reg % 8 ? "  " : "\n", reg, r == ESP_OK ? "" : "?", v);
    }
    printf("\n");
}
