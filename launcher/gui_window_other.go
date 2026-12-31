//go:build !windows

package main

import "fmt"

func ensureConsoleForCLI() {}

func showNativeErrorBox(title, msg string) {
	fmt.Printf("[%s] %s\n", title, msg)
}

func openExternalURL(u string) {}

func runNativeWindow(uiURL string, app *guiApp) error {
	return run()
}
