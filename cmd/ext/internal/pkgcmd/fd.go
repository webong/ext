package pkgcmd

import (
	"fmt"

	"runtime"
	"strconv"
	"strings"
)

// commandFDs selects only the inherited descriptors named by declared flags.
// C duplicates them during graph start; the host retains ownership.
// A package cannot request arbitrary descriptors; ext supplies the allowed
// flag names from its verified command declaration.
func commandFDs(args, flags []string) ([]int, error) {
	if len(flags) == 0 {
		return nil, nil
	}
	allowed := map[string]bool{}
	for _, flag := range flags {
		allowed[flag] = true
	}
	requested := map[int]bool{}
	for i := 0; i < len(args); i++ {
		flag, value, inline := strings.Cut(args[i], "=")
		if !allowed[flag] {
			continue
		}
		if !inline {
			i++
			if i >= len(args) {
				return nil, fmt.Errorf("%s needs a descriptor number", flag)
			}
			value = args[i]
		}
		n, err := strconv.Atoi(value)
		if err != nil || n < 3 || n > 64 {
			return nil, fmt.Errorf("%s needs a descriptor from 3 to 64", flag)
		}
		requested[n] = true
	}
	if len(requested) == 0 {
		return nil, nil
	}
	if runtime.GOOS == "windows" {
		return nil, fmt.Errorf("inherited numeric descriptors are unavailable on Windows")
	}
	out := make([]int, 0, len(requested))
	for n := range requested {
		out = append(out, n)
	}
	return out, nil
}
