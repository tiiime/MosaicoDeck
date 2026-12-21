<p align="center">
  <img src="docs/images/app-icon.png" width="128" alt="Mosaico Deck app icon">
</p>

<h1 align="center">Mosaico Deck</h1>

<p align="center">
  ESP-Mosaico Music Monitor & Controller · macOS Menu Bar App + 480×480 Device UI
</p>

<p align="center">
  <strong>English</strong> · <a href="README.zh-CN.md">简体中文</a>
</p>

Mosaico Deck streams your Mac's live playback to an ESP-Mosaico device in real time, featuring a pixel-art fullscreen Now Playing view, a 3×3 living Album Cover Wall with Hero zoom transitions, synced lyrics over dimmed album art, a paged playlist, and hardware-button quick volume/brightness gestures. This monorepo contains both the macOS companion app (`mac/`) and the ESP-Mosaico firmware (`mosaico/`).

## Table of Contents

- [Preview](#preview)
- [Supported Sources](#supported-sources)
- [Features](#features)
- [Repository Structure](#repository-structure)
- [Install & Build](#install--build)
  - [1. macOS Client](#1-macos-client)
  - [2. Mosaico Firmware](#2-mosaico-firmware)
- [Usage](#usage)

## Preview

| Now Playing | Album Cover Wall |
| :---: | :---: |
| <img src="docs/images/playback.png" width="280" alt="Now Playing"> | <img src="docs/images/wall.png" width="280" alt="Album Cover Wall"> |
| Fullscreen album art, pixel typography, segmented progress bar & live EQ | 3×3 living cover wall with 3D tile flips, active highlight & Hero zoom-to-play |

| Synced Lyrics | Playlist |
| :---: | :---: |
| <img src="docs/images/lyrics.png" width="280" alt="Synced Lyrics"> | <img src="docs/images/queue.png" width="280" alt="Playlist"> |
| Album art backdrop with darkened scrim, auto-wrapping & centered highlight | Paged queue browsing with direct track selection (for supported sources) |

## Supported Sources

| Source | State Detection | Cover / Lyrics | Playback Control | Queue / Cover Wall |
| --- | --- | --- | --- | --- |
| **NetEase Cloud Music** (网易云音乐) | Reads local client state | ✅ | Direct `orpheus://` playback + media keys | ✅ Direct queue selection & 3×3 Cover Wall |
| **Bodian Music** (波点音乐) | Reads local cache / logs | ✅ | Targeted MediaRemote + media key fallback | No URL scheme; queue & wall auto-hidden |

## Features

- **macOS Menu Bar Client**
  - Adaptive monochrome waveform icon with a live connection status dot
  - Now Playing popover: album artwork, title, artist, album, progress, lyric status, play/pause, previous/next, system volume, and audio source selector (`Auto` / `NetEase` / `Bodian`)
  - Launch-at-login toggle and `⌘Q` quit support
  - Automatic mDNS discovery & pairing for ESP-Mosaico, with reconnect, unpair, and remote power-off
  - Built-in HTTP / WebSocket server (port `19780`), tiered JPEG artwork cache (including deduplicated `160×160` cover wall thumbnails), and on-the-fly CoreText CJK glyph packs
- **Mosaico Device Firmware**
  - **3×3 Living Album Cover Wall & Settings (Top Row: `Cover Wall | Settings`)**: Swipe down from Now Playing to open the edge-to-edge album gallery, and swipe horizontally to reach Settings (sources without queue support open Settings directly); fetches playlist covers on demand and rotates tiles with 3D card-flip animations while pinning the active track with a coral frame, `NOW` badge, and animated mint EQ. Tapping any cover triggers a **Hero zoom transition** straight into fullscreen playback and upgrades seamlessly to 480×480 HD art
  - **Quick Volume & Brightness Gestures**: Hold the bottom-left hardware button (`GPIO61`) and slide vertically on the left half for Mac system volume or on the right half for CO5300 OLED brightness (persisted in NVS)
  - **Fast Cold Boot & Low-Power Sleep**: Short-press the top button to lock and enter low-power sleep (panel off + Wi-Fi suspended + light sleep), escalating to deep sleep after 60 seconds; last snapshot, glyphs, cover, and page are persisted in NVS so both deep-sleep wakes and cold boots restore the last screen immediately while reconnecting silently in the background
  - **Disconnected QR Prompt**: Displays a QR code linking to `https://github.com/tiiime/MosaicoDeck` when unpaired or booted without cached state
  - **Fullscreen Now Playing (Center Row)**: Sharp 480×480 pixel-art OLED UI with auto-hiding HUD (tap to wake, tap again to play/pause), left/right swipe for prev/next track, and 0.68 s long-press anywhere to lock/unlock touch
  - **Synced Lyrics & Playlist (Bottom Row: `Lyrics | Playlist`)**: Swipe up from Now Playing and swipe horizontally between Lyrics and Playlist; the 2-tab header auto-hides quickly; lyrics support UTF-8 width wrapping, dynamic line heights, and local timestamp sync
  - **Settings Deck**: Playback controls, volume slider, audio source switcher (`AUTO` / `NETEASE` / `BODIAN`), auto-lock timer, and reconnect
  - Preserves ESP-Mosaico Vibe Mode / Recovery partitions and High-Speed USB ESP-Iris

## Repository Structure

```text
MosaicoDeck/
├── mac/                 # macOS menu bar client (Swift / SwiftUI)
│   ├── Assets/          # App icon assets
│   ├── Sources/         # AppKit / SwiftUI / source clients / HTTP+WS server
│   ├── scripts/         # Build scripts
│   └── Info.plist
├── mosaico/             # Mosaico firmware source (ESP-IDF + Raylib Lite)
│   ├── components/
│   │   ├── app_game/         # State machine, gestures, protocol, lyrics/queue logic
│   │   └── app_game_runtime/ # Raylib Lite adapter, rendering, networking & pairing
│   ├── main/
│   └── game.sim.json
└── docs/images/         # README preview screenshots
```

## Install & Build

### 1. macOS Client

Download the latest universal `.dmg` from [GitHub Releases](https://github.com/tiiime/MosaicoDeck/releases/latest), or build locally. Requirements: macOS 13+, Swift 5.9+ (Xcode Command Line Tools).

```sh
cd mac
./scripts/build_app.sh
open build/MosaicoDeck.app
```

The built bundle is at `mac/build/MosaicoDeck.app`. To install into `/Applications`:

```sh
cp -R build/MosaicoDeck.app /Applications/
```

### 2. Mosaico Firmware

Download the prebuilt `.irisfw` firmware bundle from [GitHub Releases](https://github.com/tiiime/MosaicoDeck/releases/latest), or build locally. Local builds require the ESP-Mosaico toolchain workspace (pinned ESP-IDF, `submodule/esp-mosaico-utils`, `submodule/esp-mosaico-bsp`, and prepared Raylib Lite Engine). Always use `mosaico.py` for simulation, building, and device updates — never invoke `idf.py flash` or `esptool` directly.

From the `MosaicoDeck` repository root, set the workspace environment variables:

```sh
export MOSAICO_DECK_ROOT="$PWD"
export MOSAICO_WORKSPACE_ROOT=/path/to/esp-mosaico-vibe
```

If `MosaicoDeck/` and `esp-mosaico-vibe/` share the same parent directory, CMake discovers the workspace automatically; otherwise set `MOSAICO_WORKSPACE_ROOT` explicitly. Then run inside the workspace:

```sh
cd "$MOSAICO_WORKSPACE_ROOT"
python mosaico.py game sim --project "$MOSAICO_DECK_ROOT/mosaico"
python mosaico.py game build --project "$MOSAICO_DECK_ROOT/mosaico" --target iris
python mosaico.py iris system-update --project "$MOSAICO_DECK_ROOT/mosaico" --device-id <device-id>
```

`game sim` launches the local 480×480 simulator; `game build` compiles the firmware; `iris system-update` validates compatibility and flashes the device while preserving Vibe Mode / Recovery partitions.

## Usage

1. **Launch the Mac App**: Open `MosaicoDeck.app`. A monochrome waveform icon with a status dot appears in the menu bar (green: connected, yellow: discovering, orange: awaiting pairing, red: error).
2. **Play Music**: Start NetEase Cloud Music or Bodian Music and play a track; the client automatically tracks artwork, metadata, progress, and synced lyrics.
3. **Select Audio Source**: Switch between `AUTO` / `NETEASE` / `BODIAN` in the Mac popover or on the device Settings page (`AUTO` follows whichever source is actively playing).
4. **Connect Device**: Keep your Mac and ESP-Mosaico on the same LAN. The device discovers your Mac via Bonjour (`_mosaico-deck._tcp`), pairs on first connection, and auto-reconnects using the saved token thereafter.
5. **Controls**:
   - **Mac popover**: Play/pause, previous/next, system volume slider, source switcher, and device power-off.
   - **Top hardware button**: Short-press to lock and enter low-power sleep; press again to wake (both wake and cold boot restore the last screen immediately and refresh silently).
   - **Bottom-left hardware button (`GPIO61`)**: Hold and swipe vertically on the left side for system volume, or on the right side for OLED brightness.
   - **Now Playing**: Tap to wake HUD / play-pause, swipe left/right to skip tracks, long-press 0.68 s to lock/unlock touch.
   - **Top Row (Cover Wall ↔ Settings)**: Swipe down from Now Playing to open the **3×3 Album Cover Wall** (tap any album for a fullscreen Hero zoom-to-play), and swipe horizontally to **Settings** (Cover Wall is auto-hidden for Bodian Music).
   - **Bottom Row (Lyrics ↔ Playlist)**: Swipe up from Now Playing for **Synced Lyrics**, and swipe horizontally to **Playlist** (auto-hidden for Bodian Music).
6. **Settings**: Adjust volume, audio source, auto-lock timeout (`OFF` / `10s` / `30s` / `60s`), or reconnect to your Mac from the Settings page.

---

[↑ Back to Top](#table-of-contents)
