// Package app is the control product's command line: `cto exec` starts one program confined to a grant,
// and `cto check` says what this machine enforces. The mechanism is the engine's process launch
// (docs/adr-sandboxing.md, section 4); this reads the command line, passes the launch on and reports.
//
//	cto exec --grant FILE [--driver NAME] [--accept CLASS,...] [--runner CLASS,...]
//	         [--status-fd N] [--dir DIR] -- PATH [ARG...]
//	cto exec --launch-fd N [--status-fd N]
//	cto check [--json]
//
// With --grant the grant is read from a JSON file (a policy of the sandbox contract) and the program's base
// environment is the caller's PATH only (and SystemRoot on Windows, where nothing loads without it); a grant with secrets needs --launch-fd. With --launch-fd the
// whole launch (Launch, secrets' values included) is read from an inherited file descriptor, which is how
// a runner passes it without putting a secret on a command line. --status-fd gets the one status line: the
// report of an accepted launch, or the code of a refused one. Neither descriptor reaches the program.
package app

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"os/exec"
	"runtime"
	"sort"
	"strings"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge/processgraph"
	"github.com/webong/ext/src/cto/internal/processowner"
	"github.com/webong/ext/src/cto/internal/rules"
	"github.com/webong/ext/src/cto/internal/sandboxadmission"
)

// Version is the version of this build of cto.
var Version = "0.1.0-dev"

// The exit statuses of `cto exec` when the program did not run. Otherwise it exits as the program did.
const (
	ExitUsage   = 2   // the command line is wrong
	ExitRefused = 125 // the launch was refused: the status line or stderr says why
	ExitExec    = 126 // the operating system refused to confine or start the program
)

// MaxLaunchBytes bounds a launch read from a descriptor.
const MaxLaunchBytes = 4 << 20

// Launch is one confined start, as --launch-fd carries it.
type Launch struct {
	// Grant is what the program may touch, already the overlap of a request and a policy.
	Grant sandboxadmission.Policy
	// Accept names the classes the caller agrees to run without.
	Accept []string
	// Runner names the classes the caller enforces itself (wall time, lifecycle).
	Runner []string
	// Driver names the driver to use. Empty uses the only one available.
	Driver string
	// Path is the program, an absolute path that the grant allows executing.
	Path string
	// Args are the arguments after the program's name.
	Args []string
	// Env is the base environment the runner chose. The grant's entries and secrets are added to it.
	Env []string
	// Secrets maps each secret name in the grant to its value.
	Secrets map[string]string
	// Dir is the working directory; empty keeps the launcher's.
	Dir string
	// Desktop is the socket directories of a desktop of the program's own.
	Desktop *Desktop `json:"desktop,omitempty"`
}

// Desktop is where a provider put the sockets of the desktop made for this run.
type Desktop struct {
	RuntimeDir string `json:"runtime_dir,omitempty"`
	X11Dir     string `json:"x11_dir,omitempty"`
}

// Run runs the control command. name is the command prefix used in messages. Canceling ctx ends the
// program exec started.
func Run(ctx context.Context, name string, args []string, stdin io.Reader, stdout, stderr io.Writer) int {
	if len(args) == 0 {
		fmt.Fprintf(stderr, "usage: %s exec|check\n", name)
		return ExitUsage
	}
	switch args[0] {
	case "exec":
		return execCommand(ctx, name, args[1:], stdin, stdout, stderr)
	case "check":
		return checkCommand(name, args[1:], stdout, stderr)
	case "help", "-h", "--help":
		fmt.Fprintf(stdout, "usage: %s exec --grant FILE [flags] -- PATH [ARG...]\n       %s exec --launch-fd N [--status-fd N]\n       %s check [--json]\n", name, name, name)
		return 0
	}
	fmt.Fprintf(stderr, "%s: unknown command %q\n", name, args[0])
	return ExitUsage
}

func list(value string) []string {
	if value == "" {
		return nil
	}
	return strings.Split(value, ",")
}

func execCommand(ctx context.Context, name string, args []string, stdin io.Reader, stdout, stderr io.Writer) int {
	flags := flag.NewFlagSet(name+" exec", flag.ContinueOnError)
	flags.SetOutput(stderr)
	grantFile := flags.String("grant", "", "a JSON file holding the grant (a policy of the sandbox contract)")
	launchFD := flags.Int("launch-fd", -1, "an inherited descriptor holding the whole launch as JSON")
	statusFD := flags.Int("status-fd", -1, "an inherited descriptor for the status line")
	driver := flags.String("driver", "", "the confinement driver; empty uses the only one available")
	accept := flags.String("accept", "", "classes to run without, comma-separated")
	runner := flags.String("runner", "", "classes the caller enforces itself, comma-separated")
	dir := flags.String("dir", "", "the program's working directory")
	desktopRuntimeDir := flags.String("desktop-runtime-dir", "", "per-desktop socket directory for desktop: own on Linux")
	desktopX11Dir := flags.String("desktop-x11-dir", "", "optional per-desktop X11 socket directory for desktop: own on Linux")
	if err := flags.Parse(args); err != nil {
		return ExitUsage
	}
	given := map[string]bool{}
	flags.Visit(func(f *flag.Flag) { given[f.Name] = true })
	var status *os.File
	if given["status-fd"] {
		var err error
		if status, err = inherited("--status-fd", *statusFD); err != nil {
			fmt.Fprintln(stderr, "cto:", err)
			return 1
		}
	}
	var launch Launch
	switch {
	case given["launch-fd"] && *grantFile == "" && flags.NArg() == 0:
		file, err := inherited("--launch-fd", *launchFD)
		if err != nil {
			fmt.Fprintln(stderr, "cto:", err)
			return 1
		}
		data, err := io.ReadAll(io.LimitReader(file, MaxLaunchBytes+1))
		file.Close()
		if err != nil || len(data) > MaxLaunchBytes || decode(data, &launch) != nil {
			fmt.Fprintf(stderr, "%s exec: the launch is not valid JSON within %d bytes\n", name, MaxLaunchBytes)
			return ExitUsage
		}
	case *grantFile != "" && !given["launch-fd"] && flags.NArg() > 0:
		data, err := os.ReadFile(*grantFile)
		if err != nil {
			fmt.Fprintf(stderr, "%s exec: %v\n", name, err)
			return ExitUsage
		}
		if err := decode(data, &launch.Grant); err != nil {
			fmt.Fprintf(stderr, "%s exec: the grant is not valid JSON: %v\n", name, err)
			return ExitUsage
		}
		launch.Path, launch.Args = flags.Arg(0), flags.Args()[1:]
		launch.Driver, launch.Accept, launch.Runner, launch.Dir = *driver, list(*accept), list(*runner), *dir
		if *desktopRuntimeDir != "" || *desktopX11Dir != "" {
			launch.Desktop = &Desktop{RuntimeDir: *desktopRuntimeDir, X11Dir: *desktopX11Dir}
		}
		names := []string{"PATH"}
		if runtime.GOOS == "windows" {
			names = append(names, "SystemRoot")
		}
		for _, name := range names {
			if value := os.Getenv(name); value != "" {
				launch.Env = append(launch.Env, name+"="+value)
			}
		}
	default:
		fmt.Fprintf(stderr, "usage: %s exec --grant FILE [flags] -- PATH [ARG...] | --launch-fd N\n", name)
		return ExitUsage
	}
	code, err := start(ctx, launch, status, stdin, stdout, stderr)
	if err == nil {
		return code
	}
	if ctx.Err() != nil {
		fmt.Fprintln(stderr, "cto:", ctx.Err())
		return 1
	}
	fmt.Fprintf(stderr, "%s exec: %v\n", name, err)
	if rules.Code(err) != "" {
		return ExitRefused
	}
	if engineCode(err) != "" {
		return ExitExec
	}
	return 1
}

// inherited is a descriptor the caller left open for cto, named by flag.
func inherited(flag string, n int) (*os.File, error) {
	if n < 3 || n > 64 {
		return nil, fmt.Errorf("%s needs a descriptor from 3 to 64", flag)
	}
	if runtime.GOOS == "windows" {
		return nil, errors.New("inherited numeric descriptors are unavailable on Windows")
	}
	file := os.NewFile(uintptr(n), flag)
	if file == nil {
		return nil, fmt.Errorf("descriptor %d: not open", n)
	}
	if _, err := file.Stat(); err != nil {
		return nil, fmt.Errorf("descriptor %d: %w", n, err)
	}
	return file, nil
}

// start runs the launch and returns the program's exit status. An error is a launch that never became the
// program. status gets one line: the report, or the code of a refusal.
func start(ctx context.Context, l Launch, status *os.File, stdin io.Reader, stdout, stderr io.Writer) (int, error) {
	graph, err := processowner.Open()
	if err != nil {
		return 0, err
	}
	defer graph.Close()
	sandbox := map[string]any{"grant": l.Grant, "accept": l.Accept, "runner": l.Runner}
	if l.Driver != "" {
		sandbox["driver"] = l.Driver
	}
	if l.Secrets != nil {
		sandbox["secrets"] = l.Secrets
	}
	if l.Desktop != nil {
		sandbox["desktop"] = l.Desktop
	}
	// The confined child writes the report into a pipe of ours and not to the caller's descriptor, so a
	// program that then fails to start never leaves two lines there.
	var report, written *os.File
	if status != nil {
		if report, written, err = os.Pipe(); err != nil {
			return 0, err
		}
		defer report.Close()
		defer written.Close()
		sandbox["report_fd"] = written.Fd()
	}
	program := exec.Command(l.Path, l.Args...)
	program.Path, program.Err = l.Path, nil // as given: the engine refuses what is not absolute
	program.Env, program.Dir = l.Env, l.Dir
	program.Stdin, program.Stdout, program.Stderr = stdin, stdout, stderr
	process, err := processgraph.StartConfined(graph, program, sandbox)
	err = rules.Error(err)
	if status != nil {
		written.Close()
		line, _ := io.ReadAll(report)
		if code := engineCode(err); len(line) == 0 && code != "" {
			line, _ = json.Marshal(map[string]string{"code": code})
			line = append(line, '\n')
		}
		_, _ = status.Write(line)
		status.Close()
	}
	if err != nil {
		return 0, err
	}
	err = process.Wait(ctx)
	var exit *processgraph.ExitError
	if errors.As(err, &exit) {
		return exit.ExitCode(), nil
	}
	return 0, err
}

// engineCode is the code of a launch the engine refused or the operating system failed, or "".
func engineCode(err error) string {
	if code := rules.Code(err); code != "" {
		return code
	}
	var coded *library.CodeError
	if errors.As(err, &coded) {
		return coded.Name
	}
	return ""
}

func decode(data []byte, out any) error {
	d := json.NewDecoder(bytes.NewReader(data))
	d.DisallowUnknownFields()
	if err := d.Decode(out); err != nil {
		return err
	}
	if d.More() {
		return errors.New("trailing data")
	}
	return nil
}

// capabilities is what one driver enforces on this machine.
type capabilities struct {
	Boundary string             `json:"boundary"`
	Driver   string             `json:"driver,omitempty"`
	Classes  map[string]support `json:"classes"`
}

type support struct {
	Enforced bool   `json:"enforced"`
	Reason   string `json:"reason,omitempty"`
}

func checkCommand(name string, args []string, stdout, stderr io.Writer) int {
	flags := flag.NewFlagSet(name+" check", flag.ContinueOnError)
	flags.SetOutput(stderr)
	asJSON := flags.Bool("json", false, "print the capabilities as JSON")
	if err := flags.Parse(args); err != nil {
		return ExitUsage
	}
	var all []capabilities
	if err := rules.Call("sandbox_drivers", struct{}{}, &all); err != nil {
		fmt.Fprintf(stderr, "%s check: %v\n", name, err)
		return 1
	}
	if *asJSON {
		data, _ := json.Marshal(map[string]any{"drivers": all})
		fmt.Fprintln(stdout, string(data))
		return 0
	}
	if len(all) == 0 {
		fmt.Fprintln(stdout, "no confinement driver on this platform yet")
		return 0
	}
	for _, c := range all {
		var enforced, missing []string
		for class, s := range c.Classes {
			if s.Enforced {
				enforced = append(enforced, class)
			} else {
				missing = append(missing, class+" ("+s.Reason+")")
			}
		}
		sort.Strings(enforced)
		sort.Strings(missing)
		fmt.Fprintf(stdout, "%s (%s)\n  enforces: %s\n  does not: %s\n", c.Driver, c.Boundary, strings.Join(enforced, ", "), strings.Join(missing, ", "))
	}
	return 0
}
