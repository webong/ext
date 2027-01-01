using System.IO.Pipes;
using System.Security.AccessControl;
using System.Security.Principal;
using System.Text;
using EXT.IO.Kit.Privilege;

static void Check(bool cond, string msg)
{
    if (!cond) throw new Exception("FAIL: " + msg);
}

// Started by test 7 as the program with administrator rights: it answers over the pipe it is given.
if (args is ["--ext-privilege-pipe", var given, .. var rest])
{
    using var answer = new NamedPipeClientStream(".", given[@"\\.\pipe\".Length..], PipeDirection.InOut);
    answer.Connect(5000);
    answer.Write(Encoding.UTF8.GetBytes(string.Join('|', rest)));
    return 7;
}

string dir = Path.Combine(Path.GetTempPath(), "ext-win-priv-" + Guid.NewGuid().ToString("N"));
Directory.CreateDirectory(dir);
try
{
    string bin = Path.Combine(dir, "tool.exe");
    File.WriteAllBytes(bin, Encoding.UTF8.GetBytes("stub"));
    string sha = PrivilegeValidation.Sha256File(bin);

    // 1. Unprivileged-only operations rejected before invoking UAC.
    var stub = new StubExecutor(new PrivilegeOutcome(PrivilegeResultCode.Ok, 0));
    var elevator = new UacElevator(stub);
    foreach (string op in new[] { "inventory", "observe", "list", "programs" })
    {
        var res = elevator.Elevate(new PrivilegeRequest("c1", "pkg/a", op, sha, bin, sha, Array.Empty<string>()));
        Check(res.ResultCode == PrivilegeResultCode.Denied && stub.Calls == 0, $"must reject {op}");
    }

    // 2. Digest mismatch rejected before invoking UAC.
    var badSha = new string('0', 64);
    var mismatch = elevator.Elevate(new PrivilegeRequest("c2", "pkg/a", "install", sha, bin, badSha, Array.Empty<string>()));
    Check(mismatch.ResultCode == PrivilegeResultCode.Denied && stub.Calls == 0, "must reject digest mismatch");

    // 3. Valid request invokes UAC with a random pipe name.
    var ok = elevator.Elevate(new PrivilegeRequest("c3", "pkg/a", "install", sha, bin, sha, new[] { "--scope", "sys" }));
    Check(ok.ResultCode == PrivilegeResultCode.Ok && stub.Calls == 1, "valid request must execute");
    Check(stub.LastPipe is not null && stub.LastPipe.StartsWith("ext-privilege-", StringComparison.Ordinal), "pipe name format");

    // 4. Declined UAC prompt propagates Declined.
    var declineStub = new StubExecutor(new PrivilegeOutcome(PrivilegeResultCode.Declined, -1, 10, null, "declined"));
    var declined = new UacElevator(declineStub).Elevate(new PrivilegeRequest("c4", "pkg/a", "install", sha, bin, sha, Array.Empty<string>()));
    Check(declined.ResultCode == PrivilegeResultCode.Declined && declineStub.Calls == 1, "declined prompt must propagate");

    // 5. Argument quoting round-trip sanity.
    Check(ShellExecuteUacExecutor.QuoteArgument("plain") == "plain", "plain arg");
    Check(ShellExecuteUacExecutor.QuoteArgument("a b") == "\"a b\"", "spaced arg");

    if (OperatingSystem.IsWindows())
    {
        // 6. The pipe opens, takes a connection of this user, and lets in only this user and administrators.
        string name = "ext-privilege-test-" + Guid.NewGuid().ToString("N");
        using (NamedPipeServerStream server = ShellExecuteUacExecutor.CreateRestrictedPipe(name))
        using (var client = new NamedPipeClientStream(".", name, PipeDirection.InOut))
        {
            Task connected = server.WaitForConnectionAsync();
            client.Connect(5000);
            Check(connected.Wait(5000), "the pipe takes a connection");
            client.WriteByte(42);
            Check(server.ReadByte() == 42, "the pipe carries what is written");
            var allowed = server.GetAccessControl().GetAccessRules(true, true, typeof(SecurityIdentifier))
                .Cast<PipeAccessRule>().Select(rule => $"{rule.AccessControlType} {rule.IdentityReference.Value}").Order().ToArray();
            var expected = new[] { WindowsIdentity.GetCurrent().User!.Value, "S-1-5-32-544" }.Select(sid => $"Allow {sid}").Order().ToArray();
            Check(allowed.SequenceEqual(expected), "who may connect: " + string.Join(", ", allowed));
        }

        // 7. The real executor, where this already has administrator rights and Windows asks nobody.
        if (new WindowsPrincipal(WindowsIdentity.GetCurrent()).IsInRole(WindowsBuiltInRole.Administrator))
        {
            string self = Environment.ProcessPath!;
            string digest = PrivilegeValidation.Sha256File(self);
            var ran = new UacElevator().Elevate(new PrivilegeRequest("c7", "pkg/a", "install", digest, self, digest, new[] { "a b", "c" }, 30_000));
            Check(ran.ResultCode == PrivilegeResultCode.Failed && ran.ExitStatus == 7, $"the program's own exit code: {ran}");
            Check(Encoding.UTF8.GetString(ran.Output!) == "a b|c", "what the program answered");
            Console.WriteLine("ran a program with administrator rights");
        }
        else Console.WriteLine("skipped: running a program with administrator rights would ask for them");
    }

    Console.WriteLine("EXT.IO.Windows.Privilege tests passed");
}
finally
{
    Directory.Delete(dir, recursive: true);
}
return 0;

sealed class StubExecutor(PrivilegeOutcome next) : IUacExecutor
{
    public int Calls { get; private set; }
    public string? LastPipe { get; private set; }

    public PrivilegeOutcome Execute(string executablePath, IReadOnlyList<string> arguments, string pipeName, int timeoutMs)
    {
        Calls++;
        LastPipe = pipeName;
        return next;
    }
}
