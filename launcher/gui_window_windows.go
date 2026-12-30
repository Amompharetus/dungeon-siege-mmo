//go:build windows

package main

import (
	"fmt"
	"os"
	"path/filepath"
	"syscall"
	"unsafe"

	"github.com/jchv/go-webview2"
)

var (
	user32DLL             = syscall.NewLazyDLL("user32.dll")
	kernel32DLL           = syscall.NewLazyDLL("kernel32.dll")
	dwmapiDLL             = syscall.NewLazyDLL("dwmapi.dll")
	shell32DLL            = syscall.NewLazyDLL("shell32.dll")
	procMessageBoxW       = user32DLL.NewProc("MessageBoxW")
	procSendMessageW      = user32DLL.NewProc("SendMessageW")
	procLoadImageW        = user32DLL.NewProc("LoadImageW")
	procGetModuleHandleW  = kernel32DLL.NewProc("GetModuleHandleW")
	procDwmSetWindowAttr  = dwmapiDLL.NewProc("DwmSetWindowAttribute")
	procShellExecuteW     = shell32DLL.NewProc("ShellExecuteW")
	procSetWindowLongW    = user32DLL.NewProc("SetWindowLongW")
	procSetWindowLongPtrW = user32DLL.NewProc("SetWindowLongPtrW")
	procCallWindowProcW   = user32DLL.NewProc("CallWindowProcW")
)

const (
	mbOK           = 0x00000000
	mbYesNo        = 0x00000004
	mbIconError    = 0x00000010
	mbIconWarning  = 0x00000030
	idYes          = 6
	wmClose        = 0x0010
	wmGetMinMaxInf = 0x0024
	wmSetIcon      = 0x0080
	iconSmall      = 0
	iconBig        = 1
	imageIcon      = 1
	lrDefaultSize  = 0x0040
	gwlWndProc     = ^uintptr(3) // -4 (GWL_WNDPROC)
)

type winPoint struct{ X, Y int32 }
type winMinMaxInfo struct {
	Reserved     winPoint
	MaxSize      winPoint
	MaxPosition  winPoint
	MinTrackSize winPoint
	MaxTrackSize winPoint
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
	_, _, _ = procShellExecuteW.Call(0, uintptr(unsafe.Pointer(verb)), uintptr(unsafe.Pointer(target)), 0, 0, 1)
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
	origWndProc uintptr
	activeApp   *guiApp
)

func launcherWndProc(hwnd, msg, wParam, lParam uintptr) uintptr {
	switch msg {
	case wmGetMinMaxInf:
		if lParam != 0 {
			mmi := (*winMinMaxInfo)(unsafe.Pointer(lParam))
			mmi.MinTrackSize.X = 980
			mmi.MinTrackSize.Y = 640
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

func runNativeWindow(uiURL string, app *guiApp) error {
	// Store WebView2 user data cleanly under LocalAppData so the game folder stays uncluttered.
	dataPath := ""
	if localApp := os.Getenv("LOCALAPPDATA"); localApp != "" {
		dataPath = filepath.Join(localApp, "DungeonSiegeMMO", "LauncherWebView2")
		_ = os.MkdirAll(dataPath, 0o755)
	}

	w := webview2.NewWithOptions(webview2.WebViewOptions{
		Debug:     os.Getenv("DSMMO_LAUNCHER_DEBUG") == "1",
		AutoFocus: true,
		DataPath:  dataPath,
		WindowOptions: webview2.WindowOptions{
			Title:  "Dungeon Siege MMO",
			Width:  1180,
			Height: 740,
			Center: true,
		},
	})
	if w == nil {
		// Graceful fallback if Edge WebView2 runtime is missing on an older/stripped OS
		say("WebView2 runtime unavailable — opening launcher in your default browser (%s).", uiURL)
		openExternalURL(uiURL)
		showNativeErrorBox("Dungeon Siege MMO",
			fmt.Sprintf("Microsoft Edge WebView2 Runtime is not installed on this PC.\n\nThe launcher has been opened in your web browser at:\n%s\n\nKeep this dialog open until you finish playing, or install Microsoft Edge WebView2 Runtime for the native desktop window.", uiURL))
		return nil
	}
	defer w.Destroy()

	hwnd := uintptr(w.Window())
	applyWindowThemeAndIcon(hwnd)

	// Subclass window for minimum size + safe close prompt while playing/saving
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
