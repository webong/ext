// Package ctn is the content manager as a library: Run is the whole command, so the
// installed CTN package and other Go hosts run the same code.
package ctn

import (
	"context"
	"io"

	"github.com/webong/ext/src/ctn/internal/app"
)

// Run executes the ctn command with args (without the program name), writing to
// stdout and stderr, and returns the process exit code.
func Run(args []string, stdout, stderr io.Writer) int {
	return app.Run(args, stdout, stderr)
}

// RunContext is Run with the context of the host's call. A host that routes
// cto.admission/v1 to CTO attaches its reverse caller to ctx (plugin.WithReverse);
// without one, ctn verify reports content as unverified.
func RunContext(ctx context.Context, args []string, stdout, stderr io.Writer) int {
	return app.RunContext(ctx, args, stdout, stderr)
}

// Version is the version this build of ctn reports.
func Version() string { return app.Version }
