import Foundation

final class SystemAudio {
    static let shared = SystemAudio()
    private let lock = NSLock()
    private var cacheValue: Int = -1
    private var cacheTime: Date = .distantPast

    func getVolume(ttl: TimeInterval = 2.0) -> Int {
        lock.lock()
        let now = Date()
        if cacheTime > .distantPast, now.timeIntervalSince(cacheTime) < ttl {
            let value = cacheValue
            lock.unlock()
            return value
        }
        lock.unlock()
        guard let res = NetEaseClient.runProcess("/usr/bin/osascript", ["-e", "output volume of (get volume settings)"], timeout: 1.5),
              res.0 == 0, let vol = Int(res.1) else { return -1 }
        let clamped = max(0, min(100, vol))
        lock.lock()
        cacheValue = clamped
        cacheTime = Date()
        lock.unlock()
        return clamped
    }

    func invalidate() {
        lock.lock()
        cacheTime = .distantPast
        lock.unlock()
    }

    @discardableResult
    func setVolume(_ percent: Int) -> (Bool, String) {
        let clamped = max(0, min(100, percent))
        guard let res = NetEaseClient.runProcess("/usr/bin/osascript", ["-e", "set volume output volume \(clamped)"], timeout: 1.5),
              res.0 == 0 else {
            return (false, "unable to set system volume")
        }
        lock.lock()
        cacheValue = clamped
        cacheTime = Date()
        lock.unlock()
        return (true, "volume=\(clamped)")
    }

    func adjustVolume(_ delta: Int) -> (Bool, String) {
        let current = getVolume(ttl: 0)
        if current < 0 { return (false, "unable to read system volume") }
        return setVolume(current + delta)
    }
}
