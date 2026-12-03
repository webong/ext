package pkgcmd

import (
	"context"
	"crypto/rand"
	"crypto/subtle"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"os/signal"
	"strings"
	"time"

	"github.com/webong/ext/cmd/ext/internal/nativelib"
	"github.com/webong/ext/cmd/ext/internal/nativeplugin"
	plugin "github.com/webong/ext/pkg/ext-go/cgoengine/plugin"

	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/store"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/jsonline"
)

// A command package can use the plugin protocol over a private local connection.
// Its standard streams then retain their ordinary CLI meaning, including binary
// input. This is an ext command transport, not a new plugin engine backend.
func runSocket(installed store.Installed, declared Declared, reverse *plugin.ReverseOptions, args []string, stdout, stderr io.Writer) int {
	name := declared.Name
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt)
	defer stop()
	dir, _ := os.Getwd()
	guest, err := openSocket(ctx, installed, socketLaunch{
		dir: dir, stdin: os.Stdin, stdout: stdout, stderr: stderr, args: args, fdFlags: declared.FDFlags, reverse: reverse,
	})
	if err != nil {
		fmt.Fprintf(stderr, "ext: %s: %v\n", name, err)
		return 1
	}
	defer guest.close()
	payload, err := json.Marshal(request{Command: name, Args: args, Dir: dir})
	if err != nil {
		fmt.Fprintf(stderr, "ext: %s: %v\n", name, err)
		return 1
	}
	ref := plugin.ContractRef{Name: Contract, Version: Version}
	raw, err := guest.session.Call(ctx, ref, Operation, payload)
	if err != nil {
		// A downstream command such as `grep -q` may close stdout as soon as
		// it finds a match. The product guest then receives SIGPIPE, just as a
		// direct CLI would; avoid turning that expected pipeline exit into a
		// misleading plugin protocol diagnostic.
		if errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF) {
			finished := make(chan error, 1)
			go func() { finished <- guest.cmd.Wait() }()
			select {
			case exit := <-finished:
				guest.waited = true
				if brokenPipeExit(exit) {
					return 141
				}
			case <-time.After(200 * time.Millisecond):
				_ = guest.cmd.Process.Kill()
				<-finished
				guest.waited = true
			}
		}
		fmt.Fprintf(stderr, "ext: %s: %v\n", name, err)
		return 1
	}
	var result response
	if err := json.Unmarshal(raw, &result); err != nil {
		fmt.Fprintf(stderr, "ext: %s: %v\n", name, err)
		return 1
	}
	return result.Exit
}

// socketLaunch is how one guest process of a package is started.
type socketLaunch struct {
	dir            string
	stdin          io.Reader
	stdout, stderr io.Writer
	args, fdFlags  []string
	reverse        *plugin.ReverseOptions
}

// socketGuest is a started guest process and its open session.
type socketGuest struct {
	cmd      *exec.Cmd
	listener net.Listener
	conn     net.Conn
	session  *plugin.Session
	files    []*os.File
	waited   bool
}

// openSocket verifies installed, starts its executable and opens a session over a
// private loopback connection authenticated by a per-launch token. The caller
// closes the guest.
func openSocket(ctx context.Context, installed store.Installed, launch socketLaunch) (*socketGuest, error) {
	if err := installed.Verify(); err != nil {
		return nil, err
	}
	path, err := installed.Executable()
	if err != nil {
		return nil, err
	}
	enginePath, err := nativeplugin.Path()
	if err != nil {
		return nil, err
	}
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		return nil, err
	}
	guest := &socketGuest{listener: listener}
	fail := func(err error) (*socketGuest, error) {
		guest.close()
		return nil, err
	}
	var secret [32]byte
	if _, err = rand.Read(secret[:]); err != nil {
		return fail(err)
	}
	token := hex.EncodeToString(secret[:])
	cmd := exec.Command(path)
	cmd.Dir = launch.dir
	cmd.Stdin, cmd.Stdout, cmd.Stderr = launch.stdin, launch.stdout, launch.stderr
	cmd.Env = commandEnvironment(listener.Addr().String(), token, installed, enginePath)
	guest.files, err = attachFDs(cmd, launch.args, launch.fdFlags)
	if err != nil {
		return fail(err)
	}
	if err = cmd.Start(); err != nil {
		return fail(err)
	}
	guest.cmd = cmd
	connectCtx, cancel := context.WithTimeout(ctx, 10*time.Second)
	defer cancel()
	guest.conn, err = acceptGuest(connectCtx, listener, token)
	if err != nil {
		return fail(err)
	}
	guest.session, err = plugin.Open(connectCtx, installed.Manifest.Descriptor, plugin.Options{
		Verify: func(context.Context, plugin.Descriptor) error { return installed.Verify() },
		Connect: func(context.Context, plugin.Descriptor) (plugin.Backend, error) {
			return jsonline.NewClient(guest.conn), nil
		},
		Authorize: func(context.Context, plugin.Request) error { return nil },
		Reverse:   launch.reverse,
	})
	if err != nil {
		return fail(err)
	}
	return guest, nil
}

func (g *socketGuest) close() {
	if g.session != nil {
		g.session.Abort()
	}
	if g.conn != nil {
		_ = g.conn.Close()
	}
	if g.cmd != nil && !g.waited {
		_ = g.cmd.Process.Kill()
		_ = g.cmd.Wait()
		g.waited = true
	}
	_ = g.listener.Close()
	for _, file := range g.files {
		_ = file.Close()
	}
	g.files = nil
}

func commandEnvironment(address, token string, installed store.Installed, enginePath string) []string {
	env := make([]string, 0, len(os.Environ())+4)
	for _, item := range os.Environ() {
		if !strings.HasPrefix(item, "EXT_COMMAND_") && !strings.HasPrefix(item, "EXT_PLUGIN_LIBRARY=") {
			env = append(env, item)
		}
	}
	if os.Getenv(nativelib.Ledger.Env) == "" {
		if path, err := nativelib.Resolve(nativelib.Ledger); err == nil {
			env = append(env, nativelib.Ledger.Env+"="+path)
		}
	}
	hostExecutable, _ := os.Executable()
	env = append(env,
		"EXT_PLUGIN_LIBRARY="+enginePath,
		"EXT_COMMAND_ADDR="+address,
		"EXT_COMMAND_TOKEN="+token,
		"EXT_COMMAND_ID="+installed.Name(),
		"EXT_COMMAND_REVISION="+installed.Manifest.Descriptor.Identity.Revision,
		"EXT_COMMAND_VERSION="+installed.Version(),
	)
	if installed.Name() == "ext/ctx" {
		env = append(env, "EXT_HOST_EXECUTABLE="+hostExecutable, "EXT_PRODUCT_PREFIX=ctx")
	}
	return env
}

func acceptGuest(ctx context.Context, listener net.Listener, token string) (net.Conn, error) {
	go func() { <-ctx.Done(); _ = listener.Close() }()
	for {
		conn, err := listener.Accept()
		if err != nil {
			if ctx.Err() != nil {
				return nil, ctx.Err()
			}
			return nil, err
		}
		_ = conn.SetReadDeadline(time.Now().Add(time.Second))
		var supplied [65]byte
		_, err = io.ReadFull(conn, supplied[:])
		_ = conn.SetReadDeadline(time.Time{})
		if err == nil && supplied[64] == '\n' && subtle.ConstantTimeCompare(supplied[:64], []byte(token)) == 1 {
			return conn, nil
		}
		_ = conn.Close()
		if errors.Is(ctx.Err(), context.DeadlineExceeded) {
			return nil, ctx.Err()
		}
	}
}
