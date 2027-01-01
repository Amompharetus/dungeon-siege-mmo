package main

import (
	"bytes"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"image/png"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"sync"
	"testing"
	"time"
)

func buildTest24BitBMP(w, h int) []byte {
	rowStride := ((w*3 + 3) / 4) * 4
	imgSize := rowStride * h
	fileSize := 54 + imgSize
	buf := make([]byte, fileSize)
	buf[0], buf[1] = 'B', 'M'
	binary.LittleEndian.PutUint32(buf[2:6], uint32(fileSize))
	binary.LittleEndian.PutUint32(buf[10:14], 54)
	binary.LittleEndian.PutUint32(buf[14:18], 40)
	binary.LittleEndian.PutUint32(buf[18:22], uint32(w))
	binary.LittleEndian.PutUint32(buf[22:26], uint32(h))
	binary.LittleEndian.PutUint16(buf[26:28], 1)
	binary.LittleEndian.PutUint16(buf[28:30], 24)
	// Put a red pixel at top-left (in bottom-up BMP, row h-1, x=0 -> BGR = 0,0,255)
	p := 54 + (h-1)*rowStride
	buf[p], buf[p+1], buf[p+2] = 0x10, 0x20, 0xF0
	return buf
}

func TestDecodeBMPToPNG(t *testing.T) {
	bmp := buildTest24BitBMP(8, 8)
	out, err := decodeBMPToPNG(bmp)
	if err != nil {
		t.Fatalf("decodeBMPToPNG failed: %v", err)
	}
	img, err := png.Decode(bytes.NewReader(out))
	if err != nil {
		t.Fatalf("invalid PNG output: %v", err)
	}
	if img.Bounds().Dx() != 8 || img.Bounds().Dy() != 8 {
		t.Fatalf("unexpected bounds: %v", img.Bounds())
	}
	r, g, b, a := img.At(0, 0).RGBA()
	if uint8(r>>8) != 0xF0 || uint8(g>>8) != 0x20 || uint8(b>>8) != 0x10 || uint8(a>>8) != 0xFF {
		t.Fatalf("unexpected top-left pixel: rgba=(%x,%x,%x,%x)", r>>8, g>>8, b>>8, a>>8)
	}
}

func TestArmoryBuildProfileAndPrivacy(t *testing.T) {
	tmp := resetWebTestState(t)
	oldWebDir := webDir
	t.Cleanup(func() {
		webDir = oldWebDir
		catalogData = nil
		catalogOnce = sync.Once{}
	})
	webDir = tmp
	catalogData = nil
	catalogOnce = sync.Once{}

	if err := os.MkdirAll(filepath.Join(tmp, "data"), 0o755); err != nil {
		t.Fatal(err)
	}
	wikiJSON := `[
		{"id":"sh_w_g_c_k_l_avg","name":"Large Kite Shield","category":"shields","sub_category":"Shield","rarity":"normal","defense":46,"icon":"b_gui_ig_i_a_shd_116"},
		{"id":"ax_g_c_dsx_bon_avg_dsx_set_zaurask","name":"Axe of the Zaurask Champion","category":"melee","sub_category":"Axe","rarity":"set","set_name":"Fit of the Zaurask Champion","set_compare_name":"zaurask","set_num_items":3,"damage_min":125,"damage_max":275,"icon":"b_gui_ig_i_w_axe_090"},
		{"id":"he_g_c_dsx_set_zaurask","name":"Helm of the Zaurask Champion","category":"armor","sub_category":"Helm","rarity":"set","set_name":"Fit of the Zaurask Champion","set_compare_name":"zaurask","set_num_items":3,"defense":95,"icon":"b_gui_ig_i_a_hlmt_200"},
		{"id":"book_glb_magic_01","name":"Spell Book","category":"magic","rarity":"normal","icon":"b_gui_ig_i_it_magic-book"},
		{"id":"spell_haste","name":"Haste","category":"nature_magic","desc":"Increases speed","mana_cost":15,"required_level":18,"max_level":100,"icon":"b_gui_ig_i_ic_sp_224_inv"}
	]`
	catJSON := `{
		"modifiers":{
			"repellant":{"name":"Repellant","type":"prefix","power":2,"effects":["Adds 6 to Armor"]},
			"ofogresmight":{"name":"Of Ogres Might","type":"suffix","power":5,"effects":["Adds 1 + (#uberlevel*0.05) to Strength"]}
		},
		"extra_items":{
			"ring_common":{"id":"ring_common","name":"Ring","icon":"b_gui_ig_i_it_ring_006","rarity":"normal"}
		},
		"variant_overrides":{
			"sh_w_g_c_k_l_avg":{"o_avg":{"icon":"b_gui_ig_i_a_shd_119","defense":56,"requirements":"strength:42"}},
			"ring_common":{"b_d_fin":{"icon":"b_gui_ig_i_it_ring_004"}}
		},
		"set_bonuses":{
			"ax_g_c_dsx_bon_avg_dsx_set_zaurask":{
				"set_name":"Fit of the Zaurask Champion","set_compare_name":"zaurask","set_num_items":3,
				"tiers":{
					"2":[{"req":1,"text":"Adds 5 Melee Damage"},{"req":2,"text":"7% Chance to Freeze"}],
					"3":[{"req":1,"text":"Adds 25 Melee Damage"},{"req":2,"text":"14% Chance to Freeze"},{"req":3,"text":"3-Piece Mastery"}]
				}
			}
		}
	}`
	_ = os.WriteFile(filepath.Join(tmp, "data", "wiki_items.json"), []byte(wikiJSON), 0o644)
	_ = os.WriteFile(filepath.Join(tmp, "data", "wardrobe_catalog.json"), []byte(catJSON), 0o644)

	partyGas := `
[party]
{
	[members]
	{
		[0]
		{
			[member]
			{
				actor_class = "GRAND MASTER";
				gold = 999999;
				screen_name = "HeroOne";
				selected_active_location = il_active_melee_weapon;
				template_name = halfgiant;
				[inventory]
				{
					[0]
					{
						grid_x = 100;
						inv_location = il_main;
						template_name = secret_backpack_item;
					}
					[1]
					{
						equip_slot = es_shield_hand;
						inv_location = il_shield;
						modifier_prefix_name = repellant;
						modifier_suffix_name = ofogresmight;
						template_name = sh_w_g_c_k_l_avg;
						variation_name = o_avg;
					}
					[2]
					{
						equip_slot = es_weapon_hand;
						inv_location = il_active_melee_weapon;
						template_name = ax_g_c_dsx_bon_avg_dsx_set_zaurask;
					}
					[3]
					{
						equip_slot = es_head;
						inv_location = il_main;
						template_name = he_g_c_dsx_set_zaurask;
					}
					[4]
					{
						equip_slot = es_ring_0;
						inv_location = il_main;
						template_name = ring_common;
						variation_name = b_d_fin;
					}
					[5]
					{
						equip_slot = es_spellbook;
						inv_location = il_main;
						template_name = book_glb_magic_01;
						[spellbook]
						{
							selected_active_location = il_spell_1;
							[inventory]
							{
								[0]
								{
									inv_location = il_spell_1;
									template_name = spell_haste;
								}
							}
						}
					}
				}
				[questbits]
				{
					[0]
					{
						_key = "multiplayer_world";
						[_value]
						{
							[0] { _key = "disp_a8_used"; _value = "true"; }
							[1] { _key = "teleporter_snow_town_sno_r1_active"; _value = "true"; }
							[2] { _key = "2w_teleporter_snow_town_sno_r1_active"; _value = "true"; }
						}
					}
				}
				[skills]
				{
					melee_level = 60.4;
					strength_level = 50.2;
					dexterity_level = 25.0;
					intelligence_level = 15.0;
					ranged_level = 10.0;
					combat_magic_level = 5.0;
					nature_magic_level = 18.5;
					uber_level = 60.4;
				}
			}
		}
	}
}
`
	infoGas := "[info]\n{\nregion = a9_r3_clockroom;\nsave_time = 1795000000;\n}\n"
	dsp := buildTestDsparty(map[string][]byte{
		"party.gas":      []byte(partyGas),
		"info.gas":       []byte(infoGas),
		"portrait-0.bmp": buildTest24BitBMP(64, 64),
	})
	writeTestSaveZip(t, filepath.Join(tmp, "portal-data", "saves", "tester", "current.zip"), map[string][]byte{
		"Save/HeroOne.dsparty": dsp,
	})
	accts := []*Account{{
		Name:    "Tester",
		SaveSHA: "shatest",
		Chars:   map[string]*CharRec{"heroone": {Name: "HeroOne", XP: 50000000, Updated: time.Now().UTC()}},
	}}
	ab, _ := json.Marshal(accts)
	_ = os.WriteFile(filepath.Join(tmp, "portal-data", "accounts.json"), ab, 0o644)

	// Point portalURL to dummy closed server so buildRealmStatus stays offline/fast
	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_ = json.NewEncoder(w).Encode(map[string]any{"server_name": "Test", "servers": []any{}})
	}))
	defer ts.Close()
	portalURL = ts.URL
	realmCache = &cachedBuild[RealmStatus]{ttl: 3 * time.Second, build: buildRealmStatus}

	prof, err := buildArmoryProfile("Tester", "HeroOne")
	if err != nil {
		t.Fatalf("buildArmoryProfile failed: %v", err)
	}
	if prof.Level != 60 || prof.Class != "Grand Master" || prof.Race != "Half-Giant" || prof.Rank != 1 {
		t.Fatalf("unexpected header stats: lvl=%d cls=%q race=%q rank=%d", prof.Level, prof.Class, prof.Race, prof.Rank)
	}
	if !prof.HasPortrait || prof.PortraitURL == "" {
		t.Fatalf("expected portrait URL")
	}

	// Backpack item must NEVER appear
	for sk, it := range prof.Equipment {
		if it.Template == "secret_backpack_item" {
			t.Fatalf("backpack item leaked into slot %s", sk)
		}
	}

	// Shield variation override + prefix/suffix + #uberlevel evaluation (1 + floor(60*0.05) = 4) + Magic rarity
	sh := prof.Equipment["shield"]
	if sh == nil || sh.FullName != "Repellant Large Kite Shield of Ogres Might" || sh.Rarity != "magic" {
		t.Fatalf("unexpected shield: %+v", sh)
	}
	if sh.Icon != "/static/wiki_icons/b_gui_ig_i_a_shd_119.png" || sh.Defense == nil || *sh.Defense != 56 {
		t.Fatalf("shield variation not applied: %+v", sh)
	}
	if len(sh.SuffixBonuses) == 0 || sh.SuffixBonuses[0] != "Adds 4 to Strength" {
		t.Fatalf("expected #uberlevel evaluated to 4, got %+v", sh.SuffixBonuses)
	}

	// Ring variation icon
	rg := prof.Equipment["ring_0"]
	if rg == nil || rg.Icon != "/static/wiki_icons/b_gui_ig_i_it_ring_004.png" {
		t.Fatalf("ring variation icon missing: %+v", rg)
	}

	// Active Set: 2/3 Fit of the Zaurask Champion
	if len(prof.ActiveSets) != 1 || prof.ActiveSets[0].EquippedCount != 2 || prof.ActiveSets[0].TotalPieces != 3 {
		t.Fatalf("unexpected active sets: %+v", prof.ActiveSets)
	}
	// Exact DS1 Combat Vitals (Health, Mana, Melee Damage, Ranged Damage, Armor Rating)
	if prof.CombatStats.Health <= 0 || prof.CombatStats.Mana <= 0 || prof.CombatStats.MeleeDamageMin <= 0 || prof.CombatStats.MeleeDamageMax < prof.CombatStats.MeleeDamageMin || prof.CombatStats.ArmorRating <= 56 {
		t.Fatalf("unexpected combat_stats: %+v", prof.CombatStats)
	}

	// Spellbook: Haste in slot 1
	if prof.Spellbook == nil || len(prof.Spellbook.Spells) != 1 || prof.Spellbook.Spells[0].Name != "Haste" {
		t.Fatalf("unexpected spellbook: %+v", prof.Spellbook)
	}

	// Unlocks: snow_town_sno_r1 Regular+Veteran unlocked, disp_a8 unlocked
	foundSnow := false
	for _, tp := range prof.Unlocks.Teleporters {
		if tp.ID == "snow_town_sno_r1" {
			foundSnow = true
			if !tp.Regular || !tp.Veteran || tp.Elite {
				t.Fatalf("unexpected snow teleporter unlock flags: %+v", tp)
			}
		}
	}
	if !foundSnow {
		t.Fatalf("missing snow_town_sno_r1 teleporter")
	}
	if !prof.Unlocks.Displacers[0].Unlocked || prof.Unlocks.Displacers[1].Unlocked {
		t.Fatalf("unexpected displacer unlocks: %+v", prof.Unlocks.Displacers)
	}

	// Auth gating check: unauthenticated -> 401; authenticated user -> 200; can_browse_armory only for amompharetus
	reqUnauth := httptest.NewRequest("GET", "/api/character?account=Tester&name=HeroOne", nil)
	wUnauth := httptest.NewRecorder()
	handleAPICharacter(wUnauth, reqUnauth)
	if wUnauth.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 unauthenticated, got %d", wUnauth.Code)
	}

	sessionsMu.Lock()
	sessions["tok_other"] = WebSession{Token: "tok_other", Username: "OtherPlayer", ExpiresAt: time.Now().Add(time.Hour)}
	sessions["tok_amom"] = WebSession{Token: "tok_amom", Username: "Amompharetus", IsGM: true, ExpiresAt: time.Now().Add(time.Hour)}
	sessionsMu.Unlock()
	defer func() {
		sessionsMu.Lock()
		delete(sessions, "tok_other")
		delete(sessions, "tok_amom")
		sessionsMu.Unlock()
	}()

	// OtherPlayer with direct link CAN view Armory (200)
	reqOther := httptest.NewRequest("GET", "/api/character?account=Tester&name=HeroOne", nil)
	reqOther.AddCookie(&http.Cookie{Name: "ds1mmo_session", Value: "tok_other"})
	wOther := httptest.NewRecorder()
	handleAPICharacter(wOther, reqOther)
	if wOther.Code != http.StatusOK {
		t.Fatalf("expected 200 for logged-in direct link viewer, got %d: %s", wOther.Code, wOther.Body.String())
	}

	// can_browse_armory is false when unauthenticated, true for all authenticated MMO accounts
	checkBrowse := func(tok string, want bool) {
		r := httptest.NewRequest("GET", "/api/auth/status", nil)
		if tok != "" {
			r.AddCookie(&http.Cookie{Name: "ds1mmo_session", Value: tok})
		}
		w := httptest.NewRecorder()
		handleAuthStatus(w, r)
		var resp map[string]any
		_ = json.Unmarshal(w.Body.Bytes(), &resp)
		if resp["can_browse_armory"] != want {
			t.Fatalf("tok=%s can_browse_armory=%v, want %v", tok, resp["can_browse_armory"], want)
		}
	}
	checkBrowse("", false)
	checkBrowse("tok_other", true)
	checkBrowse("tok_amom", true)
}

func TestTamperedAndBannedCharactersExcludedFromLadderAndArmory(t *testing.T) {
	tmp := resetWebTestState(t)
	oldWebDir := webDir
	t.Cleanup(func() {
		webDir = oldWebDir
		catalogData = nil
		catalogOnce = sync.Once{}
	})
	webDir = tmp
	catalogData = nil
	catalogOnce = sync.Once{}
	_ = os.MkdirAll(filepath.Join(tmp, "data"), 0o755)
	_ = os.WriteFile(filepath.Join(tmp, "data", "wiki_items.json"), []byte(`[]`), 0o644)
	_ = os.WriteFile(filepath.Join(tmp, "data", "wardrobe_catalog.json"), []byte(`{}`), 0o644)

	makeParty := func(name string, uber float64, meleeXP float64) []byte {
		gas := `[party]{[members]{[0]{[member]{actor_class="Warrior";screen_name="` + name + `";template_name=halfgiant;[skills]{` +
			`uber_level=` + formatTestFloat(uber) + `;melee_xp=` + formatTestFloat(meleeXP) + `;}}}}}`
		return buildTestDsparty(map[string][]byte{
			"party.gas":      []byte(gas),
			"info.gas":       []byte("[info]\n{\nregion = town_center;\nsave_time = 1795000000;\n}\n"),
			"portrait-0.bmp": buildTest24BitBMP(8, 8),
		})
	}

	// 1. Tampered/offline-played character (Brutus case: raw lvl 43, 3.8M skill XP, only 27 server XP)
	writeTestSaveZip(t, filepath.Join(tmp, "portal-data", "saves", "brutus", "current.zip"), map[string][]byte{
		"Save/Brutus.dsparty": makeParty("Brutus", 43.1, 3835350),
	})
	// 2. Subtle XP tamper (lvl 1, 50000 skill XP, 0 server XP)
	writeTestSaveZip(t, filepath.Join(tmp, "portal-data", "saves", "sneaky", "current.zip"), map[string][]byte{
		"Save/Sneaky.dsparty": makeParty("Sneaky", 1.0, 50000),
	})
	// 3. Banned account with otherwise valid character
	writeTestSaveZip(t, filepath.Join(tmp, "portal-data", "saves", "banneduser", "current.zip"), map[string][]byte{
		"Save/BannedHero.dsparty": makeParty("BannedHero", 20.0, 120000),
	})
	// 4. Legit high-level character with tiny float rounding drift (+262 XP above 249,859,328)
	writeTestSaveZip(t, filepath.Join(tmp, "portal-data", "saves", "legit", "current.zip"), map[string][]byte{
		"Save/LegitHero.dsparty": makeParty("LegitHero", 70.0, 249859590),
	})
	// 5. Legit recreated Level 0 character whose name had older deleted server XP (35631)
	writeTestSaveZip(t, filepath.Join(tmp, "portal-data", "saves", "recreated", "current.zip"), map[string][]byte{
		"Save/FreshHero.dsparty": makeParty("FreshHero", 0.0, 0),
	})

	now := time.Now().UTC()
	accts := []*Account{
		{Name: "Brutus", SaveSHA: "sb", Chars: map[string]*CharRec{"brutus": {Name: "Brutus", XP: 27, Updated: now}}},
		{Name: "Sneaky", SaveSHA: "ss", Chars: map[string]*CharRec{"sneaky": {Name: "Sneaky", XP: 0, Updated: now}}},
		{Name: "BannedUser", Banned: true, SaveSHA: "sban", Chars: map[string]*CharRec{"bannedhero": {Name: "BannedHero", XP: 120000, Updated: now}}},
		{Name: "Legit", SaveSHA: "sl", Chars: map[string]*CharRec{"legithero": {Name: "LegitHero", XP: 249859328, Updated: now}}},
		{Name: "Recreated", SaveSHA: "sr", Chars: map[string]*CharRec{"freshhero": {Name: "FreshHero", XP: 35631, Updated: now}}},
	}
	ab, _ := json.Marshal(accts)
	_ = os.WriteFile(filepath.Join(tmp, "portal-data", "accounts.json"), ab, 0o644)

	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_ = json.NewEncoder(w).Encode(map[string]any{"server_name": "Test", "servers": []any{}})
	}))
	defer ts.Close()
	portalURL = ts.URL
	realmCache = &cachedBuild[RealmStatus]{ttl: 3 * time.Second, build: buildRealmStatus}

	st := buildRealmStatus()
	if len(st.Ladder) != 2 {
		t.Fatalf("expected exactly 2 valid ladder chars (LegitHero, FreshHero), got %d: %+v", len(st.Ladder), st.Ladder)
	}
	if st.Ladder[0].CharacterName != "LegitHero" || st.Ladder[0].Level != 70 {
		t.Fatalf("expected LegitHero Lv70 at rank #1, got %+v", st.Ladder[0])
	}
	if st.Ladder[1].CharacterName != "FreshHero" || st.Ladder[1].Level != 0 || st.Ladder[1].XP != 0 {
		t.Fatalf("expected recreated FreshHero Lv0 with 0 displayed XP, got %+v", st.Ladder[1])
	}

	// Tampered and banned characters must be excluded from getAccountCharacters too
	if got := getAccountCharacters("Brutus"); len(got) != 0 {
		t.Fatalf("expected Brutus excluded from getAccountCharacters, got %+v", got)
	}
	if got := getAccountCharacters("BannedUser"); len(got) != 0 {
		t.Fatalf("expected BannedUser excluded from getAccountCharacters, got %+v", got)
	}

	// Armory profile & portrait endpoints must return 404 for Brutus, Sneaky, and BannedUser, and 200 for LegitHero
	sessionsMu.Lock()
	sessions["tok_viewer"] = WebSession{Token: "tok_viewer", Username: "Legit", ExpiresAt: time.Now().Add(time.Hour)}
	sessionsMu.Unlock()
	defer func() {
		sessionsMu.Lock()
		delete(sessions, "tok_viewer")
		sessionsMu.Unlock()
	}()

	for _, tc := range []struct {
		acct, name string
		wantCode   int
	}{
		{"Brutus", "Brutus", http.StatusNotFound},
		{"Sneaky", "Sneaky", http.StatusNotFound},
		{"BannedUser", "BannedHero", http.StatusNotFound},
		{"Legit", "LegitHero", http.StatusOK},
		{"Recreated", "FreshHero", http.StatusOK},
	} {
		req := httptest.NewRequest("GET", "/api/character?account="+tc.acct+"&name="+tc.name, nil)
		req.AddCookie(&http.Cookie{Name: "ds1mmo_session", Value: "tok_viewer"})
		w := httptest.NewRecorder()
		handleAPICharacter(w, req)
		if w.Code != tc.wantCode {
			t.Fatalf("armory %s/%s: got %d, want %d (body=%s)", tc.acct, tc.name, w.Code, tc.wantCode, w.Body.String())
		}

		reqP := httptest.NewRequest("GET", "/api/character/portrait?account="+tc.acct+"&name="+tc.name, nil)
		reqP.AddCookie(&http.Cookie{Name: "ds1mmo_session", Value: "tok_viewer"})
		wP := httptest.NewRecorder()
		handleAPICharacterPortrait(wP, reqP)
		if wP.Code != tc.wantCode {
			t.Fatalf("portrait %s/%s: got %d, want %d", tc.acct, tc.name, wP.Code, tc.wantCode)
		}
	}
}

func formatTestFloat(v float64) string {
	b, _ := json.Marshal(v)
	return string(b)
}

func TestAccountArmory(t *testing.T) {
	tmp := resetWebTestState(t)
	oldWebDir := webDir
	t.Cleanup(func() {
		webDir = oldWebDir
	})
	webDir = tmp

	mkParty := func(name, cls, tpl string, lvl float64) []byte {
		partyGas := "[party]\n{\n\t[members]\n\t{\n\t\t[0]\n\t\t{\n\t\t\t[member]\n\t\t\t{\n\t\t\t\tactor_class = \"" + cls + "\";\n\t\t\t\tscreen_name = \"" + name + "\";\n\t\t\t\ttemplate_name = " + tpl + ";\n\t\t\t\t[skills]\n\t\t\t\t{\n\t\t\t\t\tuber_level = " + formatTestFloat(lvl) + ";\n\t\t\t\t}\n\t\t\t}\n\t\t}\n\t}\n}\n"
		infoGas := "[info]\n{\nregion = elddim;\nsave_time = 1795000000;\n}\n"
		return buildTestDsparty(map[string][]byte{
			"party.gas":      []byte(partyGas),
			"info.gas":       []byte(infoGas),
			"portrait-0.bmp": buildTest24BitBMP(32, 32),
		})
	}

	writeTestSaveZip(t, filepath.Join(tmp, "portal-data", "saves", "guildmaster", "current.zip"), map[string][]byte{
		"Save/Alpha.dsparty":   mkParty("Alpha", "GRAND MASTER", "halfgiant", 40.0),
		"Save/Beta.dsparty":    mkParty("Beta", "ARCHMAGE", "dwarf", 12.0),
		"Save/Unlisted.dsparty": mkParty("Unlisted", "CHEATER", "farmboy", 99.0),
	})

	now := time.Now().UTC()
	accts := []*Account{
		{
			Name:    "GuildMaster",
			SaveSHA: "shagm",
			Chars: map[string]*CharRec{
				"alpha": {Name: "Alpha", XP: 8000000, Updated: now},
				"beta":  {Name: "Beta", XP: 50000, Updated: now.Add(-time.Hour)},
			},
		},
		{
			Name:   "BannedAcct",
			Banned: true,
			Chars:  map[string]*CharRec{"evil": {Name: "Evil", XP: 1000, Updated: now}},
		},
	}
	ab, _ := json.Marshal(accts)
	_ = os.WriteFile(filepath.Join(tmp, "portal-data", "accounts.json"), ab, 0o644)

	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_ = json.NewEncoder(w).Encode(map[string]any{"server_name": "Test", "servers": []any{}})
	}))
	defer ts.Close()
	portalURL = ts.URL
	realmCache = &cachedBuild[RealmStatus]{ttl: 3 * time.Second, build: buildRealmStatus}

	// Unauthenticated -> 401
	reqUnauth := httptest.NewRequest("GET", "/api/account/armory?account=GuildMaster", nil)
	wUnauth := httptest.NewRecorder()
	handleAPIAccountArmory(wUnauth, reqUnauth)
	if wUnauth.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 unauthenticated, got %d", wUnauth.Code)
	}

	sessionsMu.Lock()
	sessions["tok_acct"] = WebSession{Token: "tok_acct", Username: "GuildMaster", ExpiresAt: time.Now().Add(time.Hour)}
	sessionsMu.Unlock()
	defer func() {
		sessionsMu.Lock()
		delete(sessions, "tok_acct")
		sessionsMu.Unlock()
	}()

	// Banned & unknown accounts -> 404
	for _, acctName := range []string{"BannedAcct", "DoesNotExist"} {
		req := httptest.NewRequest("GET", "/api/account/armory?account="+acctName, nil)
		req.AddCookie(&http.Cookie{Name: "ds1mmo_session", Value: "tok_acct"})
		w := httptest.NewRecorder()
		handleAPIAccountArmory(w, req)
		if w.Code != http.StatusNotFound {
			t.Fatalf("account %s: got %d, want 404", acctName, w.Code)
		}
	}

	// Valid account (case-insensitive) -> 200 with 2 verified characters sorted by level desc
	req := httptest.NewRequest("GET", "/api/account/armory?account=guildmaster", nil)
	req.AddCookie(&http.Cookie{Name: "ds1mmo_session", Value: "tok_acct"})
	w := httptest.NewRecorder()
	handleAPIAccountArmory(w, req)
	if w.Code != http.StatusOK {
		t.Fatalf("expected 200, got %d (body=%s)", w.Code, w.Body.String())
	}

	var got AccountArmoryResponse
	if err := json.Unmarshal(w.Body.Bytes(), &got); err != nil {
		t.Fatalf("invalid json: %v", err)
	}
	if got.AccountName != "GuildMaster" {
		t.Fatalf("expected canonical AccountName GuildMaster, got %q", got.AccountName)
	}
	if got.TotalCharacters != 2 || len(got.Characters) != 2 {
		t.Fatalf("expected 2 verified characters (Unlisted excluded), got %d: %+v", got.TotalCharacters, got.Characters)
	}
	if got.Characters[0].CharacterName != "Alpha" || got.Characters[1].CharacterName != "Beta" {
		t.Fatalf("unexpected character order: %+v", got.Characters)
	}
	if got.HighestLevel != got.Characters[0].Level || got.TotalXP <= 0 {
		t.Fatalf("unexpected summary: highest=%d totalXP=%d", got.HighestLevel, got.TotalXP)
	}
	if !got.Characters[0].HasPortrait || got.Characters[0].PortraitURL == "" {
		t.Fatalf("expected portrait url for Alpha")
	}
}

func TestAccountArmoryUsesLauncherLastSeenNotInGame(t *testing.T) {
	origPortalDir := portalDir
	origPortalURL := portalURL
	defer func() {
		portalDir = origPortalDir
		portalURL = origPortalURL
		accountZipMu.Lock()
		accountZipCache = map[string]cachedAccountZip{}
		accountZipMu.Unlock()
		realmCache = &cachedBuild[RealmStatus]{ttl: 3 * time.Second, build: buildRealmStatus}
	}()

	tmp := t.TempDir()
	portalDir = tmp
	_ = os.MkdirAll(filepath.Join(tmp, "portal-data", "saves", "launcheruser"), 0o755)
	_ = os.MkdirAll(filepath.Join(tmp, "portal-data"), 0o755)

	partyGas := `[party]{[hero]{[actor]{alignment=aa_good;}[aspect]{model=m_c_gah_fb_pos_a1;}[common]{screen_name="SoloHero";}[skills]{melee_level=30.0;uber_level=30.0;}}}`
	// Character played in-game 5 days ago
	charInGameTime := time.Now().UTC().Add(-5 * 24 * time.Hour)
	infoGas := fmt.Sprintf("[info]\n{\nregion = town_center;\nsave_time = %d;\n}\n", charInGameTime.Unix())
	dsp := buildTestDsparty(map[string][]byte{
		"party.gas": []byte(partyGas),
		"info.gas":  []byte(infoGas),
	})
	writeTestSaveZip(t, filepath.Join(tmp, "portal-data", "saves", "launcheruser", "current.zip"), map[string][]byte{
		"Save/SoloHero.dsparty": dsp,
	})

	// Account was on the launcher 2 hours ago (much newer than 5-day-old in-game character)
	launcherTime := time.Now().UTC().Add(-2 * time.Hour)
	accts := []*Account{{
		Name:             "LauncherUser",
		SaveSHA:          "sha1",
		SaveTime:         charInGameTime,
		LastLogin:        time.Now().UTC().Add(-10 * 24 * time.Hour),
		LauncherLastSeen: launcherTime,
		Chars: map[string]*CharRec{
			"solohero": {Name: "SoloHero", XP: 500000, Updated: charInGameTime},
		},
	}}
	ab, _ := json.Marshal(accts)
	_ = os.WriteFile(filepath.Join(tmp, "portal-data", "accounts.json"), ab, 0o644)

	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/api/presence/account" {
			_ = json.NewEncoder(w).Encode(map[string]any{
				"account":         "LauncherUser",
				"online":          false,
				"launcher_online": false,
				"last_seen":       "2 hours ago",
				"last_seen_time":  launcherTime.Unix(),
			})
			return
		}
		_ = json.NewEncoder(w).Encode(map[string]any{"server_name": "Test", "servers": []any{}})
	}))
	defer ts.Close()
	portalURL = ts.URL
	realmCache = &cachedBuild[RealmStatus]{ttl: 3 * time.Second, build: buildRealmStatus}

	resp, err := buildAccountArmory("LauncherUser")
	if err != nil {
		t.Fatalf("buildAccountArmory failed: %v", err)
	}
	if resp.IsOnline {
		t.Fatalf("expected offline account, got online shard=%q", resp.OnlineShard)
	}
	if resp.LastSeen != "2 hours ago" {
		t.Fatalf("account header LastSeen = %q, want '2 hours ago' (launcher last seen)", resp.LastSeen)
	}
	if len(resp.Characters) != 1 {
		t.Fatalf("expected 1 character, got %d", len(resp.Characters))
	}
	// Character row itself must STILL show in-game last seen (5 days ago), NOT launcher last seen!
	if resp.Characters[0].LastSeen != "5 days ago" {
		t.Fatalf("character row LastSeen = %q, want '5 days ago' (in-game last seen)", resp.Characters[0].LastSeen)
	}

	// Legacy account (LauncherLastSeen zero, 50-day-old LastLogin from saved token, SaveTime 3 hours ago):
	// account header falls back to recent SaveTime instead of showing 50 days / 1 month ago.
	legacySaveTime := time.Now().UTC().Add(-3 * time.Hour)
	legacyAccts := []*Account{{
		Name:      "LegacyUser",
		SaveSHA:   "sha2",
		SaveTime:  legacySaveTime,
		LastLogin: time.Now().UTC().Add(-50 * 24 * time.Hour),
		Chars: map[string]*CharRec{
			"solohero": {Name: "SoloHero", XP: 500000, Updated: legacySaveTime},
		},
	}}
	lab, _ := json.Marshal(legacyAccts)
	_ = os.WriteFile(filepath.Join(tmp, "portal-data", "accounts.json"), lab, 0o644)
	_ = os.MkdirAll(filepath.Join(tmp, "portal-data", "saves", "legacyuser"), 0o755)
	writeTestSaveZip(t, filepath.Join(tmp, "portal-data", "saves", "legacyuser", "current.zip"), map[string][]byte{
		"Save/SoloHero.dsparty": dsp,
	})
	portalURL = "" // force local accounts.json fallback path
	realmCache = &cachedBuild[RealmStatus]{ttl: 3 * time.Second, build: buildRealmStatus}

	legacyResp, err := buildAccountArmory("LegacyUser")
	if err != nil {
		t.Fatalf("buildAccountArmory(LegacyUser) failed: %v", err)
	}
	if legacyResp.LastSeen != "3 hours ago" {
		t.Fatalf("legacy account header LastSeen = %q, want '3 hours ago'", legacyResp.LastSeen)
	}
}
