package surface

import (
	"encoding/json"
	"math"
	"strings"
)

const maxSessionAXStringBytes = 1 << 20

type SessionAXObserveRequest struct {
	Window      SessionHandle `json:"window"`
	MaxElements int           `json:"max_elements"`
	MaxDepth    int           `json:"max_depth"`
	IncludeText bool          `json:"include_text"`
	TimeoutMS   int64         `json:"timeout_ms"`
}

func (r SessionAXObserveRequest) Validate() error {
	if err := r.Window.Validate(); err != nil {
		return err
	}
	if r.MaxElements < 1 || r.MaxElements > MaxSessionAXElements || r.MaxDepth < 1 || r.MaxDepth > MaxSessionAXDepth {
		return invalid("accessibility limits are outside the supported range")
	}
	return validateSessionTimeout(r.TimeoutMS)
}

type SessionAXElement struct {
	Element            SessionHandle             `json:"element"`
	Parent             SessionHandle             `json:"parent,omitempty"`
	Attributes         map[string]SessionAXValue `json:"attributes"`
	Actions            []string                  `json:"actions"`
	WritableAttributes []string                  `json:"writable_attributes"`
}

type SessionAXObserveResponse struct {
	Status   CollectionStatus   `json:"status"`
	Elements []SessionAXElement `json:"elements"`
}

func (r SessionAXObserveRequest) ValidateResponse(out SessionAXObserveResponse) error {
	if err := r.Validate(); err != nil {
		return err
	}
	if err := out.Status.Validate(); err != nil || (out.Status.State != "complete" && out.Status.State != "partial") {
		return invalid("accessibility observation status must be complete or partial")
	}
	if len(out.Elements) < 1 || len(out.Elements) > r.MaxElements {
		return invalid("accessibility observation must contain a bounded element tree")
	}
	parents := make(map[SessionHandle]SessionHandle, len(out.Elements))
	roots := 0
	for _, element := range out.Elements {
		if err := element.Element.Validate(); err != nil {
			return err
		}
		if _, exists := parents[element.Element]; exists {
			return invalid("accessibility element handles must be unique")
		}
		parents[element.Element] = element.Parent
		if element.Parent == "" {
			roots++
		}
		for name, value := range element.Attributes {
			if err := validateSessionAXName(name); err != nil {
				return err
			}
			if err := value.Validate(); err != nil {
				return err
			}
		}
		for _, names := range [][]string{element.Actions, element.WritableAttributes} {
			if names == nil || len(names) > 256 {
				return invalid("accessibility capability names must be a bounded array")
			}
			for _, name := range names {
				if err := validateSessionAXName(name); err != nil {
					return err
				}
			}
		}
	}
	if roots != 1 {
		return invalid("accessibility observation must contain one root")
	}
	for _, parent := range parents {
		for depth := 1; parent != ""; depth++ {
			next, found := parents[parent]
			if !found || depth > r.MaxDepth {
				return invalid("accessibility parents must form a bounded tree")
			}
			parent = next
		}
	}
	return nil
}

type SessionAXElementRequest struct {
	Window  SessionHandle `json:"window"`
	Element SessionHandle `json:"element"`
}

func (r SessionAXElementRequest) Validate() error {
	if err := r.Window.Validate(); err != nil {
		return err
	}
	return r.Element.Validate()
}

type SessionAXReadRequest struct {
	SessionAXElementRequest
	Attribute string `json:"attribute"`
}

func (r SessionAXReadRequest) Validate() error {
	if err := r.SessionAXElementRequest.Validate(); err != nil {
		return err
	}
	return validateSessionAXName(r.Attribute)
}

type SessionAXReadResponse struct {
	Value *SessionAXValue `json:"value"`
}

func (r SessionAXReadResponse) Validate() error {
	if r.Value == nil {
		return nil
	}
	return r.Value.Validate()
}

type SessionAXSetRequest struct {
	SessionAXReadRequest
	Value SessionAXValue `json:"value"`
}

func (r SessionAXSetRequest) Validate() error {
	if err := r.SessionAXReadRequest.Validate(); err != nil {
		return err
	}
	if err := r.Value.Validate(); err != nil {
		return err
	}
	switch v := r.Value; v.Kind {
	case "point":
		if math.Abs(*v.X) > 1_000_000 || math.Abs(*v.Y) > 1_000_000 {
			return invalid("accessibility point is outside the writable range")
		}
	case "size":
		if *v.Width <= 0 || *v.Height <= 0 || *v.Width > 100_000 || *v.Height > 100_000 {
			return invalid("accessibility size is outside the writable range")
		}
	case "range":
		if *v.Location < 0 || *v.Length < 0 || *v.Location > 1_000_000-*v.Length {
			return invalid("accessibility text range is outside the writable range")
		}
	}
	return nil
}

type SessionAXPerformRequest struct {
	SessionAXElementRequest
	Action string `json:"action"`
}

func (r SessionAXPerformRequest) Validate() error {
	if err := r.SessionAXElementRequest.Validate(); err != nil {
		return err
	}
	return validateSessionAXName(r.Action)
}

// SessionAXValue is a tagged plain-data value. JSON Value holds a string,
// boolean or number for the scalar kinds. The three geometric kinds use
// their named fields, with pointers to preserve required zero coordinates.
type SessionAXValue struct {
	Kind     string          `json:"kind"`
	Value    json.RawMessage `json:"value,omitempty"`
	X        *float64        `json:"x,omitempty"`
	Y        *float64        `json:"y,omitempty"`
	Width    *float64        `json:"width,omitempty"`
	Height   *float64        `json:"height,omitempty"`
	Location *int            `json:"location,omitempty"`
	Length   *int            `json:"length,omitempty"`
}

func (v SessionAXValue) Validate() error {
	hasPoint := v.X != nil || v.Y != nil
	hasSize := v.Width != nil || v.Height != nil
	hasRange := v.Location != nil || v.Length != nil
	if len(v.Value) == 0 {
		switch v.Kind {
		case "point":
			if !hasSize && !hasRange && finiteSessionAXNumber(v.X) && finiteSessionAXNumber(v.Y) {
				return nil
			}
		case "size":
			if !hasPoint && !hasRange && finiteSessionAXNumber(v.Width) && finiteSessionAXNumber(v.Height) {
				return nil
			}
		case "range":
			if !hasPoint && !hasSize && v.Location != nil && v.Length != nil {
				return nil
			}
		}
	} else if !hasPoint && !hasSize && !hasRange {
		switch v.Kind {
		case "string":
			var text *string
			if json.Unmarshal(v.Value, &text) == nil && text != nil && len(*text) <= maxSessionAXStringBytes {
				return nil
			}
		case "boolean":
			var flag *bool
			if json.Unmarshal(v.Value, &flag) == nil && flag != nil {
				return nil
			}
		case "number":
			var number *float64
			if json.Unmarshal(v.Value, &number) == nil && finiteSessionAXNumber(number) {
				return nil
			}
		}
	}
	return invalid("accessibility value does not match its kind")
}

func finiteSessionAXNumber(value *float64) bool {
	return value != nil && !math.IsNaN(*value) && !math.IsInf(*value, 0)
}

func validateSessionAXName(name string) error {
	if !strings.HasPrefix(name, "AX") || len(name) > 128 || strings.ContainsAny(name, "\x00\n\v\f\r\u0085\u2028\u2029") {
		return invalid("invalid accessibility attribute or action name")
	}
	return nil
}
