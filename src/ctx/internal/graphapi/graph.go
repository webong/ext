// Package graphapi supplies CTX's storage and library-location policy. All live
// graph operations use the ext-go binding to the C ledger.
package graphapi

import (
	"context"
	"os"
	"path/filepath"

	model "github.com/webong/ext/pkg/ext-go/cengine/ledger"
)

type Graph struct{ *model.Graph }
type HostSnapshot = model.HostSnapshot
type HostCandidates = model.HostCandidates
type WebviewValidator = model.WebviewValidator
type HostRequirementError = model.HostRequirementError

const Namespace = model.Namespace
const Directory = "ledger"

type AdapterObservation = model.AdapterObservation
type AliasObservation = model.AliasObservation
type InstallerObservation = model.InstallerObservation
type ContextObservation = model.ContextObservation
type ResourceObservation = model.ResourceObservation
type RelationObservation = model.RelationObservation
type ContextCandidate = model.ContextCandidate
type Contexts = model.Contexts
type HostInventory = model.HostInventory
type OperationRequirements = model.OperationRequirements
type ShellRequirement = model.ShellRequirement
type FilesystemRequirement = model.FilesystemRequirement
type WebviewRequirement = model.WebviewRequirement
type PreparedHost = model.PreparedHost

var SafeOrigin = model.SafeOrigin

// Library binds the C ledger through the driver EXT_ENGINE names or the best this program holds
// (cengine/ledger.Default): EXT_LEDGER_LIBRARY, a copy the program carries, or ext-lib beside the
// executable for purego.
func Library() (*model.Library, error) { return model.Default() }
func Open(home string) (*Graph, error) {
	lib, err := Library()
	if err != nil {
		return nil, err
	}
	path := os.Getenv("EXT_LEDGER_PATH")
	if path == "" {
		path = filepath.Join(home, Directory)
	}
	store, err := lib.OpenStore(context.Background(), "file", path, model.Options{})
	if err != nil {
		return nil, err
	}
	g, err := model.NewGraph(context.Background(), store)
	if err != nil {
		store.Close()
	}
	if err != nil {
		return nil, err
	}
	return &Graph{Graph: g}, nil
}
func NewMemory() (*Graph, error) {
	lib, err := Library()
	if err != nil {
		return nil, err
	}
	s, err := lib.OpenStore(context.Background(), "memory", "", model.Options{})
	if err != nil {
		return nil, err
	}
	g, err := model.NewGraph(context.Background(), s)
	if err != nil {
		s.Close()
	}
	if err != nil {
		return nil, err
	}
	return &Graph{Graph: g}, nil
}
