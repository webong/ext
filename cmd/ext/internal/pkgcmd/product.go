package pkgcmd

import (
	"encoding/json"
	"fmt"

	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
)

// AdmissionContract is CTO's cto.admission/v1, through which CTN runs an
// evaluator under admission (docs/adr-sandboxing.md, section 9). ext names it only
// to declare the products' packages; it routes calls by the packages' plan.
var AdmissionContract = plugin.Contract{
	ContractRef: plugin.ContractRef{Name: "cto.admission", Version: "v1"},
	Operations:  []plugin.Operation{{Name: "run"}},
}

// ProductManifest returns the manifest of a first-party product package (ctx, ctn
// or cto) whose executable is at executable. Each product's guest declares the same
// descriptor, which the session handshake checks.
func ProductManifest(product, version, executable string) (packagekit.Manifest, error) {
	contracts := []plugin.Contract{RunContract}
	commands := []Declared{{Name: product, Transport: "socket"}}
	switch product {
	case "ctx", "ctn":
	case "cto":
		contracts = append(contracts, AdmissionContract)
		commands[0].FDFlags = []string{"--launch-fd", "--status-fd"}
		commands = append(commands, Declared{Name: "sandbox", Transport: "socket", FDFlags: []string{"--launch-fd", "--status-fd"}})
	default:
		return packagekit.Manifest{}, fmt.Errorf("unknown first-party product %q", product)
	}
	m, err := packagekit.ExecutableManifest("ext/"+product, version, contracts, executable)
	if err != nil {
		return packagekit.Manifest{}, err
	}
	m.Descriptor.Identity.Revision = "command-v1"
	if product == "ctn" {
		m.Descriptor.Reverse = []plugin.Contract{AdmissionContract}
		m.Requires = []packagekit.Dependency{{Contract: AdmissionContract.ContractRef, Operation: AdmissionContract.Operations[0].Name}}
	}
	data, err := json.Marshal(map[string]any{"commands": commands})
	if err != nil {
		return packagekit.Manifest{}, err
	}
	m.Metadata = map[string]json.RawMessage{MetadataKey: data}
	return m, nil
}
