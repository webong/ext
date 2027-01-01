import XCTest
@testable import ExtSurface

/// Runs `testdata/surface/v1`, which the Go and Java bindings run as well.
final class FixtureTests: XCTestCase {
    private struct Case: Decodable {
        let name: String
        let snapshot: Data
        let code: String?

        enum CodingKeys: String, CodingKey { case name, snapshot, code }

        init(from decoder: Decoder) throws {
            let c = try decoder.container(keyedBy: CodingKeys.self)
            name = try c.decode(String.self, forKey: .name)
            code = try c.decodeIfPresent(String.self, forKey: .code)
            // Keep the snapshot as the JSON text it is: it is decoded as a consumer would decode it.
            let raw = try c.decode(AnyJSON.self, forKey: .snapshot)
            snapshot = try JSONSerialization.data(withJSONObject: raw.value, options: [.fragmentsAllowed])
        }
    }

    private struct AnyJSON: Decodable {
        let value: Any
        init(from decoder: Decoder) throws {
            let c = try decoder.singleValueContainer()
            if c.decodeNil() { value = NSNull() }
            else if let v = try? c.decode(Bool.self) { value = v }
            else if let v = try? c.decode(Int64.self) { value = v }
            else if let v = try? c.decode(Double.self) { value = v }
            else if let v = try? c.decode(String.self) { value = v }
            else if let v = try? c.decode([AnyJSON].self) { value = v.map { $0.value } }
            else { value = try c.decode([String: AnyJSON].self).mapValues { $0.value } }
        }
    }

    private struct Cases: Decodable {
        struct SurfaceOptionsCase: Decodable { let name: String; let maxDisplays: Int; let maxWindows: Int; let code: String? }
        struct AccessibilityOptionsCase: Decodable { let name: String; let maxElements: Int; let maxDepth: Int; let code: String? }
        struct Surface: Decodable { let maxDisplays: Int; let maxWindows: Int }
        struct Defaults: Decodable { let surface: Surface }
        let defaults: Defaults
        let surface: [Case]
        let permission: [Case]
        let accessibility: [Case]
        let surfaceOptions: [SurfaceOptionsCase]
        let accessibilityOptions: [AccessibilityOptionsCase]
    }

    private struct Capability: Decodable {
        struct Item: Decodable { let state: String; let reason: String?; let code: String? }
        let cases: [Item]
    }

    private func code(_ body: () throws -> Void) -> String? {
        do { try body(); return nil }
        catch let error as SurfaceObservationError { return error.code }
        catch let error as AccessibilityObservationError { return error.code }
        catch let error as SurfaceSessionError { return error.code }
        catch { return "invalid" } // a snapshot that does not decode
    }

    private func expect(_ name: String, _ want: String?, _ codes: Set<String>, _ got: String?) {
        if let want { XCTAssertTrue(codes.contains(want), "\(name): code \(want) is not in codes.json") }
        XCTAssertEqual(got, want, name)
    }

    func testFixtures() throws {
        let cases: Cases = try Fixtures.load("surface/v1/cases.json")
        let codes = try Fixtures.codes()
        XCTAssertFalse(cases.surface.isEmpty)
        XCTAssertFalse(cases.permission.isEmpty)
        XCTAssertFalse(cases.accessibility.isEmpty)
        for c in cases.surface {
            expect("surface/\(c.name)", c.code, codes, code { try JSONDecoder().decode(SurfaceSnapshot.self, from: c.snapshot).validate() })
        }
        for c in cases.permission {
            expect("permission/\(c.name)", c.code, codes, code { try JSONDecoder().decode(PermissionSnapshot.self, from: c.snapshot).validate() })
        }
        for c in cases.accessibility {
            expect("accessibility/\(c.name)", c.code, codes, code { try JSONDecoder().decode(AccessibilitySnapshot.self, from: c.snapshot).validate() })
        }
        let standard = try SurfaceOptions()
        XCTAssertEqual([standard.maxDisplays, standard.maxWindows], [cases.defaults.surface.maxDisplays, cases.defaults.surface.maxWindows], "defaults")
        for c in cases.surfaceOptions {
            expect("surfaceOptions/\(c.name)", c.code, codes, code { _ = try SurfaceOptions(maxDisplays: c.maxDisplays, maxWindows: c.maxWindows) })
        }
        for c in cases.accessibilityOptions {
            expect("accessibilityOptions/\(c.name)", c.code, codes, code { _ = try AccessibilityOptions(maxElements: c.maxElements, maxDepth: c.maxDepth) })
        }
        let capability: Capability = try Fixtures.load("capability/v1/cases.json")
        for item in capability.cases {
            expect("capability/\(item.state)\(item.reason.map { "+\($0)" } ?? "")", item.code, codes,
                   code { try SurfaceCollectionStatus(state: item.state, reason: item.reason).validate() })
        }
    }

    @MainActor
    func testTheObserversProduceValidSnapshots() throws {
        Fixtures.warmUpNativeObservers()
        try SystemSurfaceObserver().observe().validate()
        try SystemPermissionObserver.observe().validate()
        try SystemAccessibilityObserver().observe().validate()
    }

    private struct SessionCase: Decodable {
        let name: String
        let operation: String
        let request: Data?
        let response: Data?
        let code: String?

        enum CodingKeys: String, CodingKey { case name, operation, request, response, code }

        init(from decoder: Decoder) throws {
            let c = try decoder.container(keyedBy: CodingKeys.self)
            name = try c.decode(String.self, forKey: .name)
            operation = try c.decode(String.self, forKey: .operation)
            code = try c.decodeIfPresent(String.self, forKey: .code)
            if c.contains(.request) {
                let raw = try c.decode(AnyJSON.self, forKey: .request)
                request = try JSONSerialization.data(withJSONObject: raw.value, options: [.fragmentsAllowed])
            } else {
                request = nil
            }
            if c.contains(.response) {
                let raw = try c.decode(AnyJSON.self, forKey: .response)
                response = try JSONSerialization.data(withJSONObject: raw.value, options: [.fragmentsAllowed])
            } else {
                response = nil
            }
        }
    }

    private struct SessionFixtureFile: Decodable {
        let protocolName: String
        let requests: [SessionCase]
        let responses: [SessionCase]
        let operationErrors: [SessionCase]

        enum CodingKeys: String, CodingKey {
            case protocolName = "protocol"
            case requests, responses
            case operationErrors = "operation_errors"
        }
    }

    private struct ControlFixtureFile: Decodable {
        let capture: Data
        let input: Data
        let requests: [SessionCase]
        let darwinUnsupported: [SessionCase]

        enum CodingKeys: String, CodingKey {
            case capture, input, requests
            case darwinUnsupported = "darwin_unsupported"
        }

        init(from decoder: Decoder) throws {
            let c = try decoder.container(keyedBy: CodingKeys.self)
            capture = try JSONSerialization.data(withJSONObject: try c.decode(AnyJSON.self, forKey: .capture).value, options: [.fragmentsAllowed])
            input = try JSONSerialization.data(withJSONObject: try c.decode(AnyJSON.self, forKey: .input).value, options: [.fragmentsAllowed])
            requests = try c.decode([SessionCase].self, forKey: .requests)
            darwinUnsupported = try c.decode([SessionCase].self, forKey: .darwinUnsupported)
        }
    }

    func testSessionFixtures() throws {
        let cases: SessionFixtureFile = try Fixtures.load("surface/v1/session.json")
        let codes = try Fixtures.codes()
        XCTAssertEqual(cases.protocolName, SurfaceSessionWire.protocolName)
        XCTAssertFalse(cases.requests.isEmpty)
        XCTAssertFalse(cases.responses.isEmpty)
        let decoder = JSONDecoder()
        for c in cases.requests {
            let data = try XCTUnwrap(c.request, "missing request for \(c.name)")
            expect("session/request/\(c.operation)/\(c.name)", c.code, codes, code {
                switch c.operation {
                case "discover":
                    try decoder.decode(SurfaceSessionDiscoverRequest.self, from: data).validate()
                case "bind", "describe", "activate", "close":
                    try decoder.decode(SurfaceSessionWindowRequest.self, from: data).validate()
                case "capture":
                    try decoder.decode(SurfaceSessionCaptureRequest.self, from: data).validate()
                case "input":
                    try decoder.decode(SurfaceSessionInputRequest.self, from: data).validate()
                case "ax-observe":
                    try decoder.decode(SurfaceSessionAXObserveRequest.self, from: data).validate()
                case "ax-read":
                    try decoder.decode(SurfaceSessionAXReadRequest.self, from: data).validate()
                case "ax-set":
                    try decoder.decode(SurfaceSessionAXSetRequest.self, from: data).validate()
                case "ax-perform":
                    try decoder.decode(SurfaceSessionAXPerformRequest.self, from: data).validate()
                default:
                    XCTFail("unknown session operation \(c.operation)")
                }
            })
        }
        for c in cases.responses {
            let responseData = try XCTUnwrap(c.response, "missing response for \(c.name)")
            expect("session/response/\(c.operation)/\(c.name)", c.code, codes, code {
                switch c.operation {
                case "discover":
                    let req = try decoder.decode(SurfaceSessionDiscoverRequest.self, from: try XCTUnwrap(c.request))
                    let resp = try decoder.decode(SurfaceSessionDiscoverResponse.self, from: responseData)
                    try req.validateResponse(resp)
                case "bind", "describe":
                    try decoder.decode(SurfaceSessionWindowDescription.self, from: responseData).validate()
                case "capture":
                    let req = try decoder.decode(SurfaceSessionCaptureRequest.self, from: try XCTUnwrap(c.request))
                    let resp = try decoder.decode(SurfaceSessionCaptureResponse.self, from: responseData)
                    try req.validateResponse(resp)
                case "ax-observe":
                    let req = try decoder.decode(SurfaceSessionAXObserveRequest.self, from: try XCTUnwrap(c.request))
                    let resp = try decoder.decode(SurfaceSessionAXObserveResponse.self, from: responseData)
                    try req.validateResponse(resp)
                case "ax-read":
                    try decoder.decode(SurfaceSessionAXReadResponse.self, from: responseData).validate()
                default:
                    XCTFail("unknown session operation \(c.operation)")
                }
            })
        }
        var remaining = SurfaceSessionWire.validOperationErrorCodes
        for c in cases.operationErrors {
            let want = try XCTUnwrap(c.code, "\(c.name) missing error code")
            XCTAssertTrue(codes.contains(want), "\(c.name): unknown code \(want)")
            remaining.remove(want)
        }
        XCTAssertTrue(remaining.isEmpty, "session error codes without cases: \(remaining)")
    }

    @MainActor
    func testControlFixtures() throws {
        let cases: ControlFixtureFile = try Fixtures.load("surface/v1/control.json")
        let codes = try Fixtures.codes()
        let decoder = JSONDecoder()
        try decoder.decode(SurfaceControlCaptureRequest.self, from: cases.capture).validate()
        try decoder.decode(SurfaceControlInputRequest.self, from: cases.input).validate()
        XCTAssertFalse(cases.requests.isEmpty)
        for c in cases.requests {
            let data = try XCTUnwrap(c.request, "missing request for \(c.name)")
            expect("control/\(c.operation)/\(c.name)", c.code, codes, code {
                switch c.operation {
                case "capture":
                    try decoder.decode(SurfaceControlCaptureRequest.self, from: data).validate()
                case "input":
                    try decoder.decode(SurfaceControlInputRequest.self, from: data).validate()
                default:
                    XCTFail("unknown control operation \(c.operation)")
                }
            })
        }
#if os(macOS)
        let features = SystemSurfaceController.userDesktopFeatures(
            capture: .available, pointer: .available, accessibility: .available
        )
        try features.validate()
        XCTAssertEqual(features.keyboard, SurfaceSessionFeatureStatus.unsupported.rawValue)
        XCTAssertEqual(features.inputKinds, ["pointer-click", "pointer-drag", "pointer-scroll"])

        XCTAssertFalse(cases.darwinUnsupported.isEmpty)
        for c in cases.darwinUnsupported {
            let want = try XCTUnwrap(c.code)
            XCTAssertTrue(codes.contains(want), "\(c.name): unknown code \(want)")
            let data = try XCTUnwrap(c.request)
            let req = try decoder.decode(SurfaceControlInputRequest.self, from: data)
            try req.validate()
            let kind = try XCTUnwrap(SurfaceInputKind(rawValue: req.input.kind))
            do {
                try SystemSurfaceController.requireUserDesktopSupport(for: kind)
                XCTFail("\(c.name): expected \(want) for \(kind.rawValue)")
            } catch let error as SurfaceControlError {
                XCTAssertEqual(error, .unsupported, c.name)
            }
        }
#endif
    }
}
