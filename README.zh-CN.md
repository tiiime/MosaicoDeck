<p align="center">
  <img src="docs/images/app-icon.png" width="128" alt="Mosaico Deck app icon">
</p>

<h1 align="center">Mosaico Deck</h1>

<p align="center">
  ESP-Mosaico 音乐监控与控制器 · macOS 菜单栏客户端 + 480×480 设备端应用
</p>

<p align="center">
  <a href="README.md">English</a> · <strong>简体中文</strong>
</p>

Mosaico Deck 把 Mac 上正在播放的音乐实时同步到 Mosaico 设备：支持全屏像素风播放界面、3×3 动态专辑封面墙（点击 Hero 放大直达播放）、全屏专辑背景同步歌词、分页歌单与快捷物理键调音/调亮。项目采用 monorepo 组织，客户端与设备端源码分别放在 `mac/` 和 `mosaico/`。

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

| 播放界面 | 专辑封面墙 |
| :---: | :---: |
| <img src="docs/images/playback.png" width="280" alt="播放界面"> | <img src="docs/images/wall.png" width="280" alt="专辑封面墙"> |
| 全屏专辑封面、像素风曲目信息、分段进度条与动态 EQ | 3×3 动态专辑封面墙，3D 翻面轮换、播放态高亮与点击 Hero 全屏放大 |

| 歌词界面 | 歌单界面 |
| :---: | :---: |
| <img src="docs/images/lyrics.png" width="280" alt="歌词界面"> | <img src="docs/images/queue.png" width="280" alt="歌单界面"> |
| 专辑封面暗幕背景、同步歌词自动换行与居中高亮 | 歌单分页浏览与直接选曲（支持直接切歌的音源） |

## 支持音源

| 音源 | 状态检测 | 封面 / 歌词 | 播放控制 | 歌单 / 封面墙 |
| --- | --- | --- | --- | --- |
| **网易云音乐** | 读取本地客户端状态 | ✅ | `orpheus://` 直达播放 + 媒体键控制 | ✅ 支持歌单选曲与 3×3 专辑封面墙 |
| **波点音乐** (Bodian Music) | 读取本地缓存 / 日志 | ✅ | MediaRemote 定向控制 + 媒体键回退 | 无 URL scheme，自动隐藏歌单与封面墙 |

## 功能特性

- **Mac 菜单栏客户端**
  - 自适应深浅色菜单栏的单色波形图标，右下角小圆点显示设备连接状态
  - 正在播放面板：封面、标题、歌手、专辑、进度、歌词状态、播放/暂停、上一首/下一首、系统音量与音源切换（自动 / 网易云音乐 / 波点音乐）
  - 面板支持「开机启动」开关，并支持 `⌘Q` 退出应用
  - 自动发现与配对 Mosaico 设备，支持断开重连、解绑与设备关机
  - 内置 HTTP / WebSocket 服务（端口 `19780`）、分级封面缩放缓存（含 160×160 封面墙缩略图与去重 manifest）及 CoreText 中日文字形包
- **Mosaico 设备端**
  - **3×3 动态专辑封面墙与设置页（上层 `封面墙 | 设置`）**：从封面页下滑直达无顶部栏的纯封面画廊，在封面墙左滑切到设置页（不支持歌单的音源自动直接显示设置页）；后台按需预取歌单专辑并定时 3D 翻面轮换，正在播放的专辑自动留在墙上并显示像素边框、`NOW` 标识与动态 EQ；点击任意封面触发 **Hero 放大转场动画**，直接放大至全屏播放页并无缝切换高清封面
  - **快捷音量与亮度调节**：按住屏幕左下角物理按键（GPIO61），在屏幕左侧上下滑动调节系统音量、在屏幕右侧上下滑动调节 OLED 屏幕亮度（亮度持久化保存）
  - **快速冷启动与低功耗休眠**：短按顶部按键锁屏进入低功耗模式（关屏 + Wi-Fi 挂起 + light sleep），超过 60 秒自动升级为 deep sleep；快照/字形/封面/当前页面持久化到 NVS，冷启动与深睡唤醒均可直接恢复上次画面并在后台静默重连刷新
  - **未连接提示**：首次未配对或无历史缓存且未连接桌面端时，显示项目二维码与“未连接，请启动桌面端”，扫码可访问 `https://github.com/tiiime/MosaicoDeck`
  - **全屏播放页（中层）**：480×480 像素风无圆角 UI，HUD 自动隐藏；隐藏时点击唤醒，再点击播放/暂停；左右滑动切歌，任意页面长按 0.68 秒锁定 / 解锁
  - **歌词与歌单（下层 `歌词 | 歌单`）**：从封面页上滑进入，左右滑动在歌词与歌单之间切换；顶部双标签快速自动隐藏，歌词支持 UTF-8 宽度自动换行、动态行高与本地时间戳同步
  - **设置页**：播放控制、音量滑块、音源选择（Auto / NetEase / Bodian）、自动锁定时间、重新连接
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

可直接从 [GitHub Releases](https://github.com/tiiime/MosaicoDeck/releases/latest) 下载预构建的 `.irisfw` 固件包；也可以本地构建。本地构建需要 ESP-Mosaico 工具链工作区（包含 ESP-IDF、`submodule/esp-mosaico-utils`、`submodule/esp-mosaico-bsp` 以及准备好的 Raylib Lite 引擎）。请使用 `mosaico.py` 完成模拟、构建和设备安装，不要直接调用 `idf.py flash` 或 `esptool` 写入设备。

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
   - Mac 面板：播放/暂停、上一首/下一首、系统音量滑块、音源选择、设备关机。
   - 设备顶部按键：短按锁屏并进入低功耗模式，再按唤醒；唤醒与冷启动均会先恢复上次画面并后台静默刷新。
   - 快捷调音/调亮：按住屏幕左下角物理按键（GPIO61），在屏幕左侧上下滑动调系统音量，在右侧上下滑动调 OLED 亮度。
   - 设备封面页：轻点唤醒/播放暂停，左右滑动切歌，长按 0.68 秒锁定/解锁。
   - 上层（封面墙 ↔ 设置）：从封面页下滑进入 **3×3 专辑封面墙**（点击任意专辑触发 Hero 全屏放大播放），在封面墙上水平滑切到右侧 **设置页**（波点音乐模式自动隐藏封面墙并直达设置页）。
   - 下层（歌词 ↔ 歌单）：从封面页上滑进入 **歌词页**，水平滑动切换 **歌词 ↔ 歌单**（波点音乐模式自动隐藏歌单）。
6. **设置**：在设置页调整音量、音源、自动锁定时间（关闭 / 10 秒 / 30 秒 / 1 分钟）或重新连接 Mac。

---

[↑ 返回目录](#目录)
