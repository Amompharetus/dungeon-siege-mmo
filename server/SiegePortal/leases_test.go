package main

import (
	"bytes"
	"net/http"
	"net/http/httptest"
	"os"
	"strings"
	"testing"
	"time"
)

func newLeaseTestPortal(t *testing.T) *Portal {
	t.Helper()
	dir := t.TempDir()
	if err := os.MkdirAll(dir+"/saves", 0o755); err != nil {
		t.Fatal(err)
	}
	return &Portal{
		cfg:      Config{DataDir: dir, LeaseSeconds: 300, MaxSaveMB: 64, KeepBackups: 20},
		accounts: map[string]*Account{"cake": {Name: "Cake"}},
		leases:   map[string]*lease{},
		refusals: map[string]refusal{},
	}
}

// A lease written by one portal is honoured by the next one, which is what a planned restart looks like.
func TestLeasesSurviveARestart(t *testing.T) {
	p := newLeaseTestPortal(t)
	started := time.Now().Add(-20 * time.Minute).Round(time.Second)
	p.leases["cake"] = &lease{Session: "s-live", Machine: "DESKTOP-G7QHJN3", Server: "na",
		Expires: time.Now().Add(4 * time.Minute), Started: started}
	p.flushLeasesLocked()

	next := newLeaseTestPortal(t)
	next.cfg.DataDir = p.cfg.DataDir
	next.loadLeases()

	l := next.leases["cake"]
	if l == nil {
		t.Fatal("the live session was not carried across the restart")
	}
	if l.Session != "s-live" || l.Machine != "DESKTOP-G7QHJN3" || l.Server != "na" {
		t.Fatalf("lease came back wrong: %+v", l)
	}
	if !l.Started.Equal(started) {
		t.Fatalf("Started not preserved: %v want %v", l.Started, started)
	}
	if !next.checkLease(next.accounts["cake"], "s-live") {
		t.Fatal("checkLease must accept the session that was live before the restart")
	}
}

// A file left behind by a portal that has been down longer than the lease must grant nothing.
func TestExpiredLeasesAreDroppedOnLoad(t *testing.T) {
	p := newLeaseTestPortal(t)
	p.leases["cake"] = &lease{Session: "s-stale", Expires: time.Now().Add(-time.Second)}
	// saveLeasesLocked skips expired entries, so write one straight to the file to prove load drops it too.
	p.leases["cake"].Expires = time.Now().Add(time.Second)
	p.flushLeasesLocked()
	time.Sleep(1100 * time.Millisecond)

	next := newLeaseTestPortal(t)
	next.cfg.DataDir = p.cfg.DataDir
	next.loadLeases()
	if len(next.leases) != 0 {
		t.Fatalf("an expired lease was restored: %+v", next.leases)
	}
}

func putSave(t *testing.T, p *Portal, session string, body []byte) *httptest.ResponseRecorder {
	t.Helper()
	r := httptest.NewRequest("PUT", "/api/save?session="+session, bytes.NewReader(body))
	w := httptest.NewRecorder()
	p.handlePutSave(w, r, p.accounts["cake"])
	return w
}

// The decision table the incident turned on. Only a live lease held by somebody else may refuse a save.
func TestUploadIsRefusedOnlyWhenAnotherSessionHoldsTheAccount(t *testing.T) {
	zip1 := []byte("PK\x03\x04 first")
	zip2 := []byte("PK\x03\x04 second")
	zip3 := []byte("PK\x03\x04 third")

	t.Run("matching lease is accepted", func(t *testing.T) {
		p := newLeaseTestPortal(t)
		p.leases["cake"] = &lease{Session: "s1", Expires: time.Now().Add(time.Minute)}
		if w := putSave(t, p, "s1", zip1); w.Code != 200 {
			t.Fatalf("got %d %s", w.Code, w.Body)
		}
	})

	t.Run("no lease at all is accepted", func(t *testing.T) {
		p := newLeaseTestPortal(t)
		// Exactly the state a restart used to leave behind: the launcher still holds s1, the portal holds nothing.
		if w := putSave(t, p, "s1", zip1); w.Code != 200 {
			t.Fatalf("a save was refused with nobody holding the account: %d %s", w.Code, w.Body)
		}
		if p.accounts["cake"].SaveRev != 1 {
			t.Fatalf("save was not stored, rev=%d", p.accounts["cake"].SaveRev)
		}
	})

	t.Run("expired lease is accepted", func(t *testing.T) {
		p := newLeaseTestPortal(t)
		p.leases["cake"] = &lease{Session: "s-old", Expires: time.Now().Add(-time.Minute)}
		if w := putSave(t, p, "s1", zip1); w.Code != 200 {
			t.Fatalf("got %d %s", w.Code, w.Body)
		}
	})

	t.Run("another live session is refused", func(t *testing.T) {
		p := newLeaseTestPortal(t)
		p.leases["cake"] = &lease{Session: "s2", Machine: "OTHER-PC", Expires: time.Now().Add(time.Minute)}
		w := putSave(t, p, "s1", zip1)
		if w.Code != http.StatusConflict {
			t.Fatalf("a second PC must still be refused, got %d %s", w.Code, w.Body)
		}
		if !strings.Contains(w.Body.String(), "another PC") {
			t.Fatalf("unhelpful error text: %s", w.Body)
		}
		if p.accounts["cake"].SaveRev != 0 {
			t.Fatal("a refused upload must not be stored")
		}
	})

	t.Run("same PC newer launcher window gives clear conflict message", func(t *testing.T) {
		p := newLeaseTestPortal(t)
		p.leases["cake"] = &lease{Session: "s2", Machine: "DESKTOP-SAME", Expires: time.Now().Add(time.Minute)}
		r := httptest.NewRequest("PUT", "/api/save?session=s1&machine=DESKTOP-SAME", bytes.NewReader(zip1))
		w := httptest.NewRecorder()
		p.handlePutSave(w, r, p.accounts["cake"])
		if w.Code != http.StatusConflict {
			t.Fatalf("expected 409, got %d %s", w.Code, w.Body)
		}
		if !strings.Contains(w.Body.String(), "another launcher window on this PC") {
			t.Fatalf("expected same-PC conflict message, got: %s", w.Body)
		}
		if p.accounts["cake"].SaveRev != 0 {
			t.Fatal("a refused upload must not be stored")
		}
	})

	// Accepting a save from a launcher with no lease must not hand it one, or the next PC to start would find
	// the account held by a session nobody is tracking.
	t.Run("accepting without a lease does not create one", func(t *testing.T) {
		p := newLeaseTestPortal(t)
		if w := putSave(t, p, "s1", zip2); w.Code != 200 {
			t.Fatalf("got %d %s", w.Code, w.Body)
		}
		if len(p.leases) != 0 {
			t.Fatalf("an upload invented a lease: %+v", p.leases)
		}
	})

	// The owning session's upload still pushes its expiry out, as it did before.
	t.Run("the owning session's upload extends its lease", func(t *testing.T) {
		p := newLeaseTestPortal(t)
		near := time.Now().Add(2 * time.Second)
		p.leases["cake"] = &lease{Session: "s1", Expires: near}
		if w := putSave(t, p, "s1", zip3); w.Code != 200 {
			t.Fatalf("got %d %s", w.Code, w.Body)
		}
		if !p.leases["cake"].Expires.After(near.Add(time.Minute)) {
			t.Fatalf("lease not extended: %v", p.leases["cake"].Expires)
		}
		if !p.leasesDirty {
			t.Fatal("the moved expiry was not marked for writing")
		}
	})
}
