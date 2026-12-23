package packagekit_test

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"testing"

	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
)

func TestCapabilityRequirementsManifest(t *testing.T) {
	sum := sha256.Sum256([]byte("stub"))
	base := packagekit.Manifest{
		APIVersion: packagekit.Version,
		Descriptor: plugin.Descriptor{
			APIVersion: plugin.APIVersion,
			Identity:   plugin.Identity{ID: "demo/app", Revision: "r1"},
			Contracts:  []plugin.Contract{{ContractRef: plugin.ContractRef{Name: "ext.command", Version: "v1"}, Operations: []plugin.Operation{{Name: "run"}}}},
		},
		Artifacts: []packagekit.Artifact{{Name: "main", Path: "main", SHA256: hex.EncodeToString(sum[:])}},
		CapabilityRequirements: []packagekit.CapabilityRequirement{
			{Capability: "jdk", Constraint: ">=17,<22", Programs: []string{"java", "javac"}},
			{Capability: "xcode", Constraint: ">=16.2", OS: "darwin", Arch: "arm64"},
		},
	}
	if err := base.Validate(); err != nil {
		t.Fatalf("valid capabilityRequirements rejected: %v", err)
	}
	raw, err := json.Marshal(base)
	if err != nil {
		t.Fatal(err)
	}
	decoded, err := packagekit.Decode(raw)
	if err != nil {
		t.Fatalf("decode failed: %v", err)
	}
	if len(decoded.CapabilityRequirements) != 2 || decoded.CapabilityRequirements[0].Constraint != ">=17,<22" {
		t.Fatalf("unexpected decoded capabilityRequirements: %+v", decoded.CapabilityRequirements)
	}

	// Duplicate (capability, os, arch) rejected.
	dup := base
	dup.CapabilityRequirements = []packagekit.CapabilityRequirement{
		{Capability: "jdk", Constraint: ">=17"},
		{Capability: "jdk", Constraint: ">=21"},
	}
	if err := dup.Validate(); !errors.Is(err, plugin.ErrInvalid) {
		t.Fatalf("expected ErrInvalid for duplicate capability requirement, got %v", err)
	}

	// Duplicate program rejected.
	dupProg := base
	dupProg.CapabilityRequirements = []packagekit.CapabilityRequirement{
		{Capability: "jdk", Programs: []string{"java", "java"}},
	}
	if err := dupProg.Validate(); !errors.Is(err, plugin.ErrInvalid) {
		t.Fatalf("expected ErrInvalid for duplicate program, got %v", err)
	}

	// Control character in constraint rejected.
	badConstraint := base
	badConstraint.CapabilityRequirements = []packagekit.CapabilityRequirement{
		{Capability: "jdk", Constraint: ">=17\n"},
	}
	if err := badConstraint.Validate(); !errors.Is(err, plugin.ErrInvalid) {
		t.Fatalf("expected ErrInvalid for control char in constraint, got %v", err)
	}
}
