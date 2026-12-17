//go:build !windows

package adapter

import (
	"context"
	"os"
	"os/exec"
	"syscall"
	"time"
)

// adapterCommandContext starts program with argv (argv[0] included) and exactly env. With a
// context, cancelling it kills the invocation's own process group: a shell adapter can spawn
// credential or database helpers, and they must not outlive a query.
func adapterCommandContext(ctx context.Context, program string, argv, env []string) *exec.Cmd {
	command := exec.Command(program)
	if ctx != nil {
		command = exec.CommandContext(ctx, program)
		command.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}
		command.Cancel = func() error {
			err := syscall.Kill(-command.Process.Pid, syscall.SIGKILL)
			if err == syscall.ESRCH {
				return os.ErrProcessDone
			}
			return err
		}
		command.WaitDelay = 2 * time.Second
	}
	command.Args, command.Env = argv, env
	return command
}
