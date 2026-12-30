// Package desktop is the Go contract of ext.system.surface.desktop/v1 (docs/adr-agent-desktop.md): the
// records of a desktop that a provider creates for one caller, separate from the user's session, or
// of the one a person is already using, and the rules a request and a response follow. The language-neutral contract is
// tests/fixtures/system/surface/v1/desktop.json, and where this package and the fixtures disagree, the
// fixtures decide.
//
// The package creates nothing. A provider serves the contract, and also serves
// ext.system.surface.session/v1 for the windows of the desktops it created and
// ext.system.media/v1 with each desktop as a video endpoint whose id is the desktop's handle.
// Nothing here assumes whether the caller is a person or a program.
package desktop

import (
	"math"
	"strings"

	"github.com/webong/ext/src/ctx/system/capture/surface"
)

const (
	ContractName    = "ext.system.surface.desktop"
	ContractVersion = "v1"
	Protocol        = ContractName + "/" + ContractVersion

	// MaxPoints bounds a desktop's width and height, in points.
	MaxPoints = 8192
	// MaxScale bounds the pixels per point.
	MaxScale = 4
	// MaxDisplays bounds the displays of one desktop.
	MaxDisplays = 16
	// MaxCreateTimeoutMS bounds create, which may boot a virtual machine.
	MaxCreateTimeoutMS = 600_000
	// MaxTimeoutMS bounds every other operation that waits.
	MaxTimeoutMS = 30_000
	// MaxArgs and MaxArgBytes bound launch's argv.
	MaxArgs     = 256
	MaxArgBytes = 32_768
	// MaxEnvNames bounds the environment names launch passes on.
	MaxEnvNames = 256
	// MaxEnvNameBytes bounds one environment name.
	MaxEnvNameBytes = 256
	// MaxWindows bounds one windows response.
	MaxWindows = 256
	// MaxEvents bounds one wait response.
	MaxEvents = 256
	// MaxRegions bounds the regions of one damage event.
	MaxRegions = 64
	// MaxCursorBytes bounds wait's opaque cursor.
	MaxCursorBytes = 256
	// MaxProcessStartIDBytes bounds a process start ID.
	MaxProcessStartIDBytes = 256
)

// The operations.
const (
	OperationCreate   = "create"
	OperationAttach   = "attach"
	OperationDescribe = "describe"
	OperationLaunch   = "launch"
	OperationWindows  = "windows"
	OperationWait     = "wait"
	OperationDetach   = "detach"
	OperationDestroy  = "destroy"
)

// The codes an operation fails with: the engine's vocabulary (docs/adr-architecture.md, rule 3).
const (
	CodeInvalid     = "invalid"
	CodeStale       = "stale"
	CodeLimit       = "limit"
	CodeDenied      = "denied"
	CodeUnsupported = "unsupported"
	CodeTimeout     = "timeout"
	CodeUnavailable = "unavailable"
	CodeCanceled    = "canceled"
)

// Boundaries are where a provider made a desktop: the levels of the sandbox contract
// (docs/adr-sandboxing.md, section 1). They are not a ranking.
var Boundaries = []string{"in-process", "process", "confined", "runtime", "container", "kernel"}

// Handle names a desktop. It is a lowercase UUID, like the session contract's handles, and is
// valid without implying that the desktop is live or that the caller may use it.
type Handle = surface.SessionHandle

// Features says what the desktop's windows support, with the session contract's statuses. A
// provider that owns the desktop delivers input itself, so a feature that is unsupported on the
// user's desktop may be available here.
type Features = surface.SessionFeatures

// CreateRequest asks for a new desktop of one display. Every field is explicit.
type CreateRequest struct {
	Width     int     `json:"width"`
	Height    int     `json:"height"`
	Scale     float64 `json:"scale"`
	TimeoutMS int64   `json:"timeout_ms"`
}

func (r CreateRequest) Validate() error {
	if r.Width < 1 || r.Width > MaxPoints || r.Height < 1 || r.Height > MaxPoints {
		return invalid("desktop size is outside the supported range")
	}
	if math.IsNaN(r.Scale) || r.Scale < 1 || r.Scale > MaxScale {
		return invalid("desktop scale is outside the supported range")
	}
	return validateTimeout(r.TimeoutMS, MaxCreateTimeoutMS)
}

// CreateResponse is the new desktop. Boundary is where the provider made it.
type CreateResponse struct {
	Desktop  Handle                `json:"desktop"`
	Displays []surface.DisplayInfo `json:"displays"`
	Boundary string                `json:"boundary"`
	Features Features              `json:"features"`
}

func (r CreateRequest) ValidateResponse(out CreateResponse) error {
	if err := r.Validate(); err != nil {
		return err
	}
	if err := out.Desktop.Validate(); err != nil {
		return invalid("%v", err)
	}
	if !contains(Boundaries, out.Boundary) {
		return invalid("desktop boundary is unknown")
	}
	if err := validateDisplays(out.Displays); err != nil {
		return err
	}
	return validateFeatures(out.Features)
}

// AttachRequest names the desktop a person is already using. It takes nothing: there is one, and
// attaching again names it again. The caller made nothing, so launch and destroy are unsupported on
// it, and detach lets go of the name and leaves every window as it is.
type AttachRequest struct{}

func (AttachRequest) Validate() error { return nil }

// AttachResponse is the attached desktop. It has no boundary, because nothing separates it from the
// person's session. The windows that are there already are not events; the one with the keyboard is.
type AttachResponse struct {
	Desktop  Handle                `json:"desktop"`
	Displays []surface.DisplayInfo `json:"displays"`
	Features Features              `json:"features"`
}

func (r AttachResponse) Validate() error {
	if err := r.Desktop.Validate(); err != nil {
		return invalid("%v", err)
	}
	if err := validateDisplays(r.Displays); err != nil {
		return err
	}
	return validateFeatures(r.Features)
}

// DetachResponse is empty. The handles of the desktop and of its windows are stale after it.
type DetachResponse struct{}

// Request names a desktop: describe, detach and destroy.
type Request struct {
	Desktop Handle `json:"desktop"`
}

func (r Request) Validate() error {
	if err := r.Desktop.Validate(); err != nil {
		return invalid("%v", err)
	}
	return nil
}

// The states of a desktop. An ended desktop stopped on its own (its virtual machine or session
// went away) and keeps its handle until destroy; every operation on it but describe and destroy
// fails with unavailable.
const (
	StateRunning = "running"
	StateEnded   = "ended"
)

type DescribeResponse struct {
	Displays []surface.DisplayInfo `json:"displays"`
	Features Features              `json:"features"`
	State    string                `json:"state"`
}

func (d DescribeResponse) Validate() error {
	if d.State != StateRunning && d.State != StateEnded {
		return invalid("desktop state is unknown")
	}
	if err := validateDisplays(d.Displays); err != nil {
		return err
	}
	return validateFeatures(d.Features)
}

// LaunchRequest starts one program in the desktop. Environment lists only names: the provider
// passes on the caller's value of each, and a request never carries a value.
type LaunchRequest struct {
	Desktop     Handle   `json:"desktop"`
	Argv        []string `json:"argv"`
	Environment []string `json:"environment"`
	TimeoutMS   int64    `json:"timeout_ms"`
}

func (r LaunchRequest) Validate() error {
	if err := r.Desktop.Validate(); err != nil {
		return invalid("%v", err)
	}
	if len(r.Argv) < 1 || len(r.Argv) > MaxArgs || r.Argv[0] == "" {
		return invalid("launch needs a program and at most %d arguments", MaxArgs)
	}
	for _, arg := range r.Argv {
		if len(arg) > MaxArgBytes || strings.IndexByte(arg, 0) >= 0 {
			return invalid("launch argument is too long or holds a NUL")
		}
	}
	if r.Environment == nil || len(r.Environment) > MaxEnvNames {
		return invalid("launch environment must be a bounded list of names")
	}
	seen := make(map[string]bool, len(r.Environment))
	for _, name := range r.Environment {
		if !validEnvName(name) || seen[name] {
			return invalid("launch environment names must be unique names without values")
		}
		seen[name] = true
	}
	return validateTimeout(r.TimeoutMS, MaxTimeoutMS)
}

// LaunchResponse is the started process. A caller passes PID to the session contract's discover.
type LaunchResponse struct {
	PID            int    `json:"pid"`
	ProcessStartID string `json:"process_start_id"`
}

func (r LaunchResponse) Validate() error {
	if r.PID < 1 || r.PID > math.MaxInt32 {
		return invalid("launched process needs a valid PID")
	}
	if r.ProcessStartID == "" || len(r.ProcessStartID) > MaxProcessStartIDBytes {
		return invalid("launched process needs a process start ID")
	}
	return nil
}

// WindowsRequest lists the desktop's windows.
type WindowsRequest struct {
	Desktop Handle `json:"desktop"`
	Limit   int    `json:"limit"`
}

func (r WindowsRequest) Validate() error {
	if err := r.Desktop.Validate(); err != nil {
		return invalid("%v", err)
	}
	if r.Limit < 1 || r.Limit > MaxWindows {
		return invalid("windows limit is outside the supported range")
	}
	return nil
}

// Window is a window record of the surface snapshot plus the handle the session contract's bind
// takes.
type Window struct {
	Window Handle `json:"window"`
	surface.WindowInfo
}

func (w Window) Validate() error {
	if err := w.Window.Validate(); err != nil {
		return invalid("%v", err)
	}
	if suffix, ok := strings.CutPrefix(w.ID, "window:"); !ok || suffix == "" {
		return invalid("a desktop window needs an observation ID")
	}
	if w.PID < 1 || w.PID > math.MaxInt32 || len(w.ProcessStartID) > MaxProcessStartIDBytes {
		return invalid("a desktop window needs a valid process")
	}
	if err := w.Bounds.Validate(); err != nil {
		return invalid("%v", err)
	}
	return nil
}

type WindowsResponse struct {
	Windows []Window `json:"windows"`
}

func (r WindowsRequest) ValidateResponse(out WindowsResponse) error {
	if err := r.Validate(); err != nil {
		return err
	}
	if out.Windows == nil || len(out.Windows) > r.Limit {
		return invalid("windows must return a bounded window array")
	}
	handles := make(map[Handle]bool, len(out.Windows))
	ids := make(map[string]bool, len(out.Windows))
	for _, w := range out.Windows {
		if err := w.Validate(); err != nil {
			return err
		}
		if handles[w.Window] || ids[w.ID] {
			return invalid("desktop windows must be unique")
		}
		handles[w.Window] = true
		ids[w.ID] = true
	}
	return nil
}

// The kinds of event wait returns.
const (
	EventWindowOpened  = "window-opened"
	EventWindowClosed  = "window-closed"
	EventWindowMoved   = "window-moved"
	EventWindowFocused = "window-focused"
	EventDamage        = "damage"
)

// EventKinds are the kinds of event, in the order the fixtures list them.
var EventKinds = []string{EventWindowOpened, EventWindowClosed, EventWindowMoved, EventWindowFocused, EventDamage}

// WaitRequest returns the events after a cursor, waiting up to the timeout for the first one.
// An empty After starts at the oldest event the provider still holds. Events lists the kinds
// the caller wants.
type WaitRequest struct {
	Desktop   Handle   `json:"desktop"`
	After     string   `json:"after"`
	Events    []string `json:"events"`
	Limit     int      `json:"limit"`
	TimeoutMS int64    `json:"timeout_ms"`
}

func (r WaitRequest) Validate() error {
	if err := r.Desktop.Validate(); err != nil {
		return invalid("%v", err)
	}
	if len(r.After) > MaxCursorBytes {
		return invalid("wait cursor is too long")
	}
	if len(r.Events) < 1 {
		return invalid("wait needs the event kinds it wants")
	}
	seen := make(map[string]bool, len(r.Events))
	for _, kind := range r.Events {
		if !contains(EventKinds, kind) || seen[kind] {
			return invalid("wait event kinds must be known and unique")
		}
		seen[kind] = true
	}
	if r.Limit < 1 || r.Limit > MaxEvents {
		return invalid("wait limit is outside the supported range")
	}
	return validateTimeout(r.TimeoutMS, MaxTimeoutMS)
}

// Event is one change. A window event names its window, and window-opened and window-moved
// carry its new bounds; a damage event carries the regions that changed, in desktop-global
// points.
type Event struct {
	Kind    string                  `json:"kind"`
	Window  Handle                  `json:"window,omitempty"`
	Bounds  *surface.SurfaceBounds  `json:"bounds,omitempty"`
	Regions []surface.SurfaceBounds `json:"regions,omitempty"`
}

func (e Event) Validate() error {
	switch e.Kind {
	case EventWindowOpened, EventWindowMoved:
		if e.Bounds == nil || e.Bounds.Validate() != nil {
			return invalid("%s needs the window's bounds", e.Kind)
		}
	case EventWindowClosed, EventWindowFocused:
		if e.Bounds != nil {
			return invalid("%s carries no bounds", e.Kind)
		}
	case EventDamage:
		if e.Window != "" || e.Bounds != nil || len(e.Regions) < 1 || len(e.Regions) > MaxRegions {
			return invalid("damage carries only a bounded list of regions")
		}
		for _, region := range e.Regions {
			if err := region.Validate(); err != nil {
				return invalid("%v", err)
			}
		}
		return nil
	default:
		return invalid("event kind is unknown")
	}
	if len(e.Regions) != 0 {
		return invalid("%s carries no regions", e.Kind)
	}
	if err := e.Window.Validate(); err != nil {
		return invalid("%v", err)
	}
	return nil
}

// WaitResponse holds the events and the cursor to pass as the next After. No events at the
// deadline is a success, not a timeout. Dropped says the provider no longer held some events
// after the cursor, so the caller lists the windows again.
type WaitResponse struct {
	Events  []Event `json:"events"`
	Cursor  string  `json:"cursor"`
	Dropped bool    `json:"dropped,omitempty"`
}

func (r WaitRequest) ValidateResponse(out WaitResponse) error {
	if err := r.Validate(); err != nil {
		return err
	}
	if out.Cursor == "" || len(out.Cursor) > MaxCursorBytes {
		return invalid("wait must return a bounded cursor")
	}
	if out.Events == nil || len(out.Events) > r.Limit {
		return invalid("wait must return a bounded event array")
	}
	for _, event := range out.Events {
		if err := event.Validate(); err != nil {
			return err
		}
		if !contains(r.Events, event.Kind) {
			return invalid("wait returned an event kind the caller did not ask for")
		}
	}
	return nil
}

// DestroyResponse is empty. Destroy ends every process launched in the desktop with a confirmed
// stop, then the desktop; its handle and every session on its windows become stale.
type DestroyResponse struct{}

func validateDisplays(displays []surface.DisplayInfo) error {
	if len(displays) < 1 || len(displays) > MaxDisplays {
		return invalid("a desktop has between 1 and %d displays", MaxDisplays)
	}
	ids := make(map[string]bool, len(displays))
	primary := 0
	for _, display := range displays {
		if display.ID == "" || ids[display.ID] {
			return invalid("a display id is required and unique")
		}
		ids[display.ID] = true
		if err := display.Bounds.Validate(); err != nil {
			return invalid("%v", err)
		}
		if math.IsNaN(display.Scale) || display.Scale < 0 || display.Scale > MaxScale {
			return invalid("a display scale is outside the supported range")
		}
		if display.Primary {
			primary++
		}
	}
	if primary != 1 {
		return invalid("a desktop has exactly one primary display")
	}
	return nil
}

func validateFeatures(f Features) error {
	if err := f.Validate(); err != nil {
		return invalid("%v", err)
	}
	return nil
}

func validateTimeout(ms, ceiling int64) error {
	if ms < 1 || ms > ceiling {
		return invalid("timeout is outside the supported range")
	}
	return nil
}

func validEnvName(name string) bool {
	if name == "" || len(name) > MaxEnvNameBytes {
		return false
	}
	for i := 0; i < len(name); i++ {
		c := name[i]
		switch {
		case c == '_' || c >= 'A' && c <= 'Z' || c >= 'a' && c <= 'z':
		case c >= '0' && c <= '9' && i > 0:
		default:
			return false
		}
	}
	return true
}

func contains(list []string, item string) bool {
	for _, x := range list {
		if x == item {
			return true
		}
	}
	return false
}
