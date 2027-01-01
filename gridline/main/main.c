// main.c -- GRIDLINE stage 2: a one-line exchange for the GRiD's modem and the 2500.  Dial tone off-hook, DTMF and
// pulse digits logged, the dial plan's ringback, busy or reorder, ringing with ring trip, and a 300 to 2400-baud modem that
// answers 300 and passes the call to the USB serial port.  See README.md.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "bt.h"
#include "es8388.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "gridline.h"
#include "lcd.h"
#include "line.h"
#include "modem.h"
#include "sdkconfig.h"
#include "store.h"

QueueHandle_t digit_q, cmd_q, log_q, dte_q;
StreamBufferHandle_t to_line, from_line;
volatile int modem_on, modem_baud, modem_snr, modem_us, port_quiet;
volatile int cell_on, cell_link_up, missed_call;
volatile int voice_port, voice_on, voice_flush, voice_erle;
volatile int modem_how = MA_AUTO;
volatile int modem_dbm0 = CONFIG_GRIDLINE_MODEM_DBM0;
volatile int tone_now = TONE_OFF;
volatile int level_secs;
volatile int tone_trim = CONFIG_GRIDLINE_TONE_TRIM_DB;
volatile int out_volume = CONFIG_GRIDLINE_DAC_VOLUME;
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

void say(const char *fmt, ...)
{
    if (port_quiet) return;
    va_list a;
    char b[256];
    va_start(a, fmt);
    int n = vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    if (n > 0) port_text(b, n < (int)sizeof b ? (size_t)n : sizeof b - 1);
}

static void post(const log_item_t *it)
{
    if (xQueueSend(log_q, it, 0) != pdTRUE) log_dropped++;
}

static void on_event(void *ctx, const line_event_t *e)
{
    log_item_t it = {.kind = LOG_EVENT};
    it.e = *e;
    post(&it);
    bt_line(e);
    if (voice_port) {
        dte_ev_t d = {.type = DE_LINE, .e = *e};
        xQueueSend(dte_q, &d, 0);
    } else if (e->type == LE_CALL && e->route == ROUTE_MODEM) {
        dte_ev_t d = {.type = DE_RING, .n = e->n};
        xQueueSend(dte_q, &d, 0);
    }
}

static void handle(const cmd_t *c)
{
    switch (c->type) {
    case CMD_RING: if (line_power && slic_on) line_ring(&line, c->arg); break;
    case CMD_STOP: line_ring_stop(&line); break;
    case CMD_TONE: if (line_power || c->arg == TONE_OFF || c->arg < 0) line_tone_override(&line, c->arg); break;
    case CMD_DIGIT: line_dtmf(&line, (char)c->arg); break;
    case CMD_VOICE_ANSWER: line_voice_answer(&line); break;
    case CMD_VOICE_RING: if (line_power && slic_on) line_voice_ring(&line, c->arg); else on_event(NULL, &(line_event_t){.type = LE_REFUSED, .t = line.now}); break;
    case CMD_CELL_RING: if (line_power && slic_on) line_cell_ring(&line); break;
    case CMD_CELL_STOP: line_cell_stop(&line); break;
    case CMD_CELL_OVER: if (line.state == LS_CELL) line_hangup(&line); break;
    case CMD_CELL_REFUSE: line_cell_refuse(&line); break;
    case CMD_ANSWER: line_answer(&line); break;
    case CMD_HANGUP: line_hangup(&line); break;
    case CMD_RINGS: line.cfg.modem_rings = c->arg; break;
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
    line.cell_ok = cell_link_up;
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
    modem_on = line.state == LS_DATA;
    voice_on = line.state == LS_VOICE;
    cell_on = line.state == LS_CELL;
    if (voice_on) missed_call = 0;

    static uint32_t t_lcd;
    if (line.now - t_lcd >= 50) {                   // the display's copy, 20 times a second
        t_lcd = line.now;
        lcd_status_t s;
        memset(&s, 0, sizeof s);                    // the display task compares whole structs
        s.state = line.state;
        s.baud = modem_baud;
        s.ring_burst = line.ring.burst + 1;
        s.slic_on = slic_on;
        s.rings_for = line.rings_for;
        s.missed = missed_call;
        bt_status(&s.bt);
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
            say("%s\n", b);
        } else {
            say("%u.%03u STATUS %s, SHK %s, RM %d, F/R %d, tone %s, digits \"%s\"\n", (unsigned)(it.s.t / 1000),
                   (unsigned)(it.s.t % 1000), line_state_name(it.s.state), it.s.shk ? "off-hook" : "on-hook",
                   it.s.rm, it.s.fr, tone_name(it.s.tone), it.s.digits);
        }
        if (log_dropped != dropped) {
            say("(log: %u lines dropped)\n", (unsigned)(log_dropped - dropped));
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
    printf("\nGRIDLINE stage 2 on the %s\n", board.name);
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
    int8_t vol = CONFIG_GRIDLINE_DAC_VOLUME;
    if (store_start() == ESP_OK) kept("vol", &vol, sizeof vol);
    out_volume = vol;
    es8388_set_out_volume(vol);
    es8388_set_in_gain(CONFIG_GRIDLINE_ADC_PGA);

    digit_q = xQueueCreate(16, sizeof(char));
    cmd_q = xQueueCreate(32, sizeof(cmd_t));
    log_q = xQueueCreate(48, sizeof(log_item_t));
    dte_q = xQueueCreate(24, sizeof(dte_ev_t));
    to_line = xStreamBufferCreate(4096, 1);         // a frame from gridlink waits here at 30 bytes a second
    from_line = xStreamBufferCreate(1024, 1);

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
        printf(" %s %s (%s);", e->number, line_route_name(e->route), e->what);
    printf(" 9 and a number, or 911: the cell phone; any other: reorder after a 4 s gap\n'help' for commands\n");
    console_start();
    bt_start();
}
