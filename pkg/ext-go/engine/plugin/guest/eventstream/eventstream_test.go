package eventstream

import (
	"context"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/guest/author"
)

type step struct {
	Call       string          `json:"call"`
	Payload    json.RawMessage `json:"payload"`
	Scope      string          `json:"scope"`
	As         string          `json:"as"`
	Response   json.RawMessage `json:"response"`
	Error      string          `json:"error"`
	Stream     string          `json:"stream"`
	Write      json.RawMessage `json:"write"`
	Full       bool            `json:"full"`
	Closed     bool            `json:"closed"`
	Finish     json.RawMessage `json:"finish"`
	Input      json.RawMessage `json:"input"`
	InputEmpty bool            `json:"input_empty"`
	Stopping   *bool           `json:"stopping"`
	Ready      *int            `json:"ready"`
}

type caseWork struct {
	stream *Stream
	ctx    context.Context
	end    chan error
}

type scopeKey struct{}

// The rules every implementation keeps.
func TestSharedCases(t *testing.T) {
	data, err := os.ReadFile(filepath.Join("..", "..", "..", "..", "..", "..", "lib", "pledge", "testdata", "v1", "stream-cases.json"))
	if err != nil {
		t.Skip("run in the repository: ", err)
	}
	var fixture struct {
		Cases []struct {
			Name    string `json:"name"`
			Options struct {
				Capacity  int    `json:"capacity"`
				MaxItems  int    `json:"max_items"`
				MaxInputs int    `json:"max_inputs"`
				Lifetime  string `json:"lifetime"`
			} `json:"options"`
			Steps []json.RawMessage `json:"steps"`
		} `json:"cases"`
	}
	if err := json.Unmarshal(data, &fixture); err != nil || len(fixture.Cases) == 0 {
		t.Fatal(len(fixture.Cases), err)
	}
	for _, c := range fixture.Cases {
		t.Run(c.Name, func(t *testing.T) {
			opened := make(chan *caseWork, 1)
			capacity := c.Options.Capacity
			if capacity == 0 {
				capacity = 8
			}
			s, err := New(Options{Capacity: capacity, MaxItems: c.Options.MaxItems, MaxInputs: c.Options.MaxInputs, Lifetime: c.Options.Lifetime,
				Scope: func(ctx context.Context, _ plugin.Request) (string, error) {
					return ctx.Value(scopeKey{}).(string), nil
				},
				Open: func(context.Context, plugin.Request, json.RawMessage) (Work, error) {
					return func(ctx context.Context, e *Stream) error {
						w := &caseWork{e, ctx, make(chan error, 1)}
						opened <- w
						select {
						case err := <-w.end:
							return err
						case <-t.Context().Done():
							return nil
						}
					}, nil
				}})
			if err != nil {
				t.Fatal(err)
			}
			var signals atomic.Int32
			s.signal = func(*Stream) { signals.Add(1) }
			works := map[string]*caseWork{}
			var all []*caseWork
			for i, raw := range c.Steps {
				var st step
				if err := json.Unmarshal(raw, &st); err != nil {
					t.Fatal(err)
				}
				fields := map[string]json.RawMessage{}
				_ = json.Unmarshal(raw, &fields)
				has := func(name string) bool { _, ok := fields[name]; return ok }
				w := works[st.Stream]
				switch {
				case st.Call != "":
					payload := string(st.Payload)
					for name, w := range works {
						if name == "" {
							name = "id"
						}
						payload = strings.ReplaceAll(payload, `"$`+name+`"`, `"`+w.stream.ID()+`"`)
					}
					scope := st.Scope
					if scope == "" {
						scope = "host"
					}
					ctx := context.WithValue(context.Background(), scopeKey{}, scope)
					out, err := s.Invoke(ctx, plugin.Request{Contract: Contract(), Operation: st.Call, Payload: json.RawMessage(payload)})
					var remote *plugin.RemoteError
					if st.Error != "" {
						if !errors.As(err, &remote) || remote.Code != st.Error {
							t.Fatalf("step %d: %s %s: %s, %v, not %s", i, st.Call, payload, out, err, st.Error)
						}
						continue
					}
					var got, want any
					if err == nil {
						err = errors.Join(json.Unmarshal(out, &got), json.Unmarshal(st.Response, &want))
					}
					if err != nil {
						t.Fatalf("step %d: %s %s: %v", i, st.Call, payload, err)
					}
					if st.Call == "open" {
						works[st.As] = <-opened
						all = append(all, works[st.As])
						if got.(map[string]any)["id"] != works[st.As].stream.ID() {
							t.Fatalf("step %d: %s", i, out)
						}
						delete(got.(map[string]any), "id")
					}
					if !reflect.DeepEqual(got, want) {
						t.Fatalf("step %d: %s %s: %s, not %s", i, st.Call, payload, out, st.Response)
					}
				case has("write"):
					want := error(nil)
					if st.Full {
						want = ErrFull
					} else if st.Closed {
						want = plugin.ErrClosed
					}
					if err := w.stream.TryWrite(fields["write"]); err != want {
						t.Fatalf("step %d: write: %v, not %v", i, err, want)
					}
				case has("finish"):
					var failure *plugin.RemoteError
					if err := json.Unmarshal(fields["finish"], &failure); err != nil {
						t.Fatal(err)
					}
					if failure != nil {
						w.end <- failure
					} else {
						w.end <- nil
					}
					for ended := false; !ended; time.Sleep(time.Millisecond) {
						s.mu.Lock()
						ended = w.stream.state != running
						s.mu.Unlock()
					}
				case has("input"), st.InputEmpty:
					ctx, cancel := context.WithCancel(context.Background())
					cancel()
					value, err := w.stream.Input(ctx)
					if st.InputEmpty {
						if err == nil {
							t.Fatalf("step %d: input %s", i, value)
						}
						continue
					}
					var got, want any
					if err != nil || json.Unmarshal(value, &got) != nil || json.Unmarshal(fields["input"], &want) != nil || !reflect.DeepEqual(got, want) {
						t.Fatalf("step %d: input %s, %v, not %s", i, value, err, fields["input"])
					}
				case st.Stopping != nil:
					if (w.ctx.Err() != nil) != *st.Stopping {
						t.Fatalf("step %d: stopping is not %v", i, *st.Stopping)
					}
				case st.Ready != nil:
					// The signal of a finish comes just after the state it tells of.
					for n := 0; n < 1000 && int(signals.Load()) != *st.Ready; n++ {
						time.Sleep(time.Millisecond)
					}
					if got := signals.Swap(0); int(got) != *st.Ready {
						t.Fatalf("step %d: %d signals, not %d", i, got, *st.Ready)
					}
				default:
					t.Fatalf("step %d is not known: %s", i, raw)
				}
			}
			for _, w := range all {
				select {
				case w.end <- nil:
				default:
				}
			}
			if err := s.Close(); err != nil {
				t.Fatal(err)
			}
		})
	}
}

func serve(t *testing.T, o Options, work Work) (*Service, func(op string, payload any) (map[string]any, error)) {
	t.Helper()
	o.Scope = OneHost
	o.Open = func(context.Context, plugin.Request, json.RawMessage) (Work, error) { return work, nil }
	if o.Capacity == 0 {
		o.Capacity = 1
	}
	s, err := New(o)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = s.Close() })
	return s, func(op string, payload any) (map[string]any, error) {
		raw, _ := json.Marshal(payload)
		out, err := s.Invoke(context.Background(), plugin.Request{Contract: Contract(), Operation: op, Payload: raw})
		answer := map[string]any{}
		if err == nil {
			err = json.Unmarshal(out, &answer)
		}
		return answer, err
	}
}

// The work is far ahead of a host that keeps nothing for it, and nothing is lost.
func TestWriteWaitsForTheHost(t *testing.T) {
	const count = 2000
	_, call := serve(t, Options{MaxItems: 10}, func(_ context.Context, e *Stream) error {
		for i := 1; i <= count; i++ {
			if err := e.Write(i); err != nil {
				return err
			}
		}
		return nil
	})
	opened, err := call("open", map[string]any{"parameters": nil})
	if err != nil {
		t.Fatal(err)
	}
	after := 0
	for state := "running"; state == "running"; {
		out, err := call("read", map[string]any{"id": opened["id"], "after": after, "ack": after, "limit": 7, "wait_ms": 1000})
		if err != nil {
			t.Fatal(err)
		}
		for _, v := range out["items"].([]any) {
			after++
			if got := v.(map[string]any); got["seq"] != float64(after) || got["value"] != float64(after) {
				t.Fatalf("%v, not %d", got, after)
			}
		}
		state = out["state"].(string)
	}
	if after != count {
		t.Fatal(after)
	}
}

// A stop ends the work's context; a close also ends a Write that waits.
func TestStopAndClose(t *testing.T) {
	left := make(chan error, 1)
	_, call := serve(t, Options{MaxItems: 1}, func(ctx context.Context, e *Stream) error {
		<-ctx.Done()
		if err := e.Write("last"); err != nil {
			return err
		}
		err := e.Write("never")
		left <- err
		return err
	})
	opened, err := call("open", map[string]any{"parameters": nil})
	if err != nil {
		t.Fatal(err)
	}
	id := map[string]any{"id": opened["id"]}
	if _, err := call("stop", id); err != nil {
		t.Fatal(err)
	}
	out, err := call("read", map[string]any{"id": opened["id"], "limit": 5, "wait_ms": 1000})
	if err != nil || len(out["items"].([]any)) != 1 || out["state"] != "running" {
		t.Fatal(out, err)
	}
	if _, err := call("close", id); err != nil {
		t.Fatal(err)
	}
	if err := <-left; err != plugin.ErrClosed {
		t.Fatal(err)
	}
}

// What the host sees of an error the work returns.
// An item is refused when the answer around it could not be sent.
func TestDeepValues(t *testing.T) {
	deep := any(0)
	for range 60 {
		deep = []any{deep}
	}
	_, call := serve(t, Options{}, func(_ context.Context, e *Stream) error {
		if err := e.Write([]any{deep}); !errors.Is(err, plugin.ErrInvalid) {
			return &plugin.RemoteError{Code: "accepted", Message: "61 levels"}
		}
		return e.Write(deep)
	})
	opened, _ := call("open", map[string]any{"parameters": nil})
	out, err := call("read", map[string]any{"id": opened["id"], "limit": 1, "wait_ms": 1000})
	if err != nil || out["error"] != nil || len(out["items"].([]any)) != 1 {
		t.Fatal(out, err)
	}
	answer, _ := json.Marshal(map[string]any{"payload": out})
	var into any
	if err := plugin.Decode(answer, &into); err != nil {
		t.Fatal(err)
	}
}

func TestFailures(t *testing.T) {
	for _, c := range []struct {
		err  error
		code string
	}{
		{errors.New("password is hunter2"), "failed"},
		{&plugin.RemoteError{Code: "exit_1", Message: "it broke"}, "exit_1"},
		{&plugin.RemoteError{Code: "not a code", Message: "it broke"}, "failed"},
	} {
		_, call := serve(t, Options{}, func(context.Context, *Stream) error { return c.err })
		opened, _ := call("open", map[string]any{"parameters": nil})
		out, err := call("read", map[string]any{"id": opened["id"], "limit": 1, "wait_ms": 1000})
		if err != nil {
			t.Fatal(err)
		}
		failure, _ := out["error"].(map[string]any)
		if out["state"] != "failed" || failure["code"] != c.code || strings.Contains(failure["message"].(string), "hunter2") {
			t.Fatal(c.err, out)
		}
	}
}

func TestRegisterDeclaresTheSignal(t *testing.T) {
	s, _ := serve(t, Options{}, func(context.Context, *Stream) error { return nil })
	r, _ := author.New(plugin.Identity{ID: "example/stream", Revision: "r1"})
	if err := s.Register(r); err != nil {
		t.Fatal(err)
	}
	d := r.Descriptor()
	if err := d.Validate(); err != nil {
		t.Fatal(err)
	}
	if _, err := d.LookupReverse(Signal(), "ready"); err != nil {
		t.Fatal(err)
	}
	if err := s.Register(r); err == nil {
		t.Fatal("registered twice")
	}
}
