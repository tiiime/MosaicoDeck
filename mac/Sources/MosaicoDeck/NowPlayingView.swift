import SwiftUI
import AppKit

enum Theme {
    static let background = Color(hex: "#0F0F23")
    static let backgroundDeep = Color(hex: "#080814")
    static let primary = Color(hex: "#1E1B4B")
    static let secondary = Color(hex: "#4338CA")
    static let accent = Color(hex: "#22C55E")
    static let onAccent = Color(hex: "#0F172A")
    static let card = Color(hex: "#1B1B30")
    static let cardHi = Color(hex: "#24243D")
    static let muted = Color(hex: "#27273B")
    static let foreground = Color(hex: "#F8FAFC")
    static let mutedForeground = Color(hex: "#94A3B8")
    static let border = Color(hex: "#312E81")
    static let destructive = Color(hex: "#EF4444")
    static let warning = Color(hex: "#F59E0B")
}

extension Color {
    init(hex: String) {
        let cleaned = hex.trimmingCharacters(in: CharacterSet.alphanumerics.inverted)
        var value: UInt64 = 0
        Scanner(string: cleaned).scanHexInt64(&value)
        let r, g, b: Double
        if cleaned.count == 6 {
            r = Double((value >> 16) & 0xFF) / 255.0
            g = Double((value >> 8) & 0xFF) / 255.0
            b = Double(value & 0xFF) / 255.0
        } else {
            r = 1; g = 1; b = 1
        }
        self.init(red: r, green: g, blue: b)
    }
}

private struct PanelCard<Content: View>: View {
    let content: Content
    init(@ViewBuilder content: () -> Content) {
        self.content = content()
    }
    var body: some View {
        content
            .padding(12)
            .background(
                RoundedRectangle(cornerRadius: 14, style: .continuous)
                    .fill(Theme.card)
                    .overlay(
                        RoundedRectangle(cornerRadius: 14, style: .continuous)
                            .stroke(Theme.border.opacity(0.7), lineWidth: 1)
                    )
            )
    }
}

private struct CircleIconButton: View {
    let systemName: String
    let label: String
    var size: CGFloat = 44
    var iconSize: CGFloat = 15
    var prominent: Bool = false
    let action: () -> Void
    @State private var hovering = false
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    var body: some View {
        Button(action: action) {
            Image(systemName: systemName)
                .font(.system(size: iconSize, weight: .bold))
                .foregroundStyle(prominent ? Theme.onAccent : Theme.foreground)
                .frame(width: size, height: size)
                .background(
                    Circle()
                        .fill(prominent ? Theme.accent : (hovering ? Theme.cardHi : Theme.muted))
                        .overlay(
                            Circle().stroke(prominent ? Color.clear : Theme.border.opacity(0.8), lineWidth: 1)
                        )
                )
                .scaleEffect(hovering && !reduceMotion ? 1.04 : 1.0)
        }
        .buttonStyle(PressScaleStyle())
        .onHover { hovering = $0 }
        .accessibilityLabel(label)
    }
}

private struct PressScaleStyle: ButtonStyle {
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .scaleEffect(configuration.isPressed && !reduceMotion ? 0.95 : 1.0)
            .opacity(configuration.isPressed ? 0.85 : 1.0)
            .animation(reduceMotion ? nil : .easeOut(duration: 0.14), value: configuration.isPressed)
    }
}

private struct SoftButtonStyle: ButtonStyle {
    var prominent: Bool = false
    var tint: Color = Theme.secondary
    @State private var hovering = false
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.system(size: 11, weight: .semibold))
            .foregroundStyle(prominent ? Theme.foreground : Theme.mutedForeground)
            .padding(.horizontal, 10)
            .padding(.vertical, 6)
            .background(
                RoundedRectangle(cornerRadius: 8, style: .continuous)
                    .fill(configuration.isPressed ? tint.opacity(0.35) : (hovering ? Theme.cardHi : titleBackground(prominent: prominent)))
                    .overlay(
                        RoundedRectangle(cornerRadius: 8, style: .continuous)
                            .stroke(prominent ? tint.opacity(0.8) : Theme.border.opacity(0.7), lineWidth: 1)
                    )
            )
            .opacity(configuration.isPressed ? 0.85 : 1.0)
            .animation(.easeOut(duration: 0.14), value: configuration.isPressed)
    }
    private func titleBackground(prominent: Bool) -> Color {
        prominent ? Theme.secondary.opacity(0.28) : Theme.card
    }
}

private struct HoverSoftButton: View {
    let title: String
    var prominent: Bool = false
    var tint: Color = Theme.secondary
    let action: () -> Void
    @State private var hovering = false
    var body: some View {
        Button(action: action) { Text(title) }
            .buttonStyle(SoftButtonStyle(prominent: prominent, tint: tint))
            .onHover { hovering = $0 }
    }
}

private enum AudioSourceOption: String, CaseIterable, Identifiable {
    case auto
    case netease
    case bodian

    var id: String { rawValue }

    var title: String {
        switch self {
        case .auto: return "自动"
        case .netease: return "网易云音乐"
        case .bodian: return "波点音乐"
        }
    }

    var subtitle: String {
        switch self {
        case .auto: return "Auto · 自动识别"
        case .netease: return "NetEase"
        case .bodian: return "Bodian"
        }
    }

    var iconName: String {
        switch self {
        case .auto: return "sparkles"
        case .netease: return "music.note"
        case .bodian: return "waveform"
        }
    }

    var accentColor: Color {
        switch self {
        case .auto: return Theme.accent
        case .netease: return Color(hex: "#E83B3B")
        case .bodian: return Color(hex: "#F59E0B")
        }
    }
}

private struct SourceOptionRow: View {
    let option: AudioSourceOption
    let selected: Bool
    let action: () -> Void
    @State private var hovering = false

    var body: some View {
        Button(action: action) {
            HStack(spacing: 8) {
                ZStack {
                    RoundedRectangle(cornerRadius: 6, style: .continuous)
                        .fill(option.accentColor.opacity(selected ? 0.22 : 0.14))
                    Image(systemName: option.iconName)
                        .font(.system(size: 10, weight: .semibold))
                        .foregroundStyle(option.accentColor)
                }
                .frame(width: 22, height: 22)

                VStack(alignment: .leading, spacing: 1) {
                    Text(option.title)
                        .font(.system(size: 11.5, weight: .semibold))
                        .foregroundStyle(Theme.foreground)
                        .lineLimit(1)
                    Text(option.subtitle)
                        .font(.system(size: 9.5, weight: .medium))
                        .foregroundStyle(Theme.mutedForeground)
                        .lineLimit(1)
                }

                Spacer(minLength: 6)

                if selected {
                    Image(systemName: "checkmark")
                        .font(.system(size: 10, weight: .bold))
                        .foregroundStyle(Theme.accent)
                }
            }
            .padding(.horizontal, 8)
            .padding(.vertical, 6)
            .contentShape(Rectangle())
            .background(
                RoundedRectangle(cornerRadius: 8, style: .continuous)
                    .fill(selected ? Theme.secondary.opacity(0.26) : (hovering ? Theme.cardHi : Color.clear))
                    .overlay(
                        RoundedRectangle(cornerRadius: 8, style: .continuous)
                            .stroke(selected ? Theme.accent.opacity(0.45) : Color.clear, lineWidth: 1)
                    )
            )
        }
        .buttonStyle(.plain)
        .onHover { hovering = $0 }
        .accessibilityLabel("\(option.title) \(option.subtitle)")
        .accessibilityAddTraits(selected ? .isSelected : [])
    }
}

struct NowPlayingView: View {
    @ObservedObject var state: AppState
    let onQuit: () -> Void

    private static let appIcon: NSImage? = {
        let fm = FileManager.default
        var candidates: [URL] = []
        if let res = Bundle.main.resourceURL {
            candidates.append(res.appendingPathComponent("AppIcon.icns"))
        }
        if let exe = Bundle.main.executableURL {
            candidates.append(exe.deletingLastPathComponent().deletingLastPathComponent()
                .appendingPathComponent("Resources/AppIcon.icns"))
        }
        let arg0 = URL(fileURLWithPath: CommandLine.arguments[0]).resolvingSymlinksInPath()
        candidates.append(arg0.deletingLastPathComponent().deletingLastPathComponent()
            .appendingPathComponent("Resources/AppIcon.icns"))
        for url in candidates where fm.fileExists(atPath: url.path) {
            if let image = NSImage(contentsOf: url) { return image }
        }
        return NSApp.applicationIconImage
    }()
    @State private var volumeValue: Double = 50
    @State private var volumeDragging: Bool = false
    @State private var sourceMenuExpanded: Bool = false
    @State private var sourceTriggerHovering: Bool = false
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    private var selectedSourceOption: AudioSourceOption {
        AudioSourceOption(rawValue: state.sourceMode) ?? .auto
    }

    private var sourceTriggerTitle: String {
        switch selectedSourceOption {
        case .auto:
            return state.sourceName.isEmpty ? "自动" : "自动 · \(state.sourceName)"
        case .netease:
            return "网易云音乐"
        case .bodian:
            return "波点音乐"
        }
    }

    private func setSourceMenuExpanded(_ expanded: Bool) {
        if reduceMotion {
            sourceMenuExpanded = expanded
        } else {
            withAnimation(.easeOut(duration: 0.16)) {
                sourceMenuExpanded = expanded
            }
        }
    }

    private func formatTime(_ ms: Int) -> String {
        let total = max(0, ms / 1000)
        return String(format: "%d:%02d", total / 60, total % 60)
    }

    private var progressFraction: Double {
        guard state.durationMs > 0 else { return 0 }
        return max(0, min(1, Double(state.currentElapsedMs) / Double(state.durationMs)))
    }

    var body: some View {
        VStack(spacing: 12) {
            header
            artworkCard
            trackInfo
            progressCard
            transportRow
            volumeRow
            launchAtLoginRow

            if let pending = state.pendingPairing {
                pairingCard(pending)
            }

            Divider().overlay(Theme.border.opacity(0.55))
            footer
        }
        .padding(16)
        .frame(width: 344)
        .overlay(alignment: .topLeading) {
            if sourceMenuExpanded {
                ZStack(alignment: .topLeading) {
                    Color.black.opacity(0.001)
                        .contentShape(Rectangle())
                        .onTapGesture {
                            setSourceMenuExpanded(false)
                        }
                    sourceDropdownMenu
                        .padding(.leading, 66)
                        .padding(.top, 60)
                        .transition(.opacity.combined(with: .scale(scale: 0.96, anchor: .topLeading)))
                }
            }
        }
        .background(
            ZStack {
                LinearGradient(colors: [Theme.background, Theme.backgroundDeep], startPoint: .top, endPoint: .bottom)
                RadialGradient(colors: [Theme.secondary.opacity(0.16), Color.clear], center: .topLeading, startRadius: 10, endRadius: 320)
            }
        )
        .preferredColorScheme(.dark)
        .onReceive(NotificationCenter.default.publisher(for: AppState.panelDidHideNotification)) { _ in
            if sourceMenuExpanded {
                sourceMenuExpanded = false
            }
        }
    }

    private var sourceDropdownMenu: some View {
        VStack(spacing: 3) {
            ForEach(AudioSourceOption.allCases) { option in
                SourceOptionRow(
                    option: option,
                    selected: selectedSourceOption == option
                ) {
                    state.setSource(option.rawValue)
                    setSourceMenuExpanded(false)
                }
            }
        }
        .padding(5)
        .frame(width: 178)
        .background(
            RoundedRectangle(cornerRadius: 12, style: .continuous)
                .fill(Color(hex: "#19192F"))
                .overlay(
                    RoundedRectangle(cornerRadius: 12, style: .continuous)
                        .stroke(Theme.border.opacity(0.95), lineWidth: 1)
                )
        )
        .shadow(color: Color.black.opacity(0.55), radius: 14, x: 0, y: 8)
    }

    private var header: some View {
        HStack(spacing: 10) {
            Group {
                if let appIcon = Self.appIcon {
                    Image(nsImage: appIcon)
                        .resizable()
                        .interpolation(.high)
                        .aspectRatio(contentMode: .fit)
                } else {
                    ZStack {
                        RoundedRectangle(cornerRadius: 9, style: .continuous)
                            .fill(LinearGradient(colors: [Theme.secondary, Theme.primary], startPoint: .topLeading, endPoint: .bottomTrailing))
                        Image(systemName: "waveform").font(.system(size: 15, weight: .bold)).foregroundStyle(Theme.foreground)
                    }
                }
            }
            .frame(width: 40, height: 40)
            .accessibilityHidden(true)
            VStack(alignment: .leading, spacing: 3) {
                Text("Mosaico Deck").font(.system(size: 14, weight: .bold))
                    .foregroundStyle(Theme.foreground)
                    .lineLimit(1)
                Button {
                    setSourceMenuExpanded(!sourceMenuExpanded)
                } label: {
                    HStack(spacing: 4) {
                        Circle()
                            .fill(selectedSourceOption.accentColor)
                            .frame(width: 5, height: 5)
                        Text(sourceTriggerTitle)
                            .font(.system(size: 10, weight: .medium))
                            .foregroundStyle(sourceMenuExpanded || sourceTriggerHovering ? Theme.foreground : Theme.mutedForeground)
                            .lineLimit(1)
                        Image(systemName: "chevron.down")
                            .font(.system(size: 8, weight: .bold))
                            .foregroundStyle(sourceMenuExpanded || sourceTriggerHovering ? Theme.foreground.opacity(0.9) : Theme.mutedForeground.opacity(0.8))
                            .rotationEffect(.degrees(sourceMenuExpanded ? 180 : 0))
                    }
                    .padding(.horizontal, 6)
                    .padding(.vertical, 2.5)
                    .background(
                        RoundedRectangle(cornerRadius: 6, style: .continuous)
                            .fill(sourceMenuExpanded ? Theme.cardHi : (sourceTriggerHovering ? Theme.cardHi.opacity(0.9) : Theme.card.opacity(0.85)))
                            .overlay(
                                RoundedRectangle(cornerRadius: 6, style: .continuous)
                                    .stroke(sourceMenuExpanded ? Theme.accent.opacity(0.65) : Theme.border.opacity(sourceTriggerHovering ? 0.9 : 0.6), lineWidth: 1)
                            )
                    )
                }
                .buttonStyle(.plain)
                .onHover { sourceTriggerHovering = $0 }
                .accessibilityLabel("音频源")
                .accessibilityValue(sourceTriggerTitle)
            }
            Spacer(minLength: 6)
            HStack(spacing: 5) {
                Circle().fill(Color(nsColor: state.connectionStatus.dotColor))
                    .frame(width: 8, height: 8)
                    .shadow(color: Color(nsColor: state.connectionStatus.dotColor).opacity(0.65), radius: 3)
                Text(state.connectionStatus.title)
                    .font(.system(size: 10, weight: .semibold))
                    .foregroundStyle(Theme.foreground.opacity(0.9))
                    .lineLimit(1)
            }
            .fixedSize()
            .padding(.horizontal, 8)
            .padding(.vertical, 5)
            .background(Capsule().fill(Theme.card).overlay(Capsule().stroke(Theme.border.opacity(0.7), lineWidth: 1)))
            .accessibilityLabel("连接状态: \(state.connectionStatus.title)")
        }
    }

    private var artworkCard: some View {
        ZStack(alignment: .topLeading) {
            if let data = state.artworkData, let img = NSImage(data: data) {
                Image(nsImage: img)
                    .resizable()
                    .scaledToFill()
                    .frame(width: 312, height: 312)
                    .clipped()
            } else {
                ZStack {
                    LinearGradient(colors: [Theme.primary, Theme.secondary.opacity(0.85), Theme.backgroundDeep], startPoint: .topLeading, endPoint: .bottomTrailing)
                    Image(systemName: "music.note").font(.system(size: 76, weight: .semibold)).foregroundStyle(Theme.foreground.opacity(0.22))
                }
                .frame(width: 312, height: 312)
            }
            HStack(spacing: 5) {
                Circle().fill(sourceAccentColor).frame(width: 6, height: 6)
                Text(state.sourceName.uppercased())
                    .font(.system(size: 9, weight: .bold))
                    .tracking(0.8)
                    .foregroundStyle(Theme.foreground)
            }
            .padding(.horizontal, 8)
            .padding(.vertical, 5)
            .background(Capsule().fill(Color.black.opacity(0.55)))
            .overlay(Capsule().stroke(Color.white.opacity(0.14), lineWidth: 1))
            .padding(10)
        }
        .frame(width: 312, height: 312)
        .clipShape(RoundedRectangle(cornerRadius: 18, style: .continuous))
        .overlay(
            RoundedRectangle(cornerRadius: 18, style: .continuous)
                .stroke(Theme.border.opacity(0.85), lineWidth: 1)
        )
        .shadow(color: sourceAccentColor.opacity(state.hasTrack ? 0.22 : 0.05), radius: 18, x: 0, y: 8)
    }

    private var sourceAccentColor: Color {
        Theme.accent
    }

    private var trackInfo: some View {
        VStack(spacing: 4) {
            Text(state.title.isEmpty ? "等待播放" : state.title)
                .font(.system(size: 19, weight: .bold))
                .foregroundStyle(Theme.foreground)
                .lineLimit(2)
                .multilineTextAlignment(.center)
                .fixedSize(horizontal: false, vertical: true)
            if !state.artist.isEmpty {
                Text(state.artist)
                    .font(.system(size: 13, weight: .medium))
                    .foregroundStyle(Theme.mutedForeground)
                    .lineLimit(1)
            }
            if !state.album.isEmpty {
                Text(state.album)
                    .font(.system(size: 11))
                    .foregroundStyle(Theme.mutedForeground.opacity(0.75))
                    .lineLimit(1)
            }
        }
        .frame(maxWidth: .infinity)
    }

    private var progressCard: some View {
        PanelCard {
            TimelineView(.periodic(from: .now, by: 0.5)) { _ in
                VStack(spacing: 7) {
                    GeometryReader { geo in
                        let width = max(1, geo.size.width)
                        ZStack(alignment: .leading) {
                            Capsule().fill(Theme.muted)
                            Capsule()
                                .fill(LinearGradient(colors: [Theme.accent, Theme.secondary], startPoint: .leading, endPoint: .trailing))
                                .frame(width: width * progressFraction)
                        }
                    }
                    .frame(height: 6)
                    .accessibilityLabel("播放进度")
                    .accessibilityValue("\(formatTime(state.currentElapsedMs)) / \(formatTime(state.durationMs))")
                    HStack {
                        Text(formatTime(state.currentElapsedMs))
                        Spacer()
                        Text(formatTime(state.durationMs))
                    }
                    .font(.system(size: 10, weight: .medium, design: .monospaced))
                    .foregroundStyle(Theme.mutedForeground)
                }
            }
        }
    }

    private var transportRow: some View {
        HStack(spacing: 22) {
            Spacer(minLength: 0)
            CircleIconButton(systemName: "backward.fill", label: "上一首", size: 44, iconSize: 15) {
                state.previousTrack()
            }
            CircleIconButton(
                systemName: state.playing ? "pause.fill" : "play.fill",
                label: state.playing ? "暂停" : "播放",
                size: 58, iconSize: 21, prominent: true
            ) {
                state.togglePlayPause()
            }
            CircleIconButton(systemName: "forward.fill", label: "下一首", size: 44, iconSize: 15) {
                state.nextTrack()
            }
            Spacer(minLength: 0)
        }
    }

    private var volumeRow: some View {
        PanelCard {
            HStack(spacing: 9) {
                Image(systemName: "speaker.fill")
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundStyle(Theme.mutedForeground)
                Slider(value: $volumeValue, in: 0...100, onEditingChanged: { editing in
                    volumeDragging = editing
                    if !editing { state.setVolume(volumeValue.rounded()) }
                })
                .tint(Theme.accent)
                .accessibilityLabel("系统音量")
                Image(systemName: "speaker.wave.3.fill")
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundStyle(Theme.mutedForeground)
                Text("\(Int(volumeValue.rounded()))%")
                    .font(.system(size: 10, weight: .semibold, design: .monospaced))
                    .foregroundStyle(Theme.foreground)
                    .frame(width: 34, alignment: .trailing)
            }
            .onAppear { volumeValue = Double(state.volume) }
            .onChange(of: state.volume) { newValue in
                if !volumeDragging {
                    if reduceMotion {
                        volumeValue = Double(newValue)
                    } else {
                        withAnimation(.easeOut(duration: 0.18)) { volumeValue = Double(newValue) }
                    }
                }
            }
        }
    }

    private var launchAtLoginRow: some View {
        PanelCard {
            HStack(spacing: 9) {
                Image(systemName: "power")
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundStyle(state.launchAtLoginEnabled ? Theme.accent : Theme.mutedForeground)
                VStack(alignment: .leading, spacing: 1) {
                    Text("开机启动")
                        .font(.system(size: 11, weight: .semibold))
                        .foregroundStyle(Theme.foreground)
                    Text(state.launchAtLoginError ?? (state.launchAtLoginEnabled ? "登录 macOS 后自动启动" : "登录 macOS 后不自动启动"))
                        .font(.system(size: 10))
                        .foregroundStyle(state.launchAtLoginError == nil ? Theme.mutedForeground : Theme.warning)
                        .lineLimit(2)
                }
                Spacer(minLength: 8)
                Toggle("", isOn: Binding(
                    get: { state.launchAtLoginEnabled },
                    set: { state.setLaunchAtLogin($0) }
                ))
                .labelsHidden()
                .toggleStyle(.switch)
                .controlSize(.mini)
                .tint(Theme.accent)
                .accessibilityLabel("开机启动")
            }
        }
    }

    private func pairingCard(_ pending: PendingPairInfo) -> some View {
        VStack(spacing: 8) {
            HStack(spacing: 6) {
                Image(systemName: "link.badge.plus").font(.system(size: 12, weight: .semibold)).foregroundStyle(Theme.warning)
                Text("新的 Mosaico 请求配对")
                    .font(.system(size: 12, weight: .semibold))
                    .foregroundStyle(Theme.foreground)
            }
            Text("\(pending.deviceName) · \(pending.deviceID)")
                .font(.system(size: 10))
                .foregroundStyle(Theme.mutedForeground)
            HStack(spacing: 10) {
                HoverSoftButton(title: "允许", prominent: true, tint: Theme.accent) { state.allowPendingPairing() }
                HoverSoftButton(title: "拒绝", prominent: false, tint: Theme.destructive) { state.denyPendingPairing() }
            }
        }
        .padding(12)
        .frame(maxWidth: .infinity)
        .background(
            RoundedRectangle(cornerRadius: 12, style: .continuous)
                .fill(Theme.warning.opacity(0.10))
                .overlay(RoundedRectangle(cornerRadius: 12, style: .continuous).stroke(Theme.warning.opacity(0.55), lineWidth: 1))
        )
    }

    private var footer: some View {
        VStack(spacing: 8) {
            HStack(spacing: 8) {
                Image(systemName: state.isMosaicoConnected ? "dot.radiowaves.left.and.right" : "wifi.slash")
                    .font(.system(size: 12, weight: .semibold))
                    .foregroundStyle(state.isMosaicoConnected ? Theme.accent : Theme.mutedForeground)
                VStack(alignment: .leading, spacing: 1) {
                    Text(state.pairedDeviceName.map { "已配对: \($0)" } ?? "等待 Mosaico 自动发现")
                        .font(.system(size: 11, weight: .semibold))
                        .foregroundStyle(Theme.foreground)
                    Text(state.isMosaicoConnected ? "Mosaico 在线" : "未连接 Mosaico")
                        .font(.system(size: 10))
                        .foregroundStyle(Theme.mutedForeground)
                }
                Spacer()
            }
            HStack(spacing: 6) {
                if state.pairedDeviceName != nil {
                    HoverSoftButton(title: "解除配对", tint: Theme.destructive) { state.unpair() }
                }
                if state.isMosaicoConnected {
                    HoverSoftButton(title: "关闭 Mosaico", tint: Theme.warning) { state.shutdownMosaico() }
                }
                Spacer()
                HoverSoftButton(title: "退出") { onQuit() }
            }
        }
    }
}
