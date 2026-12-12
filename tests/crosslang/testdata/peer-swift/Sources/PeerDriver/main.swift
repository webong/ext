// Only translate JSON-line commands. The shared controller owns the test policy.
import ExtPluginPeer
import Foundation

typealias Object = [String: Any]
var peers: [String: LivePeer] = [:]

func dispatch(_ line: String) throws -> Object {
    guard let request = try JSONSerialization.jsonObject(with: Data(line.utf8)) as? Object,
          let method = request["method"] as? String,
          let name = request["name"] as? String,
          let input = request["input"] as? Object else {
        return ["status": "invalid"]
    }
    var result: Any = NSNull()
    if method == "open" {
        guard peers[name] == nil else { return ["status": "exists"] }
        peers[name] = try LivePeer(configuration: input)
    } else {
        guard let peer = peers[name] else { return ["status": "not_found"] }
        switch method {
        case "start": try peer.start(input)
        case "status": result = try peer.status()
        case "events":
            result = try peer.events(timeoutMilliseconds: input["timeout_ms"] as? Int ?? 0,
                                     max: input["max"] as? Int ?? 16)
        case "answer": try peer.answer(input)
        case "stop": try peer.stop()
        case "close":
            peers.removeValue(forKey: name)
            peer.close()
        default: return ["status": "invalid"]
        }
    }
    return ["status": "ok", "result": result]
}

defer { for peer in peers.values { peer.close() } }
while let line = readLine() {
    let response: Object
    do {
        response = try dispatch(line)
    } catch let error as LivePeerError {
        response = ["status": error.code, "diagnostic": error.message]
    } catch {
        response = ["status": "invalid", "diagnostic": String(describing: error)]
    }
    var data = try JSONSerialization.data(withJSONObject: response)
    data.append(0x0a)
    try FileHandle.standardOutput.write(contentsOf: data)
}
