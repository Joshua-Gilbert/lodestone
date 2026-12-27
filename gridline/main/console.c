// console.c -- the USB serial port (115200 8N1).  At a terminal it is the bench console: typed characters are echoed,
// Return runs the line, 'help' lists the commands.  A line that starts with AT turns it into the modem's port
// (hayes.c) for gridlink; 'console' turns it back.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "board.h"
#include "es8388.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gridline.h"
#include "vlink.h"
#include "hayes.h"
#include "lcd.h"
#include "modem.h"
#include "tonegen.h"

static const char *HELP =
    "commands:\n"
    "  status            the line's state, SHK, RM, F/R, tone, digits\n"
    "  ring [n]          ring the phone, n bursts (default from menuconfig); stops on answer\n"
    "  stop              stop ringing\n"
    "  tone NAME         send dial|ringback|busy|reorder|mw|off regardless of state; 'tone auto' gives it back\n"
    "  dial DIGITS       act as if DIGITS were dialed (DTMF), to try the dial plan without a phone\n"
    "  level [n]         line-in level and the DTMF receiver's last block, once a second for n s (default 5)\n"
    "  vol N             codec output volume 0-33 (30 = 0 dB, 1.5 dB steps)\n"
    "  trim N            raise dial/ringback/busy/reorder by N dB, 0-9 (the milliwatt stays at 0 dBm0)\n"
    "  busy N            raise busy and reorder by N dB more, 0-11 (11: as loud as dial tone)\n"
    "  modem [N]         answer 300 after N rings, 0-9 (0: only 'answer'); alone: how the call stands\n"
    "  answer, hangup    the modem picks up, or hangs up\n"
    "  say TEXT          send TEXT and a Return to the caller\n"
    "  answertone NAME   auto (2400, 1200 or 300), or 300 only: bell, v25, v21; probe never connects; from the next call\n"
    "  carrier N         the modem's carrier level, -30 to 0 dBm0, from the next call\n"
    "  AT...             a computer's modem port from here on; 'console' brings this back\n"
    "  voice             a computer's voice calls from here on (claude-link/gridvoice); this comes back 3 s after it goes\n"
    "  gain N            codec line-in gain 0-8 (3 dB steps)\n"
    "  input 1|2         codec input: 1 = LIN1/RIN1, 2 = LIN2/RIN2 (default)\n"
    "  in l|r            listen to the left or right input channel\n"
    "  slic on|off       power the SLIC up or down (PD)\n"
    "  lcd               where the display was found\n"
    "  linepower [force|auto]  show, override or restore the display-based line-power check\n"
    "  regs              dump the codec's registers\n"
    "  help\n";

static void send(cmd_type_t t, int arg)
{
    cmd_t c = {t, arg};
    xQueueSend(cmd_q, &c, pdMS_TO_TICKS(100));
}

static int tone_by_name(const char *s)
{
    if (!strcmp(s, "auto")) return -1;
    for (int i = 0; i < TONE_COUNT; i++)
        if (!strcmp(s, tone_name((tone_id_t)i))) return i;
    return -2;
}

static void run(char *line)
{
    char *cmd = strtok(line, " \t");
    char *arg = strtok(NULL, " \t");
    if (!cmd) return;
    if (!strcmp(cmd, "help") || !strcmp(cmd, "?")) {
        fputs(HELP, stdout);
    } else if (!strcmp(cmd, "status")) {
        send(CMD_STATUS, 0);
    } else if (!strcmp(cmd, "ring")) {
        if (!line_power) printf("line power off (the display isn't answering): not ringing\n");
        else if (!slic_on) printf("SLIC is powered down ('slic on' first): not ringing\n");
        else send(CMD_RING, arg ? atoi(arg) : 0);
    } else if (!strcmp(cmd, "stop")) {
        send(CMD_STOP, 0);
    } else if (!strcmp(cmd, "tone")) {
        int t = arg ? tone_by_name(arg) : -2;
        if (t == -2) printf("tone: dial, ringback, busy, reorder, mw, off or auto\n");
        else if (!line_power && t != TONE_OFF && t >= 0) printf("line power off (the display isn't answering): no tones\n");
        else send(CMD_TONE, t);
    } else if (!strcmp(cmd, "dial")) {
        for (const char *p = arg ? arg : ""; *p; p++)
            if (isdigit((unsigned char)*p) || *p == '*' || *p == '#') send(CMD_DIGIT, *p);
    } else if (!strcmp(cmd, "level")) {
        level_secs = arg ? atoi(arg) : 5;
    } else if (!strcmp(cmd, "vol")) {
        if (!arg) printf("vol 0-33\n");
        else printf("vol %d: %s\n", atoi(arg), es8388_set_out_volume(atoi(arg)) == ESP_OK ? "ok" : "codec didn't answer");
    } else if (!strcmp(cmd, "trim")) {
        if (!arg) printf("trim %d dB (0-9)\n", tone_trim);
        else {
            int t = atoi(arg);
            tone_trim = t < 0 ? 0 : t > 9 ? 9 : t;
            printf("trim %d dB\n", tone_trim);
        }
    } else if (!strcmp(cmd, "busy")) {
        if (arg) {
            int t = atoi(arg);
            busy_boost = t < 0 ? 0 : t > 11 ? 11 : t;
        }
        printf("busy and reorder +%d dB (0-11)\n", busy_boost);
    } else if (!strcmp(cmd, "modem")) {
        if (arg) send(CMD_RINGS, atoi(arg) < 0 ? 0 : atoi(arg) > 9 ? 9 : atoi(arg));
        if (!modem_on) printf("no data call\n");
        else if (!modem_baud) printf("answering: no carrier from the caller yet\n");
        else if (modem_baud == 300) printf("connected at 300\n");
        else printf("connected at %d, the caller %d dB over its noise\n", modem_baud, modem_snr);
        if (modem_us) printf("the modem takes up to %d us of each 10 ms\n", modem_us);
    } else if (!strcmp(cmd, "answer")) {
        send(CMD_ANSWER, 0);
    } else if (!strcmp(cmd, "hangup")) {
        send(CMD_HANGUP, 0);
    } else if (!strcmp(cmd, "say")) {
        char *rest = strtok(NULL, "");
        if (!modem_baud) printf("nobody connected\n");
        else {
            if (arg) xStreamBufferSend(to_line, arg, strlen(arg), 0);
            if (rest) { xStreamBufferSend(to_line, " ", 1, 0); xStreamBufferSend(to_line, rest, strlen(rest), 0); }
            xStreamBufferSend(to_line, "\r\n", 2, 0);
        }
    } else if (!strcmp(cmd, "answertone")) {
        for (int i = 0; arg && i < MA_COUNT; i++)
            if (!strcmp(arg, modem_answer_name((modem_answer_t)i))) modem_how = i;
        printf("answers with %s\n", modem_answer_name((modem_answer_t)modem_how));
    } else if (!strcmp(cmd, "carrier")) {
        if (arg) modem_dbm0 = atoi(arg) > 0 ? 0 : atoi(arg) < -30 ? -30 : atoi(arg);
        printf("modem carrier %d dBm0\n", modem_dbm0);
    } else if (!strcmp(cmd, "gain")) {
        if (!arg) printf("gain 0-8\n");
        else printf("gain %d: %s\n", atoi(arg), es8388_set_in_gain(atoi(arg)) == ESP_OK ? "ok" : "codec didn't answer");
    } else if (!strcmp(cmd, "input")) {
        int line = arg ? atoi(arg) : 0;
        if (line != 1 && line != 2) printf("input 1 or 2\n");
        else printf("input LIN%d/RIN%d: %s\n", line, line, es8388_set_input(line) == ESP_OK ? "ok" : "codec didn't answer");
    } else if (!strcmp(cmd, "in")) {
        if (arg && (arg[0] == 'l' || arg[0] == 'L')) in_right = 0;
        else if (arg && (arg[0] == 'r' || arg[0] == 'R')) in_right = 1;
        printf("listening to the %s channel\n", in_right ? "right" : "left");
    } else if (!strcmp(cmd, "slic")) {
        if (board.pd < 0) printf("no PD pin on this build (menuconfig > GRIDLINE)\n");
        else {
            if (arg && !strcmp(arg, "on")) slic_on = 1;
            else if (arg && !strcmp(arg, "off")) slic_on = 0;
            board_slic_power(slic_on);
            printf("SLIC %s\n", slic_on ? "on" : "off (PD high: no loop, no ringing)");
        }
    } else if (!strcmp(cmd, "linepower")) {
        if (arg && !strcmp(arg, "force")) {
            line_power_forced = 1;
            line_power = 1;
            printf("line power forced on: ringing allowed without the display check (bench only; 'linepower auto' undoes it)\n");
        } else if (arg && !strcmp(arg, "auto")) {
            line_power_forced = 0;
            printf("line power follows the display again\n");
        } else printf("line power %s%s\n", line_power ? "on" : "off", line_power_forced ? " (forced)" : "");
    } else if (!strcmp(cmd, "lcd")) {
        if (lcd_address() && line_power) printf("display at 0x%02X, line power on\n", lcd_address());
        else printf("no display answering at 0x27 or 0x3F (line power off, or no display fitted)\n");
    } else if (!strcmp(cmd, "regs")) {
        es8388_dump();
    } else {
        printf("%s? ('help' lists the commands)\n", cmd);
    }
}

// ---- the port: the bench console, or the modem's port for a computer -----------------------------------------

#define PORT CONFIG_ESP_CONSOLE_UART_NUM

static hayes_t hayes;
static char con[96];                    // the console line being typed
static int con_n;
static uint8_t shown[48];               // a call's bytes, waiting to be shown on the console
static int shown_n;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void on_hayes(void *ctx, const hayes_act_t *a)
{
    switch (a->type) {
    case HA_OUT: uart_write_bytes(PORT, a->data, (size_t)a->n); break;
    case HA_LINE: xStreamBufferSend(to_line, a->data, (size_t)a->n, 0); break;
    case HA_ANSWER: send(CMD_ANSWER, 0); break;
    case HA_HANGUP: send(CMD_HANGUP, 0); break;
    case HA_S0: send(CMD_RINGS, a->n); break;
    case HA_CONSOLE:
        port_quiet = 0;
        esp_log_level_set("*", ESP_LOG_INFO);
        esp_log_level_set("i2s_common", ESP_LOG_WARN);
        printf("\nthe console again\n> ");
        fflush(stdout);
        break;
    }
}

// An AT command: from here on the port is the modem's, with none of the console's own words on it.
static void to_computer(const char *line)
{
    fflush(stdout);
    port_quiet = 1;
    esp_log_level_set("*", ESP_LOG_NONE);
    int baud = modem_baud;
    hayes_init(&hayes, on_hayes, NULL);
    hayes.call = baud != 0;
    hayes.echo = 0;                     // (the console echoed this line already)
    hayes_input(&hayes, now_ms(), (const uint8_t *)line, (int)strlen(line));
    hayes.echo = 1;
    hayes_input(&hayes, now_ms(), (const uint8_t *)"\r", 1);
}

// ---- the voice link (vlink.h): a computer answers 252, and can ring the phone ---------------------------------

static vl_rx_t vrx;
static uint32_t t_host;                 // its last frame

static void vsend(uint8_t type, const void *d, int n)
{
    uint8_t f[VL_FRAME];
    uart_write_bytes(PORT, f, (size_t)vl_build(f, type, d, n));
}

static void vevent(const char *s) { vsend('E', s, (int)strlen(s)); }

static void voice_start(void)
{
    static const char hello[] = "GRIDLINE voice 1";
    fflush(stdout);
    port_quiet = 1;
    esp_log_level_set("*", ESP_LOG_NONE);
    memset(&vrx, 0, sizeof vrx);
    t_host = now_ms();
    send(CMD_RINGS, 0);                 // (nobody has the modem's bytes meanwhile)
    voice_port = 1;
    vsend('H', hello, sizeof hello - 1);
}

static void voice_stop(void)
{
    voice_port = 0;
    send(CMD_HANGUP, 0);
    send(CMD_STOP, 0);
    send(CMD_RINGS, 1);
    port_quiet = 0;
    esp_log_level_set("*", ESP_LOG_INFO);
    esp_log_level_set("i2s_common", ESP_LOG_WARN);
    printf("\nthe voice program went: the console again\n> ");
    fflush(stdout);
}

static void on_host(void *ctx, uint8_t type, const uint8_t *d, int n)
{
    t_host = now_ms();
    if (type == 'A') {
        if (voice_on) xStreamBufferSend(to_line, d, (size_t)n, 0);
    } else if (type == 'F') {
        voice_flush = 1;
        for (int k = 0; k < 5 && voice_flush; k++) vTaskDelay(pdMS_TO_TICKS(10));    // (the audio task empties it)
    } else if (type == 'C') {
        char c[32];
        int m = n < (int)sizeof c - 1 ? n : (int)sizeof c - 1;
        memcpy(c, d, (size_t)m);
        c[m] = 0;
        if (!strcmp(c, "answer")) send(CMD_VOICE_ANSWER, 0);
        else if (!strcmp(c, "hangup")) send(CMD_HANGUP, 0);
        else if (!strcmp(c, "stop")) send(CMD_STOP, 0);
        else if (!strncmp(c, "ring", 4)) send(CMD_VOICE_RING, atoi(c + 4));
        else if (!strcmp(c, "status")) {
            char b[48];
            vsend('E', b, snprintf(b, sizeof b, "status erle %d bad %u power %d", voice_erle, (unsigned)vrx.bad, line_power));
        }
    }
}

static void line_did(const line_event_t *e)     // the line's events a computer wants
{
    char b[24];
    switch (e->type) {
    case LE_CALL:
        if (e->route == ROUTE_VOICE) { snprintf(b, sizeof b, "call %d", e->n); vevent(b); }
        break;
    case LE_STATE:
        snprintf(b, sizeof b, "state %s", line_state_name(e->state));
        vevent(b);
        break;
    case LE_DIGIT:
        if (voice_on) { snprintf(b, sizeof b, "digit %c", e->digit); vevent(b); }
        break;
    case LE_RING: snprintf(b, sizeof b, "ring %d", e->n); vevent(b); break;
    case LE_NO_ANSWER: vevent("noanswer"); break;
    case LE_REFUSED: vevent("refused"); break;
    default: break;
    }
}

static void voice_audio(void)
{
    uint8_t f[162];
    while (xStreamBufferBytesAvailable(from_line) >= 160 && xStreamBufferReceive(from_line, f + 2, 160, 0) == 160) {
        size_t w = xStreamBufferBytesAvailable(to_line);
        f[0] = (uint8_t)(w >> 8);
        f[1] = (uint8_t)w;
        vsend('A', f, sizeof f);
    }
}

static void console_char(int c)
{
    if (c == '\r' || c == '\n') {
        printf("\n");
        con[con_n] = 0;
        con_n = 0;
        if (!strncasecmp(con, "at", 2)) { to_computer(con); return; }
        if (!strcasecmp(con, "voice")) { voice_start(); return; }
        run(con);
        printf("> ");
    } else if ((c == 8 || c == 127) && con_n > 0) {
        con_n--;
        printf("\b \b");
    } else if (c >= ' ' && con_n < (int)sizeof con - 1) {
        con[con_n++] = (char)c;
        putchar(c);
    }
}

static void show(void)
{
    if (!shown_n) return;
    printf("MODEM heard %2d:", shown_n);
    for (int k = 0; k < shown_n; k++) printf(" %02X", shown[k]);
    printf("  |");
    for (int k = 0; k < shown_n; k++) putchar(shown[k] >= ' ' && shown[k] < 127 ? shown[k] : '.');
    printf("|\n");
    shown_n = 0;
}

static void from_call(void)
{
    static uint32_t t_last;
    uint8_t b[16];
    size_t n;
    while ((n = xStreamBufferReceive(from_line, b, sizeof b, 0)) > 0) {
        if (port_quiet) {
            if (hayes.online) uart_write_bytes(PORT, b, n);
            continue;
        }
        t_last = now_ms();
        for (size_t k = 0; k < n; k++) {
            shown[shown_n++] = b[k];
            if (shown_n == 16) show();
        }
    }
    if (!port_quiet && shown_n && now_ms() - t_last > 300) show();
}

static void call_event(const dte_ev_t *d)
{
    if (d->type == DE_LINE) { if (voice_port) line_did(&d->e); return; }
    if (voice_port) return;
    if (port_quiet) {
        switch (d->type) {
        case DE_RING: hayes_ring(&hayes); break;
        case DE_CONNECT: hayes_connect(&hayes, now_ms(), d->n); break;
        case DE_END: hayes_no_carrier(&hayes); break;
        default: break;
        }
        return;
    }
    switch (d->type) {
    case DE_RING: break;                                    // (the line's log says it)
    case DE_CONNECT:
        printf("MODEM CONNECT %d (%.1f Hz at %.1f dBFS", d->n, d->hz, d->dbfs);
        if (d->snr > 0) printf(", %.0f dB over its noise", d->snr);
        printf(")\n");
        break;
    case DE_RETRAIN: printf("MODEM training again (%.0f dB over its noise)\n", d->snr); break;
    case DE_HEARD:
        if (d->sent) printf("MODEM sends %d Hz (comes back at %.0f dBFS)", d->sent, d->echo);
        else printf("MODEM silent");
        printf("; loudest of 900-1500 Hz: %.0f at %.0f dBFS%s\n", d->hz, d->dbfs, d->dbfs > -36 ? "  <-- the caller" : "");
        break;
    case DE_END: show(); printf("MODEM call over: %s\n", d->why); break;
    case DE_LINE: break;
    }
}

static void port_task(void *arg)
{
    uint8_t b[128];
    dte_ev_t d;
    hayes_init(&hayes, on_hayes, NULL);
    printf("> ");
    fflush(stdout);
    for (;;) {
        size_t have = 0;
        uart_get_buffered_data_len(PORT, &have);
        int n = uart_read_bytes(PORT, b, have > sizeof b ? sizeof b : have ? have : 1, pdMS_TO_TICKS(10));
        for (int k = 0; k < n; k++) {
            if (voice_port) { vl_feed(&vrx, b + k, n - k, on_host, NULL); break; }
            if (port_quiet) { hayes_input(&hayes, now_ms(), b + k, n - k); break; }
            console_char(b[k]);
        }
        if (voice_port) {
            voice_audio();
            if (now_ms() - t_host > 3000) voice_stop();
        } else {
            if (port_quiet) hayes_tick(&hayes, now_ms());
            from_call();                                    // the bytes first, then what ended the call
        }
        while (xQueueReceive(dte_q, &d, 0) == pdTRUE) {
            if (!voice_port) from_call();
            call_event(&d);
        }
        fflush(stdout);
    }
}

void console_start(void)
{
    uart_driver_install(PORT, 4096, 0, 0, NULL, 0);
    uart_vfs_dev_use_driver(PORT);
    uart_vfs_dev_port_set_tx_line_endings(PORT, ESP_LINE_ENDINGS_CRLF);     // (stdout's only: the modem's bytes go raw)
    xTaskCreate(port_task, "port", 5120, NULL, 5, NULL);
}
