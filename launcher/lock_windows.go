//go:build windows

package main

import (
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

const (
	waitObject0   = 0x00000000
	waitAbandoned = 0x00000080
	waitTimeout   = 0x00000102
)

func instanceLockName(dir string) string {
	abs, err := filepath.Abs(dir)
	if err != nil {
		abs = filepath.Clean(dir)
	}
	sum := sha256.Sum256([]byte(strings.ToLower(abs)))
	return `Local\DungeonSiegeMMO_Launcher_` + hex.EncodeToString(sum[:8])
}

// acquireInstanceLock ensures only one SiegeLauncher operates on a given game folder at a time.
// If a previous launcher is still finishing its post-game save upload, this waits up to `wait`
// for it to release the mutex so fast relogs work seamlessly without stealing the session lease.
// Ownership stays pinned to one OS thread via runtime.LockOSThread because Win32 mutexes have
// thread affinity (ReleaseMutex must run on the acquiring thread).
func acquireInstanceLock(dir string, wait time.Duration, onWait func()) (func(), error) {
	namePtr, err := syscall.UTF16PtrFromString(instanceLockName(dir))
	if err != nil {
		return nil, err
	}

	resCh := make(chan error, 1)
	releaseCh := make(chan struct{})
	doneCh := make(chan struct{})

	go func() {
		runtime.LockOSThread()
		defer runtime.UnlockOSThread()

		k32 := syscall.NewLazyDLL("kernel32.dll")
		createMutex := k32.NewProc("CreateMutexW")
		waitSingle := k32.NewProc("WaitForSingleObject")
		releaseMutex := k32.NewProc("ReleaseMutex")
		closeHandle := k32.NewProc("CloseHandle")

		h, _, callErr := createMutex.Call(0, 0, uintptr(unsafe.Pointer(namePtr)))
		if h == 0 {
			resCh <- fmt.Errorf("CreateMutexW failed: %v", callErr)
			return
		}

		r, _, _ := waitSingle.Call(h, 0)
		if r == waitTimeout {
			if onWait != nil {
				onWait()
			}
			ms := uint32(wait.Milliseconds())
			if ms == 0 {
				ms = 1
			}
			r, _, _ = waitSingle.Call(h, uintptr(ms))
		}
		if r != waitObject0 && r != waitAbandoned {
			_, _, _ = closeHandle.Call(h)
			resCh <- fmt.Errorf("another Dungeon Siege MMO launcher window is already running for this folder. Close it (or wait for its save upload to finish) before opening a new one")
			return
		}

		resCh <- nil
		<-releaseCh
		_, _, _ = releaseMutex.Call(h)
		_, _, _ = closeHandle.Call(h)
		close(doneCh)
	}()

	if err := <-resCh; err != nil {
		return nil, err
	}

	var once sync.Once
	release := func() {
		once.Do(func() {
			close(releaseCh)
			<-doneCh
		})
	}
	return release, nil
}
