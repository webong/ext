//go:build linux

package confine

import (
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"syscall"

	"golang.org/x/sys/unix"

	"github.com/webong/ext/src/cto/sandbox"
)

const (
	nsProbeEnv  = "_EXT_CTO_NS_PROBE"
	nsReexecEnv = "_EXT_CTO_NS_STAGE2"
)

type nsStage2 struct {
	Launch          Launch         `json:"launch"`
	Report          sandbox.Report `json:"report"`
	Env             []string       `json:"env"`
	HostRuntimeDirs []string       `json:"host_runtime_dirs,omitempty"`
}

// init intercepts the internal namespace probe and stage-2 helper invocations before main or
// TestMain runs. Because Go binaries are always multi-threaded once initialized, unshare(2)
// with CLONE_NEWUSER fails with EINVAL; cloning via SysProcAttr.Cloneflags enters the user,
// mount and network namespaces in the single-threaded post-fork child before Go starts.
func init() {
	switch {
	case os.Getenv(nsProbeEnv) == "1":
		os.Exit(runDesktopNamespaceProbe())
	case os.Getenv(nsReexecEnv) == "1":
		runDesktopStage2()
	}
}

var (
	nsProbeOnce     sync.Once
	nsProbeEnforced bool
	nsProbeReason   string
)

// probeDesktopNamespaces checks whether this host lets an unprivileged process create private
// user, mount and network namespaces and perform mounts inside them. On distributions such as
// Ubuntu 23.10+ with AppArmor userns restrictions, clone succeeds but mount fails with EACCES
// or EPERM; the probe catches that and reports ReasonPermission rather than falling back.
func probeDesktopNamespaces() (bool, string) {
	nsProbeOnce.Do(func() {
		nsProbeEnforced, nsProbeReason = execDesktopNamespaceProbe()
	})
	return nsProbeEnforced, nsProbeReason
}

func execDesktopNamespaceProbe() (bool, string) {
	uid, gid := os.Getuid(), os.Getgid()
	cmd := exec.Command("/proc/self/exe")
	cmd.Env = []string{nsProbeEnv + "=1"}
	cmd.SysProcAttr = &syscall.SysProcAttr{
		Cloneflags:  syscall.CLONE_NEWUSER | syscall.CLONE_NEWNS | syscall.CLONE_NEWNET,
		UidMappings: []syscall.SysProcIDMap{{ContainerID: uid, HostID: uid, Size: 1}},
		GidMappings: []syscall.SysProcIDMap{{ContainerID: gid, HostID: gid, Size: 1}},
	}
	err := cmd.Run()
	if err == nil {
		return true, ""
	}
	if errors.Is(err, os.ErrPermission) || errors.Is(err, syscall.EPERM) || errors.Is(err, syscall.EACCES) {
		return false, sandbox.ReasonPermission
	}
	var exitErr *exec.ExitError
	if errors.As(err, &exitErr) && exitErr.ExitCode() == 2 {
		return false, sandbox.ReasonPermission
	}
	return false, sandbox.ReasonUnsupported
}

func runDesktopNamespaceProbe() int {
	if err := unix.Mount("", "/", "", unix.MS_REC|unix.MS_PRIVATE, ""); err != nil {
		if errors.Is(err, unix.EPERM) || errors.Is(err, unix.EACCES) {
			return 2
		}
		return 3
	}
	dir, err := os.MkdirTemp("", "cto-ns-probe-*")
	if err != nil {
		return 3
	}
	defer os.RemoveAll(dir)
	if err := unix.Mount("tmpfs", dir, "tmpfs", unix.MS_NOSUID|unix.MS_NODEV|unix.MS_NOEXEC, "size=4k,mode=0555"); err != nil {
		if errors.Is(err, unix.EPERM) || errors.Is(err, unix.EACCES) {
			return 2
		}
		return 3
	}
	_ = unix.Unmount(dir, unix.MNT_DETACH)
	return 0
}

func (landlock) runIsolated(p plan, status io.Writer) (int, error, bool) {
	if !driverEnforcesDesktopOwn(p) {
		return 0, nil, false
	}
	code, err := runInDesktopNamespace(p, status)
	return code, err, true
}

func runInDesktopNamespace(p plan, status io.Writer) (int, error) {
	rLaunch, wLaunch, err := os.Pipe()
	if err != nil {
		writeStatus(status, Status{Code: Code(ErrDriver)})
		return 0, fmt.Errorf("%w: pipe", ErrDriver)
	}
	rStatus, wStatus, err := os.Pipe()
	if err != nil {
		rLaunch.Close()
		wLaunch.Close()
		writeStatus(status, Status{Code: Code(ErrDriver)})
		return 0, fmt.Errorf("%w: pipe", ErrDriver)
	}
	rAck, wAck, err := os.Pipe()
	if err != nil {
		rLaunch.Close()
		wLaunch.Close()
		rStatus.Close()
		wStatus.Close()
		writeStatus(status, Status{Code: Code(ErrDriver)})
		return 0, fmt.Errorf("%w: pipe", ErrDriver)
	}

	cloneFlags := uintptr(syscall.CLONE_NEWUSER | syscall.CLONE_NEWNS)
	if p.Grant.Network.Mode != sandbox.NetworkOpen {
		cloneFlags |= syscall.CLONE_NEWNET
	}
	uid, gid := os.Getuid(), os.Getgid()
	cmd := exec.Command("/proc/self/exe")
	cmd.Env = []string{nsReexecEnv + "=1"}
	cmd.Stdin = os.Stdin
	cmd.Stdout = os.Stdout
	cmd.Stderr = os.Stderr
	cmd.ExtraFiles = []*os.File{rLaunch, wStatus, rAck}
	cmd.SysProcAttr = &syscall.SysProcAttr{
		Cloneflags:  cloneFlags,
		UidMappings: []syscall.SysProcIDMap{{ContainerID: uid, HostID: uid, Size: 1}},
		GidMappings: []syscall.SysProcIDMap{{ContainerID: gid, HostID: gid, Size: 1}},
	}
	if err := cmd.Start(); err != nil {
		rLaunch.Close()
		wLaunch.Close()
		rStatus.Close()
		wStatus.Close()
		rAck.Close()
		wAck.Close()
		writeStatus(status, Status{Code: Code(ErrDriver)})
		return 0, fmt.Errorf("%w: desktop namespace start: %v", ErrDriver, err)
	}
	// Close child ends in the parent so reads observe EOF promptly.
	rLaunch.Close()
	wStatus.Close()
	rAck.Close()

	payload, err := json.Marshal(nsStage2{
		Launch:          p.Launch,
		Report:          p.report,
		Env:             p.env,
		HostRuntimeDirs: collectHostRuntimeDirs(uid),
	})
	if err != nil {
		wLaunch.Close()
		rStatus.Close()
		wAck.Close()
		_ = cmd.Wait()
		writeStatus(status, Status{Code: Code(ErrDriver)})
		return 0, fmt.Errorf("%w: marshal desktop launch", ErrDriver)
	}
	_, writeErr := wLaunch.Write(payload)
	wLaunch.Close()
	if writeErr != nil {
		rStatus.Close()
		wAck.Close()
		_ = cmd.Wait()
		writeStatus(status, Status{Code: Code(ErrDriver)})
		return 0, fmt.Errorf("%w: write desktop launch", ErrDriver)
	}

	statusBytes, _ := io.ReadAll(io.LimitReader(rStatus, 1<<20))
	rStatus.Close()
	if status != nil && len(statusBytes) > 0 {
		_, _ = status.Write(statusBytes)
	}
	// Signal stage 2 that status has been forwarded before execve runs.
	wAck.Close()

	waitErr := cmd.Wait()
	var reported Status
	if len(statusBytes) == 0 || json.Unmarshal(statusBytes, &reported) != nil {
		return 0, fmt.Errorf("%w: desktop namespace helper exited without status", ErrDriver)
	}
	if reported.Code != "" {
		return 0, fmt.Errorf("%w: desktop namespace confinement (%s)", ErrDriver, reported.Code)
	}
	if waitErr == nil {
		return 0, nil
	}
	var exitErr *exec.ExitError
	if errors.As(waitErr, &exitErr) {
		return exitErr.ExitCode(), nil
	}
	return 0, fmt.Errorf("%w: wait: %v", ErrDriver, waitErr)
}

func runDesktopStage2() {
	_ = os.Unsetenv(nsReexecEnv)
	launchFile := os.NewFile(3, "launch")
	statusFile := os.NewFile(4, "status")
	ackFile := os.NewFile(5, "ack")
	unix.CloseOnExec(3)
	unix.CloseOnExec(4)
	unix.CloseOnExec(5)

	fail := func(err error) {
		writeStatus(statusFile, Status{Code: Code(err)})
		statusFile.Close()
		ackFile.Close()
		os.Exit(126)
	}

	data, err := io.ReadAll(io.LimitReader(launchFile, 4<<20))
	launchFile.Close()
	if err != nil {
		fail(ErrDriver)
	}
	var s2 nsStage2
	if err := json.Unmarshal(data, &s2); err != nil {
		fail(ErrDriver)
	}
	p := plan{Launch: s2.Launch, report: s2.Report, env: s2.Env}
	if err := setupDesktopMounts(p.Desktop, s2.HostRuntimeDirs); err != nil {
		fail(err)
	}
	if err := (landlock{}).confine(p); err != nil {
		fail(err)
	}
	report := p.report
	writeStatus(statusFile, Status{Report: &report})
	statusFile.Close()

	// Wait for the parent to forward the status line before execve so guest output on stderr
	// never races ahead of the status line.
	var buf [1]byte
	_, _ = ackFile.Read(buf[:])
	ackFile.Close()

	_, _ = start(p)
	os.Exit(126)
}

func collectHostRuntimeDirs(uid int) []string {
	seen := map[string]bool{}
	var dirs []string
	add := func(dir string) {
		if dir == "" || !filepath.IsAbs(dir) {
			return
		}
		clean := filepath.Clean(dir)
		if clean == "/" || seen[clean] {
			return
		}
		if st, err := os.Stat(clean); err == nil && st.IsDir() {
			seen[clean] = true
			dirs = append(dirs, clean)
		}
	}
	add(os.Getenv("XDG_RUNTIME_DIR"))
	add(fmt.Sprintf("/run/user/%d", uid))
	return dirs
}

// setupDesktopMounts isolates host runtime and X11 socket directories inside the private mount
// namespace. It masks host runtime directories with empty read-only tmpfs mounts (refusing if
// the desktop's own RuntimeDir sits inside one) and binds X11Dir (or masks with an empty tmpfs)
// over /tmp/.X11-unix.
func setupDesktopMounts(desktop *DesktopIsolation, hostRuntimeDirs []string) error {
	if desktop == nil || desktop.RuntimeDir == "" {
		return fmt.Errorf("%w: missing desktop runtime dir", ErrDriver)
	}
	if err := unix.Mount("", "/", "", unix.MS_REC|unix.MS_PRIVATE, ""); err != nil {
		return fmt.Errorf("%w: mount private root", ErrDriver)
	}
	runDir := resolveOrClean(desktop.RuntimeDir)
	if st, err := os.Stat(runDir); err != nil || !st.IsDir() {
		return fmt.Errorf("%w: desktop runtime dir unavailable", ErrDriver)
	}
	for _, hostDir := range hostRuntimeDirs {
		resolvedHost := resolveOrClean(hostDir)
		if pathWithin(runDir, resolvedHost) {
			return fmt.Errorf("%w: desktop runtime dir must not reside inside host runtime dir", ErrDriver)
		}
		if desktop.X11Dir != "" && pathWithin(resolveOrClean(desktop.X11Dir), resolvedHost) {
			return fmt.Errorf("%w: desktop x11 dir must not reside inside host runtime dir", ErrDriver)
		}
		if err := unix.Mount("tmpfs", hostDir, "tmpfs", unix.MS_NOSUID|unix.MS_NODEV|unix.MS_NOEXEC, "size=4k,mode=0555"); err != nil {
			return fmt.Errorf("%w: mask host runtime dir", ErrDriver)
		}
	}
	if st, err := os.Stat("/tmp/.X11-unix"); err == nil && st.IsDir() {
		if desktop.X11Dir != "" {
			if err := unix.Mount(desktop.X11Dir, "/tmp/.X11-unix", "", unix.MS_BIND, ""); err != nil {
				return fmt.Errorf("%w: bind desktop x11 dir", ErrDriver)
			}
		} else {
			if err := unix.Mount("tmpfs", "/tmp/.X11-unix", "tmpfs", unix.MS_NOSUID|unix.MS_NODEV|unix.MS_NOEXEC, "size=4k,mode=0555"); err != nil {
				return fmt.Errorf("%w: mask host x11 dir", ErrDriver)
			}
		}
	}
	return nil
}

func resolveOrClean(p string) string {
	if resolved, err := filepath.EvalSymlinks(p); err == nil {
		return filepath.Clean(resolved)
	}
	return filepath.Clean(p)
}

func pathWithin(target, parent string) bool {
	if target == parent {
		return true
	}
	prefix := strings.TrimSuffix(parent, "/") + "/"
	return strings.HasPrefix(target, prefix)
}
