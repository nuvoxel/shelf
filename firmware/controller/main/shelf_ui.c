// The screen: every slot of the shelf, as it stands. Touch one to light it up, see what
// its sensors say and teach it. 800 x 480. Knows only shelf.h, so it also runs on a computer
// (test/ui).
#include "shelf_ui.h"
#include "shelf.h"
#include "fonts/mmk_roboto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 800
#define H 480
#define BAR 56
#define C_BG     lv_color_hex(0x0E1420)
#define C_TILE   lv_color_hex(0x1B2436)
#define C_EMPTY  lv_color_hex(0x131A28)
#define C_LINE   lv_color_hex(0x33405A)
#define C_TEXT   lv_color_hex(0xF2F5FA)
#define C_DIM    lv_color_hex(0x9AA7BD)
#define C_BLUE   lv_color_hex(0x2F6BFF)
#define C_WARN   lv_color_hex(0xFFB020)

typedef struct { lv_obj_t *box, *color, *num, *mat, *name; } tile_t;
static lv_font_t *F_S, *F_M, *F_L, *F_XL;
static lv_obj_t *s_title, *s_net, *s_grid, *s_big, *s_sub;
static tile_t s_tile[SLOTS_MAX];
static int s_tiles = -1, s_open;                  // s_open: the slot shown in the card, 0 none
static lv_obj_t *s_card, *s_c_title, *s_c_text, *s_c_color;
static shelf_view_t *s_v;
static uint32_t s_seen = UINT32_MAX;
static shelf_net_t s_n;

static lv_obj_t *box(lv_obj_t *p, int x, int y, int w, int h, lv_color_t c, int radius)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, c, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}
static lv_obj_t *text(lv_obj_t *p, int x, int y, int w, const lv_font_t *f, lv_color_t c)
{
    lv_obj_t *l = lv_label_create(p);
    lv_obj_set_pos(l, x, y);
    if (w) { lv_obj_set_size(l, w, lv_font_get_line_height(f)); lv_label_set_long_mode(l, LV_LABEL_LONG_DOT); }
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, c, 0);
    lv_label_set_text(l, "");
    return l;
}
static void put(lv_obj_t *l, const char *t) { if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t); }
static void show(lv_obj_t *o, bool on) { if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN); }

// ── one slot ─────────────────────────────────────────────────────────────────
static void draw_card(void)
{
    if (!s_open || s_open > s_v->bays * 2) { show(s_card, false); return; }
    const shelf_slot_t *s = &s_v->slot[s_open - 1];
    const shelf_bay_t *b = &s_v->bay[(s_open - 1) / 2];
    char t[420], mm[24];
    snprintf(t, sizeof(t), "Slot %d", s_open);
    put(s_c_title, t);
    if (s->mm == SP_MM_NONE) strcpy(mm, "nothing in range");
    else snprintf(mm, sizeof(mm), "about %d mm", s->mm);
    int n = snprintf(t, sizeof(t), "%s\n",
        s->state == SL_OFFLINE ? (b->online ? "Its distance sensor does not work" : "Its bay board does not answer") :
        s->state == SL_EMPTY ? "Empty" : !s->tagged ? (b->unplaced ? "A spool. Its tag could be either slot's" : s->plain ? "A spool with no tag" : "A spool, no tag read yet") :
        s->name[0] ? s->name : s->looked_up ? "A tag nuvoxel.com does not know" : "Looking its tag up");
    if (s->material[0]) n += snprintf(t + n, sizeof(t) - n, "%s\n", s->material);
    if (s->uid[0]) n += snprintf(t + n, sizeof(t) - n, "Tag %s\n", s->uid);
    n += snprintf(t + n, sizeof(t) - n, "Distance: %s%s\n", mm, s->taught ? "" : " (not taught)");
    n += snprintf(t + n, sizeof(t) - n, "Tag reader: %s\n", !(b->flags & SP_S_NFC) ? "does not work" : !(b->flags & SP_S_LOOP) ? "no loop board plugged in" : "works");
    if (!s->white_taught) snprintf(t + n, sizeof(t) - n, "Color: teach it white first, with a sheet of paper");
    else if (s->measured) snprintf(t + n, sizeof(t) - n, "Light: red %lu, green %lu, blue %lu", (unsigned long)s->light[0], (unsigned long)s->light[1], (unsigned long)s->light[2]);
    put(s_c_text, t);
    show(s_c_color, s->state == SL_FULL && s->has_color);
    lv_obj_set_style_bg_color(s_c_color, lv_color_make(s->r, s->g, s->b), 0);
    show(s_card, true);
}

static void on_tile(lv_event_t *e)
{
    s_open = (int)(intptr_t)lv_event_get_user_data(e);
    shelf_do(SHELF_LOCATE, s_open, 30);
    draw_card();
}

enum { B_CLOSE, B_EMPTY, B_FULL, B_WHITE, B_COLOR };
static void on_button(lv_event_t *e)
{
    switch ((int)(intptr_t)lv_event_get_user_data(e)) {
    case B_CLOSE: shelf_do(SHELF_LOCATE, s_open, 0); s_open = 0; draw_card(); break;
    case B_EMPTY: shelf_do(SHELF_CALIBRATE, s_open, SP_CAL_EMPTY); break;
    case B_FULL:  shelf_do(SHELF_CALIBRATE, s_open, SP_CAL_FULL); break;
    case B_WHITE: shelf_do(SHELF_WHITE, s_open, 0); break;
    case B_COLOR: shelf_do(SHELF_COLOR, s_open, 0); break;
    }
}

static void button(int x, int w, const char *t, int id, lv_color_t c)
{
    lv_obj_t *b = box(s_card, x, 296, w, 64, c, 10);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b, on_button, LV_EVENT_CLICKED, (void *)(intptr_t)id);
    lv_obj_t *l = text(b, 0, 0, 0, F_S, C_TEXT);
    lv_label_set_text(l, t);
    lv_obj_center(l);
}

static void make_card(lv_obj_t *scr)
{
    s_card = box(scr, 30, BAR + 12, W - 60, 380, C_TILE, 16);
    lv_obj_add_flag(s_card, LV_OBJ_FLAG_CLICKABLE);              // touches do not reach the tiles under it
    lv_obj_set_style_border_width(s_card, 2, 0);
    lv_obj_set_style_border_color(s_card, C_LINE, 0);
    s_c_title = text(s_card, 24, 16, 500, F_L, C_TEXT);
    s_c_color = box(s_card, W - 60 - 104, 24, 80, 80, C_TILE, 40);
    lv_obj_set_style_border_width(s_c_color, 2, 0);
    lv_obj_set_style_border_color(s_c_color, C_DIM, 0);
    s_c_text = text(s_card, 24, 68, 0, F_M, C_TEXT);
    lv_obj_set_width(s_c_text, 590);
    lv_obj_set_style_text_line_space(s_c_text, 6, 0);
    button(24, 130, "Teach empty", B_EMPTY, C_LINE);
    button(164, 130, "Teach full", B_FULL, C_LINE);
    button(304, 130, "Teach white", B_WHITE, C_LINE);
    button(444, 130, "Read color", B_COLOR, C_LINE);
    button(584, 130, "Close", B_CLOSE, C_BLUE);
    show(s_card, false);
}

// ── all slots ────────────────────────────────────────────────────────────────
static void make_tiles(int n)
{
    lv_obj_clean(s_grid);
    memset(s_tile, 0, sizeof(s_tile));
    s_tiles = n;
    if (!n) return;
    // Always an even number across, so a bay's two slots stay side by side.
    int cols = n <= 2 ? 2 : n <= 8 ? 4 : n <= 18 ? 6 : 8, rows = (n + cols - 1) / cols, gap = n > 18 ? 6 : 10;
    int w = (W - 20 - gap * (cols - 1)) / cols, h = (H - BAR - 14 - gap * (rows - 1)) / rows;
    if (h > 200) h = 200;
    bool roomy = h >= 120;
    for (int i = 0; i < n; i++) {
        tile_t *t = &s_tile[i];
        t->box = box(s_grid, 10 + (i % cols) * (w + gap), (i / cols) * (h + gap), w, h, C_TILE, 10);
        lv_obj_set_style_border_width(t->box, 2, 0);
        lv_obj_add_flag(t->box, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(t->box, on_tile, LV_EVENT_CLICKED, (void *)(intptr_t)(i + 1));
        int sw = roomy ? 14 : 10;
        t->color = box(t->box, 6, 8, sw, h - 20, C_TILE, sw / 2);
        lv_obj_set_style_border_width(t->color, 1, 0);      // a black spool on a dark screen
        lv_obj_set_style_border_color(t->color, C_DIM, 0);
        int x = sw + 14, tw = w - x - 6;
        t->num = text(t->box, x, 4, tw, F_S, C_DIM);
        t->mat = text(t->box, x, roomy ? 34 : 24, tw, roomy && w > 150 ? F_L : F_M, C_TEXT);
        t->name = text(t->box, x, !roomy ? 50 : w > 150 ? 76 : 64, tw, F_S, C_DIM);
        if (roomy) { lv_obj_set_height(t->name, h - 86); lv_label_set_long_mode(t->name, LV_LABEL_LONG_WRAP); }
        else show(t->name, h >= 74);
        char b[8];
        snprintf(b, sizeof(b), "%d", i + 1);
        lv_label_set_text(t->num, b);
    }
}

static void draw(void)
{
    char t[128];
    if (s_v->bays * 2 != s_tiles) make_tiles(s_v->bays * 2);
    int full = 0;
    for (int i = 0; i < s_tiles; i++) {
        const shelf_slot_t *s = &s_v->slot[i];
        const shelf_bay_t *b = &s_v->bay[i / 2];
        tile_t *k = &s_tile[i];
        bool is_full = s->state == SL_FULL, off = s->state == SL_OFFLINE;
        full += is_full;
        lv_obj_set_style_bg_color(k->box, is_full ? C_TILE : C_EMPTY, 0);
        lv_obj_set_style_border_color(k->box, s->located ? C_BLUE : off ? C_WARN : is_full ? C_TILE : C_LINE, 0);
        show(k->color, is_full && s->has_color);
        lv_obj_set_style_bg_color(k->color, lv_color_make(s->r, s->g, s->b), 0);
        put(k->mat, off ? (b->online ? "No sensor" : "Offline") : !is_full ? "" : s->material[0] ? s->material : s->tagged && !s->looked_up ? "Reading" : "Spool");
        put(k->name, !is_full ? "" : s->name[0] ? s->name : !s->tagged ? (b->unplaced ? "Which slot is its tag in?" : s->plain ? "No tag" : "No tag read") : s->looked_up ? "Unknown tag" : "");
        lv_obj_set_style_text_color(k->mat, off ? C_WARN : C_TEXT, 0);
    }
    if (s_v->note[0]) put(s_title, s_v->note);
    else { snprintf(t, sizeof(t), "%d of %d slots full", full, s_tiles); put(s_title, s_tiles ? t : "NuVoxel Shelf"); }
    lv_obj_set_style_text_color(s_title, s_v->note[0] ? C_WARN : C_TEXT, 0);

    if (s_n.code[0]) { snprintf(t, sizeof(t), "Pair at nuvoxel.com: %s", s_n.code); put(s_net, t); }
    else put(s_net, s_n.cloud ? s_n.ip : s_n.ip[0] ? "nuvoxel.com not reached" : "No network");
    lv_obj_set_style_text_color(s_net, s_n.code[0] ? C_TEXT : C_DIM, 0);

    show(s_big, !s_tiles);
    show(s_sub, !s_tiles);
    if (!s_tiles) {
        put(s_big, s_n.code[0] ? s_n.code : !s_v->power ? "No shelf power" : "No bay boards");
        put(s_sub, s_n.code[0] ? "Enter this code at nuvoxel.com to add the shelf" :
                   !s_v->power ? "Plug the 5 V supply into the breakout" : "Plug the first bay board into CHAIN A");
    }
    draw_card();
}

static void tick(lv_timer_t *t)
{
    (void)t;
    shelf_net_t n = {0};
    shelf_net(&n);
    if (shelf_version() == s_seen && !memcmp(&n, &s_n, sizeof(n))) return;
    s_n = n;
    shelf_view(s_v);
    s_seen = s_v->version;
    draw();
}

void shelf_ui_start(void)
{
    s_v = calloc(1, sizeof(*s_v));
    F_S = lv_tiny_ttf_create_data_ex(mmk_roboto_regular, mmk_roboto_regular_len, 18, LV_FONT_KERNING_NONE, 96);
    F_M = lv_tiny_ttf_create_data_ex(mmk_roboto_medium, mmk_roboto_medium_len, 23, LV_FONT_KERNING_NONE, 96);
    F_L = lv_tiny_ttf_create_data_ex(mmk_roboto_medium, mmk_roboto_medium_len, 34, LV_FONT_KERNING_NONE, 64);
    F_XL = lv_tiny_ttf_create_data_ex(mmk_roboto_medium, mmk_roboto_medium_len, 80, LV_FONT_KERNING_NONE, 32);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, C_BG, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    s_title = text(scr, 14, 14, 470, F_M, C_TEXT);
    s_net = text(scr, 490, 16, 296, F_S, C_DIM);
    lv_obj_set_style_text_align(s_net, LV_TEXT_ALIGN_RIGHT, 0);
    s_grid = box(scr, 0, BAR, W, H - BAR, C_BG, 0);
    s_big = text(scr, 0, 170, W, F_XL, C_TEXT);
    s_sub = text(scr, 0, 280, W, F_M, C_DIM);
    lv_obj_set_style_text_align(s_big, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_align(s_sub, LV_TEXT_ALIGN_CENTER, 0);
    make_card(scr);
    tick(NULL);
    lv_timer_create(tick, 250, NULL);
}
