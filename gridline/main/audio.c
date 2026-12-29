// audio.c -- I2S to and from the ES8388 at 8 kHz: the line's audio (the SLIC's VX, on the line-in jack) into the
// DTMF receiver, and the tone the line asks for out to the headphone jack (the SLIC's VR).  Read and write go in
// step, a 10 ms block at a time, so the tone follows the line's state within a block or two.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "aec.h"
#include "board.h"
#include "driver/i2s_std.h"
#include "dtmf.h"
#include "esp_clk_tree.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gridline.h"
#include "bt.h"
#include "modem.h"
#include "sdkconfig.h"
#include "tonegen.h"
#include "vlink.h"

static const char *TAG = "audio";
static i2s_chan_handle_t tx, rx;

static modem_t modem;

static int line_get(void *ctx)
{
    uint8_t b;
    return xStreamBufferReceive(to_line, &b, 1, 0) == 1 ? b : -1;
}

static void line_put(void *ctx, uint8_t b) { xStreamBufferSend(from_line, &b, 1, 0); }

static void call_over(const char *why)
{
    dte_ev_t d = {.type = DE_END, .why = why};
    cmd_t c = {CMD_HANGUP, 0};
    modem_baud = 0;
    xQueueSend(cmd_q, &c, 0);
    xQueueSend(dte_q, &d, 0);
}

static void on_modem(void *ctx, const modem_ev_t *e)
{
    dte_ev_t d = {.dbfs = e->dbfs, .hz = e->hz, .sent = e->sent, .echo = e->echo, .snr = e->snr};
    switch (e->type) {
    case ME_CONNECT:
        modem_baud = d.n = e->baud;
        d.type = DE_CONNECT;
        xQueueSend(dte_q, &d, 0);
        break;
    case ME_HEARD: d.type = DE_HEARD; xQueueSend(dte_q, &d, 0); break;
    case ME_RETRAIN: d.type = DE_RETRAIN; xQueueSend(dte_q, &d, 0); break;
    case ME_NO_CARRIER: call_over("no carrier from the caller that we could use"); break;
    case ME_LOST: call_over("the caller's carrier went"); break;
    }
}

// The modem's turn at the line, while the tick says so.
static void modem_block(const int16_t *in, int16_t *out, int n)
{
    if (modem_on && modem.state == MS_OFF && !modem.ctx) {
        modem_cfg_t c;
        modem_default_cfg(&c);
        c.tx_dbm0 = modem_dbm0;
        c.answer = (modem_answer_t)modem_how;
        modem_init(&modem, &c, line_get, line_put, on_modem, &modem);       // (ctx set: this call has started)
        modem_us = 0;
        xStreamBufferReset(to_line);
        xStreamBufferReset(from_line);
        modem_answer(&modem);
    } else if (!modem_on && modem.ctx) {
        int was = modem.state;
        modem_stop(&modem);
        modem.ctx = NULL;                                                   // ready for the next call
        if (was != MS_OFF) call_over("hung up");
    }
    if (modem_on) {
        int64_t t0 = esp_timer_get_time();
        modem_run(&modem, in, out, n);
        int us = (int)(esp_timer_get_time() - t0);
        if (us > modem_us) modem_us = us;
    }
    modem_snr = modem.ctx && modem.state == MS_ONLINE && modem.baud > 300 ? (int)v22_rx_snr(&modem.rx22) : 0;
}

// A voice call's block: the computer's audio out, the line's in with our echo taken off.
static aec_t aec;

static void voice_block(int16_t *in, int16_t *out, int n)
{
    static int was;
    static uint8_t up[160];
    static int nup;
    if (voice_flush || voice_on != was) {
        xStreamBufferReset(to_line);
        if (voice_on != was) {
            xStreamBufferReset(from_line);
            if (voice_on) aec_call(&aec);
            nup = 0;
        }
        was = voice_on;
        voice_flush = 0;
    }
    if (!was) return;
    uint8_t d[GL_BLOCK];
    size_t got = xStreamBufferReceive(to_line, d, (size_t)n, 0);
    for (int k = 0; k < n; k++) out[k] = k < (int)got ? ulaw_to(d[k]) : 0;
    aec_run(&aec, out, in, in, n);
    voice_erle = (int)aec_erle(&aec);
    for (int k = 0; k < n; k++) {
        up[nup++] = ulaw_from(in[k]);
        if (nup == (int)sizeof up) { xStreamBufferSend(from_line, up, sizeof up, 0); nup = 0; }
    }
}

// A cell call's block: the cell phone's sound out, the line's back with our echo taken off, so the far end doesn't hear
// itself.  A key's tone stays here: the phone sends the other end its own (cell.c).
static void cell_block(int16_t *in, int16_t *out, int n, int key)
{
    static int was;
    static float kept[AEC_TAPS];
    if (cell_on != was) {
        was = cell_on;
        aec.open = was;
        if (was) {
            bt_audio_flush();
            aec_call(&aec);
            memcpy(kept, aec.w, sizeof kept);       // ringback and other tones teach it the line badly: Claude's
        } else {                                    // calls get back what they had learned
            memcpy(aec.w, kept, sizeof kept);
            memcpy(aec.l, kept, sizeof kept);
        }
    }
    if (!was) return;
    bt_audio(NULL, out, n);
    aec_run(&aec, out, in, in, n);
    voice_erle = (int)aec_erle(&aec);
    int16_t quiet[GL_BLOCK] = {0};
    bt_audio(key ? quiet : in, NULL, n);
}

static void audio_task(void *arg)
{
    static int16_t in[GL_BLOCK * 2], out[GL_BLOCK * 2], mono[GL_BLOCK], tone[GL_BLOCK];
    static dtmf_t dt;
    static tonegen_t tg;
    dtmf_init(&dt, GL_RATE, NULL);
    tonegen_init(&tg, GL_RATE);
    aec_init(&aec);
    int trim = tone_trim, busy = busy_boost;
    tonegen_set_trim(&tg, trim);
    tonegen_set_busy(&tg, busy);
    double sumsq = 0, sumsq_l = 0, sumsq_r = 0;
    int peak = 0, nsamp = 0, keys_in_sec = 0;

    for (;;) {
        size_t got = 0;
        if (i2s_channel_read(rx, in, sizeof in, &got, portMAX_DELAY) != ESP_OK) continue;
        int n = (int)(got / 4);
        const int ch = in_right ? 1 : 0;
        for (int k = 0; k < n; k++) mono[k] = in[2 * k + ch];

        if (tone_trim != trim) { trim = tone_trim; tonegen_set_trim(&tg, trim); }
        if (busy_boost != busy) { busy = busy_boost; tonegen_set_busy(&tg, busy); }
        tonegen_set(&tg, (tone_id_t)tone_now);
        tonegen_fill(&tg, tone, n);
        modem_block(mono, tone, n);                 // (in the tone's place)
        voice_block(mono, tone, n);                 // (likewise; and takes our echo out of mono)
        cell_block(mono, tone, n, dtmf_held(&dt));  // (likewise)

        char keys[4];
        int m = modem_on ? 0 : dtmf_feed(&dt, mono, n, keys, 4);
        for (int j = 0; j < m; j++) xQueueSend(digit_q, &keys[j], 0);
        keys_in_sec += m;

        for (int k = 0; k < n; k++) out[2 * k] = out[2 * k + 1] = tone[k];
        size_t put = 0;
        i2s_channel_write(tx, out, (size_t)n * 4, &put, portMAX_DELAY);

        if (level_secs > 0) {                       // the bench's level meter, once a second
            for (int k = 0; k < n; k++) {
                sumsq_l += (double)in[2 * k] * in[2 * k];
                sumsq_r += (double)in[2 * k + 1] * in[2 * k + 1];
                int v = mono[k];
                sumsq += (double)v * v;
                if (v < 0) v = -v;
                if (v > peak) peak = v;
            }
            nsamp += n;
            if (nsamp >= GL_RATE) {
#define DBFS(x) (20 * log10((x) > 1e-7 ? (x) : 1e-7))
                double rms = sqrt(sumsq / nsamp) / 32768.0;
                double rl = sqrt(sumsq_l / nsamp) / 32768.0, rr = sqrt(sumsq_r / nsamp) / 32768.0;
                say("level: in rms %.1f dBFS (L %.1f, R %.1f; listening to %c), peak %.1f dBFS; dtmf last block "
                       "row %.1f col %.1f (%c); keys %d; out %s\n",
                       DBFS(rms), DBFS(rl), DBFS(rr), in_right ? 'R' : 'L', DBFS(peak / 32768.0), dt.last.row_dbfs,
                       dt.last.col_dbfs, dt.last.key ? dt.last.key : '-', keys_in_sec, tone_name(tg.id));
                sumsq = sumsq_l = sumsq_r = 0; peak = 0; nsamp = 0; keys_in_sec = 0;
                level_secs--;
            }
        } else {
            sumsq = sumsq_l = sumsq_r = 0; peak = 0; nsamp = 0; keys_in_sec = 0;
        }
    }
}

esp_err_t audio_start(void)
{
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    cc.dma_desc_num = 4;
    cc.dma_frame_num = GL_BLOCK;
    cc.auto_clear = true;                           // an underrun sends silence, not the last block again
    esp_err_t r = i2s_new_channel(&cc, &tx, &rx);
    if (r != ESP_OK) return r;

    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(GL_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = board.mclk,
            .bclk = board.bck,
            .ws = board.ws,
            .dout = board.dout,
            .din = board.din,
            .invert_flags = {.mclk_inv = false, .bclk_inv = false, .ws_inv = false},
        },
    };
    sc.clk_cfg.clk_src = I2S_CLK_SRC_APLL;          // 2.048 MHz MCLK exactly, not divided down from 160 MHz
    sc.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    // The APLL can't make 6.144 MHz exactly; it settles 2 Hz low (0.3 ppm), and the driver warns about it when the
    // second direction joins the same clock.  Quiet that, and report the clock it really runs at below.
    esp_log_level_set("i2s_common", ESP_LOG_ERROR);
    r = i2s_channel_init_std_mode(tx, &sc);
    if (r == ESP_OK) r = i2s_channel_init_std_mode(rx, &sc);
    esp_log_level_set("i2s_common", ESP_LOG_WARN);
    if (r != ESP_OK) return r;
    if ((r = i2s_channel_enable(tx)) != ESP_OK) return r;
    if ((r = i2s_channel_enable(rx)) != ESP_OK) return r;
    uint32_t apll = 0;
    esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_APLL, ESP_CLK_TREE_SRC_FREQ_PRECISION_EXACT, &apll);
    ESP_LOGI(TAG, "I2S at %d Hz (APLL %lu Hz): MCLK IO%d, BCK IO%d, WS IO%d, out IO%d, in IO%d", GL_RATE,
             (unsigned long)apll, board.mclk, board.bck, board.ws, board.dout, board.din);
    return ESP_OK;
}

void audio_run(void)
{
    xTaskCreatePinnedToCore(audio_task, "audio", 6144, NULL, 10, NULL, 1);
}
