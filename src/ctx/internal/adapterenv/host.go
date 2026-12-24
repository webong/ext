package adapterenv

import (
	"os"
	"strings"
)

// Host supplies CTX's own executable for an adapter's nested calls (EXT_EXECUTABLE): ctx is a
// program, never an ext command, so a nested call runs ctx itself.
func Host(values []string) []string {
	executable, _ := os.Executable()
	result := make([]string, 0, len(values)+1)
	for _, value := range values {
		key, _, _ := strings.Cut(value, "=")
		if !strings.EqualFold(key, "EXT_EXECUTABLE") && !strings.EqualFold(key, "EXT_PRODUCT_PREFIX") {
			result = append(result, value)
		}
	}
	if executable != "" {
		result = append(result, "EXT_EXECUTABLE="+executable)
	}
	return result
}
