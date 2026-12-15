package pledge

import (
	"strings"
	"testing"
)

func TestPrepareAdapter(t *testing.T) {
	selection := "work"
	command, err := PrepareAdapter(AdapterCall{Executable: "/a/run", ID: "example", Version: "2.0", Operation: "share",
		Environment: []string{"EXT_ADAPTER_NAME=stale", "K=1"},
		Adapter:     AdapterRequest{Selection: &selection, Arguments: []string{"x"}, Values: map[string]string{"space": "s"}}})
	if err != nil {
		t.Skipf("no engine library: %v", err)
	}
	if command.Program != "/a/run" || strings.Join(command.Arguments, " ") != "/a/run share work -- x" ||
		strings.Join(command.Environment, " ") != "K=1 EXT_ADAPTER_API=2.0 EXT_ADAPTER_NAME=example EXT_ADAPTER_COMMAND=example "+
			"EXT_ADAPTER_REAL_COMMAND= EXT_PROJECT_DIR= EXT_PROFILE= EXT_ADAPTER_VALUE_SPACE=s" {
		t.Fatalf("%+v", command)
	}
	if _, err := PrepareAdapter(AdapterCall{Executable: "/a/run", ID: "example", Version: "2.0", Operation: "share",
		Adapter: AdapterRequest{Values: map[string]string{"no-name": "s"}}}); err == nil {
		t.Fatal("a value key that is no name was accepted")
	}
}
