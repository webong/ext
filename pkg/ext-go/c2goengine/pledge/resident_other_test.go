//go:build !(darwin || linux)

package pledge

func peakResidentBytes() (uint64, bool) { return 0, false }
