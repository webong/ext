package pledge

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sync"
)

// ErrPackageWriterBusy reports that another writer holds an Ext home's package-writer lock, or
// that a stale lock was left behind.
var ErrPackageWriterBusy = errors.New("package writer busy")

// AcquirePackageWriter takes the cooperating-writer lock of an Ext home: the directory
// root/.package-write.lock, which ext package and every product hold across planning, publication
// and trust changes (store operations do not take it themselves). root is created if missing. It
// fails at once on contention with ErrPackageWriterBusy, and never recovers a stale lock: remove one
// only after confirming no writer runs. release is idempotent, and refuses to remove a lock that is
// no longer the one it created.
func (lib *Library) AcquirePackageWriter(root string) (release func() error, err error) {
	root, err = filepath.Abs(root)
	if err != nil {
		return nil, err
	}
	if err := os.MkdirAll(root, 0o700); err != nil {
		return nil, err
	}
	w, err := lib.api.Open("package_writer", map[string]any{"root": root}, nil)
	if err != nil {
		if codeName(err) == "exists" {
			return nil, fmt.Errorf("writer unavailable at %s (another writer or stale lock; remove only after confirming no writer is running): %w",
				filepath.Join(root, ".package-write.lock"), ErrPackageWriterBusy)
		}
		return nil, engineError(err)
	}
	var once sync.Once
	var closeErr error
	return func() error {
		once.Do(func() {
			if err := w.Close(); err != nil {
				closeErr = engineError(err)
			}
		})
		return closeErr
	}, nil
}
