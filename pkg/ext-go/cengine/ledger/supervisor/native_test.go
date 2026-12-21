package supervisor

import (
	"context"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	ledger "github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
)

func TestNativeSupervisorChild(t *testing.T) {
	if os.Getenv("EXT_SUPERVISOR_FIXTURE") != "1" {
		return
	}
	if os.Getenv("EXT_SUPERVISOR_OUTLIVE_LOG") == "1" {
		fmt.Println("outlive-hello")
	}
	time.Sleep(30 * time.Second)
	os.Exit(0)
}
func TestNativeSupervisor(t *testing.T) {
	path := os.Getenv("EXT_LEDGER_LIBRARY")
	if path == "" {
		t.Skip("requires EXT_LEDGER_LIBRARY")
	}
	n, err := library.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	l, err := ledger.Bind(n)
	if err != nil {
		t.Fatal(err)
	}
	s, err := l.OpenStore(context.Background(), "memory", "", ledger.Options{})
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	sup, err := OpenNative(ctx, s, NativeOptions{RuntimeID: "native-test"})
	if err != nil {
		t.Fatal(err)
	}
	defer sup.Close()
	if ledger.Code(s.Close()) != "busy" {
		t.Fatal("store closed while supervisor alive")
	}
	executable, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	instance, err := sup.Start(ctx, NativeSpec{Artifact: Artifact{ID: "fixture", Revision: "1"}, Command: executable, Args: []string{"-test.run=^TestNativeSupervisorChild$"}, Environment: map[string]string{"EXT_SUPERVISOR_FIXTURE": "1"}, AwaitReadiness: true}, nil)
	if err != nil {
		t.Fatal(err)
	}
	instance, err = sup.Await(ctx, instance.ID, StateRunning)
	if err != nil {
		t.Fatal(err)
	}
	if instance.PID <= 0 {
		t.Fatalf("no child: %+v", instance)
	}
	if err := sup.Ready(ctx, instance.ID, instance.PID, true); err != nil {
		t.Fatal(err)
	}
	if _, err := sup.Await(ctx, instance.ID, StateReady); err != nil {
		t.Fatal(err)
	}
	if healthy, err := sup.Health(ctx, instance.ID, true); err != nil || !healthy {
		t.Fatalf("health %v %v", healthy, err)
	}
	canceled, stop := context.WithCancel(context.Background())
	stop()
	if _, err := sup.Await(canceled, instance.ID, StateStopped); !errors.Is(err, context.Canceled) {
		t.Fatalf("cancellation: %v", err)
	}
	if err := sup.Stop(ctx, instance.ID); err != nil {
		t.Fatal(err)
	}
	if _, err := sup.Await(ctx, instance.ID, StateStopped); err != nil {
		t.Fatal(err)
	}
	if err := sup.Close(); err != nil {
		t.Fatal(err)
	}
	if _, err := sup.Instances(ctx); !errors.Is(err, ledger.ErrClosed) {
		t.Fatalf("closed: %v", err)
	}
	if err := s.Close(); err != nil {
		t.Fatal(err)
	}
}

func TestNativeSupervisorOutliveAndAdopt(t *testing.T) {
	path := os.Getenv("EXT_LEDGER_LIBRARY")
	if path == "" {
		t.Skip("requires EXT_LEDGER_LIBRARY")
	}
	n, err := library.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	l, err := ledger.Bind(n)
	if err != nil {
		t.Fatal(err)
	}
	storeDir := filepath.Join(t.TempDir(), "ledger")
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	s1, err := l.OpenStore(ctx, "file", storeDir, ledger.Options{})
	if err != nil {
		t.Fatal(err)
	}
	opts := NativeOptions{RuntimeID: "go-adopt", OrphanPolicy: "adopt", Outlive: true, LeaseMilliseconds: 200}
	sup1, err := OpenNative(ctx, s1, opts)
	if err != nil {
		s1.Close()
		t.Fatal(err)
	}
	executable, err := os.Executable()
	if err != nil {
		sup1.Close()
		s1.Close()
		t.Fatal(err)
	}
	started, err := sup1.Start(ctx, NativeSpec{
		Artifact:  Artifact{ID: "adopt-go", Revision: "1"},
		Command:   executable,
		Args:      []string{"-test.run=^TestNativeSupervisorChild$"},
		Environment: map[string]string{"EXT_SUPERVISOR_FIXTURE": "1", "EXT_SUPERVISOR_OUTLIVE_LOG": "1"},
		Endpoints: []Endpoint{{ID: "ep-go", Address: "unix:///tmp/go-adopt.sock", Transport: "unix"}},
	}, nil)
	if err != nil {
		sup1.Close()
		s1.Close()
		t.Fatal(err)
	}
	ready, err := sup1.Await(ctx, started.ID, StateReady)
	if err != nil {
		sup1.Stop(ctx, started.ID)
		sup1.Close()
		s1.Close()
		t.Fatal(err)
	}
	// Close with Outlive=true detaches without ending the worker.
	if err := sup1.Close(); err != nil {
		t.Fatal(err)
	}
	if err := s1.Close(); err != nil {
		t.Fatal(err)
	}
	s2, err := l.OpenStore(ctx, "file", storeDir, ledger.Options{})
	if err != nil {
		t.Fatal(err)
	}
	defer s2.Close()
	sup2, err := OpenNative(ctx, s2, opts)
	if err != nil {
		t.Fatal(err)
	}
	defer sup2.Close()
	adopted, err := sup2.Instance(ctx, started.ID)
	if err != nil {
		t.Fatalf("adopted instance missing: %v", err)
	}
	if adopted.PID != ready.PID || adopted.State != StateReady || len(adopted.Endpoints) != 1 {
		t.Fatalf("adopted mismatch: got %+v want pid=%d state=ready", adopted, ready.PID)
	}
	deadline := time.Now().Add(3 * time.Second)
	for {
		logs, err := sup2.Logs(ctx, started.ID)
		if err != nil {
			t.Fatal(err)
		}
		if strings.Contains(logs, "outlive-hello") {
			break
		}
		if time.Now().After(deadline) {
			t.Fatalf("expected outlive-hello in adopted logs, got %q", logs)
		}
		time.Sleep(20 * time.Millisecond)
	}
	if err := sup2.Stop(ctx, started.ID); err != nil {
		t.Fatal(err)
	}
	if _, err := sup2.Await(ctx, started.ID, StateStopped); err != nil {
		t.Fatal(err)
	}
}
