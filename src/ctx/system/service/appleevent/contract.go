// Package appleevent defines the system.apple-event/v1 capability served by
// owner-configured macOS hosts. Native dispatch stays in ExtSurface; this package
// owns only the portable wire records and validation.
package appleevent

import (
	"bytes"
	"encoding/json"
	"errors"
	"io"
	"math"
	"unicode/utf8"
)

const Name = "system.apple-event"
const Version = "v1"
const Describe = "commands.describe"
const Invoke = "command.invoke"
const MaximumBytes = 1 << 20

type ValueType string

const (
	String  ValueType = "string"
	Boolean ValueType = "boolean"
	Integer ValueType = "integer"
	Number  ValueType = "number"
	None    ValueType = "none"
)

var ErrInvalid = errors.New("invalid Apple Event value")

// Value carries a typed scalar. None is a reply without a value member.
// Integer is a signed 32-bit value; number is finite IEEE 754.
type Value struct {
	Type  ValueType       `json:"type"`
	Value json.RawMessage `json:"value,omitempty"`
}

func (v *Value) UnmarshalJSON(data []byte) error {
	type plain Value
	var value plain
	if !utf8.Valid(data) {
		return ErrInvalid
	}
	decoder := json.NewDecoder(bytes.NewReader(data))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&value); err != nil {
		return ErrInvalid
	}
	if err := decoder.Decode(new(any)); err != io.EOF {
		return ErrInvalid
	}
	candidate := Value(value)
	if candidate.Validate() != nil {
		return ErrInvalid
	}
	*v = candidate
	return nil
}

func (v Value) Validate() error {
	if v.Type == None {
		if len(v.Value) == 0 {
			return nil
		}
		return ErrInvalid
	}
	if len(v.Value) == 0 || bytes.Equal(bytes.TrimSpace(v.Value), []byte("null")) {
		return ErrInvalid
	}
	switch v.Type {
	case String:
		var text string
		if json.Unmarshal(v.Value, &text) == nil {
			return nil
		}
	case Boolean:
		var flag bool
		if json.Unmarshal(v.Value, &flag) == nil {
			return nil
		}
	case Integer, Number:
		raw := bytes.TrimSpace(v.Value)
		if len(raw) == 0 || raw[0] != '-' && (raw[0] < '0' || raw[0] > '9') {
			return ErrInvalid
		}
		var number json.Number
		if json.Unmarshal(v.Value, &number) != nil {
			return ErrInvalid
		}
		scalar, err := number.Float64()
		if err == nil && !math.IsNaN(scalar) && !math.IsInf(scalar, 0) &&
			(v.Type == Number || scalar >= math.MinInt32 && scalar <= math.MaxInt32 && math.Trunc(scalar) == scalar) {
			return nil
		}
	}
	return ErrInvalid
}

type Target struct {
	BundleIdentifier   string `json:"bundleIdentifier"`
	ProcessIdentifier  int32  `json:"processIdentifier"`
	LaunchMilliseconds int64  `json:"launchMilliseconds"`
}

type Argument struct {
	Name string    `json:"name"`
	Type ValueType `json:"type"`
}

type Command struct {
	ID                  string     `json:"id"`
	Handle              string     `json:"handle"`
	Target              Target     `json:"target"`
	Arguments           []Argument `json:"arguments"`
	ReplyType           ValueType  `json:"replyType"`
	MaxArgumentBytes    int        `json:"maxArgumentBytes"`
	MaxReplyBytes       int        `json:"maxReplyBytes"`
	TimeoutMilliseconds uint32     `json:"timeoutMilliseconds"`
}

type Description struct {
	Commands []Command `json:"commands"`
}
type Invocation struct {
	Command   string           `json:"command"`
	Handle    string           `json:"handle"`
	Arguments map[string]Value `json:"arguments"`
}
