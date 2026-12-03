package content

import (
	"bufio"
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"slices"
	"strings"
)

// CTN reads the admission report of the sandbox contract (docs/adr-sandboxing.md)
// from the wire. It does not import CTO: the products talk only through Ext, and
// the contract's fixtures (src/cto/sandbox/testdata/v1) hold both sides to the
// same report. CTN checks the report against its own verification policy, which
// admits a narrower set of grants than the contract can express.

// AdmissionOperation is the evaluator adapter operation that gates execution
// on the report from the prepared runner.
const AdmissionOperation = "run-verified"

// AdmissionApproval is the complete approval CTN writes to the runner.
const AdmissionApproval = "run\n"

// maxAdmissionReportBytes includes the terminating newline.
const maxAdmissionReportBytes = 64 << 10

// ErrMalformedReport is returned for a report that is not a well-formed
// admission report of the sandbox contract.
var ErrMalformedReport = errors.New("malformed admission report")

// SandboxReport is the runner's report: where it runs, what it was granted and
// refused, and which classes it enforces.
type SandboxReport struct {
	Boundary   string           `json:"boundary"`
	Driver     string           `json:"driver,omitempty"`
	Grant      SandboxGrant     `json:"grant"`
	Refused    []SandboxRefusal `json:"refused,omitempty"`
	Enforced   []string         `json:"enforced"`
	Unenforced []string         `json:"unenforced,omitempty"`
}

// SandboxGrant is what the guest may touch. Everything not listed is denied.
type SandboxGrant struct {
	Filesystem []struct {
		Path   string   `json:"path"`
		Access []string `json:"access"`
	} `json:"filesystem,omitempty"`
	Network struct {
		Mode  string        `json:"mode,omitempty"`
		Ports []int         `json:"ports,omitempty"`
		Hosts []SandboxHost `json:"hosts,omitempty"`
	} `json:"network,omitzero"`
	Process struct {
		Children bool `json:"children,omitempty"`
	} `json:"process,omitzero"`
	Devices     []string         `json:"devices,omitempty"`
	Resources   SandboxResources `json:"resources,omitzero"`
	Environment struct {
		Names   []string `json:"names,omitempty"`
		Entries []string `json:"entries,omitempty"`
		Secrets []struct {
			Name string `json:"name"`
			Ref  string `json:"ref"`
		} `json:"secrets,omitempty"`
	} `json:"environment,omitzero"`
	Lifecycle struct {
		Mode    string `json:"mode,omitempty"`
		Name    string `json:"name,omitempty"`
		Restore string `json:"restore,omitempty"`
	} `json:"lifecycle,omitzero"`
}

// SandboxHost is one destination an egress proxy allows.
type SandboxHost struct {
	Host string `json:"host"`
	Port int    `json:"port"`
}

// SandboxResources are bounds; a nil field sets none.
type SandboxResources struct {
	MemoryBytes *int64 `json:"memoryBytes,omitempty"`
	MilliCPU    *int64 `json:"milliCpu,omitempty"`
	Pids        *int64 `json:"pids,omitempty"`
	CPUTimeMs   *int64 `json:"cpuTimeMs,omitempty"`
	WallTimeMs  *int64 `json:"wallTimeMs,omitempty"`
	OpenFiles   *int64 `json:"openFiles,omitempty"`
	WriteBytes  *int64 `json:"writeBytes,omitempty"`
}

func (r SandboxResources) bounds() map[string]*int64 {
	return map[string]*int64{
		"memoryBytes": r.MemoryBytes, "milliCpu": r.MilliCPU, "pids": r.Pids, "cpuTimeMs": r.CPUTimeMs,
		"wallTimeMs": r.WallTimeMs, "openFiles": r.OpenFiles, "writeBytes": r.WriteBytes,
	}
}

// SandboxRefusal is one part of the request the consumer's policy did not allow.
type SandboxRefusal struct {
	Class  string       `json:"class"`
	Path   string       `json:"path,omitempty"`
	Access []string     `json:"access,omitempty"`
	Host   *SandboxHost `json:"host,omitempty"`
	Port   int          `json:"port,omitempty"`
	Name   string       `json:"name,omitempty"`
}

// The contract's boundary levels and enforcement classes.
var (
	sandboxBoundaries = []string{"in-process", "process", "confined", "runtime", "container", "kernel"}
	sandboxClasses    = []string{
		"filesystem", "network.none", "network.ports", "network.proxy", "network.open", "process", "devices",
		"environment", "resources.memoryBytes", "resources.milliCpu", "resources.pids", "resources.cpuTimeMs",
		"resources.wallTimeMs", "resources.openFiles", "resources.writeBytes", "lifecycle.fresh",
		"lifecycle.workspace", "lifecycle.snapshot.filesystem", "lifecycle.snapshot.memory",
	}
	refusalClasses = []string{
		"filesystem", "network", "process", "devices", "environment", "lifecycle", "resources.memoryBytes",
		"resources.milliCpu", "resources.pids", "resources.cpuTimeMs", "resources.wallTimeMs",
		"resources.openFiles", "resources.writeBytes",
	}
)

// required returns the classes a grant needs enforced, or false when the grant
// names a mode the contract does not have.
func (g SandboxGrant) required() ([]string, bool) {
	need := []string{"filesystem", "process", "devices", "environment"}
	switch g.Network.Mode {
	case "", "none":
		need = append(need, "network.none")
	case "ports", "proxy", "open":
		need = append(need, "network."+g.Network.Mode)
	default:
		return nil, false
	}
	for name, bound := range g.Resources.bounds() {
		if bound != nil {
			if *bound <= 0 {
				return nil, false
			}
			need = append(need, "resources."+name)
		}
	}
	switch g.Lifecycle.Mode {
	case "", "fresh":
		need = append(need, "lifecycle.fresh")
	case "workspace":
		need = append(need, "lifecycle.workspace")
	case "snapshot":
		if g.Lifecycle.Restore != "filesystem" && g.Lifecycle.Restore != "memory" {
			return nil, false
		}
		need = append(need, "lifecycle.snapshot."+g.Lifecycle.Restore)
	default:
		return nil, false
	}
	return need, true
}

// wellFormed checks what CTN relies on: a known boundary, a driver name, known
// classes listed once, every class the grant needs accounted for, and known
// refusal classes. The grant's own items are checked by the verification policy,
// which admits none of them.
func (r SandboxReport) wellFormed() bool {
	if !slices.Contains(sandboxBoundaries, r.Boundary) || (r.Driver != "" && !validDriver(r.Driver)) {
		return false
	}
	required, ok := r.Grant.required()
	if !ok {
		return false
	}
	seen := map[string]bool{}
	for _, class := range append(slices.Clone(r.Enforced), r.Unenforced...) {
		if !slices.Contains(sandboxClasses, class) || seen[class] {
			return false
		}
		seen[class] = true
	}
	for _, class := range required {
		if !seen[class] {
			return false
		}
	}
	for _, refusal := range r.Refused {
		if !slices.Contains(refusalClasses, refusal.Class) {
			return false
		}
	}
	return true
}

func validDriver(name string) bool {
	if len(name) > 256 || name == "." || name == ".." {
		return false
	}
	for i := 0; i < len(name); i++ {
		c := name[i]
		if !(c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9' || c == '.' || c == '_' || c == '-') {
			return false
		}
	}
	return true
}

// Sandboxed reports whether the launch meets the evaluator isolation
// "sandboxed" (docs/evaluator-adapters.md): a confined, runtime, container or
// kernel boundary, every required class enforced, and no open network.
func (r SandboxReport) Sandboxed() bool {
	switch r.Boundary {
	case "confined", "runtime", "container", "kernel":
	default:
		return false
	}
	return r.wellFormed() && len(r.Unenforced) == 0 && r.Grant.Network.Mode != "open"
}

// HostAccess reports whether the grant gives the guest anything beyond a fresh,
// empty, offline run: paths, child processes, devices, environment, a network
// or kept state. Resource bounds only take access away.
func (g SandboxGrant) HostAccess() bool {
	env := g.Environment
	return len(g.Filesystem) != 0 || g.Process.Children || len(g.Devices) != 0 ||
		len(env.Names)+len(env.Entries)+len(env.Secrets) != 0 ||
		(g.Network.Mode != "" && g.Network.Mode != "none") || len(g.Network.Ports)+len(g.Network.Hosts) != 0 ||
		(g.Lifecycle.Mode != "" && g.Lifecycle.Mode != "fresh") || g.Lifecycle.Name != "" || g.Lifecycle.Restore != ""
}

// ReadAdmissionReport reads one bounded JSON line. Use the same buffered
// reader for subsequent output from the runner. An empty stream returns io.EOF.
func ReadAdmissionReport(input *bufio.Reader) (SandboxReport, error) {
	line := make([]byte, 0, 512)
	for len(line) < maxAdmissionReportBytes {
		b, err := input.ReadByte()
		if err != nil {
			if len(line) == 0 {
				return SandboxReport{}, err
			}
			return SandboxReport{}, fmt.Errorf("%w: incomplete", ErrMalformedReport)
		}
		line = append(line, b)
		if b == '\n' {
			return decodeAdmissionReport(line)
		}
	}
	return SandboxReport{}, fmt.Errorf("%w: exceeds the size limit", ErrMalformedReport)
}

func decodeAdmissionReport(line []byte) (SandboxReport, error) {
	var report SandboxReport
	// Pointers distinguish an explicit grant and enforcement list from missing
	// or null fields. An explicit empty grant is a valid deny-by-default grant.
	wire := struct {
		*SandboxReport
		Grant    *SandboxGrant `json:"grant"`
		Enforced *[]string     `json:"enforced"`
	}{SandboxReport: &report}
	decoder := json.NewDecoder(bytes.NewReader(line))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&wire); err != nil || wire.Grant == nil || wire.Enforced == nil {
		return SandboxReport{}, ErrMalformedReport
	}
	var trailing json.RawMessage
	if decoder.Decode(&trailing) != io.EOF || !uniqueFields(json.NewDecoder(bytes.NewReader(line)), 0) {
		return SandboxReport{}, ErrMalformedReport
	}
	report.Grant, report.Enforced = *wire.Grant, *wire.Enforced
	if !report.wellFormed() {
		return SandboxReport{}, ErrMalformedReport
	}
	return report, nil
}

// JSON decoding into structs otherwise accepts repeated fields and matches
// names case-insensitively. Contradictory evidence must be rejected.
func uniqueFields(decoder *json.Decoder, depth int) bool {
	if depth > 16 {
		return false
	}
	token, err := decoder.Token()
	if err != nil {
		return false
	}
	delim, container := token.(json.Delim)
	if !container {
		return true
	}
	var seen []string
	for decoder.More() {
		if delim == '{' {
			key, err := decoder.Token()
			name, ok := key.(string)
			if err != nil || !ok || slices.ContainsFunc(seen, func(old string) bool { return strings.EqualFold(old, name) }) {
				return false
			}
			seen = append(seen, name)
		}
		if !uniqueFields(decoder, depth+1) {
			return false
		}
	}
	_, err = decoder.Token()
	return err == nil
}
