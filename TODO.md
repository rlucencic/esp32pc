# esp32pc roadmap

Proposed work in priority order. See [Building](README.md#building) and the [architecture notes](docs/architecture.md) for the current project.

1. **Check the text cursor's position in the character cell.** The user sees
   DOS's cursor at about 2/3 to 3/4 of the cell's height, where an underline
   cursor should be near the bottom. A real VGA in 80 x 25 text (9 x 16 cells)
   uses lines 0Dh-0Eh; that's our BIOS's mode 3 table too. Lines 0Bh-0Ch (the
   EGA's and MDA's 14-line values) on a 16-line cell would look like what the
   user sees, as would a CGA-style 06h-07h set through INT 10h AH=01h that a
   VGA BIOS would scale to the cell ("cursor emulation", 40:87 bit 0 clear).
   Read the CRTC's 0Ah/0Bh at the MS-DOS 6.22 and FreeDOS prompts (the
   debugger, or the machine card), find who set them (`bios_video.c`,
   `bios_vga.c` AH=01h), and compare `vga.c`'s and `cga.c`'s drawing with the
   cards (row scan line against cursor start/end). Check on the VGA, EGA, CGA
   and Hercules, host and board, by picture. Small.

2. **Make the cursor's blinking steady on the boards.** On esp32pc it blinks
   jerkily and irregularly, on sdlpc steadily. The blink comes from the
   emulated frame count (`vga.c`, `cga.c`: on for 8 frames, off for 8, about
   4.4 Hz at 70 Hz; characters at half that), and the presenter shows only
   the picture copied before its next one (`video.c`), so on the panel the on
   and off times depend on when the presenter happens to ask. Measure first:
   log each presented picture's emulated frame and time on the Tab5 and the
   MaTouch, and compare the on and off durations with sdlpc's. Then decide
   between steadier picture pacing and a blink phase taken at presentation
   time. The picture signature includes the blink phase (`video.c`): keep
   redraws only on changes. Small to medium.

3. **Profile the MaTouch during Wolfenstein 3D gameplay.** Repeat a fixed
   shareware gameplay sequence with PC speaker, AdLib and Sound Blaster output
   in turn. Measure guest pace and PCM underruns, separate CPU from VGA and DMA
   costs, and compare screenshots and audio before keeping an optimization.

4. **Validate the external AT BIOS path.** Use `PC_BIOS` in
   `components/ibmpc/host` with a locally supplied compatible ROM. Check POST,
   keyboard controller and disk enumeration, and compare a floppy and hard-disk
   boot with the built-in BIOS path. Record BIOS model and checksum without
   adding the ROM to Git.

5. **800 x 600 in 16 colours: a Super VGA mode, for Windows.** The user asked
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
