// EXT.IO.Libraries on lib/ledger and lib/agenda: the cases every language's binding runs
// (lib/<library>/testdata/binding/v1/cases.json). scripts/library-cases.sh builds both and runs it:
// dotnet run --project pkg/ext-dotnet/EXT.IO.Host.Tests -- --library-cases <repository>/lib.
using System.Runtime.CompilerServices;
using System.Text.Json;
using System.Text.Json.Nodes;
using EXT.IO.Libraries;

internal static class LibraryCases
{
    public static int Run(string lib)
    {
        var failed = 0;
        void Test(string name, Action body)
        {
            try
            {
                body();
                Console.WriteLine($"ok   {name}");
            }
            catch (Exception e)
            {
                failed++;
                Console.WriteLine($"FAIL {name}\n  {e}");
            }
        }
        foreach (var name in new[] { "ext_ledger", "ext_agenda" })
        {
            var library = new Library(name);
            var cases = JsonNode.Parse(File.ReadAllText(Path.Combine(lib, name[4..], "testdata/binding/v1/cases.json")))!["cases"]!;
            foreach (var test in cases.AsArray())
            {
                Test($"{name}: {test!["name"]}", () => Case(library, test["steps"]!.AsArray()));
            }
        }
        Test("objects left behind are closed after those built on them", () =>
        {
            var ledger = new Library("ext_ledger");
            var handle = LeaveOpen(ledger);
            for (var i = 0; i < 3; i++)
            {
                GC.Collect();
                GC.WaitForPendingFinalizers();
            }
            Check(Status(() => ledger.Run(handle, "changes", new JsonObject { ["limit"] = 1 })) == "not_found", "the store is still open");
        });
        Test("what cannot be loaded", () =>
        {
            Check(Throws<DllNotFoundException>(() => new Library("ext_ledger", "/does/not/exist/libext_ledger.so")), "a missing library");
            Check(Throws<ArgumentException>(() => new Library("../ext_ledger")), "a name that is no prefix");
        });
        return failed == 0 ? 0 : 1;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static ulong LeaveOpen(Library ledger)
    {
        var store = ledger.Open("store", new JsonObject { ["backend"] = "memory" });
        ledger.Open("watch", new JsonObject { ["buffer"] = 8 }, ("store", store));
        return store.Handle;
    }

    private static void Case(Library library, JsonArray steps)
    {
        var objects = new Dictionary<string, LibraryObject>();
        var directory = Directory.CreateTempSubdirectory("ext-dotnet-").FullName;
        try
        {
            foreach (var step in steps)
            {
                JsonNode? got = null;
                var status = Status(() => got = Step(library, objects, directory, step!));
                var want = (string?)step!["code"];
                Check(status == want, $"{step.ToJsonString()}: {status ?? "succeeded"}");
                if (status is null && step.AsObject().ContainsKey("expect"))
                {
                    Check(Matches(step["expect"], got), $"{step.ToJsonString()}\n  got {got?.ToJsonString() ?? "null"}");
                }
            }
        }
        finally
        {
            Directory.Delete(directory, true);
        }
    }

    private static JsonNode? Step(Library library, Dictionary<string, LibraryObject> objects, string directory, JsonNode step)
    {
        var input = (JsonObject?)step["input"]?.DeepClone() ?? [];
        foreach (var (member, path) in step["paths"]?.AsObject() ?? [])
        {
            input[member] = Path.Combine(directory, (string)path!);
        }
        if ((string?)step["open"] is { } kind)
        {
            var built = (step["objects"]?.AsObject() ?? []).Select(o => (o.Key, objects[(string)o.Value!])).ToArray();
            objects[(string)step["as"]!] = library.Open(kind, input, built);
            return null;
        }
        if ((string?)step["close"] is { } name)
        {
            objects[name].Close();
            return null;
        }
        var operation = (string)step["call"]!;
        return (string?)step["on"] is { } on ? objects[on].Call(operation, input) : library.Call(operation, input);
    }

    private static bool Matches(JsonNode? want, JsonNode? got) => (want, got) switch
    {
        (JsonObject w, JsonObject g) => (w.Count > 0 || g.Count == 0) && w.All(m => g.ContainsKey(m.Key) && Matches(m.Value, g[m.Key])),
        (JsonArray w, JsonArray g) => w.Count == g.Count && w.Zip(g).All(p => Matches(p.First, p.Second)),
        (JsonValue w, JsonValue g) when w.GetValueKind() == JsonValueKind.Number && g.GetValueKind() == JsonValueKind.Number
            => (double)w == (double)g,
        _ => JsonNode.DeepEquals(want, got),
    };

    private static string? Status(Action f)
    {
        try
        {
            f();
            return null;
        }
        catch (LibraryException e)
        {
            return e.Status;
        }
    }

    private static bool Throws<T>(Action f) where T : Exception
    {
        try
        {
            f();
            return false;
        }
        catch (T)
        {
            return true;
        }
    }

    private static void Check(bool condition, string what)
    {
        if (!condition)
        {
            throw new Exception(what);
        }
    }
}
