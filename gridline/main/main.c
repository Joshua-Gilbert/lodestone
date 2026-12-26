// main.c -- GRIDLINE stage 1: a one-line exchange for the GRiD's modem and the 2500.  Dial tone off-hook, DTMF and
// pulse digits logged, the dial plan's ringback, busy or reorder, and ringing with ring trip.  See README.md.
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "es8388.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "gridline.h"
#include "lcd.h"
#include "line.h"
#include "sdkconfig.h"

QueueHandle_t digit_q, cmd_q, log_q;
volatile int tone_now = TONE_OFF;
volatile int level_secs;
volatile int tone_trim = CONFIG_GRIDLINE_TONE_TRIM_DB;
volatile int busy_boost = CONFIG_GRIDLINE_BUSY_BOOST_DB;
#if CONFIG_GRIDLINE_IN_RIGHT
volatile int in_right = 1;
#else
volatile int in_right = 0;
#endif
volatile uint32_t log_dropped;
volatile int slic_on = 1;
volatile int line_power_forced;
volatile int line_power = 1;           // cleared by the display probe when the 5 V rail goes down

static line_t line;
static int out_rm = -1, out_fr = -1;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void post(const log_item_t *it)
{
    if (xQueueSend(log_q, it, 0) != pdTRUE) log_dropped++;
}

static void on_event(void *ctx, const line_event_t *e)
{
    log_item_t it = {.kind = LOG_EVENT};
    it.e = *e;
    post(&it);
}

static void handle(const cmd_t *c)
{
    switch (c->type) {
    case CMD_RING: if (line_power && slic_on) line_ring(&line, c->arg); break;
    case CMD_STOP: line_ring_stop(&line); break;
    case CMD_TONE: if (line_power || c->arg == TONE_OFF || c->arg < 0) line_tone_override(&line, c->arg); break;
    case CMD_DIGIT: line_dtmf(&line, (char)c->arg); break;
    case CMD_STATUS: {
        log_item_t it = {.kind = LOG_STATUS};
        it.s.state = line.state;
        it.s.shk = line.hook.raw;
        it.s.rm = line.rm;
        it.s.fr = line.fr;
        it.s.tone = line.tone;
        it.s.t = line.now;
        memcpy(it.s.digits, line.digits, sizeof it.s.digits);
        post(&it);
        break;
    }
    }
}

// The line's clock: once a millisecond, SHK in, RM and F/R out.
static void tick(void *arg)
{
    char key;
    cmd_t c;
    while (xQueueReceive(digit_q, &key, 0) == pdTRUE) line_dtmf(&line, key);
    while (xQueueReceive(cmd_q, &c, 0) == pdTRUE) handle(&c);
    int live = line_power && slic_on;               // SLIC powered, and not powered down through PD
    line_tick(&line, now_ms(), live ? board_shk() : 0);   // powered-down SHK isn't valid: read it as on-hook
    if (!live && line.state == LS_RINGING) line_ring_stop(&line);
    int rm = live ? line.rm : 0;                    // never drive an unpowered SLIC's inputs
    int fr = live ? line.fr : 0;
    if (rm != out_rm || fr != out_fr) {
        board_slic_set(rm, fr);
        out_rm = rm;
        out_fr = fr;
    }
    tone_now = line.tone;

    static uint32_t t_lcd;
    if (line.now - t_lcd >= 50) {                   // the display's copy, 20 times a second
        t_lcd = line.now;
        lcd_status_t s;
        memset(&s, 0, sizeof s);                    // the display task compares whole structs
        s.state = line.state;
        s.ring_burst = line.ring.burst + 1;
        s.slic_on = slic_on;
        memcpy(s.digits, line.digits, sizeof s.digits);
        lcd_publish(&s);
    }
}

static void log_task(void *arg)
{
    log_item_t it;
    char b[160];
    uint32_t dropped = 0;
    for (;;) {
        if (xQueueReceive(log_q, &it, portMAX_DELAY) != pdTRUE) continue;
        if (it.kind == LOG_EVENT) {
            line_event_format(&it.e, b, sizeof b);
            printf("%s\n", b);
        } else {
            printf("%u.%03u STATUS %s, SHK %s, RM %d, F/R %d, tone %s, digits \"%s\"\n", (unsigned)(it.s.t / 1000),
                   (unsigned)(it.s.t % 1000), line_state_name(it.s.state), it.s.shk ? "off-hook" : "on-hook",
                   it.s.rm, it.s.fr, tone_name(it.s.tone), it.s.digits);
        }
        if (log_dropped != dropped) {
            printf("(log: %u lines dropped)\n", (unsigned)(log_dropped - dropped));
            dropped = log_dropped;
        }
    }
}

static void halt(const char *why)
{
    board_slic_safe();
    printf("\nGRIDLINE stopped: %s\nRM is low%s; nothing will ring.\n", why,
           board.pd >= 0 ? " and the SLIC is powered down" : "");
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}

void app_main(void)
{
    printf("\nGRIDLINE stage 1 on the %s\n", board.name);
    printf("SLIC: RM IO%d, F/R IO%d (rest %d), SHK IO%d%s", board.rm, board.fr, CONFIG_GRIDLINE_FR_REST, board.shk,
#if CONFIG_GRIDLINE_SHK_INVERTED
           " (through an inverting buffer)"
#else
           ""
#endif
    );
    if (board.pd >= 0) printf(", PD IO%d", board.pd);
    if (board.pa >= 0) printf("; amplifier enable IO%d held low", board.pa);
    printf("\n");
    if (board_check_pins() != ESP_OK) halt("the SLIC's pins clash with the board's (menuconfig > GRIDLINE)");
    board_slic_init(CONFIG_GRIDLINE_FR_REST);

    i2c_master_bus_handle_t bus;
    if (board_i2c_init(&bus) != ESP_OK) halt("I2C bus init failed");
    if (es8388_probe(bus, board.codec_addr) != ESP_OK) {
        printf("no ES8388 at 0x%02X on SDA IO%d / SCL IO%d\n", board.codec_addr, board.sda, board.scl);
        i2c_del_master_bus(bus);
        board_codec_scan();
        halt("codec not found where the chosen A1S variant puts it (menuconfig > GRIDLINE)");
    }
    printf("ES8388 found at 0x%02X\n", board.codec_addr);
    if (audio_start() != ESP_OK) halt("I2S init failed");
#if CONFIG_GRIDLINE_LCD
    if (lcd_start() == ESP_OK)
        printf("display on SDA IO%d / SCL IO%d: it is also the line-power check, so ringing waits until it answers\n",
               board.lcd_sda, board.lcd_scl);
    else printf("display I2C failed to start: line power can't be checked\n");
#endif
    if (es8388_init(bus, board.codec_addr) != ESP_OK) halt("codec setup failed");
    es8388_set_out_volume(CONFIG_GRIDLINE_DAC_VOLUME);
    es8388_set_in_gain(CONFIG_GRIDLINE_ADC_PGA);

    digit_q = xQueueCreate(16, sizeof(char));
    cmd_q = xQueueCreate(32, sizeof(cmd_t));
    log_q = xQueueCreate(48, sizeof(log_item_t));

    line_cfg_t cfg;
    line_default_cfg(&cfg);
    cfg.fr_rest = CONFIG_GRIDLINE_FR_REST;
    cfg.ringtrip_ms = CONFIG_GRIDLINE_RINGTRIP_MS;
    cfg.ring_cycles = CONFIG_GRIDLINE_RING_CYCLES;
    line_init(&line, &cfg, now_ms(), board_shk(), on_event, NULL);
    tone_now = line.tone;

    xTaskCreate(log_task, "log", 4096, NULL, 4, NULL);
    audio_run();
    esp_timer_handle_t t;
    esp_timer_create_args_t ta = {.callback = tick, .name = "line", .dispatch_method = ESP_TIMER_TASK};
    esp_timer_create(&ta, &t);
    esp_timer_start_periodic(t, 1000);

    printf("dial plan:");
    for (const plan_entry_t *e = cfg.plan; e->number; e++)
        printf(" %s %s (%s);", e->number,
               e->route == ROUTE_RINGBACK ? "ringback" : e->route == ROUTE_BUSY ? "busy" : "reorder", e->what);
    printf(" any other number: reorder after a 4 s gap (outside calls: stage 4)\n'help' for commands\n");
    console_start();
}
