package entry

import (
	"bytes"
	"testing"
)

func TestMainIsTheCommand(t *testing.T) {
	t.Setenv("EXT_COMMAND_ADDR", "")
	t.Setenv("EXT_COMMAND_TOKEN", "")
	var out, errOut bytes.Buffer
	if code := Main(nil, &out, &errOut); code == 0 {
		t.Fatal("cto with no command exited 0")
	}
	if !bytes.Contains(errOut.Bytes(), []byte("usage: cto exec|check")) {
		t.Fatalf("usage not written: %q", errOut.String())
	}
}

func TestHostedNeedsAConnection(t *testing.T) {
	t.Setenv("EXT_COMMAND_ADDR", "127.0.0.1:1")
	t.Setenv("EXT_COMMAND_TOKEN", "")
	var out, errOut bytes.Buffer
	if code := Main(nil, &out, &errOut); code != 1 {
		t.Fatalf("a guest without a token exited %d, want 1", code)
	}
}
