import Foundation
import AppKit
import SQLite3
import CryptoKit

struct BodianSongMeta {
    let songID: String
    let title: String
    let artist: String
    let album: String
    let durationMs: Int
    let picURL: String
    let pic120URL: String
    let startedAt: Date?
}

final class BodianClient {
    private static let cacheRoot = (NSHomeDirectory() as NSString)
        .appendingPathComponent("Library/Caches/cn.wenyu.bodian.bodianPc")
    private static let supportRoot = (NSHomeDirectory() as NSString)
        .appendingPathComponent("Library/Application Support/cn.wenyu.bodian.bodianPc")
    private static let bundleID = "cn.wenyu.bodian.bodianPc"

    private struct LogSnapshot {
        var playing: Bool?
        var events: [(Date, Bool)] = []
        var queueItems: [QueueItem] = []
        var queueIndexByID: [String: Int] = [:]
        var queueTotal: Int = 0
        var playLineTimes: [String: Date] = [:]
        var metaByID: [String: BodianSongMeta] = [:]
        var lyricURIs: [String: String] = [:]
        var uid: String = ""
        var token: String = ""
    }

    private let cacheLock = NSLock()
    private let assetQueue = DispatchQueue(label: "com.mosaico.mosaicodeck.bodian.assets", qos: .utility)
    private var artCache: [String: Data] = [:]
    private var artRetryAt: [String: Date] = [:]
    private var lyricsCache: [String: [LyricLine]] = [:]
    private var inFlightArt: Set<String> = []
    private var inFlightLyrics: Set<String> = []
    private var logSnapshot: LogSnapshot?
    private var logCacheKey: String = ""

    private static let calendar: Calendar = {
        var c = Calendar(identifier: .gregorian)
        c.timeZone = .current
        return c
    }()

    private static let metaRegex = try? NSRegularExpression(
        pattern: #"歌曲的完整参数信息:\{id: (\d+), name: (.*?), albumId: \d+, album: (.*?), albumPic: (.*?), albumPic120: (.*?), artist: (.*?), artistId: \d+"#
    )
    private static let durationRegex = try? NSRegularExpression(pattern: #", duration: (\d+),"#)
    private static let playLineRegex = try? NSRegularExpression(
        pattern: #"play: name: .*?, index: (\d+), total: (\d+), name: (.*?), id: (\d+), fsig:"#
    )

    static func isBodianRunning() -> Bool {
        NSWorkspace.shared.runningApplications.contains { app in
            if app.bundleIdentifier == bundleID { return true }
            let name = app.localizedName ?? ""
            return name == "波点音乐" || name.contains("波点音乐")
        }
    }

    // MARK: - Filesystem helpers

    private func mtime(of path: String) -> TimeInterval? {
        var info = stat()
        if lstat(path, &info) != 0 { return nil }
        return TimeInterval(info.st_mtimespec.tv_sec) + TimeInterval(info.st_mtimespec.tv_nsec) / 1_000_000_000.0
    }

    private func logPath() -> String? {
        let dir = Self.cacheRoot + "/bdlog"
        let fm = FileManager.default
        if let names = try? fm.contentsOfDirectory(atPath: dir) {
            var best: (String, TimeInterval)?
            for name in names where name.hasSuffix(".log") {
                let p = dir + "/" + name
                if let mt = mtime(of: p), best == nil || mt > best!.1 {
                    best = (p, mt)
                }
            }
            if let best { return best.0 }
        }
        let fallback = dir + "/log_0.log"
        return fm.fileExists(atPath: fallback) ? fallback : nil
    }

    private func openSQLite(_ path: String) -> OpaquePointer? {
        var db: OpaquePointer?
        if sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, nil) != SQLITE_OK {
            if db != nil { sqlite3_close(db) }
            return nil
        }
        return db
    }

    private func readCurrentSong() -> BodianSongMeta? {
        let dbPath = Self.cacheRoot + "/database/songDB.db"
        guard FileManager.default.fileExists(atPath: dbPath), let db = openSQLite(dbPath) else { return nil }
        defer { sqlite3_close(db) }
        var stmt: OpaquePointer?
        guard sqlite3_prepare_v2(db, "SELECT id, json, time FROM hist_song ORDER BY ord DESC LIMIT 1", -1, &stmt, nil) == SQLITE_OK else {
            return nil
        }
        defer { sqlite3_finalize(stmt) }
        guard sqlite3_step(stmt) == SQLITE_ROW else { return nil }
        guard let jsonC = sqlite3_column_text(stmt, 1), let timeC = sqlite3_column_text(stmt, 2) else { return nil }
        let jsonText = String(cString: jsonC)
        let timeText = String(cString: timeC)
        guard let data = jsonText.data(using: .utf8),
              let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else { return nil }
        let songID = jsonString(obj["id"])
        guard !songID.isEmpty else { return nil }
        return parseSongObject(songID: songID, obj: obj, startedAt: parseLocalDateTime(timeText))
    }

    private func parseSongObject(songID: String, obj: [String: Any], startedAt: Date? = nil) -> BodianSongMeta? {
        let title = (obj["name"] as? String ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        if title.isEmpty { return nil }
        var artist = (obj["artist"] as? String ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        if artist.isEmpty, let artists = obj["artists"] as? [[String: Any]] {
            artist = artists.compactMap { ($0["name"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) }
                .filter { !$0.isEmpty }.joined(separator: " / ")
        }
        let album = (obj["album"] as? String ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        let pic = (obj["albumPic"] as? String ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        let pic120 = (obj["albumPic120"] as? String ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        let rawDur = jsonDouble(obj["duration"])
        let durationMs = rawDur <= 0 ? 0 : Int(rawDur > 10_000 ? rawDur : rawDur * 1000)
        return BodianSongMeta(
            songID: songID, title: title, artist: artist, album: album,
            durationMs: durationMs, picURL: pic, pic120URL: pic120, startedAt: startedAt
        )
    }

    private func jsonString(_ value: Any?) -> String {
        if let s = value as? String { return s }
        if let n = value as? NSNumber { return n.stringValue }
        return ""
    }

    private func jsonDouble(_ value: Any?) -> Double {
        if let n = value as? NSNumber { return n.doubleValue }
        if let s = value as? String { return Double(s) ?? 0 }
        return 0
    }

    // MARK: - Local time parsing

    private func parseLocalDateTime(_ raw: String) -> Date? {
        let s = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !s.isEmpty else { return nil }
        let parts = s.split(separator: " ", maxSplits: 1)
        guard parts.count == 2 else { return nil }
        let dparts = parts[0].split(separator: "-").compactMap { Int($0) }
        let tparts = parts[1].split(separator: ":")
        guard dparts.count == 3, tparts.count >= 3 else { return nil }
        let secParts = tparts[2].split(separator: ".")
        guard let hour = Int(tparts[0]), let minute = Int(tparts[1]), let second = Int(secParts[0]) else { return nil }
        var fracMs = 0
        if secParts.count > 1 {
            let digits = String(secParts[1])
            let padded = (digits + "000").prefix(3)
            fracMs = Int(padded) ?? 0
        }
        var comps = DateComponents()
        comps.year = dparts[0]
        comps.month = dparts[1]
        comps.day = dparts[2]
        comps.hour = hour
        comps.minute = minute
        comps.second = second
        comps.nanosecond = fracMs * 1_000_000
        return Self.calendar.date(from: comps)
    }

    private func parseLineTimestamp(_ line: String) -> Date? {
        guard line.count >= 23 else { return nil }
        return parseLocalDateTime(String(line.prefix(23)))
    }

    private func regexGroups(_ re: NSRegularExpression?, _ text: String) -> [String]? {
        guard let re else { return nil }
        let ns = text as NSString
        guard let m = re.firstMatch(in: text, range: NSRange(location: 0, length: ns.length)) else { return nil }
        var out: [String] = []
        for i in 0..<m.numberOfRanges {
            let r = m.range(at: i)
            out.append(r.location == NSNotFound ? "" : ns.substring(with: r))
        }
        return out
    }

    // MARK: - Log parsing

    private func loadLog() -> LogSnapshot {
        guard let path = logPath() else { return LogSnapshot() }
        let mt = mtime(of: path) ?? 0
        let size = (try? FileManager.default.attributesOfItem(atPath: path)[.size] as? NSNumber)?.int64Value ?? 0
        let key = "\(path)|\(size)|\(String(format: "%.6f", mt))"
        if key == logCacheKey, let cached = logSnapshot { return cached }

        guard let handle = try? FileHandle(forReadingFrom: URL(fileURLWithPath: path)) else {
            return LogSnapshot()
        }
        defer { try? handle.close() }
        let maxBytes: UInt64 = 8 * 1024 * 1024
        var data = Data()
        if UInt64(size) > maxBytes, size > 0 {
            try? handle.seek(toOffset: UInt64(size) - maxBytes / 2)
            data = (try? handle.readToEnd()) ?? Data()
        } else {
            data = (try? handle.readToEnd()) ?? Data()
        }
        guard let text = String(data: data, encoding: .utf8) else { return LogSnapshot() }

        var snap = LogSnapshot()
        struct RawQueueEntry {
            let index: Int
            let id: String
            let rawTitle: String
            let rawArtist: String
        }
        var rawQueue: [Int: RawQueueEntry] = [:]
        var lastQueueBlockIndexZero = false

        for line in text.components(separatedBy: .newlines) {
            if line.isEmpty { continue }

            if line.contains("mpv playing event=") {
                if let r = line.range(of: "mpv playing event="), let ts = parseLineTimestamp(line) {
                    let value = line[r.upperBound...].hasPrefix("true")
                    snap.events.append((ts, value))
                    snap.playing = value
                }
            }

            if line.contains("Add recommend list: ") {
                if let r = line.range(of: "Add recommend list: ") {
                    let rest = line[r.upperBound...].trimmingCharacters(in: .whitespacesAndNewlines)
                    if let colon = rest.range(of: ": "),
                       let idx = Int(rest[..<colon.lowerBound]),
                       let dash = rest[colon.upperBound...].firstIndex(of: "-") {
                        let id = String(rest[colon.upperBound..<dash])
                        let afterID = String(rest[rest.index(after: dash)...])
                        let comps = afterID.components(separatedBy: "-")
                        var title = afterID
                        var artist = ""
                        if comps.count >= 3 {
                            title = comps.dropLast(2).joined(separator: "-")
                            artist = comps[comps.count - 2]
                        } else if comps.count == 2 {
                            title = comps[0]
                            artist = comps[1]
                        }
                        if idx == 0 {
                            // A new queue block starts at index 0; discard entries from an older list.
                            rawQueue.removeAll()
                            lastQueueBlockIndexZero = true
                        } else if lastQueueBlockIndexZero && idx == 0 {
                            rawQueue.removeAll()
                        }
                        rawQueue[idx] = RawQueueEntry(index: idx, id: id, rawTitle: title, rawArtist: artist)
                    }
                }
            }

            if line.contains("play: name: "), let groups = regexGroups(Self.playLineRegex, line), groups.count >= 5 {
                let idx = Int(groups[1]) ?? 0
                let total = Int(groups[2]) ?? 0
                let title = groups[3].trimmingCharacters(in: .whitespacesAndNewlines)
                let id = groups[4]
                if total > 0 { snap.queueTotal = total }
                if !id.isEmpty {
                    snap.queueIndexByID[id] = idx
                    if !title.isEmpty {
                        let existing = snap.metaByID[id]
                        if existing == nil {
                            snap.metaByID[id] = BodianSongMeta(
                                songID: id, title: title, artist: "", album: "",
                                durationMs: 0, picURL: "", pic120URL: "", startedAt: nil
                            )
                        }
                    }
                    if let ts = parseLineTimestamp(line) {
                        snap.playLineTimes[id] = ts
                    }
                }
            }

            if line.contains("歌曲的完整参数信息:{") {
                if let groups = regexGroups(Self.metaRegex, line), groups.count >= 7 {
                    let id = groups[1]
                    let title = groups[2].trimmingCharacters(in: .whitespacesAndNewlines)
                    let album = groups[3].trimmingCharacters(in: .whitespacesAndNewlines)
                    let pic = groups[4].trimmingCharacters(in: .whitespacesAndNewlines)
                    let pic120 = groups[5].trimmingCharacters(in: .whitespacesAndNewlines)
                    let artist = groups[6].trimmingCharacters(in: .whitespacesAndNewlines)
                    var durationMs = 0
                    if let dGroups = regexGroups(Self.durationRegex, line), dGroups.count >= 2,
                       let secs = Double(dGroups[1]), secs > 0 {
                        durationMs = Int(secs * 1000)
                    }
                    if !id.isEmpty && !title.isEmpty {
                        snap.metaByID[id] = BodianSongMeta(
                            songID: id, title: title, artist: artist, album: album,
                            durationMs: durationMs, picURL: pic, pic120URL: pic120,
                            startedAt: snap.playLineTimes[id]
                        )
                    }
                }
            }

            if line.contains("mlyric.kuwo.cn/mobi.s?") {
                if let start = line.range(of: "http"), let endIdx = line[start.lowerBound...].firstIndex(where: { $0.isWhitespace }) {
                    let uri = String(line[start.lowerBound..<endIdx]).trimmingCharacters(in: CharacterSet(charactersIn: "\""))
                    if let qr = uri.range(of: "q=") {
                        let qPart = uri[qr.upperBound...].prefix { $0 != "&" }
                        let qText = String(qPart).removingPercentEncoding ?? String(qPart)
                        if let decoded = Data(base64Encoded: qText), let inner = String(data: decoded, encoding: .utf8),
                           let ridRange = inner.range(of: "rid=") {
                            let rid = String(inner[ridRange.upperBound...].prefix { $0.isNumber })
                            if !rid.isEmpty { snap.lyricURIs[rid] = uri }
                        }
                    }
                }
            }

            if line.contains("uid=") && line.contains("token=") {
                if let ur = line.range(of: "uid=") {
                    let uid = String(line[ur.upperBound...].prefix { $0.isNumber })
                    if let tr = line.range(of: "token=", range: ur.upperBound..<line.endIndex) {
                        let token = String(line[tr.upperBound...].prefix { $0.isHexDigit })
                        if !uid.isEmpty && !token.isEmpty {
                            snap.uid = uid
                            snap.token = token
                        }
                    }
                }
            }
        }

        var items: [QueueItem] = []
        for idx in rawQueue.keys.sorted() {
            guard let raw = rawQueue[idx] else { continue }
            let meta = snap.metaByID[raw.id]
            let title = meta?.title.isEmpty == false ? meta!.title : raw.rawTitle
            let artist = meta?.artist.isEmpty == false ? meta!.artist : raw.rawArtist
            items.append(QueueItem(
                trackID: raw.id,
                title: title,
                artist: artist,
                durationMs: meta?.durationMs ?? 0
            ))
        }
        snap.queueItems = items
        if snap.queueTotal <= 0 { snap.queueTotal = items.count }
        if snap.events.count > 2000 {
            snap.events = Array(snap.events.suffix(2000))
        }
        logCacheKey = key
        logSnapshot = snap
        return snap
    }

    // MARK: - Artwork

    private func md5Hex(_ text: String) -> String {
        Insecure.MD5.hash(data: Data(text.utf8)).map { String(format: "%02x", $0) }.joined()
    }

    private func localArtwork(for url: String) -> Data? {
        guard !url.isEmpty else { return nil }
        let path = Self.supportRoot + "/artwork_cache/" + md5Hex(url) + ".img"
        guard let attrs = try? FileManager.default.attributesOfItem(atPath: path),
              let size = attrs[.size] as? NSNumber, size.intValue > 512,
              let data = try? Data(contentsOf: URL(fileURLWithPath: path)) else { return nil }
        return data
    }

    private func httpGetData(_ urlString: String, timeout: TimeInterval) -> Data? {
        guard let url = URL(string: urlString) else { return nil }
        var request = URLRequest(url: url, timeoutInterval: timeout)
        request.setValue("Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7)", forHTTPHeaderField: "User-Agent")
        request.setValue("https://www.kuwo.cn/", forHTTPHeaderField: "Referer")
        let sem = DispatchSemaphore(value: 0)
        var result: Data?
        let task = URLSession.shared.dataTask(with: request) { data, _, _ in
            result = data
            sem.signal()
        }
        task.resume()
        if sem.wait(timeout: .now() + timeout + 1.0) == .timedOut {
            task.cancel()
            return nil
        }
        return result
    }

    private func downloadArtwork(_ rawURL: String) -> Data? {
        if rawURL.isEmpty { return nil }
        var urlString = rawURL
        if urlString.hasPrefix("http://") {
            urlString = "https://" + urlString.dropFirst("http://".count)
        }
        if let data = httpGetData(urlString, timeout: 6.0), data.count > 512 {
            return data
        }
        return nil
    }

    private func scheduleArtwork(_ meta: BodianSongMeta) {
        assetQueue.async { [weak self] in
            guard let self else { return }
            var data: Data?
            if let local = self.localArtwork(for: meta.picURL) {
                data = local
            } else if !meta.pic120URL.isEmpty, let local120 = self.localArtwork(for: meta.pic120URL) {
                data = local120
            }
            if data == nil {
                data = self.downloadArtwork(meta.picURL)
            }
            if data == nil, !meta.pic120URL.isEmpty {
                data = self.downloadArtwork(meta.pic120URL)
            }
            self.cacheLock.lock()
            if let data {
                self.artCache[meta.songID] = data
                self.artRetryAt.removeValue(forKey: meta.songID)
            } else {
                self.artRetryAt[meta.songID] = Date().addingTimeInterval(8.0)
            }
            self.inFlightArt.remove(meta.songID)
            self.cacheLock.unlock()
        }
    }

    private func resolveArtwork(songID: String, meta: BodianSongMeta) -> Data? {
        cacheLock.lock()
        if let cached = artCache[songID] {
            cacheLock.unlock()
            return cached
        }
        if let retry = artRetryAt[songID], Date() < retry {
            cacheLock.unlock()
            return nil
        }
        let shouldFetch = !inFlightArt.contains(songID)
        if shouldFetch { inFlightArt.insert(songID) }
        cacheLock.unlock()
        if shouldFetch { scheduleArtwork(meta) }
        return nil
    }

    // MARK: - Lyrics

    private func encodeQueryValue(_ value: String) -> String {
        var allowed = CharacterSet.alphanumerics
        allowed.insert(charactersIn: "-_.~")
        return value.addingPercentEncoding(withAllowedCharacters: allowed) ?? value
    }

    private func cleanedLRC(_ raw: String) -> String {
        guard let regex = try? NSRegularExpression(pattern: #"<[^>]*>"#) else { return raw }
        let ns = raw as NSString
        return regex.stringByReplacingMatches(in: raw, range: NSRange(location: 0, length: ns.length), withTemplate: "")
    }

    private func fetchLyrics(songID: String, metaTitle: String, metaArtist: String, uri: String, uid: String, token: String) -> [LyricLine] {
        var requestURL = uri
        if requestURL.isEmpty {
            guard !uid.isEmpty, !token.isEmpty else { return [] }
            let inner = "type=lyric&req=2&lrcx=1&rid=\(songID)&songname=\(encodeQueryValue(metaTitle))&artist=\(encodeQueryValue(metaArtist))&corp=kuwo&fromchannel=bodian"
            let b64 = Data(inner.utf8).base64EncodedString()
            let qEncoded = encodeQueryValue(b64)
            requestURL = "https://mlyric.kuwo.cn/mobi.s?f=bodian&q=\(qEncoded)&uid=\(uid)&token=\(token)"
        }
        guard let data = httpGetData(requestURL, timeout: 6.0),
              let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let content = (obj["data"] as? [String: Any])?["content"] as? String,
              let rawData = Data(base64Encoded: content),
              let lrc = String(data: rawData, encoding: .utf8) else {
            return []
        }
        return NetEaseClient.parseLRC(cleanedLRC(lrc), "")
    }

    private func scheduleLyrics(songID: String, meta: BodianSongMeta, uri: String, uid: String, token: String) {
        assetQueue.async { [weak self] in
            guard let self else { return }
            let parsed = self.fetchLyrics(songID: songID, metaTitle: meta.title, metaArtist: meta.artist,
                                          uri: uri, uid: uid, token: token)
            self.cacheLock.lock()
            self.lyricsCache[songID] = parsed
            self.inFlightLyrics.remove(songID)
            self.cacheLock.unlock()
        }
    }

    private func resolveLyrics(songID: String, meta: BodianSongMeta, log: LogSnapshot) -> [LyricLine] {
        cacheLock.lock()
        if let cached = lyricsCache[songID] {
            cacheLock.unlock()
            return cached
        }
        let shouldFetch = !inFlightLyrics.contains(songID)
        if shouldFetch { inFlightLyrics.insert(songID) }
        cacheLock.unlock()
        if shouldFetch {
            scheduleLyrics(songID: songID, meta: meta,
                           uri: log.lyricURIs[songID] ?? "",
                           uid: log.uid, token: log.token)
        }
        return []
    }

    // MARK: - Poll

    func poll() -> TrackState {
        let volume = SystemAudio.shared.getVolume()
        var state = TrackState(
            running: Self.isBodianRunning(),
            playing: false, hasTrack: false, volume: volume,
            hideQueue: true,
            sourceID: "bodian", sourceName: "Bodian",
            sourceLabel: "波点音乐", accent: "#F59E0B"
        )
        guard state.running else { return state }
        guard let song = readCurrentSong() else { return state }
        let log = loadLog()

        let playing = log.playing ?? false
        let start = song.startedAt ?? log.playLineTimes[song.songID] ?? Date()
        var accumulated: TimeInterval = 0
        var activeStart: Date? = start
        for (ts, isPlaying) in log.events where ts > start {
            if isPlaying {
                if activeStart == nil { activeStart = ts }
            } else if let a = activeStart {
                accumulated += max(0, ts.timeIntervalSince(a))
                activeStart = nil
            }
        }
        if playing, let a = activeStart {
            accumulated += max(0, Date().timeIntervalSince(a))
        }
        var elapsedMs = max(0, Int(accumulated * 1000))
        if song.durationMs > 0 { elapsedMs = min(elapsedMs, song.durationMs) }

        var items = log.queueItems
        var qidx = -1
        if !items.isEmpty {
            if let found = items.firstIndex(where: { $0.trackID == song.songID }) {
                qidx = found
            } else if let hint = log.queueIndexByID[song.songID], hint >= 0, hint < items.count {
                qidx = hint
            }
            if qidx >= 0 {
                let old = items[qidx]
                items[qidx] = QueueItem(
                    trackID: song.songID,
                    title: old.title.isEmpty ? song.title : old.title,
                    artist: old.artist.isEmpty ? song.artist : old.artist,
                    durationMs: old.durationMs > 0 ? old.durationMs : song.durationMs
                )
            }
        }
        if qidx < 0 || items.isEmpty {
            if items.isEmpty {
                items = [QueueItem(trackID: song.songID, title: song.title, artist: song.artist, durationMs: song.durationMs)]
                qidx = 0
            }
        }

        let art = resolveArtwork(songID: song.songID, meta: song)
        let lyrics = resolveLyrics(songID: song.songID, meta: song, log: log)

        state.playing = playing
        state.hasTrack = true
        state.title = song.title
        state.artist = song.artist
        state.album = song.album
        state.elapsedMs = elapsedMs
        state.durationMs = song.durationMs
        state.artworkData = art
        state.artworkKey = art != nil ? "bodian:\(song.songID)" : ""
        state.lyrics = lyrics
        state.queue = items
        state.queueIndex = qidx
        state.hideQueue = true
        return state
    }

    // MARK: - Controls

    private static let appCommand: ((UInt32) -> Bool)? = {
        let path = "/System/Library/PrivateFrameworks/MediaRemote.framework/MediaRemote"
        guard let handle = dlopen(path, RTLD_NOW),
              let sym = dlsym(handle, "MRMediaRemoteSendCommandToApp") else { return nil }
        typealias Fn = @convention(c) (UInt32, UnsafeMutableRawPointer?, UnsafeMutableRawPointer?, UnsafeMutableRawPointer?, UnsafeMutableRawPointer?, UnsafeMutableRawPointer?, UnsafeMutableRawPointer?) -> Bool
        let fn = unsafeBitCast(sym, to: Fn.self)
        return { cmd in
            let bid = "cn.wenyu.bodian.bodianPc" as NSString
            return withExtendedLifetime(bid) {
                fn(cmd, nil, nil, Unmanaged.passUnretained(bid).toOpaque(), nil, nil, nil)
            }
        }
    }()

    private static func sendMediaKey(_ action: String) -> (Bool, String) {
        let cmd: UInt32
        switch action {
        case "play": cmd = 0
        case "pause": cmd = 1
        case "play_pause": cmd = 2
        case "next": cmd = 4
        case "previous": cmd = 5
        default: return (false, "unsupported media key: \(action)")
        }
        if let send = appCommand, send(cmd) {
            return (true, "mediaremote-app")
        }
        let keyCode: Int
        switch action {
        case "play_pause", "play", "pause": keyCode = 16
        case "next": keyCode = 17
        case "previous": keyCode = 18
        default: return (false, "unsupported media key: \(action)")
        }
        let script = """
        ObjC.import("AppKit");
        function sendKey(keyCode) {
          function post(isDown) {
            var flags = isDown ? 0xA00 : 0xB00;
            var data1 = (keyCode << 16) | flags;
            var ev = $.NSEvent.otherEventWithTypeLocationModifierFlagsTimestampWindowNumberContextSubtypeData1Data2(
              $.NSEventTypeSystemDefined, $.NSMakePoint(0, 0), flags, 0, 0, null, 8, data1, -1);
            $.CGEventPost($.kCGHIDEventTap, ev.CGEvent);
          }
          post(true); post(false);
        }
        function run(argv) { sendKey(parseInt(argv[0], 10)); return "ok"; }
        """
        if let res = NetEaseClient.runProcess("/usr/bin/osascript", ["-l", "JavaScript", "-e", script, String(keyCode)], timeout: 2.5),
           res.0 == 0 {
            return (true, "hid")
        }
        return (false, "bodian media key failed")
    }

    private func jsonInt(_ value: Any?) -> Int {
        if let n = value as? NSNumber { return n.intValue }
        if let s = value as? String { return Int(s) ?? 0 }
        return 0
    }

    func dispatch(command: String, payload: [String: Any]) -> (Bool, String) {
        switch command {
        case "play_pause", "play", "pause", "next", "previous":
            return Self.sendMediaKey(command)
        case "queue_play":
            return dispatchQueuePlay(payload)
        case "volume_up":
            return SystemAudio.shared.adjustVolume(jsonInt(payload["step"] ?? 5))
        case "volume_down":
            return SystemAudio.shared.adjustVolume(-jsonInt(payload["step"] ?? 5))
        case "set_volume":
            let vol = payload["volume"] ?? payload["value"] ?? 50
            return SystemAudio.shared.setVolume(jsonInt(vol))
        default:
            return (false, "unsupported command: \(command)")
        }
    }

    private func dispatchQueuePlay(_ payload: [String: Any]) -> (Bool, String) {
        let targetIdx = jsonInt(payload["index"] ?? -1)
        if targetIdx < 0 { return (false, "invalid queue index") }
        let items = loadLog().queueItems
        guard !items.isEmpty else { return (false, "bodian queue unavailable") }
        var curIdx = jsonInt(payload["current_index"] ?? -1)
        if curIdx < 0 || curIdx >= items.count {
            if let current = readCurrentSong(), let found = items.firstIndex(where: { $0.trackID == current.songID }) {
                curIdx = found
            }
        }
        if curIdx == targetIdx {
            if loadLog().playing == true { return (true, "already playing idx=\(targetIdx)") }
            return Self.sendMediaKey("play_pause")
        }
        if curIdx < 0 || curIdx >= items.count {
            return (false, "bodian current index unknown")
        }
        var delta = targetIdx - curIdx
        let total = items.count
        if total > 0 {
            if delta > total / 2 { delta -= total }
            else if delta < -(total / 2) { delta += total }
        }
        let action = delta > 0 ? "next" : "previous"
        for _ in 0..<abs(delta) {
            let (ok, msg) = Self.sendMediaKey(action)
            if !ok { return (false, msg) }
            Thread.sleep(forTimeInterval: 0.35)
        }
        return (true, "stepped \(action) x\(abs(delta)) -> idx=\(targetIdx)")
    }
}
