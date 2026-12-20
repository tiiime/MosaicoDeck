import Foundation

final class MusicCore {
    private let queuePageSize = 10
    private let lyricsWindowSize = 9
    private let netease = NetEaseClient()
    private let bodian = BodianClient()
    let assets = MediaAssetStore()
    private let coreQueue = DispatchQueue(label: "com.mosaico.mosaicodeck.core")
    private let stateLock = NSLock()
    private var timer: DispatchSourceTimer?
    private var stopped = false

    private let hostLabel: String
    private var seq = 0
    private var snapshot: WireSnapshot?
    private var latestJSON: String = "{}"
    private var lastFingerprint = ""
    private var lastBroadcastAt: TimeInterval = 0
    private var lastQueue: [QueueItem] = []
    private var lastQueueIndex = -1
    private var queueOffset = 0
    private var queueManualBrowse = false
    private var queueJumpInProgress = false
    private var lastTrackSig = ""
    private var lastUIArtwork: Data?
    private var lastGoodArtworkLowHash = ""
    private var lastGoodArtworkHash = ""
    private var lastGoodArtworkData: Data?
    private var activeSource = "netease"
    private var sourceMode: String = {
        let saved = UserDefaults.standard.string(forKey: "sourceMode") ?? "auto"
        return ["auto", "netease", "bodian"].contains(saved) ? saved : "auto"
    }()

    var onBroadcast: ((String) -> Void)?
    var onUIUpdate: ((WireSnapshot, Data?) -> Void)?

    static func shortHostName() -> String {
        var buf = [CChar](repeating: 0, count: 256)
        if gethostname(&buf, 255) == 0, let name = String(cString: buf, encoding: .utf8), !name.isEmpty {
            return name.components(separatedBy: ".").first ?? name
        }
        return "Mac"
    }

    init() {
        let rawHost = Self.shortHostName()
        hostLabel = String(asciiFallback(rawHost, default: "Mac-Core").prefix(24))
    }

    func start() {
        stopped = false
        let t = DispatchSource.makeTimerSource(queue: coreQueue)
        t.schedule(deadline: .now() + 0.35, repeating: .milliseconds(350))
        t.setEventHandler { [weak self] in
            guard let self, !self.stopped else { return }
            self.pollOnce(forceBroadcast: false)
        }
        timer = t
        t.resume()
    }

    func stop() {
        stopped = true
        timer?.cancel()
        timer = nil
    }

    func snapshotData() -> Data {
        stateLock.lock()
        let text = latestJSON
        stateLock.unlock()
        return Data(text.utf8)
    }

    func snapshotObject() -> WireSnapshot? {
        stateLock.lock()
        defer { stateLock.unlock() }
        return snapshot
    }

    func currentArtworkData() -> Data? {
        stateLock.lock()
        defer { stateLock.unlock() }
        return lastUIArtwork
    }

    func command(_ rawCmd: String, payload: [String: Any] = [:], completion: ((Bool, String) -> Void)? = nil) {
        coreQueue.async { [weak self] in
            guard let self else { return }
            let result = self.handleCommandOnQueue(rawCmd, payload)
            completion?(result.0, result.1)
        }
    }

    @discardableResult
    func commandSync(_ rawCmd: String, payload: [String: Any] = [:]) -> (Bool, String) {
        coreQueue.sync {
            self.handleCommandOnQueue(rawCmd, payload)
        }
    }

    // MARK: - Lyrics window

    private func selectLyricsWindow(_ lyrics: [LyricLine], elapsedMs: Int, hasTrack: Bool) -> ([LyricRow], Int, String) {
        if !hasTrack { return ([], -1, "") }
        if lyrics.isEmpty {
            return ([LyricRow(t: 0, s: "暂无同步歌词")], 0, "No synced lyrics")
        }
        var idx = 0
        for (i, line) in lyrics.enumerated() {
            if line.timeMs <= elapsedMs { idx = i } else { break }
        }
        let half = lyricsWindowSize / 2
        var start = max(0, idx - half)
        let end = min(lyrics.count, start + lyricsWindowSize)
        start = max(0, end - lyricsWindowSize)

        var rows: [LyricRow] = []
        for pos in start..<end {
            let item = lyrics[pos]
            var text = String(item.text.prefix(88))
            if !item.translation.isEmpty && pos == idx {
                text += "\n" + String(item.translation.prefix(72))
            }
            rows.append(LyricRow(t: item.timeMs, s: text))
        }
        if rows.isEmpty {
            rows = [LyricRow(t: lyrics[idx].timeMs, s: String(lyrics[idx].text.prefix(88)))]
        }
        let curr = lyrics[idx]
        let currAscii = asciiFallback(curr.text, default: asciiFallback(curr.translation, default: "Synced Lyrics"))
        return (rows, idx - start, String(currAscii.prefix(64)))
    }

    // MARK: - Poll / snapshot

    private func jsonInt(_ value: Any?) -> Int {
        if let n = value as? NSNumber { return n.intValue }
        if let s = value as? String { return Int(s) ?? 0 }
        return 0
    }

    private func selectState() -> TrackState {
        let selected: TrackState
        if sourceMode == "netease" {
            selected = netease.poll()
        } else if sourceMode == "bodian" {
            selected = bodian.poll()
        } else {
            let neteaseRunning = NetEaseClient.isNetEaseRunning()
            let bodianRunning = BodianClient.isBodianRunning()
            var ns: TrackState?
            var bs: TrackState?
            if neteaseRunning { ns = netease.poll() }
            if bodianRunning { bs = bodian.poll() }
            if let ns, let bs {
                if ns.playing != bs.playing {
                    selected = ns.playing ? ns : bs
                } else if ns.hasTrack != bs.hasTrack {
                    selected = ns.hasTrack ? ns : bs
                } else if activeSource == "bodian" && bs.hasTrack {
                    selected = bs
                } else if activeSource == "netease" && ns.hasTrack {
                    selected = ns
                } else {
                    selected = ns.hasTrack ? ns : bs
                }
            } else if let ns {
                selected = ns
            } else if let bs {
                selected = bs
            } else {
                selected = netease.poll()
            }
        }
        activeSource = selected.sourceID
        return selected
    }

    private func dispatchToActive(_ cmd: String, _ payload: [String: Any]) -> (Bool, String) {
        if activeSource == "bodian" {
            return bodian.dispatch(command: cmd, payload: payload)
        }
        return netease.dispatch(command: cmd, payload: payload)
    }

    private func pollOnce(forceBroadcast: Bool) {
        if queueJumpInProgress { return }
        let state = selectState()
        pollWithState(state, forceBroadcast: forceBroadcast)
    }

    private func pollWithState(_ state: TrackState, forceBroadcast: Bool) {
        var subtitleUTF8 = state.artist
        if !state.album.isEmpty && state.album != state.title {
            subtitleUTF8 = state.artist.isEmpty ? state.album : "\(state.artist) · \(state.album)"
        }

        let (lyricRows, lyricActive, lyricAscii) = selectLyricsWindow(state.lyrics, elapsedMs: state.elapsedMs, hasTrack: state.hasTrack)

        var artworkLowHash = ""
        var artworkHash = ""
        var uiArtwork: Data? = nil
        if state.hasTrack {
            if let rawArt = state.artworkData {
                let low = assets.prepareArtworkLow(rawArt, cacheHint: state.artworkKey)
                let hd = assets.prepareArtworkHD(rawArt, cacheHint: state.artworkKey)
                if !low.isEmpty || !hd.isEmpty {
                    artworkLowHash = low
                    artworkHash = hd
                    lastGoodArtworkLowHash = low
                    lastGoodArtworkHash = hd
                    lastGoodArtworkData = rawArt
                    uiArtwork = rawArt
                } else if !lastGoodArtworkHash.isEmpty {
                    artworkLowHash = lastGoodArtworkLowHash
                    artworkHash = lastGoodArtworkHash
                    uiArtwork = lastGoodArtworkData
                }
            } else if !lastGoodArtworkHash.isEmpty {
                // Keep previous cover visible until the new track's artwork is ready.
                artworkLowHash = lastGoodArtworkLowHash
                artworkHash = lastGoodArtworkHash
                uiArtwork = lastGoodArtworkData
            }
        } else {
            lastGoodArtworkLowHash = ""
            lastGoodArtworkHash = ""
            lastGoodArtworkData = nil
        }

        lastQueue = state.queue
        lastQueueIndex = state.queueIndex
        let queueTotal = state.queue.count
        let trackSig = "\(state.sourceID):\(state.title):\(state.artist)"
        if trackSig != lastTrackSig {
            lastTrackSig = trackSig
            queueManualBrowse = false
        }
        let maxOffset = max(0, queueTotal - queuePageSize)
        if !queueManualBrowse {
            if state.queueIndex >= 0 && state.queueIndex < queueTotal {
                queueOffset = max(0, min(state.queueIndex - 2, maxOffset))
            } else {
                queueOffset = 0
            }
        } else {
            queueOffset = max(0, min(queueOffset, maxOffset))
        }
        let pageEnd = min(queueOffset + queuePageSize, queueTotal)
        let pageSlice = queueOffset < pageEnd ? Array(state.queue[queueOffset..<pageEnd]) : []
        let queueRows: [QueueRow] = pageSlice.enumerated().map { slot, item in
            QueueRow(
                i: queueOffset + slot,
                t: String(item.title.prefix(56)),
                a: String(item.artist.prefix(40)),
                d: max(0, item.durationMs / 1000)
            )
        }

        let titleForGlyph = String(state.title.prefix(96))
        let subtitleForGlyph = String(subtitleUTF8.prefix(96))
        let lyricStrings = lyricRows.map { $0.s }
        let queueTitles = queueRows.map { $0.t }
        let queueArtists = queueRows.map { $0.a }
        let textsBySize: [Int: [String]] = [
            28: [titleForGlyph],
            22: lyricStrings + queueTitles,
            18: [subtitleForGlyph, state.sourceLabel] + lyricStrings + queueArtists,
        ]
        let glyphHash = assets.prepareGlyphPack(textsBySize: textsBySize)

        let titleAscii = String(asciiFallback(state.title, default: state.hasTrack ? "Now Playing" : "Waiting for music").prefix(64))
        let artistAscii = String(asciiFallback(subtitleUTF8, default: state.hasTrack ? state.sourceName : "Audio on Mac").prefix(64))

        let elapsedSec = state.elapsedMs / 1000
        let lyricsFP = lyricRows.map { "\($0.t):\($0.s)" }.joined(separator: "\u{1e}")
        let queueFP = queueRows.map { "\($0.i):\($0.t):\($0.a):\($0.d)" }.joined(separator: "\u{1e}")
        let fingerprint = [
            state.sourceID, state.sourceName, state.sourceLabel, sourceMode, state.accent,
            state.playing ? "1" : "0", state.hasTrack ? "1" : "0",
            state.title, subtitleUTF8, String(elapsedSec), String(state.durationMs / 1000),
            state.hideQueue ? "1" : "0",
            String(state.volume), artworkLowHash, artworkHash, glyphHash,
            lyricsFP, String(lyricActive), queueFP, String(queueTotal),
            String(state.queueIndex), String(queueOffset), String(queueRows.count), lyricAscii,
        ].joined(separator: "\u{1f}")

        let now = Date().timeIntervalSince1970
        let heartbeatDue = (now - lastBroadcastAt) >= 5.0
        let changed = fingerprint != lastFingerprint
        if changed || forceBroadcast || snapshot == nil {
            seq += 1
            let snap = WireSnapshot(
                type: "state",
                seq: seq,
                source_id: state.sourceID,
                source_name: state.sourceName,
                source_label: state.sourceLabel,
                source_mode: sourceMode,
                accent: state.accent,
                playing: state.playing,
                has_track: state.hasTrack,
                title: titleAscii,
                artist: artistAscii,
                title_utf8: titleForGlyph,
                artist_utf8: subtitleForGlyph,
                album: String(state.album.prefix(64)),
                elapsed_ms: state.elapsedMs,
                duration_ms: state.durationMs,
                volume: state.volume,
                artwork_low_hash: artworkLowHash,
                artwork_hash: artworkHash,
                glyph_hash: glyphHash,
                lyrics_lines: lyricRows,
                lyrics_active: lyricActive,
                queue_items: queueRows,
                queue_total: queueTotal,
                queue_index: state.queueIndex,
                queue_offset: queueOffset,
                queue_count: queueRows.count,
                hide_queue: state.hideQueue,
                lyric_line: lyricAscii,
                host_label: hostLabel,
                sources: ["auto", "netease", "bodian"],
                timestamp_ms: Int(Date().timeIntervalSince1970 * 1000)
            )
            let data = (try? JSONEncoder().encode(snap)) ?? Data("{}".utf8)
            let json = String(data: data, encoding: .utf8) ?? "{}"
            stateLock.lock()
            snapshot = snap
            latestJSON = json
            lastUIArtwork = uiArtwork
            stateLock.unlock()
            lastFingerprint = fingerprint
            DispatchQueue.main.async { [weak self] in
                self?.onUIUpdate?(snap, uiArtwork)
            }
        }

        if changed || forceBroadcast || heartbeatDue {
            lastBroadcastAt = now
            stateLock.lock()
            let json = latestJSON
            stateLock.unlock()
            onBroadcast?(json)
        }
    }

    // MARK: - Commands

    private func handleCommandOnQueue(_ rawCmd: String, _ payload: [String: Any]) -> (Bool, String) {
        switch rawCmd {
        case "ping":
            return (true, "pong")
        case "refresh":
            pollOnce(forceBroadcast: true)
            return (true, "refreshed")
        case "set_source", "switch_source":
            var target = ""
            if let src = payload["source"] as? String {
                target = src
            } else if let value = payload["value"] {
                let v = (value as? NSNumber)?.intValue ?? Int("\(value)") ?? 0
                target = v == 1 ? "netease" : (v == 2 ? "bodian" : "auto")
            }
            if ["auto", "netease", "bodian"].contains(target) {
                sourceMode = target
                UserDefaults.standard.set(target, forKey: "sourceMode")
            } else if rawCmd == "switch_source" {
                let order = ["auto", "netease", "bodian"]
                let idx = order.firstIndex(of: sourceMode) ?? 0
                sourceMode = order[(idx + 1) % order.count]
                UserDefaults.standard.set(sourceMode, forKey: "sourceMode")
            } else {
                return (false, "invalid source: \(target)")
            }
            pollOnce(forceBroadcast: true)
            return (true, "source_mode=\(sourceMode)")
        case "queue_page_prev":
            queueManualBrowse = true
            queueOffset = max(0, queueOffset - queuePageSize)
            pollOnce(forceBroadcast: true)
            return (true, "queue_offset=\(queueOffset)")
        case "queue_page_next":
            queueManualBrowse = true
            let maxOffset = max(0, lastQueue.count - queuePageSize)
            queueOffset = min(maxOffset, queueOffset + queuePageSize)
            pollOnce(forceBroadcast: true)
            return (true, "queue_offset=\(queueOffset)")
        case "queue_sync":
            queueManualBrowse = false
            pollOnce(forceBroadcast: true)
            return (true, "queue_offset=\(queueOffset)")
        case "queue_play":
            var targetIdx: Int
            if payload["index"] != nil {
                targetIdx = jsonInt(payload["index"])
            } else {
                let slot = jsonInt(payload["slot"] ?? -1)
                targetIdx = (slot >= 0 && slot < queuePageSize) ? queueOffset + slot : -1
            }
            guard targetIdx >= 0 && targetIdx < lastQueue.count else {
                return (false, "queue index out of range: \(targetIdx)")
            }
            let item = lastQueue[targetIdx]
            var dispatchPayload = payload
            dispatchPayload["index"] = targetIdx
            dispatchPayload["track_id"] = item.trackID
            dispatchPayload["current_index"] = lastQueueIndex
            dispatchPayload["queue_total"] = lastQueue.count
            queueManualBrowse = false
            queueJumpInProgress = true
            let result = dispatchToActive("queue_play", dispatchPayload)
            queueJumpInProgress = false
            pollOnce(forceBroadcast: true)
            return result
        default:
            let result = dispatchToActive(rawCmd, payload)
            if ["volume_up", "volume_down", "set_volume"].contains(rawCmd) {
                SystemAudio.shared.invalidate()
            }
            pollOnce(forceBroadcast: true)
            return result
        }
    }
}
