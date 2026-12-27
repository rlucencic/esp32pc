# esp32pc roadmap

Proposed work in priority order. See [Building](README.md#building) and the [architecture notes](docs/architecture.md) for the current project.

1. **An 80386, in sdlpc: a machine of its own (none on the boards).** The
   user asked for it (2026-12-03): a 386DX-33 in sdlpc, a 386DX-20 on the
   Tab5 (or a DX-16 or SX-16 if too slow), the MaTouch nothing; a machine
   of their own, "386" beside the PC/XT and PC/AT (the user, 2026-12-04).
   Measured on the Tab5 (2026-12-04), none kept up: the benchmark at 56%
   (SX-16), 53% (DX-16), 43% (DX-20), 27% (DX-33), core 1 at 100% (the
   286-12 100% at 72%); OS/2 on the DX-20 25%. The engine costs what the
   286's does an instruction (~103 P4 clocks against ~110), but a DX-20
   runs 3.5 times as many a second (8.1 million in the benchmark, the 386's
   2-clock register instructions). The user's call: no 386 on the Tab5, so
   `X86_HAS_386` is the host's and sdlemu's alone, both boards' firmware as
   before (the Tab5's 170 KB smaller). sdlpc's 386 machine (`../sdlpc/TODO.md`
   1): the 386SX-16, DX-20, DX-25 and DX-33. What it opens: Windows 3.1's
   386 Enhanced Mode, EMM386, DOS extenders (DOS/4GW, CWSDPMI) and the games
   that want a 386.

   The core (`../esp32emu/components/x86`, esp32pc's alone) is 16-bit all
   through: registers, IP, offsets, segment limits, the ModR/M decoder, the
   lazy flags' widths (8 and 16), a page table over 16 MB of physical memory
   and no linear-to-physical step. In order, each on the host first:
   - **The 386's real mode**: 32-bit registers (EIP; EFLAGS with IOPL and NT
     writable in real mode, which is how programs tell a 386 from a 286), FS
     and GS, the 66h and 67h prefixes, 32-bit addressing (SIB, disp32), the
     15-byte limit, the new instructions (MOVZX/MOVSX, SETcc, BT/BTS/BTR/BTC,
     BSF/BSR, SHLD/SHRD, Jcc rel16/32, IMUL r,r/m, LSS/LFS/LGS, CWDE/CDQ,
     PUSHAD/POPAD, JECXZ, the string instructions on ECX/ESI/EDI), the lazy
     flags in 32 bits (the carry from the operands: there's no 33rd bit),
     32-bit MUL and DIV; the 286's LOADALL (`0F 05`) undefined. Checked by
     SingleStepTests' 80386 suite (`v1_ex_real_mode`, MIT: 941 MOO files,
     ~0.6 GB, the 66h/67h forms included) in `test/`'s `make data` and
     `ssts -m 386` (32-bit registers): registers, flags and memory, not
     clocks (made on a 386EX: a 16-bit bus, SMM's longer clocks). No
     protected-mode set yet.
     Done 2026-12-04 (CLAUDE.md, "The 386"): `x386.c`, the suite's
     1,758,699 tests but 24 (a test generator's artifact, the 386EX's own
     peripherals, an IDIV quirk not worked out, one RET); MS-DOS 6.22 boots
     on it (the host's `PC_CPU=386`), its HIMEM.SYS waits for protected mode.
   - **32-bit protected mode**: 32-bit bases and limits (G), the D/B bits
     (operand and address size, ESP), 32-bit gates, the 32-bit TSS with its
     I/O bitmap, CR0 (PE, MP, EM, TS, ET, PG: the MSW its low half), back to
     real mode by clearing PE (no reset needed) with the limits kept ("unreal"
     segments, as LOADALL's now). A host test `pm32.S`; Minix 2.0.4's i386
     floppies (its 32-bit kernel, the i86 one's sibling).
     Done 2026-12-04 (CLAUDE.md, "The 386"): `pm32.S` all 10, `pm.S` all
     (its last line on a 386: PE cleared with ES's cache kept), MS-DOS 6.22
     with HIMEM.SYS, Windows 3.0 and 3.1 in Standard Mode, OS/2 1.1, Minix
     2.0.4 i386 to its shell.
   - **Paging**: CR3, CR2, page directory and tables (P, R/W, U/S, A, D), #PF
     with its error code; a TLB of linear pages in front of the physical
     table (flushed by CR3 loads and task switches); the segment and code
     windows a page long while paging is on (or as far as host memory runs
     on); `x86_read8()`/`x86_write8()` (the BIOS's) through it. `paging.S`.
     Done 2026-12-04 (CLAUDE.md, "The 386"): `paging.S` all 6; the segment
     windows are off while paging is on (every access through the TLB: the
     speed step's to do), the code window one page.
   - **Virtual-8086 mode**: EFLAGS.VM, into it by IRET or a task switch, the
     IOPL-sensitive instructions' #GP, the I/O bitmap, interrupts out of it
     (the frame with GS, FS, DS, ES). `v86.S`; then MS-DOS 6.22's EMM386
     (DOS itself in V86 with paging; MEM shows EMS).
     Done 2026-12-04: `v86.S` all 6; MS-DOS 6.22 with EMM386 RAM (MEM: 91
     KB of upper memory, 4,416 KB EMS) and Windows 3.1 in Standard Mode over
     it. The BIOS's x86_interrupt() from V86 goes through the IVT as a
     monitor would reflect it. Windows 3.1 in 386 Enhanced Mode (Setup run
     again on the 386): Program Manager, About, a full-screen DOS box with
     MEM (CLAUDE.md, "The 386": the VGA BIOS's OUTs replayed in V86 for
     VDDVGA, INT 13h through paging, the sequencer's whole index).
   - CR0/2/3, DR0-7 and TR6/7 for MOV (DR7's breakpoints only if something
     needs them); DX after reset 03xxh (DX) or 23xxh (SX).
     Done with the real mode step (no DR7 breakpoints: nothing wanted them).
   - **The 387** (`x87.c`): FSIN, FCOS, FSINCOS, FPREM1, FUCOM(P)(P), affine
     infinity only, the 32-bit FSTENV/FSAVE layouts (28 and 108 bytes) and
     operand pointers, CR0's ET. The Coprocessor row's On is a 387 there.
     Done 2026-12-04 (CLAUDE.md, "The 386"): `fpu387.S` all 39, `fpu.S` on
     the 386 too (affine), QBasic's functions in DOS and in a DOS box under
     386 Enhanced Mode; FPREM's C1 and C3 had been swapped (the 287's too).
     Done 2026-12-26: 387+ unsupported extended-precision encodings
     (unnormal, pseudo-zero, pseudo-infinity, pseudo-NaN) now raise `IE`
     across arithmetic, comparisons (including `FUCOM`), conversions, and
     transcendentals, and report `0` (unsupported) in `FXAM` (`esp32emu`
     `x87.c`, checked by `fpu387.S`, `fpu.S` on 286/386). Left: its clocks
     (with the time step), the board's Coprocessor row.
   - **Time and addresses**: the 386's clocks (Intel's 386DX tables); the
     DX's 32-bit bus (a misaligned doubleword two transfers), the SX's
     16-bit one (every doubleword two, its code 16 bits at a time); wait
     states as such boards had, a speed test (Landmark, Norton SI, CheckIt)
     read against published figures for the real machines, as the AT's
     were. The SX addresses 24 bits (the page table as it is); the DX 32:
     above 16 MB to the bus, but the top 64 KB of 4 GB the ROM (its reset at
     FFFFFFF0h); the A20 gate on the physical address.
     Done 2026-12-04 (CLAUDE.md, "The 386"): Intel's clocks for the register
     and memory forms, MUL's early out, the strings, I/O and interrupts by
     mode, +m on jumps; the bus (misaligned and the SX's transfers, page-mode
     DRAM: no wait state in the page used last, ~100 ns in another), a
     prefetch queue (code fetch against the bus time left), ISA video memory
     (360 ns a 16-bit transfer). TOPBENCH 0.40c's database (real machines'
     times) instead of Landmark, Norton SI or CheckIt: the DX-20 53 (real
     clones 46-60), the DX-33 73 (71-90), the SX-16 38 (21-35), SX-20 47
     (39-45), the sub-tests among theirs. The addresses: `bus386.S` on both.
     The host needs 26% less time for the 20 MHz 386 (fewer instructions a
     second, as on the real one).
   - **Speed and size** (for the boards: moot now; sdlpc's speed on the Pi
     to measure): a run loop of its own (`run_386()`, the 286's left
     as it is), its 16-bit paths as quick (DOS's code, in real and V86
     mode), in the P4's internal RAM if it fits beside `run_286()` (~43 KB;
     ~135 KB was free in October). The 386 compiled only where it's offered
     (chosen in `x86.h` as `X86_HOT` is: the P4, the host and sdlemu, not
     the S3), so the MaTouch's code and instruction cache stay as they are.
     The debugger's 32-bit registers (`x86_dbg.c`), the disassembler's 32-bit
     forms (`x86_dis.c`; esp32emu-vscode assumes 2-byte stack rows and
     10-byte instructions).
     Done for sdlpc 2026-12-04 (CLAUDE.md, "The 386"): the Pi 5 runs the
     DX-33 at 100% in all that was tried, its emulation thread at 12-20% of
     a core (DOS, the benchmark, TOPBENCH in DOS and in a DOS box, Windows
     3.1 at 1024 x 768 x 256 idle and drawing), after the segment windows'
     walk was bounded (DOS at its prompt 41% before). Accesses with paging
     on go through the TLB (half again an instruction in a DOS box): no
     need to do better there now. The debugger's and disassembler's
     32-bit forms: done 2026-12-19 with the 486 (6).

   The machine (`components/ibmpc`): `X86_80386` and `X86_80386SX` after
   `X86_80286` (NVS `cpu`'s old values stay valid), and each `cpu ==
   X86_80286` that means the AT (`main/main.c`, `main/settings.c`, `pc.c`,
   sdlpc's `src/main.c`) the 286 or later; the BIOS's ~80 `r.w[]` and
   `pc_internal.h`'s `R_AL`... after the core's new registers; `pc.c`'s
   wait states and the DX's map; the banner, INT 15h's block move and AH=89h
   without the 24-bit `addr_mask`; the machine card (the 386, V86, paging).
   The BIOS under V86 (EMM386, Windows' DOS machines): its C services run
   with PE set, so `x86_load_seg()` and `x86_interrupt()` from a trap follow
   V86's rules (base = selector x 16; an interrupt goes as INT n would, to
   the monitor), their memory through the guest's paging, a page fault
   before anything has changed. The stubs' IN and OUT (EOI, port 60h) are
   instructions the monitor sees; INT 10h's port accesses from C are
   replayed as INs and OUTs by its stub, its mode clearing and fonts
   through the CPU (a full-screen DOS box right, 2026-12-04); its other
   memory writes (text, scrolling, pixels) still go straight to the card:
   check a windowed DOS box (Alt+Enter) and one printing in the background.
   `pc_windows_memory()` knows KRNL286's heap; KRNL386's is another layout:
   nothing rather than wrong numbers until it's looked at.
   Done 2026-12-04 but for the windowed DOS box's text (it came right in a
   test: not looked into): `pc_windows_memory()` answers only for DOSX and
   KRNL286's blocks; the machine card's V86 and paging (`pc_machine_t`), the
   processor's name (`pc_cpu_name()`, public now).

   The choices: sdlpc's own `src/settings.c` and `src/main.c`, a 386 machine
   (2026-12-04): the 386SX-16, DX-20, DX-25 and DX-33 (its default), the
   Video Seven VGA (its default; the user's Super VGA, CLAUDE.md "The Video
   Seven VGA") or the VGA, 640 KB + 4 MB, "with a 387" in the status line,
   V86 mode and paging.

   The speed decided the Tab5's (the estimate, before the measurement above:
   it took a DX-20 for ~4-4.5 million a second; the 386's timing model gives
   8). The 286 at 12 MHz takes 70% of core 1 in the
   benchmark (2.27 million instructions a second, ~110 P4 clocks each) and
   84% in FreeCOM's start-up: as it is, the core runs ~3.2 million a second
   at 100%. A 386 runs more of them a clock (fewer clocks each, no AT wait
   state): a DX-20 ~4-4.5 million (1.8-2 times the 286-12's), a DX-16 ~3.5,
   an SX-16 ~2.7-3 (its 16-bit bus). So the DX-20 is unlikely unless the 386
   loop costs fewer host clocks an instruction than the 286's, the DX-16 is
   borderline, the SX-16 likely in the benchmark (~85-95%) but not sure in
   FreeCOM's start-up; before 32-bit code's and paging's own costs. Measure
   on a firmware offering all three: `tools/bench.sh`'s floppy, a 32-bit
   version of it (protected mode, a flat segment, paging on), FreeDOS's
   boot, Windows 3.1 in 386 Enhanced Mode (Program Manager, Solitaire, a DOS
   box), each one's speed and core 1 from `/api/status`. Keep the first at
   100% with core 1 below its limit: the DX-20, else the DX-16, else the
   SX-16; if none holds, the numbers to the user before anything slower.

   Checked by: the CPU suites (`make -C ../esp32emu/components/x86/test`:
   the 8088's, 8086's and 286's as before, the 386's real mode), the host's
   test programs (the new ones, each failing with its part taken out; the
   old ones on the 286 and the 386), Minix 2.0.4 i386, MS-DOS 6.22 with
   EMM386, then Windows 3.1 in 386 Enhanced Mode (`win /3`, Help > About, a
   DOS box) on the host, the Tab5 and sdlpc: the disk being installed now for
   the 286's Standard Mode (`~/Development/pc-dl/win31-2026-12-03/`: Setup on
   the 286 left out WIN386.EXE and the .386 drivers, checked: Setup again on
   the 386). The 286 and the MaTouch as before: the benchmark (Tab5 37-39% and
   70%, MaTouch 68%), FreeDOS's boot, Windows 3.0 in Standard Mode, the host
   frame for frame with `time()` pinned. esp32emu's rule: all its projects
   built (26 builds; with MINIMAL_BUILD only esp32pc's two boards and sdlpc
   compile the x86 core), and sdlemu's build check without new warnings.

   Large: the biggest change the core has had (x86.c is ~4,000 lines now);
   the machine's part is small, the choices a line each.

2. **The AT's 286 runs CPU code 25-40% fast.** Found with TOPBENCH while
   timing the 386 (2026-12-04): its memory test agrees with IBM's AT at 6
   MHz (1195 µs against 1245), the CPU tests not (opcodes 401 against
   542-548, effective addresses 415 against 705-719, the 3D game's 384
   against 526-533), the 12 MHz AT scores 36 against real ones' 21-27.
   Likely the code fetch: with a wait state the 286's bus brings 2 bytes in
   3 clocks, which long instructions outrun, and the 286's loop charges
   none of it. The 386's prefetch queue (`x386.c`'s `queue_time()`,
   against the bus time an instruction leaves) is the model to try, weighed
   against the 286's speed on the boards (its loop is the hot one), and the
   Tab5's 12 MHz benchmark rerun; the database's 286s to compare with.
   Done 2026-12-19 (CLAUDE.md, "The 286's time"): a 6-byte queue, a
   jump's target fetched before it runs, a clock for each data transfer,
   the DRAM refresh (`pc.hz`); TOPBENCH's tests within 1-7% of the real
   ATs' at 6, 8 and 12 MHz. The Tab5's 12 MHz benchmark (2026-12-22):
   core 1 90-92% against 72-76% before (the host had said 3% more: the P4
   pays ~50% more an instruction), Windows 3.1 at 92-95% there; the same
   day the queue without branches and one-lookup descriptor reads, the
   clocks unchanged: 88-89%, and Windows 3.1 at 100% once settled (the
   97-98% and 92-95% were read in its first minute; core 1 ~99%, protected
   mode's segment loads 0.6 points cheaper the same day: CLAUDE.md; the
   rest an open item). Left: that, and
   the ISA bus's video memory (the 286 has no slow window: TOPBENCH's
   video test 2x fast at 12 MHz; not done 2026-12-22: the 386's charge per
   access would go into the 286's hottest path, so off the boards only,
   and it wants TOPBENCH's runs to fit, which are on the Linux PC).

3. **Profile the MaTouch during Wolfenstein 3D gameplay.** Repeat a fixed
   shareware gameplay sequence with PC speaker, AdLib and Sound Blaster output
   in turn. Measure guest pace and PCM underruns, separate CPU from VGA and DMA
   costs, and compare screenshots and audio before keeping an optimization.

4. **Validate the external AT BIOS path.** Use `PC_BIOS` in
   `components/ibmpc/host` with a locally supplied compatible ROM. Check POST,
   keyboard controller and disk enumeration, and compare a floppy and hard-disk
   boot with the built-in BIOS path. Record BIOS model and checksum without
   adding the ROM to Git. 2026-12-22: none among the user's software (the
   Drive's PC folder is TOSEC's 2012 set alone, no firmware in its 1,826
   files): waiting for the user's ROM.

5. **800 x 600 on the boards: the Video Seven there too?** The user asked
   for 800 x 600 x 16 for Windows (2026-12-02). sdlpc's 386 has it since
   2026-12-04 through the Video Seven VGA (CLAUDE.md, "The Video Seven
   VGA": SUPERVGA.DRV at 800 x 600 x 16, V7VGA.DRV up to 1024 x 768 x 256),
   compiled out of the boards with the 386 (`PC_V7`). On the boards' AT:
   `PC_V7` there would cost 1 MB of PSRAM for the card and picture copies
   of up to 768 KB a frame in the 256-colour modes; SUPERVGA.DRV wants only
   mode 62h (planar, 60,000 bytes a plane: 256 KB would do). To find out:
   whether SUPERVGA.DRV runs in Standard Mode on the 286 (V7VGA.DRV has 386
   instructions), the boards' speed at 800 x 600 (the MaTouch's panel shows
   it one to one, the Tab5 scales it). The user's call before doing it.
   Small to medium.
   Done for the Tab5 2026-12-22 (the user's go-ahead; CLAUDE.md, "The Video
   Seven VGA"): SUPERVGA.DRV runs in Standard Mode on the 286; the Tab5's
   AT has "Video 7" (1 MB, 4 MB of PSRAM with the copies), Windows 3.1 at
   800 x 600 x 16 at 90% (before the queue's rewrite, item 2). Left: the MaTouch (8 MB
   of PSRAM; 256 KB would do for SUPERVGA.DRV's mode 62h if the card's
   size were a setting: the BIOS assumes 1 MB in several places).

6. **An 80486, in sdlpc (none on the boards).** The user asked for it
   (2026-12-19): a 486 beside the 386 on sdlpc's Machine row, the SX-25,
   DX-33 and DX2-66 (`../sdlpc/TODO.md` 7), the boards' firmware as it is.
   Done 2026-12-19 (CLAUDE.md, "The 486"): the core's part in x386.c
   (BSWAP, XADD, CMPXCHG, INVD, WBINVD, INVLPG, CPUID on the DX2; CR0's NE,
   WP, AM, NW, CD; EFLAGS' AC and ID; the alignment check; #MF; the FPU on
   the chip), the 486's clocks, an 8 KB cache's tags and a write buffer
   for its time (TOPBENCH within the database's 486s), the machine's part
   (`pc.c`: the bus, the names; the POST turns the cache on), the
   debugger's 32-bit view and the disassembler's 32-bit forms (esp32emu's
   `x86_dbg.c`, `x86_dis.c`), `host/tests/i486.S`. Windows 3.1 in 386
   Enhanced Mode runs on it, the DX2-66 at 100% on the Pi 5 (61-64% of a
   core).
   Windows for Workgroups 3.11 and DOOM 1.1 (DOS/4GW) run too (CLAUDE.md,
   "The 486"; two machine faults found on the way and fixed: the PIC's
   withdrawn requests, 15 MB's last 64 KB).
   DOOM's speed checked (2026-12-19, CLAUDE.md "The 486"): DOOM 1.9's
   benchmark (demo3) 27.2 fps on the DX2-66, real ones 24.7-34.6 with VLB
   video: the clocks stand. The status line's instruction count across
   faults fixed the same day (`run_n`).
   Done 2026-12-20: added 486 FPU memory operand alignment checks (`#AC` in
   `esc_fpu()`), `PTE_PCD` (page-cache disable) tracking in `tlb_t` /
   `rd_slow()` / `read_uncached()`, and verified live 80486DX2 32-bit
   `emudbg` pause/regs/step against `sdlpc`.
   Done 2026-12-26: added `CR4` (`CR4.VME`, `CR4.PVI`, `#GP(0)` on reserved
   bits, `#UD` on non-DX2), `EFLAGS.VIF`/`VIP`, `CPUID` leaf 1 VME bit, and
   VME/PVI handling for `CLI`, `STI`, `PUSHF`, `POPF`, `IRET`, and `INT n`
   via the 32-bit TSS interrupt redirection bitmap (`esp32emu` `x386.c`,
   checked by `i486.S` on DX2/DX and `vme.S` 8/8 OK, `v86.S` 6/6 OK).
   Left: interactive VS Code stepping, a jump into a line's end. Small to medium.

7. **Windows 95 on the 486, and a CD-ROM (sdlpc's; none on the boards).**
   Done 2026-12-21: Windows 95 RTM installed on the DX2-66 (`WIN95V7.hdd`,
   `WIN95VGA.hdd` in `~/sdlemu/pc`; the BIOS's INT 68h probe and the DOS
   window's text through the VGA aperture fixed), and an ATAPI CD-ROM on
   the secondary IDE channel (`atapi.c`, CLAUDE.md "The CD-ROM"; on the 386
   and 486 there from power-on, empty, since 2026-12-22, for Windows 95, 98,
   NT 3.51 and NT 4.0, the user's request): MS-DOS
   with UDVD2 and SHSUCDX or MSCDEX, Windows 95 through MSCDEX and through
   its own driver (ESDI_506, after Add New Hardware: `WIN95CD.hdd`,
   sdlemu's `pc-win95-cd` smoke test). `hdc.c`'s IDENTIFY no longer starts
   itself again after its data was read.
   Left:
   - Done 2026-12-21: Windows 95's C: in protected mode (32-bit file system
     and paging, RTM's and OSR 2.5's): the CMOS's hard disk types set at
     POST, the AT's INT 13h writing the task file (CLAUDE.md, "Windows 95's
     own disk driver").
   - Done 2026-12-21: Windows 95 OSR 2.5 (4.00.950 C, Internet Explorer
     4.72) set up from archive.org's Win95AllinOneIso `Win95OSR25.iso`
     through the CD-ROM (`WIN95OSR25.hdd`, sdlemu's `pc-win95-osr25`).
   - Done 2026-12-21: an NE2000 (300h, IRQ 3) on usernet, sdlpc's Network
     row (CLAUDE.md, "The NE2000"): DOS's packet driver and mTCP, Windows
     95's TCP/IP by DHCP and Internet Explorer 4.
   - Done 2026-12-21: 31 and 63 MB of extended memory on the 386DX and 486
     (CLAUDE.md, "The 386": memory past 16 MB; INT 15h E801h and E820h).
   - Done 2026-12-21: Windows 98 SE on the 486 with 64 MB (its CD and key:
     the user's; CLAUDE.md, "Windows 98 SE"): Setup with `/NM` (its 66 MHz
     check took the 486 for a Cyrix: DIV's flags, fixed 2026-12-22, `/NM`
     no longer needed), the NE2000 with
     DHCP and ping, restart and shutdown (POST's vector table, the lessons).
     A: and B: out of MS-DOS compatibility mode since 2026-12-22 (the
     BIOS's diskette service at INT 40h turning the motor on, as HSFLOP's
     probe wants: CLAUDE.md, "Windows 98 SE").
   - Done 2026-12-26: Audio CDs (CUE/BIN) in `atapi.c` and `sdlpc`: single-
     and multi-BIN `.cue` parsing (`AUDIO`, `MODE1/2048`, `MODE1/2352`,
     `MODE2/2352`, `PREGAP`, `INDEX 00/01`), multi-track `READ TOC` (`0x43`),
     live `READ SUB-CHANNEL` (`0x42`), `PLAY AUDIO (10)` (`0x45`), `PLAY
     AUDIO MSF` (`0x47`), `PAUSE/RESUME` (`0x4B`), `STOP PLAY/SCAN` (`0x4E`),
     `MODE SENSE/SELECT(10)` audio control page `0x0E` (L/R volume) and
     capabilities page `0x2A`, and 44.1 kHz stereo CD-DA mixing in
     `speaker.c` (`atapi_audio_test`: 34/34 checks). Left: the NE2000 on
     the boards.
8. **Windows NT 4.0 on the 486 (sdlpc's; none on the boards).** The user's
   request (2026-12-21): try Windows NT 4.0 from archive.org's
   https://archive.org/details/win-nt-4-en-sp-6.-nt-4-alive (English, Service
   Pack 6), on the DX2-66 with 31-63 MB, the Video Seven, the CD-ROM and the
   NE2000. NT asks more of the machine than Windows 9x: after NTDETECT (the
   BIOS's INT 15h E820h/E801h, INT 13h, the equipment) its own drivers run
   everything, ATAPI.SYS (the hard disk and the CD on both channels:
   `hdc.c`'s and `atapi.c`'s registers, IRQ 14/15, no BIOS), the HAL's
   PIC, PIT and RTC, the NE2000 through its own NDIS driver; the CPU in
   ring 0/3 protected mode with paging only (no V86 but for its NTVDM).
   Ways in: `WINNT /B` from MS-DOS with the CD drivers (no boot floppies),
   or the CD's boot floppies if it has images. Note what it trips on and
   fix that in the machine, as with Windows 95 and 98.
   Done 2026-12-22 (CLAUDE.md, "Windows NT 4.0"): `WINNT /B` from MS-DOS
   installed it with no emulator change; the Video Seven needed four for
   1024 x 768 x 256 (the chip 7152h and the board word, the extensions left
   open after the card's modes, the split banks' planar units, the mode
   set's reset); the NE2000 by DHCP, the gateway pinged. sdlemu's
   `pc-nt4` smoke test since the same day.
9. **Windows NT 3.51 on the 386DX (sdlpc's; none on the boards).** The
   user's request (2026-12-22), as given:

   For the sdlpc emulator, use Windows NT 3.51 English x86 as the target OS.

   Installation media:
   https://archive.org/details/ntwks-351_202210

   Service Pack 5:
   https://archive.org/details/sp-5-351-a

   Use NTWKS351.ISO and SP5_351I.EXE (Intel x86).

   Target configuration:
   - 80386DX at 33 MHz
   - 32 MB RAM
   - VGA
   - IDE hard disk
   - CD-ROM

   Inspect existing sdlpc support and identify any hardware compatibility
   gaps preventing NT 3.51 installation or boot.

   Install NT 3.51, then apply SP5. Verify the system reaches the desktop
   and reports Service Pack 5.

   Preserve the original installation media and document any emulator
   changes.
   Done 2026-12-22 (CLAUDE.md, "Windows NT 3.51"): one emulator change,
   in esp32emu's 386 core: TF traps after each round of a REP, as the D1
   stepping and later do (Setup took our 386 for a B1, "an old revision on
   which Windows NT cannot run"); `host/tests/trace.S` checks it. `WINNT
   /B` from MS-DOS, the NE2000 by DHCP as with the other Windows (the
   user's wish), SP5 (`SP5_351I -d`: its folders), winver "Version 3.51
   (Build 1057: Service Pack 5)", 32,184 KB, "80386-D1". The media
   read-only in `~/Development/pc-dl/winnt351-2026-12-22/`; sdlemu's
   `pc-nt351` smoke test. Setup's "netcard parameters are not verifiably
   correct" for the NE2000 is gone (the same day: a remote DMA command
   with no bytes to move sets RDC, as the DP8390 does). The 286's TF
   traps each round of a REP too since the same day (x86.c: `trace.S`
   0 BADs there).
10. **Pentium (P54C, sdlpc's; none on the boards).** Done 2026-12-26/27
   (CLAUDE.md, "The Pentium"): `X86_PENTIUM` (`0x052C`) in `esp32emu`'s
   `x386.c` (`RDTSC` + `CR4.TSD`, `RDMSR`/`WRMSR` for TSC and MC MSRs,
   `CMPXCHG8B`, `CR4.PSE` 4 MB pages including `quiet_xlate()` for
   `emudbg`, CPUID leaf 1 `0x01BF`, write-back D-cache hits, zero-penalty
   base+index AGU and prefix decode, Pentium `REP` string and `MUL`/`IMUL`
   clocks; `CR4` and `VIF`/`VIP` exposed in `x86_dbg.c`); `sdlpc`'s
   Pentium 75 / 100 / 120 MHz machine. Checked: `pentium.S` (17/17 OK),
   `vme.S`, `fpu387.S`, `paging.S`, `pm32.S`, `v86.S`, `bus386.S`,
   TOPBENCH 0.40c (P75 263, P100 292, P120 310), Windows 98 SE and Windows
   NT 4.0 SP6a (4 MB PSE kernel pages, DHCP, CD-ROM), and sdlemu's
   `pc-pentium` smoke test on Pi 5 (100% real time at 75/100/120 MHz).
11. **Sound Blaster 16 (sdlpc 386+; XT/AT and boards stay SB 2.01).** Done
   2026-12-27: `pc_config_t.sb16` (`sound.c`, `dma.c`, `speaker.c`,
   `sdlpc/src/main.c`): DSP 4.05 (`0x41`/`0x42` Hz rate, `0xB0`–`0xBF`
   16-bit DMA on ch 5, `0xC0`–`0xCF` 8-bit DMA on ch 1, mono/stereo,
   signed/unsigned, `0xD5`/`0xD6`/`0xD9` 16-bit pause/continue/exit,
   `0xE3` copyright string, `0xF3` 16-bit IRQ), CT1745 mixer (`224h`/`225h`,
   master/voice/FM L/R volume, SB Pro aliases, IRQ `0x80`, DMA `0x81`, IRQ
   status `0x82`), YMF262 OPL3 stereo FM (`opl3.c`: 18 ch, 4-op pairs, 8
   waveforms, bank 0/1 at `388h-38Bh`/`220h-223h`), MPU-401 UART MIDI
   (`330h`/`331h`), separate 8-bit/16-bit IRQ ack (`22Eh`/`22Fh`), and
   stereo `sound_sample()`. Checked: `sb16_test` (129/129 checks),
   `sound.S` (SB 2.01 / OPL2 regression, all OK), `atapi_audio_test`
   (34/34), and Pi 5 `pc-win98` / `pc-pentium` smoke tests.
