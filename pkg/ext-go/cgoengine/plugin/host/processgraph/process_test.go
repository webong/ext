package processgraph

import (
	"bytes"
	"context"
	"errors"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"testing"
	"time"
)

func nativeGraph(t *testing.T) *library.Object {
	t.Helper()
	path := os.Getenv("EXT_PLUGIN_LIBRARY")
	if path == "" {
		t.Skip("requires EXT_PLUGIN_LIBRARY")
	}
	native, e := library.Open(path)
	if e != nil {
		t.Fatal(e)
	}
	api, e := library.BindInterface(native, "ext_plugin", 1)
	if e != nil {
		t.Fatal(e)
	}
	lib, e := library.Describe(api)
	if e != nil {
		t.Fatal(e)
	}
	g, e := lib.Open("execution_graph", map[string]any{"mode": "commands"}, nil)
	if e != nil {
		t.Fatal(e)
	}
	t.Cleanup(func() { g.Close() })
	return g
}
func TestCommandNodes(t *testing.T) {
	g := nativeGraph(t)
	t.Run("binary-stdio", func(t *testing.T) {
		data := bytes.Repeat([]byte{0, 1, 255, 10}, 32768)
		cmd := helper("cat")
		cmd.Stdin = bytes.NewReader(data)
		var out bytes.Buffer
		cmd.Stdout = &out
		if e := Run(context.Background(), g, cmd); e != nil {
			t.Fatal(e)
		}
		if !bytes.Equal(data, out.Bytes()) {
			t.Fatal("pipeline changed bytes")
		}
	})
	t.Run("exit", func(t *testing.T) {
		var exit *ExitError
		e := Run(context.Background(), g, helper("exit"))
		if !errors.As(e, &exit) || exit.Code != 17 {
			t.Fatalf("%v", e)
		}
	})
	t.Run("cancellation", func(t *testing.T) {
		ctx, cancel := context.WithTimeout(context.Background(), 100*time.Millisecond)
		defer cancel()
		e := Run(ctx, g, helper("wait"))
		if !errors.Is(e, context.DeadlineExceeded) {
			t.Fatal(e)
		}
	})
	t.Run("extra-file", func(t *testing.T) {
		if runtime.GOOS == "windows" {
			t.Skip("POSIX descriptor mapping")
		}
		rd, wr, e := os.Pipe()
		if e != nil {
			t.Fatal(e)
		}
		defer rd.Close()
		defer wr.Close()
		wr.Write([]byte("extra"))
		wr.Close()
		cmd := exec.Command("/bin/sh", "-c", "cat <&3")
		cmd.ExtraFiles = []*os.File{rd}
		var out bytes.Buffer
		cmd.Stdout = &out
		if e := Run(context.Background(), g, cmd); e != nil {
			t.Fatal(e)
		}
		if out.String() != "extra" {
			t.Fatal(out.String())
		}
	})
	t.Run("start-failure", func(t *testing.T) {
		if e := Run(context.Background(), g, exec.Command(filepath.Join(t.TempDir(), "missing"))); e == nil {
			t.Fatal("missing executable started")
		}
	})
	t.Run("writer-error", func(t *testing.T) {
		c := helper("cat")
		c.Stdin = bytes.NewReader([]byte("data"))
		c.Stdout = failedWriter{}
		if e := Run(context.Background(), g, c); !errors.Is(e, errWriter) {
			t.Fatalf("lost output failure: %v", e)
		}
	})
	t.Run("closed", func(t *testing.T) {
		g.Close()
		if e := Run(context.Background(), g, helper("exit")); e == nil {
			t.Fatal("started after close")
		}
	})
}

func helper(mode string) *exec.Cmd {
	cmd := exec.Command(os.Args[0], "-test.run=^TestCommandNodeHelper$")
	cmd.Env = append(os.Environ(), "EXT_PROCESS_HELPER="+mode)
	return cmd
}
func TestCommandNodeHelper(t *testing.T) {
	switch os.Getenv("EXT_PROCESS_HELPER") {
	case "cat":
		_, e := io.Copy(os.Stdout, os.Stdin)
		if e != nil {
			os.Exit(2)
		}
		os.Exit(0)
	case "exit":
		os.Exit(17)
	case "wait":
		time.Sleep(time.Minute)
		os.Exit(0)
	}
}

var errWriter = errors.New("writer failed")

type failedWriter struct{}

func (failedWriter) Write([]byte) (int, error) { return 0, errWriter }

func TestCommandPipe(t *testing.T) {
	g := nativeGraph(t)
	p, err := StartPipe(g, helper("cat"))
	if err != nil {
		t.Fatal(err)
	}
	defer p.Close()
	payload := bytes.Repeat([]byte{0, 255, 10, 1}, 4096)
	written := make(chan error, 1)
	go func() { _, err := p.Write(payload); written <- err }()
	got := make([]byte, len(payload))
	if _, err = io.ReadFull(p, got); err != nil {
		t.Fatal(err)
	}
	if err = <-written; err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(got, payload) {
		t.Fatal("pipe changed bytes")
	}
	if err = p.Close(); err != nil {
		t.Fatal(err)
	}
	if err = p.Close(); err != nil {
		t.Fatal(err)
	}
	if _, err = StartPipe(g, nil); err == nil {
		t.Fatal("accepted nil launch")
	}
}
