package main

import (
	"context"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"strconv"
	"sync"
	"sync/atomic"

	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
)

// Browser Native Messaging limits a host's message to 1 MiB. Apply the
// same bound in both directions, as ext-web's existing Port peer does.
const maxNativeMessage = 1 << 20
const browserPeerVersion = "ext.web.peer/v1"
const maxPending = 8

type nativeMessage struct {
	Version string              `json:"version"`
	Type    string              `json:"type"`
	ID      string              `json:"id,omitempty"`
	Method  string              `json:"method,omitempty"`
	Methods *[]string           `json:"methods,omitempty"`
	Value   json.RawMessage     `json:"value,omitempty"`
	Error   *pledge.RemoteError `json:"error,omitempty"`
}

func readNative(in io.Reader) (nativeMessage, error) {
	var frame nativeMessage
	var header [4]byte
	if _, err := io.ReadFull(in, header[:]); err != nil {
		return frame, err
	}
	size := binary.NativeEndian.Uint32(header[:])
	if size == 0 || size > maxNativeMessage {
		return frame, fmt.Errorf("%w: Native Messaging frame size", pledge.ErrInvalid)
	}
	payload := make([]byte, size)
	if _, err := io.ReadFull(in, payload); err != nil {
		return frame, err
	}
	if err := pledge.Decode(payload, &frame); err != nil {
		return frame, err
	}
	if frame.Version != browserPeerVersion {
		return frame, fmt.Errorf("%w: Browser Port peer version", pledge.ErrMismatch)
	}
	return frame, nil
}

func writeNative(out io.Writer, frame nativeMessage) error {
	frame.Version = browserPeerVersion
	body, err := json.Marshal(frame)
	if err != nil {
		return err
	}
	if len(body) > maxNativeMessage {
		return fmt.Errorf("%w: Native Messaging frame size", pledge.ErrInvalid)
	}
	buffer := make([]byte, 4+len(body))
	binary.NativeEndian.PutUint32(buffer, uint32(len(body)))
	copy(buffer[4:], body)
	n, err := out.Write(buffer)
	if n != len(buffer) && err == nil {
		return io.ErrShortWrite
	}
	return err
}

type browserRelay struct {
	life    context.Context
	close   context.CancelCauseFunc
	hello   chan []string
	out     chan nativeMessage
	nextID  atomic.Uint64
	mu      sync.Mutex
	pending map[string]chan nativeMessage
}

func openBrowserRelay(ctx context.Context, input io.Reader, output io.Writer) *browserRelay {
	life, closeRelay := context.WithCancelCause(ctx)
	r := &browserRelay{
		life: life, close: closeRelay,
		hello: make(chan []string, 1), out: make(chan nativeMessage, 2*maxPending),
		pending: make(map[string]chan nativeMessage),
	}
	go r.read(input)
	go r.write(output)
	return r
}

func (r *browserRelay) read(input io.Reader) {
	ready := false
	for r.life.Err() == nil {
		frame, err := readNative(input)
		if err != nil {
			r.close(err)
			return
		}
		if !ready && frame.Type == "hello" && frame.Methods != nil && frame.ID == "" &&
			frame.Method == "" && frame.Error == nil && len(frame.Value) == 0 {
			r.hello <- *frame.Methods
			ready = true
			continue
		}
		response := pledge.Response{APIVersion: pledge.APIVersion, ID: frame.ID, Payload: frame.Value, Error: frame.Error}
		sequence, idErr := strconv.ParseUint(frame.ID, 10, 64)
		if !ready || frame.Type != "result" || idErr != nil || sequence == 0 || frame.ID != strconv.FormatUint(sequence, 10) ||
			frame.Method != "" || frame.Methods != nil || response.Validate(frame.ID) != nil {
			r.close(fmt.Errorf("%w: Browser Port peer response", pledge.ErrInvalid))
			return
		}
		r.mu.Lock()
		if wait := r.pending[frame.ID]; wait != nil {
			select {
			case wait <- frame:
			default:
			}
		}
		r.mu.Unlock()
	}
}

func (r *browserRelay) write(output io.Writer) {
	for {
		select {
		case <-r.life.Done():
			return
		case frame := <-r.out:
			if err := writeNative(output, frame); err != nil {
				r.close(err)
				return
			}
		}
	}
}

func (r *browserRelay) send(ctx context.Context, frame nativeMessage) error {
	select {
	case <-r.life.Done():
		return pledge.ErrClosed
	case <-ctx.Done():
		return ctx.Err()
	case r.out <- frame:
		return nil
	}
}

func (r *browserRelay) invoke(ctx context.Context, operation string, input json.RawMessage) (pledge.Response, error) {
	var response pledge.Response
	if err := ctx.Err(); err != nil {
		return response, err
	}
	id := strconv.FormatUint(r.nextID.Add(1), 10)
	result := make(chan nativeMessage, 1)
	r.mu.Lock()
	if len(r.pending) >= maxPending {
		r.mu.Unlock()
		response.Error = &pledge.RemoteError{Code: "unavailable", Message: "Browser peer is busy"}
		return response, nil
	}
	r.pending[id] = result
	r.mu.Unlock()
	defer func() {
		r.mu.Lock()
		delete(r.pending, id)
		r.mu.Unlock()
	}()

	deadline, ok := ctx.Deadline()
	if !ok {
		return response, errors.New("browser call requires an Ext deadline")
	}
	// Reserve space for the bounded operation, correlation and framing
	// fields. Account for payload representation before touching the port.
	wire, err := json.Marshal(browserInput{Deadline: deadline.UnixMilli(), Input: input})
	if err != nil || len(wire) > maxNativeMessage-512 {
		response.Error = &pledge.RemoteError{Code: "too_large", Message: "Browser call exceeds the Native Messaging limit"}
		return response, nil
	}
	if err := r.send(ctx, nativeMessage{Type: "call", ID: id, Method: operation, Value: wire}); err != nil {
		return response, err
	}

	select {
	case <-r.life.Done():
		return response, pledge.ErrClosed
	case <-ctx.Done():
		select {
		case r.out <- nativeMessage{Type: "cancel", ID: id}:
		default:
			r.close(errors.New("browser relay stopped draining requests"))
		}
		return response, ctx.Err()
	case frame := <-result:
		if err := ctx.Err(); err != nil {
			return response, err
		}
		return pledge.Response{Payload: frame.Value, Error: frame.Error}, nil
	}
}

type browserInput struct {
	Deadline int64           `json:"deadline_ms"`
	Input    json.RawMessage `json:"input"`
}
