//go:build linux

package confine

import (
	"bufio"
	"bytes"
	"encoding/json"
	"fmt"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"slices"
	"strings"
	"testing"

	"golang.org/x/sys/unix"

	"github.com/webong/ext/src/cto/sandbox"
)

// platformGuest performs the Linux-only guest operations.
func platformGuest(args []string) (error, bool) {
	switch args[0] {
	case "unix":
		c, err := net.Dial("unix", args[1])
		if err == nil {
			c.Close()
		}
		return err, true
	case "abstract":
		c, err := net.Dial("unix", "@"+args[1])
		if err == nil {
			c.Close()
		}
		return err, true
	case "socketpair":
		fds, err := unix.Socketpair(unix.AF_UNIX, unix.SOCK_STREAM|unix.SOCK_CLOEXEC, 0)
		if err == nil {
			unix.Close(fds[0])
			unix.Close(fds[1])
		}
		return err, true
	case "unshare":
		return unix.Unshare(unix.CLONE_NEWUSER), true
	}
	return nil, false
}

// Seccomp closes what Landlock does not: a named Unix socket inside a granted directory is
// still unreachable without network, and the high-risk calls fail whatever the grant.
func TestLinuxSeccomp(t *testing.T) {
	available(t)
	readable, writable := resolved(t, t.TempDir()), resolved(t, t.TempDir())
	socket := filepath.Join(writable, "daemon.sock")
	listener, err := net.Listen("unix", socket)
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()
	go func() {
		for {
			c, err := listener.Accept()
			if err != nil {
				return
			}
			c.Close()
		}
	}()
	if err := os.WriteFile(filepath.Join(readable, "f"), []byte("data"), 0o600); err != nil {
		t.Fatal(err)
	}
	grant := baseGrant(t, readable, writable)
	launch := Launch{Grant: grant, Runner: []string{"lifecycle.fresh"}}
	open := grant
	open.Network = sandbox.Network{Mode: sandbox.NetworkOpen}
	openLaunch := Launch{Grant: open, Runner: []string{"lifecycle.fresh"}}
	cases := []struct {
		name   string
		launch Launch
		args   []string
		want   string
	}{
		{"cannot reach a granted Unix socket without network", launch, []string{"unix", socket}, "refused"},
		{"reaches it with an open network", openLaunch, []string{"unix", socket}, "ok"},
		{"may still make a socket pair", launch, []string{"socketpair"}, "ok"},
		{"cannot make a namespace", launch, []string{"unshare"}, "refused"},
		{"cannot make a namespace with everything granted", openLaunch, []string{"unshare"}, "refused"},
	}
	for _, c := range cases {
		t.Run(c.name, func(t *testing.T) {
			status, out := run(t, c.launch, c.args...)
			if status.Report == nil || status.Report.Driver != "landlock" {
				t.Fatalf("status %+v", status)
			}
			if out != c.want {
				t.Errorf("guest printed %q, want %q", out, c.want)
			}
		})
	}
}

// The filter must kill a call made through another architecture's table and allow threads
// while it refuses new processes.
func TestSeccompFilterShape(t *testing.T) {
	if seccompArch == 0 {
		t.Skip("no seccomp filter for this architecture")
	}
	f := seccompFilter(sandbox.Policy{})
	if f[0].K != 4 || f[1].K != seccompArch || f[2].K != unix.SECCOMP_RET_KILL_PROCESS {
		t.Fatalf("the filter does not check the architecture first: %+v", f[:3])
	}
	if last := f[len(f)-1]; last.K != unix.SECCOMP_RET_ALLOW {
		t.Fatalf("the filter does not end by allowing: %+v", last)
	}
	refused := func(f []unix.SockFilter, nr uint32) bool {
		for i, ins := range f[:len(f)-1] {
			if ins.Code == unix.BPF_JMP|unix.BPF_JEQ|unix.BPF_K && ins.K == nr && f[i+1].K&unix.SECCOMP_RET_ACTION_FULL == unix.SECCOMP_RET_ERRNO {
				return true
			}
		}
		return false
	}
	if !refused(f, unix.SYS_SOCKET) || !refused(f, unix.SYS_CLONE3) || !refused(f, unix.SYS_PTRACE) {
		t.Error("a default grant must refuse socket, clone3 and ptrace")
	}
	g := seccompFilter(sandbox.Policy{Network: sandbox.Network{Mode: sandbox.NetworkOpen}, Process: sandbox.ProcessPolicy{Children: true}})
	if refused(g, unix.SYS_SOCKET) || refused(g, unix.SYS_CLONE3) || !refused(g, unix.SYS_PTRACE) {
		t.Error("an open network with children must allow socket and clone3 but still refuse ptrace")
	}
	d := seccompFilter(sandbox.Policy{Network: sandbox.Network{Mode: sandbox.NetworkNone}, Desktop: sandbox.Desktop{Mode: sandbox.DesktopOwn}})
	if refused(d, unix.SYS_SOCKET) {
		t.Error("desktop.own with network.none must inspect socket domain instead of refusing every socket unconditionally")
	}
	if !refused(d, unix.SYS_CLONE3) || !refused(d, unix.SYS_PTRACE) || !refused(d, unix.SYS_UNSHARE) {
		t.Error("desktop.own must still refuse clone3, ptrace and unshare")
	}
	hasAFUnixCheck := false
	for i := 0; i+4 < len(d); i++ {
		if d[i].Code == unix.BPF_JMP|unix.BPF_JEQ|unix.BPF_K && d[i].K == unix.SYS_SOCKET &&
			d[i+4].Code == unix.BPF_JMP|unix.BPF_JEQ|unix.BPF_K && d[i+4].K == unix.AF_UNIX {
			hasAFUnixCheck = true
			break
		}
	}
	if !hasAFUnixCheck {
		t.Error("desktop.own with network.none must gate SYS_SOCKET on AF_UNIX")
	}
}

func TestLinuxDesktopNamespace(t *testing.T) {
	available(t)
	caps := (landlock{}).Capabilities()
	support := caps.Classes["desktop.own"]
	readable, writable := resolved(t, t.TempDir()), resolved(t, t.TempDir())
	desktopRun := resolved(t, t.TempDir())
	grant := baseGrant(t, readable, writable)
	grant.Desktop = sandbox.Desktop{Mode: sandbox.DesktopOwn}

	if !support.Enforced {
		if support.Reason != sandbox.ReasonPermission && support.Reason != sandbox.ReasonUnsupported {
			t.Fatalf("desktop.own unsupported reason = %q, want permission or unsupported", support.Reason)
		}
		l := Launch{
			Grant:   grant,
			Runner:  []string{"lifecycle.fresh"},
			Path:    resolved(t, os.Args[0]),
			Desktop: &DesktopIsolation{RuntimeDir: desktopRun},
		}
		if _, err := Prepare(l); Code(err) != "unsupported" {
			t.Fatalf("desktop.own without namespace support should fail closed with unsupported, got %q (%v)", Code(err), err)
		}
		t.Skipf("unprivileged user/mount namespaces unavailable on this host (%s); fail-closed verified", support.Reason)
	}

	// Missing DesktopIsolation must be rejected before exec when the driver enforces desktop.own.
	if _, err := Prepare(Launch{Grant: grant, Runner: []string{"lifecycle.fresh"}, Path: resolved(t, os.Args[0])}); Code(err) != "invalid" {
		t.Fatalf("missing DesktopIsolation = %q, want invalid", Code(err))
	}

	hostRun := resolved(t, t.TempDir())
	t.Setenv("XDG_RUNTIME_DIR", hostRun)

	hostSock := filepath.Join(hostRun, "wayland-0")
	desktopSock := filepath.Join(desktopRun, "wayland-0")
	abstractName := fmt.Sprintf("ext-cto-host-abstract-%d", os.Getpid())

	listenUnix := func(addr string) net.Listener {
		t.Helper()
		ln, err := net.Listen("unix", addr)
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { ln.Close() })
		go func() {
			for {
				c, err := ln.Accept()
				if err != nil {
					return
				}
				c.Close()
			}
		}()
		return ln
	}
	listenUnix(hostSock)
	listenUnix(desktopSock)
	listenUnix("@" + abstractName)

	tcpLn, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer tcpLn.Close()

	outside := resolved(t, t.TempDir())
	if err := os.WriteFile(filepath.Join(outside, "secret"), []byte("no"), 0o600); err != nil {
		t.Fatal(err)
	}

	launch := Launch{
		Grant:   grant,
		Runner:  []string{"lifecycle.fresh"},
		Desktop: &DesktopIsolation{RuntimeDir: desktopRun},
	}
	runWithHostEnv := func(args ...string) (Status, string) {
		t.Helper()
		self := resolved(t, os.Args[0])
		l := launch
		l.Path = self
		l.Args = args
		l.Env = append(l.Env, "EXT_CONFINE_ROLE=guest")
		encoded, _ := json.Marshal(l)
		cmd := exec.Command(self)
		cmd.Env = []string{
			"EXT_CONFINE_ROLE=launch",
			"EXT_CONFINE_LAUNCH=" + string(encoded),
			"XDG_RUNTIME_DIR=" + hostRun,
		}
		var stdout, stderr bytes.Buffer
		cmd.Stdout, cmd.Stderr = &stdout, &stderr
		_ = cmd.Run()
		var status Status
		line, _, _ := bufio.NewReader(bytes.NewReader(stderr.Bytes())).ReadLine()
		if err := json.Unmarshal(line, &status); err != nil {
			t.Fatalf("no status line: %q (stdout %q)", stderr.String(), stdout.String())
		}
		return status, strings.TrimSpace(stdout.String())
	}

	cases := []struct {
		name string
		args []string
		want string
	}{
		{"reaches desktop unix socket", []string{"unix", desktopSock}, "ok"},
		{"cannot reach host runtime unix socket", []string{"unix", hostSock}, "refused"},
		{"cannot reach host abstract unix socket", []string{"abstract", abstractName}, "refused"},
		{"cannot reach tcp network", []string{"connect", tcpLn.Addr().String()}, "refused"},
		{"cannot read outside landlock grant", []string{"read", filepath.Join(outside, "secret")}, "refused"},
	}
	for _, c := range cases {
		t.Run(c.name, func(t *testing.T) {
			status, out := runWithHostEnv(c.args...)
			if status.Report == nil || status.Report.Driver != "landlock" || status.Report.Boundary != sandbox.Confined {
				t.Fatalf("status %+v", status)
			}
			if !slices.Contains(status.Report.Enforced, "desktop.own") {
				t.Fatalf("desktop.own not in enforced: %v", status.Report.Enforced)
			}
			if out != c.want {
				t.Errorf("guest printed %q, want %q", out, c.want)
			}
		})
	}
}
