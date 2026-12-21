package media

import (
	"errors"
	"fmt"
)

// SessionContract is the app-owned mobile capture contract.
const (
	SessionContract = "ext.system.media/v1"

	SessionMaxSampleBytes = 262_144
	SessionMaxDurationMS  = 300_000
	SessionIdleTimeoutMS  = 2_000
)

var (
	// ErrInvalidSessionSample reports malformed sample metadata or framing.
	ErrInvalidSessionSample = errors.New("invalid media session sample")
	// ErrSessionSampleLimit reports a sample beyond the negotiated ceiling.
	ErrSessionSampleLimit = errors.New("media session sample exceeds its limit")
)

type SampleKind string

const (
	SessionVideo      SampleKind = "video"
	SessionAppAudio   SampleKind = "appAudio"
	SessionMicrophone SampleKind = "microphone"
)

type SampleFormat string

const (
	SessionJPEG     SampleFormat = "jpeg"
	SessionPCMFloat SampleFormat = "pcm-f32le"
	SessionPCM16    SampleFormat = "pcm-s16le"
)

type SessionEndpoint struct {
	ID      string         `json:"id"`
	Name    string         `json:"name"`
	Kinds   []SampleKind   `json:"kinds"`
	Formats []SampleFormat `json:"formats"`
}

type SessionEndpoints struct {
	Endpoints      []SessionEndpoint `json:"endpoints"`
	MaxSampleBytes int               `json:"maxSampleBytes"`
	MaxDurationMS  int               `json:"maxDurationMs"`
	IdleTimeoutMS  int               `json:"idleTimeoutMs"`
}

type SessionOpen struct {
	Endpoint   string       `json:"endpoint"`
	Kinds      []SampleKind `json:"kinds"`
	DurationMS int          `json:"durationMs"`
}

type SessionID struct {
	Session string `json:"session"`
}

type SessionRead struct {
	Sample *SessionSample `json:"sample,omitempty"`
}

// SessionSample is one independent JPEG or a whole number of little-endian
// interleaved PCM frames. TimestampUS is relative to capture session start,
// and Sequence increases for each delivered sample.
type SessionSample struct {
	Kind        SampleKind   `json:"kind"`
	Format      SampleFormat `json:"format"`
	Sequence    uint64       `json:"sequence"`
	TimestampUS uint64       `json:"timestampUs"`
	Bytes       []byte       `json:"bytes"`
	Width       int          `json:"width,omitempty"`
	Height      int          `json:"height,omitempty"`
	SampleRate  int          `json:"sampleRate,omitempty"`
	Channels    int          `json:"channels,omitempty"`
}

// Validate checks sample metadata and framing before handing the bytes to a
// decoder or player. A consumer also checks the kind and format it approved.
func (s SessionSample) Validate() error {
	if s.Sequence == 0 || len(s.Bytes) == 0 {
		return fmt.Errorf("%w: empty media sample or sequence", ErrInvalidSessionSample)
	}
	if len(s.Bytes) > SessionMaxSampleBytes {
		return fmt.Errorf("%w: media sample exceeds byte limit", ErrSessionSampleLimit)
	}
	switch s.Kind {
	case SessionVideo:
		if s.Format == SessionJPEG && s.Width >= 1 && s.Width <= 4096 &&
			s.Height >= 1 && s.Height <= 4096 && s.SampleRate == 0 && s.Channels == 0 {
			return nil
		}
	case SessionAppAudio, SessionMicrophone:
		var width int
		switch s.Format {
		case SessionPCM16:
			width = 2
		case SessionPCMFloat:
			width = 4
		}
		if width > 0 && s.Channels >= 1 && s.Channels <= 8 && len(s.Bytes)%(s.Channels*width) == 0 &&
			s.SampleRate >= 8_000 && s.SampleRate <= 192_000 && s.Width == 0 && s.Height == 0 {
			return nil
		}
	}
	return fmt.Errorf("%w: invalid media sample format", ErrInvalidSessionSample)
}
