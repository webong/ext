//go:build !windows

package client

import (
	"context"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestGetDeclaredUsesHostProtocol(t *testing.T) {
	t.Setenv("EXT_PRODUCT_PREFIX", "")
	root := t.TempDir()
	host := filepath.Join(root, "ctx")
	script := "#!/bin/sh\n" +
		"[ \"$1\" = credential ] && [ \"$2\" = get ] && " +
		"[ \"$3\" = 'fixture:service=ctx&account=work' ] && [ \"$4\" = --stdout ] || exit 2\n" +
		"printf 'synthetic-secret'\n"
	if err := os.WriteFile(host, []byte(script), 0o700); err != nil {
		t.Fatal(err)
	}
	t.Setenv("EXT_EXECUTABLE", host)
	t.Setenv("EXT_DEPENDENCY_CREDENTIAL", "fixture")
	value, err := GetDeclared(context.Background(), "credential", "service=ctx&account=work")
	if err != nil || string(value) != "synthetic-secret" {
		t.Fatalf("credential=%q err=%v", value, err)
	}
	t.Setenv("EXT_DEPENDENCY_CREDENTIAL", "")
	if _, err := GetDeclared(context.Background(), "credential", "service=ctx&account=work"); err == nil || !strings.Contains(err.Error(), "not declared") {
		t.Fatalf("missing dependency: %v", err)
	}
}

// EXT_PRODUCT_PREFIX was how a nested call reached ctx through ext; ctx is no ext command now, so
// the client runs EXT_EXECUTABLE with the credential arguments alone, whatever the environment says.
func TestGetDeclaredIgnoresAProductPrefix(t *testing.T) {
	host := filepath.Join(t.TempDir(), "ctx")
	script := `#!/bin/sh
[ "$#" = 4 ] && [ "$1" = credential ] && [ "$2" = get ] && [ "$3" = fixture:alpha ] && [ "$4" = --stdout ] || exit 2
printf synthetic-secret
`
	if err := os.WriteFile(host, []byte(script), 0700); err != nil {
		t.Fatal(err)
	}
	t.Setenv("EXT_EXECUTABLE", host)
	t.Setenv("EXT_PRODUCT_PREFIX", "ctx")
	t.Setenv("EXT_DEPENDENCY_CREDENTIAL", "fixture")
	value, err := GetDeclared(context.Background(), "credential", "alpha")
	if err != nil || string(value) != "synthetic-secret" {
		t.Fatalf("call: %q %v", value, err)
	}
}
