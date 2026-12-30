//go:build !windows

package main

import (
	"fmt"
	"os"
	"path/filepath"
	"sync"
	"syscall"
	"time"
)

func acquireInstanceLock(dir string, wait time.Duration, onWait func()) (func(), error) {
	lockDir := filepath.Join(dir, "SiegeHostLogs")
	_ = os.MkdirAll(lockDir, 0o755)
	lockPath := filepath.Join(lockDir, ".launcher.lock")
	f, err := os.OpenFile(lockPath, os.O_CREATE|os.O_RDWR, 0o644)
	if err != nil {
		return nil, err
	}
	err = syscall.Flock(int(f.Fd()), syscall.LOCK_EX|syscall.LOCK_NB)
	if err != nil {
		if onWait != nil {
			onWait()
		}
		deadline := time.Now().Add(wait)
		for err != nil && time.Now().Before(deadline) {
			time.Sleep(25 * time.Millisecond)
			err = syscall.Flock(int(f.Fd()), syscall.LOCK_EX|syscall.LOCK_NB)
		}
		if err != nil {
			_ = f.Close()
			return nil, fmt.Errorf("another Dungeon Siege MMO launcher window is already running for this folder. Close it (or wait for its save upload to finish) before opening a new one")
		}
	}
	var once sync.Once
	release := func() {
		once.Do(func() {
			_ = syscall.Flock(int(f.Fd()), syscall.LOCK_UN)
			_ = f.Close()
		})
	}
	return release, nil
}
