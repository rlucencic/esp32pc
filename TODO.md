# esp32pc roadmap

Proposed work in priority order. See [Building](README.md#building) and the [architecture notes](docs/architecture.md) for the current project.

1. **An 80386: a 386DX at 20 MHz on the Tab5, at 33 MHz in sdlpc.** The user
   asked for it (2026-12-03): the MaTouch builds stay as they are; the Tab5
   and sdlpc get a 386 on the PC/AT's Processor row, the Tab5 a 386DX-20 (if
   that's too slow, a 386DX-16 or a 386SX-16), sdlpc a 386DX-33
   (`../sdlpc/TODO.md` 1). The S3 has neither the speed nor the memory. What
   it opens: Windows 3.1's 386 Enhanced Mode, EMM386, DOS extenders (DOS/4GW,
   CWSDPMI) and the games that want a 386.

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
     Left: the 387's IE on unnormals and pseudo-NaNs (the 287 takes them),
     its clocks (with the time step), the board's Coprocessor row.
   - **Time and addresses**: the 386's clocks (Intel's 386DX tables); the
     DX's 32-bit bus (a misaligned doubleword two transfers), the SX's
     16-bit one (every doubleword two, its code 16 bits at a time); wait
     states as such boards had, a speed test (Landmark, Norton SI, CheckIt)
     read against published figures for the real machines, as the AT's
     were. The SX addresses 24 bits (the page table as it is); the DX 32:
     above 16 MB to the bus, but the top 64 KB of 4 GB the ROM (its reset at
     FFFFFFF0h); the A20 gate on the physical address.
   - **Speed and size**: a run loop of its own (`run_386()`, the 286's left
     as it is), its 16-bit paths as quick (DOS's code, in real and V86
     mode), in the P4's internal RAM if it fits beside `run_286()` (~43 KB;
     ~135 KB was free in October). The 386 compiled only where it's offered
     (chosen in `x86.h` as `X86_HOT` is: the P4, the host and sdlemu, not
     the S3), so the MaTouch's code and instruction cache stay as they are.
     The debugger's 32-bit registers (`x86_dbg.c`), the disassembler's 32-bit
     forms (`x86_dis.c`; esp32emu-vscode assumes 2-byte stack rows and
     10-byte instructions).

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

   The choices: the Tab5's `s_at` in `main/settings.c` gains `{ X86_80386,
   20000, "80386DX\n20 MHz" }` with the AT's memory rows ("with a 387" in the
   status line); the MaTouch's lists stay; sdlpc's own `src/settings.c` gains
   `{ X86_80386, 33000, "80386DX\n33 MHz" }`.

   The speed decides the Tab5's. The 286 at 12 MHz takes 70% of core 1 in the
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

2. **Profile the MaTouch during Wolfenstein 3D gameplay.** Repeat a fixed
   shareware gameplay sequence with PC speaker, AdLib and Sound Blaster output
   in turn. Measure guest pace and PCM underruns, separate CPU from VGA and DMA
   costs, and compare screenshots and audio before keeping an optimization.

3. **Validate the external AT BIOS path.** Use `PC_BIOS` in
   `components/ibmpc/host` with a locally supplied compatible ROM. Check POST,
   keyboard controller and disk enumeration, and compare a floppy and hard-disk
   boot with the built-in BIOS path. Record BIOS model and checksum without
   adding the ROM to Git.

4. **800 x 600 in 16 colours: a Super VGA mode, for Windows.** The user asked
   for it (2026-12-02). IBM's VGA stops at 640 x 480 x 16, and Windows 3.0's
   disks have no 800 x 600 driver: its list has VGA, 8514/a (1024 x 768, a
   separate accelerator card) and Video Seven (640 x 480 x 256 through that
   chip's own registers). The plan:
   - Our BIOS: VESA's INT 10h AX=4F00h (controller info), 4F01h (mode info),
     4F02h/4F03h (set and get the mode), with mode 102h (and the older 6Ah)
     as 800 x 600 x 16. It's planar like mode 12h, 60,000 bytes a plane: our
     256 KB holds it, and the CRTC, sequencer and graphics registers are
     programmed from a parameter table like the others (`bios_vga.c`).
   - The picture: check that `vga.c` and `video.c` draw an 800-wide,
     600-line frame from those registers (the line buffers, the picture
     copies' size, the presenter's scaling). The MaTouch's 1024 x 600 panel
     shows it one to one, the Tab5 scales it.
   - The driver: Windows 3.1's SUPERVGA.DRV (800 x 600 x 16 through VESA),
     from the same TOSEC set (Windows v3.1, 6 disks), installed onto MS-DOS
     6.22 as Windows 3.0 was (CLAUDE.md, Testing), Super VGA chosen in its
     Setup, run in Standard Mode. Whether that driver also runs under 3.0 is
     worth a try.
   - Checked by: a test program setting 102h and drawing (`host/tests`), then
     Program Manager at 800 x 600 on the host, the Tab5 and the MaTouch, with
     the speed on the MaTouch (more pixels to fetch and draw).
   Medium.
