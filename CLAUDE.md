# esp32pc: IBM PC emulator on the Makerfabs MaTouch ESP32-S3 7" and the M5Stack Tab5

An IBM PC/XT (an 8088 at 4.77 MHz or an 8086 at 8 MHz, 256-640 KB) and
PC/AT (an 80286 at 6 MHz, on the Tab5 also 8 and 12 MHz; 640 KB and
extended memory, protected mode), with a CGA, Hercules, EGA or VGA card
(the Tab5's AT also the Video Seven VGA: "The Video Seven VGA"),
an AdLib and a Sound Blaster 2.0, an 8087/287 coprocessor (off or on), two
floppy drives and two hard disks from images (or folders) on the SD card, a
Microsoft mouse on COM1, a printer on LPT1 (a file on the card)
(`docs/architecture.md`: the plan and the decisions). The built-in BIOS
(no ROM images; the library takes a real ROM, `pc_config_t.bios_rom`, for
one built into the firmware or the host's `PC_BIOS`). Bluetooth and USB
keyboards and mice, touch as a touchpad, an LVGL setup screen, a web page
for disk images (it packs dropped files and folders onto one). ESP-IDF
v5.5.6, C.

The board side (tasks, LCD, touch, SD, WiFi, BLE, setup screen, web page,
console) and the x86 core are the shared library in `../esp32emu`; see its
CLAUDE.md (changes there need all projects built, for both boards).

## Build, flash, debug

As the siblings (`../esp32ste/CLAUDE.md`): the MaTouch with `idf.py build`
and `-p /dev/cu.usbmodem1101 flash`, the Tab5 with `-B build-tab5
-DIDF_TARGET=esp32p4 -DSDKCONFIG=$PWD/build-tab5/sdkconfig` and
`/dev/cu.usbmodem3101`, both through the IDF venv's environment. No ROM
partitions: `flash` writes the partition table and the app. The boards are
shared with the other projects: after another one, a full `flash`.

- Console (`../esp32emu/tools/emu_console.py`): the runtime's commands, and
  `k <hex>` tap a key (scan code set 1, `E0xx` extended), `K <hex> <0|1>`,
  `T <text>` type (`\n` Enter; after what's still being typed, a key a
  frame while fewer than 8 wait in the BIOS's buffer). Touches (`t x y [ms]`, the board's
  pixels): Start/Restart `t 850 532` (MaTouch), `t 1065 637` (Tab5); the
  setup screen from a running machine: the top-right corner held, `t 1015
  10 2600` / `t 1270 10 2600`. Paths given to `screenshot`/`lcd` must be
  absolute (the tool runs in `../esp32emu/tools`).
- The debugger: port 6502 on the board (`PC_DEBUG=<port>` on the host);
  the coprocessor's FCW, FSW, FTW and ST0-ST7 (floats) among the
  registers.
- Web: `http://ibm-pc.local` (`/api/status`, `PUT /disks/<name>`, `PUT
  /api/drive/<n>` with the name in the body; a folder is `NAME/`). The
  page's own logic can be driven from a headless Chrome
  (`--remote-debugging-port`, then `Runtime.evaluate` of e.g. `send([new
  File(...)])` through node's WebSocket): the Chrome DevTools connector
  didn't connect here.
- Flashing restarts the board and ends the user's session: say so first.

## Layout

| Path | What |
|---|---|
| `main/main.c` | The PC as an `emu_machine_t`: memory, settings (the setup screen's five rows: Machine, Processor, Coprocessor, Video, Memory), the HID key map, the mouse and the touchpad, the drives, status (DOS's free memory as "Free RAM" with a bar), console commands |
| `main/settings.c` | NVS settings (namespace `pc`: `machine`, `cpu`, `khz`, `fpu`, `video`, `ram_kb`, `ext_kb`, `bios`); the processors (with or without the coprocessor) and memory each machine offers, per board |
| `main/web/pcfiles.js` | The web page's packer (`/machine.js`): dropped files, folders and ZIP contents onto a FAT floppy (the smallest that fits) or a FAT16 hard disk image, in the browser; runs under node too |
| `components/ibmpc/` | The PC, platform independent (`include/pc.h`); `host/` its host build |
| `components/ibmpc/pc.c` | Memory map, I/O ports (the XT decodes 10 bits, 32-port blocks below 100h), the frame loop and its events |
| `pic.c`, `pit.c`, `ppi.c`, `keyboard.c` | 8259 (the AT's two cascaded), 8253 (worked out from the time when read), the XT's 8255 and keyboard port, the keyboard itself (set 1, typematic, typing) |
| `kbc.c`, `rtc.c` | The AT's 8042 (command byte, A20 gate, CPU reset, the keyboard's answers) and port 61h (refresh toggle); the MC146818 clock and CMOS RAM (time from the board's clock, update-in-progress, IRQ 8's periodic, update-ended and alarm interrupts (the last two since 2026-12-22: OS/2's clock waits for update-ended and stood still), the shutdown byte) |
| `dma.c`, `fdc.c` | The 8237s (the AT's second, page registers, the XT's refresh counting on channel 0) and the 765 through `../esp32emu/components/upd765` (DMA, IRQ 6, four units) |
| `hdc.c` | The AT's hard disk controller: the WD1003's task file as IDE drives answer it (1F0h-1F7h, 3F6h, IRQ 14; CHS and LBA, multiple, identify) |
| `atapi.c` | Off the boards: an ATAPI CD-ROM, the secondary IDE channel's master (170h-177h, 376h, IRQ 15), an ISO image's 2048-byte blocks through PIO packets |
| `ne2000.c` | Off the boards: an NE2000 (a DP8390 with 16 KB, I/O 300h-31Fh, IRQ 3), its frames through `pc_config_t.net_send` and `pc_net_receive()` (sdlpc's and the host's usernet) |
| `uart.c` | COM1 (an 8250 at 3F8h, IRQ 4) and a Microsoft mouse on it (`pc_mouse()`) |
| `lpt.c` | LPT1 (378h-37Ah, the printer adapter's registers) when `pc_config_t.printer` takes the bytes |
| `sound.c` | The AdLib (an OPL2 at 388h through `../esp32emu/components/emu8950`) and the Sound Blaster 2.0's DSP 2.01 (220h, IRQ 7, DMA 1: `BLASTER=A220 I7 D1 T3`; its MIDI out to `pc_config_t.midi`) |
| `speaker.c` | The PC speaker: each 44.1 kHz sample the share of its time the cone was pushed (port 61h bit 1 and channel 2's output, the square wave worked out), caught up when the timer or port 61h change and at the frame's end; a high pass; the BIOS's bell |
| `video.c`, `video.h` | Timing from the card's totals, the picture copies (the part of the card's memory a picture shows), registers changed mid-picture (applied per line), drawing's lock, the presenter's line keys and the blinking's phase (the boards) |
| `cga.c`, `herc.c`, `vga.c` | The CGA; the Hercules card (MDA text, 720 x 348 graphics); the EGA and VGA (planes, their logic, register-driven drawing, the DAC), off the boards and on the Tab5 the Video Seven VGA's extensions (1 MB, banks, its pointer) |
| `bios.c`, `bios_video.c`, `bios_vga.c`, `bios_disk.c`, `bios_kbd.c` | The built-in BIOS: the ROM (IBM's entry points, tables, the 8x8 font), POST, INT 10h (CGA/MDA, and the EGA's and VGA's with their video ROM at C0000h; the Video Seven's modes, AH=6Fh and VESA's 4Fh), 13h, 14h, 15h, 09h/16h and the rest; a real BIOS's option ROMs |
| `disk.c` | Floppy and hard disk images, blank formatted ones |
| `folder.c` | A folder on the SD card as a read-only FAT16 hard disk, its sectors made up as they're read |
| `font.c` | IBM's character sets from the Ultimate Oldschool PC Font Pack (CC BY-SA 4.0), made by `tools/fon2c.py` |
| `docs/architecture.md` | The architecture review: decisions, phases |
| `tools/bench.s`, `bench.sh` | The speed benchmark: a boot floppy running a mix of 8088 code forever, its rounds counted on screen (`bench.sh out.img`, needs LLVM) |
| `tools/mkboot.sh`, `fatmk.py` | A boot floppy from a test program (`host/tests/*.S`); a FreeDOS boot floppy with a program's files |

## How it works

- **The CPU** is `../esp32emu/components/x86` (8088, 8086, 80286 models,
  and `x87.c` the 8087/287;
  SingleStepTests 8088 and 8086 suites pass whole, undefined flags too; the
  286's real mode suite but for 17 of 1,478,000). The 286's protected mode
  (descriptors and limits folded into the segments' direct windows, gates,
  task switches, error codes, double fault and shutdown, LOADALL) is
  checked by `host/tests/pm.S` and by Minix 2.0.4 (its 16-bit kernel in
  protected mode, its own floppy and AT disk drivers).
- **The AT** (`pc.c`, `kbc.c`, `rtc.c`): extended memory above 1 MB, the
  ROM again at FF0000 for the 286's and 386SX's reset (over the last 64 KB
  of 15 MB of extended memory: the BIOS reports 15,296 KB then,
  `pc_ext_kb()`; the 386DX's and 486s' reset at the top of 4 GB, so theirs
  is 15,360 KB, 2026-12-19), one wait state on memory (the
  IBM AT's), the 8042 (A20 through its output port, the CPU's reset through
  it or its pulse command), the CMOS clock, the second 8259 (vectors
  70h-77h). The BIOS's INT 15h has 86h (wait), 87h (block move, A20 opened
  for it), 88h (extended memory size), 89h (into protected mode, IBM's
  GDT layout), C0h, and POST honours the shutdown byte's 05h and 0Ah (back
  to 40:67, which is how programs leave protected mode: a triple fault or
  the 8042's reset) and 09h (the block move's return as IBM's BIOS has it:
  SS:SP from 40:69/40:67, POP DS, POP ES, POPA, IRET; ours moves without a
  reset, but Windows 3.0's DOS extender builds that stack itself).
- **Video cards**: the CGA and Hercules from their 6845's registers; the
  EGA and VGA (`vga.c`) with 256 KB as four interleaved planes (`vram[o *
  4 + p]`, so chain-4 is linear: mode 13h maps A0000h straight into the
  page table when the logic is at its defaults, the rest goes through the
  memory callbacks), drawn from the CRTC/sequencer/attribute registers as
  the hardware generates the picture (split screen, panning, doubling,
  word/byte/doubleword modes). Their BIOS (`bios_vga.c`) programs modes
  from the cards' 64-byte parameter tables in its own video ROM. Its
  cursor emulation (IBM's: 40:87 bit 0 clear, AH=12h BL=34h switches it)
  moves INT 10h AH=01h's shapes from the CGA's 8-line cell onto the font:
  0607h is 0Dh-0Eh on the VGA's 16 lines, 0Bh-0Ch on the EGA's 14; a mode
  set keeps 0607h in 40:60 (AH=03h's answer) and the table's lines in
  the CRTC (`cursor_emulated()` has the rules). Input status 0's bit 4
  (3C2h) is the switch the misc register's clock select picks, the
  Enhanced Color Display's 1001 (40:88's 09h, select 3 first, as IBM's EGA
  BIOS reads them; the VGA the same, FreeVGA's "as selected by the CS
  field"): OS/2 1.1 tells an EGA by those switches.
- **The floppy controller's data rate** (`fdc.c`, the AT's 3F7h): a disk
  reads only at its density's rate (360/720 KB at 250 kbps, 300 too for a
  double-density disk; 1.2/1.44 MB at 500; 2.88 MB at 1 Mbps), else the
  765 finds no IDs (`upd765_disk_readable()`, esp32emu), as on a real
  one: drivers tell 720 KB from 1.44 MB that way. The BIOS's INT 13h reads
  the images itself and leaves the rate at the disk's
  (`fdc_bios_access()`). The XT has no rate: its disks always read.
- **Time** is CPU clocks. A frame is the video card's (its 6845's totals at
  its dot clock: CGA 59.92 Hz, 262 lines; MDA/Hercules 49.82 Hz, 370 lines).
  The CPU runs to the next event (the timer's IRQ 0 edge, the keyboard's
  next byte) or the frame's end; the PIT's ticks against CPU clocks are a
  0.32 fixed-point product rebased each frame (the XT's 4.77 MHz exactly
  four clocks a tick). Status registers (retrace) work out the beam from
  the time when read: no events for polling.
- **The BIOS** (`bios.c`): a 64 KB ROM made at each reset in the RAM block
  at F0000 (mapped read-only): IBM's entry points as jumps to stubs, each a
  few instructions around a trap (`FE 38 nn`, honoured by the core only
  inside F0000-FFFFF) whose service is C. The services drive the emulated
  chips through their ports, so programs read back what the BIOS set. INT
  16h's wait sleeps with HLT (the stub loops on CF); INT 19h without a
  disk waits and tries again (a disk can be put in meanwhile). INT 13h reads
  the images directly; programs that drive the floppy controller, DMA or
  the AT's disk controller get the chips. With a real BIOS
  (`pc_config_t.bios_rom`: the host's `PC_BIOS`; the boards' setup screen
  no longer loads one from the card, a future one would be in the firmware) the
  traps are honoured only in C0000h-CFFFFh, where ours become option ROMs:
  the hard disks' INT 13h and INT 19h at C8000h (as an XT controller card's:
  the BIOS's own INT 13h kept for the floppies), the EGA/VGA BIOS at
  C0000h.
- **The mouse**: `uart.c` sends 'M' when DTR and RTS come on, then
  three-byte packets at the line's speed; `pc_mouse()` takes the BT mouse
  (`hid_mouse`) and the touchpad (esp32emu's; `main.c` turns its picture
  pixels into mickeys of a 640 x 400 screen; a press between two packets
  is kept for one).
- **Pictures** (`video.c`): esp32arc's picture copies: at each frame's end
  the registers are noted and the card's memory copied on core 0 (`picture`
  task) with a hash as the signature (copied and hashed in one pass);
  three copies. On the boards (`pc_config_t.line_keys`, since 2026-12-03)
  the presenter has line keys (`pc_line_key()`: the line drawn from the
  picture it holds, hashed) and looks after every frame: a copy every ~40
  ms (`frames_40ms()`: 3 frames at 70 Hz), handed over at once after a
  quiet spell, else ~40 ms after the last one, and the blinking taken from
  the frame count as the presenter asks (`picture_t.blink`), not from the
  copy: it changes on its frame without a copy. sdlpc and the host: the
  frame before the presenter's next picture, the blinking as copied.
  Blinking: the cursor every 8 frames (the 6845's 1/16 of the field
  rate: CGA, MDA, Hercules, EGA), every 16 on the VGA (FreeVGA: "changes
  every 16 vertical frames", 1.875 blinks a second at 60 Hz), characters
  every 16 (vertical sync / 32).
- **The EGA's and VGA's planar memory** (`vga.c`): the CPU's bus callbacks
  are the card's own (`pc_reset()` puts `video_read_fn`/`video_write_fn`
  into `cpu.bus`), and `remap()` works out fast paths: write mode 0 with
  no rotation, no set/reset, the ALU passing and the bit mask all ones is
  one 32-bit read-modify-write of the four interleaved plane bytes; read
  mode 0 one load (the latches with it).
- **Sound** (`sound.c`, `speaker.c`): the AdLib's OPL2 is emu8950 at its
  own rate (3.58 MHz / 72 = 49,716 Hz: its rate converter uses doubles,
  which neither chip has in hardware) resampled to 44.1 kHz in 16.16 fixed
  point, on the speaker's task (core 0); the CPU's register writes reach it
  through a ring stamped with the sound's sample position, and its timers
  and status (how games find it: timer 1, then C0h) are worked out on the
  emulation's time. It rests after a second of silence. The Sound
  Blaster's DSP (version 2.01, every command Creative's programming guide
  gives it) takes DMA bytes as the 44.1 kHz samples are made (a sample
  period at the time constant's rate), single-cycle and auto-init blocks
  with their IRQ 7; only bytes the DMA channel gives count (masked, the
  DSP and its interrupt wait); a single-cycle block programmed during
  auto-init follows the current block; high-speed blocks (90h, 91h, 98h,
  99h) and MIDI UART mode (34h-37h) take no commands, and a reset ends
  them keeping the time constant, block size and speaker (a plain reset
  turns the speaker off); MIDI bytes (38h, UART mode) go to
  `pc_config_t.midi` (the boards: nowhere, no synthesiser); Creative's
  ADPCM (4, 2.6, 2 bits after a reference byte) decoded with the steps
  DOSBox has (m, 2m + 1, 4m + 2, ...; not compared with a card); the
  speaker on/off, the forced interrupt; recording gives silence.
  `CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY` and the component's linker
  fragment put emu8950's tables in PSRAM (its allocations too, through
  wrappers): 9.7 KB of internal RAM back.
- **The coprocessor** (`../esp32emu/components/x86/x87.c`, see x86.h):
  80-bit registers kept exactly (moves, integer and BCD conversions,
  compares, FRNDINT, FSCALE, FXTRACT, FPREM, FSAVE/FRSTOR), FADD, FSUB,
  FMUL, FDIV and FSQRT exact (128-bit intermediates, the precision and
  rounding controls, PE; checked against Python's Fraction on 120,000
  random and edge operands), the functions through libm;
  projective infinity (the 287's test against the 387). The XT: SW1-2 off
  in the 8255's switches, an unmasked exception an NMI (port A0h); the AT:
  IRQ 13 until a write to F0h (the BIOS's INT 75h, then INT 2), CMOS 14h
  bit 1. The built-in BIOS's equipment word says so.
- **Folders as hard disks** (`folder.c`, the drives' list shows the disk
  folder's subfolders as `NAME/`: esp32emu's `disks_config_t.folders`):
  read once at insert (names, sizes, dates into PSRAM), each folder and
  file a contiguous run of clusters in the order found, the MBR, boot
  sector, FATs and directories worked out per sector, file sectors read
  from the card. 8.3 names as Windows makes them (`~1`); at least 4,200
  clusters (FAT16), 2 KB and up to 65,000; type 04 up to 32 MB (DOS 3.3),
  06 above; 1,024 cylinders at most (504 MB; what doesn't fit is left
  out). Read only: DOS reports a write-protect error.
- **The web page's packer** (`main/web/pcfiles.js`, esp32emu's
  `registerPacker()`): dropped files (loose, from dropped folders with
  their paths, or a ZIP's) go onto one FAT image built in the browser:
  the smallest floppy that holds them (360 KB to 2.88 MB), else a FAT16
  `.hdd` with a quarter more room and 1 MB besides. The same 8.3 rules as
  the folders.
- **The printer** (`lpt.c`, `main.c`): the strobe's rising edge prints the
  data latch; INT 17h (90h ready), INT 05h prints the text screen (50:00
  as IBM's). On the board the bytes go into a 16 KB ring and once a second
  (core 0) onto `PRINTER.TXT` in the disk folder (busy while it's full);
  the web page's status counts them.
- **Memory** (`main.c`): one PSRAM block (4 KB aligned) laid out as the
  PC's memory (the first megabyte with the cards' memory and the ROM, then
  the AT's extended memory), allocated first: the Tab5 reserves 16 MB at
  power-on, the MaTouch what the settings need and restarts into the
  machine for more (`emu_reboot_into_machine()`). The CPU's page table
  (`PC_PAGES`: 1 KB for the XT, 16 KB for the AT): internal RAM on the
  Tab5, PSRAM on the MaTouch (the core only looks there when a segment
  changes or an access goes to the bus; the 16 KB went to the S3's
  instruction cache, 32 KB).
- **Processors per board** (`settings.c`): only what runs at full speed
  there. Both: XT 8088 4.77, 8086 8 MHz (the turbo XTs'). Tab5: AT 286 6,
  8, 12 MHz; MaTouch: AT 286 6 MHz (its 8 MHz ran the benchmark at 97-99%
  with core 1 at 100%). Settings a board doesn't offer fall back to its
  first; a saved former Custom machine goes to the XT or AT by its
  processor. The coprocessor is a row of its own (Off/On, NVS `fpu`).
  The setup screen's former BIOS row (a ROM file from the card) is gone.
- **DOS's free memory** (`pc_dos_memory()`, the web page's "Free RAM" row
  with a bar, like the ST's, Macs', Archimedes' and IIGS's): DOS's memory
  control blocks, the chain's start found by looking for one that reaches
  the top of conventional memory. At the prompt FreeCOM keeps ~68 KB of it
  (swapped out to XMS when a program runs: MEM shows more); MS-DOS's
  COMMAND.COM holds all the rest for its transient part (the last block,
  owned by the primary shell: a PSP that is its own parent), counted free,
  since the program it starts gets it (594 KB under MS-DOS 6.22 with
  DOS=HIGH). A program holding the top block is named (its MCB's name, DOS
  4+: "the rest: DOSX" while Windows runs).
- **Free XMS** (`pc_xms_memory()`, the row under it): the XMS driver's
  handle table, entries of a flag (1 free, 2 used, 4 unused), a lock
  count, start and size in KB (four bytes each), as XMS 3.0's INT 2Fh
  AX=4309h describes them to MEM. MS-DOS 6.22's HIMEM 3.10 keeps it in the
  HMA with DOS=HIGH, and no pointer to it was found in its resident part:
  the table is recognised by what it holds (8 entries or more in a row,
  every block within the extended memory, all of them no more than it),
  looked for in the HMA and then the driver's memory, only while a device
  header named XMSXXXX0 is there; kept while it holds. Under it SMARTDRV's
  cache (1 MB of 4) and Windows' heap (all the rest) show as in use.
- **Windows' own memory** (`pc_windows_memory()`; while Windows holds the
  top of DOS's memory, `pc_windows_holder()`: 3.0's DOSX, 3.1's KRNL286
  with DOSX's block below it, both rows say Windows is running, Free RAM
  with this):
  KRNL286's global heap, arenas of 16 bytes before each block (byte 0 a
  signature or 0, the owner: 0 free, FFFF a sentinel; the size in
  paragraphs, flags at 5: 08 discardable; the previous and next arenas'
  selectors at 6 and 8), linked through the LDT (a selector's base is its
  arena). The first is a sentinel near the start of DOSX's block (owner
  FFFF, size 1, previous itself), the last one's next is itself; every
  link is checked against the next arena's previous. The LDT: the CPU's
  while in protected mode, kept (the extender resets to real mode for
  DOS's calls). Free as About counts it (GetFreeSpace): the free blocks
  and the unlocked discardable ones, with their arenas: 1234 KB against
  About's 1236 (1 MB extended), 3754 against 3756 (4 MB, host and Tab5),
  3739 against 3743 with the Clock open; the few KB left weren't found
  (perhaps blocks marked discardable only in the handle table). Found
  from memory dumps (`PC_DUMP_RAM`) with About open. Windows 3.1's heap is
  the same (2026-12-03: 3664 KB against About's 3667 with 4 MB, host and
  Tab5, 1157 against 1159 with 1 MB); until then the page showed DOS's
  0 KB "held by KRNL286". Right after Windows starts it may give no
  figure for a moment (the LDT not seen yet), as with 3.0.
- **OS/2's memory** (`pc_os2_running()`, `pc_os2_memory()`,
  `pc_os2_dos_box()`; 2026-12-03): OS/2 1.x's kernel keeps all of physical
  memory as one chain of blocks behind 32-byte headers at multiples of 32
  bytes ('G', flags at 2 with 1000h free, the size with the header at 8,
  the previous and next headers' physical addresses at 0Ch and 10h, free
  blocks also listed through 14h and 18h); a sentinel at each end ('g',
  flags 1Dxxh and 1Bxxh, C0DEh FACEh at 4), the first in low memory (1.1:
  7C0h, its previous itself), the last 32 bytes below the top. Found from
  `PC_DUMP_RAM` dumps (with `.cpu`, the descriptor tables' registers: the
  GDT holds only the running process's LDT, so the segments it lists
  don't account for memory). The free flags and the free list agree to
  the byte; Free RAM says "OS/2 is running: 2507 KB of 4736 KB free" at
  the desktop (4 MB extended; 2360 with a windowed command prompt open),
  whether the CPU is in protected mode or in the DOS box's real mode. The
  DOS box (RMSIZE) is a block of it below 640 KB with DOS's chain inside
  (1.1's from 23FE:0): its own row, counted as DOS's (486 KB of 496,
  CHKDSK's "497648 bytes free"). Till the first switch to it the box
  hasn't run (it runs only in front): its COMMAND.COM still holds what it
  was loaded into, its PSP's parent and environment 0, and the row says
  "not started yet". DOS's own chain search finds a stray 'M' under OS/2
  ("0 KB free"): the OS/2 rows come first.
- **The web page's machine card** (`status_rows()` in `main/main.c`,
  `pc_get_machine()`: plain copies of the chips' registers and the BIOS
  data area): System (CPU, clock, the 286's real or protected mode,
  instructions a second), Memory (conventional, extended, the A20 gate),
  Free RAM (DOS's, Windows', or OS/2's and then a DOS box row), Free XMS,
  ROM, Screen (the card, the BIOS's mode, the picture and its
  rate, page and cursor in text), Palette (the EGA's/VGA's 16 attributes
  through the DAC, mode 13h the DAC's first 16; the CGA's colours), Sound
  (the speaker's PIT channel 2, AdLib channels keyed on, the Sound
  Blaster's DMA), Interrupts (IRQ 0's rate, the unmasked IRQs), Ports
  (COM1's mouse line, LPT1's file), Keyboard (the lock keys from
  0040:0017), Disks. At most ~1.85 KB of rows (esp32emu's status reply
  has 4 KB). The host prints the same as `machine:` at the end.
- **Disks**: floppies and hard disks read and written in place (geometry
  from a VHD footer, the partition table, or 16 x 63), or a folder. Blank hard
  disks (10-128 MB) are partitioned and formatted with a master boot record
  that starts the active partition: `SYS C:` (FreeDOS, DOS 4+) or `FORMAT C:
  /S` makes them bootable.

## The 286's time (TODO 2, 2026-12-19)

The AT's 286 ran CPU code 25-70% fast (TOPBENCH 0.40c against its
database's real ATs: `~/Development/pc-dl/topbench-2026-12-04/` on the
Linux PC; its sources, github.com/MobyGamer/TOPBENCH, say what each test
runs). Its loop charged Intel's clocks alone, which assume a full queue.
Now (`../esp32emu/components/x86/x86.c`, `queue_time()`):

- **The queue**: 6 bytes, a word a transfer (2 clocks and the wait
  states: `xfer`), counted in half clocks; the bus fetches in the time an
  instruction leaves it after its data transfers (counted in `busy`), an
  instruction whose bytes aren't there waits. A jump empties it (`bank`
  -1, the 286's near jumps in the code window too) and the instruction at
  its target waits for all its bytes before it runs (Intel's +m). The
  SingleStepTests' cycles agree without wait states: `ssts -m 286 -t`
  (each test from a jump: the queue empty), each opcode file's cycles less
  ours 8 for INC, MOV, ALU, PUSH, POP and the strings (the test's own
  HALT), 8-9.5 for the memory forms, 10 for JMP (its target's HALT
  fetched after it).
- **A data transfer waits a clock** for the code fetch under way (two at
  most an instruction), whether or not the code keeps the bus busy:
  without it TOPBENCH's straight code (opcodes, addressing, 3D) ran 7-13%
  fast at 6, 8 and 12 MHz with the wait state, and 11-24% against the
  XT-286's 6 MHz without one. Fitted, not traced.
- **The DRAM refresh** (`pc.c`'s `pc.hz`): 4 clocks every 18 PIT ticks
  (15.1 us) on the AT's 286: its clocks a second of the machine's time are
  `cpu_hz` less them (4.4% at 6 MHz, 2.2% at 12), the timers, frames and
  disks reckoned in those; the POST line and the 386's wait states keep
  the nominal clock. TOPBENCH's memory test (string moves, the bus all
  data) was 3-4% fast without it. Spread evenly: stealing the clocks at a
  run's end missed TOPBENCH's tests (inside one run with interrupts off).

TOPBENCH now (ours, then the real ones'): 6 MHz memory 1257 (1245),
opcodes 550 (542), addressing 740 (705), 3D 507 (526); 8 MHz 932 (923),
408 (397), 548 (514), 377 (388); 12 MHz 614 (615-624), 268 (264-268), 362
(343-348), 248 (260-264). Its score stays above the real ones' (6 MHz 14
against 11-12, 12 MHz 29 against 21-27): the video test, 357 at 6 MHz
and 174 at 12 against real cards' 416-1480 and 374-852. The 286's loop
has no slow window for the ISA bus's video memory (the 386's
`x86_set_slow()`): not done.

Checked: the 8088's, 8086's and 286's suites as before (0, 0, 17 of
1,478,000), `pm`, `pm89`, `fdc`, `hdc`, `sound`, `fpu` and `mouse` on the
286, the 386's and 486's TOPBENCH and tests unchanged, OS/2 1.1 to its
desktop, sdlpc's smoke tests on the Pi (Windows 3.0 in Standard Mode on
the 286). The cost (the host, the benchmark floppy at 12 MHz): each
instruction ~25% more host time, 19% fewer instructions a second of the
machine's time, so 3% more host time for it (6 MHz: 2.6%). On the Tab5
(2026-12-22, its first firmware since): the 12 MHz benchmark at 100%
with core 1 at 90-92% (72-76% before), 1.84 million instructions a
second (2.27): each instruction ~50% more of the P4's time, twice the
host's share; `queue_time()` alone ~20% of core 1 (the console's samples
mapped to inlined lines by addr2line -i), the rest in `execute()`'s
bookkeeping. Windows 3.1 idling at 12 MHz runs at 92-95% (core 1 100%;
800 x 600 on the Video Seven 90%). Then, the same day: `queue_time()`
without branches (masks; its short-of-bytes test goes either way by the
instruction, which the P4 mispredicted, and its usual case had been laid
out of line) and `read_desc_at()` through one look at the page table
(Windows' Standard Mode loads a segment at every far call): the
benchmark's core 1 88-89%, Windows 3.1's idle 97-98%. The clocks the same
to the last: SingleStepTests' `-t` output, and host runs with `time()`
pinned compared byte for byte (the PC's memory, the disk, the picture:
the benchmark at 6 and 12 MHz, Windows 3.0 and 3.1, OS/2 1.1, `pm`,
`pm89`, `fdc`, `queue`, the XT and the 386); both rewritten formulas also
against the old over every input in range (24.5 million). Fewer
instructions still (2 x xfer and 6 x xfer kept, one formula for the
queue's end) bought nothing on the board; `seg_window()`'s walk cut to the
limits with more of the base in its hash cost more (3.4 -> 4.1%), reverted.
Not yet: the MaTouch's 6 MHz (68% before).

Measured again later that day, settled: the 97-98% (and the 92-95%
before it) had been read in Windows' first minute, while it still
loaded. Two minutes after `win`, the committed firmware's idle runs at
100% at 12 MHz (the status every 2 s, 60 readings: 50 at 100, 5 at 98, 3
at 99, 2 at 101; core 1 99.3%). The 98s and 99s come at 8 MHz too, with
a third of core 1 idle (4 of 30 at 98): the once-a-second count's
jitter, made up by 101s and 102s, not the CPU. At 12 MHz Windows leaves
core 1 no headroom. Compare builds by core 1's load at 8 MHz (30
readings two minutes after `win`, sd ~0.7), not by the speed at 12.
Then protected mode's segment loads (Windows' idle round, ~220
instructions: INT 28h and INT 2Fh AX=1689h, a segment load in 7
instructions, and DOSX's way back to real mode, a triple fault: ~600
286 resets a second): the windows by base kept across a reset
(`x86_reset()` had emptied them: two thirds of `seg_window()`'s walks),
128 of them by base from bit 5 (Windows' bases start at 16 bytes, a
quarter at 32: 1,459 walks in 200 frames against 20,007), a load that
changes nothing keeping its window and CS's code window (a third of
Windows' loads: far calls and returns within a segment, PUSH DS ... POP
DS), `read_desc_at()`'s rare path out of line. Core 1 at 8 MHz 64.6% ->
64.0%, the clocks the same (the checks above, `trace.S` too). What
bought nothing, each measured so: the protected-mode helpers in internal
RAM (~4 KB), and even `run_286()` itself back in PSRAM (64.1%: the
"flash" code runs from PSRAM through the same 256 KB L2 cache,
`CONFIG_SPIRAM_XIP_FROM_PSRAM`); the opcode switch's range test (a taken
branch every instruction) gone by `__builtin_unreachable()`, the queue's
jump test by a mask, the TF and resync tests as one (63.9%). Windows'
cost is its memory: the opcode fetch from guest RAM in PSRAM is the
hottest line. Working the windows out at the load instead found a bug
(open items: the first access's parity).

So `run_286()` left the P4's internal RAM the same day (esp32emu's
`X86_HOT` gone): 52 KB back, the internal DMA RAM free while running ~21
KB -> 55 KB, enough for the presenter's second strip (`STRIP_RESERVE`, 48
KB after it: "presenter: 2 strips" in the log). Measured: the benchmark
at 12 MHz core 1 88.1% (88-89% before), Windows' idle at 12 MHz 99.8%
(core 1 98.8%), Mystify 78.7% (79.3%), Flying Windows 98.1% (96.7%) with
core 0 58% (71-79%: the PPA turns one strip while the next is made).
Its first run hung core 0: with two strips nothing in a presenter round
blocks, Mystify's rounds outran their share and came back to back, the
idle task starved (`task_wdt`), the console and the status with it (the
figures froze, the profiler had no samples). esp32emu's presenter now
leaves a quarter of a round's time to the rest of core 0 after a round
longer than its share: Mystify ran so, core 0 78%, no watchdog.

## The 386 (TODO 1, under way)

`../esp32emu/components/x86/x386.c`, an engine of its own beside the
8088/8086/286 loops (which stayed as they were: the suites, the test
programs and MS-DOS, Windows 3.0 and 3.1 and OS/2 frame for frame, the
Tab5's benchmark at 12 MHz core 1 72-73% against 73-74%), compiled where
`X86_HAS_386`: the host and sdlemu (sdlpc's 386 machine), on neither board.
The Tab5 ran it below real time (2026-12-04, its firmware with a 386
machine: the benchmark at 56% on an SX-16, 43% on a DX-20, 27% on a DX-33,
core 1 at 100%; OS/2 on the DX-20 25%): the engine costs what the 286's
does an instruction (~103 P4 clocks), but a DX-20 runs 3.5 times as many a
second as the 286-12. The user's call: no 386 on the Tab5. Real mode and 32-bit protected
mode so far (2026-12-04): operand and address size per instruction, FS,
GS, the new instructions, 32-bit lazy flags (the carry from the operands
and result), CR0/2/3, DR0-7, TR6/7, the 15-byte limit; descriptors with
32-bit bases, page-granular limits and D/B, the 386's gates and TSSs beside
the 286's (a gate's kind the size of what it pushes), the I/O bitmap, back
to real mode by clearing PE (the caches kept: "unreal" segments); paging
(a 1024-entry TLB, flushed by CR3 loads, task switches and PG; A and D;
#PF's CR2 and error code; ring 3 checked, the supervisor's accesses not,
as the 386 has it; the segment windows off while paging is on) and V86
mode (by IRETD or a task switch, the IOPL-sensitive instructions, the I/O
bitmap always, interrupts to a ring 0 386 gate with the segments pushed
and nulled); time as below. On the host `PC_CPU=386` (`386sx` the SX) with
`PC_MACHINE=at`: `pm.S` (on a 386 its last line is PE cleared with ES's
cache kept instead of LOADALL), `pm32.S`, `paging.S` and `v86.S` pass,
MS-DOS 6.22 with HIMEM.SYS and SMARTDRV, with EMM386 RAM too (DOS in V86
with paging: 91 KB of upper memory, 4,416 KB EMS; Windows 3.1 in Standard
Mode over it), Windows 3.0 and 3.1 in Standard Mode, OS/2 1.1 and
Minix 2.0.4's i386 kernel (`~/Development/pc-dl/minix-2026-12-04/`, not in
git: the i386 and i86 floppies from funet's mirror of ftp.cs.vu.nl; `=`,
`fd1`, `root`: "Executing in 32-bit protected mode") run.
Windows 3.1 in 386 Enhanced Mode (2026-12-04): Setup run again on the 386
(the 286's recipe, its frames as they were: `win31-386.hdd` and
`pcrun386.py` beside `win31.hdd`), then `win`: Program Manager, About "386
Enhanced Mode" with 10,690 KB free (the swap file's), a full-screen MS-DOS
Prompt with MEM (1,024 KB of EMS) and EXIT back. What stood in the way was
the BIOS's and the VGA's, not the core's (found with a host trace of each
CS:EIP's first run, disassembled by objdump, and the VGA's ports logged):
- VDDVGA keeps its own copy of the card's registers from the OUTs it traps,
  the BIOS's among them: it has the BIOS set mode 3 (INT 10h in V86) and
  reads its copy for a text mode, "Video initialization failed" while that
  still held the logo's mode 12h. The BIOS's C code set the card past the I/O
  bitmap. Now INT 10h called in V86 mode logs its port accesses, the card's
  registers go back, and its stub (the built-in BIOS's and the video ROM's)
  replays the log with IN and OUT; a mode's clearing and the fonts as REP
  STOSW and MOVSB into the window, plane 2 selected around them, so a DOS
  box set up in the background has the font in its own copy of the card's
  memory (`bios_vga_begin()`). In V86 mode INT 10h now reads and writes
  text cells, including scrolls, through the CPU at B8000h (B0000h for
  mode 7). Windows 95 maps those addresses to the DOS window's buffer.
  Writing directly to the VGA planes lost characters and marked the top
  of the desktop. Checked with `pc-win95-dos` on the 486 DX2 using Video
  Seven at 1024 x 768 x 256. Graphics drawing still uses the card directly.
- INT 13h moved conventional-memory buffers straight in `pc.ram`: in V86
  with paging DOS's sector buffer is another physical page, so the swap file
  (through DOS) was read and written elsewhere, and KRNL386's page brought
  back after DPMI's 0602h (its real-mode region made pageable) held other
  code: WIN386 went back to DOS without a word. With CR0.PG set it goes
  through `x86_read8()`/`x86_write8()` (the A and D bits the pager reads
  set too); INT 10h AH=11h's user font the same.
- The sequencer's index kept 3 bits (FreeVGA's "bits 2-0"): VDDVGA's
  Trident probe (index 0Bh written, 0Dh and 0Eh read), run each time it
  puts a DOS box's state back, wrote register 3, the character map select:
  font blocks 2 and 3, blank text. The whole index is kept (as DOSBox does;
  86Box 4 bits): 5 and up are no register.

Real mode checks
a segment's limits only, not its access rights: HIMEM.SYS's copy through
32-bit addresses takes #GP once, its handler gives DS and ES 4 GB limits
through protected mode and back, and then it writes through CS, which
still holds a code descriptor. Its run loop isn't in internal
RAM: beside the 286's the Tab5's overflowed. SingleStepTests' 80386 suite
(a 386EX: a 16-bit bus, no clocks compared) passes but 24 of 1,758,699: 8
jumps into their own bytes (the generator's HLT injection), 6 INs reaching
the 386EX's own peripherals (20h-21h), 9 IDIVs the 386EX doesn't fault on
(a garbage quotient: not worked out), 1 RET imm16 (unexplained). The
386EX's ways the manuals don't give, each from the suite:
- 16-bit SHLD/SHRD with counts over 16 shift dst:src:src (src:src:dst).
- SHL/SHR of bytes and words past the width: a count that is a multiple of
  it acts as a shift by the width (CF the last bit), others clear CF; SHR's
  OF is the result's top two bits apart; RCR's too, for any count.
- AAM 0: SF, ZF and PF from AL >> 1, CF, AF and OF clear, then #DE.
- PUSHA(D) writes from the lowest address up and POPA(D) loads each
  register as it reads it: a fault leaves what was done; POPAD on a 16-bit
  stack takes ESP's top half from the ESP it skips.
- An interrupt reads its vector before pushing (the frame may overwrite it).
- RETF and IRET with 32-bit operands read the CS slot as a doubleword (it
  faults across the limit); EIP past CS's limit faults before CS changes
  (the frame has the old one); an instruction ending at FFFF faults at the
  next fetch, the pushed IP 0000.
- PUSH sreg with 32-bit operands moves ESP by 4, writing 16 bits.

The coprocessor on a 386 is a 387 (`x87_reset()` by the CPU's model,
2026-12-04): FSIN, FCOS, FSINCOS (through doubles, as the 287's functions;
from 2^63 on C2 and ST as it is), FPREM1 (the quotient to the nearest,
ties to even, the case |ST| above half of |ST(1)| included), FUCOM, FUCOMP,
FUCOMPP (IE for signalling NaNs only), affine infinity whatever IC says,
FSETPM nothing: the environment's layout goes by the CPU's mode (real and
V86 the real-mode one) and the operand size (14 or 28 bytes, FSAVE 94 or
108; the 28-byte layout's top halves FFFFh, as Bochs stores them), the
instruction and operand offsets 32 bits; CR0's ET from the coprocessor at
reset. `fpu387.S` checks them (the protected-mode layouts in a 32-bit
segment). FPREM's quotient bits had C1 and C3 the wrong way round (Intel:
C0 Q2, C3 Q1, C1 Q0) since the 8087: `fpu.S`'s quotient 3 (011) couldn't
tell, its quotient 5 does. Not done: the 387's IE on unnormals and
pseudo-NaNs (it refuses what the 287 normalizes), its clocks (the 287's).
QBasic's SIN, COS, ATN, SQR, EXP and LOG print right in DOS and in a DOS
box under 386 Enhanced Mode (`FPU=1` with `pcrun386.py`).

Time and addresses (2026-12-04). The clocks are Intel's 386DX table's,
the register and memory forms apart, MUL and IMUL's early out (by the
multiplier's top bit), the strings' start and rounds, I/O, interrupts
and segment loads by mode, Intel's +m on a transfer of control as 2 (the
next instruction's components); faults cost an INT's. The bus
(`x86_set_dram()`, `x86_set_slow()`): an access across the DX's
doubleword (the SX's word, and every doubleword) a transfer more, 2
clocks; page-mode DRAM, the board's (`pc.c`): no wait state in the DRAM
page used last (4 KB, the SX's 2 KB), ~100 ns in another (2 at 20 MHz, 3
at 33); a prefetch queue, 16 bytes: an instruction's code costs bus time
(4 bytes a transfer, the SX's 2; a page miss after data elsewhere), what
the instruction left of its clocks after its own transfers pays for it,
else it waits; a jump empties it. The ISA bus's video memory (A0000-BFFFF)
360 ns a 16-bit transfer. Read against TOPBENCH 0.40c (Trixter's,
github.com/MobyGamer/TOPBENCH, MIT; its DATABASE.INI has real machines'
times: `~/Development/pc-dl/topbench-2026-12-04/`, `TOPBENCH /i` on a copy
of `dos622-fresh.hdd` through mtools): the DX-20 scores 53 (real clones
46-60: Memory 320 µs against 326-393, effective addressing 156 against
140-155, opcodes 124 against 134-176, video 214 against 200-422), the
DX-33 73 (71-90), the SX-16 38 (21-35), SX-20 47 (39-45), SX-25 52
(46-47). Uniform wait states fit neither: 0 matched the block moves, but
straight code (its fetch and data in different pages) wanted 2, as
page-mode DRAM gives. The SingleStepTests' 386EX traces (a 16-bit bus,
no wait states, from an empty queue to a HLT that takes ~14) agree: `ssts
-m 386sx -t`, each opcode file's cycles less clocks, 14 for the short
ones, the median ~17 now (24.5 before). The 286 was 25-40% fast then
(TODO 2: its own queue since 2026-12-19, "The 286's time" below). The host takes 26% less time for a 20 MHz 386 than
before (fewer instructions a second, as the real one runs).
The addresses: the DX's bus is 32 bits (its mask FFFFFFFFh, A20 clearing
bit 20 of the physical address), past 16 MB nothing (FFh) but the top 64
KB of 4 GB, the BIOS at F0000h (its reset at FFFFFFF0h reaches it so;
until 2026-12-19 the ROM's copy at FF0000h, which also hid the last 64 KB
of 15 MB of extended memory: HIMEM refused it, "unreliable XMS memory at
00FF0004h"); the SX's 24 bits. INT 15h AH=87h takes the DX's bases' top
bytes. `bus386.S` checks both.
Memory past 16 MB (2026-12-21, for Windows 98): the 386DX's and 486s'
extended memory may go on (sdlpc's 486 and 386DX offer 31 and 63 MB),
the CPU's page table as long as it needs (`PC_PAGES_FOR()`, the core's
`x86_set_memory_pages()`; the 286's and 386SX's stay 15 MB). The BIOS
reports it through INT 15h AH=88h and CMOS 17h/30h (16-bit KB: 63 MB at
most), AX=E801h (KB to 16 MB, 64 KB blocks above) and E820h (the map:
conventional memory, the ROM at F0000h, the extended memory, the reset's
copy at the top of 4 GB). MS-DOS 6.22's MEM: 64,512 KB of XMS, HIMEM's
test passed; Windows 95: "64.0MB RAM". `bus386.S` tells memory at 16 MB +
600h (it reads back what was written there) from the open bus and the
SX's alias.

Its speed in sdlpc on the Pi 5 (2026-12-04, headless, the DX-33 with the
Video Seven, `pi.sh`'s trees): 100% everywhere tried, the emulation's
thread at 12% of a core for the benchmark floppy (5.4 million
instructions a second), 12-14% for TOPBENCH looping in DOS and 19-20% in
a DOS box under 386 Enhanced Mode (both ~6 million: V86 with paging, every
access through the TLB, half again an instruction), 19-20% for Windows 3.1
at 1024 x 768 x 256 idling (its own idle loop runs ~3 million a second
there) and with Flying Windows (the window's thread 13-24% for its 15-28
pictures a second). DOS at its prompt took 41% until the segment windows'
walk was bounded (the lessons): 12% now.

The BIOS's writes to its data area (keys, ticks, the cursor) go straight
to RAM: in V86 mode with paging `bios_trap()` writes a byte of page 0
again through the CPU, its D bit set as a real BIOS's writes set it.
Windows 3.1 keeps each DOS box's instanced data (the keyboard buffer's
pointers) and saves it at a switch only from a page written: a key the
BIOS put there was lost whenever nothing else had written page 0 (letters
typed into a DOS box gone, Enter not, by the run's timing).

## The 486 (TODO 6, sdlpc's)

The 386's engine (`../esp32emu/components/x86/x386.c`) with `c->i486`
(2026-12-19): the 486SX, DX and DX2 (`X86_80486SX`, `X86_80486`,
`X86_80486DX2`: the DX2 a DX at twice its bus's clock, with CPUID), sdlpc's
"486" machine (the SX-25, DX-33, DX2-66), on neither board
(`X86_HAS_386`). What the 486 adds: BSWAP (a 16-bit operand clears the
word: undefined, Bochs's way), XADD, CMPXCHG (the destination written back
when they differ), INVD and WBINVD (the cache's tags cleared), INVLPG,
CPUID on the DX2 (GenuineIntel, family 4, model 3, stepping 5, the FPU its
only feature), TR3-TR5 (read 0), CR0's NE (the FPU's errors as #MF at the
next instruction that waits for it, instead of IRQ 13), WP (the
supervisor's writes to read-only pages fault), AM with EFLAGS' AC (#AC(0)
for a misaligned word or doubleword at CPL 3: the segments lose their
windows while both are set, so the slow paths check it; the FPU's operands,
read a byte at a time, aren't), CD and NW (a reset leaves 60000010h: the
POST clears them, as a 486 BIOS turns its cache on), ET always set, PG
without PE or NW without CD #GP(0), EFLAGS' AC writable (ID too on the
DX2): how programs tell a 486 (and CPUID) from a 386. DX after reset:
0402h, the SX 0422h, the DX2 0435h. The 386's CR0 reads its reserved bits
as 1, bit 16 among them: the 486's bits count on a 486 only (WP first
didn't, and the 386's ring 0 writes to a read-only page faulted:
`paging.S` caught it).

Its time: Intel's i486 clocks at each instruction beside the 386's
(`CK(386, 486)`, a hit in the cache: most instructions 1-3 clocks, a base
with an index 1 more, each prefix 1, a taken jump 3, MUL and IMUL the
386's early out + 4, DIV and IDIV 16-43, the strings' rounds 3-8, I/O,
interrupts and segment loads by mode; the FPU's own table,
`fpu486_clocks()`), memory through an 8 KB cache's tags (4 ways of 128
sets of 16-byte lines, pseudo-LRU, physical addresses, written through,
no line for a write that misses): a read that misses waits for the bus
and its first transfer, the other three keep the bus busy (code waits for
one more); writes through a four-deep buffer, the CPU waiting only when
it's full; not cached: the ISA bus's video memory (A0000-BFFFF, its 360 ns
transfers) and everything while CD is set. `pc.c`'s board: a line's fill
3-2-2-2 bus clocks (~90 ns, then ~60), a write 3, at 25 or 33 MHz (the
DX2's core clocks twice); the host's `PC_CACHE` changes them. TOPBENCH
0.40c (as the 386's): the SX-25 scores 109 (the database's 76-98), the
DX-33 133 (its one desktop DX-33: 130; memory 142 us against 143, video
135 against 143, the CPU tests slower: addressing 45 against 31, opcodes
51 against 44, the 3D game 52 against 43), the DX2-66 186 (desktops
170-190; memory 82 against 82-90, the 3D game 33 against 32-37); the
386DX-33 73 as before.

Checked (2026-12-19): `i486.S` on the DX2, DX and SX; the 386's test
programs (`pm`, `pm32`, `paging`, `v86`, `fpu387`, `bus386`) on the 386
and the 486; SingleStepTests' 386 suite as before (24 of 1,758,699);
MS-DOS 6.22; Windows 3.1 in 386 Enhanced Mode on the 486 (Program Manager,
About with 10,690 KB free, a full-screen MS-DOS Prompt with MEM: 1,024 KB
of EMS), at 640 x 480 and with the Video Seven at 1024 x 768 x 256. On the
Pi 5 (sdlpc headless, `pi.sh`'s trees): 100% of real time, the
emulation's thread with TOPBENCH looping in DOS: the DX2-66 63-64% of a
core (17.8 million instructions a second), the DX-33 38%, the SX-25 30%
(the 386DX-33 14%, as before); the DX2 under 386 Enhanced Mode with
TOPBENCH in a DOS box 61%. Not yet: the window by hand, sound.

Windows for Workgroups 3.11 and DOOM (2026-12-19; TOSEC's 2012 IBM PC set
on the user's Drive, Development/Emulators/PC_XT_AT, the disks unpacked
into `~/Development/pc-dl/tosec-2026-12-19/`, not in git): WfW 3.11 set up
unattended (`SETUP /H:MY.SHH` from all 8 disks' files in a folder drive's
subfolder: the folder drive's root holds 512 entries, its 568 files didn't
fit) on a copy of `dos622-fresh.hdd` (`wfw311-installed.hdd`, CONFIG.SYS
and AUTOEXEC.BAT written by hand after: IFSHLP.SYS, C:\WINDOWS on the
path), runs in 386 Enhanced Mode on the DX2 (About: 19,805 KB free with 15
MB), its keyboard since the PIC's fix (the lessons); on the Pi 5 100%, the
emulation's thread 73% of a core at Program Manager (its idle loop traps
into the VMM). DOOM 1.1 (the registered version's DEICE pieces joined into
its LHA SFX, unpacked in DOS) runs under DOS/4GW: `doom -timedemo demo1`
1077 gametics in 1204 realtics on the DX2-66 (31.3 fps), 1719 on the
DX-33 (21.9), 5990 on the 386DX-33 (6.3). Against real 486s: DOOM 1.9's
shareware (id's, freely given; idgames' `doom19s.zip`, 7-Zip unpacks its
joined pieces) and the usual benchmark, `doom -timedemo demo3`, high
detail, screenblocks 9 (the Doom benchmark list at
complang.tuwien.ac.at/misc/doombench.html): the DX2-66 2744 realtics with
the Sound Blaster (27.2 fps; 2693 without), the DX-33 3898 (19.2), the
SX-25 5004 (14.9). The list's DX2-66s with VLB or PCI video took 2159-3023
(24.7-34.6 fps), with ISA video ~4000 (18.6); its SX-33 4240. So the
486's clocks stand (an address generation interlock isn't needed); the
Video Seven is a fast ISA card. In sdlpc on the Pi 5 the DX2's DOOM demo
runs at 100%, the emulation's thread 75-76% of a core, the window 11-12%
at ~60 pictures a second. The status line's instructions undercounted
where faults are frequent (a run that ended in one lost its count: WfW's
~800 a frame) until 2026-12-19 (`run_n`, x86.c's and x386.c's loops).

The debugger on the 386 and 486 (esp32emu's `emudbg_arch_x86_32`): EAX to
ESP, the six segment registers, EIP, EFLAGS (with `VIF`/`VIP` and `ID`),
CR0, CR2, CR3 and CR4 (read only),
32-bit linear addresses (CS:EIP through the segment's base; the memory
view through the page tables including 4 MB PSE pages, `x86_poke8()` too),
the disassembly in the
code segment's size (`x86_disassemble_code()`: the 386's, 486's and
Pentium's 0F instructions, SIB, 66h and 67h), the interrupts' handlers
through the IDT in protected mode and V86. Checked against Windows 3.1
(WIN386's ring 0 code at 0028:80005CC2 with paging, a DOS box in V86).

## The Pentium (TODO 10, sdlpc's)

`X86_PENTIUM` (`c->i586`, P54C signature `0x052C`, 2026-12-26/27) extends
`x386.c` for desktop `sdlpc` (`MACHINE_PENTIUM`: 75 / 100 / 120 MHz,
built-in FPU, Video Seven, 63 MB default RAM; stored as half-kHz in NVS
`u16` to keep settings compatible). Adds CPUID leaf 1 features `0x01BF`
(`FPU|VME|DE|PSE|TSC|MSR|MCE|CX8`), `RDTSC` (`0F 31`, `#GP(0)` in ring 3
when `CR4.TSD` is set), `WRMSR`/`RDMSR` (`0F 30`/`0F 32`, TSC `0x10` and
MC `0x00`/`0x01`), `CMPXCHG8B` (`0F C7 /1`, `LOCK`-able), `CR4.PSE` 4 MB
pages in `walk()` and `quiet_xlate()` (`emudbg` peek/poke), and
disassembler support in `x86_dis.c`.

Timing (`x386.c` and `pc.c`): write-back D-cache hits (no write-buffer
bus stall on cached writes), zero-penalty base+index AGU and prefix
decode, Pentium `REP` string clocks (1 clock/round `MOVS`/`STOS`),
10/11-clock `MUL`/`IMUL`, and faster cache bus (`60 ns` first, `30 ns`
burst). Single-issue (no U+V superscalar pairing). TOPBENCH 0.40c (DOS
6.22, Video Seven): Pentium 75 scores **263** (Memory 38 µs, MemEA 22,
Opcodes 26, Video 119, 3DGame 25; real P75 clones 169-223), Pentium 100
**292** (28 / 15 / 20 / 119 / 18), Pentium 120 **310** (25 / 14 / 17 /
118 / 16; real P120 ThinkPad 281, P133 clone 357); 486DX2-66 unchanged at
**186**.

Checked: `pentium.S` (17/17 OK), `vme.S`, `fpu387.S`, `paging.S`,
`pm32.S`, `v86.S`, `bus386.S` (all 0 BADs); Windows 98 SE and Windows NT
4.0 SP6a (4 MB PSE kernel pages, NE2000 DHCP, ATAPI CD-ROM); sdlemu's
`pc-pentium` smoke test on Pi 5 (`88.2 s`, 0 GCC 15 warnings). On Pi 5
(`sdlpc` headless, `BENCH.img`, 70 fps): 100% real time on all three
speeds — emulation thread 63% of a core at 75 MHz, 83% at 100 MHz, 94%
at 120 MHz.

## The Video Seven VGA (sdlpc's 386; the Tab5's AT since 2026-12-22)

The user's choice for the 386's Super VGA (2026-12-04): a Video Seven VGA
with 1 MB, whose drivers are on Windows 3.1's own disks (V7VGA.DRV: 640 x
480, 720 x 512, 800 x 600 and 1024 x 768 in 256 colours, V7VDD.386 for 386
Enhanced Mode; SUPERVGA.DRV's 800 x 600 x 16 finds it too). `pc_config_t.svga`
with `PC_VGA`; compiled where `PC_V7` (`video.h`: off the boards, as the
386), elsewhere a plain VGA. The host's `PC_VIDEO=v7`, sdlpc's Video row's
"Video 7" (the 386 machine's only, its default).

From its Technical Reference Manual (V7VGA, chip revisions 0-3, 1988;
bitsavers), and since 2026-12-22 the chip 7152h (SR8Fh 71h, SR8Eh 52h,
6F07h's BX: an HT208 rev C/D, VGADOC's VIDEO7.TXT, the VRAM II's) with the
board word 0208h at C000:0086 (a VRAM II's): Windows NT's V7VRAM.SYS picks
its register tables by the two, and the early V7VGA's (70xxh, what we said
till then) have none for 1024 x 768 x 256. V7VDD.386 still finds 6F07h's
BH 70h or more and CX 0, V7VGA.DRV its plain path (the HT216's are
7760h-7764h). The extension registers at sequencer
indexes 80h-FFh while SR6 holds EAh; four banks of 256 KB as the VGA's
planes (SRF6h: the CPU's write and read banks, the CRTC's, bit 6 its
counter across them, bit 7 the split screen's from bank 0); SRFCh bit 2
the extended 256-colour addressing (with chain-4: linear memory, the
address's bits 16-17 SRF9h bit 0 and the misc register's bit 5); the
latches at SRA0h-A3h; the foreground/background data path (SRFEh: solid
colours FAh/FBh by a pattern, or the dithered foreground latches ECh-EFh,
in place of set/reset's output); the split banks (SRE0h bit 7: A0000h's
32 KB at SRE8h's bank, A8000h's at SRE9h's: with chain-4 4 KB of linear
memory, so all 1 MB; without, bits 0-3 4 KB of each plane and bits 6-7 its
64 KB, bits 4-5 unused, as V7VRAM.SYS fills a VRAM II in planar mode;
VIDEO7.TXT's 1 KB units put A8000h's window over A0000h's. V7VGA.DRV
copies through them in chain-4 mode only); the hardware pointer
(SRA5h bit 7, SR94h and SRFFh bits 5-6 where its 32 AND then 32 XOR rows
are, SR9Ch-9Fh where it is: x in dots, a 256-colour pixel two; drawn as
the screen's value ANDed and XORed on its way to the DAC: Windows' mouse
pointer); CR1Fh (CR0Ch XOR EAh), SR83h (the attribute index, the
flip-flop in bit 7); 16 clocks (the misc register's two bits, SRA4h bit 4,
SRF8h bit 0: ours, `vga.c`'s `v7_clock`). Not acting: masked writes (VRAM
cards': ours is DRAM, 6F07h says so), the HT216's raster operations and
colour expansion (SRC8h-CFh: V7VGA.DRV uses them only on chips 7760h-7764h),
interlace, the pointer in text modes.

Its BIOS (`bios_vga.c`): INT 10h 6F00h ('V7'), 6F01h, 6F04h (the mode and
its size: SUPERVGA.DRV checks 62h with it), 6F05h (any mode; AH=00h takes
them too), 6F07h; modes 40h-45h (80 x 43, 132 x 25, 132 x 43, 80 x 60, 100
x 60, 132 x 28 text), 60h-62h and 65h (752 x 410, 720 x 540, 800 x 600,
1024 x 768 in 16 colours), 66h-6Ah (640 x 400, 640 x 480, 720 x 540, 800 x
600, 1024 x 768 in 256), each with the extension registers its manual's
tables give; the CRTC's values worked out from VESA's timings (the scanned
tables weren't readable), 1024 x 768 x 256 inside the VGA's 8-bit
horizontal registers at 100 MHz (a short blank; real chips added overflow
bits). VESA 1.2 on top: 4F00h-4F07h, modes 100h-105h and 108h-10Ah, one
64 KB window, its function in the ROM (4F05h through INT 10h). A mode set
clears the 1 MB (in V86 mode bank by bank through the log, as the CPU
would); standard modes set the extension registers back to 0; every mode
set turns the split banks, the hardware pointer and the
foreground/background path off (SRE0h, E8h, E9h, A5h, FEh: NT went back to
mode 12h after its 1024 x 768 test with them on, its planar writes through
the banks and the pointer a black square). After the card's own modes
(60h and up) the extensions stay open (SR6): V7VRAM.SYS writes its 1024 x
768 registers after 6F05h without opening them; after the VGA's own modes
they are shut again if they were before.

Checked (2026-12-04, host): `v7.S` (below), Windows 3.1 on the 386 (a copy
of `win31-386.hdd` with V7VGA.DRV, V7VDD.386 and V7VGA.3GR copied in by
mtools and SYSTEM.INI as Setup's "Video 7 1Mb, 1024x768 256 colors (Small
fonts)" writes it: `display.drv=v7vga.drv`, `386grabber=v7vga.3gr`,
`[386Enh] display=v7vdd.386`, `[v7vga.drv] WidthXHeight=1024x768`,
`FontSize=small`): Program Manager in 386 Enhanced Mode at all four sizes
and in Standard Mode at 1024 x 768, the pointer followed to the corner, a
full-screen DOS box (DIR) and back; SUPERVGA.DRV at 800 x 600 x 16; sdlpc
headless (`SDL_VIDEO_DRIVER=offscreen`, the console's `s`). The disk:
`~/Development/pc-dl/win31-2026-12-03/win31-v7.hdd`.

On the Tab5 (2026-12-22, TODO 5, the user's request for 800 x 600 on the
boards): `PC_V7` there too (`video.h`, `CONFIG_IDF_TARGET_ESP32P4`), the
AT's Video row a fifth button, "Video 7" (`settings.h`'s `VIDEO_V7`,
`HAS_V7`; a saved Video 7 on another machine or board falls back to the
VGA); not the MaTouch (8 MB of PSRAM: the card's 1 MB and three picture
copies of it take 4 MB, which stay allocated after going back to the VGA
until the board restarts). V7VGA.DRV needs a 386, so on the 286 it's
Windows 3.1's SUPERVGA.DRV, which runs in Standard Mode (found on the host
first: 12 MHz, `PC_VIDEO=v7`): 800 x 600 x 16 in the card's mode 62h.
SUPERVGA.DRV isn't on `WIN31.hdd` (Setup copies only the chosen driver):
expanded from `SUPERVGA.DR_` on Windows 3.1's Disk 2 (TOSEC's set; an SZDD
file: a few lines of Python, the LZSS window of spaces at 4080) into a
copy of it with SYSTEM.INI's `display.drv=supervga.drv` (and its
description "Super VGA (800x600, 16 colors)"): `WIN31SVGA.hdd` on the
Tab5's card. Checked there: Program Manager, the Window menu, Solitaire,
Exit Windows; the panel shows 960 x 720, centred; 3613 KB free as with
the VGA; 90% of real time before the queue's rewrite the same day (core 1
100%; read in Windows' first minute as the VGA's 92-95% then, which
settled is 100%: "The 286's time"; not measured again);
PSRAM 10.4 -> 6.2 MB free.

## The CD-ROM (sdlpc's, 2026-12-21)

`atapi.c`, compiled off the boards only (`ESP_PLATFORM`: not in the
component's sources; `pc.c`'s calls are inside `#ifndef`): an ATAPI CD-ROM
drive on the AT's secondary IDE channel (master; 170h-177h, 376h, IRQ 15),
reading a data CD's ISO image (`pc_cd_insert()`, the size a multiple of
2048 bytes; on Windows, where `long` is 32 bits, images up to 2 GB). On
the 386 and 486 (`pc_config_t.cdrom`, sdlpc's and the host's, since
2026-12-22: the user's request) the drive is there from power-on, empty
(NOT READY) till a disc goes in; on the 286's AT it appears when the first
image goes in and stays, empty, after an eject until the program ends.
The host's `PC_CD=<file.iso>`, `PC_INSERT`'s drive 4; sdlpc's fifth drive,
"CD-ROM" (`.iso` files in the Disks list).

- **The device**: the ATAPI signature (14h EBh) after a reset, DEVICE
  RESET, EXECUTE DIAGNOSTIC and an aborted IDENTIFY DEVICE; IDENTIFY PACKET
  DEVICE (removable CD-ROM, 12-byte packets, LBA, no DMA, "SDLPC ATAPI
  CD-ROM" 1.00); PACKET with the host's byte count limit (one DRQ block of
  at most that, one sector a block, the interrupt reason in the sector
  count register). PIO only.
- **The packets**: TEST UNIT READY, REQUEST SENSE, INQUIRY, START STOP
  UNIT (the tray), PREVENT/ALLOW, READ CAPACITY, READ(10) and READ(12),
  SEEK(10), READ TOC (one data track and the lead-out, LBA or MSF, formats
  0 and 1), READ SUB-CHANNEL (no audio: MSCDEX polls it, and UDVD2 reset
  the drive after each ILLEGAL REQUEST), MODE SENSE(10) of the capabilities
  page (2Ah). A disc going in is a UNIT ATTENTION (6/28h) on the next
  command; an empty tray NOT READY (2/3Ah); anything else ILLEGAL REQUEST
  (5/20h). An eject gives no UNIT ATTENTION (SFF-8020i's drives: the medium
  goes NOT READY; with one NT 4.0's CDFS answered "The parameter is
  incorrect" for the empty drive from then on). A disc changed for another
  leaves the drive empty for 4.5 s of the machine's time first, as a change
  by hand would: NT 4.0 polls an idle drive every ~4 s with TEST UNIT READY,
  and when its poll sees the drive empty it lets the old volume go and
  mounts the new one as in an empty drive; found by a program's request
  instead, the change said "The volume for a file has been externally
  altered" or "The wrong diskette is in the drive".
- **Checked** (host and sdlpc, the 486 DX2-66): MS-DOS 6.22 with UDVD2
  and SHSUCDX (the drive found on the secondary channel, files copied off
  the ISO byte for byte), Windows 95's DOS mode with UDVD2 and MSCDEX (DIR,
  COPY of a 34 KB file identical, discs changed and ejected: the new
  volume, then "Not ready reading drive D"), Windows 95's desktop through
  MSCDEX (Explorer's "W95setup (D:)", Notepad opening a file on it, a disc
  changed while it runs). Windows 95's own driver: Add New Hardware finds
  a second "Standard IDE/ESDI Hard Disk Controller" (170h, IRQ 15), and
  after the restart ESDI_506 drives the CD (the CDROM class in Device
  Manager, D: without DOS drivers, no compatibility mode).
- **Windows 95 OSR 2.5 set up from its CD** (2026-12-21): archive.org's
  Win95AllinOneIso `Win95OSR25.iso` (MD5 8542b6ed...; in
  `~/Development/pc-dl/win95osr25-2026-12-21/` with the DOS drivers, not in
  git), `D:\WIN95\SETUP` from MS-DOS 6.22 with UDVD2 and SHSUCDX on the
  DX2-66: Setup's detection (CD-ROM Drive ticked) installs the secondary
  controller itself, IE 4's Active Setup copies from the CD after the
  first restart (~10 minutes in warp, 3.2 times real time), the Video Seven
  detected (1024 x 768 x 256 chosen after). System Properties: 4.00.950 C,
  IE 4.0 4.72.2106.8. `WIN95OSR25.hdd` in `~/sdlemu/pc`.
- **The drive from power-on** (2026-12-22, sdlpc's 386 and 486 with the
  user's disks): NT 4.0 and NT 3.51 start without "At least one service or
  driver failed" (ATAPI.SYS had no drive before), `dir d:` says "The device
  is not ready.", a disc put in reads at once, discs changed and ejected;
  NT 3.51 asks "There is no disk in the drive" (Abort, Retry, Ignore) for a
  drive whose disc went out, and Retry reads one put in meanwhile. Windows
  98 (its own driver: Device Manager's "SDLPC ATAPI CD-ROM", not in MS-DOS
  compatibility mode; Setup left UDVD2 and SHSUCDX in CONFIG.SYS and
  AUTOEXEC.BAT, which load now too) and Windows 95 OSR 2.5: "Not ready
  reading drive D" in a DOS box when empty, discs put in, changed (Retry)
  and ejected. An access within the 4.5 s after a change gets the empty
  drive's answer: NT 4.0's "The parameter is incorrect", Windows 9x's "Not
  ready" (Retry then reads the new disc). sdlemu's `pc-nt4` and `pc-nt351`
  start with the drive empty and put the CD in afterwards.
- **Not done**: audio tracks (CUE/BIN), DMA, a slave on the channel, the
  boards (no IDE CD-ROM on a 286; the PSRAM would hold no image anyway).

## The NE2000 (sdlpc's, 2026-12-21)

`ne2000.c`, off the boards as the CD-ROM: a 16-bit NE2000, the DP8390 with
16 KB of buffer at 4000h-7FFFh, at I/O 300h-31Fh and IRQ 3 (the AT, 386
and 486; present while `pc_config_t.net_send` is set). 300h-30Fh the
DP8390's registers in its three pages, 310h-317h the data port (remote
DMA; the address PROM at 0000h-001Fh with each byte twice and "WW" at 1Ch,
as NE2000s have it), 318h-31Fh the reset port. Transmits and remote DMA
finish at once (ISR's PTX, RDC; a remote DMA command with no bytes to move
too, which NT 3.51's Setup counts on: "Windows NT 3.51"); frames come into the ring between PSTART
and PSTOP behind the 4-byte header (status, next page, length; padded to
60 bytes), filtered by the station address, broadcast, the multicast hash
(the CRC's top 6 bits into MAR) and promiscuous mode; a full ring keeps
the frame on the host's side (`pc_net_receive()` 0) instead of OVW;
internal loopback (TCR) brings a frame back. In word mode (DCR's WTS)
every access to the data port is a 16-bit transfer, a byte IN its low
byte: Crynwr's packet driver reads the PROM so, a byte from every other
address (its MAC came out doubled before). The station address
02:00:4E:45:00:01 (locally administered).

The host's `PC_NET=1` and sdlpc's Network row put it on esp32emu's usernet:
192.0.2.0/24, the gateway .2 this computer, DNS .3, the PC .15 by DHCP
(usernet's own since the same day). Checked (the DX2-66): MS-DOS with
Crynwr's NE2000.COM (FreeDOS 1.3's `net/crynwr`, `NE2000 0x60 3 0x300`)
and mTCP (`net/mtcp`; both in `~/Development/pc-dl/net-2026-12-21/`, not in
git): DHCP, PING to the gateway (3 of 3), HTGET of a 200 KB file from this
computer (python's http.server on 127.0.0.1, 192.0.2.2 to the PC)
byte for byte, 396 frames in and 90 out, host and sdlpc. Windows 95 OSR
2.5: Add New Hardware finds "NE2000 Compatible", the drivers from its CD,
TCP/IP added (DHCP: winipcfg's 192.0.2.15, gateway 192.0.2.2), Internet
Explorer 4 loads a page from this computer. `WIN95NET.hdd` (Windows Logon
as the primary logon: no logon box), sdlemu's `pc-win95-net`.
Not done: the boards (their AT has a 286 and the lwIP side; the card
isn't in their sources), an NE1000 for the XT, a choice of port and IRQ.

## Windows 95's own disk driver (2026-12-21)

Windows 95 (RTM and OSR 2.5) ran C: in MS-DOS compatibility mode: IOS.LOG
"Unit number 02 going through real mode drivers", Device Manager's primary
IDE controller Code 10, System Properties' Performance "Some drives are
using MS-DOS compatibility mode" and compatibility-mode paging. Three faults,
found by tracing ESDI_506.PDR (a copy of `host_main.c` with a hook printing
32-bit instructions from a given linear address, e.g. its IN of 1F5h at
C0FFE43Ch, and disassembling its code from memory; ESDI_506 loads at
C0FFxxxx, the same every boot):
- `hdc.c`'s IDENTIFY started itself again after its data was read (another
  interrupt and DRQ).
- **CMOS said no hard disk.** `pc_init()` resets (and so fills the CMOS)
  before the images are inserted, so register 12h read 0 at every cold start
  on the host, sdlpc and the boards (POST builds INT 41h's tables later, so
  DOS never noticed). ESDI_506 asks the CMOS whether a unit is a BIOS disk;
  with 0 it probed the master as a non-BIOS device, which keeps only ATAPI
  ones (or drives its table flags 0800h), freed it, and gave the controller
  back with no drives: Code 10. The POST sets 12h, 19h and 1Ah again now
  (`rtc_hard_disks()` from `bios_disk_init()`).
- **The BIOS never touched the controller.** IOS then reads a sector through
  the BIOS in V86 mode while ESDI_506 traps 1F0h-1F7h, and keeps the BIOS's
  drive in real mode unless the BIOS writes a task file register ("ESDI trap
  handler not called"; its handler marks the controller on a byte OUT to
  1F0h-1F8h and keeps the values). The AT's INT 13h stub writes 1F2h-1F6h
  from AL, CX and DX for hard disk requests (8088 code), as a real BIOS does
  before its command; it writes no command, and the service reads the image
  as before.

Now IOS.LOG is gone (Windows deletes it when every drive is in protected
mode), Performance says "File System: 32-bit, Virtual Memory: 32-bit, Your
system is configured for optimal performance", and ESDI_506 reads and writes
through `hdc.c` (READ, WRITE, INITIALIZE DRIVE PARAMETERS). Checked: 242
files (15.9 MB) of C:\WINDOWS\SYSTEM copied in a DOS box, Windows shut down,
every copy identical on the host (mtools) and `fsck_msdos` clean; `hdc` on
the 286 and 486, OS/2 1.1 to Presentation Manager, sdlpc's PC smoke tests
(DOS, Windows 3.0-WfW 3.11, Windows 95 RTM with the CD and OSR 2.5).

## Windows 98 SE (sdlpc's 486, 2026-12-21)

Set up from archive.org's `windows-98-se_202109` ISO (MD5 7c32b76e...; in
`~/Development/pc-dl/win98se-2026-12-21/`, not in git) on the DX2-66 with
63 MB and the Video Seven: a blank 504 MB disk with MS-DOS 6.22, UDVD2 and
SHSUCDX, then `D:\WIN98\SETUP /NM` (Setup said the DX2-66 was under its 66
MHz; `/NM` skips that check; since 2026-12-22 not needed: below). Three
things stood in the way: the PIC's alias at 22h/23h (Setup took no key),
FAT16 above 256 MB (`pc_hd_create()` kept 4 KB clusters there, too many
for FAT16; now MS-DOS FORMAT's: 2 KB to 128 MB, 4 KB to 256, 8 KB to 512;
`fsck_msdos` clean at 32, 64, 128, 256 and 504 MB), and the vector table
POST left behind (every restart hung; both in the lessons). Running: the
desktop at 1024 x 768 x 256 (Display Properties finds "Video Seven
VRAM/VRAM II/1024i"), the NE2000 as "Novell 2000 Adapter" (winipcfg:
192.0.2.15 by DHCP, gateway 192.0.2.2; PING of the gateway 4 of 4 in a DOS
box), Start-menu Restart and Shut Down ("It's now safe to turn off your
computer"). `WIN98.hdd` in `~/sdlemu/pc` (Network on), sdlemu's
`pc-win98` smoke test (Microsoft Networking's logon, winipcfg's NE2000).
Not yet: Internet Explorer against a page, sound.

**A: and B: in MS-DOS compatibility mode** (2026-12-22, the user's
request; Windows 95 OSR 2.5's older HSFLOP had them in protected mode all
along): Performance "Drive A/B is using MS-DOS compatibility mode file
system", IOS.LOG "Unit number 00/01 going through real mode drivers",
HSFLOP.PDR loaded and inited (BOOTLOG.TXT through the startup menu's
Logged: hold Ctrl from power-on; MSDOS.SYS's BootLog=1 wrote none) but no
floppy under Disk drives. Found by disassembling HSFLOP.PDR (4.10.2222;
an LE loader applying its fixups, `CD 20` VxDCalls named) and tracing it
in a copy of `host_main.c` (its trap handler found by its bytes, then its
globals printed at its decision points). HSFLOP learns which BIOS unit is
which of its drives from IOS's probe: AH=03 (one sector at 0/0/1) to the
INT 13h vector for each unit in V86 mode while it traps 3F2h; its handler
takes a digital output register write with a motor bit (`test al, F0h`) as
the drive's, keeps it, puts SS:SP back and IRETs, so nothing is written;
other writes it does itself. Our BIOS wrote no port for a diskette
request, and its first boot cached "no unit has a drive" in the registry
(`HKLM\Config\0001\Enum\ROOT\*PNP0700\0000`: `cdrvs`, `cIOSFlop`,
`DRV1`; with them it skips its own detection, takes the IOS units over as
drives of unknown motor, FFh, and one probe matched both). Now, as IBM's
AT BIOS: INT 13h is the fixed disks' service, sending a diskette request
(DL below 80h) on through INT 40h (F000:EC59, the diskette service;
HSFLOP hooks INT 40h, the XTIDE Universal BIOS's sources say so too) with
RETF 2; INT 40h turns the drive's motor on for a read, write, verify or
format of A: or B: (3F2h: 0Ch, the drive, its motor bit; nothing for a
drive that isn't there), 40:3Fh and 40:40h kept, INT 08h turning the
motors off 2 s on by OUT (CF from the tick); POST leaves the controller
out of reset (DOR 0Ch), its four ready-change interrupts sensed, SPECIFY
DFh 02h. With the cache deleted (regedit) and a restart: "File System:
32-bit ... configured for optimal performance"; in a DOS box DIR, TYPE and
COPY on A: (the copy byte for byte on the host, `fsck_msdos` clean on
both images), disks changed while it runs. `WIN98.hdd` is that disk now
(`WIN98-before-floppy.hdd` the one before). A Windows 98 set up afresh
caches the right table at its first boot.

**Setup's 66 MHz check** (2026-12-22): `W98SETUP.BIN` (in `win98\` on the
CD) times 4,000 rounds of five `IDIV EBX` and a `LOOP` against PIT channel
2 (gated through port 61h, mode 0), ten times, less ten empty runs, and
divides the clocks it expects a round by the microseconds: (5 x IDIV +
LOOP) x 4,000 / us. Its clocks by CPU class: 46 and 7 for anything not a
Cyrix (237 a round; ours takes 222: 70 MHz), but 40 and 8 for a class it
reads from a Cyrix's DIR0 (22h/23h, C0h-C3h). Whether it's a Cyrix it asks
by the 5/2 test (`xor ax,ax`, `sahf`, `mov ax,5`, `mov bl,2`, `div bl`,
`lahf`, AH 2: the flags untouched), and our DIV left them untouched: DIR0
read FFh (no such ports on our 486) and FFh is its class 1, 208 clocks a
round, 66 x 208 / 222 = 62 MHz, "Windows 98 requires a computer with a
66MHz or faster processor" (the same message on the build before, on the
same fresh disk). DIV now leaves the 386EX's flags (esp32emu's CLAUDE.md,
the x86 entry): Setup went on into its wizard without `/NM`. Found by
the message's string in W98SETUP.BIN (the PRECOPY cabinets are LZX,
multivolume: 7-Zip reads them), its port 61h/42h code, and the
SingleStepTests' 386EX DIV files fitted by a script.

## Windows NT 4.0 (sdlpc's 486, 2026-12-22)

Set up from archive.org's `win-nt-4-en-sp-6.-nt-4-alive` ISO (NT 4.0
Workstation with SP6a slipstreamed; MD5 b298909c...; in
`~/Development/pc-dl/winnt4-2026-12-21/`, not in git) on the DX2-66 with
640 KB + 31 MB and the VGA: a blank 504 MB disk with MS-DOS 6.22 and its
CD driver, `D:\I386\WINNT /B` (the source typed as `d:\i386`), its text
mode, then the GUI part. The slipstream asks no product key; it reports
`oleaccrc.dll` not copied correctly (the file is the ISO's own, byte for
byte: Esc skips it). No emulator change was needed for the install, the
CD (NT's own ATAPI driver), Restart or Shut Down. winver: 4.0 build 1381,
Service Pack 6a.

The Video Seven (Display Type: "Video 7 VRAM II", V7VRAM.SYS with VGA.DLL
and VGA256.DLL, 1 MB) needed four changes, each found by watching what
the driver did (INT 10h's calls, then the extension registers it wrote and
where its writes landed): the chip and board word (its tables), the
extensions left open after the card's modes, the split banks' planar
units, and the mode set's reset (all in the section above). Now 1024 x
768 x 256: the Settings tab's test bitmap whole (the 640 x 480, 800 x 600
and 1024 x 768 frames, arrows on every edge), the desktop after a
restart, the pointer in hardware following the mouse.

The NE2000: Control Panel's Network, "Novell NE2000 Compatible Adapter"
from the list (IRQ 3, 300h: its defaults), TCP/IP by DHCP, the files from
`D:\I386`; after the restart no service failed, `ipconfig /all` 192.0.2.15,
gateway 192.0.2.2, DNS 192.0.2.3, `ping` of the gateway 4 of 4.

NT takes Ctrl+Alt+Del only held: the console's `K 1d 1`, `K 38 1`,
`K e053 1`, a moment, then the three ups (quick `k` taps were missed). On
a Mac's keyboard Control+Option+Fn+Delete (Delete alone is Backspace).

`WINNT4.hdd` in `~/sdlemu/pc` (Video 7, Network on; `WINNT4-vga.hdd` the
earlier one with the VGA driver), sdlemu's `pc-nt4` smoke test (logged
on at 1024 x 768 x 256, ipconfig's DHCP address, then a CD put into the
empty drive and listed). Not yet: Internet Explorer against a page.

## Windows NT 3.51 (sdlpc's 386DX-33, 2026-12-22)

The user's target (TODO 9): NT 3.51 Workstation from archive.org's
`ntwks-351_202210` (`NTWKS351.ISO`, MD5 ec2a92d0...) and Service Pack 5
from `sp-5-351-a` (`SP5_351I.EXE`, MD5 e1e894c1...), both read-only in
`~/Development/pc-dl/winnt351-2026-12-22/` (not in git), on the 386DX-33
with 640 KB + 31 MB, the VGA, an IDE disk and the CD; the NE2000 too, as
the other Windows have it (the user's wish). As NT 4.0: a blank 504 MB disk
with MS-DOS 6.22 and its CD driver, `D:\I386\WINNT /B /S:D:\I386`, its
text mode (FAT kept, `C:\WINNT35`), the GUI part (no product key asked;
Setup finds the NE2000 at IRQ 3 and 300h by itself, TCP/IP by DHCP:
192.0.2.15 during Setup already).

One emulator change: **WINNT.EXE stopped at once**, "Setup has determined
that your 80386 CPU is an old revision on which Windows NT cannot run ...
B0 or B1 stepping". NT tells the steppings by the 32-bit multiply bug, by
IBTS/XBTS (0F A6/A7, #UD from the B1 on: ours already) and by single-step
through `REP MOVSB` with CX 2: the D1 and later (and the 486) trap after
each round, IP still on the instruction, the B1 and earlier every second
round. The 386 core ran a whole REP and trapped once after it (as a B1
would, near enough): now TF ends the run after each round
(`string_op()`, `x386.c`), as an interrupt due does. winver after SP5:
"Processor: 80386-D1". `host/tests/trace.S` checks REP MOVSB, ES: REP
MOVSW (IP back on the prefix), REPE CMPSB ending on a mismatch and REP
STOSB with CX 0: 0 BADs on the 386 and 486, 11 without the change. The
286 traps each round too since the same day (x86.c's `string_op()`, and
no bulk move under TF): `trace.S` 0 BADs there, 11 before; the 8088 and
8086 still run a REP whole under TF.

SP5: `SP5_351I.EXE` (a PKZIP self-extractor) copied onto C: by mtools with
NT shut down; it must be unpacked with `-d` (its NTAS and WINNT folders:
flat, it asks to overwrite OEMNADAP.INF and UPDATE.EXE then can't find
`WINNT\OEMNADAP.INF`), then `UPDATE.EXE`, Restart. winver: "Version 3.51
(Build 1057: Service Pack 5)", 32,184 KB. After it: ipconfig 192.0.2.15,
gateway 192.0.2.2, DNS 192.0.2.3; `ping` of the gateway 4 of 4; Shutdown
("It is now safe to turn off your computer"). Logon: Ctrl+Alt+Del held (as
NT 4.0), Administrator with no password.

Setup's NE2000 page said "The current netcard parameters are not
verifiably correct ... Use them anyway?" (OK: the driver works) till the
same day's fix. MSNCDET's NE2000 verify (its family 5's at 76E03A6B)
checks the ports, sets an interrupt trap on the IRQ through NETDTECT.SYS,
clears the remote byte count, unmasks every interrupt (IMR FFh), writes
22h to the command register (start, abort/complete remote DMA) and asks
the trap what came: 0 nothing, 1 one interrupt, 2 several, 3 the IRQ not
free; only 1 and 2 verify it. A real DP8390 completes a remote DMA with no
bytes left at once (ISR's RDC, an interrupt); ours set RDC only after a
transfer's last byte, so nothing came. Now that command sets RDC
(`ne2000.c`'s `command()`; Linux's ne.c acknowledges RDC after the same
write). Checked: Setup's GUI part run again from a copy of the disk after
its text mode, the NE2000 page (IRQ 3, 300h) went on to "Setup is
installing the network card..." and the protocols, no message.

Components added afterwards (the user's request, the same day; the CD is
D: through NT's own ATAPI.SYS, the source `D:\I386`): Express Setup had
put in all five optional groups (Windows NT Setup > Options > Add/Remove
Windows Components). Control Panel > Drivers > Add: "Creative Labs Sound
Blaster 1.X, Pro, 16" (it finds "Sound Blaster 1.X and 2.0" at 220h, IRQ
7) and "MIDI Synthesizer" ("Cannot load the MIDI Synthesizer driver"
before the restart, fine after it). Control Panel > Network > Add
Software > TCP/IP's options: SNMP Service, TCP/IP Network Printing
Support, FTP Server Service (home C:\, no anonymous logins), Simple
TCP/IP Services. Then SP5 again (`C:\SP5D\UPDATE.EXE`) and a restart:
`net start` lists FTP Server, SNMP Service and Simple TCP/IP Services;
Media Player plays CHIMES.WAV through the Sound Blaster (21,739 Hz,
auto-init) and CANYON.MID on the OPL2 (2-4 of its 9 channels, rhythm
mode).

The Video Seven (the user's request, the same day; sdlpc's Video row to
"Video 7", NT's VGA driver runs on it meanwhile): Control Panel > Display
> Change Display Type > Change, "Video Seven VRAM II" from `D:\I386`
(V7VRAM.SYS, as NT 4.0's; SP5 has no newer one), a restart, "Invalid
Display Settings" and then List All Modes: 640 x 480, 800 x 600 and 1024 x
768 in 16 and 256 colours. 1024 x 768 x 256's Test bitmap whole (the
three frames, the gradients and line patterns, arrows on every edge; BIOS
mode 6Ah), then the desktop at it after a restart, the pointer in
hardware following the mouse. No emulator change: NT 4.0's four Video
Seven fixes cover NT 3.51's driver.

`WINNT351.hdd` in `~/sdlemu/pc` (Machine 386, Video 7, 640 KB + 31 MB,
Network on; `C:\SP5D` kept for reapplying SP5 after adding components;
`WINNT351-vga.hdd` the one before, with the VGA driver), sdlemu's
`pc-nt351` smoke test (as `pc-nt4`, on the 386).

## Testing

- **Host build**: `make -C components/ibmpc/host`, then `build/pc_host
  [frames] [out.ppm]` with `PC_FLOPPY_A/B`, `PC_HD`, `PC_HD2`,
  `PC_VIDEO=cga|herc|ega|vga|v7` (`v7` the Video Seven), `PC_MACHINE=at` (`PC_MHZ`, `PC_EXT`),
  `PC_CPU=8086` (`386`, `386sx` with `PC_MACHINE=at`), `PC_DRAM=<page
  bits>:<hit>:<miss>` (the 386's memory, for calibrating), `PC_RAM`, `PC_BIOS=<rom>`, `PC_TYPE="<frame>:<text>;..."`
  (`;` separates entries; `$'\x1b'` types ESC), `PC_MOUSE="<frame>:dx,dy,b;..."`,
  `PC_SHOTS="<frame>,..."`, `PC_NEW_HD=<path>:<MB>`,
  `PC_NEW_FLOPPY=<path>:<KB>`, `PC_TRACE=<seg>:<off>[:n]`,
  `PC_TRACE_ALL=<frame>`, `PC_LOG13` (INT 13h calls, the disk controller's
  commands), `PC_WAV=<file>`, `PC_MIDI=<file>` (the Sound Blaster's MIDI
  bytes), `PC_DEBUG=<port>`, `PC_KEYS="<frame>:<hex>[:<frames>];..."`
  (a key held), `PC_FPU` (the coprocessor), `PC_PRINTER=<file>`,
  `PC_DUMP_RAM=<file>` (the PC's memory at the end: 1 MB, then the
  extended; the 286's GDT, IDT, LDT and TR registers in `<file>.cpu`),
  `PC_DUMP_VGA=<file>` (the EGA's or VGA's registers, `vga_regs_t`, then its
  memory: 256 KB, the Video Seven's 1 MB, the planes interleaved),
  `PC_DUMP_HD=<file>` (C:'s sectors, e.g. a folder's, then stop: check them
  with `fsck_msdos -n` on the partition). `PC_HD` takes a folder too. Runs
  ~200x real time.
- **Test programs** (`components/ibmpc/host/tests/*.S`, `tools/mkboot.sh
  IN.S OUT.img` makes a boot floppy; each line prints OK or BAD): `fdc`,
  `queue`, `herc`, `cgasplit`, `vga` and `ega` (a key between stages),
  `pm` (protected mode, ends back in real mode through a triple fault),
  `pm32` (the 386's 32-bit protected mode, `PC_CPU=386`: flat 4 GB segments,
  386 gates and TSSs, the I/O bitmap, ring 3, real mode with an "unreal" FS),
  `paging` (the 386's paging: a moved page, A and D, #PF's error codes and
  CR2 at ring 0 and 3, CR3 loaded again), `v86` (V86 mode under a paging
  monitor: IOPL 0's faults, the bitmap, INT 3's frame, #PF with U),
  `pm89` (INT 15h AH=89h), `cursor` (the VGA BIOS's cursor emulation:
  shapes set through AH=01h, the CRTC read back; the VGA only, the EGA's
  cursor registers being write-only), `hdc` (needs a hard disk), `mouse` (with
  `PC_MOUSE`), `sound` (AdLib timer and note, the DSP's reset, version,
  DMA blocks and IRQs; DSP 2.01's rules: a masked channel's wait, single
  after auto-init, high-speed blocks and their reset, MIDI UART mode,
  ADPCM blocks; with `PC_WAV` and `PC_MIDI`: F8 E1 90 3C 7F; 1100 frames), `fpu` (with `PC_FPU`: 28 checks on
  the AT's 287, the XT's 8087 or the 386's 387, ending with the control word and the BAD
  count), `fpu387` (`PC_CPU=386 PC_FPU=1`: the 387's own, 39 checks, the BAD
  count last: the first lines scroll off), `bus386` (`PC_CPU=386` or
  `386sx`: the first line says which bus it found; FFFFFFF0h and the top
  of 4 GB the BIOS, 16 MB + 600h the bus or 600h again, A20 on the
  physical address through a page), `i486` (`PC_CPU=486dx2 PC_FPU=1`, or `486`,
  `486sx`: EFLAGS' AC and ID, CR0's rules, BSWAP, XADD, CMPXCHG, CPUID or
  its #UD without ID, INVLPG against the TLB, WP, INVD and WBINVD, #MF
  with NE (the FPU's: BAD on the SX), the alignment check at ring 3), `v7` (`PC_VIDEO=v7 PC_CPU=386`, a key
  between parts: 6F00h, 6F07h, SR6, SR8Eh, CR1Fh, the latches, VESA 4F00h
  and 4F01h; 640 x 480 x 256 filled bank by bank, split read and write
  banks; VESA 105h through twelve windows with INT 10h's diagonal; 800 x 600
  x 16; VESA 104h (1024 x 768 x 16, its lines past 512 through window 1);
  the values in 132 x 25 text, the BADs in mode 3: 19 checks, `PC_MHZ=33`
  for the pictures complete at the keys), `trace` (the AT's 286,
  `PC_CPU=386` or a 486: TF through REP MOVSB, ES: REP MOVSW, REPE CMPSB
  and REP STOSB with CX 0, a trap each round with CX and IP). They run on the
  boards too (upload, insert, `r`; not `v7`).
- **Disk images of files**: `node pcfiles.js` through a small wrapper
  (walk a folder into `{path, data, date}`, `pack()`) makes the web page's
  images on the host; `fsck_msdos -n` checks them (the partition, from
  sector 63, for hard disks).
- **Games**: `tools/fatmk.py` makes a boot floppy of FreeDOS's kernel and
  the game's files (FreeDOS without a CONFIG.SYS leaves ~506 KB: Keen 1
  needs more, so `SHELL=A:\KEEN1.EXE` starts it with no FreeCOM resident;
  `--no-shell` leaves COMMAND.COM out, `--2880` makes a 2.88 MB floppy for
  Wolfenstein 3D's 1.4 MB). Shareware from archive.org: Commander Keen 1
  and 4 (EGA scrolling; Keen 4's AdLib music plays in the game, its title
  and menus are silent), Wolfenstein 3D 1.4 (VGA, AdLib music, Sound
  Blaster effects: its menus need the arrows after the intro, and five Ups
  reach "New Game" because the greyed "Save Game" is skipped), Duke Nukem
  1 v2.0 (EGA). OpenGEM (FreeDOS's repository) with CTMOUSE on a packed
  hard disk image (it wants C:\ as its root): its desktop in VGA 640 x
  480, menus under the mouse.
- **XMS on the AT**: FreeDOS's FDXMS286 (repository `base/fdxms286.zip`,
  GPL) with `DOS=HIGH`: the kernel in the HMA, its XMSTEST allocating,
  filling, verifying and moving blocks through INT 15h AH=87h, MEM showing
  1,024 KB of XMS and 623 KB free below 640 KB.
- **The coprocessor's arithmetic**: a host harness that `#include`s x87.c
  runs add/sub/mul/div/sqrt on random and edge operands (all precision and
  rounding controls) against Python's `Fraction`, bit for bit with PE.
- **Software online**: DOS, Windows and OS/2 programs can be found at
  https://hobbesgram.org/ (the user, 2026-12-03); disk images of DOS,
  Windows and OS/2 themselves in the TOSEC set (Testing, Windows 3.0).
- **Real software**: Minix 2.0.4's i86 ROOT.MNX (padded to 1.44 MB) in A:
  and USR.MNX in B:, `=` at its monitor, `fd1` for /usr, `root`; ESC, `c0=at`,
  `boot` for its AT disk driver. GLaBIOS's 8X ROM with `PC_BIOS` (XT): its
  POST passes, it boots A: and C:.
- **Windows 3.0 in Standard Mode** (2026-12-02): MS-DOS 6.22 and Windows
  3.00a from the TOSEC "IBM PC Compatibles" set (the user's Drive, folder
  PC_XT_AT; 1.44 MB `.ima` floppies). The disks, the installed hard disks
  and the host's runner are in `~/Development/pc-dl/win30-2026-12-02/`
  (not in git): `dos622.hdd` (MS-DOS installed), `win30.hdd` (and Windows,
  CONFIG.SYS cleaned: below), `win30-setup.hdd` (as Setup left it),
  `pcrun.py <out> <frames> <every> [--hd <img> | --newhd] [--a <img>]
  [--type ...] [--insert ...] [--mouse ...] [--keys ...] [--keephd <img>]`
  (the AT, the VGA, 1 MB extended, a contact sheet). The install on the
  host, frame by frame: MS-DOS's Setup from Disk 1 with a blank 32 MB C:
  (Enter at 600, 1200, 1800; Disk 2 at 5500 and Enter; Disk 3 at 16200;
  the floppy out at 28000, Enter 28100 and 29500: `C:\>` from C:). Then
  `a:\setup` from Windows' Disk 1 (it boots on to C:; Enter at 2000, 2900,
  3800; Disk 2 at 7000; the graphical part from ~8000, Disks 3 and 4 at
  18000 and 23000, the CONFIG.SYS changes accepted, the printers
  cancelled, Reboot). `win /s` at the prompt (frame 2000: typed earlier,
  the boot's buffer flush loses it): Program Manager at ~3000; Help >
  About says Standard Mode, File > Run starts Clock, the mouse (Windows
  doubles a 10-mickey packet: half steps) opens Games and Solitaire. The
  Tab5 (the same disk uploaded, 4 MB extended): the same, the touchpad
  moves the pointer and its tap opens a menu, core 1 49-52% (core 0
  55-62%). The MaTouch (2026-12-02, 2 MB extended, the 287 on): Program
  Manager, About says Standard Mode with 1964K free (the page 1962 KB),
  at 102% of real time and 61 frames a second, core 1 87-88% (core 0
  43-96%, the presenter drawing). Plain `win` picks the mode itself:
  Standard with 2 or 4 MB extended, but Real Mode (397K free) with 1 MB,
  where SMARTDRV's cache has taken all the XMS at boot; `win /s` forces
  Standard there (SMARTDRV gives its cache back while Windows runs).
  After Setup, remove its CONFIG.SYS line `device=C:\WINDOWS\smartdrv.sys
  768`: Windows 3.0a's SMARTDRV.SYS refuses any DOS after 5 ("SMARTDrive:
  Incorrect DOS version" at every boot, on real machines too), and DOS
  6.22's SMARTDRV.EXE in AUTOEXEC.BAT already caches (5.01: 1 MB, 512 KB
  while Windows runs). From DOS, so the FAT stays right: `copy
  c:\config.sys c:\config.bak`, `find /i /v "smartdrv.sys" < c:\config.bak
  > c:\config.sys`; CONFIG.SYS is then SETVER, HIMEM, DOS=HIGH, FILES=30.
  Not SETVER for SMARTDRV.SYS instead: two caches. Done on every copy
  (2026-12-02: the host's typed in and that image uploaded over the
  Tab5's; `~/sdlemu/pc`'s edited the same way in sdlpc): the boot clean,
  SMARTDRV's status and MEM (4 MB: 1,088K of XMS in use, 3,008K free, as
  the page's Free XMS row) and Windows as before, host and Tab5.
- **Windows 3.1 in Standard Mode** (2026-12-03): as Windows 3.0, from
  the same TOSEC set (its six 1.44 MB `.ima` floppies, English). In
  `~/Development/pc-dl/win31-2026-12-03/` (not in git): `disks/` (MS-DOS
  6.22's three and Windows' six), `dos622-fresh.hdd` (MS-DOS installed on
  a blank 32 MB disk by the 3.0 recipe), `win31.hdd` (and Windows),
  `pcrun.py` (3.0's runner, the floppies in `disks/`). Windows' Disk 1
  isn't bootable ("Non-System disk"): it goes in at frame 1500, after the
  boot from C:. Then `a:\setup` at 2000, Enter at 3200 and 4000 (Express
  Setup), Disk 2 at 7000 and Enter; the graphical part from ~10000: the
  name typed at 12000, Enters (held keys, `--keys`) at 13000 (to Company),
  16000 and 19000 (confirmed); Disks 3-6 at 21000, 31000, 38000, 45000,
  each with an Enter 100 frames later; the printers cancelled (Esc,
  48000), C:\DOS\EDIT.COM taken as the MS-DOS Editor (Enter, 51000), the
  tutorial skipped (S, 53000), the floppy out at 55000 and Reboot (Enter,
  55500): `C:\>` at ~56000. Text typed in Windows stalls after 8 keys
  (the host's typing waits for the BIOS buffer, which Windows doesn't
  drain): Enters there go as held keys. Setup's CONFIG.SYS and
  AUTOEXEC.BAT are clean (DOS 6.22's HIMEM and SMARTDRV kept, STACKS=9,256
  and C:\WINDOWS on the PATH added): nothing to remove, unlike 3.0's.
  `win` (Standard Mode on the 286 by itself): About says 1,159 KB free
  with 1 MB extended (host), 3,667 KB with 4 MB on the Tab5 (`WIN31.hdd`
  on its card, in C:; the VGA is needed: the AT's defaults have the EGA,
  where it stops with "An error occured while trying to initialize the
  VGA video adapter"). Exit Windows back to DOS.
  The Sound Blaster (the same day, `win31sb.hdd`): Control Panel >
  Drivers > Add > "Creative Labs Sound Blaster 1.5" (the 2.0's DSP is the
  1.5's with more commands; Setup had copied the files: no disk asked);
  its Setup dialog comes with nothing selected, and OK then says "The
  port setting does not match those on the card" without touching it:
  220 and 7 clicked with the mouse (Tab skips a radio group with none
  checked; the host's mouse 2 pixels a mickey across, 1 down), OK,
  Restart Now. The Ad Lib driver comes with it (`MIDI1=msadlib.drv`; a
  MIDI Mapper icon joins Control Panel). Windows' start plays TADA.WAV
  (1.26 s; 1.18 s recorded above the threshold) and Media Player
  CANYON.MID on the OPL2 (`mplayer c:\windows\canyon.mid`, Space: 3.1's
  has no `/play`). On both boards the page's Sound row shows "Sound
  Blaster (A220 I7 D1): 22222 Hz auto-init" as Windows starts; About
  ~50 KB less free. That image is `WIN31.hdd` on both cards, the Pi's
  and the PC's `~/sdlemu/pc`.
- **OS/2 1.1** (2026-12-03): the TOSEC set's only 1.1, Nokia Data Systems'
  OEM 1.1C (seven 1.2 MB floppies; LAN Manager's three beside them), in
  `~/Development/pc-dl/os2-2026-12-03/` (not in git): `disks/`, `pcrun.py`
  (the Windows runner: `--a`, `--insert`, `--keys`, `--newhd`, `--keephd`),
  `os2.hdd` (installed). Its OS2LDR loads Nokia's SCSI driver DISKN1.SYS
  ("Unable to identify SCSI host adapter type"): `os2-1-at.img` is Disk 1
  with DISKN1.SYS's contents replaced by the AT driver DISK01.SYS's (same
  name). The AT, VGA, 4 MB extended, a blank 32 MB C: (`--newhd`: made
  partitioned and FAT-formatted, so "Do not format" is right): Enters at
  frames 2000, 2400, 2800, 3600 (do not format) and 4200; the floppy out
  at 10500, Ctrl+Alt+Del at 11000; Disks 2-5 at 13000, 17500, 25500 and
  33500, each with an Enter 100 frames later; Enters at 42500 (no device
  support diskette) and 43500 (US country and keyboard), Down x5 at
  44200-44360 and Enter at 44500 (the Microsoft serial mouse), Enters at
  45000, 46000, 47000; "successfully installed" at ~49000, the floppy out
  at 49300. Presentation Manager starts by ~2250 frames (EGA's driver,
  640 x 350; Start Programs, the DOS box's icon). Its CONFIG.SYS: RMSIZE=640,
  MEMMAN=SWAP,MOVE, PROTECTONLY=NO. Ctrl+Esc is the Task Manager (DOS
  Command Prompt, Start Programs). No sound drivers exist for 1.x (the
  set has none; 1.x had no multimedia). It needed two fixes: the data
  rate (it stopped at "The system is stopped" with no message: its DISK01
  tries 250 kbps first, and a 1.2 MB disk read at any rate was a 720 KB
  one to it) and the EGA's switches (a black screen, the CRTC at 81 x 6:
  input status 0 answering 1111, no EGA, its BVSCALLS programmed Nokia's
  own display). The host's test programs, MS-DOS's floppy and Windows
  3.0 and 3.1 the same as the build before. On the Tab5 (`OS2.hdd` on its
  card, in C:; VGA, 4 MB): Presentation Manager within a minute of Start,
  the page's Free RAM "OS/2 is running: 2507 KB of 4736 KB free" and the
  DOS box "not started yet", as on the host; after Ctrl+Esc, Up, Enter and
  CHKDSK (497648 bytes free) the DOS box row "486 KB of 496 KB", the CPU
  in real mode, the OS/2 row still there. Its EGA driver runs our VGA at
  101 Hz (EGA timings on the VGA's 28 MHz clock); `pc_screen_hz()`
  reported at most 80, so the page said 125% (and sdlpc, paced by that
  rate, ran the PC at 80%): unclamped since, 100% at 101 Hz on both
  boards. On the MaTouch (2 MB extended) PM in ~30 s, 459 KB of 2688 KB
  free. That image is `OS2.hdd` on both cards, the Pi's and the PC's
  `~/sdlemu/pc`.
- **The cursor's blinking on the boards** (2026-12-03, TODO 1): a
  measurement build logged each picture the presenter was handed (the
  time, the frame), Windows 3.0's disk at its DOS prompt (VGA text, 70
  Hz), 15-20 s each. Before: the cursor on 304 ± 229 ms (64-854) on the
  Tab5, 174 ± 147 ms on the MaTouch, the pictures 3 to 42 frames apart.
  With line keys and the blinking taken as handed over: the changes 8
  frames apart (127 of 131), then with the VGA's 16 every 228.3 ± 6.3 ms
  (Tab5) and 228.5 ± 12.0 ms (MaTouch; one 290/163 pair, the presenter's
  2 s audit) against 228.6. Cores at the prompt as before (Tab5 16-22% /
  47%, MaTouch 24-40% / 75%). The host's test programs (herc, cgasplit,
  vga, ega) and the DOS boot the same as the build before, but for the
  VGA's cursor phase; on the Tab5 Windows 3.0 started and exited to DOS.
  (`tools/mkboot.sh` on Linux: `LLVM=/usr/lib/llvm-18/bin`.)
- **FreeDOS 1.3**'s floppy edition (`144m/x86BOOT.img`, GPL, from
  ibiblio.org) boots to its installer on the 8088 in ~100 s of emulated time
  (its 39 KB SETUP.BAT read line by line from the floppy: a real XT is that
  slow); `n` Enter leaves it for `A:\>`.
- **CPU tests**: `make -C ../esp32emu/components/x86/test`, `make data`
  fetches the suites, `test` runs the 8088's, 8086's and 286's (and the
  8088's and 286's again with `-w`: writable pages, the core's direct
  writes).
- **Speed**: `tools/bench.sh` makes the benchmark floppy; upload it, insert
  it, reset, and read speed and core 1's load from `/api/status`. FreeDOS's
  floppy boot is the real-world check: its FreeCOM start-up (an INT 16h
  polling loop through the BIOS traps) and its loading (a memory scan of
  short instructions, ~1.3 million a second at 6 MHz) are the heaviest
  parts seen. The core's own changes are checked on the host: the suites,
  then the benchmark and FreeDOS boots compared frame for frame (screens,
  CS:IP, instruction counts) against the core before the change.
- **Free disk space** (web page, `pc_disk_space()`): floppies' FAT12,
  hard disks' MBR + FAT12/16 (folder drives: none), counted at insert and
  on the emulation task a second after the last write (a 64-128 MB disk's
  FAT read then stalls it once, estimated 50-250 ms). Host: FreeDOS's DIR
  33,425,408 bytes free, the same; Tab5 (2026-10-21): a 32 MB FreeDOS hard disk
  19675136 of 33431552.

## Measured

- Both boards (2026-10-20), the AT at 6 MHz: Wolfenstein 3D (VGA, AdLib
  and Sound Blaster): the Tab5 100% in its menus and game; the MaTouch
  100% in the menus, 93% standing in the game and 83-88% moving (core 1
  100%: 70-84% before the VGA's fast paths, 77-87% before the drawing went
  into internal RAM). Experiments: with the presenter not drawing (the
  copies still made) 86-90%; without its hash pass (every row drawn)
  slower; neither the OPL's synthesis nor the framebuffer writes made a
  measurable difference. Keen 4
  on the world map: MaTouch 97-102% (core 1 92-96%), Tab5 99-100% (45%).
  Core 0 with AdLib music: 30-55% on the MaTouch, 41-58% on the Tab5.
  Internal RAM on the MaTouch: ~45 KB free, 27 KB the least.
- Flash and PSRAM at 120 MHz on the MaTouch (esp32emu's
  `boards/matouch_120mhz`, 2026-12-02; autostart copies at 80 and 120 MHz,
  the boot from the card's disks to the DOS prompt): 100% either way, core
  1 77-81% against 82-84% while booting (done at ~36 s both). Internal RAM
  26.0 KB free against 28.8 (16.8 KB the least during an 8 MB upload,
  which came back identical). Keen 4's map and the 8 MHz benchmark not run
  again. With the speaker on (the same day, Start tapped through the UART
  console): FreeDOS's boot the same (core 1 20% against 19% over 3
  minutes); MS-DOS 6.22 from its Disk 1 in A: (Disk1-3 and Supplemental
  in the card's PC folder): its boot, Setup's screen (core 1 4%) and, after
  F3 F3, the A:\> prompt, where COMMAND.COM polls the keyboard (core 1 74%
  at both speeds): no difference. Internal RAM 18.0 KB free at 120 MHz
  (21.5 at 80), 9.2 KB the least during an 8 MB upload (identical back).
- Both boards (2026-10-20), the AT at 6 MHz: the VGA costs no speed in
  text (the benchmark: MaTouch 100%, core 1 69-71% against 68% on the CGA;
  Tab5 37%); FreeDOS's boot with the VGA on the MaTouch 99-100%, core 1
  72-79%. Internal RAM on the MaTouch: ~40 KB free running, 22.5 KB the
  least. The protected mode, VGA/EGA, Hercules, CGA split, FDC, mouse
  (touch), debugger and GLaBIOS checks passed on the boards. Commander
  Keen 1 (shareware, the EGA) at 98-102% on both: core 1 68-97% on the
  MaTouch in its scrolling intro, 38-55% on the Tab5.
- Tab5 (2026-10-20), all at 100% of real time, core 1's load: the AT at 6
  MHz the benchmark 37-39% (1.14 million instructions a second), at 8 MHz
  47% (1.51), FreeDOS's boot 52-57%; the 286 at 12 MHz the benchmark 70%
  (2.27), FreeDOS's FreeCOM start-up 84%, its loading 75-81%. ~135 KB
  internal RAM free. (Before the core's speed work the AT at 6 MHz took 83%
  for the benchmark: ~260 P4 cycles an instruction, now ~120.)
- MaTouch (2026-10-20), at 100%: the AT at 6 MHz the benchmark 68%,
  FreeDOS's FreeCOM start-up 69%, its loading 72-82%; the 8086 at 8 MHz
  the benchmark 65% (0.70 million a second). 46.7 KB internal RAM free
  (29.5 KB the least seen). (Before: 60-73% of real time, at core 1's
  limit.)
- Earlier, the XT (2026-10-19/20): FreeDOS at full speed on both, core 1
  22-25% busy on the Tab5 and 46-48% on the MaTouch (before the core's speed
  work). Checked then: the setup screen's rows, upload and insert through
  the web API, a blank 32 MB hard disk made on the web page and seen by DOS,
  typing through the console, both cards' pictures on the panel.

## Lessons (each one cost a debugging session)

- **A driver that watches the BIOS needs the BIOS to do what a real one
  does at the ports** (2026-12-22): Windows 98's HSFLOP.PDR maps BIOS
  units to its drives by the motor bit the BIOS writes to 3F2h during a
  trapped INT 13h write, and through INT 40h, as IBM's AT BIOS routes
  diskette requests; ours wrote no port and served them in INT 13h, so A:
  and B: stayed in MS-DOS compatibility mode. Guessing (the register
  written without the motor bit, the routing alone) changed nothing; its
  disassembly and a trace of its globals named the rule. And Windows
  caches what it found: a fix may need the cache deleted on an existing
  install (HSFLOP's `cdrvs` under the controller's Config key).
- **A CPU's stepping is in what it does, not only in what it reports**
  (2026-12-22): Windows NT 3.51's Setup refused our 386 as a B1 ("an old
  revision on which Windows NT cannot run"): it single-steps REP MOVSB
  with CX 2, and the core trapped once after the whole instruction, where
  the D1 and later trap each round. The message named the steppings;
  Intel's errata for them (the multiply bug, IBTS/XBTS, the REP trap) gave
  the three tests, and only the third could fail here. `trace.S` keeps it.
- **POST must rebuild the whole vector table** (2026-12-21): it set only
  the vectors it serves (00-1Fh, 40h, 41h, 46h, 4Bh, 68h, 70h-77h), and a
  restart through the 8042 keeps the RAM, so every other vector still held
  what the last system had put there. After Windows 98's Restart, a program
  early in the next boot found INT 5Ch (NetBIOS) nonzero (`MOV AX,ES / OR
  AX,BX / JZ`) and called it: 08E9:000C, by then VMM32's loader's zeros and
  then FF bytes, #UD into the dummy IRET for ever, behind the logo. Every
  Start-menu restart hung, with or without the NE2000 (which first looked
  guilty: the hang was first seen with it on). A cold start finds zeros and
  skips it. POST zeroes the 256 vectors before setting its own now (the
  shutdown codes' returns, which keep the table, come first). Found with a
  ring of the last 200,000 instructions in a scratch sdlpc build
  (`X86_HOST_HOOK` and a `x86_host_hook()` added to the target), dumped at
  the first execution of the bad address after the second reset.
- **Ports 22h and 23h aren't the PIC's on a 386 or 486** (2026-12-21):
  the motherboard decoded 32-port blocks, as the IBM AT does, so 22h/23h
  were the master 8259's alias. Windows 98's Setup probes a Cyrix CPU's
  configuration registers there (index C0h-C3h, FEh, FFh to 22h, data at
  23h): FEh was an ICW1, the next byte an ICW2 of 04h, and the master's
  IRQs became vectors 0-7, the keyboard's the debug exception (IRQ 1 in
  service for ever, no key reached Setup). Found by logging the 8259's
  writes after the PIC's ISR showed IRQ 1 stuck. The 386's and 486's
  boards leave 22h/23h unconnected now (reads FFh); the 286's AT keeps the
  alias.
- **A BIOS that reads images in C still has to look like it drives the
  controller** (2026-12-21): Windows 95 checks a disk's CMOS type and, by
  trapping the IDE ports during a BIOS read, that the BIOS uses that
  controller; ours did neither (the CMOS filled before the disks went in, the
  service never touching a port), and every Windows 95 install ran C: in
  MS-DOS compatibility mode. Tracing the driver found both in an afternoon
  where guessing at IDENTIFY's words had found nothing.
- **An edge-triggered request the line withdraws is gone** (2026-12-19):
  the 8259A's IRR follows its line after the edge, so a request whose line
  falls before the INTA leaves nothing. Ours kept every edge latched: WfW
  3.11's keyboard driver reads the 8042's command byte by polling with IRQ
  1 masked, and when it unmasked IRQ 1 the latched edge came as a keyboard
  interrupt with nothing to read; Windows 3.1's driver shrugs that off,
  WfW 3.11's never unmasked IRQ 1 again and no key reached it. Found by
  tracing the 8042's traffic and the PIC's mask writes in both Windows
  side by side. Withdrawn now but for the timer's and the clock's lines
  (IRQ 0, 8), which the emulation pulses.
- **15 MB of extended memory reached the ROM's copy** (2026-12-19): the
  286's reset copy at FF0000h covered the last 64 KB of "640 KB + 15 MB",
  and HIMEM refused all of it on every AT, found when the 486's default
  became 15 MB. The 32-bit bus resets at the top of 4 GB (no copy below 16
  MB); the 24-bit ones report 64 KB less.

- **Memory the page table maps must be 4 KB aligned**: its entries are
  host addresses with flags in the low bits. The VGA's planes from a plain
  PSRAM calloc (aligned on the host by chance) corrupted the S3's heap the
  moment mode 13h mapped them; `pc_calloc_pages()`.
- **The S3's internal RAM: no big statics**: the EGA/VGA registers in five
  picture copies, an 8 KB disk buffer and an 8 KB font buffer (~25 KB of
  .bss) left 16 KB and broke the start; they're PSRAM allocations now.
- **Drawing runs on more than one task** (the presenter, the console's
  screenshots, the debugger): its state between lines (the VGA's line
  buffer, the per-picture caches) needs `render_lock`.
- **The cursor blinked irregularly on the boards** (TODO 1, 2026-12-03):
  without line keys the presenter looked every 40 ms plus its drawing
  (~61 ms on the Tab5, ~91 ms on the MaTouch), and the copy made for that
  look was often frames stale or missing: at a DOS prompt the cursor
  stayed on 64-854 ms (Tab5) where 114 were due. Line keys with copies
  each frame steadied it but put the MaTouch's core 0 at 67% for 32 KB a
  frame: the blinking's phase is taken as the presenter asks instead, the
  copies stay every ~40 ms. Then it blinked at the right pace for the
  code, and the user found it too fast: the VGA's cursor changes every 16
  frames, not 8 (FreeVGA), so it had always been twice too fast.
- **Ports 70h/71h are in the 60h-7Fh block**: the decode sent them to the
  keyboard controller, unnoticed while only the BIOS (in C) read the CMOS.
- **Real BIOSes test the chips**: GLaBIOS wanted DMA channel 0 to count
  (the XT's refresh), the keyboard reset with its clock low from power-on,
  port A 0 after a clear, the 765's interrupt to drop at each SENSE
  INTERRUPT (IBM's XT BIOS asks once after a reset), empty drives ready,
  and the video ROM to set the equipment word's display bits.
- **Clocks for programs that time themselves against the RTC** (Minix's
  readclock): the host build runs ~200x real time, so the RTC's seconds
  are the board's or the machine's own, whichever is later.
- **What made the x86 core fast** (both boards; profile first: the
  console's `profile`, and by source line through addr2line): one run loop
  per model with everything inlined (`always_inline`, the slow paths
  `noinline` and out of the loop); the instruction's bytes through a host
  pointer held in registers, IP stored once per instruction; segment
  windows instead of a page table walk per access; the 286's near jumps
  inside the code window just moving that pointer.
- **Keep the code pointer's struct from escaping**: passing its address to
  a function that isn't inlined (`fetch_slow()`) puts it in memory for the
  whole loop; passing a copy at each of the ~80 inlined fetch sites made a
  2 KB stack frame and 10 KB more code. It hands its results back through
  `cpu->fetch[]`.
- **Specialised copies beat shared code here**: decoding the ModR/M once
  before the switch made the loop 45% smaller and both boards ~10% slower;
  keeping the run's clocks in a register gave nothing on the P4 and lost on
  the S3 (register pressure).
- **Segment windows must be lazy and cached**: worked out at every segment
  load, FreeCOM's INT 16h polling (CS changes twice per BIOS call) spent
  19% of the S3 in `seg_window()`.
- **The S3's cores share their caches**: core 0's work slows core 1's
  emulation, mostly through the 32 KB instruction cache: the presenter's
  drawing (its loop, the scaling, the card's line renderer) running from
  flash/PSRAM evicted the x86 interpreter's code. In internal RAM
  (`PRESENT_HOT` in esp32emu's emu.c, `PC_DRAW_HOT` here; ~3.6 KB) the
  game gained 3-6%. A bigger data cache (64 KB) would need 32 KB of
  internal RAM the S3 hasn't got.
- **emu8950's rate converter uses doubles per sample**: run it at the
  chip's own rate and resample in fixed point (neither the S3 nor the P4
  has a double FPU).
- **32.32 fixed point of an ever-growing count overflows**: the speaker's
  sample clock held the PIT's ticks since the reset as 32.32, which passes
  2^64 after 2^32 ticks, an hour. No sample came after it, and the Tab5
  (paced by its sound) ran unpaced at 17,000 frames a second; the
  MaTouch's Sound Blaster DMA would have stalled. Relative to an origin
  moved on each frame now; a host run of 64 minutes with `PC_WAV` checks
  it (the recording must last as long as the run).
- **A partition's end in the MBR must match its size**: FreeDOS warned
  "suspect partition" when the folder disk's partition ended at its last
  cluster but the CHS end at the cylinder's; both are worked out from the
  last sector now.
- **Windows 3.0's DOS extender comes back to real mode through shutdown
  code 09h**: DOSX writes 09h to CMOS 0Fh and triple-faults; POST knew only
  05h and 0Ah, so `win /s` cold-booted the PC. 09h is IBM's return from
  its INT 15h block move, and DOSX leaves at 40:67 the stack that move
  would have pushed (DS, ES, a PUSHA frame whose SP word is where PUSHA
  began, then IP, CS, FLAGS): reading it there gave the order. Logging
  CMOS 0Fh writes and CPU resets found it in one run.
- **The page's free memory needs who's holding it**: MS-DOS 6.22's prompt
  showed "0 KB of 640 KB", as COMMAND.COM owns the top block, and with
  Windows running the DOS extender owns all of it (and all the XMS, its
  heap: About says 3756K free). Now the shell's block counts free and the
  holder is named.
- **Host runs aren't repeatable: the clock is the computer's**: `rtc.c`
  and `bios.c` take `time(NULL)`, DOS's tick count starts from it, and
  Wolfenstein 3D seeds its random numbers from that. Two runs of one build
  parted after 53 s (a guard's shout ~1 ms sooner), which first looked
  like the Sound Blaster change under test (2026-12-03). Compare builds
  with `time()` pinned: an `LD_PRELOAD` shim (`time_t time(time_t *t)`
  returning a constant, `gcc -shared -fPIC`); then the same build gives
  the same pictures and sound every time. On macOS (2026-12-22): a dylib
  with a `__DATA,__interpose` entry for `time`, through
  `DYLD_INSERT_LIBRARIES` set on the command itself, not through
  `/usr/bin/env` (a SIP binary: macOS drops `DYLD_*` for it, and the first
  "pinned" runs weren't); `PC_DUMP_RAM`'s memory then the same to the byte.
- **Windows 3.0 leaves the cursor the CGA's way**: on its way out it sets
  mode 3 and then INT 10h AH=01h CX=0607h, the CGA's underline, counting
  on the VGA BIOS's cursor emulation to move it to the cell's bottom. Our
  BIOS wrote 06h-07h to the CRTC as given, and the cursor crossed the
  letters' middle from then on (the user saw it high in the cell,
  2026-12-02; MS-DOS's own prompt was right: it sets no shape). A trace of
  the CRTC's 0Ah/0Bh writes with INT 10h's registers found it; the
  emulation is in now, and `tests/cursor.S` fails 7 of its 16 lines
  without it.
- **The S3's instruction cache is its limit for BIOS-heavy code**: with
  16 KB, FreeCOM's loop ran at 85-100% depending on the build (where the
  functions landed); with 32 KB at 69% of core 1. Measure with real
  software too: the synthetic benchmark hardly showed it.
- **A floppy must not read at the wrong data rate**: OS/2 1.1's DISK01
  probes a disk at 250 kbps first and takes it for what reads; our 765
  read at any rate, so its 1.2 MB install disks were 720 KB ones to it,
  and it stopped at "The system is stopped" with no message. DOS never
  noticed: it reads through INT 13h, ours, which reads the images.
- **The EGA's switches say which display is there**: OS/2 1.1's video
  DLL reads input status 0's bit 4 under each clock select and wanted the
  ECD's 1001; our fixed 1 everywhere (1111: no EGA) made it program
  Nokia's own display (the CRTC at 81 x 6, a black screen), and patching
  the "NOKIA" string in BVSCALLS changed nothing. Answer what the
  documented hardware answers, not a constant.
- **A driver uses a chip's extensions whatever revision it reports**:
  V7VGA.DRV took the Video Seven's revision 70h (ours till 2026-12-22) for its plain path (the
  HT216's raster operations left out) and still filled through the
  dithered foreground latches (SRFEh 08h, ECh-EFh loaded, the fill, FEh 0
  again), copied through the split banks and drew the pointer in hardware.
  Without the latches every fill wrote its CPU byte: white came out as 0Fh
  (a red from the driver's own palette), with no pointer. A log of the
  extension registers it wrote (each index once) showed what it used;
  `PC_DUMP_VGA`'s memory showed the pixel values it drew.
- **A driver's own tables say what the hardware does** (2026-12-22):
  Windows NT's V7VRAM.SYS failed 1024 x 768 three ways, each a guess of
  ours from VIDEO7.TXT: it keys its register tables on the chip and a word
  in the video ROM (we said the early V7VGA: no 1024 x 768 x 256 table);
  its 1024 x 768 table writes the split banks without opening the
  extensions (our BIOS had shut them again: every write dropped, all
  drawing in the first 256 KB); and its planar bank routine counts 4 KB
  of each plane with bits 4-5 skipped (ours 1 KB: the second window over
  the first). Its disassembled mode table, the extension writes logged
  with the mode they came in, and where each write landed showed each in
  turn; the burst of screenshots during the test showed the bitmap's
  bottom drawn over its top.
- **Windows 3.1 on 256 colours draws its default scheme in its four extra
  static colours**: with no [colors] in WIN.INI the desktop came out medium
  grey (160, 160, 164), Program Manager's workspace cream and the active
  title sky blue, where the VGA's 16 colours give light grey, white and
  navy. Not a palette fault: the driver chose those indices, and with
  [colors] set to the VGA's (navy, white, light grey) they came out exact.
- **Work done at every segment load must stop where the segment does**:
  the 386's segment windows walked the page table from a segment's base for up to
  1 MB at every reload, though a real-mode segment reaches 64 KB, and
  conventional memory is one piece to 640 KB: DOS's keyboard loop (far
  calls into the BIOS, 13.7 million far jumps in a profile's 86 seconds)
  spent 61% of the host's time in `seg_window()`, 41% of a Pi core at its
  prompt. Bounded by the segment's limits and kept by base as the 286's
  are (uncached before): 12%. gprof on the host (`make BUILD=...
  CFLAGS="... -pg"`: perf is closed to users on both machines) found it at
  once.

## Open items (the phases in docs/architecture.md)

- **Windows 3.1 drawing falls below real time on the Tab5's 12 MHz**
  (2026-12-22, "The 286's time"): its idle runs at 100% once settled,
  core 1 at ~99%. Drawing all the time it doesn't keep up: Control
  Panel's Desktop, Mystify's Test (lines through VGA.DRV, the VGA's
  planar callbacks) 79% (70-85, 30 readings, core 1 100%), Flying Windows
  (bitmaps) 95-97% (core 1 100%, core 0 71-79% drawing the panel; 98.1%
  and core 0 58% with the presenter's second strip, the same day). At 8
  MHz Mystify runs at 99.7% (96-102, core 1 95%). Mystify's profile at
  12 MHz: the bookkeeping after every instruction ~30% of core 1
  (`queue_time()` 14%, `execute()`, `run_body()`), the VGA's callbacks
  ~9% (`mem_write`, `mem_read`, `remap()` at each graphics register
  write, `out`), segment loads ~8%: 27% less work would take another
  interpreter (threaded dispatch, a translator), not tuning. The
  benchmark's core 1 88-89% (72-76% before the queue, 2026-12-19).
  What's left: each data access's `busy` count (a
  load, an add and a store; deferring its wait states would need them
  committed before every I/O access, fault and budget check), protected
  mode's segment loads (~20% of Windows' idle: `pm_return`, `set_seg`,
  `seg_window`, `read_desc_at`), the opcode fetch from PSRAM. Any change
  must keep the clocks (`ssts -t`, host runs with `time()` pinned compared
  byte for byte). The MaTouch's 6 MHz not measured since.

- **The first word access after a segment load pays the old segment's
  parity** (found 2026-12-22): `raw_rd16_()`/`raw_wr16_()` charge
  `wait[p & 1]` and `busy` by `g->host + off` before they test the
  window, and a load leaves `host` the last segment's (`seg_stale()`
  clears only the limits), so that one access pays an odd address's wait
  state by the old base's parity, not its own (the 286 and the 8086; the
  8088's are the same either way). Seen when windows were worked out at
  the load: OS/2 1.1 at 8 MHz ended elsewhere, 76 bytes of memory
  different. A fix (`host` the base's parity in `seg_stale()`: a host
  address and its linear address share it) changes the clocks:
  TOPBENCH's comparison again (the Linux PC).

- **The benchmark floppy freezes the MaTouch** (found 2026-12-04, the
  firmware before the 386's work too): booting `tools/bench.sh`'s floppy
  there, the emulation stops within seconds (the status's speed, fps and
  load stop changing); the Tab5 runs it (12 MHz, core 1 72-76%), and the
  MaTouch ran it on 2026-10-20 (68%). Not looked into yet.

- Of the architecture's "checked by" list: Commander Keen 1 and 4,
  Wolfenstein 3D, Duke Nukem 1, OpenGEM (FreeGEM) and Windows 3.0's
  Standard Mode run (host and Tab5, 2026-12-02); not a real AT BIOS ROM
  (none is freely available; the option is in). Windows 3.0 runs on the
  MaTouch too (Testing).
- Not checked by eye, ear or hand: the panel's picture by eye (only LCD
  captures), keys from a real keyboard, a real Bluetooth mouse (touch and
  the host's scripted mouse were), the speaker's, AdLib's and Sound
  Blaster's sound on the boards (the host's WAV files were analysed), the
  setup screen's coprocessor buttons by touch, printing from a real
  program beyond DOS's PRN.
- The MaTouch runs Wolfenstein 3D at 83-93% (core 1 at its limit).
- The Sound Blaster's high-speed and MIDI UART modes, ADPCM and the DMA
  wait (2026-12-03): checked on the host; both boards' firmware built,
  not flashed yet (no board was attached).
- The folder drives are read only; the coprocessor's transcendental
  functions have the doubles' 53 bits; Sound Blaster 16 (`pc_config_t.sb16`,
  DSP 4.05, 16-bit/8-bit stereo signed/unsigned DMA on ch 5/1, CT1745 mixer
  at 224h/225h with voice & FM L/R scaling, YMF262 OPL3 stereo FM at
  388h-38Bh / 220h-223h with 18 ch / 4-op / 8 waveforms, MPU-401 UART MIDI
  at 330h/331h, separate 8-bit/16-bit IRQ ack at 22Eh/22Fh, `sb16_test`:
  129/129 checks) is enabled on 386+ in `sdlpc` (XT/AT and ESP32 boards
  stay SB 2.01 / OPL2); the 765's track-level copy protection.
- **Clock** (the clock audit, 2026-10-21: `../esp32emu/CLAUDE.md`, To do):
  before NTP (the MaTouch at 1970) the MC146818 reads 1970 and reports a
  good battery (register D); writes are ignored; `rtc_time()` takes the
  later of the board's and the machine's time, so after the board's clock
  steps back the AT's stays ahead until it catches up. DOS reads the clock
  at boot and then counts ticks in emulated time: below real time it falls
  behind.

## Working with the user

- Expects changes built (both boards), flashed and checked on the board,
  then a short report of what was verified and what wasn't.
- Keep their private data (WiFi name, IP, SD card contents) out of anything
  meant for publishing.
