//go:build windows

package adapter

import (
	"context"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"time"
)

// adapterCommandContext starts program with argv (argv[0] included) and exactly env. With a
// context, cancelling it ends the whole process tree: PowerShell and batch adapters invoke
// native helpers as child processes.
func adapterCommandContext(ctx context.Context, program string, argv, env []string) *exec.Cmd {
	command := exec.Command(program)
	if ctx != nil {
		command = exec.CommandContext(ctx, program)
		command.Cancel = func() error {
			if root := os.Getenv("SystemRoot"); root != "" {
				cleanup, cancel := context.WithTimeout(context.Background(), 2*time.Second)
				defer cancel()
				killer := filepath.Join(root, "System32", "taskkill.exe")
				if err := exec.CommandContext(cleanup, killer, "/T", "/F", "/PID", strconv.Itoa(command.Process.Pid)).Run(); err == nil {
					return nil
				}
			}
			return command.Process.Kill()
		}
		command.WaitDelay = 2 * time.Second
	}
	command.Args, command.Env = argv, env
	return command
}
