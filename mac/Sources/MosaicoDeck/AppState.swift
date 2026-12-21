import Foundation
import AppKit
import Combine
import ServiceManagement

enum ConnectionStatus: Equatable {
    case searching
    case connected
    case pairing
    case error(String)

    var title: String {
        switch self {
        case .searching: return "搜索 Mosaico 设备中"
        case .connected: return "已连接 Mosaico"
        case .pairing: return "等待确认配对"
        case .error(let msg): return "连接错误: \(msg)"
        }
    }

    var dotColor: NSColor {
        switch self {
        case .searching: return NSColor.systemYellow
        case .connected: return NSColor.systemGreen
        case .pairing: return NSColor.systemOrange
        case .error: return NSColor.systemRed
        }
    }
}

enum PairReply {
    case accepted(String)
    case pending
    case denied
}

struct PendingPairInfo: Identifiable {
    let id: UUID
    let deviceID: String
    let deviceName: String
}

final class AppState: ObservableObject {
    static let panelDidHideNotification = Notification.Name("MosaicoDeckPanelDidHide")

    @Published var title: String = ""
    @Published var artist: String = ""
    @Published var album: String = ""
    @Published var hasTrack: Bool = false
    @Published var playing: Bool = false
    @Published var elapsedMs: Int = 0
    @Published var durationMs: Int = 0
    @Published var volume: Int = 50
    @Published var artworkData: Data? = nil
    @Published var connectionStatus: ConnectionStatus = .searching
    @Published var pairedDeviceName: String? = nil
    @Published var pendingPairing: PendingPairInfo? = nil
    @Published var isMosaicoConnected: Bool = false
    @Published var sourceMode: String = "auto"
    @Published var sourceName: String = "NetEase"
    @Published var snapshotDate: Date = Date()
    @Published var launchAtLoginEnabled: Bool = false
    @Published var launchAtLoginError: String? = nil

    private let defaults = UserDefaults.standard
    private let pairLock = NSLock()
    private var pairedDeviceID: String = ""
    private var pairedToken: String = ""
    private var connectedSessions: Set<UUID> = []
    private var pendingReply: ((PairReply) -> Void)?
    private var pendingSessionID: UUID?
    private var pendingDeviceName: String = ""

    weak var core: MusicCore?
    var onShutdownDevice: (() -> Void)?

    init() {
        pairedDeviceID = defaults.string(forKey: "pairedDeviceID") ?? ""
        pairedToken = defaults.string(forKey: "pairedToken") ?? ""
        pairedDeviceName = defaults.string(forKey: "pairedDeviceName")
        let savedSource = defaults.string(forKey: "sourceMode") ?? "auto"
        sourceMode = ["auto", "netease", "bodian"].contains(savedSource) ? savedSource : "auto"
        refreshLaunchAtLoginStatus()
    }

    // MARK: - Launch at login

    func refreshLaunchAtLoginStatus() {
        let enabled = SMAppService.mainApp.status == .enabled
        DispatchQueue.main.async {
            self.launchAtLoginEnabled = enabled
        }
    }

    func setLaunchAtLogin(_ enabled: Bool) {
        do {
            if enabled {
                try SMAppService.mainApp.register()
            } else {
                try SMAppService.mainApp.unregister()
            }
            DispatchQueue.main.async {
                self.launchAtLoginEnabled = (SMAppService.mainApp.status == .enabled)
                self.launchAtLoginError = nil
            }
        } catch {
            let actual = SMAppService.mainApp.status == .enabled
            DispatchQueue.main.async {
                self.launchAtLoginEnabled = actual
                self.launchAtLoginError = error.localizedDescription
            }
        }
    }

    private func persistPairing(deviceID: String, name: String, token: String) {
        pairedDeviceID = deviceID
        pairedToken = token
        defaults.set(deviceID, forKey: "pairedDeviceID")
        defaults.set(name, forKey: "pairedDeviceName")
        defaults.set(token, forKey: "pairedToken")
    }

    private func newToken() -> String {
        UUID().uuidString.replacingOccurrences(of: "-", with: "").lowercased()
    }

    // MARK: - Core state updates

    func updateNowPlaying(_ snap: WireSnapshot, artwork: Data?) {
        title = snap.title_utf8.isEmpty ? snap.title : snap.title_utf8
        artist = snap.artist_utf8.isEmpty ? snap.artist : snap.artist_utf8
        album = snap.album
        hasTrack = snap.has_track
        playing = snap.playing
        elapsedMs = snap.elapsed_ms
        durationMs = snap.duration_ms
        if snap.volume >= 0 { volume = snap.volume }
        artworkData = artwork
        sourceMode = snap.source_mode
        sourceName = snap.source_label.isEmpty ? snap.source_name : snap.source_label
        snapshotDate = Date()
    }

    var currentElapsedMs: Int {
        guard hasTrack else { return 0 }
        var elapsed = elapsedMs
        if playing {
            elapsed += Int(Date().timeIntervalSince(snapshotDate) * 1000)
        }
        if durationMs > 0 { elapsed = min(elapsed, durationMs) }
        return max(0, elapsed)
    }

    // MARK: - Pairing

    func handleHello(sessionID: UUID, deviceID: String, deviceName: String, token: String, reply: @escaping (PairReply) -> Void) -> PairReply {
        pairLock.lock()
        let savedID = pairedDeviceID
        let savedToken = pairedToken
        if savedID.isEmpty {
            let tokenOut = newToken()
            persistPairing(deviceID: deviceID, name: deviceName, token: tokenOut)
            pairLock.unlock()
            DispatchQueue.main.async {
                self.pairedDeviceName = deviceName
                self.pendingPairing = nil
            }
            return .accepted(tokenOut)
        }
        if savedID == deviceID {
            var tokenOut = savedToken
            if tokenOut.isEmpty {
                tokenOut = newToken()
                persistPairing(deviceID: deviceID, name: deviceName, token: tokenOut)
            }
            pairLock.unlock()
            DispatchQueue.main.async {
                self.pairedDeviceName = deviceName
                self.pendingPairing = nil
            }
            return .accepted(tokenOut)
        }
        let req = PendingPairInfo(id: UUID(), deviceID: deviceID, deviceName: deviceName)
        pendingReply = reply
        pendingSessionID = sessionID
        pendingDeviceName = deviceName
        pendingInfoDeviceID = deviceID
        pairLock.unlock()
        DispatchQueue.main.async {
            self.pendingPairing = req
            self.connectionStatus = .pairing
        }
        return .pending
    }

    func clientConnectedPaired(sessionID: UUID, deviceID: String, deviceName: String) {
        pairLock.lock()
        connectedSessions.insert(sessionID)
        let name = pairedDeviceName ?? deviceName
        pairLock.unlock()
        DispatchQueue.main.async {
            self.isMosaicoConnected = true
            self.pairedDeviceName = name
            self.connectionStatus = .connected
            self.pendingPairing = nil
        }
    }

    func clientDisconnected(sessionID: UUID) {
        var deniedReply: ((PairReply) -> Void)?
        pairLock.lock()
        connectedSessions.remove(sessionID)
        if pendingSessionID == sessionID {
            deniedReply = pendingReply
            pendingReply = nil
            pendingSessionID = nil
            pendingDeviceName = ""
        }
        let remaining = connectedSessions.count
        pairLock.unlock()
        deniedReply?(.denied)
        DispatchQueue.main.async {
            if remaining == 0 {
                self.isMosaicoConnected = false
                if self.pendingPairing == nil {
                    self.connectionStatus = .searching
                }
            }
            if deniedReply != nil {
                self.pendingPairing = nil
                if remaining == 0 { self.connectionStatus = .searching }
            }
        }
    }

    func allowPendingPairing() {
        pairLock.lock()
        guard let reply = pendingReply else { pairLock.unlock(); return }
        let name = pendingDeviceName
        let tokenOut = newToken()
        persistPairing(deviceID: pendingInfoDeviceID, name: name, token: tokenOut)
        pendingReply = nil
        pendingSessionID = nil
        pendingDeviceName = ""
        pendingInfoDeviceID = ""
        pairLock.unlock()
        reply(.accepted(tokenOut))
        DispatchQueue.main.async {
            self.pendingPairing = nil
        }
    }

    func denyPendingPairing() {
        pairLock.lock()
        let reply = pendingReply
        pendingReply = nil
        pendingSessionID = nil
        pendingDeviceName = ""
        pendingInfoDeviceID = ""
        pairLock.unlock()
        reply?(.denied)
        DispatchQueue.main.async {
            self.pendingPairing = nil
            if !self.isMosaicoConnected { self.connectionStatus = .searching }
        }
    }

    private var pendingInfoDeviceID: String = ""

    func rememberPendingDevice(_ info: PendingPairInfo) {
        pairLock.lock()
        pendingInfoDeviceID = info.deviceID
        pairLock.unlock()
    }

    func unpair() {
        pairLock.lock()
        pairedDeviceID = ""
        pairedToken = ""
        defaults.removeObject(forKey: "pairedDeviceID")
        defaults.removeObject(forKey: "pairedToken")
        defaults.removeObject(forKey: "pairedDeviceName")
        pairLock.unlock()
        DispatchQueue.main.async {
            self.pairedDeviceName = nil
        }
    }

    // MARK: - Controls

    func togglePlayPause() {
        core?.command("play_pause")
    }

    func nextTrack() {
        core?.command("next")
    }

    func previousTrack() {
        core?.command("previous")
    }

    func setVolume(_ value: Double) {
        let clamped = max(0, min(100, Int(round(value))))
        core?.command("set_volume", payload: ["volume": clamped])
    }

    func shutdownMosaico() {
        onShutdownDevice?()
    }

    func setSource(_ mode: String) {
        guard ["auto", "netease", "bodian"].contains(mode) else { return }
        sourceMode = mode
        defaults.set(mode, forKey: "sourceMode")
        core?.command("set_source", payload: ["source": mode])
    }

    func setConnectionError(_ message: String) {
        DispatchQueue.main.async {
            self.connectionStatus = .error(message)
        }
    }
}
