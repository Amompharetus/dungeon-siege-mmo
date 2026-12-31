package main

import (
	"errors"
	"testing"
)

func TestComputeSafeWindowRectNormal1080p(t *testing.T) {
	r, minW, minH := computeSafeWindowRect(0, 0, 1920, 1040, 1180, 740, 980, 640)
	if r.W != 1180 || r.H != 740 {
		t.Fatalf("expected 1180x740, got %dx%d", r.W, r.H)
	}
	if r.X != 370 || r.Y != 150 {
		t.Fatalf("expected centered (370,150), got (%d,%d)", r.X, r.Y)
	}
	if minW != 980 || minH != 640 {
		t.Fatalf("expected min 980x640, got %dx%d", minW, minH)
	}
}

func TestComputeSafeWindowRectScaled150PercentNoUnderflow(t *testing.T) {
	// 1920x1080 @ 150% DPI (DPI-unaware logical screen = 1280x720, work area = 1280x680)
	// Previously triggered go-webview2 unsigned uint underflow: (uint(720)-740)/2 = 2,147,483,638!
	r, minW, minH := computeSafeWindowRect(0, 0, 1280, 680, 1180, 740, 980, 640)
	if r.Y < 0 || r.Y > 680 {
		t.Fatalf("window Y off-screen: %d", r.Y)
	}
	if r.X < 0 || r.X+r.W > 1280 || r.Y+r.H > 680 {
		t.Fatalf("window exceeds work area: %+v", r)
	}
	if r.W != 1180 || r.H != 640 {
		t.Fatalf("expected clamped 1180x640, got %dx%d", r.W, r.H)
	}
	if minW > r.W || minH > r.H {
		t.Fatalf("min track (%dx%d) exceeds window (%dx%d)", minW, minH, r.W, r.H)
	}
}

func TestComputeSafeWindowRectSmallLaptop1366At125(t *testing.T) {
	// 1366x768 @ 125% DPI -> ~1092x582 work area
	r, minW, minH := computeSafeWindowRect(0, 0, 1092, 582, 1180, 740, 980, 640)
	if r.X < 0 || r.Y < 0 || r.X+r.W > 1092 || r.Y+r.H > 582 {
		t.Fatalf("window exceeds small work area: %+v", r)
	}
	if minW > r.W || minH > r.H {
		t.Fatalf("min track (%dx%d) exceeds window (%dx%d)", minW, minH, r.W, r.H)
	}
}

func TestComputeSafeWindowRectOffsetWorkArea(t *testing.T) {
	// Taskbar on top/left (work area starts at 60, 40)
	r, _, _ := computeSafeWindowRect(60, 40, 1920, 1080, 1180, 740, 980, 640)
	if r.X < 60 || r.Y < 40 || r.X+r.W > 1920 || r.Y+r.H > 1080 {
		t.Fatalf("window outside offset work area: %+v", r)
	}
}

func TestSelectUIMode(t *testing.T) {
	if use, _ := selectUIMode(true, false, "131.0.0.0", nil); !use {
		t.Fatal("forceBrowser should use browser mode")
	}
	if use, _ := selectUIMode(false, true, "131.0.0.0", nil); !use {
		t.Fatal("Wine/Linux should always use browser mode")
	}
	if use, _ := selectUIMode(false, false, "", nil); !use {
		t.Fatal("missing WebView2 runtime should fall back to browser mode")
	}
	if use, _ := selectUIMode(false, false, "", errors.New("not found")); !use {
		t.Fatal("WebView2 probe error should fall back to browser mode")
	}
	if use, _ := selectUIMode(false, false, "131.0.2903.51", nil); use {
		t.Fatal("native Windows with WebView2 installed should use native WebView2 window")
	}
}
