package main

import (
	"strings"
	"testing"
	"time"
)

func TestInstanceLockWaitsForFastRelogAndBlocksOverlap(t *testing.T) {
	dir := t.TempDir()

	// 1. Acquire immediately when idle
	waited := false
	rel1, err := acquireInstanceLock(dir, 500*time.Millisecond, func() { waited = true })
	if err != nil {
		t.Fatalf("first acquire failed: %v", err)
	}
	if waited {
		t.Fatal("first acquire should not have waited")
	}

	// 2. While held past timeout, a second launcher is refused cleanly
	waited2 := false
	if rel2, err := acquireInstanceLock(dir, 120*time.Millisecond, func() { waited2 = true }); err == nil {
		rel2()
		t.Fatal("second acquire should have timed out while first lock was held")
	} else if !strings.Contains(err.Error(), "already running") {
		t.Fatalf("unexpected error: %v", err)
	}
	if !waited2 {
		t.Fatal("expected onWait callback when lock is contended")
	}

	// 3. Fast relog: first launcher releases after 100ms, second waits and succeeds cleanly
	go func() {
		time.Sleep(100 * time.Millisecond)
		rel1()
		rel1() // idempotent release must be safe
	}()
	waited3 := false
	rel3, err := acquireInstanceLock(dir, 2*time.Second, func() { waited3 = true })
	if err != nil {
		t.Fatalf("fast-relog acquire should have succeeded after release: %v", err)
	}
	defer rel3()
	if !waited3 {
		t.Fatal("expected fast-relog acquire to wait briefly")
	}

	// 4. Separate game folders do not block each other
	otherDir := t.TempDir()
	relOther, err := acquireInstanceLock(otherDir, 200*time.Millisecond, nil)
	if err != nil {
		t.Fatalf("separate directory should not be blocked: %v", err)
	}
	relOther()
}
