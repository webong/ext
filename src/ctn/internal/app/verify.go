package app

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"time"

	"github.com/webong/ext/src/ctn/internal/adapter"
	"github.com/webong/ext/src/ctn/internal/content"
	"github.com/webong/ext/src/ctn/internal/contentverify"
)

// Exit statuses of verify. They are separate so a script can tell content that
// failed from content that could not be checked.
const (
	exitPass        = 0
	exitFail        = 1
	exitUsage       = 2
	exitUnverified  = 3
	exitTimeout     = 124
	maxContentBytes = 256 << 20
)

// kinds maps a file extension to the evaluator kind that runs it, and says how the
// evaluator wants the file named: the evm evaluator reads a file given as @path.
var kinds = map[string]struct{ kind, prefix string }{
	".wasm": {"wasm", ""},
	".evm":  {"evm", "@"},
	".hex":  {"evm", "@"},
}

// verifyCommand is the command line of ext.content.verify/v1: it parses its flags into the contract's
// request, calls the same Verify the package serves, and renders the verdict.
func verifyCommand(ctx context.Context, args []string, stdout, stderr io.Writer) int {
	flags := flag.NewFlagSet("ctn verify", flag.ContinueOnError)
	flags.SetOutput(stderr)
	engineName := flags.String("engine", "", "the evaluator engine adapter to use (default: chosen by the file's extension)")
	selection := flags.String("selection", "", "the evaluator selection to use (for example a rule set or a runtime)")
	timeout := flags.Duration("timeout", 30*time.Second, "stop the content after this long")
	asJSON := flags.Bool("json", false, "print the verdict as one JSON object")
	if err := flags.Parse(args); err != nil {
		return exitUsage
	}
	rest := flags.Args()
	if len(rest) == 0 || *timeout <= 0 {
		fmt.Fprintln(stderr, "ctn: usage: ctn verify [--engine NAME] [--selection SEL] [--timeout D] [--json] FILE [ARGUMENTS...]")
		return exitUsage
	}
	file := rest[0]
	absolute, err := filepath.Abs(file)
	if err != nil {
		fmt.Fprintf(stderr, "ctn: %v\n", err)
		return exitUsage
	}
	request := contentverify.Request{File: absolute, Engine: *engineName, Selection: *selection, TimeoutMs: int(timeout.Milliseconds())}
	if request.TimeoutMs < 1 {
		request.TimeoutMs = 1
	}
	result, err := Verify(ctx, request)
	if err != nil {
		fmt.Fprintf(stderr, "ctn: %v\n", err)
		return exitUsage
	}
	result.File = file
	printVerdict(stdout, result, *asJSON)
	return resultToExitCode(result.Verdict)
}

// VerifyError is a failure of ext.content.verify/v1 with the contract's stable code.
type VerifyError struct {
	Code    string
	Message string
}

func (e *VerifyError) Error() string { return e.Message }

func invalid(format string, args ...any) error {
	return &VerifyError{Code: contentverify.CodeInvalid, Message: fmt.Sprintf(format, args...)}
}

// absolute reports whether a path is absolute on any platform the contract serves: rooted, a UNC
// path, or a drive letter.
func absolute(path string) bool {
	if strings.HasPrefix(path, "/") || strings.HasPrefix(path, `\\`) {
		return true
	}
	return len(path) >= 3 && path[1] == ':' && (path[2] == '\\' || path[2] == '/') &&
		(path[0] >= 'a' && path[0] <= 'z' || path[0] >= 'A' && path[0] <= 'Z')
}

// ValidateVerifyRequest checks the shape of a request: what the contract's schema states.
func ValidateVerifyRequest(r contentverify.Request) error {
	switch {
	case !absolute(r.File) || len(r.File) > 4096:
		return invalid("file must be an absolute path")
	case r.TimeoutMs < 1 || r.TimeoutMs > 3600000:
		return invalid("timeoutMs must be between 1 and 3600000")
	case len(r.Engine) > 128 || len(r.Selection) > 128:
		return invalid("engine and selection are at most 128 bytes")
	}
	return nil
}

// Verify runs content through a sandboxed evaluator and reports whether it ran cleanly: the
// operation of ext.content.verify/v1. The content is never run by an evaluator that does not confine it.
func Verify(ctx context.Context, request contentverify.Request) (contentverify.Result, error) {
	if err := ValidateVerifyRequest(request); err != nil {
		return contentverify.Result{}, err
	}
	file, timeout := request.File, time.Duration(request.TimeoutMs)*time.Millisecond

	// Read the content and compute its digest.
	data, err := os.ReadFile(file)
	if err != nil {
		return contentverify.Result{}, invalid("%v", err)
	}
	if int64(len(data)) > maxContentBytes {
		return contentverify.Result{}, invalid("%s is larger than %d bytes", file, maxContentBytes)
	}
	sum := sha256.Sum256(data)
	sha256Hex := hex.EncodeToString(sum[:])

	// Choose the evaluator adapter.
	store := adapter.Open()
	chosen, prefix, err := chooseEvaluator(store, request.Engine, file)
	if err != nil {
		return contentverify.Result{}, &VerifyError{Code: contentverify.CodeUnavailable, Message: err.Error()}
	}

	// Build the content backend and policy from the evaluator adapter.
	backend := &evaluatorBackend{store: store, adapter: chosen, prefix: prefix, caller: control(ctx)}
	policy := &evaluatorPolicy{store: store}

	// Run verification through the reusable content module.
	ctx, cancel := context.WithTimeout(ctx, timeout)
	defer cancel()
	result, err := content.Verify(ctx, file, request.Selection, backend, policy, content.Limits{}, timeout, nil)
	if err != nil {
		code := contentverify.CodeUnavailable
		if errors.Is(err, context.Canceled) {
			code = contentverify.CodeCanceled
		}
		return contentverify.Result{}, &VerifyError{Code: code, Message: err.Error()}
	}
	return contentverify.Result{
		Verdict:   contentverify.Verdict(result.Verdict),
		File:      file,
		Sha256:    sha256Hex,
		Engine:    result.Backend,
		Selection: request.Selection,
		Isolation: result.Isolation,
		Boundary:  result.Boundary,
		Sandbox:   result.Sandbox,
		ExitCode:  int64(result.ExitCode),
		Millis:    result.Millis,
		Reason:    result.Reason,
	}, nil
}

func resultToExitCode(v contentverify.Verdict) int {
	switch v {
	case contentverify.VerdictPASS:
		return exitPass
	case contentverify.VerdictFAIL:
		return exitFail
	case contentverify.VerdictTIMEOUT:
		return exitTimeout
	default:
		return exitUnverified
	}
}

func printVerdict(w io.Writer, v contentverify.Result, asJSON bool) {
	if asJSON {
		data, _ := json.Marshal(v)
		fmt.Fprintln(w, string(data))
		return
	}
	line := fmt.Sprintf("%s %s sha256:%s", v.Verdict, v.File, v.Sha256[:12])
	if v.Engine != "" {
		line += fmt.Sprintf(" engine=%s", v.Engine)
	}
	if v.Isolation != "" {
		line += fmt.Sprintf(" isolation=%s", v.Isolation)
	}
	if v.Boundary != "" {
		line += fmt.Sprintf(" boundary=%s", v.Boundary)
	}
	if v.Millis > 0 {
		line += fmt.Sprintf(" %dms", v.Millis)
	}
	fmt.Fprintln(w, line)
	if v.Reason != "" {
		fmt.Fprintf(w, "  %s\n", v.Reason)
	}
}

// chooseEvaluator finds the evaluator adapter for the content: the named one, or the
// one whose kind the file's extension implies.
func chooseEvaluator(store *adapter.Store, name, file string) (*adapter.Adapter, string, error) {
	installed, err := store.List()
	if err != nil {
		return nil, "", err
	}
	entry, known := kinds[strings.ToLower(filepath.Ext(file))]
	if name == "" && !known {
		return nil, "", fmt.Errorf("cannot tell which evaluator runs %s; name one with --engine", file)
	}
	for _, candidate := range installed {
		matches := false
		for _, support := range candidate.Supports {
			if name == "" && support == entry.kind {
				matches = true
			}
		}
		if !candidate.HasEngine("evaluator") {
			continue
		}
		if name != "" && candidate.Name == name {
			prefix := ""
			for _, k := range kinds {
				for _, support := range candidate.Supports {
					if support == k.kind {
						prefix = k.prefix
					}
				}
			}
			return candidate, prefix, nil
		}
		if matches {
			return candidate, entry.prefix, nil
		}
	}
	if name != "" {
		return nil, "", fmt.Errorf("evaluator %s is not installed (see ctn adapter ls)", name)
	}
	return nil, "", fmt.Errorf("no evaluator adapter for %s content is installed", entry.kind)
}
