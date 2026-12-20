<p align="center">
  <img src="docs/images/app-icon.png" width="128" alt="Mosaico Deck app icon">
</p>

<h1 align="center">Mosaico Deck</h1>

<p align="center">
  ESP-Mosaico 音乐监控与控制器 · macOS 菜单栏客户端 + 480×480 设备端应用
</p>

Mosaico Deck 把 Mac 上正在播放的音乐实时同步到 Mosaico 设备：显示专辑封面、歌曲信息、播放进度与同步歌词，并支持在 Mac 面板和设备触摸屏上控制播放、切歌、音量和音源。项目采用 monorepo 组织，客户端与设备端源码分别放在 `mac/` 和 `mosaico/`。

## 目录

- [界面预览](#界面预览)
- [支持音源](#支持音源)
- [功能特性](#功能特性)
- [仓库结构](#仓库结构)
- [安装与构建](#安装与构建)
  - [1. macOS 客户端](#1-macos-客户端)
  - [2. Mosaico 设备端](#2-mosaico-设备端)
- [使用步骤](#使用步骤)

## 界面预览

| 播放界面 | 歌词界面 | 歌单界面 |
| :---: | :---: | :---: |
| <img src="docs/images/playback.png" width="240" alt="播放界面"> | <img src="docs/images/lyrics.png" width="240" alt="歌词界面"> | <img src="docs/images/queue.png" width="240" alt="歌单界面"> |
| 全屏专辑封面、歌曲信息与进度条 | 同步歌词自动换行、自动滚动与高亮 | 歌单分页浏览与直接选曲（支持直接切歌的音源） |

## 支持音源

| 音源 | 状态检测 | 封面 / 歌词 | 播放控制 | 设备端歌单 |
| --- | --- | --- | --- | --- |
| **网易云音乐** | 读取本地客户端状态 | ✅ | `orpheus://` 直达播放 + 媒体键回退 | ✅ 支持直接选曲 |
| **波点音乐** (Bodian Music) | 读取本地缓存 / 日志 | ✅ | MediaRemote 定向控制 + 媒体键回退 | 无 URL scheme，自动隐藏歌单 |

## 功能特性

- **Mac 菜单栏客户端**
  - 自适应深浅色菜单栏的单色波形图标，右下角小圆点显示设备连接状态
  - 正在播放面板：封面、标题、歌手、专辑、进度、歌词状态、播放/暂停、上一首/下一首、系统音量
  - 面板支持「开机启动」开关，并支持 `⌘Q` 退出应用
  - 自动发现与配对 Mosaico 设备，支持断开重连、解绑与设备关机
  - 内置 HTTP / WebSocket 服务（端口 `19780`）、封面缩放缓存与 CoreText 中文字形包
- **Mosaico 设备端**
  - 顶部按键：短按锁屏并进入低功耗模式（屏幕休眠 + 暂停 Wi-Fi + light sleep），再按唤醒；唤醒先显示缓存的旧画面，并立即请求 Mac 刷新最新状态。休眠超过 60 秒自动升级为 deep sleep，并将快照/字形/封面缓存到 NVS，唤醒后先恢复旧画面再刷新
  - 未连接桌面端时显示项目二维码与“未连接，请启动桌面端”提示，扫码可访问 `https://github.com/tiiime/MosaicoDeck` 下载桌面端
  - 480×480 全屏封面页，HUD 自动隐藏；隐藏时点击先唤醒，再点击播放/暂停
  - 任意页面长按锁定 / 解锁；封面页左右滑动切换上一首 / 下一首
  - 上滑/下滑切换设置、播放控制与歌词/歌单页面
  - 歌词 UTF-8 宽度自动换行、动态行高、按行时间戳本地同步
  - 设置页：播放控制、音量滑块、音源选择（Auto / NetEase / Bodian）、自动锁定时间、重新连接
  - 保留 ESP-Mosaico Vibe Mode / Recovery 分区与高速 USB ESP-Iris

## 仓库结构

```text
MosaicoDeck/
├── mac/                 # macOS 菜单栏客户端（Swift / SwiftUI）
│   ├── Assets/          # 应用图标资源
│   ├── Sources/         # AppKit / SwiftUI / 音源客户端 / HTTP+WS 服务
│   ├── scripts/         # 构建脚本
│   └── Info.plist
├── mosaico/             # Mosaico 设备端源码（ESP-IDF + Raylib Lite）
│   ├── components/
│   │   ├── app_game/         # 状态机、手势、协议、歌词/歌单 UI 逻辑
│   │   └── app_game_runtime/ # Raylib Lite 适配、渲染、网络与配对
│   ├── main/
│   └── game.sim.json
└── docs/images/         # README 预览图片
```

## 安装与构建

### 1. macOS 客户端

可直接从 [GitHub Releases](https://github.com/tiiime/MosaicoDeck/releases/latest) 下载最新 DMG；也可以本地构建。要求：macOS 13+、Swift 5.9+（Xcode Command Line Tools）。

```sh
cd mac
./scripts/build_app.sh
open build/MosaicoDeck.app
```

构建产物位于 `mac/build/MosaicoDeck.app`。如需复制到应用程序目录：

```sh
cp -R build/MosaicoDeck.app /Applications/
```

### 2. Mosaico 设备端

设备端需要 ESP-Mosaico 工具链工作区（包含 ESP-IDF、`submodule/esp-mosaico-utils`、`submodule/esp-mosaico-bsp` 以及准备好的 Raylib Lite 引擎）。请使用 `mosaico.py` 完成模拟、构建和设备安装，不要直接调用 `idf.py flash` 或 `esptool` 写入设备。

从 MosaicoDeck 仓库根目录准备环境变量：

```sh
export MOSAICO_DECK_ROOT="$PWD"
export MOSAICO_WORKSPACE_ROOT=/path/to/esp-mosaico-vibe
```

如果 `MosaicoDeck/` 与 `esp-mosaico-vibe/` 位于同一父目录，CMake 会自动发现工作区；否则请显式设置 `MOSAICO_WORKSPACE_ROOT`。随后在工作区中运行：

```sh
cd "$MOSAICO_WORKSPACE_ROOT"
python mosaico.py game sim --project "$MOSAICO_DECK_ROOT/mosaico"
python mosaico.py game build --project "$MOSAICO_DECK_ROOT/mosaico" --target iris
python mosaico.py iris system-update --project "$MOSAICO_DECK_ROOT/mosaico" --device-id <device-id>
```

`game sim` 可启动 480×480 本地模拟器预览界面；`game build` 生成固件；`iris system-update` 会按兼容性检查写入设备并保留 Vibe Mode / Recovery 分区。

## 使用步骤

1. **启动 Mac 客户端**：运行 `MosaicoDeck.app`，菜单栏出现波形图标与连接状态圆点（绿：已连接，黄：搜索中，橙：等待配对，红：错误）。
2. **播放音乐**：启动网易云音乐或波点音乐并播放歌曲；客户端会自动识别当前歌曲、封面、进度与歌词。
3. **选择音源**：在 Mosaico 设备设置页切换 `AUTO` / `NETEASE` / `BODIAN`。`AUTO` 会自动选择当前正在播放的音源。
4. **连接设备**：确保 Mac 与 Mosaico 设备处于同一局域网；设备通过 Bonjour `_mosaico-deck._tcp` 自动发现 Mac 并完成首次配对，之后使用保存的 token 自动重连。未连接时设备封面页会显示项目二维码和“未连接，请启动桌面端”，可扫码前往项目地址下载桌面端。
5. **控制播放**：
   - Mac 面板：播放/暂停、上一首/下一首、系统音量滑块、设备关机。
   - 设备顶部按键：短按锁屏并进入低功耗模式，再按唤醒；唤醒会先展示旧数据并立即刷新。
   - 设备封面页：轻点唤醒/播放暂停，左右滑动切歌，长按 0.68 秒锁定/解锁。
   - 设备页面：上下滑动在封面、设置和歌词/歌单之间切换；歌词页支持自动换行和同步高亮。
   - 歌单页仅在支持直接选曲的音源下显示；波点音乐模式会自动隐藏歌单入口。
6. **设置**：在设备设置页调整音量、音源、自动锁定时间（关闭 / 10 秒 / 30 秒 / 1 分钟）或重新连接 Mac。

---

[↑ 返回目录](#目录)
