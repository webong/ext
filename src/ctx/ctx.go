// Package ctx is the context manager as a library: Run is the whole command, so the
// installed CTX package and other Go hosts run the same code.
package ctx

import (
	"context"
	"io"

	"github.com/webong/ext/src/ctx/internal/app"
)

// Run executes the ctx command with args (without the program name), writing to
// stdout and stderr, and returns the process exit code.
func Run(args []string, stdout, stderr io.Writer) int {
	return app.Run(args, stdout, stderr)
}

// Version is the version this build of ctx reports.
func Version() string { return app.Version }

// RunContext is Run with caller cancellation for shell and explicit command
// execution. Other commands retain their own operation-specific timeouts.
// Execution uses EXT_PLUGIN_LIBRARY or a registered ext_plugin library; the
// installed Ext host supplies the native library location.
func RunContext(ctx context.Context, args []string, stdout, stderr io.Writer) int {
	return app.RunContext(ctx, args, stdout, stderr)
}
