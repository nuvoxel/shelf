# Shelf firmware

Two programs. You only flash one: the controller carries the bay boards' firmware and
programs them itself, through the bay cable.

| Folder | Runs on | What it does |
|---|---|---|
| [bay/](bay/) | Bay board r1.0 (STM32F103) | Reads the tags, distances and colors of two slots |
| [controller/](controller/) | Waveshare ESP32-P4 4.3 inch on the PoE backbox, with the J7 breakout | Screen, lights, network, nuvoxel.com, and up to 24 bay boards |
| [common/](common/) | Both | The bus protocol, telling two tags apart, slots, programming a board |
| [test/](test/) | Your computer | Tests of the shared code and the controller's logic, and pictures of its screens |

> [!WARNING]
> **None of this has run on the boards yet.** It builds, and its logic passes tests against
> simulated boards. See [Not known yet](#not-known-yet).

The controller is the [NuVoxel Panel](https://github.com/nuvoxel/panel)'s firmware with a
shelf in place of a machine. A NuVoxel Scan station with a bay board is the same thing with
one board.

## Build and flash

You need [PlatformIO](https://platformio.org), ESP-IDF v5.5, and checkouts of
[nuvoxel/panel](https://github.com/nuvoxel/panel) and
[nuvoxel/nv-update](https://github.com/nuvoxel/nv-update). The top of
[controller/CMakeLists.txt](controller/CMakeLists.txt) says where it looks for them.

```sh
source ~/esp/esp-idf/export.sh
firmware/build.sh
cd firmware/controller && idf.py -p /dev/cu.usbserial-XXXX flash monitor
```

Use the display's USB-C socket that goes to its serial chip, not the one marked for USB devices.

## First power-up

1. Flash the controller with nothing plugged into the breakout. The screen says
   "No shelf power".
2. Plug **one** bay board, without its loop board, into CHAIN A, then the 5 V supply into
   the breakout. The screen says "Programming bay board 1 on chain A". After about half a
   minute two slots appear.
3. Type `shelf` on the serial console. It lists each sensor and the tag reader as ok or FAILED.
4. Unplug the 5 V, add the loop board, and try a spool. Then add the next bay board. Each
   new one is programmed by the board before it.
5. Touch a slot to teach it: **Teach empty** with nothing in it, **Teach full** with a spool in.
   Then hold a sheet of plain white paper where the spool's side would be and press **Teach white**.

The network is Ethernet, or Wi-Fi with `wifi set <name> <password>` on the console.

## If a board is not programmed

The screen says why. A board with other firmware on it is left alone;
`shelf program A 1` on the console programs it anyway. A debug probe on the board's PROG
header also works: `pio run -d firmware/bay -t upload`.

The bay board's light: steady when it is numbered and its reader and distance sensors work,
a short blink each second while it has no controller, fast blinking when something on it failed.

## Console and HTTP

`shelf help` lists the commands: locate, teach, white, color, rescan, find, program. The same over
HTTP is `GET` and `POST /api/v1/shelf` ([shelf_api.c](controller/main/shelf_api.c)). The
Panel's own commands and API are there too.

## How it works

- **Numbering.** The controller pulls a chain's data line low, and the board that sees it
  low takes the next number, then does the same for the board after it. The last one
  switches its end resistor in.
- **Two tags, one antenna.** The reader asks for tags by the start of their id until each
  has answered alone. It cannot tell which side a tag is on, so the controller works it out:
  the only full slot, the one just filled, or where that tag was before. When none of
  these decides, it says so and does not guess.
- **Tag keys** for makers who lock their tags are asked of nuvoxel.com for each tag, as
  NuVoxel Scan does. Nothing here holds them. Until the controller is paired, locked tags give only their id.
- **Color** is read when a new spool goes in: once with the bay board's white light on and once
  with it off, so the room's light cancels out. It goes to nuvoxel.com with the tag, as
  NuVoxel Scan's does. The numbers only become a color next to the same slot's reading of white
  paper, so a slot that was not taught white sends them without one.
- **A spool with no tag** is reported by its color alone, half a minute after it goes in, if
  its slot was taught white.
- **A spool is reported to nuvoxel.com once**, not when it moves to another slot or after a
  restart. One with no tag is known again by its color, so two of the same color can be taken for one.

## Not known yet

- Whether programming works over real cables, above all with several boards.
- How far the tag reader reaches with the loop board as made, and with two spools in.
- The distance sensor's millimeters. Sharp does not publish its registers. The set-up is from
  [xorbit's driver](https://github.com/xorbit/GP2AP03VT00F_Arduino), found by experiment, so
  the numbers are rough and slots should be taught.
- How true the colors are. The sensor may see a spool's rim or cardboard side and not the filament.
- nuvoxel.com gets each new spool as a scan. It is not yet told which slot a spool is in.

## Changing it

Run `firmware/test/run.sh` (a few seconds) and, for the screen, `firmware/test/ui/render.sh`.
Raise `SP_BAY_FW` in [common/shelf_proto.h](common/shelf_proto.h) with every change to the bay
boards' code: it is how the controller knows to update them.
