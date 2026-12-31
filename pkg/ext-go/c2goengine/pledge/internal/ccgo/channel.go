//go:build ext_c2go && ((darwin && amd64) || (darwin && arm64) || (linux && amd64) || (linux && arm64))

package ccgo

import (
	"io"
	"os"
	"os/exec"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
	"unsafe"

	"modernc.org/libc"
)

// The channel layer under the host (lib/pledge/src/channel.h) in Go: one child process and the byte
// stream to it. host.c owns the protocol, deadlines and state; this only spawns the child, moves
// bytes with the nonblocking contract the host expects, and kills or reaps it.

const (
	channelBufferSize = 64 << 10
)

// launch mirrors ext_launch.
type launch struct {
	path, arguments, environment, directory uintptr
	captureStderr                           int32
	_                                       int32
	stderrLimit                             uintptr
}

type goChannel struct {
	mu      sync.Mutex
	changed chan struct{} // closed and replaced on every state change
	cmd     *exec.Cmd
	stdin   io.WriteCloser
	stdout  io.ReadCloser
	errPipe *os.File      // the read end of a captured stderr, nil otherwise
	exited  chan struct{} // closed once the child has exited and exitCode is set
	exit    int           // the shell exit status: the code, or 128 plus the signal
	rbuf    []byte
	reof    bool
	wbuf    []byte
	werr    bool
	closing bool // the host closed the input: close stdin once wbuf is written
	killed  bool
	wg      sync.WaitGroup
	stderr  *retainer
}

// retainer keeps the first limit bytes written to it and discards the rest.
type retainer struct {
	mu    sync.Mutex
	limit int
	data  []byte
}

func (r *retainer) Write(p []byte) (int, error) {
	r.mu.Lock()
	if room := r.limit - len(r.data); room > 0 {
		if len(p) < room {
			room = len(p)
		}
		r.data = append(r.data, p[:room]...)
	}
	r.mu.Unlock()
	return len(p), nil
}

var (
	channels       sync.Map // uintptr -> *goChannel
	channelCounter atomic.Uintptr
)

// signal wakes everything that waits on the channel. mu must be held.
func (c *goChannel) signal() {
	close(c.changed)
	c.changed = make(chan struct{})
}

func cStrings(p uintptr) []string {
	var out []string
	for p != 0 {
		s := *(*uintptr)(unsafe.Pointer(p))
		if s == 0 {
			break
		}
		out = append(out, libc.GoString(s))
		p += unsafe.Sizeof(uintptr(0))
	}
	return out
}

func channelIsAbsolute(_ *libc.TLS, path uintptr) int32 {
	if path != 0 && *(*byte)(unsafe.Pointer(path)) == '/' {
		return 1
	}
	return 0
}

func channelOpen(_ *libc.TLS, l uintptr, out uintptr) int32 {
	ln := (*launch)(unsafe.Pointer(l))
	path := libc.GoString(ln.path)
	info, err := os.Stat(path)
	if err != nil {
		return stIO
	}
	if !info.Mode().IsRegular() {
		return stInvalid
	}
	c := &goChannel{changed: make(chan struct{})}
	args := cStrings(ln.arguments)
	if len(args) == 0 {
		args = []string{path}
	}
	env := cStrings(ln.environment)
	if env == nil {
		env = []string{}
	}
	c.cmd = &exec.Cmd{Path: path, Args: args, Env: env}
	if ln.directory != 0 {
		c.cmd.Dir = libc.GoString(ln.directory)
	}
	// The pipes are made here rather than by exec, so no goroutine of exec's needs cmd.Wait: the
	// child is reaped by the waiter below, which records its exit status for ext_channel_exit_code.
	var childEnds []*os.File
	closeChildEnds := func() {
		for _, f := range childEnds {
			_ = f.Close()
		}
	}
	inR, inW, err := os.Pipe()
	if err != nil {
		return stIO
	}
	outR, outW, err := os.Pipe()
	if err != nil {
		_, _ = inR.Close(), inW.Close()
		return stIO
	}
	childEnds = append(childEnds, inR, outW)
	c.cmd.Stdin, c.cmd.Stdout = inR, outW
	c.stdin, c.stdout = inW, outR
	if ln.captureStderr != 0 {
		c.stderr = &retainer{limit: int(ln.stderrLimit)}
		errR, errW, err := os.Pipe()
		if err != nil {
			closeChildEnds()
			_, _ = inW.Close(), outR.Close()
			return stIO
		}
		childEnds = append(childEnds, errW)
		c.errPipe = errR
		c.cmd.Stderr = errW
	} else {
		c.cmd.Stderr = os.Stderr
	}
	err = c.cmd.Start()
	closeChildEnds()
	if err != nil {
		_, _ = inW.Close(), outR.Close()
		if c.errPipe != nil {
			_ = c.errPipe.Close()
		}
		return stIO
	}
	c.exited, c.exit = make(chan struct{}), -1
	go c.wait()
	if c.errPipe != nil {
		c.wg.Add(1)
		go func() {
			defer c.wg.Done()
			_, _ = io.Copy(c.stderr, c.errPipe)
		}()
	}
	c.wg.Add(2)
	go c.pump()
	go c.drain()
	id := channelCounter.Add(1) << 4
	channels.Store(id, c)
	*(*uintptr)(unsafe.Pointer(out)) = id
	return stOK
}

// wait reaps the child and records its shell exit status: the code it exited with, or 128 plus the
// signal that ended it, as channel_posix.c reports it.
func (c *goChannel) wait() {
	state, err := c.cmd.Process.Wait()
	code := 128
	if err == nil {
		code = state.ExitCode()
		if ws, ok := state.Sys().(syscall.WaitStatus); ok && ws.Signaled() {
			code = 128 + int(ws.Signal())
		}
	}
	c.mu.Lock()
	c.exit = code
	c.signal()
	c.mu.Unlock()
	close(c.exited)
}

func channelExitCode(_ *libc.TLS, h uintptr) int32 {
	c := channelByHandle(h)
	if c == nil {
		return -1
	}
	select {
	case <-c.exited:
	default:
		return -1
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	return int32(c.exit)
}

// pump moves the child's output into the read buffer, stopping while it is full.
func (c *goChannel) pump() {
	defer c.wg.Done()
	tmp := make([]byte, 32<<10)
	for {
		c.mu.Lock()
		for len(c.rbuf) >= channelBufferSize && !c.killed {
			changed := c.changed
			c.mu.Unlock()
			<-changed
			c.mu.Lock()
		}
		if c.killed {
			c.mu.Unlock()
			return
		}
		c.mu.Unlock()
		n, err := c.stdout.Read(tmp)
		c.mu.Lock()
		c.rbuf = append(c.rbuf, tmp[:n]...)
		if err != nil {
			c.reof = true
		}
		c.signal()
		c.mu.Unlock()
		if err != nil {
			return
		}
	}
}

// drain writes what the host queued to the child's input.
func (c *goChannel) drain() {
	defer c.wg.Done()
	for {
		c.mu.Lock()
		for len(c.wbuf) == 0 && !c.killed && !c.closing {
			changed := c.changed
			c.mu.Unlock()
			<-changed
			c.mu.Lock()
		}
		if c.killed {
			c.mu.Unlock()
			return
		}
		if len(c.wbuf) == 0 && c.closing {
			c.mu.Unlock()
			_ = c.stdin.Close()
			return
		}
		data := c.wbuf
		c.wbuf = nil
		c.signal()
		c.mu.Unlock()
		if _, err := c.stdin.Write(data); err != nil {
			c.mu.Lock()
			c.werr = true
			c.signal()
			c.mu.Unlock()
			return
		}
	}
}

func channelByHandle(h uintptr) *goChannel {
	v, _ := channels.Load(h)
	c, _ := v.(*goChannel)
	return c
}

func channelWait(_ *libc.TLS, h uintptr, write int32, timeoutMs int32) int32 {
	c := channelByHandle(h)
	if c == nil {
		return stIO
	}
	var timer <-chan time.Time
	if timeoutMs > 0 {
		t := time.NewTimer(time.Duration(timeoutMs) * time.Millisecond)
		defer t.Stop()
		timer = t.C
	}
	for {
		c.mu.Lock()
		var ready, hungUp bool
		if write != 0 {
			ready, hungUp = len(c.wbuf) < channelBufferSize, c.werr || c.killed
		} else {
			ready, hungUp = len(c.rbuf) > 0, c.reof || c.killed
		}
		changed := c.changed
		c.mu.Unlock()
		if write != 0 && hungUp || write == 0 && hungUp && !ready {
			return stIO
		}
		if ready {
			return stOK
		}
		if timeoutMs == 0 {
			return stTimeout
		}
		select {
		case <-changed:
		case <-timer:
			return stTimeout
		}
	}
}

func channelRead(_ *libc.TLS, h uintptr, buf uintptr, n uintptr) int64 {
	c := channelByHandle(h)
	if c == nil {
		return -1
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.killed {
		return -1
	}
	if len(c.rbuf) == 0 {
		if c.reof {
			return -1
		}
		return 0
	}
	k := copy(unsafe.Slice((*byte)(unsafe.Pointer(buf)), int(n)), c.rbuf)
	c.rbuf = c.rbuf[k:]
	c.signal()
	return int64(k)
}

func channelWrite(_ *libc.TLS, h uintptr, buf uintptr, n uintptr) int64 {
	c := channelByHandle(h)
	if c == nil {
		return -1
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.killed || c.werr || c.closing {
		return -1
	}
	room := channelBufferSize - len(c.wbuf)
	if room <= 0 {
		return 0
	}
	k := int(n)
	if k > room {
		k = room
	}
	c.wbuf = append(c.wbuf, unsafe.Slice((*byte)(unsafe.Pointer(buf)), k)...)
	c.signal()
	return int64(k)
}

func (c *goChannel) kill() {
	c.mu.Lock()
	first := !c.killed
	c.killed = true
	c.signal()
	c.mu.Unlock()
	if !first {
		return
	}
	if c.cmd.Process != nil {
		_ = c.cmd.Process.Kill()
	}
	_ = c.stdin.Close()
	_ = c.stdout.Close()
}

func channelKill(_ *libc.TLS, h uintptr) {
	if c := channelByHandle(h); c != nil {
		c.kill()
	}
}

// channelWaitExit waits for a killed child to exit.
func channelWaitExit(_ *libc.TLS, h uintptr) {
	if c := channelByHandle(h); c != nil {
		<-c.exited
	}
}

func channelDestroy(_ *libc.TLS, h uintptr) {
	c := channelByHandle(h)
	if c == nil {
		return
	}
	c.kill()
	<-c.exited
	if c.errPipe != nil {
		// A grandchild may hold stderr open: stop reading it rather than wait for it.
		_ = c.errPipe.Close()
	}
	c.wg.Wait()
	channels.Delete(h)
}

func channelStderr(_ *libc.TLS, h uintptr, buf uintptr, capacity uintptr) uintptr {
	c := channelByHandle(h)
	if c == nil || c.stderr == nil {
		return 0
	}
	c.stderr.mu.Lock()
	defer c.stderr.mu.Unlock()
	n := len(c.stderr.data)
	if n > 0 && buf != 0 {
		k := n
		if k > int(capacity) {
			k = int(capacity)
		}
		copy(unsafe.Slice((*byte)(unsafe.Pointer(buf)), k), c.stderr.data)
	}
	return uintptr(n)
}

// channelCloseInput ends the child's input once what the host queued is written, as shutting
// down the write side of the socket does in channel_posix.c.
func channelCloseInput(_ *libc.TLS, h uintptr) {
	if c := channelByHandle(h); c != nil {
		c.mu.Lock()
		c.closing = true
		c.signal()
		c.mu.Unlock()
	}
}

// The child is reaped only in channelDestroy, after the host releases it.
func channelProcessID(_ *libc.TLS, h uintptr) uint64 {
	if c := channelByHandle(h); c != nil && c.cmd.Process != nil {
		return uint64(c.cmd.Process.Pid)
	}
	return 0
}

// channelOps mirrors ext_channel_ops; the function values stay referenced from here.
type channelOps struct{ isAbsolute, open, wait, read, write, kill, waitExit, destroy, stderr, processID, closeInput, exitCode uintptr }

var (
	fIsAbsolute = channelIsAbsolute
	fOpen       = channelOpen
	fWait       = channelWait
	fRead       = channelRead
	fWrite      = channelWrite
	fKill       = channelKill
	fWaitExit   = channelWaitExit
	fDestroy    = channelDestroy
	fStderr     = channelStderr
	fProcessID  = channelProcessID
	fCloseInput = channelCloseInput
	fExitCode   = channelExitCode
	installed   channelOps
)

func funcPointer[F any](f *F) uintptr { return *(*uintptr)(unsafe.Pointer(f)) }

func init() {
	installed = channelOps{funcPointer(&fIsAbsolute), funcPointer(&fOpen), funcPointer(&fWait), funcPointer(&fRead), funcPointer(&fWrite), funcPointer(&fKill), funcPointer(&fWaitExit), funcPointer(&fDestroy), funcPointer(&fStderr), funcPointer(&fProcessID), funcPointer(&fCloseInput), funcPointer(&fExitCode)}
	ext_channel_ops_table = uintptr(unsafe.Pointer(&installed))
}
