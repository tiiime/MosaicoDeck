# Mosaico Deck — Mosaico source

ESP-Mosaico Raylib Lite application for Mosaico Deck. It displays the music currently playing on a paired Mac and lets you control playback, browse supported music queues/lyrics, and adjust Mac volume from the 480x480 touch screen.

## Features

- Top button (GPIO7): short press locks the screen and enters light sleep with Wi-Fi/panel suspended; press again to wake, instantly showing the cached old screen and requesting a fresh host state. After 60 seconds asleep it escalates to deep sleep with EXT1 wake on GPIO7, persisting snapshot/glyphs/cover to NVS so the old screen can be restored first on wake.
- Full-bleed album cover page with auto-hiding HUD; tap once to wake controls, long-press to lock/unlock, swipe left/right for previous/next track.
- Settings page: transport controls, volume slider, source selector (Auto / NetEase / Bodian), auto-lock timeout selector (Off / 10s / 30s / 1min, persisted in NVS) and reconnect button.
- Lyrics page: synchronized lyrics with automatic wrapping, dynamic row heights, frame-accurate local line timing, auto-hiding HUD for full-screen lyrics, left/right swipe to switch Lyrics/Queue when available, and a lighter cover-visible background scrim.
- Queue page: 10 rows per page, large PREV/NEXT pagination buttons and direct track selection for sources that support it (NetEase `orpheus://` direct play); hidden automatically for sources without direct switching (Bodian).
- Wi-Fi connection to the macOS Swift menu bar app (`../mac`): automatic Bonjour discovery (`_mosaico-deck._tcp`), persistent pairing token and reconnect to the last paired host.
- Retains immutable ESP-Mosaico Vibe Mode/Recovery partitions, OTA writer and High-Speed USB ESP-Iris.

## Build / simulate / install

The Mosaico build/simulator/installer tooling lives in an ESP-Mosaico workspace (ESP-IDF + `submodule/esp-mosaico-utils` + `submodule/esp-mosaico-bsp` + prepared Raylib Lite engine). Set `MOSAICO_DECK_ROOT` to this repository and `MOSAICO_WORKSPACE_ROOT` to that workspace; if both directories share a parent, CMake also auto-detects the sibling workspace.

```sh
export MOSAICO_DECK_ROOT=/path/to/MosaicoDeck
export MOSAICO_WORKSPACE_ROOT=/path/to/esp-mosaico-vibe
cd "$MOSAICO_WORKSPACE_ROOT"
python mosaico.py game sim --project "$MOSAICO_DECK_ROOT/mosaico"
python mosaico.py game build --project "$MOSAICO_DECK_ROOT/mosaico" --target iris
python mosaico.py iris system-update --project "$MOSAICO_DECK_ROOT/mosaico" --device-id <device-id>
```

Run the macOS app first: see `../mac/README.md` (`./scripts/build_app.sh && open build/MosaicoDeck.app`).

## Layout

- `components/app_game/`: pure C UI state, gesture rules, queue/lyrics/protocol parsing.
- `components/app_game_runtime/`: Raylib Lite adapter, rendering, Wi-Fi/WebSocket/asset fetching, pairing.
- `main/game_entry.c`: Engine entry point.
- `game.sim.json`: Host simulator source manifest.
