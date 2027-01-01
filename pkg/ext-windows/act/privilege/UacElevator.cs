using System.ComponentModel;
using System.Diagnostics;
using System.IO.Pipes;
using System.Security.AccessControl;
using System.Security.Cryptography;
using System.Security.Principal;
using System.Text;

namespace EXT.IO.Kit.Privilege;

public enum PrivilegeResultCode
{
    Ok,
    Failed,
    Declined,
    Denied,
    Timeout,
    Canceled,
    Unsupported,
    Error,
}

public sealed record PrivilegeRequest(
    string CallId,
    string PackageId,
    string Operation,
    string PackageDigest,
    string ExecutablePath,
    string ExpectedArtifactSha256,
    IReadOnlyList<string> Arguments,
    int TimeoutMs = 300_000,
    string? User = null,
    string Product = "ext");

public sealed record PrivilegeOutcome(
    PrivilegeResultCode ResultCode,
    int ExitStatus = -1,
    long DurationMs = 0,
    byte[]? Output = null,
    string? Error = null);

public interface IUacExecutor
{
    PrivilegeOutcome Execute(string executablePath, IReadOnlyList<string> arguments, string pipeName, int timeoutMs);
}

public static class PrivilegeValidation
{
    private static readonly HashSet<string> UnprivilegedOnly = new(StringComparer.Ordinal)
    {
        "inventory", "observe", "list", "programs"
    };

    public static bool IsHex64(string value)
    {
        if (value.Length != 64) return false;
        foreach (char c in value)
        {
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        }
        return true;
    }

    public static string? Validate(PrivilegeRequest req)
    {
        if (string.IsNullOrEmpty(req.CallId) || string.IsNullOrEmpty(req.PackageId) || string.IsNullOrEmpty(req.Operation))
            return "CallId, PackageId, and Operation are required";
        if (UnprivilegedOnly.Contains(req.Operation))
            return $"operation \"{req.Operation}\" may not run elevated";
        if (!IsHex64(req.PackageDigest) || !IsHex64(req.ExpectedArtifactSha256))
            return "PackageDigest and ExpectedArtifactSha256 must be 64-char lowercase hex SHA-256";
        if (!Path.IsPathFullyQualified(req.ExecutablePath))
            return "ExecutablePath must be fully qualified";
        if (req.TimeoutMs <= 0)
            return "TimeoutMs must be positive";
        return null;
    }

    public static string Sha256File(string path)
    {
        using FileStream fs = File.OpenRead(path);
        byte[] hash = SHA256.HashData(fs);
        return Convert.ToHexString(hash).ToLowerInvariant();
    }
}

/// <summary>
/// Windows UAC elevator using ShellExecute ("runas") and a restricted named-pipe
/// relay (docs/adr-privilege.md Decisions 3, 4, 9, and 10).
/// </summary>
public sealed class ShellExecuteUacExecutor : IUacExecutor
{
    private const int ErrorCancelled = 1223;
    private const int MaxOutputBytes = 4 * 1024 * 1024;

    public PrivilegeOutcome Execute(string executablePath, IReadOnlyList<string> arguments, string pipeName, int timeoutMs)
    {
        var sw = Stopwatch.StartNew();
        using NamedPipeServerStream pipe = CreateRestrictedPipe(pipeName);

        var startInfo = new ProcessStartInfo
        {
            FileName = executablePath,
            UseShellExecute = true,
            Verb = "runas",
            WindowStyle = ProcessWindowStyle.Hidden,
        };
        var quotedArgs = new List<string>(arguments.Count + 2)
        {
            "--ext-privilege-pipe",
            QuoteArgument($@"\\.\pipe\{pipeName}"),
        };
        foreach (string arg in arguments)
            quotedArgs.Add(QuoteArgument(arg));
        startInfo.Arguments = string.Join(' ', quotedArgs);

        Process? proc;
        try
        {
            proc = Process.Start(startInfo);
        }
        catch (Win32Exception ex) when (ex.NativeErrorCode == ErrorCancelled)
        {
            return new PrivilegeOutcome(PrivilegeResultCode.Declined, -1, sw.ElapsedMilliseconds, null, "UAC prompt declined");
        }
        catch (Exception ex)
        {
            return new PrivilegeOutcome(PrivilegeResultCode.Failed, -1, sw.ElapsedMilliseconds, null, ex.Message);
        }

        if (proc is null)
            return new PrivilegeOutcome(PrivilegeResultCode.Error, -1, sw.ElapsedMilliseconds, null, "failed to start elevated process");

        using (proc)
        {
            using var cts = new CancellationTokenSource(timeoutMs);
            byte[] output = Array.Empty<byte>();
            try
            {
                Task connectTask = pipe.WaitForConnectionAsync(cts.Token);
                Task exitTask = proc.WaitForExitAsync(cts.Token);
                Task first = Task.WhenAny(connectTask, exitTask).GetAwaiter().GetResult();
                if (first == connectTask && connectTask.IsCompletedSuccessfully)
                {
                    output = ReadBounded(pipe, MaxOutputBytes, cts.Token);
                }
                if (!proc.HasExited)
                    proc.WaitForExitAsync(cts.Token).GetAwaiter().GetResult();
            }
            catch (OperationCanceledException)
            {
                try { if (!proc.HasExited) proc.Kill(entireProcessTree: true); } catch { }
                return new PrivilegeOutcome(PrivilegeResultCode.Timeout, -1, sw.ElapsedMilliseconds, output, "elevated operation timed out");
            }

            int code = proc.ExitCode;
            return new PrivilegeOutcome(
                code == 0 ? PrivilegeResultCode.Ok : PrivilegeResultCode.Failed,
                code,
                sw.ElapsedMilliseconds,
                output);
        }
    }

    internal static NamedPipeServerStream CreateRestrictedPipe(string pipeName)
    {
        var security = new PipeSecurity();
        SecurityIdentifier? currentUser = WindowsIdentity.GetCurrent().User;
        if (currentUser is not null)
        {
            security.AddAccessRule(new PipeAccessRule(
                currentUser, PipeAccessRights.FullControl, AccessControlType.Allow));
        }
        security.AddAccessRule(new PipeAccessRule(
            new SecurityIdentifier(WellKnownSidType.BuiltinAdministratorsSid, null),
            PipeAccessRights.ReadWrite, AccessControlType.Allow));

        // The rules above say who may connect. CurrentUserOnly can't be added: .NET refuses it beside rules.
        return NamedPipeServerStreamAcl.Create(
            pipeName,
            PipeDirection.InOut,
            maxNumberOfServerInstances: 1,
            PipeTransmissionMode.Byte,
            PipeOptions.Asynchronous,
            inBufferSize: 65536,
            outBufferSize: 65536,
            security);
    }

    private static byte[] ReadBounded(Stream stream, int maxBytes, CancellationToken ct)
    {
        using var ms = new MemoryStream();
        byte[] buf = new byte[4096];
        while (ms.Length < maxBytes)
        {
            int n = stream.ReadAsync(buf.AsMemory(0, Math.Min(buf.Length, maxBytes - (int)ms.Length)), ct)
                .AsTask().GetAwaiter().GetResult();
            if (n <= 0) break;
            ms.Write(buf, 0, n);
        }
        return ms.ToArray();
    }

    internal static string QuoteArgument(string arg)
    {
        if (arg.Length > 0 && !arg.Any(c => char.IsWhiteSpace(c) || c == '"'))
            return arg;
        var sb = new StringBuilder();
        sb.Append('"');
        int backslashes = 0;
        foreach (char c in arg)
        {
            if (c == '\\') { backslashes++; }
            else if (c == '"') { sb.Append('\\', backslashes * 2 + 1).Append('"'); backslashes = 0; }
            else { sb.Append('\\', backslashes).Append(c); backslashes = 0; }
        }
        sb.Append('\\', backslashes * 2).Append('"');
        return sb.ToString();
    }
}

public sealed class UacElevator
{
    private readonly IUacExecutor _executor;

    public UacElevator(IUacExecutor? executor = null)
    {
        _executor = executor ?? new ShellExecuteUacExecutor();
    }

    /// <summary>Best-effort Windows Event Log intent write (Decision 9).</summary>
    public static bool WriteOsLog(string intentSummary)
    {
        try
        {
            EventLog.WriteEntry("Application", intentSummary, EventLogEntryType.Information);
            return true;
        }
        catch
        {
            return false;
        }
    }

    public PrivilegeOutcome Elevate(PrivilegeRequest request)
    {
        string? err = PrivilegeValidation.Validate(request);
        if (err is not null)
            return new PrivilegeOutcome(PrivilegeResultCode.Denied, -1, 0, null, err);

        if (!File.Exists(request.ExecutablePath))
            return new PrivilegeOutcome(PrivilegeResultCode.Denied, -1, 0, null, "executable artifact does not exist");

        string actualSha;
        try
        {
            actualSha = PrivilegeValidation.Sha256File(request.ExecutablePath);
        }
        catch (Exception ex)
        {
            return new PrivilegeOutcome(PrivilegeResultCode.Error, -1, 0, null, ex.Message);
        }
        if (!string.Equals(actualSha, request.ExpectedArtifactSha256, StringComparison.Ordinal))
            return new PrivilegeOutcome(PrivilegeResultCode.Denied, -1, 0, null, "artifact SHA-256 mismatch before escalation");

        string user = string.IsNullOrEmpty(request.User) ? Environment.UserName : request.User;
        WriteOsLog($"ext.privilege intent id={request.CallId} package={request.PackageId} operation={request.Operation} digest={request.PackageDigest} user={user} product={request.Product}");

        string pipeName = $"ext-privilege-{Convert.ToHexString(RandomNumberGenerator.GetBytes(16)).ToLowerInvariant()}";
        return _executor.Execute(request.ExecutablePath, request.Arguments, pipeName, request.TimeoutMs);
    }
}
