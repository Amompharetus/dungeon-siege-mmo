package main

type windowRect struct {
	X, Y, W, H int32
}

// computeSafeWindowRect computes a centered window rectangle clamped inside the given monitor
// work area using signed 32-bit arithmetic. This avoids go-webview2's unsigned uint underflow
// ((uint(screenHeight) - windowHeight) / 2 -> +2,147,483,638 off-screen) on scaled/smaller
// displays such as 1920x1080 @ 150% DPI (1280x720 logical).
func computeSafeWindowRect(workLeft, workTop, workRight, workBottom, desiredW, desiredH, minW, minH int32) (windowRect, int32, int32) {
	workW := workRight - workLeft
	workH := workBottom - workTop
	if workW <= 0 {
		workW = 1280
		workLeft = 0
	}
	if workH <= 0 {
		workH = 720
		workTop = 0
	}

	const margin int32 = 40
	maxW := workW - margin
	if maxW < 400 {
		maxW = workW
	}
	maxH := workH - margin
	if maxH < 300 {
		maxH = workH
	}

	w := desiredW
	if w > maxW {
		w = maxW
	}
	if w < 320 {
		w = workW
	}
	h := desiredH
	if h > maxH {
		h = maxH
	}
	if h < 240 {
		h = workH
	}

	x := workLeft + (workW-w)/2
	y := workTop + (workH-h)/2
	if x < workLeft {
		x = workLeft
	}
	if y < workTop {
		y = workTop
	}

	effMinW := minW
	if effMinW > workW-20 {
		effMinW = workW - 20
	}
	if effMinW > w {
		effMinW = w
	}
	if effMinW < 320 {
		effMinW = 320
	}

	effMinH := minH
	if effMinH > workH-20 {
		effMinH = workH - 20
	}
	if effMinH > h {
		effMinH = h
	}
	if effMinH < 240 {
		effMinH = 240
	}

	return windowRect{X: x, Y: y, W: w, H: h}, effMinW, effMinH
}

// selectUIMode decides whether to open the launcher UI in the user's native web browser instead
// of embedding Microsoft Edge WebView2. Returns (useBrowser, reason).
func selectUIMode(forceBrowser, underWine bool, webview2Version string, webview2Err error) (bool, string) {
	if forceBrowser {
		return true, "browser mode requested"
	}
	if underWine {
		return true, "Wine/Linux environment detected (WebView2 is unsupported under Wine)"
	}
	if webview2Err != nil {
		return true, "WebView2 runtime probe failed: " + webview2Err.Error()
	}
	if webview2Version == "" {
		return true, "Microsoft Edge WebView2 Runtime is not installed"
	}
	return false, ""
}
