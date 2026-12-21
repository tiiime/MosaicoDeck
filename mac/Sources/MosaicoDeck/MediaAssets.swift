import Foundation
import CryptoKit
import CoreGraphics
import CoreText
import ImageIO

struct CachedAsset {
    let hash: String
    let contentType: String
    let data: Data
}

struct RenderedGlyph {
    let advW: Int
    let boxW: Int
    let boxH: Int
    let ofsX: Int
    let ofsY: Int
    let bitmap: Data
}

final class MediaAssetStore {
    private let lock = NSLock()
    private var byHash: [String: CachedAsset] = [:]
    private var byKey: [String: String] = [:]
    private var hashOrder: [String] = []
    private var keyOrder: [String] = []
    private var glyphCache: [UInt64: RenderedGlyph] = [:]
    private var glyphOrder: [UInt64] = []

    private let maxCacheEntries = 512
    private let maxGlyphCache = 4096

    static func sha256Hex(_ data: Data) -> String {
        let digest = SHA256.hash(data: data)
        return digest.map { String(format: "%02x", $0) }.joined()
    }

    func get(_ hash: String) -> CachedAsset? {
        lock.lock()
        defer { lock.unlock() }
        guard let asset = byHash[hash] else { return nil }
        touchHashLocked(hash)
        return asset
    }

    private func touchHashLocked(_ hash: String) {
        if let idx = hashOrder.firstIndex(of: hash) {
            hashOrder.remove(at: idx)
            hashOrder.append(hash)
        }
    }

    private func lookupKeyLocked(_ key: String) -> String? {
        guard let h = byKey[key], byHash[h] != nil else { return nil }
        touchHashLocked(h)
        return h
    }

    private func putLocked(_ key: String, data: Data, contentType: String) -> String {
        let hash = String(Self.sha256Hex(data).prefix(12))
        if byHash[hash] == nil {
            byHash[hash] = CachedAsset(hash: hash, contentType: contentType, data: data)
            hashOrder.append(hash)
        } else {
            touchHashLocked(hash)
        }
        byKey[key] = hash
        if let idx = keyOrder.firstIndex(of: key) {
            keyOrder.remove(at: idx)
        }
        keyOrder.append(key)
        while byHash.count > maxCacheEntries, !hashOrder.isEmpty {
            let oldest = hashOrder.removeFirst()
            byHash.removeValue(forKey: oldest)
        }
        while keyOrder.count > maxCacheEntries * 2, !keyOrder.isEmpty {
            let oldKey = keyOrder.removeFirst()
            if let h = byKey[oldKey], byHash[h] == nil {
                byKey.removeValue(forKey: oldKey)
            }
        }
        return hash
    }

    // MARK: - Artwork

    func prepareArtworkLow(_ raw: Data, cacheHint: String) -> String {
        prepareArtworkSized(raw, cacheHint: cacheHint, size: 120, quality: 0.72)
    }

    func prepareArtworkTile(_ raw: Data, cacheHint: String) -> String {
        prepareArtworkSized(raw, cacheHint: cacheHint, size: 160, quality: 0.76)
    }

    func prepareArtworkHD(_ raw: Data, cacheHint: String) -> String {
        prepareArtworkSized(raw, cacheHint: cacheHint, size: 480, quality: 0.82)
    }

    func cachedArtworkHash(_ raw: Data, cacheHint: String, size: Int) -> String {
        let srcDigest = String(Self.sha256Hex(raw).prefix(16))
        let key = "art:\(size):\(cacheHint):\(srcDigest)"
        lock.lock()
        let cached = lookupKeyLocked(key)
        lock.unlock()
        return cached ?? ""
    }

    private func prepareArtworkSized(_ raw: Data, cacheHint: String, size: Int, quality: CGFloat) -> String {
        let srcDigest = String(Self.sha256Hex(raw).prefix(16))
        let key = "art:\(size):\(cacheHint):\(srcDigest)"
        lock.lock()
        if let cached = lookupKeyLocked(key) {
            lock.unlock()
            return cached
        }
        lock.unlock()

        var jpeg = Self.resizeSquareJPEG(raw, size: size, quality: quality)
        if jpeg == nil {
            if raw.count > 2 && raw[raw.startIndex] == 0xff && raw[raw.startIndex + 1] == 0xd8 {
                jpeg = raw
            } else {
                jpeg = Self.fallbackJPEG
            }
        }
        guard let data = jpeg else { return "" }
        lock.lock()
        defer { lock.unlock() }
        if let cached = lookupKeyLocked(key) { return cached }
        return putLocked(key, data: data, contentType: "image/jpeg")
    }

    // MARK: - Glyph packs

    private func clampedInt(_ v: Int, _ lo: Int, _ hi: Int) -> Int {
        min(max(v, lo), hi)
    }

    private func getOrRenderGlyph(size: Int, cp: UInt32) -> RenderedGlyph? {
        let key = (UInt64(size) << 32) | UInt64(cp)
        lock.lock()
        if let cached = glyphCache[key] {
            lock.unlock()
            return cached
        }
        lock.unlock()
        guard let rendered = Self.renderGlyphA4(cp: cp, size: size) else { return nil }
        lock.lock()
        if glyphCache[key] == nil {
            glyphCache[key] = rendered
            glyphOrder.append(key)
            while glyphOrder.count > maxGlyphCache {
                let old = glyphOrder.removeFirst()
                glyphCache.removeValue(forKey: old)
            }
        }
        lock.unlock()
        return rendered
    }

    func prepareGlyphPack(textsBySize: [Int: [String]]) -> String {
        var records: [Data] = []
        var glyphCount = 0
        var keyParts: [String] = []
        for size in textsBySize.keys.sorted() {
            var cps = Set<UInt32>()
            for text in textsBySize[size] ?? [] {
                for scalar in text.unicodeScalars where scalar.value > 0x7E {
                    cps.insert(scalar.value)
                }
            }
            if cps.isEmpty { continue }
            let ordered = cps.sorted()
            keyParts.append("\(size):" + ordered.map { String($0, radix: 16) }.joined(separator: ","))
            for cp in ordered {
                guard let g = getOrRenderGlyph(size: size, cp: cp) else { continue }
                var hdr = Data()
                hdr.append(uint32LE(cp))
                hdr.append(UInt8(truncatingIfNeeded: size))
                hdr.append(UInt8(truncatingIfNeeded: g.advW))
                hdr.append(UInt8(truncatingIfNeeded: g.boxW))
                hdr.append(UInt8(truncatingIfNeeded: g.boxH))
                hdr.append(UInt8(bitPattern: Int8(truncatingIfNeeded: g.ofsX)))
                hdr.append(UInt8(bitPattern: Int8(truncatingIfNeeded: g.ofsY)))
                hdr.append(4) // 4-bpp A4
                hdr.append(0)
                records.append(hdr)
                records.append(g.bitmap)
                glyphCount += 1
            }
        }
        if keyParts.isEmpty { return "" }
        let logicalKey = "glyphs:" + String(Self.sha256Hex(Data(keyParts.joined(separator: "|").utf8)).prefix(20))
        lock.lock()
        let cached = lookupKeyLocked(logicalKey)
        lock.unlock()
        if let cached { return cached }

        var pack = Data()
        pack.append(contentsOf: Array("MGPK".utf8))
        pack.append(uint16LE(1))
        pack.append(uint16LE(UInt16(min(glyphCount, Int(UInt16.max)))))
        pack.append(uint32LE(0))
        for rec in records { pack.append(rec) }
        if pack.count <= 12 { return "" }
        lock.lock()
        defer { lock.unlock() }
        if let cached = lookupKeyLocked(logicalKey) { return cached }
        return putLocked(logicalKey, data: pack, contentType: "application/octet-stream")
    }

    private func uint16LE(_ v: UInt16) -> Data {
        var le = v.littleEndian
        return Data(bytes: &le, count: 2)
    }

    private func uint32LE(_ v: UInt32) -> Data {
        var le = v.littleEndian
        return Data(bytes: &le, count: 4)
    }

    // MARK: - CoreGraphics / CoreText rendering

    private static let fallbackJPEG = Data(base64Encoded: "/9j/4AAQSkZJRgABAQEASABIAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBkSEw8UHRofHh0aHBwgJC4nICIsIxwcKDcpLDAxNDQ0Hyc5PTgyPC4zNDL/wAALCAABAAEBAREA/8QAFAABAAAAAAAAAAAAAAAAAAAACf/EABQQAQAAAAAAAAAAAAAAAAAAAAD/2gAIAQEAAD8AKp//2Q==") ?? Data()

    private static func stripJPEGMetadata(_ raw: Data) -> Data {
        let bytes = [UInt8](raw)
        guard bytes.count >= 4, bytes[0] == 0xff, bytes[1] == 0xd8 else { return raw }
        var out = Data([0xff, 0xd8])
        var i = 2
        let n = bytes.count
        while i + 1 < n {
            if bytes[i] != 0xff {
                out.append(contentsOf: bytes[i...])
                break
            }
            let marker = bytes[i + 1]
            if marker == 0xda || marker == 0xd9 {
                out.append(contentsOf: bytes[i...])
                break
            }
            if marker == 0x00 || (0xd0...0xd8).contains(marker) {
                out.append(bytes[i])
                out.append(bytes[i + 1])
                i += 2
                continue
            }
            if i + 4 > n {
                out.append(contentsOf: bytes[i...])
                break
            }
            let segLen = (Int(bytes[i + 2]) << 8) | Int(bytes[i + 3])
            let segEnd = i + 2 + segLen
            if segLen < 2 || segEnd > n {
                out.append(contentsOf: bytes[i...])
                break
            }
            let isMetadata = (0xe1...0xef).contains(marker) || marker == 0xfe
            if !isMetadata {
                out.append(contentsOf: bytes[i..<segEnd])
            }
            i = segEnd
        }
        return out
    }

    private static func resizeSquareJPEG(_ raw: Data, size: Int, quality: CGFloat) -> Data? {
        guard let src = CGImageSourceCreateWithData(raw as CFData, nil),
              let img = CGImageSourceCreateImageAtIndex(src, 0, nil) else { return nil }
        let sw = img.width
        let sh = img.height
        guard sw > 0, sh > 0 else { return nil }
        var sourceImage = img
        if sw != sh {
            let side = min(sw, sh)
            let cropRect = CGRect(x: (sw - side) / 2, y: (sh - side) / 2, width: side, height: side)
            if let cropped = img.cropping(to: cropRect) {
                sourceImage = cropped
            }
        }
        guard let ctx = CGContext(
            data: nil,
            width: size,
            height: size,
            bitsPerComponent: 8,
            bytesPerRow: size * 4,
            space: CGColorSpaceCreateDeviceRGB(),
            bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue
        ) else { return nil }
        ctx.interpolationQuality = .high
        ctx.setFillColor(red: 0, green: 0, blue: 0, alpha: 1)
        ctx.fill(CGRect(x: 0, y: 0, width: size, height: size))
        ctx.draw(sourceImage, in: CGRect(x: 0, y: 0, width: size, height: size))
        guard let scaled = ctx.makeImage() else { return nil }
        let outData = NSMutableData()
        guard let dest = CGImageDestinationCreateWithData(outData, "public.jpeg" as CFString, 1, nil) else { return nil }
        let opts: [CFString: Any] = [kCGImageDestinationLossyCompressionQuality: quality]
        CGImageDestinationAddImage(dest, scaled, opts as CFDictionary)
        guard CGImageDestinationFinalize(dest) else { return nil }
        return stripJPEGMetadata(outData as Data)
    }

    private static func renderGlyphA4(cp: UInt32, size: Int) -> RenderedGlyph? {
        guard let scalar = UnicodeScalar(cp) else { return nil }
        let ch = String(Character(scalar))
        let units = Array(ch.utf16)
        guard !units.isEmpty, units.count <= 2 else { return nil }
        let fontName = size >= 26 ? "PingFangSC-Semibold" : "PingFangSC-Regular"
        let baseFont = CTFontCreateWithName(fontName as CFString, CGFloat(size), nil)
        let cfStr = ch as CFString
        let font = CTFontCreateForString(baseFont, cfStr, CFRange(location: 0, length: CFStringGetLength(cfStr)))
        var chars = units
        var glyphs = [CGGlyph](repeating: 0, count: units.count)
        let ok = CTFontGetGlyphsForCharacters(font, &chars, &glyphs, units.count)
        guard ok, !glyphs.isEmpty, glyphs[0] != 0 else { return nil }

        var adv = CGSize.zero
        var bbox = CGRect.zero
        glyphs.withUnsafeBufferPointer { gp in
            if let base = gp.baseAddress {
                _ = CTFontGetAdvancesForGlyphs(font, .horizontal, base, &adv, 1)
                _ = CTFontGetBoundingRectsForGlyphs(font, .horizontal, base, &bbox, 1)
            }
        }
        let advW = max(1, min(63, Int(round(adv.width))))
        let x0 = Int(floor(bbox.origin.x))
        let y0 = Int(floor(bbox.origin.y))
        let x1 = Int(ceil(bbox.maxX))
        let y1 = Int(ceil(bbox.maxY))
        let boxW = max(0, min(40, x1 - x0))
        let boxH = max(0, min(40, y1 - y0))
        let ofsX = max(-64, min(63, x0))
        let ofsY = max(-64, min(63, y0))
        if boxW == 0 || boxH == 0 {
            return RenderedGlyph(advW: advW, boxW: 0, boxH: 0, ofsX: 0, ofsY: 0, bitmap: Data())
        }
        var raw = [UInt8](repeating: 0, count: boxW * boxH)
        raw.withUnsafeMutableBytes { buf in
            guard let ctx = CGContext(
                data: buf.baseAddress,
                width: boxW,
                height: boxH,
                bitsPerComponent: 8,
                bytesPerRow: boxW,
                space: CGColorSpaceCreateDeviceGray(),
                bitmapInfo: CGImageAlphaInfo.none.rawValue
            ) else { return }
            ctx.setShouldAntialias(true)
            ctx.setShouldSmoothFonts(false)
            ctx.setFillColor(gray: 1.0, alpha: 1.0)
            var pos = CGPoint(x: -CGFloat(x0), y: -CGFloat(y0))
            glyphs.withUnsafeBufferPointer { gp in
                if let base = gp.baseAddress {
                    CTFontDrawGlyphs(font, base, &pos, 1, ctx)
                }
            }
        }
        let strideOut = (boxW + 1) / 2
        var packed = Data(count: strideOut * boxH)
        packed.withUnsafeMutableBytes { outBuf in
            guard let outPtr = outBuf.bindMemory(to: UInt8.self).baseAddress else { return }
            for y in 0..<boxH {
                let rowIn = y * boxW
                let rowOut = y * strideOut
                var x = 0
                while x < boxW {
                    let p0 = raw[rowIn + x] >> 4
                    let p1: UInt8 = (x + 1 < boxW) ? (raw[rowIn + x + 1] >> 4) : 0
                    outPtr[rowOut + (x >> 1)] = (p0 << 4) | p1
                    x += 2
                }
            }
        }
        return RenderedGlyph(advW: advW, boxW: boxW, boxH: boxH, ofsX: ofsX, ofsY: ofsY, bitmap: packed)
    }
}
