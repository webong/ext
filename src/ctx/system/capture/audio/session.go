package audio

import (
	"fmt"

	"github.com/webong/ext/src/ctx/system/capture/media"
)

// SessionContract is the host-callable bounded PCM contract. Guest
// processes consult their host over GrantContract before opening or transferring.
const (
	SessionContract = "ext.system.audio/v1"
	GrantContract   = "ext.system.audio.grant/v1"

	SessionPacketBytes = 3_840
	SessionMaxMillis   = 300_000
	SessionIdleMillis  = 2_000
	SessionSampleRate  = 48_000
	SessionChannels    = 2
	SessionEncoding    = "pcm_s16le"
)

type Direction string

const (
	Capture  Direction = "capture"
	Playback Direction = "playback"
)

type Endpoint struct {
	ID        string    `json:"id"`
	Name      string    `json:"name"`
	Direction Direction `json:"direction"`
}

type EndpointList struct {
	Endpoints []Endpoint `json:"endpoints"`
}

type OpenRequest struct {
	EndpointID  string `json:"endpoint_id"`
	PacketBytes int    `json:"max_packet_bytes"`
	DurationMS  int    `json:"max_duration_ms"`
}

// Validate checks the client-controlled parameters before an endpoint opens.
func (r OpenRequest) Validate() error {
	if r.EndpointID == "" || len(r.EndpointID) > 256 || !printable(r.EndpointID) {
		return fmt.Errorf("%w: invalid endpoint ID", ErrInvalid)
	}
	if r.PacketBytes < 4 || r.PacketBytes > SessionPacketBytes || r.PacketBytes%4 != 0 ||
		r.DurationMS < 1 || r.DurationMS > SessionMaxMillis {
		return fmt.Errorf("%w: invalid session limits", ErrInvalid)
	}
	return nil
}

type PCMFormat struct {
	Encoding   string `json:"encoding"`
	SampleRate int    `json:"sample_rate"`
	Channels   int    `json:"channels"`
}

type OpenResult struct {
	SessionID   string    `json:"session_id"`
	Format      PCMFormat `json:"format"`
	PacketBytes int       `json:"max_packet_bytes"`
	DurationMS  int       `json:"max_duration_ms"`
	IdleMS      int       `json:"idle_timeout_ms"`
}

type SessionRequest struct {
	SessionID string `json:"session_id"`
}

// ReadResult carries one packet. A nil PCM slice means no sample is available
// yet. encoding/json gives a non-nil []byte the Ext base64 representation.
type ReadResult struct {
	PCM []byte `json:"pcm_base64"`
}

type WriteRequest struct {
	SessionID string `json:"session_id"`
	PCM       []byte `json:"pcm_base64"`
}

// ValidateSessionPacket applies the existing PCM16 rules to the fixed format
// and negotiated packet ceiling of an Ext audio session.
func ValidateSessionPacket(pcm []byte, maxBytes int) error {
	limits := DefaultLimits()
	limits.MaxPacketBytes = maxBytes
	return ValidatePacket(media.PCM16{Data: pcm, SampleRate: SessionSampleRate, Channels: SessionChannels}, limits)
}

type GrantRequest struct {
	EndpointID string    `json:"endpoint_id"`
	Direction  Direction `json:"direction"`
}

type GrantResult struct {
	Allowed bool `json:"allowed"`
}
