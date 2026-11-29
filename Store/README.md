# Store UI (rebuild)

A from-scratch rewrite of the HB-Store front end (`basic_6/`), modelled on the current pkg-zone.com design:
the curved, infinitely looping cover rail, mono labels, the "now" panel, the ANY / PS4 / PS5 segment and the
atmospheric backdrop that tints with the selected app's category.

| Screen | What it does |
|---|---|
| Home | Rail of every app (newest first). D-pad or left stick scrolls, L1/R1 jump five, L2/R2 switch ANY / PS4 / PS5, ✕ opens the app, □ downloads + installs straight from the rail, △ searches, ○ clears a search. |
| Search (△) | On-screen keyboard that filters the rail live by name, title ID, author or category. ✕ types, □ deletes, L1/R1 browse the results, R2 opens the best match, ○ closes. |
| App page (✕) | The cover flies from the rail into place. Meta grid, **Download & install** (the button becomes the progress bar: speed, bytes, then install %), Cancel, "More from author", About / Details tabs (L1/R1), ↑/↓ for the previous / next app without going back. |

Downloads run in the background (up to three at a time) with progress on the rail cards and a toast when an
install lands. Options exits.

## How it is built

- **No new shaders.** Retail Piglet has no GLSL compiler, so the renderer (`src/gfx.c`) uses only two programs
  that already ship precompiled in this repo: `font_vs/fs` (colour × alpha mask) and `coverflow_vs1/fs1`
  (RGBA texture × alpha). One alpha atlas holds the glyphs, rounded-rect masks and a soft glow, so text, boxes,
  gradients, strokes and glows all batch through the first program; covers use the second with a CSS-style
  perspective projection, which is how the rail gets its 3D curve.
- Text: stb_truetype with the site's fonts (Inter Tight 400/560/640, JetBrains Mono), CJK/Thai fallback to
  the fonts the old Store already shipped. Images: stb_image.
- Data: `store.db` (same file, same hash check: `api.php?db_check_hash=true`), PKGs from the `package` column
  (`download.php?tid=`), covers from the `image` column, cached at `picpath` so covers older Store builds
  already downloaded are reused.
- Install: the same BGFT sequence as the old `installpkg.c`.

```
src/app.c            screens, input, animation (all of the UI)
src/gfx.c            renderer on the precompiled shaders
src/catalog.c        store.db -> apps, search
src/covers.c         cover cache, download, decode on worker threads, GPU upload/eviction
src/tasks.c          download -> install jobs
src/boot.c           settings.ini, store.db sync, catalog load
src/net.c            libcurl helpers
src/platform_ps4.c   OpenOrbis: modules, pad, Piglet, BGFT/AppInstUtil
src/platform_sdl.c   desktop preview (SDL2 + GL 2.1)
```

## Build for the console

```bash
docker build --platform linux/amd64 -t store-ps4 tools/ps4-build
docker run --rm --platform linux/amd64 -v "$PWD":/src store-ps4 make -C /src/store
```

This builds `Store-Loader/eboot.bin`, `store/homebrew.elf` and
`store/IV0002-NPXS39041_00-STOREUPD00000000.pkg` (publish it as `Store-R2.pkg`). Existing installs pick up a
new UI through Store-Loader's self-update: `update/homebrew.elf`, `homebrew.elf.sig` and `remote.md5` on the
CDN, signed with the Store's RSA key when Secure_Boot is on.

## Preview on a Mac / Linux desktop

```bash
make -f Makefile.desktop
./build-desktop/store                      # syncs from api.pkg-zone.com like the console
STORE_DB=/path/to/store.db ./build-desktop/store   # offline
```

Keys: arrows, Enter = ✕, Esc = ○, T = △, S = □, Q/E = L1/R1, 1/3 = L2/R2, F12 = screenshot; a game controller
works too. Downloads and installs are simulated unless `STORE_REAL_DOWNLOADS=1`. `--script "w2 R R X w1 shot:a.png q"`
drives the pad for automated screenshots.
