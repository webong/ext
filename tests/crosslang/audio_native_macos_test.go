//go:build darwin

package crosslang_test

import (
	"context"
	"encoding/binary"
	"encoding/json"
	"errors"
	"math"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"

	native "github.com/webong/ext/pkg/ext-go/cgoengine/plugin"
	"github.com/webong/ext/pkg/ext-go/cgoengine/plugin/host/store"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/storelayout"
	"github.com/webong/ext/src/ctx/system/capture/audio"
	"github.com/webong/ext/src/ctx/system/capture/media"
)

func TestAudioNativeGuestThroughExtHost(t *testing.T) {
	packagePath := os.Getenv("EXT_MACOS_AUDIO_PACKAGE")
	if packagePath == "" {
		t.Skip("run scripts/audio-macos.sh to build the macOS guest package")
	}
	packages, err := store.NewWithLayout(t.TempDir(), store.Limits{}, storelayout.Ext())
	if err != nil {
		t.Fatal(err)
	}
	installed, err := packages.Install(packagePath)
	if err != nil {
		t.Fatal(err)
	}
	executable, err := installed.Executable()
	if err != nil {
		t.Fatal(err)
	}
	contract := plugin.ContractRef{Name: "ext.system.audio", Version: "v1"}
	grantContract := plugin.ContractRef{Name: "ext.system.audio.grant", Version: "v1"}
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	var (
		mu     sync.Mutex
		grants = map[string]string{}
	)
	setGrant := func(id, direction string) {
		mu.Lock()
		defer mu.Unlock()
		grants[id] = direction
	}
	session, err := native.OpenProcess(ctx, installed.Manifest.Descriptor, native.LaunchOptions{
		ProcessOptions: native.ProcessOptions{Executable: executable, Arguments: []string{"run"}},
		Directory:      installed.Directory,
	}, plugin.Options{
		Verify: func(context.Context, plugin.Descriptor) error { return installed.Verify() },
		Authorize: func(_ context.Context, r plugin.Request) error {
			if r.Contract != contract {
				return plugin.ErrDenied
			}
			return nil
		},
		Reverse: &plugin.ReverseOptions{
			Authorize: func(_ context.Context, r plugin.Request) error {
				if r.Contract != grantContract || r.Operation != "authorize" {
					return plugin.ErrDenied
				}
				return nil
			},
			Handle: func(_ context.Context, r plugin.Request) (json.RawMessage, error) {
				var p audio.GrantRequest
				if err := json.Unmarshal(r.Payload, &p); err != nil {
					return nil, err
				}
				mu.Lock()
				defer mu.Unlock()
				approved, ok := grants[p.EndpointID]
				return json.Marshal(audio.GrantResult{Allowed: ok && approved == string(p.Direction)})
			},
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	defer func() {
		closeCtx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer cancel()
		if err := session.Close(closeCtx); err != nil {
			t.Errorf("close audio guest: %v, stderr %q", err, session.Stderr())
		}
	}()

	call := func(op string, args any, out any) error {
		t.Helper()
		data, err := json.Marshal(args)
		if err != nil {
			t.Fatal(err)
		}
		reply, err := session.Call(ctx, contract, op, data)
		if err != nil || out == nil {
			return err
		}
		return json.Unmarshal(reply, out)
	}
	assertCode := func(err error, code string) {
		t.Helper()
		var remote *plugin.RemoteError
		if !errors.As(err, &remote) || remote.Code != code {
			t.Fatalf("want %s, got %v", code, err)
		}
	}
	open := func(id, direction string, duration int) (audio.OpenResult, error) {
		var result audio.OpenResult
		err := call("open_"+direction, audio.OpenRequest{
			EndpointID: id, PacketBytes: audio.SessionPacketBytes, DurationMS: duration,
		}, &result)
		if err == nil && (result.SessionID == "" || result.PacketBytes != audio.SessionPacketBytes ||
			result.DurationMS != duration || result.IdleMS != audio.SessionIdleMillis ||
			result.Format.Encoding != audio.SessionEncoding || result.Format.SampleRate != audio.SessionSampleRate ||
			result.Format.Channels != audio.SessionChannels) {
			t.Fatalf("invalid negotiated session: %+v", result)
		}
		return result, err
	}
	var list audio.EndpointList
	if err := call("list", struct{}{}, &list); err != nil || len(list.Endpoints) > 64 {
		t.Fatalf("list audio endpoints: %+v (%v)", list, err)
	}
	_, err = open("unapproved", "capture", 5_000)
	assertCode(err, "denied")
	_, err = open("unapproved", "playback", 5_000)
	assertCode(err, "denied")
	var playback, systemAudio, microphone string
	for _, endpoint := range list.Endpoints {
		if endpoint.Direction == audio.Playback && playback == "" {
			playback = endpoint.ID
		}
		if strings.HasPrefix(endpoint.ID, "microphone:") && microphone == "" {
			microphone = endpoint.ID
		}
		if strings.HasPrefix(endpoint.ID, "system-audio:") && systemAudio == "" {
			systemAudio = endpoint.ID
		}
	}
	t.Run("native-playback", func(t *testing.T) {
		if playback == "" {
			if os.Getenv("EXT_AUDIO_REQUIRE_PLAYBACK") != "" {
				t.Fatal("no native output endpoint")
			}
			t.Skip("this host has no output endpoint")
		}
		_, err := open(playback, "playback", 5_000)
		assertCode(err, "denied")
		setGrant(playback, "playback")
		stream, err := open(playback, "playback", 5_000)
		if err != nil {
			t.Fatal(err)
		}
		if err := call("write", map[string]any{"session_id": stream.SessionID, "pcm_base64": audioTone(960)}, nil); err != nil {
			t.Fatal(err)
		}
		assertCode(call("write", map[string]any{"session_id": stream.SessionID, "pcm_base64": make([]byte, 3844)}, nil), "too_large")
		time.Sleep(50 * time.Millisecond)
		setGrant(playback, "")
		assertCode(call("write", map[string]any{"session_id": stream.SessionID, "pcm_base64": []byte{0, 0, 0, 0}}, nil), "denied")
		assertCode(call("stop", map[string]string{"session_id": stream.SessionID}, nil), "not_found")
		setGrant(playback, "playback")
		stream, err = open(playback, "playback", 100)
		if err != nil {
			t.Fatal(err)
		}
		time.Sleep(175 * time.Millisecond)
		assertCode(call("stop", map[string]string{"session_id": stream.SessionID}, nil), "not_found")
		stream, err = open(playback, "playback", 5_000)
		if err != nil {
			t.Fatal(err)
		}
		if err := call("stop", map[string]string{"session_id": stream.SessionID}, nil); err != nil {
			t.Fatal(err)
		}
	})
	t.Run("microphone-consent", func(t *testing.T) {
		if os.Getenv("EXT_AUDIO_TEST_MIC_DENIED") == "" {
			t.Skip("set EXT_AUDIO_TEST_MIC_DENIED=1 on a desktop without microphone consent")
		}
		if microphone == "" {
			t.Fatal("no native microphone endpoint")
		}
		setGrant(microphone, "capture")
		stream, err := open(microphone, "capture", 5_000)
		if err == nil {
			_ = call("stop", audio.SessionRequest{SessionID: stream.SessionID}, nil)
		}
		assertCode(err, "denied")
	})
	t.Run("native-system-audio", func(t *testing.T) {
		mode := os.Getenv("EXT_AUDIO_TEST_CAPTURE")
		if systemAudio == "" {
			if mode != "" {
				t.Fatal("no native system-audio endpoint")
			}
			t.Skip("this host has no screen capture endpoint")
		}
		setGrant(systemAudio, "capture")
		stream, err := open(systemAudio, "capture", 5_000)
		if mode == "denied" {
			assertCode(err, "denied")
			return
		}
		if err != nil {
			var remote *plugin.RemoteError
			if mode == "" && errors.As(err, &remote) && remote.Code == "denied" {
				t.Log("host grant allowed the source, macOS capture consent denied it")
				return
			}
			t.Fatal(err)
		}
		args := map[string]string{"session_id": stream.SessionID}
		defer func() {
			if err := call("stop", args, nil); err != nil {
				t.Errorf("stop capture: %v", err)
			}
		}()
		if mode != "tone" {
			t.Skip("macOS consent is already granted, set EXT_AUDIO_TEST_CAPTURE=tone to measure controlled capture")
		}
		file := filepath.Join(t.TempDir(), "tone.wav")
		tone := media.PCM16{Data: audioTone(120_000), SampleRate: audio.SessionSampleRate, Channels: audio.SessionChannels}
		wav, err := media.WAV(tone, len(tone.Data))
		if err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(file, wav, 0o600); err != nil {
			t.Fatal(err)
		}
		player := exec.CommandContext(ctx, "/usr/bin/afplay", file)
		if err := player.Start(); err != nil {
			t.Fatal(err)
		}
		defer func() {
			_ = player.Process.Kill()
			_ = player.Wait()
		}()
		for until := time.Now().Add(3 * time.Second); time.Now().Before(until); {
			var result audio.ReadResult
			if err := call("read", args, &result); err != nil {
				t.Fatal(err)
			}
			if len(result.PCM) > stream.PacketBytes || len(result.PCM)%4 != 0 {
				t.Fatalf("invalid capture packet: %d bytes", len(result.PCM))
			}
			if audioContainsTone(result.PCM) {
				return
			}
			time.Sleep(20 * time.Millisecond)
		}
		t.Fatal("controlled 1 kHz tone was not captured")
	})
}

func audioTone(frames int) []byte {
	pcm := make([]byte, 4*frames)
	for i := range frames {
		sample := uint16(int16(500 * math.Sin(2*math.Pi*float64(i)/48)))
		binary.LittleEndian.PutUint16(pcm[4*i:], sample)
		binary.LittleEndian.PutUint16(pcm[4*i+2:], sample)
	}
	return pcm
}

func audioContainsTone(pcm []byte) bool {
	frames := len(pcm) / 4
	var inPhase, quadrature, power float64
	for i := range frames {
		sample := float64(int16(binary.LittleEndian.Uint16(pcm[i*4:])))
		angle := 2 * math.Pi * float64(i) / 48
		inPhase += sample * math.Cos(angle)
		quadrature += sample * math.Sin(angle)
		power += sample * sample
	}
	return frames >= 96 && power > 10_000 && 2*(inPhase*inPhase+quadrature*quadrature) > 0.5*power*float64(frames)
}
