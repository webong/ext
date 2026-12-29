import Foundation

enum Fixtures {
    static let directory: URL = {
        if let path = ProcessInfo.processInfo.environment["EXT_SYSTEM_TESTDATA"], !path.isEmpty {
            return URL(fileURLWithPath: path)
        }
        // pkg/ext-darwin/act/desktop/Tests/ExtDesktopTests/Fixtures.swift -> repository root.
        var url = URL(fileURLWithPath: #filePath)
        for _ in 0..<7 { url.deleteLastPathComponent() }
        return url.appendingPathComponent("tests/fixtures/system")
    }()

    static func load<T: Decodable>(_ path: String, as type: T.Type = T.self) throws -> T {
        try JSONDecoder().decode(T.self, from: Data(contentsOf: directory.appendingPathComponent(path)))
    }

    static func codes() throws -> Set<String> {
        struct File: Decodable { let codes: [String] }
        return Set(try load("codes.json", as: File.self).codes)
    }
}
