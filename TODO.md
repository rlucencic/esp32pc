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
