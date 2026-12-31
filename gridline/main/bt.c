// bt.c -- see bt.h.  The stack's callbacks only post to bt_q (or move bytes); the bt task runs cell.c and tells the
// phone and the line what it decides.
#include "bt.h"
#include "sdkconfig.h"

#if CONFIG_GRIDLINE_BT

#include <stdlib.h>
#include <string.h>
#include "cell.h"
#include "esp_bt.h"
#include "esp_bt_device.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_hf_client_api.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_spp_api.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "gridline.h"
#include "jbuf.h"
#include "nvs.h"
#include "nvs_flash.h"

#define NAME "GRIDLINE"
#define SPP_CHANNEL 5                   // claude-link's rfcomm.py connects to it by number
#define PAIR_MS 120000
#define REDIAL_MS 60000                 // how often we look for the cell phone while it's away ...
#define REDIAL_SOON_MS 15000            // ... and in the first minutes after power-up
#define SOON_MS 180000

// Bluedroid's own switch, which its public API leaves on: without it a device that says it can't show a number pairs
// silently, whenever it likes ("just works").
extern void BTM_SetPairableMode(uint8_t allow_pairing, uint8_t connect_only_paired);

// What we answer when something pairs.  Bluedroid says we don't need the numbers compared, and a phone that doesn't ask
// either (an iPhone) then pairs without showing any.  Its API can't change that, so the linker puts this in front
// (CMakeLists.txt): compare them (bit 0), and keep the pairing (dedicated bonding, 2, if it said so; else general, 4).
extern void __real_bta_dm_co_io_req(uint8_t *bda, uint8_t *io_cap, uint8_t *oob, uint8_t *auth_req, uint8_t is_orig);
void __wrap_bta_dm_co_io_req(uint8_t *bda, uint8_t *io_cap, uint8_t *oob, uint8_t *auth_req, uint8_t is_orig)
{
    __real_bta_dm_co_io_req(bda, io_cap, oob, auth_req, is_orig);
    if (!(*auth_req & 6)) *auth_req |= 4;
    *auth_req |= 1;
}

typedef enum { BE_LINE, BE_LINK, BE_CALL, BE_SETUP, BE_HELD, BE_AUDIO, BE_CALLER, BE_ERROR, BE_CODE, BE_PAIRED, BE_PAIR,
               BE_FORGET, BE_RINGING, BE_NEAR } be_type_t;
typedef struct {
    be_type_t type;
    int v;
    uint8_t bda[6];
    union { line_event_t e; char text[32]; };
} be_t;

static QueueHandle_t bt_q;
static cell_t cell;
static uint8_t cell_bda[6];
static int have_bda;
static volatile int pairing;
static uint32_t t_pair, t_look;
static bt_state_t st;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static const char *trouble;             // why Bluetooth isn't running

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void post(be_type_t t, int v, const uint8_t *bda, const char *text)
{
    be_t b;
    memset(&b, 0, sizeof b);
    b.type = t;
    b.v = v;
    if (bda) memcpy(b.bda, bda, 6);
    if (text) strlcpy(b.text, text, sizeof b.text);
    xQueueSend(bt_q, &b, pdMS_TO_TICKS(20));
}

void bt_line(const line_event_t *e)
{
    if (!bt_q || (e->type != LE_ROUTE && e->type != LE_STATE && e->type != LE_DIGIT && e->type != LE_FLASH)) return;
    be_t b;
    memset(&b, 0, sizeof b);
    b.type = BE_LINE;
    b.e = *e;
    xQueueSend(bt_q, &b, 0);
}

// ---- what's kept through a power cut ----

static void keep(const char *key, const void *d, size_t n)
{
    nvs_handle_t h;
    if (nvs_open("gridline", NVS_READWRITE, &h) != ESP_OK) return;
    if (d) nvs_set_blob(h, key, d, n); else nvs_erase_key(h, key);
    nvs_commit(h);
    nvs_close(h);
}

static int kept(const char *key, void *d, size_t n)
{
    nvs_handle_t h;
    size_t m = n;
    if (nvs_open("gridline", NVS_READONLY, &h) != ESP_OK) return 0;
    int ok = nvs_get_blob(h, key, d, &m) == ESP_OK && m == n;
    nvs_close(h);
    return ok;
}

// ---- the serial port ----

volatile int bt_port_up;
static volatile uint32_t spp;           // the connection's handle
static volatile int spp_busy, spp_full;
static StreamBufferHandle_t spp_rx, spp_tx;
static SemaphoreHandle_t spp_mu;        // more than one task writes

static void on_spp(esp_spp_cb_event_t ev, esp_spp_cb_param_t *p)
{
    switch (ev) {
    case ESP_SPP_INIT_EVT:
        esp_spp_start_srv(ESP_SPP_SEC_AUTHENTICATE | ESP_SPP_SEC_ENCRYPT, ESP_SPP_ROLE_SLAVE, SPP_CHANNEL, NAME);
        break;
    case ESP_SPP_SRV_OPEN_EVT:
        if (p->srv_open.status != ESP_SPP_SUCCESS) break;
        if (bt_port_up) { esp_spp_disconnect(p->srv_open.handle); break; }      // one computer at a time
        spp = p->srv_open.handle;
        spp_busy = spp_full = 0;
        bt_port_up = 1;
        break;
    case ESP_SPP_CLOSE_EVT: if (p->close.handle == spp) bt_port_up = 0; break;
    case ESP_SPP_DATA_IND_EVT:
        if (p->data_ind.handle == spp) xStreamBufferSend(spp_rx, p->data_ind.data, p->data_ind.len, pdMS_TO_TICKS(100));
        break;
    case ESP_SPP_WRITE_EVT: spp_full = p->write.cong; spp_busy = 0; break;
    case ESP_SPP_CONG_EVT: spp_full = p->cong.cong; break;
    default: break;
    }
}

int bt_port_read(uint8_t *b, int n) { return spp_rx ? (int)xStreamBufferReceive(spp_rx, b, (size_t)n, 0) : 0; }

void bt_port_write(const void *d, size_t n)
{
    if (!bt_port_up) return;
    xSemaphoreTake(spp_mu, portMAX_DELAY);
    xStreamBufferSend(spp_tx, d, n, pdMS_TO_TICKS(50));
    xSemaphoreGive(spp_mu);
}

void bt_port_pump(void)
{
    static uint8_t b[512];
    static int n;                       // (kept if the stack didn't take it)
    static uint32_t whose;
    if (!bt_port_up) { n = 0; if (spp_tx) xStreamBufferReset(spp_tx); return; }
    if (whose != spp) { whose = spp; n = 0; }
    if (spp_busy || spp_full) return;
    if (!n) n = (int)xStreamBufferReceive(spp_tx, b, sizeof b, 0);
    if (!n) return;
    spp_busy = 1;
    if (esp_spp_write(spp, n, b) == ESP_OK) n = 0; else spp_busy = 0;
}

// ---- pairing ----

static void pair_window(int on)
{
    pairing = on;
    t_pair = now_ms();
    BTM_SetPairableMode(on, 0);         // (its "only paired" refuses pairings loaded at power-up; our services want one anyway)
    esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, on ? ESP_BT_GENERAL_DISCOVERABLE : ESP_BT_NON_DISCOVERABLE);
    portENTER_CRITICAL(&mux);
    st.pairing = (uint8_t)on;
    st.code = 0;
    portEXIT_CRITICAL(&mux);
}

static void on_gap(esp_bt_gap_cb_event_t ev, esp_bt_gap_cb_param_t *p)
{
    switch (ev) {
    case ESP_BT_GAP_CFM_REQ_EVT:        // the other side's owner compares the number with the display's, and says
        esp_bt_gap_ssp_confirm_reply(p->cfm_req.bda, pairing);
        if (pairing) post(BE_CODE, (int)p->cfm_req.num_val, p->cfm_req.bda, NULL);
        break;
    case ESP_BT_GAP_PIN_REQ_EVT: esp_bt_gap_pin_reply(p->pin_req.bda, false, 0, NULL); break;   // (before Bluetooth 2.1)
    case ESP_BT_GAP_AUTH_CMPL_EVT:
        if (p->auth_cmpl.stat != ESP_BT_STATUS_SUCCESS) { post(BE_PAIRED, 0, p->auth_cmpl.bda, NULL); break; }
        if (p->auth_cmpl.lk_type != ESP_BT_LINK_KEY_AUTHED_COMB_P192 && p->auth_cmpl.lk_type != ESP_BT_LINK_KEY_AUTHED_COMB_P256
            && p->auth_cmpl.lk_type != ESP_BT_LINK_KEY_CHG_COMB) {              // (that one: a good key, renewed)
            esp_bt_gap_remove_bond_device(p->auth_cmpl.bda);                    // nobody compared anything
            post(BE_PAIRED, -1, p->auth_cmpl.bda, NULL);
            break;
        }
        post(BE_PAIRED, 1, p->auth_cmpl.bda, (const char *)p->auth_cmpl.device_name);
        break;
    case ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT: post(BE_NEAR, 0, NULL, NULL); break;
    default: break;
    }
}

// ---- the cell phone ----

static jbuf_t down, up;                 // its sound to the line, and the line's to it
static volatile int sound;
static volatile int owed;               // bytes to send: as many as came, so the phone's clock sets the pace
static volatile uint32_t came, went;    // packets, this call
static volatile int loud_in, loud_out;  // peaks since 'cell' last asked

static void hf_in(const uint8_t *b, uint32_t n)
{
    int16_t x[120];
    int m = (int)(n / 2) > 120 ? 120 : (int)(n / 2);
    memcpy(x, b, (size_t)m * 2);
    jb_put(&down, x, m);
    for (int k = 0; k < m; k++) if (abs(x[k]) > loud_in) loud_in = abs(x[k]);
    came++;
    owed = owed + (int)n > 960 ? 960 : owed + (int)n;
    esp_hf_client_outgoing_data_ready();
}

// The stack calls this over and over, a packet's memory each time, till it gets less than it asked for.
static uint32_t hf_out(uint8_t *b, uint32_t n)
{
    if (!n || owed < (int)n) return 0;
    owed -= (int)n;
    went++;
    int16_t x[120];
    int m = (int)(n / 2) > 120 ? 120 : (int)(n / 2);
    memset(b, 0, n);
    jb_get(&up, x, m);
    memcpy(b, x, (size_t)m * 2);
    for (int k = 0; k < m; k++) if (abs(x[k]) > loud_out) loud_out = abs(x[k]);
    return n;
}

static int16_t scaled(int v, int k) { v = v * k / 256; return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

static struct { int8_t to_line, to_cell, ring, spare; } set = {0, 0, 1, 0};      // dB, dB; kept
static volatile int k_line = 256, k_cell = 256;

static int gain(int db)
{
    static const int step[6] = {256, 287, 323, 362, 406, 456};      // 0 to 5 dB
    int g = step[((db % 6) + 6) % 6], o = (db - ((db % 6) + 6) % 6) / 6;
    return o >= 0 ? g << o : g >> -o;
}

void bt_audio(const int16_t *in, int16_t *out, int n)
{
    int16_t x[GL_BLOCK];
    if (n > GL_BLOCK) n = GL_BLOCK;
    if (in) {
        for (int k = 0; k < n; k++) x[k] = scaled(in[k], k_cell);
        if (sound) jb_put(&up, x, n);
    }
    if (out) {
        jb_get(&down, out, n);
        for (int k = 0; k < n; k++) out[k] = scaled(out[k], k_line);
    }
}

void bt_audio_flush(void) { jb_flush(&down); }

static void on_hf(esp_hf_client_cb_event_t ev, esp_hf_client_cb_param_t *p)
{
    switch (ev) {
    case ESP_HF_CLIENT_CONNECTION_STATE_EVT:
        if (p->conn_stat.state == ESP_HF_CLIENT_CONNECTION_STATE_SLC_CONNECTED) post(BE_LINK, 1, p->conn_stat.remote_bda, NULL);
        else if (p->conn_stat.state == ESP_HF_CLIENT_CONNECTION_STATE_DISCONNECTED) post(BE_LINK, 0, p->conn_stat.remote_bda, NULL);
        break;
    case ESP_HF_CLIENT_AUDIO_STATE_EVT:
        if (p->audio_stat.state == ESP_HF_CLIENT_AUDIO_STATE_CONNECTED) {
            owed = 0;
            came = went = 0;
            sound = 1;
            esp_hf_client_register_data_callback(hf_in, hf_out);
            post(BE_AUDIO, 1, NULL, NULL);
        } else if (p->audio_stat.state == ESP_HF_CLIENT_AUDIO_STATE_DISCONNECTED) {
            sound = 0;
            post(BE_AUDIO, 0, NULL, NULL);
        }
        break;
    case ESP_HF_CLIENT_CIND_CALL_EVT: post(BE_CALL, p->call.status, NULL, NULL); break;
    case ESP_HF_CLIENT_CIND_CALL_SETUP_EVT: post(BE_SETUP, p->call_setup.status, NULL, NULL); break;
    case ESP_HF_CLIENT_CIND_CALL_HELD_EVT: post(BE_HELD, p->call_held.status, NULL, NULL); break;
    case ESP_HF_CLIENT_CLIP_EVT: post(BE_CALLER, 0, NULL, p->clip.number ? p->clip.number : ""); break;
    case ESP_HF_CLIENT_AT_RESPONSE_EVT: if (p->at_response.code != ESP_HF_AT_RESPONSE_CODE_OK) post(BE_ERROR, 0, NULL, NULL); break;
    default: break;
    }
}

static void to_line_(cmd_type_t t) { cmd_t c = {t, 0}; xQueueSend(cmd_q, &c, pdMS_TO_TICKS(20)); }

static void on_act(void *ctx, cell_act_t a, const char *arg)
{
    switch (a) {
    case CA_LINE_RING: to_line_(CMD_CELL_RING); break;
    case CA_LINE_STOP: to_line_(CMD_CELL_STOP); break;
    case CA_LINE_OVER: to_line_(CMD_CELL_OVER); break;
    case CA_LINE_REFUSE: to_line_(CMD_CELL_REFUSE); break;
    case CA_ANSWER: esp_hf_client_answer_call(); break;
    case CA_HANGUP: esp_hf_client_reject_call(); break;
    case CA_DIAL: say("CELL dials %s\n", arg); esp_hf_client_dial(arg); break;
    case CA_KEY: esp_hf_client_send_dtmf(arg[0]); break;
    case CA_SWAP: esp_hf_client_send_chld_cmd(ESP_HF_CHLD_TYPE_HOLD_ACC, 0); break;
    case CA_AUDIO_ON: esp_hf_client_connect_audio(cell_bda); break;
    case CA_AUDIO_OFF: esp_hf_client_disconnect_audio(cell_bda); break;
    }
}

static void forget(void)
{
    int n = esp_bt_gap_get_bond_device_num();
    esp_bd_addr_t *l = n > 0 ? malloc((size_t)n * sizeof *l) : NULL;
    if (l && esp_bt_gap_get_bond_device_list(&n, l) == ESP_OK)
        for (int k = 0; k < n; k++) esp_bt_gap_remove_bond_device(l[k]);
    free(l);
    have_bda = 0;
    keep("cell", NULL, 0);
}

static void handle(const be_t *b)
{
    uint32_t now = now_ms();
    switch (b->type) {
    case BE_LINE:
        cell_line(&cell, now, &b->e);
        if (b->e.type == LE_ROUTE && b->e.route == ROUTE_PAIR) post(BE_PAIR, 1, NULL, NULL);
        break;
    case BE_LINK:
        if (b->v && have_bda && memcmp(cell_bda, b->bda, 6)) {
            if (!pairing && now - t_pair > PAIR_MS) {           // one phone: the last one paired
                esp_hf_client_disconnect((uint8_t *)b->bda);
                break;
            }
            have_bda = 0;
        } else if (!b->v && have_bda && memcmp(cell_bda, b->bda, 6)) break;
        if (b->v) {
            if (!have_bda) { memcpy(cell_bda, b->bda, 6); have_bda = 1; keep("cell", cell_bda, 6); }
            esp_hf_client_volume_update(ESP_HF_VOLUME_CONTROL_TARGET_SPK, 15);
            esp_hf_client_volume_update(ESP_HF_VOLUME_CONTROL_TARGET_MIC, 15);
        }
        if (b->v != cell.link) say("CELL phone %s\n", b->v ? "connected" : "gone");
        cell_link(&cell, b->v);
        t_look = now;
        break;
    case BE_CALL: cell.call = b->v != 0; break;
    case BE_SETUP:
        cell.setup = b->v >= 0 && b->v <= 3 ? (cell_setup_t)b->v : SETUP_NONE;
        if (cell.setup != SETUP_INCOMING) cell.caller[0] = 0;
        break;
    case BE_HELD: cell.held = b->v != 0; break;
    case BE_AUDIO:
        if (b->v != cell.audio) say("CELL sound %s\n", b->v ? "here" : "gone");
        cell.audio = b->v;
        break;
    case BE_CALLER:
        if (strcmp(cell.caller, b->text)) say("CELL call from %s\n", b->text);
        strlcpy(cell.caller, b->text, sizeof cell.caller);
        break;
    case BE_ERROR: cell_failed(&cell); break;
    case BE_CODE:
        say("BT pairing: does the other side show %06d?\n", b->v);
        portENTER_CRITICAL(&mux);
        st.code = (uint32_t)b->v ? (uint32_t)b->v : 1000000;    // (000000 is a code too)
        portEXIT_CRITICAL(&mux);
        break;
    case BE_PAIRED:
        if (b->v > 0) say("BT paired with %s\n", b->text);
        else say(b->v ? "BT refused a device that can't compare numbers\n" : "BT pairing failed\n");
        if (b->v > 0 && pairing) pair_window(0);
        t_look = now;
        break;
    case BE_PAIR:
        pair_window(b->v);
        say(b->v ? "BT pairing for 2 minutes: look for " NAME "\n" : "BT pairing off\n");
        break;
    case BE_FORGET: forget(); say("BT forgot every phone and computer\n"); break;
    case BE_RINGING: cell.ring_on = b->v; break;
    case BE_NEAR: t_look = now; break;  // someone is connecting: ours at the same moment would spoil the phone's
    }
}

static void bt_task(void *arg)
{
    be_t b;
    t_pair = now_ms() - PAIR_MS - 1;
    uint32_t t0 = now_ms();
    t_look = t0 - REDIAL_SOON_MS + 5000;
    for (;;) {
        if (xQueueReceive(bt_q, &b, pdMS_TO_TICKS(20)) == pdTRUE) handle(&b);
        uint32_t now = now_ms();
        cell_tick(&cell, now);
        cell_link_up = cell.link;
        if (pairing && now - t_pair > PAIR_MS) { pair_window(0); say("BT pairing off: nothing paired\n"); }
        if (have_bda && !cell.link && !pairing && cell.line == LS_IDLE && now - t_look > (now - t0 < SOON_MS ? REDIAL_SOON_MS : REDIAL_MS)) {
            t_look = now;
            esp_hf_client_connect(cell_bda);
        }
        portENTER_CRITICAL(&mux);
        st.cell = (uint8_t)cell.link;
        st.port = (uint8_t)bt_port_up;
        memcpy(st.caller, cell.caller, sizeof st.caller);
        portEXIT_CRITICAL(&mux);
    }
}

void bt_status(bt_state_t *s)
{
    portENTER_CRITICAL(&mux);
    *s = st;
    portEXIT_CRITICAL(&mux);
}

static void apply(void) { k_line = gain(set.to_line); k_cell = gain(set.to_cell); }

void bt_command(char *arg, void (*out)(const char *fmt, ...))
{
    if (trouble) { out("Bluetooth isn't running: %s\n", trouble); return; }
    if (arg && !strcmp(arg, "pair")) post(BE_PAIR, 1, NULL, NULL);
    else if (arg && !strcmp(arg, "forget")) post(BE_FORGET, 0, NULL, NULL);
    else {
        const uint8_t *a = esp_bt_dev_get_address();
        if (a) out(NAME " is %02X:%02X:%02X:%02X:%02X:%02X, %d paired", a[0], a[1], a[2], a[3], a[4], a[5], esp_bt_gap_get_bond_device_num());
        out("; cell phone %s; computer %s; %u bytes of memory free, %u at the least\n", cell.link ? "connected" : have_bda ? "away" : "none",
            bt_port_up ? "connected" : "not connected", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
            (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    }
}

void cell_command(char *arg, char *arg2, void (*out)(const char *fmt, ...))
{
    if (trouble) { out("Bluetooth isn't running: %s\n", trouble); return; }
    int v = arg2 ? atoi(arg2) : 0;
    v = v < -24 ? -24 : v > 18 ? 18 : v;
    if (arg && arg2 && !strcmp(arg, "ring")) { set.ring = !strcmp(arg2, "on"); post(BE_RINGING, set.ring, NULL, NULL); }
    else if (arg && arg2 && !strcmp(arg, "hear")) set.to_line = (int8_t)v;
    else if (arg && arg2 && !strcmp(arg, "talk")) set.to_cell = (int8_t)v;
    if (arg && arg2) { apply(); keep("cellset", &set, sizeof set); }
    out("cell calls: ring %s, hear %+d dB, talk %+d dB; phone %s, call %d, setup %d, sound %s; clocks: %u and %u slips, %u and %u gaps\n",
        set.ring ? "on" : "off", set.to_line, set.to_cell, cell.link ? "connected" : "not connected", cell.call, cell.setup,
        sound ? "here" : "not here", (unsigned)down.slips, (unsigned)up.slips, (unsigned)down.gaps, (unsigned)up.gaps);
    out("packets: %u from the phone, peak %d; %u to it, peak %d; %u bytes of memory free\n", (unsigned)came, loud_in, (unsigned)went, loud_out,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    loud_in = loud_out = 0;
}

static const char *bring_up(void)
{
    esp_err_t r = nvs_flash_init();
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) { nvs_flash_erase(); r = nvs_flash_init(); }
    if (r != ESP_OK) return "no storage for pairings";
    have_bda = kept("cell", cell_bda, 6);
    kept("cellset", &set, sizeof set);
    apply();
    esp_bt_controller_config_t c = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    if (esp_bt_controller_init(&c) != ESP_OK || esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT) != ESP_OK) return "the radio didn't start";
    if (esp_bluedroid_init() != ESP_OK || esp_bluedroid_enable() != ESP_OK) return "the stack didn't start";
    BTM_SetPairableMode(0, 0);
    jb_init(&down, 240);
    jb_init(&up, 240);
    spp_rx = xStreamBufferCreate(4096, 1);
    spp_tx = xStreamBufferCreate(4096, 1);
    spp_mu = xSemaphoreCreateMutex();
    bt_q = xQueueCreate(24, sizeof(be_t));
    if (!spp_rx || !spp_tx || !spp_mu || !bt_q) return "out of memory";
    cell_init(&cell, on_act, NULL);
    cell.ring_on = set.ring;

    esp_bt_gap_register_callback(on_gap);
    esp_bt_gap_set_device_name(NAME);
    esp_bt_io_cap_t io = ESP_BT_IO_CAP_IO;                      // both sides show a number
    esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &io, sizeof io);
    esp_hf_client_register_callback(on_hf);
    if (esp_hf_client_init() != ESP_OK) return "no hands-free";
    esp_spp_register_callback(on_spp);
    esp_spp_cfg_t s = {.mode = ESP_SPP_MODE_CB, .enable_l2cap_ertm = false};
    if (esp_spp_enhanced_init(&s) != ESP_OK) return "no serial port";
    esp_bt_cod_t cod = {.major = ESP_BT_COD_MAJOR_DEV_AV, .minor = 2, .service = ESP_BT_COD_SRVC_AUDIO | ESP_BT_COD_SRVC_TELEPHONY};
    esp_bt_gap_set_cod(cod, ESP_BT_INIT_COD);                   // a hands-free kit, to a phone looking for one
    if (xTaskCreate(bt_task, "bt", 4096, NULL, 6, NULL) != pdPASS) return "out of memory";
    pair_window(0);
    return NULL;
}

void bt_start(void)
{
    trouble = "still starting";
    trouble = bring_up();
    if (trouble) ESP_LOGE("bt", "Bluetooth isn't running: %s", trouble);
    else ESP_LOGI("bt", "Bluetooth on as " NAME ", %u bytes of memory free", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

#else

volatile int bt_port_up;
void bt_start(void) {}
void bt_status(bt_state_t *s) { *s = (bt_state_t){0}; }
void bt_command(char *arg, void (*out)(const char *fmt, ...)) { out("no Bluetooth in this build\n"); }
void cell_command(char *arg, char *arg2, void (*out)(const char *fmt, ...)) { out("no Bluetooth in this build\n"); }
void bt_line(const line_event_t *e) {}
int bt_port_read(uint8_t *b, int n) { return 0; }
void bt_port_write(const void *d, size_t n) {}
void bt_port_pump(void) {}
void bt_audio(const int16_t *up, int16_t *down, int n) { if (down) for (int k = 0; k < n; k++) down[k] = 0; }
void bt_audio_flush(void) {}

#endif
