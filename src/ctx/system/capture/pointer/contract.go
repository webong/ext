// Package pointer defines system.pointer/v1, whose display grants are separate
// from selected-window input. Native mechanisms belong to the platform SDKs.
package pointer

import "errors"

const Name = "system.pointer"
const Version = "v1"
const MaxLeaseMilliseconds = 60000
const MaxScrollDelta = 1000000

var ErrInvalid = errors.New("invalid display pointer input")

type Display struct {
	ID              string `json:"id"`
	X               int    `json:"x"`
	Y               int    `json:"y"`
	Width           int    `json:"width"`
	Height          int    `json:"height"`
	CoordinateSpace string `json:"coordinateSpace"`
}
type Point struct {
	X int `json:"x"`
	Y int `json:"y"`
}

func (p Point) Validate(display Display) error {
	if display.Width <= 0 || display.Height <= 0 || p.X < 0 || p.Y < 0 || p.X >= display.Width || p.Y >= display.Height {
		return ErrInvalid
	}
	return nil
}
func ValidLease(milliseconds int) bool {
	return milliseconds >= 1 && milliseconds <= MaxLeaseMilliseconds
}
func ValidScroll(delta int) bool { return delta >= -MaxScrollDelta && delta <= MaxScrollDelta }

type Capabilities struct {
	Displays             []Display `json:"displays"`
	Operations           []string  `json:"operations"`
	Buttons              []string  `json:"buttons"`
	ScrollUnit           string    `json:"scrollUnit"`
	MaxLeaseMilliseconds int       `json:"maxLeaseMilliseconds"`
	MaxScrollDelta       int       `json:"maxScrollDelta"`
}
type Open struct {
	Display           Display  `json:"display"`
	Operations        []string `json:"operations"`
	LeaseMilliseconds int      `json:"leaseMilliseconds"`
}
type Session struct {
	Handle                string   `json:"handle"`
	Display               Display  `json:"display"`
	Operations            []string `json:"operations"`
	ExpiresAtMilliseconds int64    `json:"expiresAtMilliseconds"`
	Closed                bool     `json:"closed"`
	CleanupError          string   `json:"cleanupError,omitempty"`
}
