package pledgetest

import (
	"context"
	"errors"
	"os"
	"strconv"
	"testing"
	"time"

	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
	engine "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/plugintest/enginetest"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/transport/inprocess"
)

// eventStreams reads ext.stream/v2 streams of a Go guest in a child process and in this one. The
// hosts offer no services: the engine takes the guest's signals itself. The poll is far longer than
// the test, so a read that waited for it would fail.
func eventStreams(t *testing.T, lib *pledge.Library) {
	guest, descriptor, stop, err := enginetest.NewStreamGuest()
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = stop() })
	options := engine.Options{Timeout: 20 * time.Second, Verify: func(context.Context, engine.Descriptor) error { return nil },
		Authorize: func(context.Context, engine.Request) error { return nil }}
	child := func(t *testing.T) *pledge.Session {
		executable, err := os.Executable()
		if err != nil {
			t.Fatal(err)
		}
		s, err := lib.OpenProcess(context.Background(), descriptor, pledge.Launch{Executable: executable, Environment: []string{enginetest.GuestEnv + "=" + enginetest.StreamGuest}}, options)
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { _ = s.Abort() })
		return s
	}
	here := func(t *testing.T) *pledge.Session {
		o := options
		o.Connect = func(context.Context, engine.Descriptor) (engine.Backend, error) { return inprocess.New(guest) }
		s, err := lib.Open(context.Background(), descriptor, o)
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { _ = s.Abort() })
		return s
	}
	timings := pledge.StreamOptions{Poll: time.Hour}
	for name, open := range map[string]func(*testing.T) *pledge.Session{"process": child, "inprocess": here} {
		t.Run(name, func(t *testing.T) {
			ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
			defer cancel()
			s := open(t)
			stream, err := s.OpenStream(ctx, []byte(`{"count":500}`), timings)
			if err != nil {
				t.Fatal(err)
			}
			seen := int64(0)
			next := func(want string) pledge.StreamItem {
				t.Helper()
				batch, err := stream.Read(ctx, 1)
				if err != nil || len(batch.Items) != 1 || string(batch.Items[0].Value) != want || batch.Items[0].Seq != seen+1 {
					t.Fatalf("%+v, %v after %d, not %s", batch, err, seen, want)
				}
				seen++
				return batch.Items[0]
			}
			for seen < 500 {
				batch, err := stream.Read(ctx, 0)
				if err != nil {
					t.Fatal(err)
				}
				for _, item := range batch.Items {
					if seen++; item.Seq != seen || string(item.Value) != strconv.FormatInt(seen, 10) {
						t.Fatalf("%+v at %d", item, seen)
					}
				}
				if err := stream.Ack(seen); err != nil {
					t.Fatal(err)
				}
			}
			// A read that is given up leaves the session and the position as they were.
			short, end := context.WithTimeout(ctx, 100*time.Millisecond)
			if _, err := stream.Read(short, 0); !errors.Is(err, context.DeadlineExceeded) {
				t.Fatal(err)
			}
			end()
			// Input goes through while a read waits, and its echo ends that read.
			sent := make(chan error, 1)
			go func() {
				time.Sleep(100 * time.Millisecond)
				sent <- stream.Send(ctx, "hello")
			}()
			next(`"hello"`)
			if err := <-sent; err != nil {
				t.Fatal(err)
			}
			// Leave the stream and read on from the item before.
			at, err := stream.Position()
			if err != nil || at.ID == "" || at.After != 501 || at.Input != 1 || at.Lifetime != "process" {
				t.Fatal(at, err)
			}
			stream.Detach()
			if _, err := stream.Read(ctx, 0); !errors.Is(err, engine.ErrClosed) {
				t.Fatal(err)
			}
			at.After = 500
			if stream, err = s.ResumeStream(ctx, at, timings); err != nil {
				t.Fatal(err)
			}
			seen = 500
			next(`"hello"`)
			if err := stream.Send(ctx, "again"); err != nil {
				t.Fatal(err)
			}
			next(`"again"`)
			if err := stream.Stop(ctx); err != nil {
				t.Fatal(err)
			}
			next(`"bye"`)
			batch, err := stream.Read(ctx, 0)
			if err != nil || !batch.Ended() || batch.State != "stopped" {
				t.Fatal(batch, err)
			}
			if err := stream.Send(ctx, "late"); !errors.Is(err, pledge.ErrStreamEnded) {
				t.Fatal(err)
			}
			if err := stream.Close(ctx); err != nil {
				t.Fatal(err)
			}
			gone, err := s.ResumeStream(ctx, at, timings)
			if err != nil {
				t.Fatal(err)
			}
			if _, err := gone.Read(ctx, 0); !errors.Is(err, engine.ErrNotFound) {
				t.Fatal(err)
			}
			gone.Detach()
			if s.State() != engine.StateReady {
				t.Fatal(s.State())
			}
		})
	}
	t.Run("the guest refuses", func(t *testing.T) {
		ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
		defer cancel()
		_, err := child(t).OpenStream(ctx, []byte(`"many"`), timings)
		var refused *engine.RemoteError
		if !errors.As(err, &refused) || refused.Code != "invalid" || refused.Message == "" {
			t.Fatalf("%#v", err)
		}
	})
	t.Run("the process ends", func(t *testing.T) {
		ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
		defer cancel()
		s := child(t)
		stream, err := s.OpenStream(ctx, []byte(`{"count":0,"exit":true}`), timings)
		if err == nil {
			_, err = stream.Read(ctx, 0)
			stream.Detach()
		}
		if err == nil || ctx.Err() != nil {
			t.Fatal(err)
		}
		if _, err := s.OpenStream(ctx, nil, timings); err == nil {
			t.Fatal("a stream over a session that ended")
		}
	})
}
