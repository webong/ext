package sandbox

import (
	"bufio"
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"slices"
	"strings"
)

// AdmissionOperation is the evaluator adapter operation that gates execution
// on the report from the prepared runner.
const AdmissionOperation = "run-verified"

// AdmissionApproval is the complete approval the consumer writes to the runner.
const AdmissionApproval = "run\n"

// maxAdmissionReportBytes includes the terminating newline.
const maxAdmissionReportBytes = 64 << 10

// ReadAdmissionReport reads one bounded JSON line. Use the same buffered
// reader for subsequent output from the runner. An empty stream returns io.EOF.
func ReadAdmissionReport(input *bufio.Reader) (Report, error) {
	line := make([]byte, 0, 512)
	for len(line) < maxAdmissionReportBytes {
		b, err := input.ReadByte()
		if err != nil {
			if len(line) == 0 {
				return Report{}, err
			}
			return Report{}, fmt.Errorf("%w: incomplete admission report", ErrInvalid)
		}
		line = append(line, b)
		if b == '\n' {
			return decodeAdmissionReport(line)
		}
	}
	return Report{}, fmt.Errorf("%w: admission report exceeds the size limit", ErrInvalid)
}

func decodeAdmissionReport(line []byte) (Report, error) {
	var report Report
	// Pointers distinguish an explicit grant and enforcement list from missing
	// or null fields. An explicit empty policy is a valid deny-by-default grant.
	wire := struct {
		*Report
		Grant    *Policy   `json:"grant"`
		Enforced *[]string `json:"enforced"`
	}{Report: &report}
	decoder := json.NewDecoder(bytes.NewReader(line))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&wire); err != nil || wire.Grant == nil || wire.Enforced == nil {
		return Report{}, fmt.Errorf("%w: malformed admission report", ErrInvalid)
	}
	var trailing json.RawMessage
	if decoder.Decode(&trailing) != io.EOF || !uniqueReportFields(json.NewDecoder(bytes.NewReader(line)), 0) {
		return Report{}, fmt.Errorf("%w: malformed admission report", ErrInvalid)
	}
	report.Grant, report.Enforced = *wire.Grant, *wire.Enforced
	if err := report.Validate(); err != nil {
		return Report{}, fmt.Errorf("%w: malformed admission report", err)
	}
	return report, nil
}

// JSON decoding into structs otherwise accepts repeated fields and matches
// names case-insensitively. Contradictory evidence must be rejected.
func uniqueReportFields(decoder *json.Decoder, depth int) bool {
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
		if !uniqueReportFields(decoder, depth+1) {
			return false
		}
	}
	_, err = decoder.Token()
	return err == nil
}

// AwaitAdmission sends the prepared runner's report on output and waits for an
// explicit approval on input. Only a nil result permits guest execution.
func AwaitAdmission(input io.Reader, output io.Writer, report Report) error {
	if err := report.Validate(); err != nil {
		return err
	}
	line, err := json.Marshal(report)
	if err != nil {
		return err
	}
	line = append(line, '\n')
	if len(line) > maxAdmissionReportBytes {
		return fmt.Errorf("%w: admission report exceeds the size limit", ErrInvalid)
	}
	if n, err := output.Write(line); err != nil {
		return err
	} else if n != len(line) {
		return io.ErrShortWrite
	}
	var approval [len(AdmissionApproval)]byte
	if _, err := io.ReadFull(input, approval[:]); err != nil || string(approval[:]) != AdmissionApproval {
		return fmt.Errorf("%w: execution was not admitted", ErrDenied)
	}
	return nil
}

// The contract a consumer calls to have CTO run an evaluator under admission: CTO starts the
// runner's AdmissionOperation, reads its report, decides with Admit and approves or refuses. The
// consumer states what it accepts and gets back the outcome; it never reads the report itself
// before execution. Products reach it only through Ext (docs/adr-sandboxing.md, section 9).
const (
	AdmissionContractName    = "ext.sandbox.admission"
	AdmissionContractVersion = "v1"
	// AdmissionRun runs one command under admission.
	AdmissionRun = "run"
)

// Bounds of an AdmissionRequest.
const (
	MaxAdmissionArgs        = 256
	MaxAdmissionEnv         = 1024
	MaxAdmissionValueBytes  = 32 << 10
	MaxAdmissionTimeoutMs   = 24 * 60 * 60 * 1000
	DefaultAdmissionOutput  = 4 << 10
	MaxAdmissionOutputBytes = 1 << 20
)

// AdmissionRequest asks CTO to run a runner's AdmissionOperation. Path, Args, Env and Dir are the
// command the consumer has already selected and trusted; CTO adds nothing to it. Accept is the
// set of boundaries the consumer accepts (at least one), and Policy is what the consumer allows:
// the runner's grant must stay within it.
type AdmissionRequest struct {
	Path   string     `json:"path"`
	Args   []string   `json:"args,omitempty"`
	Env    []string   `json:"env,omitempty"`
	Dir    string     `json:"dir,omitempty"`
	Accept []Boundary `json:"accept"`
	Policy Policy     `json:"policy"`
	// TimeoutMs bounds the whole run, preparation and admission included.
	TimeoutMs int64 `json:"timeoutMs"`
	// MaxOutputBytes bounds what is kept of each of stdout and stderr; zero uses
	// DefaultAdmissionOutput. The rest is drained and dropped.
	MaxOutputBytes int `json:"maxOutputBytes,omitempty"`
}

// Validate checks the request's shape and bounds.
func (r AdmissionRequest) Validate() error {
	if !absolute(r.Path) || len(r.Path) > MaxAdmissionValueBytes || len(r.Args) > MaxAdmissionArgs || len(r.Env) > MaxAdmissionEnv ||
		len(r.Dir) > MaxAdmissionValueBytes || (r.Dir != "" && !absolute(r.Dir)) || len(r.Accept) == 0 || len(r.Accept) > len(Boundaries) {
		return ErrInvalid
	}
	for _, arg := range r.Args {
		if len(arg) > MaxAdmissionValueBytes || strings.IndexByte(arg, 0) >= 0 {
			return ErrInvalid
		}
	}
	for _, entry := range r.Env {
		name, _, ok := strings.Cut(entry, "=")
		if !ok || name == "" || len(entry) > MaxAdmissionValueBytes || strings.IndexByte(entry, 0) >= 0 {
			return ErrInvalid
		}
	}
	for i, b := range r.Accept {
		if !b.Valid() || slices.Contains(r.Accept[:i], b) {
			return ErrInvalid
		}
	}
	if r.TimeoutMs <= 0 || r.TimeoutMs > MaxAdmissionTimeoutMs || r.MaxOutputBytes < 0 || r.MaxOutputBytes > MaxAdmissionOutputBytes {
		return ErrInvalid
	}
	return r.Policy.Validate()
}

// absolute accepts a slash path from the root or a Windows drive or UNC path; the operating
// system decides the rest when the command starts.
func absolute(path string) bool {
	if path == "" || strings.IndexByte(path, 0) >= 0 {
		return false
	}
	if path[0] == '/' || strings.HasPrefix(path, `\\`) {
		return true
	}
	return len(path) >= 3 && path[1] == ':' && (path[2] == '\\' || path[2] == '/') &&
		(path[0] >= 'A' && path[0] <= 'Z' || path[0] >= 'a' && path[0] <= 'z')
}

// AdmissionResult is the outcome of an admitted run: the report CTO admitted, and what the
// command did after approval. A refusal is an error instead, with the code of Admit's error.
type AdmissionResult struct {
	Report   Report `json:"report"`
	ExitCode int    `json:"exitCode"`
	// Stdout and Stderr are the kept prefixes of the command's output after approval.
	Stdout []byte `json:"stdout,omitempty"`
	Stderr []byte `json:"stderr,omitempty"`
	// TimedOut is set when TimeoutMs ended the run after approval; ExitCode is then -1.
	TimedOut bool `json:"timedOut,omitempty"`
}

// Admit decides whether a prepared runner's report meets a consumer's requirements. The report
// must be valid (ErrInvalid), its boundary in accept (ErrDenied), sandboxed (ErrDenied), and its
// grant within policy: granting the report's grant as a request against policy refuses nothing
// (ErrDenied). Resource bounds in the grant only take access away and never fail it.
func Admit(report Report, accept []Boundary, policy Policy) error {
	if err := report.Validate(); err != nil {
		return err
	}
	if len(accept) == 0 {
		return ErrInvalid
	}
	if err := Accept(accept, report.Boundary); err != nil {
		return err
	}
	if !Sandboxed(report) {
		return fmt.Errorf("%w: boundary %s and enforcement do not meet sandbox requirements", ErrDenied, report.Boundary)
	}
	_, refused, err := Grant(report.Grant, policy)
	if err != nil {
		return err
	}
	if len(refused) > 0 {
		return fmt.Errorf("%w: the runner's grant exceeds the policy (%s)", ErrDenied, refused[0].Class)
	}
	return nil
}
