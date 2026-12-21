package enginetest

import (
	"encoding/json"
	"os"
	"path/filepath"
	"runtime"
	"sort"
	"sync"
	"testing"

	_ "embed"
)

// The session checks hold an engine to the outcomes recorded in session-expectations.json: for
// every scenario, the error classes, the final state and the observer events the engine must
// produce. They were first recorded from the pure-Go reference session, which the C engine
// matched; the engine and these expectations now decide.
//
// An outcome that differs by operating system is recorded under key@GOOS (such as
// ProcessObserverEvents/not-executable@windows, where a file has no execute bit and the engine
// refuses it before starting it), which is used on that system in place of key.
//
// UpdateEnv set to 1 makes the session checks record what the engine under test does into
// session-expectations.json instead of comparing, after a deliberate change of behavior.
const UpdateEnv = "EXT_UPDATE_FIXTURES"

//go:embed session-expectations.json
var expectationsJSON []byte

var (
	expectationsOnce sync.Once
	expectationsMap  map[string]string
	recordMu         sync.Mutex
)

func expectations(t *testing.T) map[string]string {
	t.Helper()
	expectationsOnce.Do(func() {
		expectationsMap = map[string]string{}
		if err := json.Unmarshal(expectationsJSON, &expectationsMap); err != nil {
			panic("enginetest: session-expectations.json: " + err.Error())
		}
	})
	return expectationsMap
}

// expect compares the engine's outcome for key with the recorded one, or records it.
func expect(t *testing.T, key, got string) {
	t.Helper()
	if os.Getenv(UpdateEnv) == "1" {
		if _, ok := expectations(t)[key+"@"+runtime.GOOS]; ok {
			key += "@" + runtime.GOOS
		}
		record(t, key, got)
		return
	}
	if _, ok := expectations(t)[key+"@"+runtime.GOOS]; ok {
		key += "@" + runtime.GOOS
	}
	want, ok := expectations(t)[key]
	if !ok {
		t.Fatalf("no recorded outcome for %s; run with %s=1 to record it:\n%s", key, UpdateEnv, got)
	}
	if got != want {
		t.Fatalf("%s differs from the recorded outcome\n got:\n  %s\n want:\n  %s", key, got, want)
	}
}

func record(t *testing.T, key, got string) {
	t.Helper()
	recordMu.Lock()
	defer recordMu.Unlock()
	_, file, _, ok := runtime.Caller(0)
	if !ok {
		t.Fatal("cannot locate session-expectations.json")
	}
	path := filepath.Join(filepath.Dir(file), "session-expectations.json")
	all := map[string]string{}
	if data, err := os.ReadFile(path); err == nil && len(data) > 0 {
		if err := json.Unmarshal(data, &all); err != nil {
			t.Fatal(err)
		}
	}
	all[key] = got
	keys := make([]string, 0, len(all))
	for k := range all {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	data, err := json.MarshalIndent(all, "", "  ")
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(path, append(data, '\n'), 0o644); err != nil {
		t.Fatal(err)
	}
}
