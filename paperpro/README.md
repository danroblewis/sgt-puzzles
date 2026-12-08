# Paper Pro front end

A front end for the reMarkable Paper Pro (1620×2160 e-ink, OS 3.29), run by
[AppLoad](https://github.com/asivery/rm-appload) as an external app with a
`qtfb` framebuffer. All the puzzles are in one binary (`COMBINED`).

- `paperpro.cpp`: the front end. QPainter draws into the shared framebuffer.
  Colour (default): each puzzle's saturated colours move to the six colours
  the colour e-ink shows without dithering (`eink.h`); the rest are greys.
  Grey: each colour's luminance. The puzzle background is white. Symbols
  hatches each coloured fill with a black pattern per colour. Both are
  toggles in the bottom row, saved in `$PUZZLES_SAVE_DIR/settings`.
- `eink.h`: the e-ink palette (red, yellow, green, cyan, blue, magenta),
  its hatch patterns and symbols. Shared with Tincture.
  No animations or flashes (`midend_skip_animations`, added to `midend.c`).
  Partial e-ink updates per move, a full refresh on a new game or a menu.
- `qtfb.h`, `qtfb.cpp`: a small client for AppLoad's qtfb socket protocol.
- `build.sh`: builds with the official Paper Pro SDK (3.29.1.0) in an arm64
  container and packs `build-paperpro/sgt-puzzles-paperpro.tar.gz`.
- `run-tests.sh`: runs `tests/*.txt` (scripts of taps, long presses, drags,
  keys and screenshots) on the device binary inside the container, using the
  SDK sysroot's loader and Qt. Screenshots go to `build-paperpro/shots/`.
- `fake-appload.py`: a stand-in for AppLoad's qtfb server, to test the
  socket protocol off the tablet.

Quit: Puzzles (top left) → Quit saves the game and exits; AppLoad closes
the window. AppLoad's swipe down from the top centre works too.

Controls: a tap is a left click, a long press (0.45 s) is a right click, a
drag is a drag; "Tap = right click" makes every tap a right click. The keys a
puzzle asks for (digits, Clear, ...) appear as a keypad. Each puzzle's game is
saved after every move in `$PUZZLES_SAVE_DIR`.

Install: unpack the tarball into `/home/root/xovi/exthome/appload/`, then
reload AppLoad.
