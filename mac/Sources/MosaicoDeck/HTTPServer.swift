import Foundation
import Darwin
import CryptoKit

final class WSClient {
    let fd: Int32
    private let sendLock = NSLock()
    var paired: Bool = false
    var deviceID: String = ""
    var deviceName: String = ""
    var closed: Bool = false

    init(fd: Int32) {
        self.fd = fd
    }

    static func frame(opcode: UInt8, payload: Data) -> Data {
        var header = Data()
        header.append(0x80 | (opcode & 0x0f))
        let len = payload.count
        if len < 126 {
            header.append(UInt8(len))
        } else if len < 65536 {
            header.append(126)
            header.append(UInt8((len >> 8) & 0xff))
            header.append(UInt8(len & 0xff))
        } else {
            header.append(127)
            var n = UInt64(len).bigEndian
            header.append(Data(bytes: &n, count: 8))
        }
        return header + payload
    }

    @discardableResult
    func sendFrame(opcode: UInt8, payload: Data) -> Bool {
        let data = Self.frame(opcode: opcode, payload: payload)
        sendLock.lock()
        defer { sendLock.unlock() }
        if closed { return false }
        return writeAll(fd, data)
    }

    func sendText(_ text: String) -> Bool {
        sendFrame(opcode: 0x1, payload: Data(text.utf8))
    }

    func close() {
        sendLock.lock()
        if !closed {
            closed = true
            shutdown(fd, SHUT_RDWR)
        }
        sendLock.unlock()
    }
}

private func writeAll(_ fd: Int32, _ data: Data) -> Bool {
    var offset = 0
    let bytes = [UInt8](data)
    while offset < bytes.count {
        let n = bytes.withUnsafeBytes { raw -> Int in
            let base = raw.bindMemory(to: UInt8.self).baseAddress!.advanced(by: offset)
            return Darwin.send(fd, base, bytes.count - offset, 0)
        }
        if n <= 0 { return false }
        offset += n
    }
    return true
}

private func readExact(_ fd: Int32, _ count: Int) -> Data? {
    var data = Data(count: count)
    var got = 0
    let ok = data.withUnsafeMutableBytes { raw -> Bool in
        guard let base = raw.bindMemory(to: UInt8.self).baseAddress else { return false }
        while got < count {
            let n = Darwin.recv(fd, base.advanced(by: got), count - got, 0)
            if n <= 0 { return false }
            got += n
        }
        return true
    }
    return ok ? data : nil
}

private func jsonString(_ obj: Any) -> String {
    guard let data = try? JSONSerialization.data(withJSONObject: obj, options: []),
          let text = String(data: data, encoding: .utf8) else { return "{}" }
    return text
}

final class HTTPServer {
    let port: UInt16
    let core: MusicCore
    let state: AppState
    private var listenFD: Int32 = -1
    private let clientsLock = NSLock()
    private var clients: [UUID: WSClient] = [:]
    private var listening = false

    init(port: UInt16, core: MusicCore, state: AppState) {
        self.port = port
        self.core = core
        self.state = state
    }

    var pairedClientCount: Int {
        clientsLock.lock()
        defer { clientsLock.unlock() }
        return clients.values.filter { $0.paired }.count
    }

    func start() throws {
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        if fd < 0 { throw NSError(domain: "server", code: 1, userInfo: [NSLocalizedDescriptionKey: "socket failed"]) }
        var yes: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, socklen_t(MemoryLayout<Int32>.size))

        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = port.bigEndian
        addr.sin_addr = in_addr(s_addr: INADDR_ANY)
        let bindResult = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        if bindResult != 0 {
            Darwin.close(fd)
            throw NSError(domain: "server", code: 2, userInfo: [NSLocalizedDescriptionKey: "bind port \(port) failed: errno \(errno)"])
        }
        if Darwin.listen(fd, 16) != 0 {
            Darwin.close(fd)
            throw NSError(domain: "server", code: 3, userInfo: [NSLocalizedDescriptionKey: "listen failed: errno \(errno)"])
        }
        listenFD = fd
        listening = true
        core.onBroadcast = { [weak self] json in
            self?.broadcast(json)
        }
        let t = Thread { [weak self] in self?.acceptLoop() }
        t.name = "http-accept"
        t.start()
    }

    func stop() {
        listening = false
        if listenFD >= 0 {
            Darwin.close(listenFD)
            listenFD = -1
        }
        clientsLock.lock()
        let all = clients
        clients.removeAll()
        clientsLock.unlock()
        for (_, c) in all { c.close() }
    }

    private func acceptLoop() {
        while listening {
            var addr = sockaddr_in()
            var len = socklen_t(MemoryLayout<sockaddr_in>.size)
            let cfd = withUnsafeMutablePointer(to: &addr) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    Darwin.accept(listenFD, $0, &len)
                }
            }
            if cfd < 0 {
                if !listening { break }
                usleep(50_000)
                continue
            }
            var nodelay: Int32 = 1
            setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, socklen_t(MemoryLayout<Int32>.size))
            let t = Thread { [weak self] in self?.handleConnection(cfd) }
            t.start()
        }
    }

    private func handleConnection(_ fd: Int32) {
        defer { Darwin.close(fd) }
        var buf = Data()
        var headEnd: Range<Data.Index>?
        while buf.count < 32768 {
            let chunk = readExact(fd, 1)
            guard let chunk, let byte = chunk.first else { return }
            buf.append(byte)
            if buf.count >= 4, buf.suffix(4) == Data("\r\n\r\n".utf8) {
                headEnd = buf.startIndex..<buf.endIndex
                break
            }
        }
        guard let headEnd else { return }
        let headText = String(data: buf[headEnd], encoding: .isoLatin1) ?? ""
        let lines = headText.components(separatedBy: "\r\n")
        guard let first = lines.first else { return }
        let parts = first.split(separator: " ")
        guard parts.count >= 2 else {
            sendHTTP(fd, status: 400, contentType: "text/plain", body: Data("Bad Request".utf8))
            return
        }
        let method = String(parts[0])
        let path = String(parts[1]).components(separatedBy: "?").first ?? "/"
        var headers: [String: String] = [:]
        for line in lines.dropFirst() {
            if let idx = line.firstIndex(of: ":") {
                let k = line[..<idx].trimmingCharacters(in: .whitespaces).lowercased()
                let v = line[line.index(after: idx)...].trimmingCharacters(in: .whitespaces)
                headers[k] = v
            }
        }
        if path == "/ws" && (headers["upgrade"]?.lowercased() ?? "") == "websocket" {
            handleWebSocket(fd, headers: headers)
            return
        }
        if method != "GET" {
            sendHTTP(fd, status: 405, contentType: "text/plain", body: Data("Method Not Allowed".utf8))
            return
        }
        handleHTTPGet(fd, path: path)
    }

    private func handleHTTPGet(_ fd: Int32, path: String) {
        if path == "/health" {
            let body = jsonString([
                "ok": true,
                "version": 1,
                "host": core.snapshotObject()?.host_label ?? "Mac",
                "active_source": core.snapshotObject()?.source_id ?? "auto",
                "clients": pairedClientCount,
            ])
            sendHTTP(fd, status: 200, contentType: "application/json; charset=utf-8", body: Data(body.utf8))
            return
        }
        if path == "/state" {
            sendHTTP(fd, status: 200, contentType: "application/json; charset=utf-8", body: core.snapshotData())
            return
        }
        if path == "/wall/manifest" {
            sendHTTP(fd, status: 200, contentType: "application/json; charset=utf-8", body: core.wallManifestData())
            return
        }
        if path == "/device/shutdown" {
            var addr = sockaddr_in()
            var len = socklen_t(MemoryLayout<sockaddr_in>.size)
            let peerOK = withUnsafeMutablePointer(to: &addr) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    getpeername(fd, $0, &len)
                }
            } == 0 && addr.sin_addr.s_addr == UInt32(INADDR_LOOPBACK).bigEndian
            if !peerOK {
                sendHTTP(fd, status: 403, contentType: "text/plain", body: Data("Forbidden".utf8))
                return
            }
            sendDeviceCommand(cmd: "power_off")
            sendHTTP(fd, status: 200, contentType: "application/json; charset=utf-8", body: Data(jsonString(["ok": true]).utf8))
            return
        }
        for prefix in ["/artwork/", "/glyphs/", "/render/"] {
            if path.hasPrefix(prefix) {
                let tail = String(path.dropFirst(prefix.count))
                let hash = tail.components(separatedBy: ".").first ?? ""
                if let asset = core.assets.get(hash) {
                    sendHTTP(fd, status: 200, contentType: asset.contentType, body: asset.data,
                             extraHeaders: ["Cache-Control": "public, max-age=3600"])
                } else {
                    sendHTTP(fd, status: 404, contentType: "text/plain", body: Data("Not Found".utf8))
                }
                return
            }
        }
        sendHTTP(fd, status: 404, contentType: "text/plain", body: Data("Not Found".utf8))
    }

    private func sendHTTP(_ fd: Int32, status: Int, contentType: String, body: Data, extraHeaders: [String: String] = [:]) {
        let reason: String
        switch status {
        case 200: reason = "OK"
        case 400: reason = "Bad Request"
        case 404: reason = "Not Found"
        case 405: reason = "Method Not Allowed"
        default: reason = "OK"
        }
        var head = "HTTP/1.1 \(status) \(reason)\r\nContent-Type: \(contentType)\r\nContent-Length: \(body.count)\r\nConnection: close\r\n"
        for (k, v) in extraHeaders { head += "\(k): \(v)\r\n" }
        head += "\r\n"
        if writeAll(fd, Data(head.utf8)) {
            _ = writeAll(fd, body)
        }
    }

    // MARK: - WebSocket

    private func handleWebSocket(_ fd: Int32, headers: [String: String]) {
        guard let key = headers["sec-websocket-key"] else {
            sendHTTP(fd, status: 400, contentType: "text/plain", body: Data("Missing Sec-WebSocket-Key".utf8))
            return
        }
        let acceptData = Data((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").utf8)
        let digest = Insecure.SHA1.hash(data: acceptData)
        let accept = Data(digest).base64EncodedString()
        let response = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: \(accept)\r\n\r\n"
        if !writeAll(fd, Data(response.utf8)) { return }

        let sessionID = UUID()
        let client = WSClient(fd: fd)
        clientsLock.lock()
        clients[sessionID] = client
        clientsLock.unlock()

        defer {
            clientsLock.lock()
            clients.removeValue(forKey: sessionID)
            clientsLock.unlock()
            client.close()
            state.clientDisconnected(sessionID: sessionID)
        }

        while true {
            guard let head = readExact(fd, 2) else { break }
            let b0 = head[head.startIndex]
            let b1 = head[head.startIndex + 1]
            let opcode = b0 & 0x0f
            let masked = (b1 & 0x80) != 0
            var length = Int(b1 & 0x7f)
            if length == 126 {
                guard let ext = readExact(fd, 2) else { break }
                length = (Int(ext[ext.startIndex]) << 8) | Int(ext[ext.startIndex + 1])
            } else if length == 127 {
                guard let ext = readExact(fd, 8) else { break }
                var v: UInt64 = 0
                for i in 0..<8 { v = (v << 8) | UInt64(ext[ext.startIndex + i]) }
                length = Int(v)
            }
            if length > 1_000_000 { break }
            var mask: [UInt8] = []
            if masked {
                guard let m = readExact(fd, 4) else { break }
                mask = [UInt8](m)
            }
            guard let payloadData = readExact(fd, length) else { break }
            var payload = [UInt8](payloadData)
            if masked {
                for i in 0..<payload.count { payload[i] ^= mask[i & 3] }
            }
            let data = Data(payload)
            if opcode == 0x8 {
                _ = client.sendFrame(opcode: 0x8, payload: Data())
                break
            } else if opcode == 0x9 {
                _ = client.sendFrame(opcode: 0xA, payload: data)
            } else if opcode == 0x1 {
                handleWebSocketText(client, sessionID: sessionID, data: data)
                if client.closed { break }
            }
        }
    }

    private func handleWebSocketText(_ client: WSClient, sessionID: UUID, data: Data) {
        guard let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            _ = client.sendText(jsonString(["type": "ack", "ok": false, "error": "invalid json"]))
            return
        }
        let msgType = obj["type"] as? String ?? ""
        if msgType == "hello" {
            let deviceID = obj["device_id"] as? String ?? "mosaico-unknown"
            let deviceName = obj["name"] as? String ?? "Mosaico"
            let token = obj["token"] as? String ?? ""
            let reply: (PairReply) -> Void = { [weak self, weak client] result in
                guard let self, let client else { return }
                switch result {
                case .accepted(let newToken):
                    client.deviceID = deviceID
                    client.deviceName = deviceName
                    client.paired = true
                    let pairOk = jsonString(["type": "pair_ok", "token": newToken])
                    _ = client.sendText(pairOk)
                    self.state.clientConnectedPaired(sessionID: sessionID, deviceID: deviceID, deviceName: deviceName)
                    if let snap = self.core.snapshotDataIfAvailable() {
                        _ = client.sendText(snap)
                    }
                case .denied:
                    _ = client.sendText(jsonString(["type": "pair_deny"]))
                case .pending:
                    break
                }
            }
            let result = state.handleHello(sessionID: sessionID, deviceID: deviceID, deviceName: deviceName, token: token, reply: reply)
            switch result {
            case .accepted(let newToken):
                client.deviceID = deviceID
                client.deviceName = deviceName
                client.paired = true
                _ = client.sendText(jsonString(["type": "pair_ok", "token": newToken]))
                state.clientConnectedPaired(sessionID: sessionID, deviceID: deviceID, deviceName: deviceName)
                if let snap = core.snapshotDataIfAvailable() {
                    _ = client.sendText(snap)
                }
            case .pending:
                state.rememberPendingDevice(PendingPairInfo(id: UUID(), deviceID: deviceID, deviceName: deviceName))
                _ = client.sendText(jsonString(["type": "pair_wait"]))
            case .denied:
                _ = client.sendText(jsonString(["type": "pair_deny"]))
            }
            return
        }
        if msgType == "cmd" {
            let cmd = obj["cmd"] as? String ?? ""
            let (ok, detail) = core.commandSync(cmd, payload: obj)
            let ack = jsonString(["type": "ack", "cmd": cmd, "ok": ok, "detail": detail])
            _ = client.sendText(ack)
            return
        }
        if msgType == "ping" {
            _ = client.sendText(jsonString(["type": "pong"]))
        }
    }

    func sendDeviceCommand(cmd: String) {
        let payload = jsonString(["type": "cmd", "cmd": cmd])
        clientsLock.lock()
        let targets = clients.values.filter { $0.paired }
        clientsLock.unlock()
        for client in targets {
            _ = client.sendText(payload)
        }
    }

    func broadcast(_ json: String) {
        clientsLock.lock()
        let snapshot = clients.map { (id: $0.key, client: $0.value) }
        clientsLock.unlock()
        var dead: [UUID] = []
        for (id, client) in snapshot where client.paired {
            if !client.sendText(json) { dead.append(id) }
        }
        if !dead.isEmpty {
            clientsLock.lock()
            for id in dead {
                clients[id]?.close()
                clients.removeValue(forKey: id)
            }
            clientsLock.unlock()
        }
    }
}

extension MusicCore {
    func snapshotDataIfAvailable() -> String? {
        let data = snapshotData()
        let text = String(data: data, encoding: .utf8) ?? "{}"
        return text == "{}" ? nil : text
    }
}
