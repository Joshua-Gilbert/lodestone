// console.c -- bench commands on the USB serial console (115200 8N1).  Typed characters are echoed; Return runs
// the line.  'help' lists the commands.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "board.h"
#include "es8388.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gridline.h"
#include "lcd.h"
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

static void console_task(void *arg)
{
    char buf[96];
    int n = 0;
    printf("> ");
    fflush(stdout);
    for (;;) {
        int c = fgetc(stdin);
        if (c == EOF) { vTaskDelay(pdMS_TO_TICKS(10)); continue; }
        if (c == '\r' || c == '\n') {
            printf("\n");
            buf[n] = 0;
            run(buf);
            n = 0;
            printf("> ");
        } else if ((c == 8 || c == 127) && n > 0) {
            n--;
            printf("\b \b");
        } else if (c >= ' ' && n < (int)sizeof buf - 1) {
            buf[n++] = (char)c;
            putchar(c);
        }
        fflush(stdout);
    }
}

void console_start(void)
{
    setvbuf(stdin, NULL, _IONBF, 0);
    uart_driver_install(CONFIG_ESP_CONSOLE_UART_NUM, 256, 0, 0, NULL, 0);
    uart_vfs_dev_use_driver(CONFIG_ESP_CONSOLE_UART_NUM);       // blocking reads on stdin
    uart_vfs_dev_port_set_rx_line_endings(CONFIG_ESP_CONSOLE_UART_NUM, ESP_LINE_ENDINGS_CR);
    uart_vfs_dev_port_set_tx_line_endings(CONFIG_ESP_CONSOLE_UART_NUM, ESP_LINE_ENDINGS_CRLF);
    xTaskCreate(console_task, "console", 4096, NULL, 3, NULL);
}
