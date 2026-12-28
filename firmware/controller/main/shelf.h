// NuVoxel Shelf controller: what the shelf is made of and what is in it.
//
//   shelf_core.c  one task owns the bus and all of this: numbers the bay boards, programs
//                 them, matches tags to slots
//   bus.c         the wires: CAN, the two chains' data lines, the shared clock
//   cloud.c       asks nuvoxel.com for tag keys, and what a tag is
//   leds.c        the tape under the spools
//   shelf_ui.c    the screen            shelf_api.c  HTTP and serial console
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "shelf_proto.h"

#define BAYS_MAX   SP_NODES
#define SLOTS_MAX  (BAYS_MAX * 2)

typedef enum { SL_OFFLINE = 0, SL_EMPTY, SL_FULL } slot_state_t;

typedef struct {
    slot_state_t state;
    bool     sensor;             // its distance sensor works
    bool     taught;             // its distances were taught
    uint16_t mm;                 // SP_MM_NONE: nothing in range
    bool     tagged;             // we know which tag is in it
    char     uid[17];
    bool     looked_up;          // nuvoxel.com has answered for the tag
    char     name[48], material[20];
    bool     has_color;
    uint8_t  r, g, b;
    bool     located;            // its lights are on for somebody looking for it
    bool     plain;              // full, and its spool has no tag; its color is the one measured
    bool     measured;           // light[] is what its color sensor read of this spool
    bool     white_taught;       // it has read white paper, so its readings can become a color
    uint32_t light[4];           // r, g, b, ir: lit minus unlit
} shelf_slot_t;

typedef struct {
    bool     online;
    uint8_t  node, fw, flags;    // flags: SP_S_*
    uint32_t id;
    uint8_t  tags;               // tags answering
    bool     unplaced;           // one of them could be in either slot
} shelf_bay_t;

typedef struct {
    uint32_t     version;        // changes with every change
    bool         power;          // the breakout has its 5 V
    int          bays;
    shelf_bay_t  bay[BAYS_MAX];
    shelf_slot_t slot[SLOTS_MAX];   // slot number n (from 1) is slot[n - 1]
    char         note[96];       // what it is doing, or what is wrong; "" when nothing
} shelf_view_t;

void     shelf_start(void);
uint32_t shelf_version(void);
void     shelf_view(shelf_view_t *out);

typedef enum { SHELF_LOCATE = 1, SHELF_CALIBRATE, SHELF_COLOR, SHELF_WHITE, SHELF_RESCAN, SHELF_ENUMERATE, SHELF_FLASH } shelf_cmd_t;
// slot from 1. arg: LOCATE seconds (0: off); CALIBRATE SP_CAL_*; FLASH chain (0 A, 1 B), slot being the
// position on it from 1. WHITE: read the white paper that is in the slot now. Queued; the outcome is in view.note.
bool shelf_do(shelf_cmd_t cmd, int slot, int arg);

// ── bus.c ────────────────────────────────────────────────────────────────────
typedef struct { uint32_t id; bool ext; uint8_t len; uint8_t d[8]; } bus_frame_t;
void bus_init(void);
bool bus_power(void);                                   // SHELF_ON
void bus_enable(bool on);                               // CAN on; off also holds the lines low
bool bus_send(uint32_t id, const uint8_t *d, int len);
bool bus_recv(bus_frame_t *f, int ms);
void bus_select(int chain, bool on);                    // pull a chain's data line low
bool bus_present(int chain);                            // something is plugged into it
// Program the first board of a chain over its two wires. force: even if it is not blank.
// NULL when done, else why not (static text).
const char *bus_program(int chain, const uint8_t *image, uint32_t len, bool force, bool *not_blank);

// ── cloud.c ──────────────────────────────────────────────────────────────────
typedef struct {
    enum { CR_KEYS = 1, CR_SCAN } kind;
    bool    ok;
    uint8_t uid[8], len;         // len 0: a scan of a spool with no tag, in this slot:
    uint32_t card;
    uint8_t slot;
    // keys
    uint8_t node, more, keys[96];
    // scan
    char    name[48], material[20];
    bool    has_color;
    uint8_t r, g, b;
} cloud_result_t;
void cloud_start(void);
bool cloud_ready(void);                                 // connected and paired
bool cloud_ask_keys(uint8_t node, const uint8_t uid[4], uint8_t set);
typedef struct { bool have; uint32_t light[4], white[3]; } cloud_color_t;   // white[0] 0: not taught
// t NULL: a spool with no tag, in this card's slot. Copies what it is given.
bool cloud_ask_scan(const sp_tag_t *t, const uint8_t *data, int n, const cloud_color_t *color, uint32_t card, uint8_t slot);
bool cloud_result(cloud_result_t *out);                 // false when none is waiting

void leds_start(void);
void shelf_api_start(void);                             // the console commands
