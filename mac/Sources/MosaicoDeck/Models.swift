import Foundation

struct QueueItem {
    let trackID: String
    let title: String
    let artist: String
    let durationMs: Int
    let picURL: String

    init(trackID: String, title: String, artist: String, durationMs: Int, picURL: String = "") {
        self.trackID = trackID
        self.title = title
        self.artist = artist
        self.durationMs = durationMs
        self.picURL = picURL
    }
}

struct LyricLine {
    let timeMs: Int
    let text: String
    let translation: String
}

struct TrackState {
    var running: Bool = false
    var playing: Bool = false
    var hasTrack: Bool = false
    var title: String = ""
    var artist: String = ""
    var album: String = ""
    var elapsedMs: Int = 0
    var durationMs: Int = 0
    var volume: Int = -1
    var artworkData: Data? = nil
    var artworkKey: String = ""
    var trackID: String = ""
    var picURL: String = ""
    var lyrics: [LyricLine] = []
    var queue: [QueueItem] = []
    var queueIndex: Int = -1
    var hideQueue: Bool = false
    var sourceID: String = "netease"
    var sourceName: String = "NetEase"
    var sourceLabel: String = "网易云音乐"
    var accent: String = "#E83B3B"
}

struct LyricRow: Codable {
    let t: Int
    let s: String
}

struct QueueRow: Codable {
    let i: Int
    let t: String
    let a: String
    let d: Int
}

struct WireSnapshot: Codable {
    let type: String
    let seq: Int
    let source_id: String
    let source_name: String
    let source_label: String
    let source_mode: String
    let accent: String
    let playing: Bool
    let has_track: Bool
    let title: String
    let artist: String
    let title_utf8: String
    let artist_utf8: String
    let album: String
    let elapsed_ms: Int
    let duration_ms: Int
    let volume: Int
    let artwork_low_hash: String
    let artwork_hash: String
    let wall_hash: String
    let glyph_hash: String
    let lyrics_lines: [LyricRow]
    let lyrics_active: Int
    let queue_items: [QueueRow]
    let queue_total: Int
    let queue_index: Int
    let queue_offset: Int
    let queue_count: Int
    let hide_queue: Bool
    let lyric_line: String
    let host_label: String
    let sources: [String]
    let timestamp_ms: Int
}

func asciiFallback(_ text: String, default defaultValue: String = "") -> String {
    if text.isEmpty { return defaultValue }
    let scalars = text.unicodeScalars.map { scalar -> Character in
        if scalar.value >= 0x20 && scalar.value <= 0x7E { return Character(scalar) }
        return " "
    }
    var cleaned = String(scalars)
    cleaned = cleaned.replacingOccurrences(of: "\\s+", with: " ", options: .regularExpression)
    cleaned = cleaned.trimmingCharacters(in: .whitespacesAndNewlines)
    return cleaned.isEmpty ? defaultValue : cleaned
}
