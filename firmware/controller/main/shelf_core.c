// See shelf.h. Everything here runs on one task; others see copies (shelf_view) and ask
// through a queue (shelf_do).
#include "shelf.h"
#include "slot_map.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "panel_model.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "shelf";
extern const uint8_t BAY_IMAGE[] asm("_binary_bay_bin_start"), BAY_IMAGE_END[] asm("_binary_bay_bin_end");

#define OFFLINE_MS   8000            // a card says how it is every second; reading a tag can hold it up
#define MISMATCH_MS  25000
#define RETRY_MS     30000
#define COLOR_MS     15000           // a card reading a tag gets to its color sensor late
#define UNTAGGED_MS  30000           // full this long with no tag read: it has none
#define SATURATED    262000          // the sensor counts to 18 bits

// A tag we have met. Kept after its spool leaves, so that moving a spool from one slot to
// another, or a restart, is not reported to nuvoxel.com as a new scan.
#define TAGS 96
typedef struct {
    bool     used, asked, done;
    sp_tag_t t;
    uint8_t *data;                   // until nuvoxel.com has it
    int      n;
    char     name[48], material[20];
    bool     has_color;
    uint8_t  r, g, b;
    uint32_t seen, retry;
} tag_t;

typedef struct {
    uint32_t id, heard, mismatch;
    uint8_t  node, fw;
    bool     online, resend;
    sp_state_t st;
    bool     have_st;
    slot_map_t map;
    // Per slot. All but white is about the spool in it now, and forgotten when it leaves.
    uint32_t light[2][4], white[2][3];            // white[s][0] 0: not taught
    bool     measured[2], plain[2], plain_asked[2];
    uint8_t  plain_rgb[2][4];                     // [3]: it has a color
    uint32_t color_asked[2], white_asked[2], since[2], plain_retry[2];
} card_t;

// What is kept of a card's slots across a restart (NVS, by the card's own id).
typedef struct { uint8_t len, uid[8]; char name[48], material[20]; uint8_t has_color, r, g, b, plain; } kept_slot_t;

static tag_t       *s_tags;
static card_t       s_card[BAYS_MAX];
static int          s_n, s_on_chain[2];
static sp_rx_t      s_rx[SP_NODES + 1];
static uint32_t     s_locate[SLOTS_MAX];          // until when
static bool         s_power, s_want_enum;
static uint32_t     s_enum_at, s_tried[16];
static int          s_tried_n;
static struct { bool got; uint8_t node, cmd, result, arg, fw; uint32_t id; } s_ack;

static SemaphoreHandle_t s_mx;
static shelf_view_t *s_view;
static QueueHandle_t s_cmds;
static nvs_handle_t  s_nvs;

// Spools with no tag that were lately taken out, by color: one that comes back is not new.
#define OUT_MAX 8
static struct { uint16_t part[3]; uint8_t rgb[4]; bool used; } s_out[OUT_MAX];
static int s_out_next;
typedef struct { uint8_t cmd; int16_t slot, arg; } ask_t;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000) | 1; }

static void note(const char *fmt, ...)
{
    char b[96];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof(b), fmt, a);
    va_end(a);
    if (b[0]) ESP_LOGI(TAG, "%s", b);
    xSemaphoreTake(s_mx, portMAX_DELAY);
    strlcpy(s_view->note, b, sizeof(s_view->note));
    s_view->version++;
    xSemaphoreGive(s_mx);
}

uint32_t shelf_version(void) { return s_view ? s_view->version : 0; }
void shelf_view(shelf_view_t *out)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    *out = *s_view;
    xSemaphoreGive(s_mx);
}
bool shelf_do(shelf_cmd_t cmd, int slot, int arg)
{
    ask_t a = {cmd, (int16_t)slot, (int16_t)arg};
    return s_cmds && xQueueSend(s_cmds, &a, 0) == pdTRUE;
}

// ── tags ─────────────────────────────────────────────────────────────────────
static tag_t *tag_find(const uint8_t *uid, uint8_t len)
{
    for (int i = 0; i < TAGS; i++)
        if (s_tags[i].used && s_tags[i].t.uid_len == len && !memcmp(s_tags[i].t.uid, uid, len)) return &s_tags[i];
    return NULL;
}
static bool tag_on_shelf(const tag_t *t)
{
    for (int i = 0; i < s_n; i++)
        for (int k = 0; k < SM_TAGS; k++) {
            const sm_tag_t *m = &s_card[i].map.tag[k];
            if (m->used && m->len == t->t.uid_len && !memcmp(m->uid, t->t.uid, m->len)) return true;
        }
    return false;
}
static tag_t *tag_add(const uint8_t *uid, uint8_t len)
{
    tag_t *t = tag_find(uid, len), *old = NULL;
    if (t) return t;
    for (int i = 0; i < TAGS && !t; i++) if (!s_tags[i].used) t = &s_tags[i];
    for (int i = 0; i < TAGS && !t; i++)
        if (!tag_on_shelf(&s_tags[i]) && (!old || (int32_t)(s_tags[i].seen - old->seen) < 0)) old = &s_tags[i];
    if (!t) t = old;
    if (!t) return NULL;
    free(t->data);
    memset(t, 0, sizeof(*t));
    t->used = true;
    t->t.uid_len = len;
    memcpy(t->t.uid, uid, len);
    return t;
}

// ── what is kept ─────────────────────────────────────────────────────────────
static void card_key(const card_t *c, char k[12]) { snprintf(k, 12, "c%08lx", (unsigned long)c->id); }
static void white_key(const card_t *c, char k[12]) { snprintf(k, 12, "w%08lx", (unsigned long)c->id); }

static void card_load(card_t *c)
{
    kept_slot_t k[2];
    size_t n = sizeof(k);
    char key[12];
    card_key(c, key);
    sm_init(&c->map);
    size_t wn = sizeof(c->white);
    char wk[12];
    white_key(c, wk);
    if (nvs_get_blob(s_nvs, wk, c->white, &wn) != ESP_OK || wn != sizeof(c->white)) memset(c->white, 0, sizeof(c->white));
    if (nvs_get_blob(s_nvs, key, k, &n) != ESP_OK || n != sizeof(k)) return;
    for (int s = 0; s < 2; s++) {
        if (k[s].plain) {
            c->plain[s] = true;
            memcpy(c->plain_rgb[s], (uint8_t[4]){k[s].r, k[s].g, k[s].b, k[s].has_color}, 4);
            continue;
        }
        if (!k[s].len || k[s].len > 8) continue;
        sm_remember(&c->map, s, k[s].uid, k[s].len);
        tag_t *t = tag_add(k[s].uid, k[s].len);
        if (!t || t->done) continue;
        t->done = true;
        t->seen = now_ms();
        memcpy(t->name, k[s].name, sizeof(t->name));
        memcpy(t->material, k[s].material, sizeof(t->material));
        t->name[sizeof(t->name) - 1] = t->material[sizeof(t->material) - 1] = 0;
        t->has_color = k[s].has_color; t->r = k[s].r; t->g = k[s].g; t->b = k[s].b;
    }
}

static void card_save(const card_t *c)
{
    kept_slot_t k[2], was[2];
    memset(k, 0, sizeof(k));
    for (int s = 0; s < 2; s++) {
        const sm_tag_t *m = sm_in(&c->map, s);
        const uint8_t *uid = m ? m->uid : c->map.was[s];
        uint8_t len = m ? m->len : c->map.was_len[s];
        if (!m && c->plain[s]) {
            const uint8_t *p = c->plain_rgb[s];
            k[s].plain = 1; k[s].r = p[0]; k[s].g = p[1]; k[s].b = p[2]; k[s].has_color = p[3];
            continue;
        }
        // Just started: its tag is not read yet, so what it was stays kept until the slot is empty.
        if (!m && c->map.known[s] && !c->map.occ[s]) continue;
        const tag_t *t = len ? tag_find(uid, len) : NULL;
        if (!t || !t->done) continue;                       // not looked up yet: ask again after a restart
        k[s].len = len;
        memcpy(k[s].uid, uid, len);
        strlcpy(k[s].name, t->name, sizeof(k[s].name));
        strlcpy(k[s].material, t->material, sizeof(k[s].material));
        k[s].has_color = t->has_color; k[s].r = t->r; k[s].g = t->g; k[s].b = t->b;
    }
    char key[12];
    size_t n = sizeof(was);
    card_key(c, key);
    if (nvs_get_blob(s_nvs, key, was, &n) == ESP_OK && n == sizeof(was) && !memcmp(was, k, sizeof(k))) return;
    if (nvs_set_blob(s_nvs, key, k, sizeof(k)) != ESP_OK || nvs_commit(s_nvs) != ESP_OK) ESP_LOGW(TAG, "could not save card %08lx", (unsigned long)c->id);
}

// ── the picture others see ───────────────────────────────────────────────────
static void publish(void)
{
    static shelf_view_t *v;
    if (!v) v = heap_caps_calloc(1, sizeof(*v), MALLOC_CAP_SPIRAM);
    if (!v) return;
    memset(v, 0, sizeof(*v));
    uint32_t now = now_ms();
    v->power = s_power;
    v->bays = s_n;
    for (int i = 0; i < s_n; i++) {
        const card_t *c = &s_card[i];
        v->bay[i] = (shelf_bay_t){.online = c->online, .node = c->node, .fw = c->fw, .flags = c->st.flags, .id = c->id,
                                  .tags = c->st.tags, .unplaced = sm_unplaced(&c->map) != NULL};
        for (int s = 0; s < 2; s++) {
            shelf_slot_t *o = &v->slot[i * 2 + s];
            o->sensor = c->have_st && c->st.sensors & SP_N_TOF(s);
            o->taught = c->st.sensors & SP_N_CAL(s);
            o->mm = c->have_st ? c->st.mm[s] : SP_MM_NONE;
            o->state = !c->online || !c->map.known[s] ? SL_OFFLINE : c->map.occ[s] ? SL_FULL : SL_EMPTY;
            o->located = s_locate[i * 2 + s] && (int32_t)(s_locate[i * 2 + s] - now) > 0;
            o->measured = c->measured[s];
            o->white_taught = c->white[s][0];
            memcpy(o->light, c->light[s], sizeof(o->light));
            const sm_tag_t *m = sm_in(&c->map, s);
            const tag_t *t = m ? tag_find(m->uid, m->len) : NULL;
            if (!t && c->plain[s] && o->state == SL_FULL) {
                const uint8_t *p = c->plain_rgb[s];
                o->plain = true;
                o->r = p[0]; o->g = p[1]; o->b = p[2]; o->has_color = p[3];
            }
            if (!t) continue;
            o->tagged = true;
            for (int k = 0; k < m->len; k++) snprintf(o->uid + k * 2, 3, "%02X", m->uid[k]);
            o->looked_up = t->done;
            strlcpy(o->name, t->name, sizeof(o->name));
            strlcpy(o->material, t->material, sizeof(o->material));
            o->has_color = t->has_color; o->r = t->r; o->g = t->g; o->b = t->b;
        }
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    v->version = s_view->version;
    memcpy(v->note, s_view->note, sizeof(v->note));
    if (memcmp(v, s_view, sizeof(*v))) { v->version++; *s_view = *v; }
    xSemaphoreGive(s_mx);
}

// ── talking to cards ─────────────────────────────────────────────────────────
static bool cmd(uint8_t node, uint8_t c, const uint8_t *arg, int n)
{
    uint8_t d[8] = {c};
    if (n) memcpy(d + 1, arg, (size_t)n);
    return bus_send(SP_ID(SP_K_CMD, node), d, 1 + n);
}

static card_t *card_of(uint8_t node)
{
    for (int i = 0; i < s_n; i++) if (s_card[i].node == node) return &s_card[i];
    return NULL;
}

static void taught_white(card_t *c, int s, const uint32_t v[4])
{
    int n = (int)(c - s_card) * 2 + s + 1;
    c->white_asked[s] = 0;
    for (int i = 0; i < 3; i++) {
        if (v[i] < 200) { note("Slot %d: too dark. Is the white paper where a spool would be?", n); return; }
        if (v[i] > SATURATED) { note("Slot %d: too bright. Move the paper back a little", n); return; }
    }
    memcpy(c->white[s], v, sizeof(c->white[s]));
    char k[12];
    white_key(c, k);
    bool ok = nvs_set_blob(s_nvs, k, c->white, sizeof(c->white)) == ESP_OK && nvs_commit(s_nvs) == ESP_OK;
    // The paper is not a spool: do not report it as one.
    c->plain[s] = true;
    memset(c->plain_rgb[s], 0, 4);
    note(ok ? "Slot %d now knows how white looks" : "Slot %d could not save it", n);
}

static void on_msg(card_t *c, const sp_rx_t *r)
{
    const uint8_t *d = r->buf;
    uint32_t now = now_ms();
    switch (r->type) {
    case SP_MSG_TAG: {
        sp_tag_t h;
        if (!sp_tag_unpack(d, r->len, &h)) break;
        tag_t *t = tag_add(h.uid, h.uid_len);
        if (!t) break;
        t->seen = now;
        t->t = h;
        if (!t->done && !t->asked) {
            free(t->data);
            t->n = r->len - SP_TAG_HDR;
            t->data = t->n ? heap_caps_malloc((size_t)t->n, MALLOC_CAP_SPIRAM) : NULL;
            if (t->data) memcpy(t->data, d + SP_TAG_HDR, (size_t)t->n); else t->n = 0;
            t->retry = 0;
        }
        if (sm_tag(&c->map, h.uid, h.uid_len, now)) card_save(c);
        break;
    }
    case SP_MSG_TAG_GONE:
        if (r->len == 9 && d[0] <= 8 && sm_gone(&c->map, d + 1, d[0], now)) card_save(c);
        break;
    case SP_MSG_NEED_KEYS:
        if (r->len == 5 && (!cloud_ready() || !cloud_ask_keys(c->node, d, d[4]))) cmd(c->node, SP_CMD_NO_KEYS, d, 4);
        break;
    case SP_MSG_COLOR:
        if (r->len == SP_COLOR_LEN && d[0] < 2) {
            uint32_t v[4];
            int s = d[0];
            memcpy(v, d + 2, 16);
            if (c->white_asked[s] && now - c->white_asked[s] < COLOR_MS) { taught_white(c, s, v); break; }
            memcpy(c->light[s], v, 16);
            c->measured[s] = true;
        }
        break;
    case SP_MSG_LOG: ESP_LOGI(TAG, "bay %d: %.*s", (int)(c - s_card) + 1, r->len, (const char *)d); break;
    }
}

// A slot's light as parts of white, in thousandths.
static bool light_part(const card_t *c, int s, uint16_t part[3])
{
    if (!c->measured[s] || !c->white[s][0]) return false;
    for (int i = 0; i < 3; i++) {
        uint64_t p = (uint64_t)c->light[s][i] * 1000 / c->white[s][i];
        part[i] = p > 2000 ? 2000 : (uint16_t)p;
    }
    return true;
}

static void new_in_slot(card_t *c, int s)                   // it was filled or emptied, or we just started
{
    uint16_t part[3];
    bool full = c->map.occ[s];
    if (!full && c->plain[s] && c->plain_rgb[s][3] && light_part(c, s, part)) {
        memcpy(s_out[s_out_next].part, part, sizeof(part));
        memcpy(s_out[s_out_next].rgb, c->plain_rgb[s], 4);
        s_out[s_out_next].used = true;
        s_out_next = (s_out_next + 1) % OUT_MAX;
    }
    if (!full) c->plain[s] = false;
    c->measured[s] = c->plain_asked[s] = false;
    c->color_asked[s] = c->plain_retry[s] = 0;
    c->since[s] = c->heard;
}

// The color of what is in a slot, for a scan. 1: here. 0: wait. -1: there will be none.
static int slot_color(card_t *c, int s, cloud_color_t *out)
{
    uint32_t now = now_ms();
    if (c->measured[s]) {
        out->have = true;
        memcpy(out->light, c->light[s], sizeof(out->light));
        memcpy(out->white, c->white[s], sizeof(out->white));
        return 1;
    }
    if (!c->online || !(c->st.sensors & SP_N_COLOR(s))) return -1;
    if (!c->color_asked[s]) {
        uint8_t a = (uint8_t)s;
        if (cmd(c->node, SP_CMD_COLOR, &a, 1)) c->color_asked[s] = now;
        return 0;
    }
    return now - c->color_asked[s] < COLOR_MS ? 0 : -1;
}

// A spool with no tag: nuvoxel.com gets its color, once.
static void look_at_untagged(card_t *c, int s, bool ready, int have)
{
    uint32_t now = now_ms();
    if (!c->online || !c->map.known[s] || !c->map.occ[s]) return;
    if (sm_in(&c->map, s)) { c->plain[s] = false; return; }
    const uint8_t works = SP_S_NFC | SP_S_LOOP;
    if (c->plain[s] || c->plain_asked[s] || !c->white[s][0] || (c->st.flags & works) != works) return;
    // A tag is being read, or one could be this slot's: not known to have none.
    if (have != c->st.tags || sm_unplaced(&c->map) || now - c->since[s] < UNTAGGED_MS) return;
    cloud_color_t col = {0};
    uint16_t p[3];
    if (slot_color(c, s, &col) != 1 || !light_part(c, s, p)) return;
    for (int i = 0; i < OUT_MAX; i++) {
        bool same = s_out[i].used;
        for (int k = 0; same && k < 3; k++) same = abs(p[k] - s_out[i].part[k]) <= 15 + s_out[i].part[k] / 12;
        if (!same) continue;
        s_out[i].used = false;
        c->plain[s] = true;
        memcpy(c->plain_rgb[s], s_out[i].rgb, 4);
        card_save(c);
        return;
    }
    if (!ready || (c->plain_retry[s] && (int32_t)(c->plain_retry[s] - now) > 0)) return;
    c->plain_asked[s] = cloud_ask_scan(NULL, NULL, 0, &col, c->id, (uint8_t)s);
}

static void on_frame(const bus_frame_t *f)
{
    if (f->ext) {                                           // a card with no number
        sp_hello_t h;
        if ((f->id & ~0x00FFFFFFu) != SP_HELLO_BASE || f->len != 8) return;
        sp_hello_unpack(f->d, &h);
        uint32_t since = now_ms() - s_enum_at;
        bool known = false;
        for (int i = 0; i < s_n; i++) if (s_card[i].id == h.uid) { known = true; s_card[i].resend = true; }
        // One that cannot be numbered goes on saying hello: do not start over each time.
        if (since > (known ? 3000 : RETRY_MS) || (!known && s_n == 0 && since > 3000)) s_want_enum = true;
        return;
    }
    uint8_t node = SP_NODE(f->id), kind = SP_KIND(f->id);
    if (kind == SP_K_ACK && f->len == 8) {
        s_ack.got = true; s_ack.node = node; s_ack.cmd = f->d[0]; s_ack.result = f->d[1]; s_ack.arg = f->d[2]; s_ack.fw = f->d[3];
        s_ack.id = f->d[4] | f->d[5] << 8 | f->d[6] << 16 | (uint32_t)f->d[7] << 24;
    }
    card_t *c = card_of(node);
    if (!c) return;
    c->heard = now_ms();
    c->online = true;
    if (kind == SP_K_STATE && f->len == 8) {
        sp_state_t old = c->st;
        sp_state_unpack(f->d, &c->st);
        c->have_st = true;
        bool changed = false;
        for (int s = 0; s < 2; s++)
            if (c->st.sensors & SP_N_TOF(s)) if (sm_slot(&c->map, s, c->st.flags & SP_S_OCC(s), c->heard)) { changed = true; new_in_slot(c, s); }
        if (changed) card_save(c);
        // Something new was plugged in after the last card. A blank one cannot say so itself.
        int at = (int)(c - s_card) + 1;
        bool last = at == s_on_chain[0] || at == s_n;
        if (last && (old.flags & SP_S_LAST) && !(c->st.flags & SP_S_LAST)) s_want_enum = true;
    } else if (kind == SP_K_MSG_UP && node <= SP_NODES && sp_rx_frame(&s_rx[node], f->d, f->len)) on_msg(c, &s_rx[node]);
}

static void pump(int ms)
{
    uint32_t t = now_ms();
    bus_frame_t f;
    do { if (bus_recv(&f, 10)) on_frame(&f); } while (now_ms() - t < (uint32_t)ms);
}

// Sends and waits for this node's answer to this command.
static bool ask(uint8_t to, uint8_t from, uint8_t c, const uint8_t *arg, int n, int tries, int ms)
{
    while (tries--) {
        s_ack.got = false;
        cmd(to, c, arg, n);
        uint32_t t = now_ms();
        bus_frame_t f;
        while (now_ms() - t < (uint32_t)ms) {
            if (bus_recv(&f, 10)) on_frame(&f);
            if (s_ack.got && s_ack.node == from && s_ack.cmd == c) return true;
        }
    }
    return false;
}

// ── numbering and programming ────────────────────────────────────────────────
static bool s_tail[2];                                      // something after the last card does not answer

static void number_cards(void)
{
    static card_t next[BAYS_MAX];
    int n = 0;
    memset(next, 0, sizeof(next));
    memset(s_tail, 0, sizeof(s_tail));
    cmd(0, SP_CMD_ENUM_BEGIN, NULL, 0);
    pump(50);
    cmd(0, SP_CMD_ENUM_BEGIN, NULL, 0);
    pump(400);                                              // a card busy with a tag looks up now and then
    for (int c = 0; c < 2; c++) {
        s_on_chain[c] = 0;
        if (!bus_present(c)) continue;
        bus_select(c, true);
        for (int i = 0; i < SP_CHAIN_MAX; i++) {
            uint8_t node = (uint8_t)(c * SP_CHAIN_MAX + i + 1), on = 1;
            if (!ask(0, node, SP_CMD_ASSIGN, &node, 1, 4, 500)) { s_tail[c] = true; break; }
            card_t *k = &next[n++];
            for (int o = 0; o < s_n; o++) if (s_card[o].id == s_ack.id) *k = s_card[o];
            if (k->id != s_ack.id) { memset(k, 0, sizeof(*k)); k->id = s_ack.id; k->resend = true; card_load(k); }
            k->node = node;
            k->fw = s_ack.fw;
            k->online = true;
            k->heard = now_ms();
            s_on_chain[c]++;
            if (!s_ack.arg) break;                          // nothing after it
            if (i + 1 == SP_CHAIN_MAX || !ask(node, node, SP_CMD_PASS, &on, 1, 3, 500)) break;
        }
        bus_select(c, false);
    }
    memcpy(s_card, next, sizeof(s_card));
    s_n = n;
    cmd(0, SP_CMD_ENUM_END, NULL, 0);
    pump(50);
    cmd(0, SP_CMD_ENUM_END, NULL, 0);
    for (int i = 0; i < s_n; i++)
        if (s_card[i].resend && cmd(s_card[i].node, SP_CMD_RESEND, NULL, 0)) s_card[i].resend = false;
    memset(s_locate, 0, sizeof(s_locate));
    ESP_LOGI(TAG, "%d on chain A, %d on chain B", s_on_chain[0], s_on_chain[1]);
}

// Program the board at a position (from 0) on a chain: the first one from here, any other
// from the one before it. NULL when done.
static const char *program(int chain, int pos, bool force, bool *not_blank)
{
    *not_blank = false;
    note("Programming bay board %d on chain %c", pos + 1, 'A' + chain);
    publish();
    if (pos == 0) return bus_program(chain, BAY_IMAGE, (uint32_t)(BAY_IMAGE_END - BAY_IMAGE), force, not_blank);
    uint8_t before = (uint8_t)(chain * SP_CHAIN_MAX + pos), f = force;
    if (!ask(before, before, SP_CMD_CLONE, &f, 1, 1, 90000)) return "the board before it did not finish";
    *not_blank = s_ack.result == SP_E_NOT_BLANK;
    switch (s_ack.result) {
    case SP_OK: return NULL;
    case SP_E_NO_NEXT: return "nothing is plugged in there";
    case SP_E_NOT_BLANK: return "it has other firmware on it";
    case SP_E_VERIFY: return "what was written read back differently";
    default: return "its programming wires did not answer";
    }
}

static bool tried(uint32_t id)                              // each board gets one go at an update per start
{
    for (int i = 0; i < s_tried_n && i < 16; i++) if (s_tried[i] == id) return true;
    s_tried[s_tried_n++ % 16] = id;
    if (s_tried_n > 16) s_tried_n = 16;
    return false;
}

static void enumerate(void)
{
    s_want_enum = false;
    note("Looking for bay boards");
    char bad[96] = "";
    for (int round = 0; round < 2 * SP_NODES; round++) {
        number_cards();
        publish();
        int chain = -1, pos = 0;
        bool force = false, not_blank;
        for (int i = 0; i < s_n && chain < 0; i++)          // in order: each is updated from the one before
            if (s_card[i].fw != SP_BAY_FW && !tried(s_card[i].id)) {
                chain = i >= s_on_chain[0];
                pos = chain ? i - s_on_chain[0] : i;
                force = true;
            }
        static uint32_t gone[2];                            // when a silent board was last tried
        for (int c = 0; c < 2 && chain < 0; c++)
            if (s_tail[c] && s_on_chain[c] < SP_CHAIN_MAX && (!gone[c] || now_ms() - gone[c] > 5000)) { chain = c; pos = s_on_chain[c]; gone[c] = now_ms(); }
        if (chain < 0) break;
        const char *why = program(chain, pos, force, &not_blank);
        if (why) {
            snprintf(bad, sizeof(bad), "Bay board %d on chain %c: %s", pos + 1, 'A' + chain, why);
            ESP_LOGW(TAG, "%s", bad);
            if (!force) gone[chain] = now_ms();
            if (!force) break;
        } else { bad[0] = 0; gone[chain] = 0; }
        pump(3000);                                         // it starts, and finds its sensors
    }
    s_enum_at = now_ms();
    s_want_enum = false;
    note("%s", bad);
}

// ── asked for from outside ───────────────────────────────────────────────────
static void do_ask(const ask_t *a)
{
    if (a->cmd == SHELF_ENUMERATE) { s_want_enum = true; return; }
    if (a->cmd == SHELF_RESCAN) { cmd(0, SP_CMD_RESCAN, NULL, 0); return; }
    if (a->cmd == SHELF_FLASH) {
        bool nb;
        if (a->arg < 0 || a->arg > 1 || a->slot < 1 || a->slot > SP_CHAIN_MAX || a->slot > s_on_chain[a->arg] + 1) { note("No such bay board"); return; }
        const char *why = program(a->arg, a->slot - 1, true, &nb);
        pump(3000);
        enumerate();
        if (why) note("Bay board %d on chain %c: %s", a->slot, 'A' + a->arg, why);
        return;
    }
    int i = (a->slot - 1) / 2;
    uint8_t s = (uint8_t)((a->slot - 1) % 2);
    if (a->slot < 1 || i >= s_n) { note("There is no slot %d", a->slot); return; }
    uint8_t node = s_card[i].node;
    if (a->cmd == SHELF_WHITE) {
        if (!(s_card[i].st.sensors & SP_N_COLOR(s))) { note("Slot %d: its color sensor does not work", a->slot); return; }
        s_card[i].white_asked[s] = now_ms();
        cmd(node, SP_CMD_COLOR, &s, 1);
        note("Slot %d: reading the white paper", a->slot);
    } else if (a->cmd == SHELF_LOCATE) s_locate[a->slot - 1] = a->arg ? now_ms() + (uint32_t)a->arg * 1000 : 0;
    else if (a->cmd == SHELF_COLOR) cmd(node, SP_CMD_COLOR, &s, 1);
    else if (a->cmd == SHELF_CALIBRATE) {
        uint8_t d[2] = {s, (uint8_t)a->arg};
        const char *what = a->arg == SP_CAL_FULL ? "full" : a->arg == SP_CAL_EMPTY ? "empty" : "nothing";
        if (!ask(node, node, SP_CMD_CALIBRATE, d, 2, 1, 1500)) note("Slot %d did not answer", a->slot);
        else if (s_ack.result == SP_OK) note("Slot %d now knows how %s looks", a->slot, what);
        else if (s_ack.result == SP_E_ARG) note("Slot %d: full and empty look the same to its sensor", a->slot);
        else if (s_ack.result == SP_E_SENSOR) note("Slot %d: its distance sensor sees nothing", a->slot);
        else note("Slot %d could not save it", a->slot);
    }
}

static void on_cloud(cloud_result_t *r)
{
    if (r->kind == CR_KEYS) {
        if (r->ok) {
            uint8_t m[SP_KEYS_LEN], d[8];
            memcpy(m, r->uid, 4);
            m[4] = r->more;
            memcpy(m + 5, r->keys, 96);
            sp_tx_t t;
            int n;
            sp_tx_begin(&t, SP_MSG_KEYS, m, sizeof(m));
            while ((n = sp_tx_next(&t, d)) > 0) if (!bus_send(SP_ID(SP_K_MSG_DOWN, r->node), d, n)) break;
            memset(m, 0, sizeof(m));
        } else cmd(r->node, SP_CMD_NO_KEYS, r->uid, 4);
        memset(r, 0, sizeof(*r));
        return;
    }
    if (!r->len) {                                          // a spool with no tag
        for (int i = 0; i < s_n; i++) {
            card_t *c = &s_card[i];
            int s = r->slot;
            if (c->id != r->card || !c->plain_asked[s]) continue;      // gone since
            c->plain_asked[s] = false;
            if (!r->ok) { c->plain_retry[s] = now_ms() + RETRY_MS; continue; }
            c->plain[s] = true;
            memcpy(c->plain_rgb[s], (uint8_t[4]){r->r, r->g, r->b, r->has_color}, 4);
            card_save(c);
        }
        return;
    }
    tag_t *t = tag_find(r->uid, r->len);
    if (!t) return;
    t->asked = false;
    if (!r->ok) { t->retry = now_ms() + RETRY_MS; return; }
    t->done = true;
    free(t->data);
    t->data = NULL;
    t->n = 0;
    strlcpy(t->name, r->name, sizeof(t->name));
    strlcpy(t->material, r->material, sizeof(t->material));
    t->has_color = r->has_color; t->r = r->r; t->g = r->g; t->b = r->b;
    for (int i = 0; i < s_n; i++) card_save(&s_card[i]);
}

static void every_second(void)
{
    static bool was_ready;
    uint32_t now = now_ms();
    bool ready = cloud_ready();
    // Tags read before pairing were read without keys.
    if (ready && !was_ready) {
        bool again = false;
        for (int i = 0; i < TAGS; i++) {
            tag_t *t = &s_tags[i];
            if (t->used && !t->done && !t->asked && t->t.type == SP_TAG_MIFARE_CLASSIC && t->t.units < 16) { t->retry = now + RETRY_MS; again = true; }
        }
        if (again) cmd(0, SP_CMD_RESCAN, NULL, 0);
    }
    was_ready = ready;
    int online = 0;
    for (int i = 0; i < s_n; i++) {
        card_t *c = &s_card[i];
        if (c->online && now - c->heard > OFFLINE_MS) { c->online = false; ESP_LOGW(TAG, "bay %d stopped answering", i + 1); }
        online += c->online;
        if (sm_tick(&c->map, now)) card_save(c);
        // A message lost on the way: what the card counts and what we know stay different.
        int have = 0;
        for (int k = 0; k < SM_TAGS; k++) have += c->map.tag[k].used && c->map.tag[k].present;
        for (int s = 0; s < 2; s++) {
            look_at_untagged(c, s, ready, have);
            if (c->white_asked[s] && now - c->white_asked[s] > COLOR_MS) { c->white_asked[s] = 0; note("Slot %d: its color sensor did not answer", i * 2 + s + 1); }
        }
        if (!c->online || !c->have_st || have == c->st.tags) c->mismatch = 0;
        else if (!c->mismatch) c->mismatch = now;
        else if (now - c->mismatch > MISMATCH_MS) {
            c->mismatch = 0;
            for (int k = 0; k < SM_TAGS; k++) {
                sm_tag_t m = c->map.tag[k];
                if (m.used && m.present) sm_gone(&c->map, m.uid, m.len, now);
            }
            cmd(c->node, SP_CMD_RESEND, NULL, 0);
        }
    }
    for (int i = 0; ready && i < TAGS; i++) {
        tag_t *t = &s_tags[i];
        if (!t->used || t->done || t->asked || (t->retry && (int32_t)(t->retry - now) > 0) || !tag_on_shelf(t)) continue;
        // With the color of the slot it is in. A tag whose slot is not known goes without,
        // after a wait: moving a spool may still settle it.
        cloud_color_t col = {0};
        bool placed = false, wait = false;
        for (int k = 0; k < s_n * 2; k++) {
            const sm_tag_t *m = sm_in(&s_card[k / 2].map, k % 2);
            if (!m || m->len != t->t.uid_len || memcmp(m->uid, t->t.uid, m->len)) continue;
            placed = true;
            wait = slot_color(&s_card[k / 2], k % 2, &col) == 0;
        }
        if (wait || (!placed && now - t->seen < COLOR_MS)) continue;
        t->asked = cloud_ask_scan(&t->t, t->data, t->n, &col, 0, 0);
    }
    // Boards that cannot say hello: blank, or on a chain where nothing was found.
    if (now - s_enum_at > RETRY_MS)
        for (int c = 0; c < 2; c++) if (!s_on_chain[c] && !s_tail[c] && bus_present(c)) s_want_enum = true;
    // The Panel's light ring and updater read this.
    panel_model_t *m = panel_model_lock();
    m->link = online ? PM_LINK_UP : PM_LINK_DOWN;
    m->state = PM_IDLE;
    panel_model_mark_status(m);
    panel_model_unlock();
}

static void task(void *arg)
{
    (void)arg;
    uint32_t second = 0;
    int up = 0;
    note("The shelf has no 5 V power");
    for (;;) {
        ask_t a;
        if (!bus_power()) {
            if (s_power) { s_power = false; bus_enable(false); note("The shelf has no 5 V power"); }
            for (int i = 0; i < s_n; i++) s_card[i].online = false;
            up = 0;
            while (xQueueReceive(s_cmds, &a, 0) == pdTRUE) {}
            publish();
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        if (!s_power) {
            if (++up < 10) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
            s_power = true;
            bus_enable(true);
            pump(1500);                                     // the boards start and find their sensors
            enumerate();
        }
        pump(50);
        cloud_result_t r;
        while (cloud_result(&r)) on_cloud(&r);
        while (xQueueReceive(s_cmds, &a, 0) == pdTRUE) do_ask(&a);
        if (s_want_enum) enumerate();
        if (now_ms() - second > 1000) { second = now_ms(); every_second(); }
        publish();
    }
}

void shelf_start(void)
{
    s_mx = xSemaphoreCreateMutex();
    s_cmds = xQueueCreate(8, sizeof(ask_t));
    s_view = heap_caps_calloc(1, sizeof(*s_view), MALLOC_CAP_SPIRAM);
    s_tags = heap_caps_calloc(TAGS, sizeof(tag_t), MALLOC_CAP_SPIRAM);
    uint8_t *b = heap_caps_malloc((SP_NODES + 1) * SP_MSG_MAX, MALLOC_CAP_SPIRAM);
    assert(s_view && s_tags && b);
    for (int i = 0; i <= SP_NODES; i++) s_rx[i] = (sp_rx_t){.buf = b + i * SP_MSG_MAX, .cap = SP_MSG_MAX};
    ESP_ERROR_CHECK(nvs_open("shelf", NVS_READWRITE, &s_nvs));
    bus_init();
    cloud_start();
    xTaskCreatePinnedToCore(task, "shelf", 8192, NULL, 6, NULL, 1);   // writes flash: an internal stack
}
