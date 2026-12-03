package main

import (
	"bytes"
	"context"
	"encoding/json"
	"os"
	"path/filepath"
	"runtime"
	"testing"
)

func TestEmbeddedHostKeepsAnInventory(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("the installers are POSIX shell scripts")
	}
	path := os.Getenv("EXT_LEDGER_LIBRARY")
	if path == "" {
		t.Skip("requires EXT_LEDGER_LIBRARY")
	}
	dir := t.TempDir()
	write := func(name, body string) string {
		file := filepath.Join(dir, name)
		if err := os.WriteFile(file, []byte("#!/bin/sh\n"+body), 0o700); err != nil {
			t.Fatal(err)
		}
		return file
	}
	brew := write("brew-inventory", `cat <<'JSON'
{"version":1,"scopes":[{"id":"prefix","kind":"system","coverage":{"state":"complete"},"observed_at":"2026-12-03T10:00:00Z"}],
 "installations":[{"id":"formula/postgresql@16","scope":"prefix","kind":"formula","package":"postgresql@16","version":"16.4"}]}
JSON
`)
	docker := write("docker-inventory", `cat <<'JSON'
{"version":1,"scopes":[{"id":"default","kind":"environment","coverage":{"state":"complete"},"observed_at":"2026-12-03T10:00:00Z"}],
 "installations":[{"id":"image/sha256:4a1f0c","scope":"default","kind":"image","package":"postgres","version":"sha256:4a1f0c"}],
 "instances":[{"id":"container/db","scope":"default","kind":"container","installation":"image/sha256:4a1f0c","state":"running"}]}
JSON
`)
	broken := write("broken-inventory", "exit 2\n")
	var out bytes.Buffer
	if err := run(context.Background(), path, []string{"homebrew=" + brew, "docker=" + docker, "pip=" + broken}, &out); err != nil {
		t.Fatal(err)
	}
	var document struct {
		Installers []struct {
			Installer string `json:"installer"`
			LastRun   struct {
				Status string `json:"status"`
				Code   string `json:"code"`
			} `json:"last_run"`
			Scopes []struct {
				Installations []struct {
					Package string `json:"package"`
				} `json:"installations"`
				Instances []struct {
					ID string `json:"id"`
				} `json:"instances"`
			} `json:"scopes"`
		} `json:"installers"`
	}
	if err := json.Unmarshal(out.Bytes(), &document); err != nil {
		t.Fatalf("%v: %s", err, out.String())
	}
	got := map[string]string{}
	for _, installer := range document.Installers {
		got[installer.Installer] = installer.LastRun.Status + "/" + installer.LastRun.Code
	}
	want := map[string]string{"docker": "ok/", "homebrew": "ok/", "pip": "failed/io"}
	if len(got) != 3 || got["docker"] != want["docker"] || got["homebrew"] != want["homebrew"] || got["pip"] != want["pip"] {
		t.Fatalf("runs %v, want %v", got, want)
	}
	// Postgres from Homebrew and the Postgres image stay two records under two installers.
	if p := document.Installers[0].Scopes[0]; len(p.Installations) != 1 || p.Installations[0].Package != "postgres" || len(p.Instances) != 1 {
		t.Fatalf("docker: %s", out.String())
	}
	if p := document.Installers[1].Scopes[0]; len(p.Installations) != 1 || p.Installations[0].Package != "postgresql@16" {
		t.Fatalf("homebrew: %s", out.String())
	}
}
