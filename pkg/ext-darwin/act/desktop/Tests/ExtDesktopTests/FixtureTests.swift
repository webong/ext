import Foundation
import XCTest
@testable import ExtDesktop

/// Runs `tests/fixtures/system/surface/v1/desktop.json` against `ExtDesktop`.
final class FixtureTests: XCTestCase {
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

    private struct Limits: Decodable {
        let maxPoints: Int
        let maxScale: Double
        let maxDisplays: Int
        let maxCreateTimeoutMs: Int64
        let maxTimeoutMs: Int64
        let maxArgs: Int
        let maxArgBytes: Int
        let maxEnvNames: Int
        let maxEnvNameBytes: Int
        let maxWindows: Int
        let maxEvents: Int
        let maxRegions: Int
        let maxCursorBytes: Int
        let maxProcessStartIdBytes: Int
    }

    private struct Case: Decodable {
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

    private struct FixtureFile: Decodable {
        let protocolName: String
        let limits: Limits
        let boundaries: [String]
        let operations: [String]
        let events: [String]
        let states: [String]
        let requests: [Case]
        let responses: [Case]
        let operationErrors: [Case]

        enum CodingKeys: String, CodingKey {
            case protocolName = "protocol"
            case limits, boundaries, operations, events, states, requests, responses
            case operationErrors = "operation_errors"
        }
    }

    private func code(_ body: () throws -> Void) -> String? {
        do { try body(); return nil }
        catch let error as DesktopError { return error.code }
        catch { return "invalid" }
    }

    private func expect(_ name: String, _ want: String?, _ codes: Set<String>, _ got: String?) {
        if let want { XCTAssertTrue(codes.contains(want), "\(name): code \(want) is not in codes.json") }
        XCTAssertEqual(got, want, name)
    }

    func testDesktopV1Fixtures() throws {
        let file: FixtureFile = try Fixtures.load("surface/v1/desktop.json")
        let codes = try Fixtures.codes()
        XCTAssertEqual(file.protocolName, DesktopWire.protocolName)
        XCTAssertEqual(file.limits.maxPoints, DesktopWire.maxPoints)
        XCTAssertEqual(file.limits.maxScale, DesktopWire.maxScale)
        XCTAssertEqual(file.limits.maxDisplays, DesktopWire.maxDisplays)
        XCTAssertEqual(file.limits.maxCreateTimeoutMs, DesktopWire.maxCreateTimeoutMS)
        XCTAssertEqual(file.limits.maxTimeoutMs, DesktopWire.maxTimeoutMS)
        XCTAssertEqual(file.limits.maxArgs, DesktopWire.maxArgs)
        XCTAssertEqual(file.limits.maxArgBytes, DesktopWire.maxArgBytes)
        XCTAssertEqual(file.limits.maxEnvNames, DesktopWire.maxEnvNames)
        XCTAssertEqual(file.limits.maxEnvNameBytes, DesktopWire.maxEnvNameBytes)
        XCTAssertEqual(file.limits.maxWindows, DesktopWire.maxWindows)
        XCTAssertEqual(file.limits.maxEvents, DesktopWire.maxEvents)
        XCTAssertEqual(file.limits.maxRegions, DesktopWire.maxRegions)
        XCTAssertEqual(file.limits.maxCursorBytes, DesktopWire.maxCursorBytes)
        XCTAssertEqual(file.limits.maxProcessStartIdBytes, DesktopWire.maxProcessStartIDBytes)
        XCTAssertEqual(file.boundaries, DesktopWire.boundaries)
        XCTAssertEqual(file.operations, DesktopWire.operations)
        XCTAssertEqual(file.events, DesktopWire.eventKinds)
        XCTAssertEqual(file.states, DesktopWire.states)

        let decoder = JSONDecoder()
        XCTAssertFalse(file.requests.isEmpty)
        for c in file.requests {
            let data = try XCTUnwrap(c.request, "missing request for \(c.name)")
            expect("request/\(c.operation)/\(c.name)", c.code, codes, code {
                switch c.operation {
                case "create":
                    try decoder.decode(DesktopCreateRequest.self, from: data).validate()
                case "describe", "destroy":
                    try decoder.decode(DesktopHandleRequest.self, from: data).validate()
                case "launch":
                    try decoder.decode(DesktopLaunchRequest.self, from: data).validate()
                case "windows":
                    try decoder.decode(DesktopWindowsRequest.self, from: data).validate()
                case "wait":
                    try decoder.decode(DesktopWaitRequest.self, from: data).validate()
                default:
                    XCTFail("unknown operation \(c.operation)")
                }
            })
        }

        XCTAssertFalse(file.responses.isEmpty)
        for c in file.responses {
            let responseData = try XCTUnwrap(c.response, "missing response for \(c.name)")
            expect("response/\(c.operation)/\(c.name)", c.code, codes, code {
                switch c.operation {
                case "create":
                    let req = try decoder.decode(DesktopCreateRequest.self, from: try XCTUnwrap(c.request))
                    let resp = try decoder.decode(DesktopCreateResponse.self, from: responseData)
                    try req.validateResponse(resp)
                case "describe":
                    try decoder.decode(DesktopDescribeResponse.self, from: responseData).validate()
                case "launch":
                    try decoder.decode(DesktopLaunchResponse.self, from: responseData).validate()
                case "windows":
                    let req = try decoder.decode(DesktopWindowsRequest.self, from: try XCTUnwrap(c.request))
                    let resp = try decoder.decode(DesktopWindowsResponse.self, from: responseData)
                    try req.validateResponse(resp)
                case "wait":
                    let req = try decoder.decode(DesktopWaitRequest.self, from: try XCTUnwrap(c.request))
                    let resp = try decoder.decode(DesktopWaitResponse.self, from: responseData)
                    try req.validateResponse(resp)
                case "destroy":
                    _ = try decoder.decode(DesktopDestroyResponse.self, from: responseData)
                default:
                    XCTFail("unknown operation \(c.operation)")
                }
            })
        }

        var remaining = DesktopWire.validErrorCodes
        for c in file.operationErrors {
            let want = try XCTUnwrap(c.code)
            XCTAssertTrue(codes.contains(want), "\(c.name): unknown code \(want)")
            remaining.remove(want)
        }
        XCTAssertTrue(remaining.isEmpty, "desktop error codes without cases: \(remaining)")
    }
}
