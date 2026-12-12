package app

import (
	"bytes"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
)

func TestClipboardCommandExplainsMissingGuest(t *testing.T) {
	if runtime.GOOS == "windows" || runtime.GOOS == "darwin" {
		t.Skip("desktop clipboard access uses an installed native Ext guest")
	}
	var stdout, stderr bytes.Buffer
	if code := clipboardCommand([]string{"generation"}, &stdout, &stderr); code != 1 {
		t.Fatalf("generation = %d: %s", code, stderr.String())
	}
	if !strings.Contains(stderr.String(), "no clipboard resource guest") {
		t.Fatalf("stderr = %q", stderr.String())
	}
}

func TestClipboardGuestIDUsesOnlySupportedDesktopPlatforms(t *testing.T) {
	for goos, want := range map[string]string{
		"darwin":  "system.clipboard.macos",
		"windows": "system.clipboard.windows",
		"linux":   "",
		"android": "",
	} {
		if got := clipboardGuestID(goos); got != want {
			t.Errorf("clipboardGuestID(%q) = %q, want %q", goos, got, want)
		}
	}
}

func TestReadBoundedRejectsOversizedFile(t *testing.T) {
	root := t.TempDir()
	small := filepath.Join(root, "small")
	if err := os.WriteFile(small, []byte("value"), 0o600); err != nil {
		t.Fatal(err)
	}
	data, err := readBounded(small, 16)
	if err != nil || string(data) != "value" {
		t.Fatalf("bounded read = %q, %v", data, err)
	}
	large := filepath.Join(root, "large")
	if err := os.WriteFile(large, []byte("too large"), 0o600); err != nil {
		t.Fatal(err)
	}
	if _, err = readBounded(large, 4); err == nil {
		t.Fatal("oversized clipboard file was accepted")
	}
	if _, err = readBounded(filepath.Join(root, "missing"), 4); err == nil {
		t.Fatal("missing clipboard file was accepted")
	}
}
