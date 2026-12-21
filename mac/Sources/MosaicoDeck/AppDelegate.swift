import AppKit
import SwiftUI
import Combine

final class KeyablePanel: NSPanel {
    override var canBecomeKey: Bool { true }

    override func performKeyEquivalent(with event: NSEvent) -> Bool {
        let mods = event.modifierFlags.intersection(.deviceIndependentFlagsMask)
        if event.type == .keyDown, mods == .command,
           event.charactersIgnoringModifiers?.lowercased() == "q" {
            NSApp.terminate(nil)
            return true
        }
        return super.performKeyEquivalent(with: event)
    }
}

final class AppDelegate: NSObject, NSApplicationDelegate, NSWindowDelegate {
    private let core = MusicCore()
    private let state = AppState()
    private var server: HTTPServer?
    private var statusItem: NSStatusItem!
    private var panel: KeyablePanel!
    private var dnsProcess: Process?
    private var cancellables = Set<AnyCancellable>()
    private var lastIconKey: String = ""
    private var outsideClickMonitor: Any?
    private var localClickMonitor: Any?
    private var keyMonitor: Any?
    private var panelShown = false

    func applicationDidFinishLaunching(_ notification: Notification) {
        NSApp.setActivationPolicy(.accessory)
        setupMainMenu()
        state.core = core
        state.refreshLaunchAtLoginStatus()
        installQuitKeyMonitor()
        core.onUIUpdate = { [weak self] snap, artwork in
            DispatchQueue.main.async {
                self?.state.updateNowPlaying(snap, artwork: artwork)
                self?.refreshStatusIcon()
            }
        }

        let server = HTTPServer(port: 19780, core: core, state: state)
        self.server = server
        state.onShutdownDevice = { [weak server] in server?.sendDeviceCommand(cmd: "power_off") }
        do {
            try server.start()
        } catch {
            state.setConnectionError(error.localizedDescription)
        }
        startBonjour()
        core.start()
        setupStatusItem()
        refreshStatusIcon()
        observeMenuBarAppearance()
        if ProcessInfo.processInfo.environment["MOSAICO_DECK_SHOW_PANEL"] == "1" {
            DispatchQueue.main.asyncAfter(deadline: .now() + 1.0) { [weak self] in
                self?.showPopover()
            }
        }

        state.objectWillChange
            .receive(on: RunLoop.main)
            .sink { [weak self] _ in
                DispatchQueue.main.async { self?.refreshStatusIcon() }
            }
            .store(in: &cancellables)
    }

    func applicationWillTerminate(_ notification: Notification) {
        if let monitor = keyMonitor {
            NSEvent.removeMonitor(monitor)
            keyMonitor = nil
        }
        core.stop()
        server?.stop()
        dnsProcess?.terminate()
    }

    private func setupMainMenu() {
        let mainMenu = NSMenu()
        let appItem = NSMenuItem()
        mainMenu.addItem(appItem)
        let appMenu = NSMenu()
        let quitItem = NSMenuItem(
            title: "退出 Mosaico Deck",
            action: #selector(NSApplication.terminate(_:)),
            keyEquivalent: "q"
        )
        quitItem.keyEquivalentModifierMask = [.command]
        appMenu.addItem(quitItem)
        appItem.submenu = appMenu
        NSApp.mainMenu = mainMenu
    }

    private func installQuitKeyMonitor() {
        keyMonitor = NSEvent.addLocalMonitorForEvents(matching: .keyDown) { event in
            let mods = event.modifierFlags.intersection(.deviceIndependentFlagsMask)
            if mods == .command, event.charactersIgnoringModifiers?.lowercased() == "q" {
                NSApp.terminate(nil)
                return nil
            }
            return event
        }
    }

    private func startBonjour() {
        let host = MusicCore.shortHostName()
        let serviceName = "\(host) Mosaico Deck"
        // Clean up advertisements left by an earlier crash/kill.
        let cleanup = Process()
        cleanup.executableURL = URL(fileURLWithPath: "/usr/bin/pkill")
        cleanup.arguments = ["-f", "dns-sd -R .* _mosaico-deck._tcp local 19780"]
        cleanup.standardOutput = FileHandle.nullDevice
        cleanup.standardError = FileHandle.nullDevice
        try? cleanup.run()
        cleanup.waitUntilExit()
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: "/usr/bin/dns-sd")
        proc.arguments = ["-R", serviceName, "_mosaico-deck._tcp", "local", "19780", "ver=1", "pair=1"]
        proc.standardOutput = FileHandle.nullDevice
        proc.standardError = FileHandle.nullDevice
        try? proc.run()
        dnsProcess = proc
    }

    private func setupStatusItem() {
        statusItem = NSStatusBar.system.statusItem(withLength: 26)
        if let button = statusItem.button {
            button.imagePosition = .imageOnly
            button.target = self
            button.action = #selector(togglePopover)
        }
        let root = NowPlayingView(state: state, onQuit: {
            NSApp.terminate(nil)
        })
        .clipShape(RoundedRectangle(cornerRadius: 16, style: .continuous))
        .overlay(
            RoundedRectangle(cornerRadius: 16, style: .continuous)
                .stroke(Theme.border.opacity(0.85), lineWidth: 1)
        )
        let hosting = NSHostingController(rootView: root)
        let size = hosting.view.fittingSize
        let w = max(324, size.width)
        let h = max(320, size.height)
        panel = KeyablePanel(contentRect: NSRect(x: 0, y: 0, width: w, height: h),
                             styleMask: [.borderless, .nonactivatingPanel],
                             backing: .buffered,
                             defer: false)
        panel.isOpaque = false
        panel.backgroundColor = .clear
        panel.hasShadow = true
        panel.level = .statusBar
        panel.collectionBehavior = [.transient, .ignoresCycle, .moveToActiveSpace]
        panel.isReleasedWhenClosed = false
        panel.contentViewController = hosting
        panel.setContentSize(NSSize(width: w, height: h))
        panel.delegate = self
    }

    @objc private func togglePopover() {
        if panelShown {
            hidePanel()
        } else {
            showPopover()
        }
    }

    private func showPopover() {
        guard let button = statusItem.button, let screen = NSScreen.main ?? NSScreen.screens.first else { return }
        let size = panel.frame.size
        let visible = screen.visibleFrame
        let itemFrame = button.window?.frame ?? NSRect(x: visible.maxX - 80, y: visible.maxY - 30, width: 30, height: 30)
        var x = itemFrame.midX - size.width / 2
        x = max(visible.minX + 8, min(x, visible.maxX - size.width - 8))
        var y = itemFrame.minY - size.height - 6
        if y < visible.minY + 8 { y = visible.minY + 8 }
        panel.setFrame(NSRect(x: x, y: y, width: size.width, height: size.height), display: true)
        panel.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)
        panelShown = true
        installClickMonitors()
    }

    private func hidePanel() {
        panel.orderOut(nil)
        panelShown = false
        removeClickMonitors()
        NotificationCenter.default.post(name: AppState.panelDidHideNotification, object: nil)
    }

    private func installClickMonitors() {
        removeClickMonitors()
        outsideClickMonitor = NSEvent.addGlobalMonitorForEvents(matching: [.leftMouseDown, .rightMouseDown]) { [weak self] _ in
            DispatchQueue.main.async { self?.hidePanel() }
        }
        localClickMonitor = NSEvent.addLocalMonitorForEvents(matching: [.leftMouseDown, .rightMouseDown]) { [weak self] event in
            guard let self else { return event }
            if event.window !== self.panel && event.window !== self.statusItem.button?.window {
                DispatchQueue.main.async { self.hidePanel() }
            }
            return event
        }
    }

    private func removeClickMonitors() {
        if let m = outsideClickMonitor { NSEvent.removeMonitor(m); outsideClickMonitor = nil }
        if let m = localClickMonitor { NSEvent.removeMonitor(m); localClickMonitor = nil }
    }

    func windowDidResignKey(_ notification: Notification) {
        if panelShown {
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                if !self.panel.isKeyWindow { self.hidePanel() }
            }
        }
    }

    private func observeMenuBarAppearance() {
        let center = DistributedNotificationCenter.default()
        center.addObserver(self, selector: #selector(menuBarAppearanceChanged),
                           name: NSNotification.Name("AppleInterfaceThemeChangedNotification"), object: nil)
        center.addObserver(self, selector: #selector(menuBarAppearanceChanged),
                           name: NSNotification.Name("AppleColorPreferencesChangedNotification"), object: nil)
        NSWorkspace.shared.notificationCenter.addObserver(
            self, selector: #selector(menuBarAppearanceChanged),
            name: NSWorkspace.activeSpaceDidChangeNotification, object: nil)
        NotificationCenter.default.addObserver(
            self, selector: #selector(menuBarAppearanceChanged),
            name: NSApplication.didChangeScreenParametersNotification, object: nil)
    }

    @objc private func menuBarAppearanceChanged() {
        DispatchQueue.main.async { [weak self] in
            self?.lastIconKey = ""
            self?.refreshStatusIcon()
        }
    }

    private func makeStatusImage(status: ConnectionStatus) -> NSImage {
        let size = NSSize(width: 26, height: 22)
        let appearance = statusItem?.button?.effectiveAppearance ?? NSApp.effectiveAppearance
        let dark = appearance.bestMatch(from: [.darkAqua, .aqua]) == .darkAqua
        let baseColor: NSColor = dark ? .white : .black
        let image = NSImage(size: size, flipped: false) { _ in
            // Rounded badge with negative-space equalizer bars.
            let iconRect = NSRect(x: 2, y: 3, width: 16, height: 16)
            let glyph = NSBezierPath(roundedRect: iconRect, xRadius: 4.5, yRadius: 4.5)
            let offsets: [CGFloat] = [1.9, 5.3, 8.7, 12.1]
            let heights: [CGFloat] = [6.5, 11.5, 14.0, 8.5]
            for (offset, height) in zip(offsets, heights) {
                let bar = NSRect(x: iconRect.minX + offset,
                                 y: iconRect.midY - height / 2,
                                 width: 2.0, height: height)
                glyph.append(NSBezierPath(roundedRect: bar, xRadius: 1.0, yRadius: 1.0))
            }
            glyph.windingRule = .evenOdd
            baseColor.setFill()
            glyph.fill()

            // Compact connection dot with a subtle outline for contrast on any wallpaper.
            let dotRect = NSRect(x: 18.4, y: 2.0, width: 6.0, height: 6.0)
            NSColor.black.withAlphaComponent(0.45).setFill()
            NSBezierPath(ovalIn: dotRect).fill()
            let inner = dotRect.insetBy(dx: 0.7, dy: 0.7)
            status.dotColor.setFill()
            NSBezierPath(ovalIn: inner).fill()
            return true
        }
        image.isTemplate = false
        return image
    }

    private func refreshStatusIcon() {
        let appearanceName = statusItem?.button?.effectiveAppearance.name.rawValue ?? ""
        let key = "\(state.connectionStatus)|\(appearanceName)"
        if key != lastIconKey {
            lastIconKey = key
            statusItem?.button?.image = makeStatusImage(status: state.connectionStatus)
        }
        statusItem?.button?.toolTip = "Mosaico Deck · \(state.connectionStatus.title)"
    }
}
