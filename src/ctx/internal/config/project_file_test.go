package config

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestProjectFileName(t *testing.T) {
	t.Setenv(ProjectFileEnv, "")
	if name, err := ProjectFileName(emptyFile()); err != nil || name != "ctx.toml" {
		t.Fatalf("default = %q, %v", name, err)
	}
	configured := emptyFile()
	configured.Defaults["file"] = "context.toml"
	if name, err := ProjectFileName(configured); err != nil || name != "context.toml" {
		t.Fatalf("config.toml file = %q, %v", name, err)
	}
	t.Setenv(ProjectFileEnv, "mine.toml")
	if name, err := ProjectFileName(configured); err != nil || name != "mine.toml" {
		t.Fatalf("CTX_FILE must win: %q, %v", name, err)
	}
	for _, bad := range []string{".", "..", "dir/ctx.toml", "/abs/ctx.toml", `dir\ctx.toml`} {
		t.Setenv(ProjectFileEnv, bad)
		if _, err := ProjectFileName(emptyFile()); err == nil {
			t.Fatalf("%q must be refused", bad)
		}
	}
}

func TestResolverReadsTheConfiguredProjectFileOnly(t *testing.T) {
	t.Setenv(ProjectFileEnv, "")
	home := t.TempDir()
	project := filepath.Join(home, "work")
	configPath := filepath.Join(home, ".config", "ctx", "config.toml")
	writeFile(t, filepath.Join(project, ".ctx"), `docker = "old"`+"\n")
	writeFile(t, filepath.Join(project, "context.toml"), `docker = "renamed"`+"\n")

	resolver, err := NewResolver(project, home, configPath)
	if err != nil {
		t.Fatal(err)
	}
	if got, _ := resolver.Resolve("docker"); got.Value != "" {
		t.Fatalf(".ctx is no longer read, and there is no ctx.toml: %+v", got)
	}
	writeFile(t, configPath, `file = "context.toml"`+"\n")
	if resolver, err = NewResolver(project, home, configPath); err != nil {
		t.Fatal(err)
	}
	if got, _ := resolver.Resolve("docker"); got.Value != "renamed" || got.Source != filepath.Join(project, "context.toml") {
		t.Fatalf("configured name = %+v", got)
	}
	writeFile(t, configPath, `file = "../elsewhere.toml"`+"\n")
	if _, err := NewResolver(project, home, configPath); err == nil || !strings.Contains(err.Error(), "plain file name") {
		t.Fatalf("a path in file must be refused: %v", err)
	}
}

func TestProjectFileEnv(t *testing.T) {
	t.Setenv(ProjectFileEnv, "")
	home := t.TempDir()
	project := filepath.Join(home, "work")
	child := filepath.Join(project, "app")
	configPath := filepath.Join(home, ".config", "ctx", "config.toml")
	writeFile(t, configPath, `[profiles."p".env]
SHARED = "profile"
ONLY_PROFILE = "profile"
`)
	writeFile(t, filepath.Join(project, "ctx.toml"), `profile = "p"

[env]
SHARED = "project"
OUTER = "outer"
`)
	writeFile(t, filepath.Join(child, "ctx.toml"), `docker = "local"

[env]
OUTER = "child"
docker = "not a selection"
`)
	resolver, err := NewResolver(child, home, configPath)
	if err != nil {
		t.Fatal(err)
	}
	env, err := resolver.Environment()
	if err != nil {
		t.Fatal(err)
	}
	if env["OUTER"] != "child" || env["SHARED"] != "project" || env["docker"] != "not a selection" || len(env) != 3 {
		t.Fatalf("environment = %#v", env)
	}
	if got, _ := resolver.Resolve("docker"); got.Value != "local" {
		t.Fatalf("an [env] key is not a selection: %+v", got)
	}
	if got, _ := resolver.Resolve("OUTER"); got.Value != "" {
		t.Fatalf("[env] must not resolve as a selection: %+v", got)
	}
}

func TestEditsKeepTheEnvSection(t *testing.T) {
	path := filepath.Join(t.TempDir(), "ctx.toml")
	writeFile(t, path, `docker = "a"

[env]
docker = "keep"
`)
	if err := SetFlat(path, "podman", "b"); err != nil {
		t.Fatal(err)
	}
	if err := RemoveFlat(path, "docker"); err != nil {
		t.Fatal(err)
	}
	top, _ := ReadFlat(path)
	env, _ := ReadEnv(path)
	if top["podman"] != "b" || top["docker"] != "" || env["docker"] != "keep" {
		t.Fatalf("top %#v env %#v", top, env)
	}
	if err := ClearFlat(path); err != nil {
		t.Fatal(err)
	}
	top, _ = ReadFlat(path)
	env, _ = ReadEnv(path)
	if len(top) != 0 || env["docker"] != "keep" {
		t.Fatalf("clear must keep [env]: top %#v env %#v", top, env)
	}
	writeFile(t, path, `docker = "a"`+"\n")
	if err := ClearFlat(path); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(path); !os.IsNotExist(err) {
		t.Fatalf("a file with nothing left must go: %v", err)
	}
}

func TestProjectMarkersAndRoot(t *testing.T) {
	t.Setenv(ProjectFileEnv, "")
	if markers, err := ProjectMarkers(emptyFile(), "ctx.toml"); err != nil || strings.Join(markers, ",") != "ctx.toml,.git,go.mod,package.json" {
		t.Fatalf("default markers = %v, %v", markers, err)
	}
	configured := emptyFile()
	configured.Defaults["project_markers"] = " Cargo.toml, ,ctx.toml,.hg "
	if markers, err := ProjectMarkers(configured, "ctx.toml"); err != nil || strings.Join(markers, ",") != "ctx.toml,Cargo.toml,.hg" {
		t.Fatalf("configured markers = %v, %v", markers, err)
	}
	configured.Defaults["project_markers"] = ""
	if markers, _ := ProjectMarkers(configured, "context.toml"); strings.Join(markers, ",") != "context.toml" {
		t.Fatalf("an empty list leaves the project file: %v", markers)
	}
	configured.Defaults["project_markers"] = "a/b"
	if _, err := ProjectMarkers(configured, "ctx.toml"); err == nil {
		t.Fatal("a marker with a directory must be refused")
	}

	root := t.TempDir()
	outer := filepath.Join(root, "work")
	app := filepath.Join(outer, "app")
	deep := filepath.Join(app, "src", "pkg")
	writeFile(t, filepath.Join(outer, ".git", "HEAD"), "ref: x\n")
	writeFile(t, filepath.Join(app, "ctx.toml"), "")
	writeFile(t, filepath.Join(deep, "keep"), "")
	configPath := filepath.Join(root, "config.toml")
	resolver, err := NewResolver(deep, root, configPath)
	if err != nil {
		t.Fatal(err)
	}
	if got := resolver.ProjectRoot(deep); got != app {
		t.Fatalf("the project file marks the nearest project: %s", got)
	}
	writeFile(t, configPath, `project_markers = "keep"`+"\n")
	if resolver, err = NewResolver(deep, root, configPath); err != nil {
		t.Fatal(err)
	}
	if got := resolver.ProjectRoot(deep); got != deep {
		t.Fatalf("the user's markers decide: %s", got)
	}
	bare := filepath.Join(root, "bare")
	writeFile(t, filepath.Join(bare, "x"), "")
	writeFile(t, configPath, `project_markers = ""`+"\n")
	resolver, _ = NewResolver(bare, filepath.Join(root, "elsewhere"), configPath)
	if got := resolver.ProjectRoot(bare); got != bare {
		t.Fatalf("without a marker the project is the folder itself: %s", got)
	}
}
