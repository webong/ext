// Package packagekit supplies portable manifests and dependency preflight.
// Hosts own discovery, trust storage and activation; adapters own native tools.
package packagekit

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strings"

	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/validate/schema"
)

const Version = "ext.io/v1"

var namePattern = regexp.MustCompile(`^[a-z0-9][a-z0-9._/-]{0,255}$`)

var digestPattern = regexp.MustCompile(`^[a-f0-9]{64}$`)

// licensePattern bounds an SPDX license expression such as "MIT" or
// "Apache-2.0 OR MIT". ext records it; it does not interpret or enforce it.
var licensePattern = regexp.MustCompile(`^[A-Za-z0-9(][A-Za-z0-9.+() -]{0,127}$`)

// metadataKeyPattern is a namespaced, versioned key such as "kvlite.module/v1".
var metadataKeyPattern = regexp.MustCompile(`^[a-z0-9][a-z0-9._-]{0,127}/v[1-9][0-9]{0,8}$`)

// Bounds on Manifest.Metadata. Sizes are weights, not source bytes; see
// metadataWeight.
const (
	maxMetadataKeys       = 64
	maxMetadataValueBytes = 64 << 10
	maxMetadataTotalBytes = 256 << 10
)

// ArtifactTree marks an Artifact whose Path is a directory. Its SHA256 is
// plugin.DirectoryDigest of that directory, so one entry covers a large vendored
// tree whose files are not named individually (and may use any case). Trees hold
// only regular files; symbolic links and special files are rejected.
const ArtifactTree = "tree"

type Artifact struct {
	Name string `json:"name"`
	Path string `json:"path"`
	// Kind is empty for a file, or ArtifactTree.
	Kind   string `json:"kind,omitempty"`
	SHA256 string `json:"sha256"`
	OS     string `json:"os,omitempty"`
	Arch   string `json:"arch,omitempty"`
}
type Entrypoint struct {
	Name      string   `json:"name"`
	Runtime   string   `json:"runtime"`
	Artifact  string   `json:"artifact"`
	Protocols []string `json:"protocols"`
	// Transport says how a host reaches a process entrypoint: TransportStdio (the default when
	// empty) speaks the protocol on the standard streams, TransportSocket over the command
	// socket (EXT_COMMAND_ADDR and EXT_COMMAND_TOKEN), so the program keeps its own streams.
	Transport string `json:"transport,omitempty"`
}

// The transports of a process entrypoint.
const (
	TransportStdio  = "stdio"
	TransportSocket = "socket"
)

// Socket reports whether a host starts the entrypoint on the command socket.
func (e Entrypoint) Socket() bool { return e.Transport == TransportSocket }

type Dependency struct {
	// OS and Arch condition this requirement on an explicit host target. Empty matches any.
	OS   string `json:"os,omitempty"`
	Arch string `json:"arch,omitempty"`
	// Provider selects a package ID across revisions; it is exclusive with Identity.
	Provider  string             `json:"provider,omitempty"`
	Contract  plugin.ContractRef `json:"contract"`
	Operation string             `json:"operation"`
	Identity  *plugin.Identity   `json:"identity,omitempty"`
}
type Asset struct {
	Artifact string `json:"artifact"`
	Kind     string `json:"kind"`
	Locale   string `json:"locale,omitempty"`
}

// SharedDependency declares exact host-provided frontend versions accepted by
// this package. Hosts resolve richer release ranges before constructing this.
type SharedDependency struct {
	Name     string   `json:"name"`
	Versions []string `json:"versions"`
}

// CapabilityRequirement declares an external machine capability (e.g. "jdk",
// "xcode", "android-ndk") that a host resolves via `ext package resolve`.
type CapabilityRequirement struct {
	Capability string   `json:"capability"`
	Constraint string   `json:"constraint,omitempty"`
	Programs   []string `json:"programs,omitempty"`
	OS         string   `json:"os,omitempty"`
	Arch       string   `json:"arch,omitempty"`
}
type PayloadSchema struct {
	Contract  plugin.ContractRef `json:"contract"`
	Operation string             `json:"operation"`
	Input     *schema.Schema     `json:"input,omitempty"`
	Output    *schema.Schema     `json:"output,omitempty"`
}
type Manifest struct {
	APIVersion string            `json:"apiVersion"`
	Descriptor plugin.Descriptor `json:"-"`
	// License is an optional SPDX license expression. It is descriptive only.
	License                string                  `json:"license,omitempty"`
	Artifacts              []Artifact              `json:"artifacts"`
	Entrypoints            []Entrypoint            `json:"entrypoints,omitempty"`
	Requires               []Dependency            `json:"requires,omitempty"`
	Configuration          *schema.Schema          `json:"configuration,omitempty"`
	Payloads               []PayloadSchema         `json:"payloads,omitempty"`
	Assets                 []Asset                 `json:"assets,omitempty"`
	SharedDependencies     []SharedDependency      `json:"sharedDependencies,omitempty"`
	CapabilityRequirements []CapabilityRequirement `json:"capabilityRequirements,omitempty"`
	// Metadata carries data defined by a consumer, keyed by a namespaced,
	// versioned name such as "kvlite.module/v1"; each value is a JSON object.
	// ext validates only the key shape and the bounds. It never interprets a
	// value, and a value never grants authority, selects a backend or establishes
	// trust. The manifest is part of the package directory, so the trust digest
	// covers metadata. A consumer reads its own key and ignores the rest.
	Metadata map[string]json.RawMessage `json:"metadata,omitempty"`
}

func portablePath(value string) bool { return plugin.PortablePath(value) }
func (m Manifest) Validate() error {
	if m.APIVersion != Version {
		return plugin.ErrInvalid
	}
	// A package with no entrypoint starts nothing, so it may declare no contracts.
	validate := m.Descriptor.Validate
	if len(m.Entrypoints) == 0 {
		validate = m.Descriptor.ValidateOptionalContracts
	}
	if err := validate(); err != nil {
		return err
	}
	if len(m.Artifacts) > 4096 || len(m.Entrypoints) > 64 || len(m.Requires) > 256 || len(m.Assets) > 1024 || len(m.Payloads) > 1024 || len(m.SharedDependencies) > 256 {
		return plugin.ErrInvalid
	}
	if m.License != "" && (!licensePattern.MatchString(m.License) || strings.HasSuffix(m.License, " ") || strings.Contains(m.License, "  ")) {
		return fmt.Errorf("%w: invalid license", plugin.ErrInvalid)
	}
	if err := m.validateMetadata(); err != nil {
		return err
	}
	names := map[string]bool{}
	paths := map[string]bool{}
	for _, a := range m.Artifacts {
		if !namePattern.MatchString(a.Name) || names[a.Name] || !portablePath(a.Path) || paths[strings.ToLower(a.Path)] || !digestPattern.MatchString(a.SHA256) || (a.OS != "" && !namePattern.MatchString(a.OS)) || (a.Arch != "" && !namePattern.MatchString(a.Arch)) {
			return fmt.Errorf("%w: invalid artifact", plugin.ErrInvalid)
		}
		if a.Kind != "" && a.Kind != ArtifactTree {
			return fmt.Errorf("%w: unsupported artifact kind", plugin.ErrInvalid)
		}
		names[a.Name] = true
		paths[strings.ToLower(a.Path)] = true
	}
	// A tree owns everything below its directory: no other artifact may share,
	// contain or sit inside that path. Comparing every tree with every artifact
	// cost minutes at 4096 trees; the lower-cased paths are sorted once, so a tree
	// needs one binary search for what sits below it and one lookup per directory
	// above it. Paths are unique by now, so none equals a tree's own.
	type placed struct{ path, name string }
	byPath := make(map[string]string, len(m.Artifacts))
	sorted := make([]placed, 0, len(m.Artifacts))
	for _, a := range m.Artifacts {
		p := strings.ToLower(a.Path)
		byPath[p] = a.Name
		sorted = append(sorted, placed{p, a.Name})
	}
	sort.Slice(sorted, func(i, j int) bool { return sorted[i].path < sorted[j].path })
	for _, tree := range m.Artifacts {
		if tree.Kind != ArtifactTree {
			continue
		}
		prefix := strings.ToLower(tree.Path)
		below := prefix + "/"
		if i := sort.Search(len(sorted), func(i int) bool { return sorted[i].path >= below }); i < len(sorted) && strings.HasPrefix(sorted[i].path, below) {
			return fmt.Errorf("%w: artifact %s overlaps tree %s", plugin.ErrInvalid, sorted[i].name, tree.Name)
		}
		for j := strings.LastIndexByte(prefix, '/'); j > 0; j = strings.LastIndexByte(prefix[:j], '/') {
			if name, ok := byPath[prefix[:j]]; ok {
				return fmt.Errorf("%w: artifact %s overlaps tree %s", plugin.ErrInvalid, name, tree.Name)
			}
		}
	}
	// An entrypoint may name a tree, such as Go source a host interprets, except
	// under the process runtime, which starts a single executable file.
	entries := map[string]bool{}
	for _, e := range m.Entrypoints {
		if !namePattern.MatchString(e.Name) || entries[e.Name] || !namePattern.MatchString(e.Runtime) || !names[e.Artifact] || (e.Runtime == ExecutableRuntime && m.treeArtifact(e.Artifact)) {
			return plugin.ErrInvalid
		}
		if e.Transport != "" && (e.Runtime != ExecutableRuntime || (e.Transport != TransportStdio && e.Transport != TransportSocket)) {
			return plugin.ErrInvalid
		}
		entries[e.Name] = true
		if _, err := plugin.NegotiateProtocol(e.Protocols, e.Protocols); err != nil {
			return err
		}
	}
	requirements := map[string]bool{}
	for _, d := range m.Requires {
		raw, _ := json.Marshal(d)
		key := string(raw)
		if requirements[key] {
			return plugin.ErrInvalid
		}
		requirements[key] = true
		if err := d.Contract.Validate(); err != nil {
			return err
		}
		if !namePattern.MatchString(d.Operation) {
			return plugin.ErrInvalid
		}
		if (d.OS != "" && !namePattern.MatchString(d.OS)) || (d.Arch != "" && !namePattern.MatchString(d.Arch)) {
			return plugin.ErrInvalid
		}
		if d.Provider != "" && (!namePattern.MatchString(d.Provider) || d.Identity != nil) {
			return plugin.ErrInvalid
		}
		if d.Identity != nil {
			if err := d.Identity.Validate(); err != nil {
				return err
			}
		}
	}
	if m.Configuration != nil {
		if err := m.Configuration.Validate(); err != nil {
			return err
		}
	}
	schemas := map[string]bool{}
	for _, p := range m.Payloads {
		if _, err := m.Descriptor.Lookup(p.Contract, p.Operation); err != nil {
			return err
		}
		k := p.Contract.Name + "@" + p.Contract.Version + ":" + p.Operation
		if schemas[k] {
			return plugin.ErrInvalid
		}
		schemas[k] = true
		for _, s := range []*schema.Schema{p.Input, p.Output} {
			if s != nil {
				if err := s.Validate(); err != nil {
					return err
				}
			}
		}
	}
	for _, a := range m.Assets {
		if !names[a.Artifact] || !namePattern.MatchString(a.Kind) || len(a.Locale) > 64 {
			return plugin.ErrInvalid
		}
	}
	shared := map[string]bool{}
	for _, d := range m.SharedDependencies {
		if d.Name == "" || len(d.Name) > 256 || shared[d.Name] || len(d.Versions) == 0 || len(d.Versions) > 64 {
			return plugin.ErrInvalid
		}
		shared[d.Name] = true
		seen := map[string]bool{}
		for _, v := range d.Versions {
			if v == "" || len(v) > 256 || seen[v] {
				return plugin.ErrInvalid
			}
			seen[v] = true
		}
	}
	if len(m.CapabilityRequirements) > 64 {
		return plugin.ErrInvalid
	}
	capReqs := map[string]bool{}
	for _, cr := range m.CapabilityRequirements {
		if !namePattern.MatchString(cr.Capability) || len(cr.Constraint) > 256 || len(cr.Programs) > 64 {
			return plugin.ErrInvalid
		}
		for i := 0; i < len(cr.Constraint); i++ {
			if cr.Constraint[i] < 32 || cr.Constraint[i] == 127 {
				return plugin.ErrInvalid
			}
		}
		if (cr.OS != "" && !namePattern.MatchString(cr.OS)) || (cr.Arch != "" && !namePattern.MatchString(cr.Arch)) {
			return plugin.ErrInvalid
		}
		key := cr.Capability + "\x00" + cr.OS + "\x00" + cr.Arch
		if capReqs[key] {
			return plugin.ErrInvalid
		}
		capReqs[key] = true
		seenProg := map[string]bool{}
		for _, prog := range cr.Programs {
			if prog == "" || len(prog) > 256 || seenProg[prog] {
				return plugin.ErrInvalid
			}
			seenProg[prog] = true
		}
	}
	return nil
}
func (m Manifest) validateMetadata() error {
	if len(m.Metadata) > maxMetadataKeys {
		return fmt.Errorf("%w: too many metadata keys", plugin.ErrInvalid)
	}
	total := 0
	for key, value := range m.Metadata {
		trimmed := bytes.TrimSpace(value)
		if !metadataKeyPattern.MatchString(key) || len(trimmed) == 0 || trimmed[0] != '{' {
			return fmt.Errorf("%w: invalid metadata %q", plugin.ErrInvalid, key)
		}
		weight, err := metadataWeight(trimmed)
		if err != nil || weight > maxMetadataValueBytes {
			return fmt.Errorf("%w: invalid metadata %q", plugin.ErrInvalid, key)
		}
		total += len(key) + weight
		if total > maxMetadataTotalBytes {
			return fmt.Errorf("%w: metadata too large", plugin.ErrInvalid)
		}
	}
	return nil
}

// metadataWeight is the size bound counts: the byte length of every string
// (keys included), 8 for each number, boolean and null, and 2 for each object
// and array. It ignores source whitespace, escapes and number spelling, so the
// shared C engine computes the same value. It reports invalid JSON.
func metadataWeight(raw []byte) (int, error) {
	if !json.Valid(raw) {
		return 0, plugin.ErrInvalid
	}
	d := json.NewDecoder(bytes.NewReader(raw))
	d.UseNumber()
	weight := 0
	for {
		token, err := d.Token()
		if err == io.EOF {
			return weight, nil
		}
		if err != nil {
			return 0, err
		}
		switch t := token.(type) {
		case json.Delim:
			if t == '{' || t == '[' {
				weight += 2
			}
		case string:
			weight += len(t)
		default:
			weight += 8
		}
		if weight > maxMetadataTotalBytes {
			return weight, nil
		}
	}
}
func (m Manifest) treeArtifact(name string) bool {
	for _, a := range m.Artifacts {
		if a.Name == name {
			return a.Kind == ArtifactTree
		}
	}
	return false
}
func Decode(data []byte) (Manifest, error) {
	var m Manifest
	if err := plugin.Decode(data, &m); err != nil {
		return m, err
	}
	return m, m.Validate()
}

// VerifyArtifacts checks listed contents only. Callers must protect the package
// against concurrent replacement and authenticate the reviewed manifest itself.
// A checksum never establishes publisher trust. No executable is launched.
func (m Manifest) VerifyArtifacts(root string) error {
	if err := m.Validate(); err != nil {
		return err
	}
	info, err := os.Lstat(root)
	if err != nil {
		return err
	}
	if !info.IsDir() {
		return plugin.ErrInvalid
	}
	for _, a := range m.Artifacts {
		current := root
		parts := strings.Split(a.Path, "/")
		for i, part := range parts {
			current = filepath.Join(current, part)
			info, err = os.Lstat(current)
			if err != nil {
				return err
			}
			last := i == len(parts)-1
			if info.Mode()&os.ModeSymlink != 0 || (!last && !info.IsDir()) || (last && a.Kind == ArtifactTree && !info.IsDir()) || (last && a.Kind != ArtifactTree && !info.Mode().IsRegular()) {
				return plugin.ErrInvalid
			}
		}
		if a.Kind == ArtifactTree {
			digest, err := plugin.TreeDigest(root, a.Path)
			if err != nil {
				return err
			}
			if digest != a.SHA256 {
				return fmt.Errorf("%w: artifact %s", plugin.ErrMismatch, a.Name)
			}
			continue
		}
		f, err := os.Open(current)
		if err != nil {
			return err
		}
		h := sha256.New()
		_, readErr := io.Copy(h, f)
		closeErr := f.Close()
		if readErr != nil {
			return readErr
		}
		if closeErr != nil {
			return closeErr
		}
		if hex.EncodeToString(h.Sum(nil)) != a.SHA256 {
			return fmt.Errorf("%w: artifact %s", plugin.ErrMismatch, a.Name)
		}
	}
	return nil
}

type Resolution struct {
	Consumer    plugin.Identity `json:"consumer"`
	Requirement Dependency      `json:"requirement"`
	Provider    plugin.Identity `json:"provider"`
}
type Plan struct {
	Order    []plugin.Identity `json:"order"`
	Bindings []Resolution      `json:"bindings"`
}

// Resolve requires unique exact providers and rejects dependency cycles. It
// returns provider-before-consumer order; it neither executes nor grants access.
func Resolve(manifests []Manifest) (Plan, error) {
	return resolveFor(manifests, "", "")
}

// ResolveFor resolves only requirements active for the explicit target. Every
// manifest and requirement is validated, including inactive declarations.
func ResolveFor(manifests []Manifest, os, arch string) (Plan, error) {
	if !namePattern.MatchString(os) || !namePattern.MatchString(arch) {
		return Plan{}, plugin.ErrInvalid
	}
	return resolveFor(manifests, os, arch)
}

func resolveFor(manifests []Manifest, os, arch string) (Plan, error) {
	if len(manifests) > 1024 {
		return Plan{}, plugin.ErrInvalid
	}
	descriptors := make([]plugin.Descriptor, len(manifests))
	index := map[plugin.Identity]int{}
	for i, m := range manifests {
		if err := m.Validate(); err != nil {
			return Plan{}, err
		}
		if _, ok := index[m.Descriptor.Identity]; ok {
			return Plan{}, plugin.ErrAmbiguous
		}
		index[m.Descriptor.Identity] = i
		descriptors[i] = m.Descriptor
	}
	// What each manifest offers, indexed once. plugin.Select validates every
	// candidate again for every requirement, which took minutes on a plan of
	// hundreds of manifests; they were all validated above, as were the
	// requirements, so the lookup is the same decision at constant cost. A
	// requirement is satisfied by a manifest that offers its contract operation
	// and, when it pins an identity, has exactly that identity; one provider is
	// required.
	type offer struct {
		contract  plugin.ContractRef
		operation string
	}
	offers := map[offer][]int{}
	for i, d := range descriptors {
		for _, c := range d.Contracts {
			for _, op := range c.Operations {
				k := offer{c.ContractRef, op.Name}
				offers[k] = append(offers[k], i)
			}
		}
	}
	p := Plan{}
	dependencies := make([][]int, len(manifests))
	for i, m := range manifests {
		for _, r := range m.Requires {
			if (r.OS != "" || r.Arch != "") && (os == "" || arch == "") {
				return Plan{}, plugin.ErrInvalid
			}
			if (r.OS != "" && r.OS != os) || (r.Arch != "" && r.Arch != arch) {
				continue
			}
			provider, count := 0, 0
			for _, candidate := range offers[offer{r.Contract, r.Operation}] {
				if r.Provider != "" && descriptors[candidate].Identity.ID != r.Provider {
					continue
				}
				if r.Identity != nil && descriptors[candidate].Identity != *r.Identity {
					continue
				}
				provider = candidate
				count++
			}
			if count != 1 {
				err := plugin.ErrAmbiguous
				if count == 0 {
					err = plugin.ErrNotFound
				}
				return Plan{}, fmt.Errorf("%s requires %s@%s/%s: %w", m.Descriptor.Identity.ID, r.Contract.Name, r.Contract.Version, r.Operation, err)
			}
			dependencies[i] = append(dependencies[i], provider)
			if r.Identity != nil {
				id := *r.Identity
				r.Identity = &id
			}
			p.Bindings = append(p.Bindings, Resolution{Consumer: m.Descriptor.Identity, Requirement: r, Provider: descriptors[provider].Identity})
		}
	}
	state := make([]int, len(manifests))
	var visit func(int) error
	visit = func(i int) error {
		if state[i] == 1 {
			return fmt.Errorf("%w: plugin dependency cycle", plugin.ErrInvalid)
		}
		if state[i] == 2 {
			return nil
		}
		state[i] = 1
		for _, j := range dependencies[i] {
			if err := visit(j); err != nil {
				return err
			}
		}
		state[i] = 2
		p.Order = append(p.Order, descriptors[i].Identity)
		return nil
	}
	order := make([]int, len(manifests))
	for i := range order {
		order[i] = i
	}
	sort.Slice(order, func(i, j int) bool {
		return IdentityKey(descriptors[order[i]].Identity) < IdentityKey(descriptors[order[j]].Identity)
	})
	for _, i := range order {
		if err := visit(i); err != nil {
			return Plan{}, err
		}
	}
	return p, nil
}

// IdentityKey is the stable, opaque key of a plugin identity: the SHA-256 of its
// canonical JSON. Hosts use it to name a plugin in records of their own.
func IdentityKey(id plugin.Identity) string {
	data, _ := json.Marshal(id)
	sum := sha256.Sum256(data)
	return hex.EncodeToString(sum[:])
}

// Environment is supplied by the host. Runtime profiles describe installed
// implementations; shared versions describe libraries the host actually serves.
type Environment struct {
	OS             string
	Arch           string
	Runtimes       map[string]plugin.BackendProfile
	SharedVersions map[string]string
}
type LaunchSelection struct {
	Entrypoint Entrypoint `json:"entrypoint"`
	Artifact   Artifact   `json:"artifact"`
	Protocol   string     `json:"protocol"`
}

func (m Manifest) SelectEntrypoint(name string, env Environment) (LaunchSelection, error) {
	if err := m.Validate(); err != nil {
		return LaunchSelection{}, err
	}
	for _, d := range m.SharedDependencies {
		found := false
		for _, v := range d.Versions {
			if env.SharedVersions[d.Name] == v {
				found = true
			}
		}
		if !found {
			return LaunchSelection{}, fmt.Errorf("%w: host dependency %s", plugin.ErrUnsupported, d.Name)
		}
	}
	for _, e := range m.Entrypoints {
		if e.Name != name {
			continue
		}
		profile, ok := env.Runtimes[e.Runtime]
		if !ok {
			return LaunchSelection{}, fmt.Errorf("%w: runtime %s", plugin.ErrUnsupported, e.Runtime)
		}
		protocol, err := plugin.NegotiateProtocol(profile.Protocols, e.Protocols)
		if err != nil {
			return LaunchSelection{}, err
		}
		for _, a := range m.Artifacts {
			if a.Name == e.Artifact {
				if (a.OS != "" && a.OS != env.OS) || (a.Arch != "" && a.Arch != env.Arch) {
					return LaunchSelection{}, fmt.Errorf("%w: artifact platform", plugin.ErrUnsupported)
				}
				e.Protocols = append([]string(nil), e.Protocols...)
				return LaunchSelection{e, a, protocol}, nil
			}
		}
	}
	return LaunchSelection{}, plugin.ErrNotFound
}

// SourceOnly reports whether the package ships payload files with no declared
// entrypoint. The consumer chooses the runtime and the file that starts it.
func (m Manifest) SourceOnly() bool { return len(m.Entrypoints) == 0 }

// Artifact returns the listed artifact with the given name.
func (m Manifest) Artifact(name string) (Artifact, bool) {
	for _, a := range m.Artifacts {
		if a.Name == name {
			return a, true
		}
	}
	return Artifact{}, false
}
