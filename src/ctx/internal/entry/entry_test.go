package entry

import (
	"bytes"
	"testing"
)

func TestMainIsTheCommand(t *testing.T) {
	t.Setenv("EXT_COMMAND_ADDR", "")
	t.Setenv("EXT_COMMAND_TOKEN", "")
	var out, errOut bytes.Buffer
	if code := Main([]string{"--version"}, &out, &errOut); code != 0 {
		t.Fatalf("exit code %d, stderr %q", code, errOut.String())
	}
	if out.Len() == 0 {
		t.Fatal("--version wrote nothing to stdout")
	}
}

func TestHostedNeedsAConnection(t *testing.T) {
	t.Setenv("EXT_COMMAND_ADDR", "127.0.0.1:1")
	t.Setenv("EXT_COMMAND_TOKEN", "")
	var out, errOut bytes.Buffer
	if code := Main([]string{"--version"}, &out, &errOut); code != 1 {
		t.Fatalf("a guest without a token exited %d, want 1", code)
	}
	if out.Len() != 0 {
		t.Fatalf("a guest wrote to stdout: %q", out.String())
	}
}
