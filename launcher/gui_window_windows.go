//go:build windows

package main

import (
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"syscall"
	"time"
	"unsafe"

	"github.com/jchv/go-webview2"
	"github.com/jchv/go-webview2/webviewloader"
)

var (
	user32DLL              = syscall.NewLazyDLL("user32.dll")
	kernel32DLL            = syscall.NewLazyDLL("kernel32.dll")
	ntdllDLL               = syscall.NewLazyDLL("ntdll.dll")
	ole32DLL               = syscall.NewLazyDLL("ole32.dll")
	gdi32DLL               = syscall.NewLazyDLL("gdi32.dll")
	dwmapiDLL              = syscall.NewLazyDLL("dwmapi.dll")
	shell32DLL             = syscall.NewLazyDLL("shell32.dll")
	procMessageBoxW        = user32DLL.NewProc("MessageBoxW")
	procSendMessageW       = user32DLL.NewProc("SendMessageW")
	procPostMessageW       = user32DLL.NewProc("PostMessageW")
	procPostQuitMessage    = user32DLL.NewProc("PostQuitMessage")
	procLoadImageW         = user32DLL.NewProc("LoadImageW")
	procLoadCursorW        = user32DLL.NewProc("LoadCursorW")
	procGetModuleHandleW   = kernel32DLL.NewProc("GetModuleHandleW")
	procAttachConsole      = kernel32DLL.NewProc("AttachConsole")
	procAllocConsole       = kernel32DLL.NewProc("AllocConsole")
	procGlobalAlloc        = kernel32DLL.NewProc("GlobalAlloc")
	procGlobalLock         = kernel32DLL.NewProc("GlobalLock")
	procGlobalUnlock       = kernel32DLL.NewProc("GlobalUnlock")
	procGlobalFree         = kernel32DLL.NewProc("GlobalFree")
	procWineGetVersion     = ntdllDLL.NewProc("wine_get_version")
	procCoInitializeEx     = ole32DLL.NewProc("CoInitializeEx")
	procCoUninitialize     = ole32DLL.NewProc("CoUninitialize")
	procCreateFontW        = gdi32DLL.NewProc("CreateFontW")
	procCreateSolidBrush   = gdi32DLL.NewProc("CreateSolidBrush")
	procDeleteObject       = gdi32DLL.NewProc("DeleteObject")
	procSetTextColor       = gdi32DLL.NewProc("SetTextColor")
	procSetBkColor         = gdi32DLL.NewProc("SetBkColor")
	procSetBkMode          = gdi32DLL.NewProc("SetBkMode")
	procDwmSetWindowAttr   = dwmapiDLL.NewProc("DwmSetWindowAttribute")
	procShellExecuteW      = shell32DLL.NewProc("ShellExecuteW")
	procSetWindowLongW     = user32DLL.NewProc("SetWindowLongW")
	procSetWindowLongPtrW  = user32DLL.NewProc("SetWindowLongPtrW")
	procCallWindowProcW    = user32DLL.NewProc("CallWindowProcW")
	procDefWindowProcW     = user32DLL.NewProc("DefWindowProcW")
	procRegisterClassExW   = user32DLL.NewProc("RegisterClassExW")
	procCreateWindowExW    = user32DLL.NewProc("CreateWindowExW")
	procDestroyWindow      = user32DLL.NewProc("DestroyWindow")
	procShowWindow         = user32DLL.NewProc("ShowWindow")
	procUpdateWindow       = user32DLL.NewProc("UpdateWindow")
	procSetWindowPos       = user32DLL.NewProc("SetWindowPos")
	procGetWindowRect      = user32DLL.NewProc("GetWindowRect")
	procIsWindowVisible    = user32DLL.NewProc("IsWindowVisible")
	procBringWindowToTop   = user32DLL.NewProc("BringWindowToTop")
	procSetForegroundWnd   = user32DLL.NewProc("SetForegroundWindow")
	procSystemParamsInfoW  = user32DLL.NewProc("SystemParametersInfoW")
	procGetSystemMetrics   = user32DLL.NewProc("GetSystemMetrics")
	procGetMessageW        = user32DLL.NewProc("GetMessageW")
	procTranslateMessage   = user32DLL.NewProc("TranslateMessage")
	procDispatchMessageW   = user32DLL.NewProc("DispatchMessageW")
	procOpenClipboard      = user32DLL.NewProc("OpenClipboard")
	procEmptyClipboard     = user32DLL.NewProc("EmptyClipboard")
	procSetClipboardData   = user32DLL.NewProc("SetClipboardData")
	procCloseClipboard     = user32DLL.NewProc("CloseClipboard")
	procSetWindowTextW     = user32DLL.NewProc("SetWindowTextW")
)

const (
	mbOK              = 0x00000000
	mbYesNo           = 0x00000004
	mbIconError       = 0x00000010
	mbIconWarning     = 0x00000030
	idYes             = 6
	wmDestroy         = 0x0002
	wmClose           = 0x0010
	wmGetMinMaxInf    = 0x0024
	wmSetFont         = 0x0030
	wmSetIcon         = 0x0080
	wmCommand         = 0x0111
	wmCtlColorStatic  = 0x0138
	iconSmall         = 0
	iconBig           = 1
	imageIcon         = 1
	lrDefaultSize     = 0x0040
	gwlWndProc        = ^uintptr(3) // -4 (GWL_WNDPROC)
	coinitApartment   = 0x2
	spiGetWorkArea    = 0x0030
	smCXScreen        = 0
	smCYScreen        = 1
	swShowNormal      = 1
	swpShowWindow     = 0x0040
	wsOverlapped      = 0x00000000
	wsCaption         = 0x00C00000
	wsSysMenu         = 0x00080000
	wsMinimizeBox     = 0x00020000
	wsChild           = 0x40000000
	wsVisible         = 0x10000000
	wsTabStop         = 0x00010000
	wsBorder          = 0x00800000
	esReadOnly        = 0x0800
	esAutoHScroll     = 0x0080
	bsPushButton      = 0x0000
	bsDefPushButton   = 0x0001
	idcArrow          = 32512
	transparentBkMode = 1
	gmemMoveable      = 0x0002
	cfUnicodeText     = 13
	attachParentProc  = ^uintptr(0) // (DWORD)-1

	cmdOpenBrowser = 1001
	cmdCopyURL     = 1002
	cmdQuitApp     = 1003
)

type winPoint struct{ X, Y int32 }
type winRect struct{ Left, Top, Right, Bottom int32 }
type winMinMaxInfo struct {
	Reserved     winPoint
	MaxSize      winPoint
	MaxPosition  winPoint
	MinTrackSize winPoint
	MaxTrackSize winPoint
}
type winWndClassExW struct {
	CbSize        uint32
	Style         uint32
	LpfnWndProc   uintptr
	CbClsExtra    int32
	CbWndExtra    int32
	HInstance     uintptr
	HIcon         uintptr
	HCursor       uintptr
	HbrBackground uintptr
	LpszMenuName  *uint16
	LpszClassName *uint16
	HIconSm       uintptr
}
type winMsg struct {
	Hwnd    uintptr
	Message uint32
	WParam  uintptr
	LParam  uintptr
	Time    uint32
	Pt      winPoint
}

// isRunningUnderWine returns (true, version) when running under Wine/Proton/Lutris/Crossover on
// Linux or macOS, using Wine's canonical ntdll!wine_get_version export. Never true on native Windows.
func isRunningUnderWine() (bool, string) {
	if procWineGetVersion.Find() != nil {
		return false, ""
	}
	ptr, _, _ := procWineGetVersion.Call()
	if ptr == 0 {
		return true, "unknown"
	}
	var buf []byte
	for i := uintptr(0); i < 64; i++ {
		b := *(*byte)(unsafe.Pointer(ptr + i))
		if b == 0 {
			break
		}
		buf = append(buf, b)
	}
	return true, string(buf)
}

// ensureConsoleForCLI attaches to the parent terminal or allocates a new console when the GUI
// Windows executable is explicitly invoked with --cli.
func ensureConsoleForCLI() {
	r, _, _ := procAttachConsole.Call(attachParentProc)
	if r == 0 {
		_, _, _ = procAllocConsole.Call()
	}
	if f, err := os.OpenFile("CONIN$", os.O_RDWR, 0); err == nil {
		os.Stdin = f
	}
	if f, err := os.OpenFile("CONOUT$", os.O_RDWR, 0); err == nil {
		os.Stdout = f
		os.Stderr = f
	}
}

func primaryWorkArea() winRect {
	var rc winRect
	if r, _, _ := procSystemParamsInfoW.Call(spiGetWorkArea, 0, uintptr(unsafe.Pointer(&rc)), 0); r != 0 {
		if rc.Right > rc.Left && rc.Bottom > rc.Top {
			return rc
		}
	}
	sw, _, _ := procGetSystemMetrics.Call(smCXScreen)
	sh, _, _ := procGetSystemMetrics.Call(smCYScreen)
	return winRect{Left: 0, Top: 0, Right: int32(sw), Bottom: int32(sh)}
}

func showNativeErrorBox(title, msg string) {
	t, _ := syscall.UTF16PtrFromString(title)
	m, _ := syscall.UTF16PtrFromString(msg)
	_, _, _ = procMessageBoxW.Call(0, uintptr(unsafe.Pointer(m)), uintptr(unsafe.Pointer(t)), mbOK|mbIconError)
}

func showNativeConfirmClose(hwnd uintptr, msg string) bool {
	t, _ := syscall.UTF16PtrFromString("Dungeon Siege MMO")
	m, _ := syscall.UTF16PtrFromString(msg)
	r, _, _ := procMessageBoxW.Call(hwnd, uintptr(unsafe.Pointer(m)), uintptr(unsafe.Pointer(t)), mbYesNo|mbIconWarning)
	return r == idYes
}

func openExternalURL(u string) {
	verb, _ := syscall.UTF16PtrFromString("open")
	target, _ := syscall.UTF16PtrFromString(u)
	_, _, _ = procShellExecuteW.Call(0, uintptr(unsafe.Pointer(verb)), uintptr(unsafe.Pointer(target)), 0, 0, swShowNormal)
}

func copyTextToClipboard(hwnd uintptr, text string) bool {
	u16, err := syscall.UTF16FromString(text)
	if err != nil || len(u16) == 0 {
		return false
	}
	nBytes := uintptr(len(u16) * 2)
	hMem, _, _ := procGlobalAlloc.Call(gmemMoveable, nBytes)
	if hMem == 0 {
		return false
	}
	ptr, _, _ := procGlobalLock.Call(hMem)
	if ptr == 0 {
		_, _, _ = procGlobalFree.Call(hMem)
		return false
	}
	dst := unsafe.Slice((*uint16)(unsafe.Pointer(ptr)), len(u16))
	copy(dst, u16)
	_, _, _ = procGlobalUnlock.Call(hMem)

	if r, _, _ := procOpenClipboard.Call(hwnd); r == 0 {
		_, _, _ = procGlobalFree.Call(hMem)
		return false
	}
	_, _, _ = procEmptyClipboard.Call()
	r, _, _ := procSetClipboardData.Call(cfUnicodeText, hMem)
	_, _, _ = procCloseClipboard.Call()
	if r == 0 {
		_, _, _ = procGlobalFree.Call(hMem)
		return false
	}
	return true
}

func applyWindowThemeAndIcon(hwnd uintptr) {
	if hwnd == 0 {
		return
	}
	// Dark Win10/11 title bar (DWMWA_USE_IMMERSIVE_DARK_MODE = 20, fallback 19)
	dark := int32(1)
	_, _, _ = procDwmSetWindowAttr.Call(hwnd, 20, uintptr(unsafe.Pointer(&dark)), unsafe.Sizeof(dark))
	_, _, _ = procDwmSetWindowAttr.Call(hwnd, 19, uintptr(unsafe.Pointer(&dark)), unsafe.Sizeof(dark))
	// Win11 custom caption color (#1A130D -> COLORREF 0x000D131A) and weathered bronze border (#6B5030 -> 0x0030506B)
	caption := uint32(0x000D131A)
	border := uint32(0x0030506B)
	_, _, _ = procDwmSetWindowAttr.Call(hwnd, 35, uintptr(unsafe.Pointer(&caption)), unsafe.Sizeof(caption))
	_, _, _ = procDwmSetWindowAttr.Call(hwnd, 34, uintptr(unsafe.Pointer(&border)), unsafe.Sizeof(border))

	// Apply embedded PE resource icon (ID 1 from version.rc)
	hInst, _, _ := procGetModuleHandleW.Call(0)
	if hInst != 0 {
		hIconBig, _, _ := procLoadImageW.Call(hInst, 1, imageIcon, 32, 32, lrDefaultSize)
		hIconSmall, _, _ := procLoadImageW.Call(hInst, 1, imageIcon, 16, 16, lrDefaultSize)
		if hIconBig != 0 {
			_, _, _ = procSendMessageW.Call(hwnd, wmSetIcon, iconBig, hIconBig)
		}
		if hIconSmall != 0 {
			_, _, _ = procSendMessageW.Call(hwnd, wmSetIcon, iconSmall, hIconSmall)
		}
	}
}

var (
	origWndProc   uintptr
	activeApp     *guiApp
	activeMinW    int32 = 980
	activeMinH    int32 = 640
	browserURL    string
	browserCopyHW uintptr
	browserBgBr   uintptr
)

func launcherWndProc(hwnd, msg, wParam, lParam uintptr) uintptr {
	switch msg {
	case wmGetMinMaxInf:
		if lParam != 0 {
			mmi := (*winMinMaxInfo)(unsafe.Pointer(lParam))
			mmi.MinTrackSize.X = activeMinW
			mmi.MinTrackSize.Y = activeMinH
		}
		return 0
	case wmClose:
		if activeApp != nil && activeApp.isGameRunningOrSaving() {
			ok := showNativeConfirmClose(hwnd,
				"Dungeon Siege is currently running or saving your character online.\n\n"+
					"Closing the launcher now will stop automatic character backups.\n"+
					"Are you sure you want to close it?")
			if !ok {
				return 0
			}
		}
	}
	r, _, _ := procCallWindowProcW.Call(origWndProc, hwnd, msg, wParam, lParam)
	return r
}

func browserHelperWndProc(hwnd, msg, wParam, lParam uintptr) uintptr {
	switch msg {
	case wmCtlColorStatic:
		_, _, _ = procSetTextColor.Call(wParam, 0x00D8E8F2) // warm parchment (#F2E8D8)
		_, _, _ = procSetBkMode.Call(wParam, transparentBkMode)
		_, _, _ = procSetBkColor.Call(wParam, 0x000D131A)
		return browserBgBr
	case wmCommand:
		id := uint16(wParam & 0xFFFF)
		switch id {
		case cmdOpenBrowser:
			openExternalURL(browserURL)
			return 0
		case cmdCopyURL:
			if copyTextToClipboard(hwnd, browserURL) && browserCopyHW != 0 {
				lbl, _ := syscall.UTF16PtrFromString("Copied!")
				_, _, _ = procSetWindowTextW.Call(browserCopyHW, uintptr(unsafe.Pointer(lbl)))
			}
			return 0
		case cmdQuitApp:
			_, _, _ = procPostMessageW.Call(hwnd, wmClose, 0, 0)
			return 0
		}
	case wmClose:
		if activeApp != nil && activeApp.isGameRunningOrSaving() {
			ok := showNativeConfirmClose(hwnd,
				"Dungeon Siege is currently running or saving your character online.\n\n"+
					"Closing the launcher now will stop automatic character backups.\n"+
					"Are you sure you want to close it?")
			if !ok {
				return 0
			}
		}
		_, _, _ = procDestroyWindow.Call(hwnd)
		return 0
	case wmDestroy:
		_, _, _ = procPostQuitMessage.Call(0)
		return 0
	}
	r, _, _ := procDefWindowProcW.Call(hwnd, msg, wParam, lParam)
	return r
}

// runBrowserModeWindow opens the launcher UI in the user's native system browser (Firefox, Chrome,
// Edge, etc. — including native Linux browsers when launched via Wine/Proton) and keeps a compact
// control window alive for safe shutdown and quick re-opening.
func runBrowserModeWindow(uiURL string, app *guiApp, reason string) error {
	logf("gui: starting Browser Mode (%s) at %s", reason, uiURL)
	say("Opening Dungeon Siege MMO launcher in your web browser: %s", uiURL)
	openExternalURL(uiURL)

	activeApp = app
	browserURL = uiURL

	hInst, _, _ := procGetModuleHandleW.Call(0)
	hCursor, _, _ := procLoadCursorW.Call(0, idcArrow)
	hIconBig, _, _ := procLoadImageW.Call(hInst, 1, imageIcon, 32, 32, lrDefaultSize)
	hIconSmall, _, _ := procLoadImageW.Call(hInst, 1, imageIcon, 16, 16, lrDefaultSize)

	browserBgBr, _, _ = procCreateSolidBrush.Call(0x000D131A) // #1A130D dark LoA bronze-black
	defer func() {
		if browserBgBr != 0 {
			_, _, _ = procDeleteObject.Call(browserBgBr)
			browserBgBr = 0
		}
	}()

	className, _ := syscall.UTF16PtrFromString("DSMMOBrowserHost")
	wc := winWndClassExW{
		CbSize:        uint32(unsafe.Sizeof(winWndClassExW{})),
		LpfnWndProc:   syscall.NewCallback(browserHelperWndProc),
		HInstance:     hInst,
		HIcon:         hIconBig,
		HIconSm:       hIconSmall,
		HCursor:       hCursor,
		HbrBackground: browserBgBr,
		LpszClassName: className,
	}
	_, _, _ = procRegisterClassExW.Call(uintptr(unsafe.Pointer(&wc)))

	wa := primaryWorkArea()
	rect, _, _ := computeSafeWindowRect(wa.Left, wa.Top, wa.Right, wa.Bottom, 490, 225, 420, 200)
	title, _ := syscall.UTF16PtrFromString("Dungeon Siege MMO")
	style := uintptr(wsOverlapped | wsCaption | wsSysMenu | wsMinimizeBox | wsVisible)
	hwnd, _, _ := procCreateWindowExW.Call(
		0,
		uintptr(unsafe.Pointer(className)),
		uintptr(unsafe.Pointer(title)),
		style,
		uintptr(rect.X),
		uintptr(rect.Y),
		uintptr(rect.W),
		uintptr(rect.H),
		0, 0, hInst, 0,
	)
	if hwnd == 0 {
		// Ultra-defensive fallback if even Win32 control window creation fails
		showNativeErrorBox("Dungeon Siege MMO",
			fmt.Sprintf("The launcher has been opened in your web browser at:\n%s\n\nKeep this dialog open until you finish playing.", uiURL))
		return nil
	}
	applyWindowThemeAndIcon(hwnd)

	fontFace, _ := syscall.UTF16PtrFromString("Segoe UI")
	hFont, _, _ := procCreateFontW.Call(
		uintptr(^uint32(15)+1), // -15 px
		0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0,
		uintptr(unsafe.Pointer(fontFace)),
	)
	if hFont != 0 {
		defer procDeleteObject.Call(hFont)
	}
	hFontBold, _, _ := procCreateFontW.Call(
		uintptr(^uint32(17)+1), // -17 px bold
		0, 0, 0, 700, 0, 0, 0, 1, 0, 0, 0, 0,
		uintptr(unsafe.Pointer(fontFace)),
	)
	if hFontBold != 0 {
		defer procDeleteObject.Call(hFontBold)
	}

	makeCtrl := func(cls, text string, st uintptr, x, y, w, h, id uintptr, font uintptr) uintptr {
		c, _ := syscall.UTF16PtrFromString(cls)
		t, _ := syscall.UTF16PtrFromString(text)
		ch, _, _ := procCreateWindowExW.Call(0, uintptr(unsafe.Pointer(c)), uintptr(unsafe.Pointer(t)), st, x, y, w, h, hwnd, id, hInst, 0)
		if ch != 0 && font != 0 {
			_, _, _ = procSendMessageW.Call(ch, wmSetFont, font, 1)
		}
		return ch
	}

	makeCtrl("STATIC", "Dungeon Siege MMO is running in your browser", wsChild|wsVisible, 20, 16, 440, 24, 0, hFontBold)
	makeCtrl("STATIC", "Keep this window open while playing so your characters back up automatically.", wsChild|wsVisible, 20, 44, 440, 36, 0, hFont)
	makeCtrl("EDIT", uiURL, wsChild|wsVisible|wsBorder|esReadOnly|esAutoHScroll, 20, 88, 440, 26, 0, hFont)
	makeCtrl("BUTTON", "Open in Browser", wsChild|wsVisible|wsTabStop|bsDefPushButton, 20, 132, 145, 34, cmdOpenBrowser, hFont)
	browserCopyHW = makeCtrl("BUTTON", "Copy URL", wsChild|wsVisible|wsTabStop|bsPushButton, 175, 132, 110, 34, cmdCopyURL, hFont)
	makeCtrl("BUTTON", "Close Launcher", wsChild|wsVisible|wsTabStop|bsPushButton, 330, 132, 130, 34, cmdQuitApp, hFont)

	_, _, _ = procShowWindow.Call(hwnd, swShowNormal)
	_, _, _ = procUpdateWindow.Call(hwnd)

	var msg winMsg
	for {
		r, _, _ := procGetMessageW.Call(uintptr(unsafe.Pointer(&msg)), 0, 0, 0)
		if int32(r) <= 0 {
			break
		}
		_, _, _ = procTranslateMessage.Call(uintptr(unsafe.Pointer(&msg)))
		_, _, _ = procDispatchMessageW.Call(uintptr(unsafe.Pointer(&msg)))
	}
	return nil
}

func runNativeWindow(uiURL string, app *guiApp) error {
	// Pin this goroutine to a single Win32 OS thread for the entire lifetime of HWND + COM STA +
	// WebView2 message loop. Without LockOSThread, Go can migrate the goroutine during syscalls,
	// stranding the window and COM callbacks on an unpumped OS thread (invisible/hung window).
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()

	// Initialize COM STA explicitly as required by WebView2.
	coHR, _, _ := procCoInitializeEx.Call(0, coinitApartment)
	if coHR == 0 || coHR == 1 { // S_OK or S_FALSE
		defer procCoUninitialize.Call()
	}

	underWine, wineVer := isRunningUnderWine()
	forceBrowser := browserMode || strings.EqualFold(strings.TrimSpace(os.Getenv("DSMMO_LAUNCHER_BROWSER")), "1")

	var wv2Ver string
	var wv2Err error
	if !underWine && !forceBrowser {
		wv2Ver, wv2Err = webviewloader.GetInstalledVersion()
	}
	logf("gui: env wine=%v(%s) force_browser=%v webview2_ver=%q webview2_err=%v co_hr=0x%x",
		underWine, wineVer, forceBrowser, wv2Ver, wv2Err, uint32(coHR))

	if useBrowser, reason := selectUIMode(forceBrowser, underWine, wv2Ver, wv2Err); useBrowser {
		return runBrowserModeWindow(uiURL, app, reason)
	}

	// Store WebView2 user data cleanly under LocalAppData so the game folder stays uncluttered.
	dataPath := ""
	if localApp := os.Getenv("LOCALAPPDATA"); localApp != "" {
		dataPath = filepath.Join(localApp, "DungeonSiegeMMO", "LauncherWebView2")
		_ = os.MkdirAll(dataPath, 0o755)
	}

	wa := primaryWorkArea()
	rect, minW, minH := computeSafeWindowRect(wa.Left, wa.Top, wa.Right, wa.Bottom, 1180, 740, 980, 640)
	activeMinW = minW
	activeMinH = minH
	logf("gui: work_area=(%d,%d)-(%d,%d) target=(%d,%d %dx%d) min=(%dx%d)",
		wa.Left, wa.Top, wa.Right, wa.Bottom, rect.X, rect.Y, rect.W, rect.H, minW, minH)

	// Watchdog: if WebView2 hangs during Embed() or renders a blank/invisible window without ever
	// loading our local UI within 8s, open the launcher automatically in the user's web browser.
	watchdogDone := make(chan struct{})
	defer close(watchdogDone)
	go func() {
		select {
		case <-watchdogDone:
			return
		case <-time.After(8 * time.Second):
			if !app.uiLoaded.Load() {
				say("WebView2 did not load the launcher UI within 8s — opening launcher in your web browser automatically (%s).", uiURL)
				openExternalURL(uiURL)
			}
		}
	}()

	// IMPORTANT: Center MUST remain false so go-webview2 never executes its unsigned uint
	// (screenHeight - windowHeight) / 2 underflow on scaled displays (e.g. 1080p @ 150% -> 1280x720).
	// We explicitly position, size, and show the window via SetWindowPos below.
	w := webview2.NewWithOptions(webview2.WebViewOptions{
		Debug:     os.Getenv("DSMMO_LAUNCHER_DEBUG") == "1",
		AutoFocus: true,
		DataPath:  dataPath,
		WindowOptions: webview2.WindowOptions{
			Title:  "Dungeon Siege MMO",
			Width:  uint(rect.W),
			Height: uint(rect.H),
			Center: false,
		},
	})
	if w == nil || uintptr(w.Window()) == 0 {
		logf("gui: webview2.NewWithOptions returned nil/zero HWND — falling back to Browser Mode")
		return runBrowserModeWindow(uiURL, app, "WebView2 failed to initialize")
	}
	defer w.Destroy()

	hwnd := uintptr(w.Window())
	applyWindowThemeAndIcon(hwnd)

	// Force-place centered inside the visible work area and bring to foreground.
	_, _, _ = procSetWindowPos.Call(
		hwnd, 0,
		uintptr(rect.X), uintptr(rect.Y), uintptr(rect.W), uintptr(rect.H),
		swpShowWindow,
	)
	_, _, _ = procShowWindow.Call(hwnd, swShowNormal)
	_, _, _ = procUpdateWindow.Call(hwnd)
	_, _, _ = procBringWindowToTop.Call(hwnd)
	_, _, _ = procSetForegroundWnd.Call(hwnd)

	var actual winRect
	_, _, _ = procGetWindowRect.Call(hwnd, uintptr(unsafe.Pointer(&actual)))
	vis, _, _ := procIsWindowVisible.Call(hwnd)
	logf("gui: native window ready hwnd=0x%x visible=%d rect=(%d,%d)-(%d,%d)",
		hwnd, vis, actual.Left, actual.Top, actual.Right, actual.Bottom)

	// Subclass window for safe minimum size + close prompt while playing/saving.
	activeApp = app
	cb := syscall.NewCallback(launcherWndProc)
	if unsafe.Sizeof(uintptr(0)) == 8 {
		origWndProc, _, _ = procSetWindowLongPtrW.Call(hwnd, gwlWndProc, cb)
	} else {
		origWndProc, _, _ = procSetWindowLongW.Call(hwnd, gwlWndProc, cb)
	}

	w.Navigate(uiURL)
	w.Run()
	return nil
}
