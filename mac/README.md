# Mosaico Deck (macOS menu bar app)

Native Swift/SwiftUI menu bar application for Mosaico Deck, the ESP-Mosaico music monitor and controller.

## Build and run

The app icon is bundled from `Assets/AppIcon.icns` (optimized 16–1024px macOS icon set); `Assets/AppIcon-1024.png` is the compressed source artwork.

From `mac/` in the Mosaico Deck repository:

```bash
./scripts/build_app.sh
open build/MosaicoDeck.app
```

The app runs as a menu bar accessory (`LSUIElement`), advertises itself on Bonjour as `_mosaico-deck._tcp` on port `19780`, and automatically discovers/pairs Mosaico devices. Click the menu bar icon to open the now-playing panel:

- album cover, title, artist, album, progress, elapsed/total time
- non-blocking metadata/artwork/lyrics fetching so polling and lyric timing stay responsive
- play/pause, previous, next
- system volume slider
- paired Mosaico device status, pairing approval prompt, unpair and device power-off controls
- the menu bar icon is an adaptive monochrome waveform badge (white on dark menu bars, black on light) with a compact status dot at the bottom-right that shows the Mosaico connection state:
  - green: connected
  - yellow: searching / waiting for device
  - orange: pairing approval pending
  - red: server/listener error

Supports **Auto / NetEase Cloud Music / 波点音乐 (Bodian Music)** source selection from the Mosaico device settings (the desktop panel keeps control focused on playback and device connection).

- NetEase: playback state/queue/lyrics/artwork are read from the local NetEase desktop client; track selection uses `orpheus://` direct-play with a media-key fallback.
- 波点音乐: playback state, current song, queue, cover and lyrics are read from the local client's cache/log (`songDB.db`, `bdlog`, `artwork_cache`, Kuwo lyric API); playback controls target the client directly through MediaRemote app commands (with media-key fallback). Since Bodian has no direct-play URL scheme, the Mosaico playlist tab is hidden while it is the active source.
- Cover updates are staged: the new track metadata can arrive first, but the previous cover stays on screen and on the panel until the new artwork has been fetched and decoded.
- macOS may ask once to allow access to NetEase's application data; click Allow.
- Panel design follows the ui-ux-pro-max dark OLED palette (deep midnight background, indigo borders, green accent, accessible labels and pressed/hover states). Menu bar contrast follows the ui-ux-pro-max contrast guidance: the glyph uses the menu bar's effective appearance and the status dot is paired with a dark outline plus tooltip/status text so it is not conveyed by color alone.

## HTTP / WebSocket endpoints

- `GET /health` — host, active source, paired client count
- `GET /state` — current wire snapshot JSON
- `GET /artwork/<hash>` — resized 120/480 JPEG cover
- `GET /glyphs/<hash>` — binary CoreText glyph pack (`MGPK`)
- `WS /ws` — device state pushes and command channel (`play_pause`, `previous`, `next`, `set_volume`, `queue_*`)

## Device pairing / discovery

- The firmware discovers the Mac via mDNS/Bonjour `_mosaico-deck._tcp` and also reconnects to its last paired host/port from NVS.
- On first connection the device sends a `hello` message; the Mac app auto-pairs the first device and returns a pairing token stored in device NVS and macOS UserDefaults.
- If a different device tries to pair while one is already paired, the menu bar panel shows an allow/deny prompt. Reconnects with the saved token are automatic.
