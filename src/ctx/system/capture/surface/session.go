package surface

import (
	"bytes"
	"encoding/json"
	"image/png"
	"math"
	"strings"
	"unicode"
	"unicode/utf8"
)

const (
	SessionContractName    = "ext.system.surface.session"
	SessionContractVersion = "v1"
	SessionProtocol        = SessionContractName + "/" + SessionContractVersion

	MaxSessionWindows         = 256
	MaxSessionTitleBytes      = 1024
	MaxSessionPixels          = 268_435_456
	MaxSessionPNGBytes        = 16 << 20
	MaxSessionTimeoutMS       = 30_000
	MaxSessionTextRunes       = 1_000_000
	MaxSessionAXDepth         = 64
	MaxSessionAXElements      = 512
	MaxSessionAXResponseBytes = 12 << 20
)

const (
	SessionCodeInvalid     = "invalid"
	SessionCodeDenied      = "denied"
	SessionCodeUnsupported = "unsupported"
	SessionCodeStale       = "stale"
	SessionCodeNotFocused  = "not_focused"
	SessionCodeLimit       = "limit"
	SessionCodeTimeout     = "timeout"
	SessionCodeUnavailable = "unavailable"
	SessionCodeCanceled    = "canceled"
)

// SessionHandle names a window, capture or element within a single Ext guest
// connection. A canonical UUID is syntactically valid without implying that
// the handle is live or authorized for a particular operation.
type SessionHandle string

func (h SessionHandle) Validate() error {
	if len(h) != 36 {
		return invalid("session handle must be a lowercase UUID")
	}
	for i := range len(h) {
		c := h[i]
		if i == 8 || i == 13 || i == 18 || i == 23 {
			if c == '-' {
				continue
			}
		} else if c >= '0' && c <= '9' || c >= 'a' && c <= 'f' {
			continue
		}
		return invalid("session handle must be a lowercase UUID")
	}
	return nil
}

// SessionDiscoverRequest enumerates only the already-running process named by PID.
type SessionDiscoverRequest struct {
	PID   int `json:"pid"`
	Limit int `json:"limit"`
	// IncludeTitles asks for what each window calls itself, which can name a person's documents.
	IncludeTitles bool `json:"include_titles,omitempty"`
}

func (r SessionDiscoverRequest) Validate() error {
	if r.PID < 1 || r.PID > math.MaxInt32 || r.Limit < 1 || r.Limit > MaxSessionWindows {
		return invalid("discovery PID or limit is outside the supported range")
	}
	return nil
}

// SessionWindow is a discovery candidate. ID is observation metadata for
// comparison. Window is the handle used by subsequent operations.
type SessionWindow struct {
	Window SessionHandle `json:"window"`
	ID     string        `json:"id"`
	PID    int           `json:"pid"`
	Bounds SurfaceBounds `json:"bounds"`
	// Title is the app's own text, for a person to read. It identifies nothing, and is empty when
	// the caller did not ask for it, the window has none or the guest may not read it.
	Title string `json:"title,omitempty"`
}

func (w SessionWindow) Validate() error {
	if err := w.Window.Validate(); err != nil {
		return err
	}
	if suffix, ok := strings.CutPrefix(w.ID, "window:"); !ok || suffix == "" {
		return invalid("a discovered window needs an observation ID")
	}
	if w.PID < 1 || w.PID > math.MaxInt32 {
		return invalid("a discovered window needs a valid PID")
	}
	if len(w.Title) > MaxSessionTitleBytes || !utf8.ValidString(w.Title) || strings.ContainsFunc(w.Title, unicode.IsControl) {
		return invalid("a window title is one line of at most %d bytes", MaxSessionTitleBytes)
	}
	return w.Bounds.Validate()
}

type SessionDiscoverResponse struct {
	Windows []SessionWindow `json:"windows"`
}

func (r SessionDiscoverRequest) ValidateResponse(out SessionDiscoverResponse) error {
	if err := r.Validate(); err != nil {
		return err
	}
	if out.Windows == nil || len(out.Windows) > r.Limit {
		return invalid("discovery must return a bounded window array")
	}
	handles := make(map[SessionHandle]bool, len(out.Windows))
	ids := make(map[string]bool, len(out.Windows))
	for _, candidate := range out.Windows {
		if err := candidate.Validate(); err != nil {
			return err
		}
		if candidate.PID != r.PID || handles[candidate.Window] || ids[candidate.ID] {
			return invalid("discovered windows must be unique and belong to the requested process")
		}
		if candidate.Title != "" && !r.IncludeTitles {
			return invalid("discovery returned a window title that was not requested")
		}
		handles[candidate.Window] = true
		ids[candidate.ID] = true
	}
	return nil
}

// SessionWindowRequest is used by bind, describe, activate and close.
type SessionWindowRequest struct {
	Window SessionHandle `json:"window"`
}

func (r SessionWindowRequest) Validate() error { return r.Window.Validate() }

type SessionFeatureStatus string

const (
	SessionFeatureAvailable   SessionFeatureStatus = "available"
	SessionFeatureDenied      SessionFeatureStatus = "denied"
	SessionFeatureUnsupported SessionFeatureStatus = "unsupported"
)

type SessionFeatures struct {
	Capture       SessionFeatureStatus `json:"capture"`
	Pointer       SessionFeatureStatus `json:"pointer"`
	Keyboard      SessionFeatureStatus `json:"keyboard"`
	Accessibility SessionFeatureStatus `json:"accessibility"`
	// InputKinds, when reported, lists the input mechanisms this backend supports.
	InputKinds []SurfaceInputKind `json:"input_kinds,omitempty"`
}

// SessionWindowDescription is returned by bind and describe. Feature statuses
// are advisory and the guest validates permission and identity on each call.
type SessionWindowDescription struct {
	SessionWindow
	Features SessionFeatures `json:"features"`
}

func (d SessionWindowDescription) Validate() error {
	if err := d.SessionWindow.Validate(); err != nil {
		return err
	}
	return d.Features.Validate()
}

// Validate checks that every status is known and that each input kind has the mechanism it
// needs. ext.system.surface.desktop/v1 reports a desktop's features in the same record.
func (f SessionFeatures) Validate() error {
	for _, status := range []SessionFeatureStatus{f.Capture, f.Pointer, f.Keyboard, f.Accessibility} {
		switch status {
		case SessionFeatureAvailable, SessionFeatureDenied, SessionFeatureUnsupported:
		default:
			return invalid("window feature status is unknown")
		}
	}
	seen := make(map[SurfaceInputKind]bool, len(f.InputKinds))
	for _, kind := range f.InputKinds {
		if seen[kind] {
			return invalid("duplicate supported input kind")
		}
		seen[kind] = true
		switch kind {
		case SurfaceInputMove, SurfaceInputClick, SurfaceInputDrag, SurfaceInputScroll:
			if f.Pointer == SessionFeatureUnsupported {
				return invalid("pointer input kinds require a pointer mechanism")
			}
		case SurfaceInputText, SurfaceInputKey:
			if f.Keyboard == SessionFeatureUnsupported {
				return invalid("keyboard input kinds require a keyboard mechanism")
			}
		default:
			return invalid("unknown supported input kind")
		}
	}
	return nil
}

type SessionCaptureRequest struct {
	Window    SessionHandle `json:"window"`
	MaxPixels int           `json:"max_pixels"`
	MaxBytes  int           `json:"max_bytes"`
	TimeoutMS int64         `json:"timeout_ms"`
}

func (r SessionCaptureRequest) Validate() error {
	if err := r.Window.Validate(); err != nil {
		return err
	}
	if r.MaxPixels < 1 || r.MaxPixels > MaxSessionPixels || r.MaxBytes < 1 || r.MaxBytes > MaxSessionPNGBytes {
		return invalid("capture limits are outside the supported range")
	}
	return validateSessionTimeout(r.TimeoutMS)
}

// SessionCaptureGeometry binds desktop-global points to the dimensions of the
// captured bitmap. Input points are zero-based pixels measured from the bitmap's top left.
type SessionCaptureGeometry struct {
	Bounds      SurfaceBounds `json:"bounds"`
	PixelWidth  int           `json:"pixel_width"`
	PixelHeight int           `json:"pixel_height"`
}

type SessionImage struct {
	Format string `json:"format"`
	Width  int    `json:"width"`
	Height int    `json:"height"`
	Data   []byte `json:"data"`
}

type SessionCaptureResponse struct {
	Window   SessionHandle          `json:"window"`
	Capture  SessionHandle          `json:"capture"`
	Geometry SessionCaptureGeometry `json:"geometry"`
	Image    SessionImage           `json:"image"`
}

func (r SessionCaptureRequest) ValidateResponse(out SessionCaptureResponse) error {
	if err := r.Validate(); err != nil {
		return err
	}
	if out.Window != r.Window {
		return invalid("capture response names a different window")
	}
	if err := out.Capture.Validate(); err != nil {
		return err
	}
	if err := out.Geometry.Bounds.Validate(); err != nil {
		return err
	}
	image := out.Image
	if image.Format != "image/png" || image.Width < 1 || image.Height < 1 || len(image.Data) < 1 {
		return invalid("capture must contain a PNG image and positive pixel dimensions")
	}
	if image.Width != out.Geometry.PixelWidth || image.Height != out.Geometry.PixelHeight {
		return invalid("capture geometry does not match the image dimensions")
	}
	if image.Width > r.MaxPixels/image.Height || len(image.Data) > r.MaxBytes {
		return invalid("capture response exceeds the requested limits")
	}
	config, err := png.DecodeConfig(bytes.NewReader(image.Data))
	if err != nil || config.Width != image.Width || config.Height != image.Height {
		return invalid("capture PNG header does not match the image dimensions")
	}
	return nil
}

// SessionInputRequest binds every atomic input operation to the latest capture
// of the selected window. Pointer points are in capture pixels.
type SessionInputRequest struct {
	Window       SessionHandle `json:"window"`
	Capture      SessionHandle `json:"capture"`
	Input        SurfaceInput  `json:"input"`
	MaxTextRunes int           `json:"max_text_runes"`
	TimeoutMS    int64         `json:"timeout_ms"`
}

// UnmarshalJSON distinguishes a missing pointer point from the valid origin.
func (r *SessionInputRequest) UnmarshalJSON(data []byte) error {
	type request SessionInputRequest
	type input SurfaceInput
	var decoded request
	wire := struct {
		*request
		Input struct {
			*input
			Point *SurfacePoint `json:"point"`
			End   *SurfacePoint `json:"end"`
		} `json:"input"`
	}{request: &decoded}
	wire.Input.input = (*input)(&decoded.Input)
	if err := json.Unmarshal(data, &wire); err != nil {
		return err
	}
	switch decoded.Input.Kind {
	case SurfaceInputMove, SurfaceInputClick, SurfaceInputDrag, SurfaceInputScroll:
		if wire.Input.Point == nil {
			return invalid("pointer input requires a start point")
		}
		decoded.Input.Point = *wire.Input.Point
	}
	if decoded.Input.Kind == SurfaceInputDrag {
		if wire.Input.End == nil {
			return invalid("pointer drag requires an end point")
		}
		decoded.Input.End = *wire.Input.End
	}
	*r = SessionInputRequest(decoded)
	return nil
}

func (r SessionInputRequest) Validate() error {
	if err := r.Window.Validate(); err != nil {
		return err
	}
	if err := r.Capture.Validate(); err != nil {
		return err
	}
	if err := validateSessionTimeout(r.TimeoutMS); err != nil {
		return err
	}
	if r.MaxTextRunes < 1 || r.MaxTextRunes > MaxSessionTextRunes {
		return invalid("input text limit is outside the supported range")
	}
	if _, err := validateSurfaceInput(r.Input, InputOptions{MaxTextRunes: r.MaxTextRunes}); err != nil {
		return invalid("%v", err)
	}
	return nil
}

func validateSessionTimeout(ms int64) error {
	if ms < 1 || ms > MaxSessionTimeoutMS {
		return invalid("session timeout is outside the supported range")
	}
	return nil
}
