using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using Microsoft.Web.WebView2.Core;

namespace Webong.Ext.Web.Windows;

// ExecuteScriptAsync can follow a navigation into a different document. An isolated
// context and document marker let the renderer check the document in the same turn
// in which it evaluates the reviewed function. Context IDs may be reused.
internal sealed record WebView2Document(int ContextId, string World, string Token, Uri Uri)
{
    private const int MaxResultBytes = 1_048_576;
    internal sealed class StaleDocumentException : Exception;

    public static async Task<WebView2Document> BindAsync(CoreWebView2 view, string world, Action check)
    {
        var frame = await MainFrameAsync(view, check);
        var response = await CallAsync(view, "Page.createIsolatedWorld", new JsonObject
        {
            ["frameId"] = frame.Id,
            ["worldName"] = world,
        }, check);
        var context = response["executionContextId"]!.GetValue<int>();
        var suggestedToken = Guid.NewGuid().ToString("N");
        var expression = $$"""
            (() => {
                const key = "{{world}}";
                if (!Object.hasOwn(globalThis, key))
                    Object.defineProperty(globalThis, key, {
                        value: { token: "{{suggestedToken}}", document }
                    });
                const bound = globalThis[key];
                return bound.document === document ? { token: bound.token, url: location.href } : null;
            })()
            """;
        var bound = await EvaluateAsync(view, context, expression, check);
        if (bound is not JsonObject result || result["token"]?.GetValue<string>() is not { } token ||
            !Uri.TryCreate(result["url"]?.GetValue<string>(), UriKind.Absolute, out var url) ||
            await MainFrameAsync(view, check) != frame)
            throw new StaleDocumentException();
        return new WebView2Document(context, world, token, url);
    }

    public Task<JsonNode?> CheckAsync(CoreWebView2 view, Action check) =>
        EvaluateGuardedAsync(view, "return null;", DateTimeOffset.MaxValue, check);

    public Task<JsonNode?> EvaluateAsync(CoreWebView2 view, string source, DateTimeOffset deadline, Action check) =>
        EvaluateGuardedAsync(view, source, deadline, check);

    private async Task<JsonNode?> EvaluateGuardedAsync(CoreWebView2 view, string source, DateTimeOffset deadline, Action check)
    {
        var url = JsonSerializer.Serialize(Uri.OriginalString);
        var deadlineMs = deadline.ToUnixTimeMilliseconds().ToString(System.Globalization.CultureInfo.InvariantCulture);
        var expression = $$"""
            (() => {
                const bound = globalThis["{{World}}"];
                if (!bound || bound.token !== "{{Token}}" || bound.document !== document || location.href !== {{url}})
                    return { state: "stale" };
                if (Date.now() >= {{deadlineMs}})
                    return { state: "timeout" };
                const response = (() => {
                    {{source}}
                })();
                if (response instanceof Promise)
                    throw new Error("Reviewed WebView scripts must be synchronous");
                return { state: "ok", result: response === undefined ? null : response };
            })()
            """;
        JsonNode? result;
        try
        {
            var timeout = deadline == DateTimeOffset.MaxValue ? null : (double?)Math.Max(1, (deadline - DateTimeOffset.UtcNow).TotalMilliseconds);
            result = await EvaluateAsync(view, ContextId, expression, check, timeout);
        }
        catch (COMException error) when ((uint)error.HResult is not (0x80010108 or 0x80000013))
        {
            // A missing execution context fails the private sentinel check as well.
            // If the context is alive, preserve the evaluation error for the caller.
            var probe = $$"""globalThis["{{World}}"]?.token === "{{Token}}" """;
            try
            {
                if ((await EvaluateAsync(view, ContextId, probe, check))?.GetValue<bool>() == true)
                    throw new EvaluationException();
            }
            catch (COMException)
            {
                throw new StaleDocumentException();
            }
            throw new StaleDocumentException();
        }
        return result?["state"]?.GetValue<string>() switch
        {
            "ok" => result["result"]?.DeepClone(),
            "timeout" => throw new OperationCanceledException(),
            "stale" => throw new StaleDocumentException(),
            _ => throw new EvaluationException(),
        };
    }

    private sealed class EvaluationException : Exception;

    private static async Task<(string Id, string Loader)> MainFrameAsync(CoreWebView2 view, Action check)
    {
        var response = await CallAsync(view, "Page.getFrameTree", new JsonObject(), check);
        var frame = response["frameTree"]?["frame"];
        return (frame?["id"]?.GetValue<string>() ?? throw new StaleDocumentException(),
            frame?["loaderId"]?.GetValue<string>() ?? throw new StaleDocumentException());
    }

    private static async Task<JsonNode?> EvaluateAsync(CoreWebView2 view, int context, string source, Action check,
        double? timeout = null)
    {
        var args = new JsonObject
        {
            ["contextId"] = context, ["expression"] = source,
            ["returnByValue"] = true, ["silent"] = true, ["userGesture"] = false,
        };
        if (timeout is not null)
            args["timeout"] = timeout;
        var response = await CallAsync(view, "Runtime.evaluate", args, check);
        if (response["exceptionDetails"] != null)
            throw new EvaluationException();
        return response["result"]?["value"];
    }

    private static async Task<JsonObject> CallAsync(CoreWebView2 view, string method, JsonObject args, Action check)
    {
        check();
        var json = await view.CallDevToolsProtocolMethodAsync(method, args.ToJsonString());
        check();
        return Encoding.UTF8.GetByteCount(json) <= MaxResultBytes && JsonNode.Parse(json) is JsonObject result
            ? result : throw new EvaluationException();
    }
}
