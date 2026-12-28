// See tags.h. Built on the Scan's PN5180 library and reading rules (nuvoxel/scan,
// nfc-coprocessor), with one difference that changes most of it: here two tags or more
// answer at once, so each is picked by its id before anything is said to it.
//
// A round: field off and on (every tag starts afresh); call each known tag by name and put
// it to sleep; then ask whether anyone else is there, which sleeping tags do not answer.
// So nothing is slower for having two spools in, and only a new tag starts the search.
#include "tags.h"
#include "anticoll.h"
#include "bay.h"
#include "shelf_proto.h"
#include <PN5180ISO14443.h>
#include <PN5180ISO15693.h>
#include <SPI.h>

void send_msg(uint8_t type, const uint8_t *p, uint16_t len);     // main.cpp

#define MAX_TAGS    4
#define MISSES      3
#define KEY_WAIT_MS 6000
#define RX_BAD      (RX_DATA_INTEGRITY_ERROR | RX_PROTOCOL_ERROR | RX_COLLISION_DETECTED)

static PN5180ISO14443 A(PIN_NFC_NSS, PIN_NFC_BUSY, PIN_NFC_RST, &SPI);
static PN5180ISO15693 V(PIN_NFC_NSS, PIN_NFC_BUSY, PIN_NFC_RST, &SPI);

enum Step : uint8_t { ASK, WAIT, READ, DONE };
struct Tag {
    bool used; uint8_t type, len, uid[8], sak, misses, tries, set; Step step; uint32_t asked;
};
static Tag s_tag[MAX_TAGS];
static bool s_ok, s_rescan;
static uint8_t s_msg[SP_MSG_MAX];

// One tag's sector keys at a time, as they come from the controller.
static uint8_t s_keys[96], s_key_uid[4];
static volatile uint8_t s_key_state;       // 0 none, 1 here, 2 here and there are more sets, 3 there are none

void tags_keys(const uint8_t *m)
{
    memcpy(s_key_uid, m, 4);
    memcpy(s_keys, m + 5, 96);
    s_key_state = m[4] ? 2 : 1;
}
void tags_no_keys(const uint8_t uid[4]) { memcpy(s_key_uid, uid, 4); s_key_state = 3; }

bool tags_ok() { return s_ok; }
int tags_count() { int n = 0; for (auto &t : s_tag) n += t.used; return n; }
void tags_rescan() { s_rescan = true; }

// ── ISO 14443A, one frame at a time ──────────────────────────────────────────
static int s_crc = -1, s_align = -1;       // what the reader is set to; -1 not known

static void frame_setup(bool crc, int align)
{
    if (s_crc == crc && s_align == align) return;
    A.writeRegisterWithAndMask(CRC_RX_CONFIG, ~0x1C1u);
    if (crc || align) A.writeRegisterWithOrMask(CRC_RX_CONFIG, (uint32_t)align << 6 | (crc ? 1 : 0));
    if (s_crc != crc) {
        if (crc) A.writeRegisterWithOrMask(CRC_TX_CONFIG, 1);
        else A.writeRegisterWithAndMask(CRC_TX_CONFIG, ~1u);
    }
    s_crc = crc; s_align = align;
}

// Sends and waits for the answer. False: silence. *status is RX_STATUS.
static bool talk(PN5180 &r, const uint8_t *tx, int n, int last_bits, int ms, uint32_t *status)
{
    service();
    r.clearIRQStatus(0xFFFFFFFF);
    if (!r.sendData(tx, n, (uint8_t)last_bits)) return false;
    delay(ms);
    // RX_STATUS keeps the last answer until the next one starts, so ask the IRQ first.
    if (!(r.getIRQStatus() & RX_IRQ_STAT)) return false;
    return r.readRegister(RX_STATUS, status);
}

static void sleep_tag()                    // HLTA: a picked tag sleeps, one half picked starts over
{
    static const uint8_t halt[2] = {0x50, 0x00};
    A.writeRegisterWithAndMask(SYSTEM_CONFIG, SYSTEM_CONFIG_CLEAR_CRYPTO_MASK);
    frame_setup(true, 0);
    A.sendData(halt, 2, 0);
    delay(1);
}

static bool wake(bool sleeping_too)
{
    sleep_tag();
    frame_setup(false, 0);
    uint8_t c = sleeping_too ? 0x52 : 0x26;
    uint32_t st;
    return talk(A, &c, 1, 7, 2, &st);      // two tags' answers garble each other: any answer will do
}

static bool pick_level(uint8_t sel, const uint8_t id[4], uint8_t *sak)
{
    uint8_t c[7] = {sel, 0x70, id[0], id[1], id[2], id[3], (uint8_t)(id[0] ^ id[1] ^ id[2] ^ id[3])};
    uint32_t st;
    frame_setup(true, 0);
    if (!talk(A, c, 7, 0, 2, &st) || (st & RX_BAD) || (st & RX_BYTES_RECEIVED_MASK) != 1) return false;
    return A.readData(1, sak);
}

static bool pick(const Tag &t, uint8_t *sak = nullptr)
{
    uint8_t s = 0;
    if (!wake(true)) return false;
    if (t.len == 4) { if (!pick_level(0x93, t.uid, &s)) return false; }
    else {
        const uint8_t first[4] = {0x88, t.uid[0], t.uid[1], t.uid[2]};
        if (!pick_level(0x93, first, &s) || !pick_level(0x95, t.uid + 3, &s)) return false;
    }
    if (sak) *sak = s;
    return true;
}

struct Level { uint8_t sel; const uint8_t *before; };
static ac_answer_t ask_a(void *ctx, const uint8_t *prefix, int bits, uint8_t id[8], int *known)
{
    const Level *l = (const Level *)ctx;
    uint8_t sak;
    if (!wake(false)) return AC_NONE;
    if (l->before && !pick_level(0x93, l->before, &sak)) return AC_NONE;
    int whole = bits / 8, part = bits % 8;
    uint8_t c[6] = {l->sel, (uint8_t)((2 + whole) << 4 | part)};
    memcpy(c + 2, prefix, 4);
    uint32_t st;
    frame_setup(false, part);
    if (!talk(A, c, 2 + whole + (part ? 1 : 0), part, 2, &st)) return AC_NONE;
    uint8_t rx[5] = {0};
    int n = st & RX_BYTES_RECEIVED_MASK;
    if (n > 5 - whole) n = 5 - whole;
    if (n > 0) A.readData(n, rx);
    uint8_t all[5] = {prefix[0], prefix[1], prefix[2], prefix[3], 0};
    if (part) rx[0] = (uint8_t)((rx[0] & ~((1u << part) - 1)) | (prefix[whole] & ((1u << part) - 1)));
    memcpy(all + whole, rx, (size_t)(5 - whole));
    memcpy(id, all, 4);
    if (st & RX_BAD) {
        // Where they first differ, counted from the start of the first byte received. The
        // datasheet does not say whether from 0 or 1, so take one bit less: right either way.
        if (st & RX_COLLISION_DETECTED) *known = whole * 8 + (int)((st >> 19) & 0x7F) - 1;
        return AC_COLLISION;
    }
    if (n != 5 - whole || (all[0] ^ all[1] ^ all[2] ^ all[3]) != all[4]) return AC_COLLISION;
    return AC_ONE;
}

static ac_answer_t ask_v(void *, const uint8_t *prefix, int bits, uint8_t id[8], int *)
{
    uint8_t c[11] = {0x26, 0x01, (uint8_t)bits}, rx[10];
    memcpy(c + 3, prefix, 8);
    uint32_t st;
    if (!talk(V, c, 3 + (bits + 7) / 8, 0, 8, &st)) return AC_NONE;
    if ((st & RX_BAD) || (st & RX_BYTES_RECEIVED_MASK) < 10) return AC_COLLISION;
    if (!V.readData(10, rx) || (rx[0] & 1)) return AC_COLLISION;
    memcpy(id, rx + 2, 8);
    return AC_ONE;
}

// ── who is there ─────────────────────────────────────────────────────────────
static void text_uid(const Tag &t, char out[17])
{
    for (int i = 0; i < t.len; i++) snprintf(out + i * 2, 3, "%02X", t.uid[i]);
}

static void found(uint8_t type, const uint8_t *uid, uint8_t len, uint8_t sak)
{
    for (auto &t : s_tag) if (t.used && t.len == len && !memcmp(t.uid, uid, len)) { t.misses = 0; return; }
    for (auto &t : s_tag) {
        if (t.used) continue;
        t = {};
        t.used = true; t.type = type; t.len = len; t.sak = sak;
        memcpy(t.uid, uid, len);
        // The server derives keys from a 4-byte UID. Others read with the default key.
        t.step = type == SP_TAG_MIFARE_CLASSIC && len == 4 ? ASK : READ;
        char u[17];
        text_uid(t, u);
        logf("tag %s sak %02X", u, sak);
        return;
    }
}

static void missed(Tag &t)
{
    if (++t.misses < MISSES) return;
    uint8_t m[9] = {t.len};
    memcpy(m + 1, t.uid, 8);
    send_msg(SP_MSG_TAG_GONE, m, sizeof(m));
    t.used = false;
}

static void find_a()
{
    uint8_t first[MAX_TAGS][8];
    Level l1 = {0x93, nullptr};
    int n = ac_find(ask_a, &l1, 32, first, MAX_TAGS, 24);
    for (int i = 0; i < n; i++) {
        uint8_t last[MAX_TAGS][8];
        int m = 1;
        bool longer = first[i][0] == 0x88;
        if (longer) { Level l2 = {0x95, first[i]}; m = ac_find(ask_a, &l2, 32, last, MAX_TAGS, 24); }
        for (int k = 0; k < m; k++) {
            Tag t = {};
            t.len = longer ? 7 : 4;
            if (longer) { memcpy(t.uid, first[i] + 1, 3); memcpy(t.uid + 3, last[k], 4); }
            else memcpy(t.uid, first[i], 4);
            uint8_t sak;
            if (!pick(t, &sak)) continue;  // not really there
            sleep_tag();
            found(sak & 0x08 ? SP_TAG_MIFARE_CLASSIC : SP_TAG_NTAG, t.uid, t.len, sak);
        }
    }
}

// ── reading ──────────────────────────────────────────────────────────────────
static const uint8_t DEFAULT_KEY[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static bool auth(const Tag &t, uint8_t block, const uint8_t *key)
{
    service();
    return A.mifareAuthenticate(block, 0x60, key, t.uid + (t.len == 7 ? 3 : 0), 4);
}

static void send_tag(const Tag &t, uint8_t units, uint16_t ok, uint16_t bytes)
{
    sp_tag_t h = {};
    h.type = t.type; h.uid_len = t.len; h.sak = t.sak; h.units = units; h.ok = ok;
    memcpy(h.uid, t.uid, 8);
    sp_tag_pack(&h, s_msg);
    send_msg(SP_MSG_TAG, s_msg, SP_TAG_HDR + bytes);
}

static bool read_classic(const Tag &t, bool have_keys)
{
    uint8_t *data = s_msg + SP_TAG_HDR;
    memset(data, 0, 768);
    uint16_t ok = 0;
    uint8_t n = 0;
    for (int pass = 0; pass < 3 && n < 16; pass++) {
        bool picked = pick(t);
        for (int s = 0; s < 16; s++) {
            if (ok & (1u << s)) continue;
            if (!picked && !(picked = pick(t))) break;
            bool in = have_keys && auth(t, (uint8_t)(s * 4), s_keys + s * 6);
            if (!in && (!have_keys || (picked = pick(t)))) in = auth(t, (uint8_t)(s * 4), DEFAULT_KEY);
            for (int b = 0; in && b < 3; b++) in = A.mifareBlockRead((uint8_t)(s * 4 + b), data + (s * 3 + b) * 16);
            if (in) { ok |= 1u << s; n++; }
            else { memset(data + s * 48, 0, 48); picked = false; }
        }
    }
    if (n) send_tag(t, n, ok, 768);
    return n > 0;
}

static bool read_ntag(const Tag &t)
{
    uint8_t *data = s_msg + SP_TAG_HDR, b[16];
    int pages = 0;
    if (!pick(t)) return false;
    // A read gives four pages. The last one can run on into page 0, so the end is found page by page.
    while (pages < SP_TAG_DATA_MAX / 4) {
        service();
        if (!A.mifareBlockRead((uint8_t)pages, b)) break;
        int n = min(4, SP_TAG_DATA_MAX / 4 - pages);
        memcpy(data + pages * 4, b, (size_t)n * 4);
        pages += n;
    }
    if (pages >= 4 && pages < SP_TAG_DATA_MAX / 4) {
        int end = pages - 3;
        while (end < pages && pick(t) && A.mifareBlockRead((uint8_t)end, b)) end++;
        pages = end;
    }
    if (pages) send_tag(t, (uint8_t)pages, 0, (uint16_t)(pages * 4));
    return pages > 0;
}

static bool read_v(const Tag &t)
{
    uint8_t *data = s_msg + SP_TAG_HDR, uid[8], b[32], size = 0, blocks = 0;
    memcpy(uid, t.uid, 8);
    if (V.getSystemInfo(uid, &size, &blocks) != ISO15693_EC_OK || size == 0 || size > 32) return false;
    int n = 0, max = min((int)blocks, SP_TAG_DATA_MAX / 4);
    for (; n < max; n++) {
        bool ok = false;                   // one block left out would spoil all that follows
        for (int k = 0; k < 3 && !ok; k++) { service(); ok = V.readSingleBlock(t.uid, (uint8_t)n, b, size) == ISO15693_EC_OK; }
        if (!ok) break;
        memset(data + n * 4, 0, 4);
        memcpy(data + n * 4, b, min((int)size, 4));
    }
    if (n) send_tag(t, (uint8_t)n, 0, (uint16_t)(n * 4));
    return n > 0;
}

static void after_read(Tag &t, bool ok)
{
    if (ok || ++t.tries >= 3) {
        if (!ok) send_tag(t, 0, 0, 0);     // its id still says which spool it is
        t.step = DONE;
    }
}

static void step_classic(Tag &t)
{
    if (t.step == ASK) {
        // One tag's keys at a time.
        for (auto &o : s_tag) if (&o != &t && o.used && o.step == WAIT) return;
        uint8_t m[5];
        memcpy(m, t.uid, 4);
        m[4] = t.set;
        s_key_state = 0;
        send_msg(SP_MSG_NEED_KEYS, m, sizeof(m));
        t.asked = millis();
        t.step = WAIT;
        return;
    }
    if (t.step == WAIT) {
        uint8_t k = s_key_state;
        if (k && memcmp(s_key_uid, t.uid, 4)) k = s_key_state = 0;
        if (!k && millis() - t.asked < KEY_WAIT_MS) return;
        bool have = k == 1 || k == 2;
        // More than one maker derives keys from the UID. Sector 1 is the one they all write.
        if (k == 2 && !(pick(t) && auth(t, 4, s_keys)) && !(pick(t) && auth(t, 4, s_keys + 6))) { t.set++; t.step = ASK; return; }
        after_read(t, read_classic(t, have));
        if (t.step != DONE) t.step = ASK;
        memset(s_keys, 0, sizeof(s_keys));
        s_key_state = 0;
        return;
    }
    if (t.step == READ) after_read(t, read_classic(t, false));
}

// ── ──────────────────────────────────────────────────────────────────────────
static bool start_reader()
{
    uint8_t fw[2] = {0, 0};
    if (!A.reset()) return false;
    if (!A.readEEprom(FIRMWARE_VERSION, fw, 2) || (fw[0] == 0 && fw[1] == 0) || (fw[0] == 0xFF && fw[1] == 0xFF)) return false;
    logf("PN5180 firmware %d.%d", fw[1], fw[0]);
    return true;
}

void tags_begin()
{
    SPI.begin();
    pinMode(PIN_NFC_IRQ, INPUT);
    A.begin();
    s_ok = start_reader();
    if (!s_ok) logf("no NFC reader");
}

void tags_poll()
{
    static uint32_t retry;
    if (s_rescan) { s_rescan = false; for (auto &t : s_tag) t.used = false; }
    if (!s_ok) {
        if (millis() - retry < 5000) return;
        retry = millis();
        s_ok = start_reader();
        if (!s_ok) return;
    }
    A.setRF_off();
    delay(6);
    s_crc = s_align = -1;
    if (!A.setupRF()) { logf("NFC field did not come on"); s_ok = false; return; }
    delay(6);
    for (auto &t : s_tag) {
        if (!t.used || t.type == SP_TAG_ISO15693) continue;
        bool there = pick(t) || pick(t);
        sleep_tag();
        if (there) t.misses = 0; else missed(t);
    }
    find_a();
    for (auto &t : s_tag) {
        if (!t.used || t.misses || t.step == DONE) continue;
        if (t.type == SP_TAG_MIFARE_CLASSIC) step_classic(t);
        else if (t.type == SP_TAG_NTAG) after_read(t, read_ntag(t));
    }
    sleep_tag();

    s_crc = s_align = -1;
    if (!V.setupRF()) { s_ok = false; return; }
    delay(2);
    uint8_t ids[MAX_TAGS][8];
    int n = ac_find(ask_v, nullptr, 64, ids, MAX_TAGS, 40);
    for (auto &t : s_tag) {
        if (!t.used || t.type != SP_TAG_ISO15693) continue;
        bool there = false;
        for (int i = 0; i < n; i++) there |= !memcmp(ids[i], t.uid, 8);
        if (!there) missed(t);
    }
    for (int i = 0; i < n; i++) if (ids[i][7] == 0xE0) found(SP_TAG_ISO15693, ids[i], 8, 0);
    for (auto &t : s_tag)
        if (t.used && t.type == SP_TAG_ISO15693 && !t.misses && t.step != DONE) after_read(t, read_v(t));
}
