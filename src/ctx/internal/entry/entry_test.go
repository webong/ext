package entry

import (
	"bytes"
	"testing"
)

func TestMainIsTheCommand(t *testing.T) {
	var out, errOut bytes.Buffer
	if code := Main([]string{"--version"}, &out, &errOut); code != 0 {
		t.Fatalf("exit code %d, stderr %q", code, errOut.String())
	}
	if out.Len() == 0 {
		t.Fatal("--version wrote nothing to stdout")
	}
}

// ext's command socket means nothing to ctx: it is a program, never a package ext starts.
func TestTheCommandSocketIsNotAMode(t *testing.T) {
	t.Setenv("EXT_COMMAND_ADDR", "127.0.0.1:1")
	t.Setenv("EXT_COMMAND_TOKEN", "")
	var out, errOut bytes.Buffer
	if code := Main([]string{"--version"}, &out, &errOut); code != 0 || out.Len() == 0 {
		t.Fatalf("exit code %d, stdout %q, stderr %q", code, out.String(), errOut.String())
	}
}
