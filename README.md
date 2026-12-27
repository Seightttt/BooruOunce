# BooruOunce (SFW)

<p align="center">
  <img src="assets/thumb.png" alt="BooruOunce banner" width="640"/>
</p>

A booru image board browser for the **Nintendo Switch 2**, written in C++ for
[kaiHEN](https://github.com/ouncebrew/kaihen) homebrew. Browse Safebooru or
Konachan, pick posts from a thumbnail grid, view them full size, and save
the original to your SD card, a local avatar folder, or straight into the
**Nintendo Switch 2 system album**. The original Booru3DS music loops in the
background and can be muted at any time.

This is a port of [Booru3DS](https://github.com/Misakii-P/Booru3DS) by
Misakii-P (MIT), rebuilt for Switch 2: the whole UI is software-rendered
into the default framebuffer, the network stack is mbedTLS over BSD sockets
(one worker thread per transfer), and the 3DS camera trick is replaced by
the system album API (`caps:su`).

## Features

- **Two image boards** — switch between `safebooru.org` and `konachan.net`
  with `MINUS` or the site button (both SFW).
- **Tag search** — the system software keyboard (`swkbd` applet, with the
  built-in on-screen QWERTY as a fallback), up to 100 posts per query.
- **Browse** — 3×4 thumbnail grid beside a large letterboxed view; D-pad,
  left stick, L/R or touch to navigate.
- **Save to SD** (`A` → SD card) — streams the untouched original to
  `sdmc:/switch/booruounce/` with no size limit (nothing large is ever
  held in RAM).
- **Save to avatar folder** (`A` → `Y`) — streams the untouched original to
  `sdmc:/avatars/booruounce/`. This is only a local image export; it does not
  change profile pictures, online accounts, or any other app.
- **Save to album** (`A` → system album) — the original is letterboxed onto
  a 1280×720 canvas and added to the system album via `caps:su`, with the
  source URL embedded in the album entry's user data so every photo can be
  traced back to its post.
- **Search history** — up to 8 queries persist on the SD card and can be
  reopened anytime with `Y` or the history button.
- **Original music** — the Booru3DS `bgm.ogg` is embedded in the NRO and
  looped through Switch 2 audren. Use `ZL` or the bottom-bar sound button to
  toggle it.
- **Touch** — every button, thumbnail and overlay is tappable; coordinates
  map 1:1 to the 1280×720 screen.

## Controls

| Button | Action |
| ------ | ------ |
| A | Open save prompt / confirm "save to SD" / GO in keyboard |
| X | Open keyboard (search) / confirm "save to album" |
| B | Clear tags + front page / cancel prompt / close overlays |
| Y | Search history / confirm "save to avatar folder" in the save prompt |
| ZL | Toggle the original background music |
| MINUS | Switch board (safebooru.org ↔ konachan.net) |
| PLUS | Exit |
| D-Pad | Move selection (±1 / ±3) |
| Left stick | Analog selection (dominant axis) |
| L / R | Previous / next page |
| Touch | Tap buttons, thumbnails, history rows |

## Building

Requires devkitPro with the Switch 2 toolchain: **libounce** (from the
kaiHEN `ounce-devkit` repo), **mbedTLS**, and the Switch portlibs' Vorbis
libraries (`switch-vorbis` / `switch-ogg`):

```sh
export DEVKITPRO=/opt/devkitpro
make
```

Output is `booruounce.nro` — copy it to `/switch/` on the SD card and
launch it from the homebrew menu. `stb_image.h` is vendored in `source/`;
everything else is standard devkitPro toolchain.

## Album caveats

Homebrew cannot write arbitrary files into the album, so album saves go
through `caps:su` (the same service the system screenshot button uses):

- The image is scaled to fit and letterboxed onto a 1280×720 canvas.
- The source URL is stored in the album entry's user data (not visible in
  the album UI, but recoverable from the save data).
- The first album save of an install shows a one-time notice explaining
  this; the flag persists in `sdmc:/switch/booruounce/save.dat`.

## Audio

The original Booru3DS `romfs/bgm.ogg` is embedded in the NRO. At startup it is
decoded with libvorbis and resampled to 48 kHz PCM for audren; the resulting
buffer loops without another download. `ZL` and the `SND ON/OFF` touch button
mute and unmute it. Audio initialization is optional, so the browser remains
usable if audren or the bundled asset is unavailable.

## Two different providers

That way, if one API falls or becomes outdated, the other serves as a
backup. In this case, Konachan is the backup, as it holds less images than
Safebooru.

NO PLAN IS MADE TO SUPPORT OTHER PROVIDERS. We plan to keep this app fully
SFW in order to comply with Universal-DB's guidelines. If you want to fork
the repo and add your own provider support; you're free to do so.

## Credits

- [Booru3DS](https://github.com/Misakii-P/Booru3DS) by Misakii-P — the
  original 3DS app this port is based on (MIT).
- [stb_image](https://github.com/nothings/stb) — JPEG/PNG/BMP decoding.
- [mbedTLS](https://github.com/Mbed-TLS/mbedtls) — TLS for the Switch 2
  network stack.
- devkitPro, libounce/kaiHEN, libnx-style runtime.

## License

MIT — see [LICENSE](LICENSE). Copyright stays with Misakii-P as the
original author; the Switch 2 port derives from that codebase.
