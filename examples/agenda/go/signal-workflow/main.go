package main

import (
	"context"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"os"
	"path/filepath"

	"github.com/webong/ext/pkg/ext-go/cengine/agenda"
	"github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
)

const namespace = "ext.workflow"

const startEvent = `{
	"kind":"start", "id":"start", "run_id":"demo",
	"definition":{
		"id":"approval", "version":"1",
		"steps":[{"id":"approve", "kind":"wait", "signal":"approve"}]
	}
}`

const approvalSignal = `{
	"kind":"signal", "id":"approval-received", "run_id":"demo",
	"work_id":"work/demo/approve", "signal":"approve", "outcome":"succeeded"
}`

func main() {
	agendaPath := flag.String("agenda-library", "", "path to the Agenda shared library")
	ledgerPath := flag.String("ledger-library", "", "path to the Ledger shared library")
	flag.Parse()
	if *agendaPath == "" || *ledgerPath == "" || flag.NArg() != 0 {
		flag.Usage()
		os.Exit(2)
	}
	if err := run(context.Background(), *agendaPath, *ledgerPath); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

func run(ctx context.Context, agendaPath, ledgerPath string) (err error) {
	evaluator, err := agenda.Open(agendaPath)
	if err != nil {
		return fmt.Errorf("open Agenda library: %w", err)
	}
	native, err := library.Open(ledgerPath)
	if err != nil {
		return fmt.Errorf("open Ledger library: %w", err)
	}
	stores, err := ledger.Bind(native)
	if err != nil {
		return fmt.Errorf("bind Ledger: %w", err)
	}

	root, err := os.MkdirTemp("", "signal-workflow-")
	if err != nil {
		return err
	}
	defer func() { err = errors.Join(err, os.RemoveAll(root)) }()
	graphPath := filepath.Join(root, "graph")
	if err := startWorkflow(ctx, stores, graphPath, evaluator); err != nil {
		return fmt.Errorf("start workflow: %w", err)
	}

	// Reopen the same graph after the store that started the run has closed.
	store, err := stores.OpenStore(ctx, "file", graphPath, ledger.Options{})
	if err != nil {
		return fmt.Errorf("reopen graph store: %w", err)
	}
	defer func() { err = errors.Join(err, store.Close()) }()
	waiting, err := store.GetVertex(ctx, namespace, "work/demo/approve")
	if err != nil {
		return err
	}
	if state := waiting.Attributes["state"]; state != "waiting" {
		return fmt.Errorf("expected a waiting approval after reopen, got %v", state)
	}
	if err := applyEvent(ctx, store, evaluator, json.RawMessage(approvalSignal)); err != nil {
		return fmt.Errorf("deliver approval: %w", err)
	}
	runVertex, err := store.GetVertex(ctx, namespace, "run/demo")
	if err != nil {
		return err
	}
	if state := runVertex.Attributes["state"]; state != "completed" {
		return fmt.Errorf("expected a completed run, got %v", state)
	}

	snapshot, err := store.Snapshot(ctx, namespace)
	if err != nil {
		return err
	}
	replay, err := transition(evaluator, snapshot, json.RawMessage(approvalSignal))
	if err != nil {
		return fmt.Errorf("replay approval: %w", err)
	}
	if string(replay.Transaction) != "null" {
		return errors.New("replayed signal returned a transaction")
	}
	fmt.Printf("Workflow completed after reopening the file store. Signal replay acknowledged at revision %d.\n", snapshot.Revision)
	return nil
}

func startWorkflow(ctx context.Context, stores *ledger.Library, graphPath string, evaluator *agenda.Library) (err error) {
	store, err := stores.OpenStore(ctx, "file", graphPath, ledger.Options{})
	if err != nil {
		return err
	}
	defer func() { err = errors.Join(err, store.Close()) }()

	schemaJSON, err := evaluator.Schema()
	if err != nil {
		return err
	}
	var schema ledger.Schema
	if err := json.Unmarshal(schemaJSON, &schema); err != nil {
		return err
	}
	if err := store.Register(ctx, schema); err != nil {
		return err
	}
	return applyEvent(ctx, store, evaluator, json.RawMessage(startEvent))
}

func applyEvent(ctx context.Context, store *ledger.NativeStore, evaluator *agenda.Library, event json.RawMessage) error {
	snapshot, err := store.Snapshot(ctx, namespace)
	if err != nil {
		return err
	}
	proposal, err := transition(evaluator, snapshot, event)
	if err != nil {
		return err
	}

	// The application commits the transaction Agenda proposed for this snapshot.
	var tx ledger.Transaction
	if err := json.Unmarshal(proposal.Transaction, &tx); err != nil {
		return err
	}
	commit, err := store.Apply(ctx, tx)
	if err != nil {
		return err
	}
	if commit.Replayed || commit.Revision != snapshot.Revision+1 {
		return fmt.Errorf("expected a new commit at revision %d, got %+v", snapshot.Revision+1, commit)
	}
	return nil
}

func transition(evaluator *agenda.Library, snapshot ledger.Snapshot, event json.RawMessage) (agenda.TransitionResult, error) {
	snapshotJSON, err := json.Marshal(snapshot)
	if err != nil {
		return agenda.TransitionResult{}, err
	}
	return evaluator.Transition(snapshotJSON, event)
}
