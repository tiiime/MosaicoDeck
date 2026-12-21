import Foundation
import AppKit
import SQLite3
import Darwin

struct NetEaseSongMeta {
    let songID: String
    let title: String
    let artist: String
    let album: String
    let durationMs: Int
    let picURL: String
}

final class NetEaseClient {
    private static let dataRoots = [
        (NSHomeDirectory() as NSString).appendingPathComponent("Library/Application Support/com.netease.163music"),
        (NSHomeDirectory() as NSString).appendingPathComponent("Library/Containers/com.netease.163music/Data"),
    ]

    private let cacheLock = NSLock()
    private let assetQueue = DispatchQueue(label: "com.mosaico.mosaicodeck.assets", qos: .utility)
    private var metaCache: [String: NetEaseSongMeta] = [:]
    private var artCache: [String: Data] = [:]
    private var wallThumbCache: [String: Data] = [:]
    private var wallThumbOrder: [String] = []
    private var artRetryAt: [String: Date] = [:]
    private var lyricsCache: [String: [LyricLine]] = [:]
    private var inFlightMeta: Set<String> = []
    private var inFlightArt: Set<String> = []
    private var inFlightLyrics: Set<String> = []
    private var queueFileCache: [String: (mtime: TimeInterval, items: [QueueItem], hint: Int)] = [:]
    private var elapsedAnchorMs: Int = 0
    private var elapsedAnchorDate: Date = Date()
    private var lastPlayingForTiming: Bool? = nil

    private var cachedRoot: String?
    private var rootCheckedAt: Date = .distantPast
    private var lastSongID: String = ""
    private var lastStartedTS: Double = 0
    private var manualPaused: Bool?
    private(set) var lastPlaying: Bool = false
    private(set) var lastQueueIndex: Int = -1
    private(set) var lastQueueItems: [QueueItem] = []

    static let mediaKeyMap: [String: UInt32] = [
        "play": 0,
        "pause": 1,
        "play_pause": 2,
        "next": 4,
        "previous": 5,
    ]

    private static let mediaRemoteSend: ((UInt32) -> Bool)? = {
        let path = "/System/Library/PrivateFrameworks/MediaRemote.framework/MediaRemote"
        guard let handle = dlopen(path, RTLD_NOW),
              let sym = dlsym(handle, "MRMediaRemoteSendCommand") else { return nil }
        typealias Fn = @convention(c) (UInt32, UnsafeMutableRawPointer?) -> Bool
        let fn = unsafeBitCast(sym, to: Fn.self)
        return { cmd in fn(cmd, nil) }
    }()

    // MARK: - Process / run helpers

    static func runProcess(_ executable: String, _ args: [String], timeout: TimeInterval = 3.0) -> (Int32, String)? {
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: executable)
        proc.arguments = args
        let outPipe = Pipe()
        let errPipe = Pipe()
        proc.standardOutput = outPipe
        proc.standardError = errPipe
        let sem = DispatchSemaphore(value: 0)
        proc.terminationHandler = { _ in sem.signal() }
        do {
            try proc.run()
        } catch {
            return nil
        }
        if sem.wait(timeout: .now() + timeout) == .timedOut {
            proc.terminate()
            _ = sem.wait(timeout: .now() + 1.0)
            return nil
        }
        let out = outPipe.fileHandleForReading.readDataToEndOfFile()
        let text = String(data: out, encoding: .utf8) ?? ""
        return (proc.terminationStatus, text.trimmingCharacters(in: .whitespacesAndNewlines))
    }

    static func isNetEaseRunning() -> Bool {
        let apps = NSWorkspace.shared.runningApplications
        return apps.contains { app in
            if app.bundleIdentifier == "com.netease.163music" { return true }
            let name = app.localizedName ?? ""
            return name == "NeteaseMusic" || name.contains("网易云音乐")
        }
    }

    // MARK: - Media controls / volume

    static func sendMediaKey(_ action: String) -> (Bool, String) {
        guard let cmd = mediaKeyMap[action] else { return (false, "unsupported media key: \(action)") }
        if let send = mediaRemoteSend, send(cmd) {
            return (true, "mediaremote")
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
        if let res = runProcess("/usr/bin/osascript", ["-l", "JavaScript", "-e", script, String(keyCode)], timeout: 2.5),
           res.0 == 0 {
            return (true, "hid")
        }
        return (false, "hid media key failed")
    }

    func getSystemVolume(ttl: TimeInterval = 2.0) -> Int {
        SystemAudio.shared.getVolume(ttl: ttl)
    }

    func invalidateVolumeCache() {
        SystemAudio.shared.invalidate()
    }

    @discardableResult
    func setSystemVolume(_ percent: Int) -> (Bool, String) {
        SystemAudio.shared.setVolume(percent)
    }

    // MARK: - Filesystem / SQLite helpers

    private func findLatestDataRoot() -> String? {
        var best: String?
        var bestMT: TimeInterval = 0
        for root in Self.dataRoots {
            let probes = [
                root + "/Documents/storage/sqlite_storage.sqlite3",
                root + "/Caches/online_play_cache",
                root + "/Library/Caches/online_play_cache",
            ]
            for p in probes {
                if let mt = mtime(of: p), mt > bestMT {
                    bestMT = mt
                    best = root
                }
            }
        }
        return best
    }

    func dataRoot() -> String? {
        let now = Date()
        if cachedRoot == nil || now.timeIntervalSince(rootCheckedAt) > 30 {
            cachedRoot = findLatestDataRoot()
            rootCheckedAt = now
        }
        return cachedRoot
    }

    private func mtime(of path: String) -> TimeInterval? {
        var info = stat()
        if lstat(path, &info) != 0 { return nil }
        return TimeInterval(info.st_mtimespec.tv_sec) + TimeInterval(info.st_mtimespec.tv_nsec) / 1_000_000_000.0
    }

    private func scanLatestSongID(_ root: String) -> (songID: String, startedTS: Double)? {
        var candidates: [(Double, String)] = []
        let fm = FileManager.default
        for rel in ["Caches/online_play_cache", "Library/Caches/online_play_cache"] {
            let dir = root + "/" + rel
            guard let names = try? fm.contentsOfDirectory(atPath: dir) else { continue }
            for name in names where name.hasSuffix(".info") || name.hasSuffix(".uc!") {
                let digits = name.prefix { $0.isNumber }
                guard !digits.isEmpty, name.dropFirst(digits.count).hasPrefix("-_-_") else { continue }
                let path = dir + "/" + name
                if let mt = mtime(of: path) {
                    candidates.append((mt, String(digits)))
                }
            }
        }
        let dbPath = root + "/Documents/storage/sqlite_storage.sqlite3"
        if fm.fileExists(atPath: dbPath), let db = openSQLite(dbPath) {
            defer { sqlite3_close(db) }
            if let row = sqliteRows(db, sql: "SELECT id, playtime FROM historyTracks ORDER BY playtime DESC LIMIT 1").first,
               let id = row[0], !id.isEmpty,
               let pt = Double(row[1] ?? "") {
                candidates.append((pt / 1000.0, id))
            }
            if let row = sqliteRows(db, sql: "SELECT resourceId, updateTime FROM playingCount WHERE resourceType='track' ORDER BY updateTime DESC LIMIT 1").first,
               let id = row[0], !id.isEmpty,
               let pt = Double(row[1] ?? "") {
                candidates.append((pt / 1000.0 - 0.5, id))
            }
        }
        guard let best = candidates.max(by: { $0.0 < $1.0 }) else { return nil }
        return (best.1, best.0)
    }

    private func openSQLite(_ path: String) -> OpaquePointer? {
        var db: OpaquePointer?
        if sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, nil) != SQLITE_OK {
            if db != nil { sqlite3_close(db) }
            return nil
        }
        return db
    }

    private func sqliteRows(_ db: OpaquePointer, sql: String) -> [[String?]] {
        var stmt: OpaquePointer?
        var rows: [[String?]] = []
        if sqlite3_prepare_v2(db, sql, -1, &stmt, nil) == SQLITE_OK {
            while sqlite3_step(stmt) == SQLITE_ROW {
                let count = sqlite3_column_count(stmt)
                var row: [String?] = []
                for i in 0..<count {
                    if let cstr = sqlite3_column_text(stmt, i) {
                        row.append(String(cString: cstr))
                    } else {
                        row.append(nil)
                    }
                }
                rows.append(row)
            }
        }
        sqlite3_finalize(stmt)
        return rows
    }

    // MARK: - JSON helpers

    private func jsonString(_ value: Any?) -> String {
        if let s = value as? String { return s }
        if let n = value as? NSNumber { return n.stringValue }
        return ""
    }

    private func jsonInt(_ value: Any?) -> Int {
        if let n = value as? NSNumber { return n.intValue }
        if let s = value as? String { return Int(s) ?? 0 }
        return 0
    }

    private func jsonDouble(_ value: Any?) -> Double {
        if let n = value as? NSNumber { return n.doubleValue }
        if let s = value as? String { return Double(s) ?? 0 }
        return 0
    }

    private func parseSongJSON(songID: String, obj: [String: Any]) -> NetEaseSongMeta? {
        let title = (obj["name"] as? String ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        if title.isEmpty { return nil }
        let artistsRaw = (obj["artists"] as? [[String: Any]]) ?? (obj["ar"] as? [[String: Any]]) ?? []
        let artist = artistsRaw.compactMap { ($0["name"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }.joined(separator: " / ")
        let albumObj = (obj["album"] as? [String: Any]) ?? (obj["al"] as? [String: Any]) ?? [:]
        let album = (albumObj["name"] as? String ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        let picURL = (albumObj["picUrl"] as? String ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        var durationMs = 0
        for key in ["duration", "dt"] {
            let val = jsonDouble(obj[key])
            if val > 0 { durationMs = Int(val); break }
        }
        return NetEaseSongMeta(songID: songID, title: title, artist: artist, album: album, durationMs: durationMs, picURL: picURL)
    }

    private func lookupSQLiteMeta(root: String, songID: String) -> NetEaseSongMeta? {
        let dbPath = root + "/Documents/storage/sqlite_storage.sqlite3"
        guard FileManager.default.fileExists(atPath: dbPath), let db = openSQLite(dbPath) else { return nil }
        defer { sqlite3_close(db) }
        let queries = [
            ("SELECT jsonStr FROM historyTracks WHERE CAST(id AS TEXT)=? LIMIT 1", true),
            ("SELECT jsonStr FROM dbTrack WHERE CAST(id AS TEXT)=? LIMIT 1", true),
            ("SELECT track FROM web_track WHERE CAST(tid AS TEXT)=? LIMIT 1", false),
        ]
        for (sql, _) in queries {
            var stmt: OpaquePointer?
            if sqlite3_prepare_v2(db, sql, -1, &stmt, nil) == SQLITE_OK {
                let transient = unsafeBitCast(-1, to: sqlite3_destructor_type.self)
                sqlite3_bind_text(stmt, 1, songID, -1, transient)
                if sqlite3_step(stmt) == SQLITE_ROW, let cstr = sqlite3_column_text(stmt, 0) {
                    let text = String(cString: cstr)
                    if let data = text.data(using: .utf8),
                       let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                       let meta = parseSongJSON(songID: songID, obj: obj) {
                        sqlite3_finalize(stmt)
                        return meta
                    }
                }
            }
            sqlite3_finalize(stmt)
        }
        return nil
    }

    private func httpGetData(_ urlString: String, timeout: TimeInterval) -> Data? {
        guard let url = URL(string: urlString) else { return nil }
        var request = URLRequest(url: url, timeoutInterval: timeout)
        request.setValue("Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7)", forHTTPHeaderField: "User-Agent")
        request.setValue("https://music.163.com/", forHTTPHeaderField: "Referer")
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

    private func fetchPublicSongMeta(songID: String) -> NetEaseSongMeta? {
        let url = "https://music.163.com/api/song/detail/?id=\(songID)&ids=%5B\(songID)%5D"
        guard let data = httpGetData(url, timeout: 4.0),
              let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let songs = obj["songs"] as? [[String: Any]],
              let first = songs.first else { return nil }
        return parseSongJSON(songID: songID, obj: first)
    }

    private func schedulePublicMeta(_ songID: String) {
        assetQueue.async { [weak self] in
            guard let self else { return }
            let pub = self.fetchPublicSongMeta(songID: songID)
            self.cacheLock.lock()
            if let pub, !pub.picURL.isEmpty {
                if let existing = self.metaCache[songID] {
                    if existing.picURL.isEmpty {
                        self.metaCache[songID] = NetEaseSongMeta(
                            songID: existing.songID, title: existing.title, artist: existing.artist,
                            album: existing.album, durationMs: existing.durationMs, picURL: pub.picURL
                        )
                    }
                } else {
                    self.metaCache[songID] = pub
                }
            }
            self.inFlightMeta.remove(songID)
            self.cacheLock.unlock()
        }
    }

    private func resolveMeta(root: String, songID: String) -> NetEaseSongMeta? {
        cacheLock.lock()
        let cached = metaCache[songID]
        let cachedPicEmpty = cached?.picURL.isEmpty ?? false
        var needFetchMeta = false
        if cached == nil {
            needFetchMeta = !inFlightMeta.contains(songID)
            if needFetchMeta { inFlightMeta.insert(songID) }
        } else if cachedPicEmpty && !inFlightMeta.contains(songID) {
            inFlightMeta.insert(songID)
            needFetchMeta = true
        }
        cacheLock.unlock()

        if let cached {
            if cachedPicEmpty && needFetchMeta {
                schedulePublicMeta(songID)
            }
            return cached
        }

        if let local = lookupSQLiteMeta(root: root, songID: songID) {
            cacheLock.lock()
            var found = metaCache[songID] ?? local
            let needPub = found.picURL.isEmpty
            if needPub {
                if !inFlightMeta.contains(songID) { inFlightMeta.insert(songID) }
            }
            metaCache[songID] = found
            if let pub = metaCache[songID], !pub.picURL.isEmpty, found.picURL.isEmpty { found = pub }
            cacheLock.unlock()
            if needPub && needFetchMeta {
                schedulePublicMeta(songID)
            } else if !needPub && needFetchMeta {
                cacheLock.lock()
                inFlightMeta.remove(songID)
                cacheLock.unlock()
            }
            return found
        }

        if needFetchMeta {
            schedulePublicMeta(songID)
        }
        return nil
    }

    static func parseLRC(_ lrcText: String, _ tlrcText: String) -> [LyricLine] {
        guard !lrcText.isEmpty else { return [] }
        let pattern = "\\[(\\d{1,3}):(\\d{2})(?:[.:](\\d{1,3}))?\\]"
        guard let regex = try? NSRegularExpression(pattern: pattern) else { return [] }

        func extract(_ raw: String) -> [(Int, String)] {
            var rows: [(Int, String)] = []
            for line in raw.components(separatedBy: .newlines) {
                let ns = line as NSString
                let matches = regex.matches(in: line, range: NSRange(location: 0, length: ns.length))
                if matches.isEmpty { continue }
                let body = regex.stringByReplacingMatches(in: line, range: NSRange(location: 0, length: ns.length), withTemplate: "")
                    .trimmingCharacters(in: .whitespacesAndNewlines)
                if body.isEmpty { continue }
                for m in matches {
                    let mins = Int(ns.substring(with: m.range(at: 1))) ?? 0
                    let secs = Int(ns.substring(with: m.range(at: 2))) ?? 0
                    var frac = ""
                    if m.range(at: 3).location != NSNotFound {
                        frac = ns.substring(with: m.range(at: 3))
                    }
                    let ms: Int
                    if frac.isEmpty { ms = 0 }
                    else if frac.count == 1 { ms = (Int(frac) ?? 0) * 100 }
                    else if frac.count == 2 { ms = (Int(frac) ?? 0) * 10 }
                    else { ms = Int(frac.prefix(3)) ?? 0 }
                    rows.append((mins * 60000 + secs * 1000 + ms, body))
                }
            }
            rows.sort { $0.0 < $1.0 }
            return rows
        }

        let origRows = extract(lrcText)
        if origRows.isEmpty { return [] }
        let transRows = tlrcText.isEmpty ? [] : extract(tlrcText)
        var transMap: [Int: String] = [:]
        for (ts, txt) in transRows { transMap[ts] = txt }
        var result: [LyricLine] = []
        for (ts, txt) in origRows {
            var trans = transMap[ts] ?? ""
            if trans.isEmpty && !transRows.isEmpty {
                for (tTs, tTxt) in transRows where abs(tTs - ts) <= 350 {
                    trans = tTxt
                    break
                }
            }
            result.append(LyricLine(timeMs: ts, text: txt, translation: trans))
        }
        return result
    }

    private func scheduleLyrics(_ songID: String) {
        assetQueue.async { [weak self] in
            guard let self else { return }
            var parsed: [LyricLine] = []
            let url = "https://music.163.com/api/song/lyric?id=\(songID)&lv=1&tv=1"
            if let data = self.httpGetData(url, timeout: 4.0),
               let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] {
                let lrc = ((obj["lrc"] as? [String: Any])?["lyric"] as? String) ?? ""
                let tlrc = ((obj["tlyric"] as? [String: Any])?["lyric"] as? String) ?? ""
                parsed = Self.parseLRC(lrc, tlrc)
            }
            self.cacheLock.lock()
            self.lyricsCache[songID] = parsed
            self.inFlightLyrics.remove(songID)
            self.cacheLock.unlock()
        }
    }

    private func resolveLyrics(songID: String) -> [LyricLine] {
        cacheLock.lock()
        if let cached = lyricsCache[songID] {
            cacheLock.unlock()
            return cached
        }
        let shouldFetch = !inFlightLyrics.contains(songID)
        if shouldFetch { inFlightLyrics.insert(songID) }
        cacheLock.unlock()
        if shouldFetch { scheduleLyrics(songID) }
        return []
    }

    private func downloadArtworkURL(_ rawURL: String, sizeParam: Int = 480) -> Data? {
        if rawURL.isEmpty { return nil }
        var urlString = rawURL
        if urlString.hasPrefix("http://") {
            urlString = "https://" + urlString.dropFirst("http://".count)
        }
        var candidates: [String] = []
        if urlString.contains("param=") {
            candidates.append(urlString)
        } else {
            let p = "param=\(sizeParam)y\(sizeParam)"
            candidates.append(urlString + (urlString.contains("?") ? "&\(p)" : "?\(p)"))
            candidates.append(urlString)
        }
        for candidate in candidates {
            if let data = httpGetData(candidate, timeout: 5.0), data.count > 512 {
                return data
            }
        }
        return nil
    }

    func fetchWallThumbnail(trackID: String, picURL initialPicURL: String) -> Data? {
        if trackID.isEmpty && initialPicURL.isEmpty { return nil }
        let cacheKey: String = {
            if !initialPicURL.isEmpty, let comps = URLComponents(string: initialPicURL), !comps.path.isEmpty {
                return "pic:" + comps.path.lowercased()
            }
            return trackID.isEmpty ? initialPicURL : "id:" + trackID
        }()
        cacheLock.lock()
        if let cached = wallThumbCache[cacheKey] {
            cacheLock.unlock()
            return cached
        }
        let cachedMetaURL = trackID.isEmpty ? "" : (metaCache[trackID]?.picURL ?? "")
        let root = cachedRoot
        cacheLock.unlock()

        var url = !initialPicURL.isEmpty ? initialPicURL : cachedMetaURL
        if url.isEmpty, !trackID.isEmpty {
            if let root, let local = lookupSQLiteMeta(root: root, songID: trackID), !local.picURL.isEmpty {
                url = local.picURL
            } else if let pub = fetchPublicSongMeta(songID: trackID), !pub.picURL.isEmpty {
                url = pub.picURL
            }
        }
        guard !url.isEmpty, let data = downloadArtworkURL(url, sizeParam: 160) else { return nil }
        cacheLock.lock()
        if wallThumbCache[cacheKey] == nil {
            wallThumbOrder.append(cacheKey)
        }
        wallThumbCache[cacheKey] = data
        while wallThumbOrder.count > 96 {
            let old = wallThumbOrder.removeFirst()
            wallThumbCache.removeValue(forKey: old)
        }
        cacheLock.unlock()
        return data
    }

    private func scheduleArtwork(songID: String, initialPicURL: String) {
        assetQueue.async { [weak self] in
            guard let self else { return }
            var picURL = initialPicURL
            var data: Data?
            if !picURL.isEmpty {
                data = self.downloadArtworkURL(picURL)
            }
            if data == nil {
                if let pub = self.fetchPublicSongMeta(songID: songID), !pub.picURL.isEmpty {
                    if pub.picURL != picURL {
                        picURL = pub.picURL
                        self.cacheLock.lock()
                        if let existing = self.metaCache[songID], existing.picURL.isEmpty {
                            self.metaCache[songID] = NetEaseSongMeta(
                                songID: existing.songID, title: existing.title, artist: existing.artist,
                                album: existing.album, durationMs: existing.durationMs, picURL: pub.picURL
                            )
                        }
                        self.cacheLock.unlock()
                    }
                    data = self.downloadArtworkURL(picURL)
                }
            }
            self.cacheLock.lock()
            if let data {
                self.artCache[songID] = data
                self.artRetryAt.removeValue(forKey: songID)
            } else {
                self.artRetryAt[songID] = Date().addingTimeInterval(8.0)
            }
            self.inFlightArt.remove(songID)
            self.cacheLock.unlock()
        }
    }

    private func resolveArtwork(songID: String, meta: NetEaseSongMeta) -> Data? {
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
        if shouldFetch {
            scheduleArtwork(songID: songID, initialPicURL: meta.picURL)
        }
        return nil
    }

    private func leveldbRecentlyActive(root: String, window: TimeInterval = 15.0) -> Bool {
        let dir = root + "/Documents/storage/CEFCache/Local Storage/leveldb"
        guard let names = try? FileManager.default.contentsOfDirectory(atPath: dir) else { return false }
        let now = Date().timeIntervalSince1970
        for name in names where name.hasSuffix(".log") {
            if let mt = mtime(of: dir + "/" + name), now - mt <= window { return true }
        }
        return false
    }

    private func parseQueueItem(_ raw: [String: Any]) -> QueueItem? {
        let tr = (raw["track"] as? [String: Any]) ?? raw
        let title = (tr["name"] as? String ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        if title.isEmpty { return nil }
        let tid = jsonString(tr["id"]).isEmpty ? jsonString(raw["id"]) : jsonString(tr["id"])
        let artistsRaw = (tr["artists"] as? [[String: Any]]) ?? (tr["ar"] as? [[String: Any]]) ?? []
        let artist = artistsRaw.compactMap { ($0["name"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }.joined(separator: " / ")
        var durMs = 0
        for key in ["duration", "dt"] {
            let val = jsonDouble(tr[key])
            if val > 0 { durMs = Int(val); break }
        }
        let albumObj = (tr["album"] as? [String: Any]) ?? (tr["al"] as? [String: Any]) ?? [:]
        let picURL = (albumObj["picUrl"] as? String ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        return QueueItem(trackID: tid, title: title, artist: artist, durationMs: durMs, picURL: picURL)
    }

    private func readQueueFile(_ path: String) -> (items: [QueueItem], hint: Int, mtime: TimeInterval) {
        guard let mt = mtime(of: path),
              let data = try? Data(contentsOf: URL(fileURLWithPath: path)),
              let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            return ([], -1, 0)
        }
        var rawItems: [Any] = []
        var hint = -1
        if let queue = obj["queue"] as? [Any] {
            rawItems = queue
            if let ci = obj["currentIndex"] as? NSNumber { hint = ci.intValue }
        } else if let list = obj["list"] as? [Any] {
            rawItems = list
        }
        var items: [QueueItem] = []
        for entry in rawItems {
            if let dict = entry as? [String: Any], let parsed = parseQueueItem(dict) {
                items.append(parsed)
            }
        }
        return (items, hint, mt)
    }

    private func loadQueue(root: String, songID: String) -> ([QueueItem], Int) {
        let base = root + "/Documents/storage/file_storage/webdata/file"
        struct Cand {
            let matched: Bool
            let mtime: TimeInterval
            let items: [QueueItem]
            let idx: Int
        }
        var candidates: [Cand] = []
        for fn in ["fmPlay", "playingList"] {
            let path = base + "/" + fn
            guard FileManager.default.fileExists(atPath: path) else { continue }
            let entry: (mtime: TimeInterval, items: [QueueItem], hint: Int)
            if let cached = queueFileCache[path], let mt = mtime(of: path), cached.mtime == mt {
                entry = cached
            } else {
                let read = readQueueFile(path)
                if read.mtime > 0 {
                    entry = (read.mtime, read.items, read.hint)
                    queueFileCache[path] = entry
                } else {
                    continue
                }
            }
            if entry.items.isEmpty { continue }
            var matchedIdx = -1
            if !songID.isEmpty {
                let matches = entry.items.enumerated().filter { $0.element.trackID == songID }.map { $0.offset }
                if !matches.isEmpty {
                    if lastQueueIndex >= 0 && lastQueueIndex < entry.items.count {
                        matchedIdx = matches.min(by: { abs($0 - lastQueueIndex) < abs($1 - lastQueueIndex) }) ?? matches[0]
                    } else {
                        matchedIdx = matches[0]
                    }
                }
            }
            if matchedIdx >= 0 {
                candidates.append(Cand(matched: true, mtime: entry.mtime, items: entry.items, idx: matchedIdx))
            } else {
                let idx = (entry.hint >= 0 && entry.hint < entry.items.count) ? entry.hint : 0
                candidates.append(Cand(matched: false, mtime: entry.mtime, items: entry.items, idx: idx))
            }
        }
        guard let best = candidates.sorted(by: { a, b in
            if a.matched != b.matched { return a.matched && !b.matched }
            return a.mtime > b.mtime
        }).first else { return ([], -1) }
        return (best.items, best.idx)
    }

    // MARK: - Poll

    func poll() -> TrackState {
        guard Self.isNetEaseRunning() else {
            _ = getSystemVolume()
            return TrackState()
        }
        let vol = getSystemVolume()
        guard let root = dataRoot() else {
            return TrackState(running: true, playing: false, hasTrack: false, volume: vol)
        }
        guard let detected = scanLatestSongID(root) else {
            return TrackState(running: true, playing: false, hasTrack: false, volume: vol)
        }
        let (songID, startedTS) = detected
        let nowDate = Date()
        let now = nowDate.timeIntervalSince1970
        if songID != lastSongID || abs(startedTS - lastStartedTS) > 2.0 {
            elapsedAnchorMs = max(0, Int((now - startedTS) * 1000))
            elapsedAnchorDate = nowDate
            lastPlayingForTiming = nil
            lastSongID = songID
            lastStartedTS = startedTS
            manualPaused = nil
        }
        guard let meta = resolveMeta(root: root, songID: songID) else {
            return TrackState(running: true, playing: false, hasTrack: false, volume: vol)
        }
        let active = leveldbRecentlyActive(root: root)
        let playing = manualPaused.map { !$0 } ?? active
        lastPlaying = playing

        if let prev = lastPlayingForTiming, prev != playing {
            if prev {
                elapsedAnchorMs += max(0, Int(nowDate.timeIntervalSince(elapsedAnchorDate) * 1000))
            }
            elapsedAnchorDate = nowDate
        }
        var elapsedMs: Int
        if playing {
            elapsedMs = elapsedAnchorMs + max(0, Int(nowDate.timeIntervalSince(elapsedAnchorDate) * 1000))
        } else {
            elapsedMs = elapsedAnchorMs
        }
        lastPlayingForTiming = playing
        if meta.durationMs > 0 { elapsedMs = min(elapsedMs, meta.durationMs) }

        let (items, qidx) = loadQueue(root: root, songID: songID)
        lastQueueIndex = qidx
        lastQueueItems = items
        let art = resolveArtwork(songID: songID, meta: meta)
        let lyrics = resolveLyrics(songID: songID)
        return TrackState(
            running: true,
            playing: playing,
            hasTrack: true,
            title: meta.title,
            artist: meta.artist,
            album: meta.album,
            elapsedMs: elapsedMs,
            durationMs: meta.durationMs,
            volume: vol,
            artworkData: art,
            artworkKey: art != nil ? "netease:\(songID)" : "",
            trackID: songID,
            picURL: meta.picURL,
            lyrics: lyrics,
            queue: items,
            queueIndex: qidx,
            sourceID: "netease",
            sourceName: "NetEase",
            sourceLabel: "网易云音乐",
            accent: "#E83B3B"
        )
    }

    // MARK: - Delivery / commands

    func dispatch(command: String, payload: [String: Any]) -> (Bool, String) {
        switch command {
        case "play_pause":
            let (ok, msg) = Self.sendMediaKey("play_pause")
            if ok { manualPaused = lastPlaying }
            return (ok, msg)
        case "play", "pause":
            let (ok, msg) = Self.sendMediaKey(command)
            if ok { manualPaused = (command == "pause") }
            return (ok, msg)
        case "next", "previous":
            manualPaused = false
            return Self.sendMediaKey(command)
        case "queue_play":
            return dispatchQueuePlay(payload)
        case "volume_up":
            return SystemAudio.shared.adjustVolume(jsonInt(payload["step"] ?? 5))
        case "volume_down":
            return SystemAudio.shared.adjustVolume(-jsonInt(payload["step"] ?? 5))
        case "set_volume":
            let vol = payload["volume"] ?? payload["value"] ?? 50
            return setSystemVolume(jsonInt(vol))
        default:
            return (false, "unsupported command: \(command)")
        }
    }

    private func indexForTrack(_ items: [QueueItem], _ trackID: String, hint: Int) -> Int {
        if trackID.isEmpty { return -1 }
        let matches = items.enumerated().filter { $0.element.trackID == trackID }.map { $0.offset }
        if matches.isEmpty { return -1 }
        if hint >= 0 && hint < items.count {
            return matches.min(by: { abs($0 - hint) < abs($1 - hint) }) ?? matches[0]
        }
        return matches[0]
    }

    static func shortestQueueDelta(cur: Int, target: Int, total: Int) -> Int {
        var delta = target - cur
        if total > 0 {
            if delta > total / 2 { delta -= total }
            else if delta < -(total / 2) { delta += total }
        }
        return delta
    }

    static func orpheusPlayURL(songID: String) -> String {
        let payload = "{\"type\":\"song\",\"id\":\"\(songID)\",\"cmd\":\"play\"}"
        let b64 = Data(payload.utf8).base64EncodedString()
        return "orpheus://" + b64
    }

    private func openOrpheusPlay(songID: String) -> Bool {
        guard !songID.isEmpty else { return false }
        let url = Self.orpheusPlayURL(songID: songID)
        guard let res = Self.runProcess("/usr/bin/open", ["-g", "-a", "NeteaseMusic", url], timeout: 3.0) else { return false }
        return res.0 == 0
    }

    private func waitForTarget(root: String, targetTid: String, timeout: TimeInterval) -> (String, Bool) {
        let deadline = Date().addingTimeInterval(timeout)
        var lastTid = ""
        while Date() < deadline {
            if let det = scanLatestSongID(root) {
                lastTid = det.songID
                if !targetTid.isEmpty && det.songID == targetTid {
                    return (det.songID, true)
                }
            }
            Thread.sleep(forTimeInterval: 0.12)
        }
        return (lastTid, !targetTid.isEmpty && lastTid == targetTid)
    }

    private func stepMediaKeys(delta: Int, delay: TimeInterval) -> (Bool, String, Int) {
        let action = delta > 0 ? "next" : "previous"
        let steps = abs(delta)
        var lastMsg = "ok"
        for i in 0..<steps {
            let (ok, msg) = Self.sendMediaKey(action)
            lastMsg = msg
            if !ok { return (false, lastMsg, i) }
            if i + 1 < steps { Thread.sleep(forTimeInterval: delay) }
        }
        return (true, lastMsg, steps)
    }

    private func dispatchQueuePlay(_ payload: [String: Any]) -> (Bool, String) {
        let targetIdx = jsonInt(payload["index"] ?? -1)
        let directOnly = (payload["direct_only"] as? Bool) ?? false
        let root = dataRoot()
        let items = lastQueueItems
        var curIdx = jsonInt(payload["current_index"] ?? lastQueueIndex)
        var total = jsonInt(payload["queue_total"] ?? items.count)
        if !items.isEmpty && (total <= 0 || total > items.count) { total = items.count }
        var targetTid = jsonString(payload["track_id"])
        if targetTid.isEmpty && targetIdx >= 0 && targetIdx < items.count {
            targetTid = items[targetIdx].trackID
        }
        if targetIdx < 0 && targetTid.isEmpty {
            return (false, "invalid queue target")
        }
        let activeTid = root.flatMap { scanLatestSongID($0)?.songID } ?? ""
        if !activeTid.isEmpty && !items.isEmpty {
            let detectedIdx = indexForTrack(items, activeTid, hint: curIdx)
            if detectedIdx >= 0 { curIdx = detectedIdx }
        }
        if (!targetTid.isEmpty && !activeTid.isEmpty && targetTid == activeTid) ||
           (targetIdx >= 0 && targetIdx == curIdx) {
            if lastPlaying { return (true, "already playing id=\(targetTid)") }
            let (ok, msg) = Self.sendMediaKey("play_pause")
            if ok { manualPaused = false }
            return (ok, msg)
        }
        manualPaused = false

        // Always prefer direct orpheus:// song launch by track ID. Never fall back
        // to blind media-key stepping after a successful orpheus launch, because
        // cached tracks / shuffle mode / FM mode cause waitForTarget to lag and
        // media-key stepping would spam Next/Prev multiple times.
        if !targetTid.isEmpty {
            if openOrpheusPlay(songID: targetTid) {
                if let root {
                    let (_, reached) = waitForTarget(root: root, targetTid: targetTid, timeout: 2.0)
                    if reached && targetIdx >= 0 {
                        lastQueueIndex = targetIdx
                    }
                }
                return (true, "direct orpheus play -> id=\(targetTid)")
            }
            if directOnly {
                return (false, "orpheus play failed -> id=\(targetTid)")
            }
        }
        if directOnly || targetIdx < 0 || total <= 0 || targetIdx >= total {
            return (false, "cannot step without valid queue index")
        }
        if curIdx < 0 {
            let (ok, msg) = Self.sendMediaKey("play_pause")
            if ok { manualPaused = lastPlaying }
            return (ok, msg)
        }

        let delta = Self.shortestQueueDelta(cur: curIdx, target: targetIdx, total: total)
        if delta == 0 {
            return (true, "already at idx=\(targetIdx)")
        }
        if abs(delta) > 8 {
            return (false, "refusing blind media-key jump delta=\(delta)")
        }
        let direction = delta > 0 ? "next" : "previous"
        let (ok, msg, stepped) = stepMediaKeys(delta: delta, delay: 0.04)
        if !ok { return (false, msg) }
        lastQueueIndex = targetIdx
        return (true, "stepped \(direction) x\(stepped) -> idx=\(targetIdx)")
    }
}
