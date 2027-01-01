using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Runtime.Versioning;
using System.Text.Json.Nodes;
using EXT.IO.Libraries;
using Microsoft.Win32.SafeHandles;

namespace Ext.Terminal.Windows;

/// <summary>How many characters a terminal shows, 1 to 32767 each way.</summary>
public readonly record struct TerminalSize(short Columns, short Rows);

/// <summary>What to run. The program gets this environment and nothing of the caller's.</summary>
public sealed record TerminalLaunch(string Executable)
{
    /// <summary>What follows the program's own name.</summary>
    public IReadOnlyList<string> Arguments { get; init; } = [];

    /// <summary><c>NAME=value</c> entries. Most programs need <c>SystemRoot</c>.</summary>
    public IReadOnlyList<string> Environment { get; init; } = [];

    public string? Directory { get; init; }

    /// <summary>The engine's <c>sandbox</c> field: <c>grant</c>, and maybe <c>accept</c>, <c>driver</c> and <c>secrets</c>.</summary>
    public JsonObject? Sandbox { get; init; }
}

/// <summary>
/// A program in a pseudo console of its own. The engine starts it, confines it when it is given a grant,
/// and ends everything that was started in the console. Nothing here draws.
/// <para>
/// One thread reads, from the start until <see cref="Read"/> says it is over, since the console waits for
/// its reader: also while <see cref="HangUp"/> or <see cref="End"/> runs on another. Every other member may
/// be used from any thread.
/// </para>
/// </summary>
[SupportedOSPlatform("windows")]
public sealed class Terminal : IDisposable
{
    private readonly object gate = new();
    private readonly FileStream keys, screen;
    private readonly LibraryObject graph; // holds the one program
    private readonly ProcessWait exited;
    private readonly ManualResetEventSlim consoleClosed = new();
    private nint console;
    private bool ended, disposed;

    /// <summary>
    /// Starts it. <see cref="LibraryException"/> when no program runs, with the engine's code: <c>invalid</c>,
    /// <c>denied</c> (the grant does not let the program run), <c>unsupported</c> (this machine does not
    /// enforce what the grant asks) or another. <paramref name="engine"/> is the library <c>ext_pledge</c>;
    /// without one it is found as <see cref="DefaultEngine"/> says.
    /// </summary>
    public Terminal(TerminalLaunch launch, TerminalSize size, Library? engine = null)
    {
        engine ??= DefaultEngine.Value;
        Check(CreatePipe(out var input, out var typed, 0, 0));
        keys = new FileStream(typed, FileAccess.Write, 0);
        using (input)
        {
            Check(CreatePipe(out var shown, out var output, 0, 0));
            screen = new FileStream(shown, FileAccess.Read, 0);
            using (output)
            {
                var status = CreatePseudoConsole(Packed(size), input, output, 0, out console);
                if (status < 0)
                {
                    keys.Dispose();
                    screen.Dispose();
                    Marshal.ThrowExceptionForHR(status);
                }
            }
        }
        LibraryObject? opened = null;
        try
        {
            var start = new JsonObject
            {
                ["executable"] = Path.GetFullPath(launch.Executable), // cmd takes a slash in its own name for an option
                ["arguments"] = Strings(launch.Arguments),
                ["environment"] = Strings(launch.Environment),
                ["terminal"] = (ulong)console,
            };
            if (launch.Directory is not null) start["directory"] = launch.Directory;
            if (launch.Sandbox is not null) start["sandbox"] = launch.Sandbox.DeepClone();
            opened = engine.Open("execution_graph", new JsonObject { ["mode"] = "commands" });
            opened.Call("process_start", start);
            ProcessId = (int)opened.Call("process_poll", Program())!["pid"]!;
            Boundary = (JsonObject)opened.Call("process_boundary", Program())!;
            exited = new ProcessWait(ProcessId);
            graph = opened;
        }
        catch
        {
            opened?.Close();
            // Its last frame has no reader, so there must be no pipe for it to wait on.
            screen.Dispose();
            ClosePseudoConsole(console);
            keys.Dispose();
            throw;
        }
    }

    /// <summary>The engine from <c>EXT_HOST_LIBRARY</c>, or <c>ext_pledge_host.dll</c> beside the program or on the loader's path.</summary>
    public static Lazy<Library> DefaultEngine { get; } = new(() =>
    {
        var path = System.Environment.GetEnvironmentVariable("EXT_HOST_LIBRARY");
        if (string.IsNullOrEmpty(path)) path = Path.Combine(AppContext.BaseDirectory, "ext_pledge_host.dll");
        return new Library("ext_pledge", File.Exists(path) ? path : "ext_pledge_host.dll");
    });

    public int ProcessId { get; }

    /// <summary>What confines the program, as the engine reports it.</summary>
    public JsonObject Boundary { get; }

    /// <summary>Is set when the program has exited.</summary>
    public WaitHandle Exited => exited;

    /// <summary>Null while the program runs, and once <see cref="End"/> has ended it; else its exit code.</summary>
    public int? ExitCode
    {
        get
        {
            lock (gate)
            {
                if (ended || !exited.WaitOne(0)) return null;
                return (int)graph.Call("process_poll", Program())!["exit"]!;
            }
        }
    }

    /// <summary>
    /// Waits for what the console shows, as text in UTF-8 with the sequences that draw it. 0 when the console
    /// is closed and everything is read.
    /// </summary>
    public int Read(Span<byte> data)
    {
        try
        {
            return screen.Read(data);
        }
        catch (Exception error) when (error is IOException or ObjectDisposedException)
        {
            return 0;
        }
    }

    /// <summary>Types. False when the console takes no more.</summary>
    public bool Write(ReadOnlySpan<byte> data)
    {
        try
        {
            keys.Write(data);
            return true;
        }
        catch (Exception error) when (error is IOException or ObjectDisposedException)
        {
            return false;
        }
    }

    public bool Resize(TerminalSize size)
    {
        lock (gate)
        {
            return console != 0 && ResizePseudoConsole(console, Packed(size)) >= 0;
        }
    }

    /// <summary>
    /// Closes the console, as closing its window does: what runs in it is told so (<c>CTRL_CLOSE_EVENT</c>),
    /// and may take a moment to end. Returns at once.
    /// </summary>
    public void HangUp() => CloseConsole();

    /// <summary>
    /// Ends everything that runs in the console and closes it, so that the reader comes to the end. The exit
    /// code is then no longer known, so ask before.
    /// </summary>
    public void End()
    {
        lock (gate)
        {
            if (!ended) graph.Close();
            ended = true;
        }
        CloseConsole();
        consoleClosed.Wait();
    }

    /// <summary>Ends what runs. The reader must have come to the end, or be reading still.</summary>
    public void Dispose()
    {
        lock (gate)
        {
            if (disposed) return;
            disposed = true;
        }
        End();
        keys.Dispose();
        screen.Dispose();
        exited.Dispose();
    }

    /// <summary>Whether this machine can confine a program to a grant at all. A particular one may still be refused.</summary>
    public static bool CanConfine(Library? engine = null) =>
        (engine ?? DefaultEngine.Value).Call("sandbox_drivers") is JsonArray drivers &&
        drivers.Any(driver => (bool?)driver?["classes"]?["filesystem"]?["enforced"] == true);

    // Older systems write a last frame and wait until it is read, and for the programs to go: not here.
    private void CloseConsole()
    {
        nint closing;
        lock (gate)
        {
            closing = console;
            console = 0;
        }
        if (closing == 0) return;
        new Thread(() =>
        {
            ClosePseudoConsole(closing);
            consoleClosed.Set();
        }) { IsBackground = true, Name = "ext-terminal-close" }.Start();
    }

    // The graph holds one program, so its id is 1.
    private static JsonObject Program() => new() { ["id"] = 1 };
    private static JsonArray Strings(IEnumerable<string> values) => new([.. values.Select(value => (JsonNode?)value)]);
    private static uint Packed(TerminalSize size) =>
        size is { Columns: > 0, Rows: > 0 } ? (uint)(ushort)size.Columns | (uint)(ushort)size.Rows << 16
        : throw new ArgumentOutOfRangeException(nameof(size));
    private static void Check(bool done)
    {
        if (!done) throw new Win32Exception();
    }

    // The engine keeps the process until it is ended, so the number is still its own here.
    private sealed class ProcessWait : WaitHandle
    {
        public ProcessWait(int id)
        {
            SafeWaitHandle = OpenProcess(0x0010_0000 /* SYNCHRONIZE */, false, id);
            Check(!SafeWaitHandle.IsInvalid);
        }
    }

    [DllImport("kernel32", SetLastError = true)]
    private static extern bool CreatePipe(out SafeFileHandle read, out SafeFileHandle write, nint attributes, int size);
    [DllImport("kernel32", SetLastError = true)]
    private static extern SafeWaitHandle OpenProcess(uint access, bool inherit, int id);
    [DllImport("kernel32")]
    private static extern int CreatePseudoConsole(uint size, SafeFileHandle input, SafeFileHandle output, uint flags, out nint console);
    [DllImport("kernel32")]
    private static extern int ResizePseudoConsole(nint console, uint size);
    [DllImport("kernel32")]
    private static extern void ClosePseudoConsole(nint console);
}
