package main

import (
	"os"
	"path/filepath"
	"testing"
)

func TestLegacyLauncherMigrationHelpers(t *testing.T) {
	if !isLegacyLauncherExe(`C:\Games\DS1\SiegeLauncher.exe`) || isLegacyLauncherExe(`C:\Games\DS1\Dungeon Siege MMO.exe`) {
		t.Fatal("isLegacyLauncherExe mismatch")
	}
	if !isCanonicalLauncherExe(`C:\Games\DS1\Dungeon Siege MMO.exe`) || isCanonicalLauncherExe(`C:\Games\DS1\SiegeLauncher.exe`) {
		t.Fatal("isCanonicalLauncherExe mismatch")
	}
	if !isLegacyManifestFile("SiegeLauncher.exe") || !isLegacyManifestFile("Dungeon Siege MMO.bat") {
		t.Fatal("expected legacy manifest files to be recognized")
	}
	if isLegacyManifestFile("Dungeon Siege MMO.exe") || isLegacyManifestFile("Resources/foo.dsres") {
		t.Fatal("non-legacy manifest files must not be skipped")
	}

	// Build folder without DSLOA.exe must NOT be touched by cleanupLegacyLauncherFiles
	buildDir := t.TempDir()
	keepBat := filepath.Join(buildDir, "Dungeon Siege MMO.bat")
	keepExe := filepath.Join(buildDir, "SiegeLauncher.exe")
	_ = os.WriteFile(keepBat, []byte("bat"), 0o644)
	_ = os.WriteFile(keepExe, []byte("exe"), 0o644)
	cleanupLegacyLauncherFiles(buildDir, false)
	if _, err := os.Stat(keepBat); err != nil {
		t.Fatal("cleanup must not delete files when DSLOA.exe is absent")
	}
	if _, err := os.Stat(keepExe); err != nil {
		t.Fatal("cleanup must not delete SiegeLauncher.exe when DSLOA.exe is absent")
	}

	// Real game folder with DSLOA.exe copies legacy exe to Dungeon Siege MMO.exe and removes legacy files
	installDir := t.TempDir()
	_ = os.WriteFile(filepath.Join(installDir, "DSLOA.exe"), []byte("game"), 0o644)
	srcLegacy := filepath.Join(installDir, "SiegeLauncher.exe")
	_ = os.WriteFile(srcLegacy, []byte("new-launcher-bytes"), 0o755)
	_ = os.WriteFile(filepath.Join(installDir, "SiegeLauncher.exe.old"), []byte("old-bytes"), 0o755)
	_ = os.WriteFile(filepath.Join(installDir, "Dungeon Siege MMO.bat"), []byte("@echo off\r\nSiegeLauncher.exe\r\n"), 0o644)

	dst, err := ensureCanonicalLauncherCopy(srcLegacy, installDir)
	if err != nil {
		t.Fatalf("ensureCanonicalLauncherCopy: %v", err)
	}
	got, err := os.ReadFile(dst)
	if err != nil || string(got) != "new-launcher-bytes" {
		t.Fatalf("canonical exe mismatch: err=%v content=%q", err, string(got))
	}

	cleanupLegacyLauncherFiles(installDir, false)
	for _, gone := range legacyLauncherFiles {
		if _, err := os.Stat(filepath.Join(installDir, gone)); !os.IsNotExist(err) {
			t.Fatalf("expected legacy file %s to be deleted", gone)
		}
	}
	if _, err := os.Stat(dst); err != nil {
		t.Fatalf("expected %s to remain intact: %v", canonicalLauncherName, err)
	}
}

func TestCleanupObsoleteClientJunk(t *testing.T) {
	// Folder without DSLOA.exe must not be touched
	nonGame := t.TempDir()
	_ = os.WriteFile(filepath.Join(nonGame, "SETUPENU.DLL"), []byte("x"), 0o644)
	_ = os.MkdirAll(filepath.Join(nonGame, "1033"), 0o755)
	_ = os.WriteFile(filepath.Join(nonGame, "1033", "dwintl.dll"), []byte("x"), 0o644)
	cleanupObsoleteClientJunk(nonGame)
	if _, err := os.Stat(filepath.Join(nonGame, "SETUPENU.DLL")); err != nil {
		t.Fatal("must not delete files outside a real DS1 install")
	}

	// Real game folder with DSLOA.exe: cleans all known junk files & empty junk dirs, preserves required files and custom files
	dir := t.TempDir()
	_ = os.WriteFile(filepath.Join(dir, "DSLOA.exe"), []byte("game"), 0o644)
	_ = os.MkdirAll(filepath.Join(dir, "system", "mss"), 0o755)
	_ = os.WriteFile(filepath.Join(dir, "system", "mss", "Mp3dec.asi"), []byte("audio"), 0o644)
	_ = os.MkdirAll(filepath.Join(dir, "DSLOA"), 0o755)
	_ = os.MkdirAll(filepath.Join(dir, "Resources"), 0o755)

	for _, rel := range obsoleteClientFiles {
		p := filepath.Join(dir, filepath.FromSlash(rel))
		_ = os.MkdirAll(filepath.Dir(p), 0o755)
		_ = os.WriteFile(p, []byte("junk"), 0o644)
	}
	for _, entry := range obsoleteClientDirs {
		d := filepath.Join(dir, filepath.FromSlash(entry.dir))
		_ = os.MkdirAll(d, 0o755)
		for _, f := range entry.knownFiles {
			_ = os.WriteFile(filepath.Join(d, f), []byte("junk"), 0o644)
		}
	}

	cleanupObsoleteClientJunk(dir)

	for _, rel := range obsoleteClientFiles {
		if _, err := os.Stat(filepath.Join(dir, filepath.FromSlash(rel))); !os.IsNotExist(err) {
			t.Fatalf("expected obsolete file %s to be deleted", rel)
		}
	}
	for _, entry := range obsoleteClientDirs {
		if _, err := os.Stat(filepath.Join(dir, filepath.FromSlash(entry.dir))); !os.IsNotExist(err) {
			t.Fatalf("expected obsolete dir %s to be removed", entry.dir)
		}
	}
	// Core audio plugin inside system/mss must stay intact
	if _, err := os.Stat(filepath.Join(dir, "system", "mss", "Mp3dec.asi")); err != nil {
		t.Fatalf("expected system/mss/Mp3dec.asi to remain intact: %v", err)
	}

	// Safety check: if a player placed a personal save file inside Save Games/, keep it and the folder
	_ = os.MkdirAll(filepath.Join(dir, "Save Games"), 0o755)
	_ = os.WriteFile(filepath.Join(dir, "Save Games", "Where Are My Saved Games.txt"), []byte("info"), 0o644)
	_ = os.WriteFile(filepath.Join(dir, "Save Games", "MyRealSave.dssave"), []byte("precious"), 0o644)
	cleanupObsoleteClientJunk(dir)
	if _, err := os.Stat(filepath.Join(dir, "Save Games", "Where Are My Saved Games.txt")); !os.IsNotExist(err) {
		t.Fatal("expected placeholder txt inside Save Games to be deleted")
	}
	if _, err := os.Stat(filepath.Join(dir, "Save Games", "MyRealSave.dssave")); err != nil {
		t.Fatal("expected personal save inside Save Games to be preserved")
	}
}
