package app

import (
	"bytes"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"

	"github.com/webong/ext/src/ctx/internal/config"
)

func TestProjectFileFlag(t *testing.T) {
	for _, test := range []struct {
		args []string
		name string
		rest []string
		bad  bool
	}{
		{args: []string{"docker", "x"}, rest: []string{"docker", "x"}},
		{args: []string{"--file", "context.toml", "docker", "x"}, name: "context.toml", rest: []string{"docker", "x"}},
		{args: []string{"--file=context.toml"}, name: "context.toml", rest: []string{}},
		// After the selection, --file is the adapter's option, not ctx's.
		{args: []string{"postgres", "svc", "--file", "x"}, rest: []string{"postgres", "svc", "--file", "x"}},
		{args: []string{"--file"}, bad: true},
		{args: []string{"--file="}, bad: true},
	} {
		name, rest, err := projectFileFlag(test.args)
		if test.bad != (err != nil) || name != test.name || (!test.bad && strings.Join(rest, " ") != strings.Join(test.rest, " ")) {
			t.Fatalf("%v: %q %v %v", test.args, name, rest, err)
		}
	}
}

func TestFileWritesAnotherProjectFileForOneCommand(t *testing.T) {
	project := kindFixtureHome(t)
	t.Setenv(config.ProjectFileEnv, "")
	if err := exec.Command("git", "init", "-q", project).Run(); err != nil {
		t.Skip("git is not available")
	}

	if code, _, errOut := runDefault(t, "jvm", "graal", "--file", "context.toml"); code != 0 || !strings.Contains(errOut, "ctx looks for ctx.toml") {
		t.Fatalf("--file set = %d %q", code, errOut)
	}
	data, err := os.ReadFile(filepath.Join(project, "context.toml"))
	if err != nil || !strings.Contains(string(data), `prefer_jvm = "graal"`) {
		t.Fatalf("context.toml = %q, %v", data, err)
	}
	if _, err := os.Stat(filepath.Join(project, "ctx.toml")); !os.IsNotExist(err) {
		t.Fatalf("--file must not write ctx.toml: %v", err)
	}
	exclude, _ := os.ReadFile(filepath.Join(project, ".git", "info", "exclude"))
	if !strings.Contains(string(exclude), "\ncontext.toml\n") {
		t.Fatalf("exclude = %q", exclude)
	}
	// Lookup still reads ctx.toml, until the developer names context.toml.
	resolver, _ := newResolver()
	if got, _ := resolver.ResolveKind("jvm"); got.Value != "" {
		t.Fatalf("--file is for one command only: %+v", got)
	}
	t.Setenv(config.ProjectFileEnv, "context.toml")
	resolver, _ = newResolver()
	if got, _ := resolver.ResolveKind("jvm"); got.Value != "graal" {
		t.Fatalf("CTX_FILE=context.toml = %+v", got)
	}
	// Writing the configured name says nothing.
	if code, _, errOut := runDefault(t, "jvm", "jvm"); code != 0 || errOut != "" {
		t.Fatalf("set = %d %q", code, errOut)
	}
	for _, bad := range [][]string{{"jvm", "graal", "--file", "../x.toml"}, {"jvm", "graal", "--file"}, {"jvm", "graal", "--global", "--file", "x.toml"}} {
		if code, _, _ := runDefault(t, bad...); code == 0 {
			t.Fatalf("%v must fail", bad)
		}
	}
}

func TestClearKeepsTheProjectEnvAndRunGetsIt(t *testing.T) {
	project := kindFixtureHome(t)
	t.Setenv(config.ProjectFileEnv, "")
	t.Setenv("CTX_TEST_DEVELOPER_DIR", "")
	path := filepath.Join(project, "ctx.toml")
	if err := os.WriteFile(path, []byte("prefer_jvm = \"graal\"\n\n[env]\nCTX_TEST_DEVELOPER_DIR = \"/Applications/Xcode.app/Contents/Developer\"\n"), 0o600); err != nil {
		t.Fatal(err)
	}
	resolver, err := newResolver()
	if err != nil {
		t.Fatal(err)
	}
	values, err := profileEnvironment(resolver)
	if err != nil || values["CTX_TEST_DEVELOPER_DIR"] != "/Applications/Xcode.app/Contents/Developer" {
		t.Fatalf("environment = %#v, %v", values, err)
	}
	t.Setenv("CTX_TEST_DEVELOPER_DIR", "/Library/Developer/CommandLineTools")
	if values, _ := profileEnvironment(resolver); values["CTX_TEST_DEVELOPER_DIR"] != "" {
		t.Fatalf("a variable the caller set must stay: %#v", values)
	}
	var out, errOut bytes.Buffer
	if code := clearContext(resolver, nil, &out, &errOut); code != 0 {
		t.Fatalf("clear = %d %q", code, errOut.String())
	}
	top, _ := config.ReadFlat(path)
	env, _ := config.ReadEnv(path)
	if len(top) != 0 || env["CTX_TEST_DEVELOPER_DIR"] == "" {
		t.Fatalf("clear removes selections only: %#v %#v", top, env)
	}
}
