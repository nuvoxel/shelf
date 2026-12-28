// Draws the controller's screen (../../controller/main/shelf_ui.c) with made-up shelves, to
// look at. Run ./render.sh; it writes one BMP per screen.
#include "../../controller/main/shelf_ui.c"
#include <stdio.h>
static shelf_view_t D; static shelf_net_t N = {"192.168.1.40", "", true}; static uint32_t s_ms;
uint32_t shelf_version(void) { return D.version; }
void shelf_view(shelf_view_t *o) { *o = D; }
bool shelf_do(shelf_cmd_t c, int s, int a) { (void)c; (void)s; (void)a; return true; }
void shelf_net(shelf_net_t *o) { *o = N; }
static uint32_t ms(void) { return s_ms; }
static uint8_t fb[W * H * 3];
static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *p) { (void)a; (void)p; lv_display_flush_ready(d); }
static void shot(const char *dir, const char *name)
{
    D.version++;
    for (int i = 0; i < 40; i++) { s_ms += 20; lv_timer_handler(); }
    char f[300]; snprintf(f, sizeof(f), "%s/%s.bmp", dir, name);
    FILE *o = fopen(f, "wb");
    uint32_t sz = sizeof(fb), h[13] = {54 + sz, 0, 54, 40, W, (uint32_t)-H, 1 | 24 << 16, 0, sz, 0, 0, 0, 0};
    fwrite("BM", 1, 2, o); fwrite(h, 4, 13, o); fwrite(fb, 1, sz, o); fclose(o);
}
static void fill(int bays)
{
    static const struct { const char *n, *m; uint32_t c; } K[] = {{"Bambu PLA Basic Jade White", "PLA", 0xFFFFFF}, {"PolyTerra Charcoal Black", "PLA", 0x26282A}, {"PETG HF Red", "PETG", 0xBC0900}, {"Prusament Galaxy Silver", "PLA", 0x9A9CA0}, {"PAHT-CF Black", "PAHT-CF", 0x111111}, {"Support for PLA/PETG", "PLA-S", 0x30A060}};
    uint32_t was = D.version;
    memset(&D, 0, sizeof(D)); D.version = was; D.power = true; D.bays = bays;
    for (int i = 0; i < bays; i++) D.bay[i] = (shelf_bay_t){.online = true, .node = (uint8_t)(i + 1), .fw = 1, .flags = SP_S_NFC | SP_S_LOOP};
    for (int i = 0; i < bays * 2; i++) {
        shelf_slot_t *s = &D.slot[i];
        s->state = i % 5 == 4 ? SL_EMPTY : SL_FULL; s->sensor = true; s->mm = s->state == SL_FULL ? 42 : SP_MM_NONE;
        if (s->state != SL_FULL || i % 7 == 5) continue;
        s->tagged = s->looked_up = s->has_color = true; strcpy(s->uid, "A1B2C3D4"); strcpy(s->name, K[i % 6].n); strcpy(s->material, K[i % 6].m);
        s->white_taught = true; s->r = K[i % 6].c >> 16; s->g = K[i % 6].c >> 8; s->b = K[i % 6].c;
    }
}
int main(int c, char **v)
{
    const char *dir = c > 1 ? v[1] : ".";
    lv_init(); lv_tick_set_cb(ms);
    lv_display_t *d = lv_display_create(W, H);
    lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB888);
    lv_display_set_buffers(d, fb, NULL, sizeof(fb), LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(d, flush);
    shelf_ui_start();
    memset(&D, 0, sizeof(D)); shot(dir, "1-no-power");
    D.power = true; strcpy(N.code, "K7M-Q2P"); shot(dir, "2-pairing"); N.code[0] = 0;
    fill(1); shot(dir, "3-station");
    fill(2); D.slot[1].located = true; shot(dir, "4-two-bays");
    s_open = 1; D.slot[0].measured = true; D.slot[0].light[0] = 41234; D.slot[0].light[1] = 39871; D.slot[0].light[2] = 30122; shot(dir, "5-slot"); s_open = 0;
    fill(2); D.slot[1] = (shelf_slot_t){.state = SL_FULL, .sensor = true, .mm = 40, .plain = true}; s_open = 2; shot(dir, "5b-no-tag"); s_open = 0;
    fill(9); D.bay[3].online = false; D.slot[6].state = D.slot[7].state = SL_OFFLINE; strcpy(D.note, "Programming bay board 4 on chain A"); shot(dir, "6-nine-bays");
    fill(24); shot(dir, "7-24-bays");
    return 0;
}
