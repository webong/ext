package arch_test

import (
	"path/filepath"
	"testing"
)

// The SDK ships the resource module's sources rather than a separately edited copy.
func TestWebKitSDKSourceOwnership(t *testing.T) {
	root := repoRoot(t)
	got, err := filepath.EvalSymlinks(filepath.Join(root, "pkg", "ext-darwin", "Sources", "ExtWebKit"))
	if err != nil {
		t.Fatal(err)
	}
	want := filepath.Join(root, "pkg", "ext-darwin", "web", "Sources", "ExtWebKit")
	if got != want {
		t.Fatalf("ExtWebKit source = %s, want %s", got, want)
	}
}

func TestClipboardSDKSourceOwnership(t *testing.T) {
	root := repoRoot(t)
	got, err := filepath.EvalSymlinks(filepath.Join(root, "pkg", "ext-darwin", "Sources", "ExtClipboard"))
	if err != nil {
		t.Fatal(err)
	}
	want := filepath.Join(root, "pkg", "ext-darwin", "act", "clipboard", "Sources", "ExtClipboard")
	if got != want {
		t.Fatalf("ExtClipboard source = %s, want %s", got, want)
	}
}

func TestSystemSDKSourceOwnership(t *testing.T) {
	root := repoRoot(t)
	got, err := filepath.EvalSymlinks(filepath.Join(root, "pkg", "ext-darwin", "Sources", "ExtSurface"))
	if err != nil {
		t.Fatal(err)
	}
	want := filepath.Join(root, "pkg", "ext-darwin", "act", "capture", "surface", "Sources", "ExtSurface")
	if got != want {
		t.Fatalf("ExtSurface source = %s, want %s", got, want)
	}
}

func TestNetworkSDKSourceOwnership(t *testing.T) {
	root := repoRoot(t)
	got, err := filepath.EvalSymlinks(filepath.Join(root, "pkg", "ext-darwin", "Sources", "ExtNetwork"))
	if err != nil {
		t.Fatal(err)
	}
	want := filepath.Join(root, "pkg", "ext-darwin", "net", "Sources", "ExtNetwork")
	if got != want {
		t.Fatalf("ExtNetwork source = %s, want %s", got, want)
	}
}

func TestHostSDKSourceOwnership(t *testing.T) {
	root := repoRoot(t)
	got, err := filepath.EvalSymlinks(filepath.Join(root, "pkg", "ext-darwin", "Sources", "ExtHostResources"))
	if err != nil {
		t.Fatal(err)
	}
	want := filepath.Join(root, "pkg", "ext-darwin", "Sources", "ExtHostResources")
	if got != want {
		t.Fatalf("ExtHostResources source = %s, want %s", got, want)
	}
}

func TestShareSDKSourceOwnership(t *testing.T) {
	root := repoRoot(t)
	got, err := filepath.EvalSymlinks(filepath.Join(root, "pkg", "ext-darwin", "Sources", "ExtShare"))
	if err != nil {
		t.Fatal(err)
	}
	want := filepath.Join(root, "pkg", "ext-darwin", "act", "share", "Sources", "ExtShare")
	if got != want {
		t.Fatalf("ExtShare source = %s, want %s", got, want)
	}
}

func TestAudioSDKSourceOwnership(t *testing.T) {
	root := repoRoot(t)
	got, err := filepath.EvalSymlinks(filepath.Join(root, "pkg", "ext-darwin", "Sources", "ExtAudio"))
	if err != nil {
		t.Fatal(err)
	}
	want := filepath.Join(root, "pkg", "ext-darwin", "act", "capture", "audio", "Sources", "ExtAudio")
	if got != want {
		t.Fatalf("ExtAudio source = %s, want %s", got, want)
	}
}
