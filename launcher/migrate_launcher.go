package main

import (
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"time"
)

const canonicalLauncherName = "Dungeon Siege MMO.exe"

var legacyLauncherFiles = []string{
	"Dungeon Siege MMO.bat",
	"SiegeLauncher.exe",
	"SiegeLauncher.exe.old",
}

// obsoleteClientFiles are 100% unused 2002-2003 CD installer, Dr. Watson, repack scripts,
// and retired mod files removed automatically from real DS1 MMO installs (next to DSLOA.exe).
var obsoleteClientFiles = []string{
	"Dw15.exe",
	"Enable Online.bat",
	"Enable Reg Patch DS1.bat",
	"Enable Zone Match.bat",
	"Dungeon-Siege-Standard-exe.rar",
	"match.ini",
	"dir.lqd20",
	"system/dir.lqd20",
	"SETUPENU.DLL",
	"Splash.exe",
	"SplashImage.bmp",
	"mgspid.dll",
	"LtDll.dll",
	"DSLOA/XPMap.dsmap",
	"DSLOA/XPRes.dsres",
	"Resources/ikkyo_mpsave_beta_6.dsres",
}

type obsoleteClientDir struct {
	dir        string
	knownFiles []string
}

// obsoleteClientDirs removes only the known junk files inside each folder and then removes
// the folder itself only if it is completely empty (so any personal user files are never lost).
var obsoleteClientDirs = []obsoleteClientDir{
	{dir: "1028", knownFiles: []string{"dir.lqd20", "dwintl.dll"}},
	{dir: "1031", knownFiles: []string{"dir.lqd20", "dwintl.dll"}},
	{dir: "1033", knownFiles: []string{"dir.lqd20", "dwintl.dll"}},
	{dir: "1036", knownFiles: []string{"dir.lqd20", "dwintl.dll"}},
	{dir: "1040", knownFiles: []string{"dir.lqd20", "dwintl.dll"}},
	{dir: "1041", knownFiles: []string{"dir.lqd20", "dwintl.dll", "Reg_Patch_DS1.bat"}},
	{dir: "1042", knownFiles: []string{"dir.lqd20", "dwintl.dll"}},
	{dir: "3082", knownFiles: []string{"dir.lqd20", "dwintl.dll"}},
	{dir: "OPTIONAL FIXES FOR DS1", knownFiles: []string{
		"Fullscreen Mode.bat",
		"Window Mode.bat",
		"Unlimited Window Mode FPS.bat",
		"Mouse Cursor Missing.txt",
	}},
	{dir: "Save Games", knownFiles: []string{"Where Are My Saved Games.txt"}},
}

func exeBaseName(exePath string) string {
	s := strings.ReplaceAll(exePath, `\`, "/")
	if idx := strings.LastIndexByte(s, '/'); idx >= 0 {
		s = s[idx+1:]
	}
	return s
}

func isLegacyLauncherExe(exePath string) bool {
	return strings.EqualFold(exeBaseName(exePath), "SiegeLauncher.exe")
}

func isCanonicalLauncherExe(exePath string) bool {
	return strings.EqualFold(exeBaseName(exePath), canonicalLauncherName)
}

// isLegacyManifestFile reports whether a manifest entry is one of the retired legacy launcher files
// that Dungeon Siege MMO.exe must never re-download once a player has migrated.
func isLegacyManifestFile(cleanPath string) bool {
	if filepath.Dir(cleanPath) != "." {
		return false
	}
	base := filepath.Base(cleanPath)
	return strings.EqualFold(base, "SiegeLauncher.exe") || strings.EqualFold(base, "Dungeon Siege MMO.bat")
}

func hasGameExecutable(dir string) bool {
	if dir == "" {
		return false
	}
	_, err := os.Stat(filepath.Join(dir, "DSLOA.exe"))
	return err == nil
}

// ensureCanonicalLauncherCopy copies the currently running legacy SiegeLauncher.exe into
// Dungeon Siege MMO.exe next to DSLOA.exe if missing or outdated.
func ensureCanonicalLauncherCopy(srcExe, dir string) (string, error) {
	dst := filepath.Join(dir, canonicalLauncherName)
	srcSum, err := fileSHA256(srcExe)
	if err != nil {
		return "", err
	}
	if dstSum, derr := fileSHA256(dst); derr == nil && strings.EqualFold(srcSum, dstSum) {
		return dst, nil
	}
	data, err := os.ReadFile(srcExe)
	if err != nil {
		return "", err
	}
	tmp := dst + ".new"
	if err := os.WriteFile(tmp, data, 0o755); err != nil {
		return "", err
	}
	_ = os.Remove(dst)
	if err := os.Rename(tmp, dst); err != nil {
		_ = os.Remove(tmp)
		return "", err
	}
	return dst, nil
}

// handoffLegacyLauncher migrates a player who launched SiegeLauncher.exe (directly or via
// Dungeon Siege MMO.bat) straight into Dungeon Siege MMO.exe and returns true if the caller
// should exit immediately so the new process can delete the legacy files.
func handoffLegacyLauncher(exe, dir string, rawArgs []string) bool {
	if !isLegacyLauncherExe(exe) || !hasGameExecutable(dir) {
		return false
	}
	target, err := ensureCanonicalLauncherCopy(exe, dir)
	if err != nil {
		logf("legacy migration: could not install %s: %v", canonicalLauncherName, err)
		return false
	}
	fwd := make([]string, 0, len(rawArgs)+1)
	fwd = append(fwd, "--cleanup-legacy")
	for _, a := range rawArgs {
		if a == "--cleanup-legacy" {
			continue
		}
		fwd = append(fwd, a)
	}
	cmd := exec.Command(target, fwd...)
	cmd.Dir = dir
	if err := cmd.Start(); err != nil {
		logf("legacy migration: could not start %s: %v", target, err)
		return false
	}
	logf("legacy migration: handed off to %s; exiting SiegeLauncher.exe", target)
	return true
}

// cleanupObsoleteClientJunk removes obsolete repack, Dr. Watson, CD installer, and retired
// MMO files/folders inside a real game directory containing DSLOA.exe.
func cleanupObsoleteClientJunk(dir string) {
	if !hasGameExecutable(dir) {
		return
	}
	for _, rel := range obsoleteClientFiles {
		p := filepath.Join(dir, filepath.FromSlash(rel))
		st, err := os.Stat(p)
		if err != nil || st.IsDir() {
			continue
		}
		if err := os.Remove(p); err == nil {
			logf("client cleanup: removed %s", rel)
		}
	}
	for _, entry := range obsoleteClientDirs {
		dpath := filepath.Join(dir, filepath.FromSlash(entry.dir))
		st, err := os.Stat(dpath)
		if err != nil || !st.IsDir() {
			continue
		}
		for _, fname := range entry.knownFiles {
			fp := filepath.Join(dpath, fname)
			if fst, err := os.Stat(fp); err == nil && !fst.IsDir() {
				_ = os.Remove(fp)
			}
		}
		// Only succeeds if the folder is completely empty.
		if err := os.Remove(dpath); err == nil {
			logf("client cleanup: removed folder %s", entry.dir)
		}
	}
}

// cleanupLegacyLauncherFiles deletes Dungeon Siege MMO.bat, SiegeLauncher.exe, and
// SiegeLauncher.exe.old inside a real game folder, plus obsolete DS1 installer/repack junk.
// When retry is true, retries briefly while Windows finishes releasing the exiting
// SiegeLauncher.exe handle.
func cleanupLegacyLauncherFiles(dir string, retry bool) {
	if !hasGameExecutable(dir) {
		return
	}
	cleanupObsoleteClientJunk(dir)
	attempts := 1
	if retry {
		attempts = 20
	}
	for i := 0; i < attempts; i++ {
		remaining := 0
		for _, name := range legacyLauncherFiles {
			p := filepath.Join(dir, name)
			if _, err := os.Stat(p); os.IsNotExist(err) {
				continue
			}
			if err := os.Remove(p); err != nil {
				remaining++
			} else {
				logf("legacy migration: removed %s", name)
			}
		}
		if remaining == 0 {
			return
		}
		time.Sleep(250 * time.Millisecond)
	}
}
