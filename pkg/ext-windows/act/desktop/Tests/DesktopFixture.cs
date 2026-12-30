using System.Text.Json;
using System.Text.Json.Nodes;
using Webong.Ext.Desktop.Windows;

internal static class DesktopFixture
{
    internal static void Run()
    {
        var codesDoc = JsonNode.Parse(File.ReadAllText(Path.Combine(AppContext.BaseDirectory, "codes.json")))!.AsObject();
        var validCodes = new HashSet<string>(
            codesDoc["codes"]!.AsArray().Select(n => n!.GetValue<string>()),
            StringComparer.Ordinal);

        var fixture = JsonNode.Parse(File.ReadAllText(Path.Combine(AppContext.BaseDirectory, "cases.json")))!.AsObject();
        Check(fixture["protocol"]!.GetValue<string>() == DesktopWire.Protocol, "protocol matches ext.system.surface.desktop/v1");

        var limits = fixture["limits"]!.AsObject();
        Check(limits["maxPoints"]!.GetValue<int>() == DesktopWire.MaxPoints, "maxPoints");
        Check(limits["maxScale"]!.GetValue<double>() == DesktopWire.MaxScale, "maxScale");
        Check(limits["maxDisplays"]!.GetValue<int>() == DesktopWire.MaxDisplays, "maxDisplays");
        Check(limits["maxCreateTimeoutMs"]!.GetValue<long>() == DesktopWire.MaxCreateTimeoutMs, "maxCreateTimeoutMs");
        Check(limits["maxTimeoutMs"]!.GetValue<long>() == DesktopWire.MaxTimeoutMs, "maxTimeoutMs");
        Check(limits["maxArgs"]!.GetValue<int>() == DesktopWire.MaxArgs, "maxArgs");
        Check(limits["maxArgBytes"]!.GetValue<int>() == DesktopWire.MaxArgBytes, "maxArgBytes");
        Check(limits["maxEnvNames"]!.GetValue<int>() == DesktopWire.MaxEnvNames, "maxEnvNames");
        Check(limits["maxEnvNameBytes"]!.GetValue<int>() == DesktopWire.MaxEnvNameBytes, "maxEnvNameBytes");
        Check(limits["maxWindows"]!.GetValue<int>() == DesktopWire.MaxWindows, "maxWindows");
        Check(limits["maxEvents"]!.GetValue<int>() == DesktopWire.MaxEvents, "maxEvents");
        Check(limits["maxRegions"]!.GetValue<int>() == DesktopWire.MaxRegions, "maxRegions");
        Check(limits["maxCursorBytes"]!.GetValue<int>() == DesktopWire.MaxCursorBytes, "maxCursorBytes");
        Check(limits["maxProcessStartIdBytes"]!.GetValue<int>() == DesktopWire.MaxProcessStartIdBytes, "maxProcessStartIdBytes");

        Check(fixture["boundaries"]!.AsArray().Select(n => n!.GetValue<string>()).SequenceEqual(DesktopWire.Boundaries), "boundaries");
        Check(fixture["operations"]!.AsArray().Select(n => n!.GetValue<string>()).SequenceEqual(DesktopWire.Operations), "operations");
        Check(fixture["events"]!.AsArray().Select(n => n!.GetValue<string>()).SequenceEqual(DesktopWire.EventKinds), "events");
        Check(fixture["states"]!.AsArray().Select(n => n!.GetValue<string>()).SequenceEqual(DesktopWire.States), "states");

        int requestCount = 0;
        foreach (var item in fixture["requests"]!.AsArray())
        {
            var c = item!.AsObject();
            string name = c["name"]!.GetValue<string>();
            string op = c["operation"]!.GetValue<string>();
            string? want = c["code"]?.GetValue<string>();
            if (want is not null) Check(validCodes.Contains(want), $"request/{name}: unknown code {want}");
            string reqJson = c["request"]!.ToJsonString();
            string? got = RunCase(() =>
            {
                switch (op)
                {
                    case "create": Decode<DesktopCreateRequest>(reqJson).Validate(); break;
                    case "describe":
                    case "destroy": Decode<DesktopHandleRequest>(reqJson).Validate(); break;
                    case "launch": Decode<DesktopLaunchRequest>(reqJson).Validate(); break;
                    case "windows": Decode<DesktopWindowsRequest>(reqJson).Validate(); break;
                    case "wait": Decode<DesktopWaitRequest>(reqJson).Validate(); break;
                    default: throw new Exception($"unknown operation {op}");
                }
            });
            Check(got == want, $"request/{op}/{name}: got {got ?? "null"}, want {want ?? "null"}");
            requestCount++;
        }
        Check(requestCount > 0, "request cases non-empty");

        int responseCount = 0;
        foreach (var item in fixture["responses"]!.AsArray())
        {
            var c = item!.AsObject();
            string name = c["name"]!.GetValue<string>();
            string op = c["operation"]!.GetValue<string>();
            string? want = c["code"]?.GetValue<string>();
            if (want is not null) Check(validCodes.Contains(want), $"response/{name}: unknown code {want}");
            string respJson = c["response"]!.ToJsonString();
            string? reqJson = c["request"]?.ToJsonString();
            string? got = RunCase(() =>
            {
                switch (op)
                {
                    case "create":
                        Decode<DesktopCreateRequest>(reqJson!).ValidateResponse(Decode<DesktopCreateResponse>(respJson));
                        break;
                    case "describe":
                        Decode<DesktopDescribeResponse>(respJson).Validate();
                        break;
                    case "launch":
                        Decode<DesktopLaunchResponse>(respJson).Validate();
                        break;
                    case "windows":
                        Decode<DesktopWindowsRequest>(reqJson!).ValidateResponse(Decode<DesktopWindowsResponse>(respJson));
                        break;
                    case "wait":
                        Decode<DesktopWaitRequest>(reqJson!).ValidateResponse(Decode<DesktopWaitResponse>(respJson));
                        break;
                    case "destroy":
                        _ = Decode<DesktopDestroyResponse>(respJson);
                        break;
                    default:
                        throw new Exception($"unknown operation {op}");
                }
            });
            Check(got == want, $"response/{op}/{name}: got {got ?? "null"}, want {want ?? "null"}");
            responseCount++;
        }
        Check(responseCount > 0, "response cases non-empty");

        var remaining = new HashSet<string>(DesktopWire.ValidErrorCodes, StringComparer.Ordinal);
        foreach (var item in fixture["operation_errors"]!.AsArray())
        {
            var c = item!.AsObject();
            string code = c["code"]!.GetValue<string>();
            Check(validCodes.Contains(code), $"operation_error code {code} in codes.json");
            remaining.Remove(code);
        }
        Check(remaining.Count == 0, $"missing operation_error codes: {string.Join(", ", remaining)}");
        Console.WriteLine($"PASS desktop/v1 wire fixtures ({requestCount} requests, {responseCount} responses, 8 error codes)");
    }

    private static T Decode<T>(string json) =>
        JsonSerializer.Deserialize<T>(json, DesktopWire.JsonOptions)
        ?? throw new DesktopException(DesktopErrorCode.Invalid, "null payload");

    private static string? RunCase(Action body)
    {
        try { body(); return null; }
        catch (DesktopException ex) { return ex.Code; }
        catch (JsonException) { return "invalid"; }
    }

    private static void Check(bool ok, string message)
    {
        if (!ok) throw new Exception(message);
    }
}
