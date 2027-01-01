(function () {
  const NONCE = window.__LAUNCHER_NONCE__ || '';
  let state = null;
  let friendsState = { friends: [], incoming: [], outgoing: [], local_mode: false };
  let authMode = 'register';
  let listeningSlot = -1;
  let pendingJoinServerId = '';
  let pendingRemoveFriend = '';
  let pwConfirmMismatch = false;
  let patchNotesData = { configured: false, notes: [] };
  let activePatchNoteId = '';
  let latestPatchLabel = '';
  let dmSummary = { unread: {}, total_unread: 0, last: {} };
  let activeDMPeer = '';
  let dmMessages = [];
  let dmLastID = 0;
  let dmPollTimer = null;
  let dmSummaryTimer = null;
  let chatroomOpen = false;
  let chatroomMinimized = false;
  let chatroomUnread = 0;
  let chatroomOpenCount = 0;
  let chatroomMessages = [];
  let chatroomLastID = 0;
  let chatroomPollTimer = null;
  let addFriendMsgTimer = null;
  let realmsRefreshing = false;

  const esc = (s) => String(s == null ? '' : s)
    .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;').replace(/'/g, '&#39;');

  async function api(path, method = 'GET', body = null) {
    const opts = {
      method,
      headers: { 'X-Launcher-Token': NONCE }
    };
    if (body != null) {
      opts.headers['Content-Type'] = 'application/json';
      opts.body = JSON.stringify(body);
    }
    const res = await fetch(path, opts);
    let data = {};
    try { data = await res.json(); } catch (_) {}
    if (!res.ok) {
      const err = new Error(data.error || data.message || `Request failed (${res.status})`);
      err.status = res.status;
      err.data = data;
      throw err;
    }
    return data;
  }

  function showToast(_kind, _message) {
    // Floating notification popups are intentionally disabled.
  }

  function setFriendsFormMsg(text, isErr = false) {
    const el = document.getElementById('add-friend-msg');
    if (!el) return;
    if (addFriendMsgTimer) { clearTimeout(addFriendMsgTimer); addFriendMsgTimer = null; }
    if (!text) {
      el.classList.add('hidden');
      el.textContent = '';
      return;
    }
    el.textContent = text;
    el.className = 'friends-form-msg' + (isErr ? ' err' : '');
    addFriendMsgTimer = setTimeout(() => {
      el.classList.add('hidden');
      addFriendMsgTimer = null;
    }, 4200);
  }

  function formatChatTime(iso) {
    if (!iso) return '';
    const d = new Date(iso);
    if (isNaN(d.getTime())) return '';
    return d.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit', hour12: false });
  }

  function updateChatroomOpenCount(n) {
    chatroomOpenCount = Math.max(0, parseInt(n || 0, 10) || 0);
    const label = `${chatroomOpenCount} in chat`;
    const numEl = document.getElementById('chatroom-card-num');
    const dotEl = document.getElementById('chatroom-card-dot');
    const modEl = document.getElementById('chatroom-modal-count');
    if (numEl) numEl.textContent = (chatroomOpen && chatroomMinimized) ? `Minimized \u00b7 ${label}` : label;
    if (dotEl) dotEl.classList.toggle('is-on', chatroomOpenCount > 0 || chatroomOpen);
    if (modEl) modEl.textContent = label;
    updateChatroomDockUI();
  }

  function updateChatroomDockUI() {
    const dock = document.getElementById('friends-chatroom-dock');
    const leaveBtn = document.getElementById('btn-leave-chatroom-dock');
    const badge = document.getElementById('chatroom-min-badge');
    const numEl = document.getElementById('chatroom-card-num');
    const dotEl = document.getElementById('chatroom-card-dot');
    const isMin = chatroomOpen && chatroomMinimized;
    if (dock) dock.classList.toggle('is-minimized', isMin);
    if (leaveBtn) leaveBtn.classList.toggle('hidden', !isMin);
    if (badge) {
      badge.textContent = String(chatroomUnread);
      badge.classList.toggle('hidden', !isMin || chatroomUnread <= 0);
    }
    if (numEl) {
      const label = `${chatroomOpenCount} in chat`;
      numEl.textContent = isMin ? `Minimized \u00b7 ${label}` : label;
    }
    if (dotEl) dotEl.classList.toggle('is-on', chatroomOpenCount > 0 || chatroomOpen);
  }

  function formatOnlineFriendSub(f) {
    const sh = (f && f.shard ? String(f.shard).trim() : '');
    if (sh) return `Online \u00b7 ${sh}`;
    return 'Online';
  }

  function formatOfflineFriendSub(f) {
    const ls = (f && f.last_seen ? String(f.last_seen).trim() : '');
    if (!ls || ls.toLowerCase() === 'online' || ls.toLowerCase() === 'offline') {
      return 'Offline';
    }
    if (/^last seen\b/i.test(ls)) return ls;
    return `Last seen ${ls}`;
  }

  function openModal(id) {
    document.getElementById(id).classList.remove('hidden');
  }

  function closeModal(id) {
    document.getElementById(id).classList.add('hidden');
    if (id === 'settings-modal') stopHotkeyCapture();
  }

  function extractPatchBadgeLabel(notes) {
    if (!Array.isArray(notes) || notes.length === 0) return '';
    for (const n of notes) {
      const title = String((n && n.title) || '').trim();
      if (!title) continue;
      const m = title.match(/\bpatch\s+v?([0-9]+(?:\.[0-9a-zA-Z_-]+)*)/i);
      if (m) return `Patch ${m[1]}`;
    }
    return String((notes[0] && notes[0].title) || '').trim();
  }

  function updatePatchBadge() {
    const el = document.getElementById('patch-badge');
    if (!el) return;
    const fallback = `Patch ${(state && state.version) || '1.4.6'}`;
    el.textContent = latestPatchLabel || fallback;
  }

  async function syncLatestPatchMeta(forceRefresh = false) {
    try {
      const data = await api('/api/patchnotes' + (forceRefresh ? '?refresh=1' : ''));
      if (data && Array.isArray(data.notes) && data.notes.length > 0) {
        patchNotesData = data;
        const lbl = extractPatchBadgeLabel(data.notes);
        if (lbl) {
          latestPatchLabel = lbl;
          updatePatchBadge();
        }
      }
    } catch (_) {}
  }

  // ==================== RENDER MAIN STATE ====================
  function renderState(st) {
    state = st;
    window.__LAUNCHER_STATE__ = st;

    updatePatchBadge();

    // Folder validity banner
    const folderBanner = document.getElementById('folder-error-banner');
    if (st.ready && !st.game_dir_valid && st.game_dir_err) {
      folderBanner.classList.remove('hidden');
      document.getElementById('folder-error-text').textContent = st.game_dir_err;
    } else {
      folderBanner.classList.add('hidden');
    }

    // Header account cluster
    const acctCluster = document.getElementById('account-cluster');
    if (st.logged_in && st.account) {
      acctCluster.classList.remove('hidden');
      document.getElementById('top-account-name').textContent = st.account;
      document.getElementById('settings-account-name').textContent = st.account;
    } else {
      acctCluster.classList.add('hidden');
    }

    // Switch Auth vs Play stage
    const authStage = document.getElementById('auth-stage');
    const playStage = document.getElementById('play-stage');
    const friendsSignedOut = document.getElementById('friends-signed-out');
    const friendsBody = document.getElementById('friends-body');

    if (!st.logged_in && (st.ready || !st.has_saved_session)) {
      authStage.classList.remove('hidden');
      playStage.classList.add('hidden');
      friendsSignedOut.classList.remove('hidden');
      friendsBody.classList.add('hidden');
      document.getElementById('btn-refresh-friends').classList.add('hidden');
      document.getElementById('friends-online-count').textContent = '';
      // Invite field visibility
      const invWrap = document.getElementById('auth-invite-wrap');
      if (st.invite_required) invWrap.classList.remove('hidden');
      else invWrap.classList.add('hidden');
    } else {
      authStage.classList.add('hidden');
      playStage.classList.remove('hidden');
      if (st.logged_in) {
        friendsSignedOut.classList.add('hidden');
        friendsBody.classList.remove('hidden');
        document.getElementById('btn-refresh-friends').classList.remove('hidden');
      } else {
        friendsSignedOut.classList.remove('hidden');
        friendsBody.classList.add('hidden');
        document.getElementById('btn-refresh-friends').classList.add('hidden');
      }
    }

    // Pending save notice
    document.getElementById('pending-save-notice').classList.toggle('hidden', !st.has_pending_save);

    // Portal offline notice
    const portalNotice = document.getElementById('portal-offline-notice');
    if (st.ready && !st.portal_reachable && st.portal_err) {
      portalNotice.classList.remove('hidden');
      document.getElementById('portal-offline-text').textContent = st.portal_err;
    } else {
      portalNotice.classList.add('hidden');
    }

    // New account password confirmation modal
    if (st.needs_pw_confirm) {
      openModal('pwconfirm-modal');
    } else {
      document.getElementById('pwconfirm-modal').classList.add('hidden');
    }

    renderRealms(st);
    renderLaunchDock(st);
    renderSettings(st);
    updateChatroomOpenCount(st.chatroom_open_count || 0);
    if (!st.logged_in) {
      if (chatroomOpen) closeChatroom(false);
      if (activeDMPeer) closeDM();
      stopDMSummaryPolling();
    } else {
      startDMSummaryPolling();
    }
  }

  function renderRealms(st) {
    const grid = document.getElementById('realms-grid');
    const servers = (st && st.servers) || [];
    let totalOnline = 0;
    let anyOnline = false;

    if (realmsRefreshing && servers.length === 0) {
      grid.innerHTML = `
        <div class="realms-loading-card">
          <span class="mini-spinner" aria-hidden="true"></span>
          <span>Checking realms...</span>
        </div>
      `;
    } else {
      grid.innerHTML = servers.map(sv => {
        const selected = (sv.id || '').toLowerCase() === ((st && st.server_id) || '').toLowerCase();
        const playersNum = parseInt(sv.players || '0', 10) || 0;
        if (sv.online) {
          totalOnline += playersNum;
          anyOnline = true;
        }

        let dotCls = 'offline';
        let stateLabel = 'Offline';
        if (sv.online) {
          dotCls = 'online';
          const cap = sv.max_players > 0 ? `${playersNum}/${sv.max_players}` : String(playersNum);
          stateLabel = `Online \u00b7 ${cap} Players`;
        } else if (sv.on_demand) {
          dotCls = 'sleeping';
          if (sv.instance_state === 'pending' || sv.instance_state === 'running') {
            stateLabel = 'Starting up...';
          } else {
            stateLabel = 'Sleeping \u00b7 Starts in ~1 min';
          }
        }

        const idLow = (sv.id || '').toLowerCase();
        const regLow = (sv.region || '').toLowerCase();
        let flagSrc = '/assets/flag-us.svg';
        if (idLow === 'eu' || regLow === 'eu') flagSrc = '/assets/flag-eu.svg';

        const checkSvg = selected
          ? '<svg viewBox="0 0 24 24" width="12" height="12" fill="none" stroke="currentColor" stroke-width="3.2" stroke-linecap="round" stroke-linejoin="round"><polyline points="20 6 9 17 4 12"/></svg>'
          : '';

        const stateHTML = realmsRefreshing
          ? '<span class="mini-spinner realm-spinner" aria-hidden="true"></span><span class="realm-refresh-txt">Checking status...</span>'
          : `<span class="realm-dot ${dotCls}"></span><span>${esc(stateLabel)}</span>`;

        const disabledAttr = ((st && st.busy) || realmsRefreshing) ? 'disabled' : '';

        return `
          <button type="button" class="realm-card ${selected ? 'selected' : ''} ${realmsRefreshing ? 'is-refreshing' : ''}" data-select-realm="${esc(sv.id)}" ${disabledAttr}>
            <div class="realm-left">
              <img src="${flagSrc}" alt="${esc(sv.region || sv.id)}" class="realm-flag" draggable="false">
              <div style="min-width:0;">
                <div class="realm-name-row">
                  <span class="realm-name">${esc(sv.name)}</span>
                </div>
                <div class="realm-state">
                  ${stateHTML}
                </div>
              </div>
            </div>
            <div class="realm-check">${checkSvg}</div>
          </button>
        `;
      }).join('');
    }

    const totalDot = document.getElementById('total-players-dot');
    const totalTxt = document.getElementById('total-players-text');
    if (realmsRefreshing || !st || !st.ready) {
      totalDot.classList.remove('is-on');
      totalTxt.textContent = 'Checking realms...';
    } else if (!st.portal_reachable) {
      totalDot.classList.remove('is-on');
      totalTxt.textContent = 'Portal unreachable';
    } else {
      totalDot.classList.toggle('is-on', anyOnline);
      totalTxt.textContent = anyOnline
        ? `${totalOnline} ${totalOnline === 1 ? 'adventurer' : 'adventurers'} online`
        : 'Realms standing by';
    }
  }

  function isSettingsLocked(st) {
    if (!st) return false;
    return !!(st.settings_locked || st.phase === 'playing' || st.phase === 'saving' || st.phase === 'syncing' || st.phase === 'launching' || st.phase === 'waking');
  }

  function renderLaunchDock(st) {
    const locked = isSettingsLocked(st);
    const s = st.settings || {};
    const resChip = (s.resolution && s.resolution !== 'auto') ? s.resolution : 'Auto';
    document.getElementById('chip-res-val').textContent = resChip;
    const keys = s.ability_keys || ['Q', 'W', 'E', 'R'];
    const allOff = keys.every(k => k === 'Off');
    document.getElementById('chip-keys-val').textContent = allOff ? 'Off' : keys.join(' / ');
    document.getElementById('chip-lang-val').textContent = (s.language === 'fr') ? 'FR' : 'EN';

    // Grey out & disable all launcher setting triggers while the game is running/launching/saving.
    const lockMsg = 'Close Dungeon Siege to change settings';
    const setBtnLock = (id, unlockedTitle) => {
      const el = document.getElementById(id);
      if (!el) return;
      el.disabled = locked;
      el.classList.toggle('is-locked', locked);
      if (unlockedTitle) el.title = locked ? lockMsg : unlockedTitle;
    };
    setBtnLock('btn-settings', 'Account & Settings');
    setBtnLock('hero-btn-settings', 'Account & Settings');
    setBtnLock('btn-logout', 'Sign Out');
    setBtnLock('chip-res', 'Change Screen Resolution');
    setBtnLock('chip-lang', 'Change Language');
    setBtnLock('chip-keys', 'Configure Ability Hotkeys');

    const dot = document.getElementById('dock-status-dot');
    const txt = document.getElementById('dock-status-text');
    const track = document.getElementById('dock-progress-track');
    const fill = document.getElementById('dock-progress-fill');
    const playBtn = document.getElementById('btn-play');
    const playLbl = document.getElementById('btn-play-label');
    const playSub = document.getElementById('btn-play-sub');

    txt.textContent = st.status_text || 'Ready to enter the Utraean Peninsula';
    dot.className = 'status-dot' + (st.phase === 'playing' ? ' playing' : (st.busy ? ' busy' : ''));

    const showBar = st.phase === 'updating' || st.phase === 'waking' || st.phase === 'syncing' || st.phase === 'launching' || st.phase === 'saving';
    track.classList.toggle('hidden', !showBar);
    if (showBar) {
      if (st.progress_total > 0) {
        fill.classList.remove('indeterminate');
        const pct = Math.min(100, Math.max(6, Math.round((st.progress_done / st.progress_total) * 100)));
        fill.style.width = pct + '%';
      } else {
        fill.classList.add('indeterminate');
        fill.style.width = '';
      }
    }

    const sel = (st.servers || []).find(sv => (sv.id || '').toLowerCase() === (st.server_id || '').toLowerCase());
    playBtn.classList.toggle('is-playing', st.phase === 'playing');
    const updBtn = document.getElementById('hero-btn-updates');
    if (updBtn) {
      const isUpd = st.phase === 'updating';
      updBtn.classList.toggle('is-spinning', isUpd);
      updBtn.disabled = !!st.busy;
    }

    if (!st.ready || st.phase === 'updating') {
      playBtn.disabled = true;
      playLbl.textContent = 'UPDATING';
      playSub.textContent = 'Syncing game files';
    } else if (!st.game_dir_valid || !st.portal_reachable || !st.logged_in) {
      playBtn.disabled = true;
      playLbl.textContent = 'PLAY';
      playSub.textContent = !st.game_dir_valid ? 'DSLOA.exe missing' : (!st.portal_reachable ? 'Offline' : 'Sign in required');
    } else if (st.phase === 'waking') {
      playBtn.disabled = true;
      playLbl.textContent = 'STARTING';
      playSub.textContent = 'Waking realm...';
    } else if (st.phase === 'syncing' || st.phase === 'launching') {
      playBtn.disabled = true;
      playLbl.textContent = 'LAUNCHING';
      playSub.textContent = 'Syncing save';
    } else if (st.phase === 'playing') {
      playBtn.disabled = true;
      playLbl.textContent = 'IN GAME';
      playSub.textContent = st.active_realm || 'Dungeon Siege running';
    } else if (st.phase === 'saving') {
      playBtn.disabled = true;
      playLbl.textContent = 'SAVING';
      playSub.textContent = 'Backing up character';
    } else if (!sel) {
      playBtn.disabled = true;
      playLbl.textContent = 'PLAY';
      playSub.textContent = 'Select a realm';
    } else {
      playBtn.disabled = false;
      playLbl.textContent = 'PLAY';
      playSub.textContent = sel.name;
    }
  }

  function renderSettings(st) {
    const s = st.settings || {};
    const selEl = document.getElementById('set-res-select');
    const customRow = document.getElementById('custom-res-row');
    const customInput = document.getElementById('set-res-custom');
    const opts = s.resolution_options || [];
    const curRes = s.resolution || 'auto';

    let matched = false;
    let html = opts.map(o => {
      if (o.value.toLowerCase() === curRes.toLowerCase()) matched = true;
      const star = (o.value !== 'auto' && o.same_shape) ? ' \u2605' : '';
      return `<option value="${esc(o.value)}">${esc(o.label + star)}</option>`;
    }).join('');
    html += `<option value="__custom__">Custom resolution...</option>`;
    selEl.innerHTML = html;

    if (matched) {
      selEl.value = curRes;
      customRow.classList.add('hidden');
    } else {
      selEl.value = '__custom__';
      customRow.classList.remove('hidden');
      customInput.value = curRes;
    }

    if (s.desktop_width > 0 && s.desktop_height > 0) {
      document.getElementById('res-desktop-hint').textContent =
        `Your display reports ${s.desktop_width}x${s.desktop_height}. Lower resolutions make the 2002 HUD larger. Options marked \u2605 match your screen shape (no black bars).`;
    }

    const lang = s.language === 'fr' ? 'fr' : 'en';
    document.getElementById('lang-btn-en').classList.toggle('active', lang === 'en');
    document.getElementById('lang-btn-fr').classList.toggle('active', lang === 'fr');

    const keys = s.ability_keys || ['Q', 'W', 'E', 'R'];
    for (let i = 0; i < 4; i++) {
      const btn = document.querySelector(`[data-bind-slot="${i}"]`);
      if (btn && listeningSlot !== i) {
        btn.textContent = keys[i] || 'Off';
      }
    }

    // Enforce disabled/greyed-out state inside Account & Settings modal while in-game
    const locked = isSettingsLocked(st);
    if (locked && listeningSlot >= 0) stopHotkeyCapture();
    const lockBanner = document.getElementById('settings-lock-banner');
    if (lockBanner) lockBanner.classList.toggle('hidden', !locked);
    const modalBody = document.getElementById('settings-modal-body');
    if (modalBody) {
      modalBody.classList.toggle('is-settings-locked', locked);
      modalBody.querySelectorAll('input, select, button').forEach(el => {
        if (el.id === 'settings-btn-armory') return;
        el.disabled = locked;
      });
    }
  }

  // ==================== RENDER FRIENDS SIDEBAR ====================
  function renderFriends(fst) {
    friendsState = fst || { friends: [], incoming: [], outgoing: [], local_mode: false };
    const friends = friendsState.friends || [];
    const incoming = friendsState.incoming || [];
    const outgoing = friendsState.outgoing || [];

    const online = friends.filter(f => f.online);
    const offline = friends.filter(f => !f.online);

    document.getElementById('friends-online-count').textContent = `${online.length} Online`;
    document.getElementById('incoming-count').textContent = String(incoming.length);
    document.getElementById('online-count').textContent = String(online.length);
    document.getElementById('offline-count').textContent = String(offline.length);
    document.getElementById('outgoing-count').textContent = String(outgoing.length);

    document.getElementById('group-incoming').classList.toggle('hidden', incoming.length === 0);
    document.getElementById('group-outgoing').classList.toggle('hidden', outgoing.length === 0);
    document.getElementById('group-online').classList.toggle('hidden', online.length === 0);
    document.getElementById('group-offline').classList.toggle('hidden', offline.length === 0);

    const isEmpty = friends.length === 0 && incoming.length === 0 && outgoing.length === 0;
    document.getElementById('friends-empty').classList.toggle('hidden', !isEmpty);

    const shieldIcon = '<svg viewBox="0 0 24 24" width="12" height="12" fill="none" stroke="currentColor" stroke-width="2"><path d="M12 22s8-4 8-10V5l-8-3-8 3v7c0 6 8 10 8 10z"/></svg>';
    const msgIcon = '<svg viewBox="0 0 24 24" width="12" height="12" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M21 15a2 2 0 0 1-2 2H7l-4 4V5a2 2 0 0 1 2-2h14a2 2 0 0 1 2 2z"/></svg>';
    const unreadMap = (dmSummary && dmSummary.unread) || {};
    const unreadFor = (acct) => unreadMap[String(acct || '').toLowerCase()] || 0;

    // Incoming requests
    document.getElementById('list-incoming').innerHTML = incoming.map(r => `
      <div class="friend-row">
        <div class="friend-main" data-open-armory="${esc(r.account)}" title="View ${esc(r.account)}'s Account Armory">
          <span class="friend-dot ${r.online ? 'online' : ''}"></span>
          <div class="friend-info">
            <div class="friend-name">${esc(r.account)}</div>
            <div class="friend-sub">Wants to be friends</div>
          </div>
        </div>
        <div class="friend-actions">
          <button type="button" class="f-act-btn accept" data-friend-act="accept" data-friend-acct="${esc(r.account)}" title="Accept">&#x2713;</button>
          <button type="button" class="f-act-btn remove" data-friend-act="decline" data-friend-acct="${esc(r.account)}" title="Decline">&times;</button>
        </div>
      </div>
    `).join('');

    // Online friends
    document.getElementById('list-online').innerHTML = online.map(f => {
      const sub = formatOnlineFriendSub(f);
      const u = unreadFor(f.account);
      const badge = u > 0 ? `<span class="dm-unread-badge">${u}</span>` : '';
      return `
        <div class="friend-row">
          <div class="friend-main" data-open-armory="${esc(f.account)}" title="Open ${esc(f.account)}'s Account Armory">
            <span class="friend-dot online"></span>
            <div class="friend-info">
              <div class="friend-name is-online">${esc(f.account)}${badge}</div>
              <div class="friend-sub is-online">${esc(sub)}</div>
            </div>
          </div>
          <div class="friend-actions">
            <button type="button" class="f-act-btn ${u > 0 ? 'has-unread' : ''}" data-open-dm="${esc(f.account)}" title="Direct Message ${esc(f.account)}">${msgIcon}</button>
            <button type="button" class="f-act-btn" data-open-armory="${esc(f.account)}" title="Account Armory">${shieldIcon}</button>
            <button type="button" class="f-act-btn remove" data-ask-remove="${esc(f.account)}" title="Remove Friend">&times;</button>
          </div>
        </div>
      `;
    }).join('');

    // Offline friends
    document.getElementById('list-offline').innerHTML = offline.map(f => {
      const sub = formatOfflineFriendSub(f);
      const u = unreadFor(f.account);
      const badge = u > 0 ? `<span class="dm-unread-badge">${u}</span>` : '';
      return `
        <div class="friend-row">
          <div class="friend-main" data-open-armory="${esc(f.account)}" title="Open ${esc(f.account)}'s Account Armory">
            <span class="friend-dot"></span>
            <div class="friend-info">
              <div class="friend-name">${esc(f.account)}${badge}</div>
              <div class="friend-sub">${esc(sub)}</div>
            </div>
          </div>
          <div class="friend-actions">
            <button type="button" class="f-act-btn ${u > 0 ? 'has-unread' : ''}" data-open-dm="${esc(f.account)}" title="Direct Message ${esc(f.account)}">${msgIcon}</button>
            <button type="button" class="f-act-btn" data-open-armory="${esc(f.account)}" title="Account Armory">${shieldIcon}</button>
            <button type="button" class="f-act-btn remove" data-ask-remove="${esc(f.account)}" title="Remove Friend">&times;</button>
          </div>
        </div>
      `;
    }).join('');

    // Outgoing sent requests
    document.getElementById('list-outgoing').innerHTML = outgoing.map(r => `
      <div class="friend-row">
        <div class="friend-main" data-open-armory="${esc(r.account)}" title="Open ${esc(r.account)}'s Account Armory">
          <span class="friend-dot ${r.online ? 'online' : ''}"></span>
          <div class="friend-info">
            <div class="friend-name">${esc(r.account)}</div>
            <div class="friend-sub">Request sent</div>
          </div>
        </div>
        <div class="friend-actions">
          <button type="button" class="f-act-btn remove" data-friend-act="cancel" data-friend-acct="${esc(r.account)}" title="Cancel Request">&times;</button>
        </div>
      </div>
    `).join('');
  }

  async function refreshFriends(force = false, showLoading = false) {
    if (!state || !state.logged_in) return;
    const bar = document.getElementById('friends-loading-bar');
    const btn = document.getElementById('btn-refresh-friends');
    const started = Date.now();
    if (showLoading) {
      if (bar) bar.classList.remove('hidden');
      if (btn) { btn.classList.add('is-spinning'); btn.disabled = true; }
    }
    try {
      const [fst, dms] = await Promise.all([
        api('/api/friends' + (force ? '?force=1' : '')),
        api('/api/dm/summary').catch(() => dmSummary)
      ]);
      if (showLoading) {
        const elapsed = Date.now() - started;
        if (elapsed < 320) await new Promise(r => setTimeout(r, 320 - elapsed));
      }
      if (dms) dmSummary = dms;
      renderFriends(fst);
    } catch (_) {
    } finally {
      if (showLoading) {
        if (bar) bar.classList.add('hidden');
        if (btn) { btn.classList.remove('is-spinning'); btn.disabled = false; }
      }
    }
  }

  // ==================== DIRECT MESSAGES ====================
  async function refreshDMSummary() {
    if (!state || !state.logged_in) return;
    try {
      const res = await api('/api/dm/summary');
      dmSummary = res || { unread: {}, total_unread: 0, last: {} };
      if (friendsState) renderFriends(friendsState);
    } catch (_) {}
  }

  function startDMSummaryPolling() {
    if (dmSummaryTimer) return;
    refreshDMSummary();
    dmSummaryTimer = setInterval(refreshDMSummary, 8000);
  }

  function stopDMSummaryPolling() {
    if (dmSummaryTimer) { clearInterval(dmSummaryTimer); dmSummaryTimer = null; }
    dmSummary = { unread: {}, total_unread: 0, last: {} };
  }

  function renderDMMessages() {
    const box = document.getElementById('dm-messages');
    if (!box) return;
    const nearBottom = (box.scrollHeight - box.scrollTop - box.clientHeight) < 80 || dmMessages.length <= 1;
    if (dmMessages.length === 0) {
      box.innerHTML = `<div class="chat-empty-hint">No direct messages with ${esc(activeDMPeer)} yet. Say hello below.</div>`;
      return;
    }
    const myLow = ((state && state.account) || '').toLowerCase();
    box.innerHTML = dmMessages.map(m => {
      const isSelf = (m.from || '').toLowerCase() === myLow;
      return `
        <div class="chat-msg ${isSelf ? 'is-self' : 'is-peer'}">
          <div class="chat-msg-meta">
            <button type="button" class="chat-msg-author" data-open-armory="${esc(m.from)}" title="Open ${esc(m.from)}'s Account Armory">${esc(m.from)}</button>
            <span class="chat-msg-time">${esc(formatChatTime(m.ts))}</span>
          </div>
          <div class="chat-msg-text">${esc(m.text)}</div>
        </div>
      `;
    }).join('');
    if (nearBottom) box.scrollTop = box.scrollHeight;
  }

  async function pollDM() {
    if (!activeDMPeer) return;
    const peer = activeDMPeer;
    try {
      const res = await api(`/api/dm/messages?with=${encodeURIComponent(peer)}&after=${dmLastID}&mark_read=1`);
      if (activeDMPeer !== peer) return;
      const incoming = (res && res.messages) || [];
      if (incoming.length > 0) {
        const seen = new Set(dmMessages.map(m => m.id));
        for (const m of incoming) {
          if (!seen.has(m.id)) {
            dmMessages.push(m);
            if (m.id > dmLastID) dmLastID = m.id;
          }
        }
        renderDMMessages();
        if (dmSummary && dmSummary.unread) {
          delete dmSummary.unread[peer.toLowerCase()];
          renderFriends(friendsState);
        }
      }
    } catch (_) {}
  }

  async function openDM(account) {
    if (!account || !state || !state.logged_in) return;
    closeDM();
    activeDMPeer = account;
    dmMessages = [];
    dmLastID = 0;

    const f = ((friendsState && friendsState.friends) || []).find(x => (x.account || '').toLowerCase() === account.toLowerCase());
    document.getElementById('dm-modal-title').textContent = account;
    const dot = document.getElementById('dm-peer-dot');
    const sub = document.getElementById('dm-peer-sub');
    if (f && f.online) {
      dot.className = 'friend-dot online';
      sub.textContent = formatOnlineFriendSub(f);
    } else {
      dot.className = 'friend-dot';
      sub.textContent = formatOfflineFriendSub(f);
    }
    const errEl = document.getElementById('dm-error');
    errEl.classList.add('hidden');
    errEl.textContent = '';
    document.getElementById('dm-messages').innerHTML = `<div class="chat-empty-hint">Loading messages...</div>`;
    openModal('dm-modal');
    setTimeout(() => document.getElementById('dm-input').focus(), 40);

    try {
      const res = await api(`/api/dm/messages?with=${encodeURIComponent(account)}&mark_read=1`);
      if (activeDMPeer !== account) return;
      dmMessages = (res && res.messages) || [];
      dmLastID = dmMessages.reduce((mx, m) => Math.max(mx, m.id || 0), 0);
      renderDMMessages();
      const box = document.getElementById('dm-messages');
      if (box) box.scrollTop = box.scrollHeight;
      if (dmSummary && dmSummary.unread && dmSummary.unread[account.toLowerCase()]) {
        delete dmSummary.unread[account.toLowerCase()];
        renderFriends(friendsState);
      }
    } catch (e) {
      errEl.textContent = e.message;
      errEl.classList.remove('hidden');
      document.getElementById('dm-messages').innerHTML = '';
    }
    dmPollTimer = setInterval(pollDM, 2500);
  }

  function closeDM() {
    if (dmPollTimer) { clearInterval(dmPollTimer); dmPollTimer = null; }
    activeDMPeer = '';
    dmMessages = [];
    dmLastID = 0;
    const modal = document.getElementById('dm-modal');
    if (modal) modal.classList.add('hidden');
  }

  // ==================== PUBLIC CHATROOM (EPHEMERAL) ====================
  function scrollChatroomToBottom() {
    const box = document.getElementById('chatroom-messages');
    if (!box) return;
    box.scrollTop = box.scrollHeight;
    requestAnimationFrame(() => {
      box.scrollTop = box.scrollHeight;
    });
  }

  function renderChatroomMessages() {
    const box = document.getElementById('chatroom-messages');
    if (!box) return;
    if (chatroomMessages.length === 0) {
      box.innerHTML = `<div class="chat-empty-hint">You joined the Public Chatroom. Only messages sent after you joined appear here, and all messages are cleared when you close it.</div>`;
      return;
    }
    const myLow = ((state && state.account) || '').toLowerCase();
    box.innerHTML = chatroomMessages.map(m => {
      const isSelf = (m.from || '').toLowerCase() === myLow;
      return `
        <div class="chat-msg is-room ${isSelf ? 'is-self' : ''}">
          <div class="chat-msg-meta">
            <button type="button" class="chat-msg-author" data-open-armory="${esc(m.from)}" title="Open ${esc(m.from)}'s Account Armory">${esc(m.from)}</button>
            <span class="chat-msg-time">${esc(formatChatTime(m.ts))}</span>
          </div>
          <div class="chat-msg-text">${esc(m.text)}</div>
        </div>
      `;
    }).join('');
    scrollChatroomToBottom();
  }

  function ingestChatroomMessages(incoming) {
    if (!chatroomOpen || !Array.isArray(incoming) || incoming.length === 0) return;
    const seen = new Set(chatroomMessages.map(m => m.id));
    let added = 0;
    for (const m of incoming) {
      if (!seen.has(m.id)) {
        chatroomMessages.push(m);
        added++;
        if (m.id > chatroomLastID) chatroomLastID = m.id;
      }
    }
    if (added > 0) {
      renderChatroomMessages();
      if (chatroomMinimized) {
        chatroomUnread += added;
        updateChatroomDockUI();
      }
    }
  }

  async function pollChatroom() {
    if (!chatroomOpen) return;
    try {
      const res = await api(`/api/chatroom/poll?after=${chatroomLastID}`);
      if (!chatroomOpen) return;
      if (typeof res.open_count === 'number') updateChatroomOpenCount(res.open_count);
      const incoming = (res && res.messages) || [];
      ingestChatroomMessages(incoming);
    } catch (_) {}
  }

  async function openChatroom() {
    if (!state || !state.logged_in) return;
    // If already joined and minimized, restore immediately without resetting history
    if (chatroomOpen && chatroomMinimized) {
      chatroomMinimized = false;
      chatroomUnread = 0;
      updateChatroomDockUI();
      openModal('chatroom-modal');
      renderChatroomMessages();
      scrollChatroomToBottom();
      setTimeout(() => {
        scrollChatroomToBottom();
        const inp = document.getElementById('chatroom-input');
        if (inp) inp.focus();
      }, 40);
      // Immediately fetch any messages buffered while minimized/in-game
      pollChatroom();
      return;
    }
    if (chatroomPollTimer) { clearInterval(chatroomPollTimer); chatroomPollTimer = null; }
    chatroomMessages = [];
    chatroomLastID = 0;
    chatroomMinimized = false;
    chatroomUnread = 0;
    const errEl = document.getElementById('chatroom-error');
    errEl.classList.add('hidden');
    errEl.textContent = '';
    openModal('chatroom-modal');
    renderChatroomMessages();
    scrollChatroomToBottom();

    try {
      const res = await api('/api/chatroom/join', 'POST');
      chatroomOpen = true;
      chatroomLastID = (res && res.since_id) || 0;
      if (res && typeof res.open_count === 'number') updateChatroomOpenCount(res.open_count);
      else updateChatroomDockUI();
      setTimeout(() => {
        scrollChatroomToBottom();
        const inp = document.getElementById('chatroom-input');
        if (inp) inp.focus();
      }, 40);
      chatroomPollTimer = setInterval(pollChatroom, 2500);
    } catch (e) {
      errEl.textContent = e.message;
      errEl.classList.remove('hidden');
    }
  }

  function minimizeChatroom() {
    if (!chatroomOpen) {
      closeChatroom(false);
      return;
    }
    chatroomMinimized = true;
    const modal = document.getElementById('chatroom-modal');
    if (modal) modal.classList.add('hidden');
    updateChatroomDockUI();
  }

  function closeChatroom(notifyServer = true) {
    if (chatroomPollTimer) { clearInterval(chatroomPollTimer); chatroomPollTimer = null; }
    const wasOpen = chatroomOpen;
    chatroomOpen = false;
    chatroomMinimized = false;
    chatroomUnread = 0;
    chatroomMessages = [];
    chatroomLastID = 0;
    const box = document.getElementById('chatroom-messages');
    if (box) box.innerHTML = '';
    const inp = document.getElementById('chatroom-input');
    if (inp) inp.value = '';
    const modal = document.getElementById('chatroom-modal');
    if (modal) modal.classList.add('hidden');
    updateChatroomDockUI();
    if (notifyServer && wasOpen) {
      api('/api/chatroom/leave', 'POST').then(res => {
        if (res && typeof res.open_count === 'number') updateChatroomOpenCount(res.open_count);
      }).catch(() => {});
    }
  }

  // ==================== PATCH NOTES VIEWER ====================
  function formatPatchDate(iso) {
    if (!iso) return '';
    const d = new Date(iso);
    if (isNaN(d.getTime())) return iso;
    return d.toLocaleDateString(undefined, { year: 'numeric', month: 'short', day: 'numeric' });
  }

  function formatInlineMarkdown(raw) {
    let s = esc(raw);
    // Markdown links [label](https://...)
    const links = [];
    s = s.replace(/\[([^\]]+)\]\((https?:\/\/[^\s)]+)\)/g, (_m, label, url) => {
      const idx = links.length;
      links.push(`<a href="${url}" class="pn-link" data-ext-url="${url}">${label}</a>`);
      return `\u0000L${idx}\u0000`;
    });
    // Bare URLs
    s = s.replace(/(https?:\/\/[^\s<]+)/g, (url) => {
      const clean = url.replace(/[.,);:!?]+$/, '');
      const trail = url.slice(clean.length);
      const idx = links.length;
      links.push(`<a href="${clean}" class="pn-link" data-ext-url="${clean}">${clean}</a>`);
      return `\u0000L${idx}\u0000` + trail;
    });
    // Inline code `...`
    s = s.replace(/`([^`]+)`/g, '<code style="background:rgba(255,255,255,0.08);padding:1px 5px;border-radius:3px;font-size:12px;">$1</code>');
    // Bold **...** and underline __...__
    s = s.replace(/\*\*(.+?)\*\*/g, '<strong>$1</strong>');
    s = s.replace(/__(.+?)__/g, '<u>$1</u>');
    // Italic *...*
    s = s.replace(/(^|[^*])\*([^*\n]+)\*(?!\*)/g, '$1<em>$2</em>');
    // Restore links
    s = s.replace(/\u0000L(\d+)\u0000/g, (_m, i) => links[Number(i)] || '');
    return s;
  }

  function formatPatchBodyHTML(content) {
    if (!content) return '<div class="pn-para" style="color:var(--loa-muted);">No additional notes in this message.</div>';
    const blocks = content.split(/\n\s*\n/);
    return blocks.map((blk, blkIdx) => {
      const lines = blk.split('\n').map(l => l.trim()).filter(Boolean);
      return lines.map((line, lnIdx) => {
        // Subheading ### / ##
        const hm = line.match(/^#{1,3}\s+(.+)$/);
        if (hm) {
          return `<div class="pn-subhead">${formatInlineMarkdown(hm[1])}</div>`;
        }
        // Tagged patch item e.g. **(ADDED) Title:** body  or  **(IMPROVED) Latency:** body
        const tm = line.match(/^(?:\*\*)?\((ADDED|CHANGED|UPDATED|IMPROVED|FIXED|FIX|REMOVED|NEW|BALANCE|SECURITY)\)(?:\*\*)?\s*(.*)$/i);
        if (tm) {
          const kind = tm[1].toUpperCase();
          const cls = (kind === 'ADDED' || kind === 'NEW') ? 'pn-tag-added'
            : (kind === 'CHANGED' || kind === 'BALANCE') ? 'pn-tag-changed'
            : (kind === 'UPDATED' || kind === 'IMPROVED') ? 'pn-tag-updated'
            : (kind === 'REMOVED' || kind === 'SECURITY') ? 'pn-tag-removed'
            : 'pn-tag-fixed';
          let rest = tm[2];
          // Fix unbalanced trailing ** if original was **(ADDED) Title:** body
          const starCount = (rest.match(/\*\*/g) || []).length;
          if (starCount % 2 === 1 && !rest.startsWith('**')) rest = '**' + rest;
          return `<div class="pn-para"><span class="pn-tag ${cls}">${kind}</span>${formatInlineMarkdown(rest)}</div>`;
        }
        // Bullet point
        if (/^[-*•]\s+/.test(line)) {
          return `<div class="pn-para" style="padding-left:14px;">&bull; ${formatInlineMarkdown(line.replace(/^[-*•]\s+/, ''))}</div>`;
        }
        const leadCls = (blkIdx === 0 && lnIdx === 0) ? ' pn-lead' : '';
        return `<div class="pn-para${leadCls}">${formatInlineMarkdown(line)}</div>`;
      }).join('');
    }).join('');
  }

  function renderPatchNotesReader(note) {
    const reader = document.getElementById('patchnotes-reader');
    if (!note) {
      reader.innerHTML = `<div class="armory-state-card"><div class="armory-state-title">Select a Patch</div></div>`;
      return;
    }
    const dateText = formatPatchDate(note.timestamp);
    const atts = (note.attachments || []).map(a =>
      `<img src="${esc(a.url)}" alt="${esc(a.filename || 'Patch attachment')}">`
    ).join('');
    reader.innerHTML = `
      <div class="pn-article-head">
        <h2 class="pn-article-title">${esc(note.title)}</h2>
        <div class="pn-article-meta">${esc(dateText)}</div>
      </div>
      <div class="pn-article-body">${formatPatchBodyHTML(note.content)}</div>
      ${atts ? `<div class="pn-attachments">${atts}</div>` : ''}
    `;
    reader.scrollTop = 0;
  }

  function renderPatchNotesList() {
    const list = document.getElementById('patchnotes-list');
    const reader = document.getElementById('patchnotes-reader');
    const notes = (patchNotesData && patchNotesData.notes) || [];
    document.getElementById('patchnotes-count').textContent = String(notes.length);

    if (notes.length === 0) {
      list.innerHTML = '';
      reader.innerHTML = `
        <div class="armory-state-card">
          <div class="armory-state-title">Patch Notes</div>
          <div class="armory-state-desc">No patch notes yet.</div>
        </div>
      `;
      return;
    }

    if (!activePatchNoteId || !notes.some(n => n.id === activePatchNoteId)) {
      activePatchNoteId = notes[0].id;
    }

    list.innerHTML = notes.map(n => `
      <button type="button" class="pn-list-item ${n.id === activePatchNoteId ? 'active' : ''}" data-pn-id="${esc(n.id)}">
        <span class="pn-item-title">${esc(n.title)}</span>
        <span class="pn-item-date">${esc(formatPatchDate(n.timestamp))}</span>
      </button>
    `).join('');

    const current = notes.find(n => n.id === activePatchNoteId) || notes[0];
    renderPatchNotesReader(current);
  }

  async function openPatchNotes(forceRefresh = false) {
    document.getElementById('patchnotes-overlay').classList.remove('hidden');
    const btn = document.getElementById('patchnotes-refresh-btn');
    const btnSpan = btn ? btn.querySelector('span') : null;
    const bar = document.getElementById('patchnotes-loading-bar');
    const listEl = document.getElementById('patchnotes-list');
    const hasNotes = !!(patchNotesData && patchNotesData.notes && patchNotesData.notes.length > 0);
    const showSpin = forceRefresh || !hasNotes;
    const started = Date.now();

    // Always jump straight to the newest patch when opening or refreshing Patch Notes.
    activePatchNoteId = '';
    if (hasNotes) {
      renderPatchNotesList();
      if (listEl) listEl.scrollTop = 0;
    } else {
      document.getElementById('patchnotes-reader').innerHTML =
        `<div class="armory-state-card"><div class="armory-state-title">Loading Patch Notes...</div><div class="armory-state-desc">Syncing patch notes...</div></div>`;
    }
    if (showSpin) {
      if (bar) bar.classList.remove('hidden');
      if (btn) { btn.classList.add('is-spinning'); btn.disabled = true; }
      if (btnSpan) btnSpan.textContent = 'Syncing...';
    }
    try {
      const data = await api('/api/patchnotes' + (forceRefresh ? '?refresh=1' : ''));
      if (showSpin) {
        const elapsed = Date.now() - started;
        if (elapsed < 380) await new Promise(r => setTimeout(r, 380 - elapsed));
      }
      patchNotesData = data;
      const lbl = extractPatchBadgeLabel(data && data.notes);
      if (lbl) {
        latestPatchLabel = lbl;
        updatePatchBadge();
      }
      activePatchNoteId = (data && data.notes && data.notes[0] && data.notes[0].id) || '';
      renderPatchNotesList();
      if (listEl) listEl.scrollTop = 0;
    } catch (e) {
      if (!hasNotes) {
        document.getElementById('patchnotes-reader').innerHTML =
          `<div class="armory-state-card"><div class="armory-state-title">Unable to Load Patch Notes</div><div class="armory-state-desc">${esc(e.message)}</div></div>`;
      }
    } finally {
      if (showSpin) {
        if (bar) bar.classList.add('hidden');
        if (btn) { btn.classList.remove('is-spinning'); btn.disabled = false; }
        if (btnSpan) btnSpan.textContent = 'Refresh';
      }
    }
  }

  function closePatchNotes() {
    document.getElementById('patchnotes-overlay').classList.add('hidden');
  }

  // ==================== HOTKEY CAPTURE ====================
  function stopHotkeyCapture() {
    if (listeningSlot >= 0) {
      const btn = document.querySelector(`[data-bind-slot="${listeningSlot}"]`);
      if (btn && state && state.settings) {
        btn.classList.remove('listening');
        btn.textContent = (state.settings.ability_keys || ['Q', 'W', 'E', 'R'])[listeningSlot] || 'Off';
      }
      listeningSlot = -1;
      document.getElementById('hotkey-capture-hint').classList.add('hidden');
    }
  }

  function eventToAbilityKey(ev) {
    const code = ev.code || '';
    const key = ev.key || '';
    if (['Control', 'Shift', 'Alt', 'Meta', 'ControlLeft', 'ControlRight', 'ShiftLeft', 'ShiftRight', 'AltLeft', 'AltRight'].includes(key) ||
        ['ControlLeft', 'ControlRight', 'ShiftLeft', 'ShiftRight', 'AltLeft', 'AltRight'].includes(code)) {
      return null; // wait for non-modifier key
    }
    let base = '';
    if (/^Key([A-Z])$/.test(code)) base = code.slice(3);
    else if (/^Digit([0-9])$/.test(code)) base = code.slice(5);
    else if (/^Numpad([0-9])$/.test(code)) base = 'Num' + code.slice(6);
    else if (/^F([1-9]|1[0-2])$/.test(code)) base = code;
    else {
      const map = {
        Tab: 'Tab', Space: 'Space', Insert: 'Ins', Delete: 'Del', Home: 'Home', End: 'End',
        PageUp: 'PgUp', PageDown: 'PgDn', Minus: '-', Equal: '=', BracketLeft: '[', BracketRight: ']',
        Semicolon: ';', Quote: "'", Comma: ',', Period: '.', Slash: '/', Backquote: '`', Backslash: '\\'
      };
      base = map[code] || '';
    }
    if (!base) return '';
    let prefix = '';
    if (ev.ctrlKey) prefix += 'Ctrl+';
    if (ev.altKey) prefix += 'Alt+';
    if (ev.shiftKey) prefix += 'Shift+';
    return prefix + base;
  }

  async function saveAbilityKeys(keysArr) {
    try {
      const res = await api('/api/settings/ability-keys', 'POST', { keys: keysArr });
      renderState(res.state);
      showToast('success', 'Ability hotkeys updated.');
    } catch (e) {
      showToast('error', e.message);
    }
  }

  // ==================== SETTINGS TAB HELPER ====================
  function openSettingsTab(tabName) {
    if (isSettingsLocked(state)) return;
    stopHotkeyCapture();
    document.querySelectorAll('.modal-tab').forEach(b => b.classList.toggle('active', b.dataset.settingsTab === tabName));
    document.querySelectorAll('.settings-pane').forEach(p => p.classList.toggle('hidden', p.id !== 'pane-' + tabName));
    document.getElementById('cp-msg').textContent = '';
    document.getElementById('rename-msg').textContent = '';
    openModal('settings-modal');
  }

  // ==================== SSE LIVE EVENTS ====================
  function connectEvents() {
    const es = new EventSource(`/api/events?nonce=${encodeURIComponent(NONCE)}`);
    es.addEventListener('state', (e) => {
      try {
        const next = JSON.parse(e.data);
        const wasLoggedIn = state && state.logged_in;
        renderState(next);
        if (next.logged_in && !wasLoggedIn) refreshFriends(true);
      } catch (_) {}
    });
    es.addEventListener('friends', (e) => {
      try { renderFriends(JSON.parse(e.data)); } catch (_) {}
    });
    es.addEventListener('chatroom', (e) => {
      try {
        const d = JSON.parse(e.data);
        if (typeof d.open_count === 'number') updateChatroomOpenCount(d.open_count);
        if (Array.isArray(d.messages)) ingestChatroomMessages(d.messages);
      } catch (_) {}
    });
    es.addEventListener('need_join_code', (e) => {
      try {
        const d = JSON.parse(e.data);
        pendingJoinServerId = d.server_id || '';
        document.getElementById('joincode-title').textContent = `Join Code: ${d.realm_name || 'Realm'}`;
        document.getElementById('joincode-input').value = '';
        const err = document.getElementById('joincode-error');
        if (d.error) { err.textContent = d.error; err.classList.remove('hidden'); }
        else err.classList.add('hidden');
        openModal('joincode-modal');
        setTimeout(() => document.getElementById('joincode-input').focus(), 40);
      } catch (_) {}
    });
    es.onerror = () => {
      es.close();
      setTimeout(connectEvents, 2000);
    };
  }

  // ==================== EVENT BINDING ====================
  document.addEventListener('DOMContentLoaded', async () => {
    // External Website button
    document.getElementById('btn-website').addEventListener('click', () => {
      if (state && state.logged_in) {
        api('/api/open-website-armory', 'POST', { path: '/' }).catch(() => {
          api('/api/open-url', 'POST', { url: 'https://dungeonsiegemmo.online/' }).catch(() => {});
        });
      } else {
        api('/api/open-url', 'POST', { url: 'https://dungeonsiegemmo.online/' }).catch(() => {});
      }
    });

    // Topbar & Hero buttons
    const openMyArmory = () => {
      if (state && state.account) window.LauncherArmory.openAccount(state.account);
    };
    document.getElementById('btn-my-armory').addEventListener('click', openMyArmory);
    document.getElementById('hero-btn-armory').addEventListener('click', openMyArmory);
    document.getElementById('patch-badge').addEventListener('click', () => openPatchNotes(false));
    document.getElementById('btn-guidelines').addEventListener('click', () => openModal('guidelines-modal'));
    document.getElementById('hero-btn-patchnotes').addEventListener('click', () => openPatchNotes(false));
    document.getElementById('patchnotes-close-btn').addEventListener('click', closePatchNotes);
    document.getElementById('patchnotes-back-btn').addEventListener('click', closePatchNotes);
    document.getElementById('patchnotes-refresh-btn').addEventListener('click', () => openPatchNotes(true));
    document.getElementById('patchnotes-overlay').addEventListener('click', (e) => {
      if (e.target.id === 'patchnotes-overlay') closePatchNotes();
    });
    document.getElementById('patchnotes-list').addEventListener('click', (e) => {
      const btn = e.target.closest('[data-pn-id]');
      if (!btn) return;
      activePatchNoteId = btn.dataset.pnId;
      renderPatchNotesList();
    });
    document.getElementById('patchnotes-reader').addEventListener('click', (e) => {
      const a = e.target.closest('[data-ext-url]');
      if (a) {
        e.preventDefault();
        api('/api/open-url', 'POST', { url: a.dataset.extUrl }).catch(() => {});
      }
    });
    document.getElementById('settings-btn-armory').addEventListener('click', () => {
      closeModal('settings-modal');
      openMyArmory();
    });

    document.getElementById('btn-settings').addEventListener('click', () => openSettingsTab('account'));
    document.getElementById('hero-btn-settings').addEventListener('click', () => openSettingsTab('account'));
    document.querySelectorAll('[data-open-tab]').forEach(el => {
      el.addEventListener('click', () => openSettingsTab(el.dataset.openTab));
    });

    document.getElementById('hero-btn-updates').addEventListener('click', async () => {
      syncLatestPatchMeta(true);
      try { await api('/api/check-updates', 'POST'); } catch (e) { showToast('error', e.message); }
    });

    const doRefresh = async () => {
      if (realmsRefreshing) return;
      const btn = document.getElementById('btn-refresh-realms');
      const btnSpan = btn ? btn.querySelector('span') : null;
      const retryBtn = document.getElementById('btn-retry-portal');
      const started = Date.now();
      realmsRefreshing = true;
      if (btn) { btn.classList.add('is-spinning'); btn.disabled = true; }
      if (btnSpan) btnSpan.textContent = 'Refreshing...';
      if (retryBtn) retryBtn.disabled = true;
      renderRealms(state);
      let latest = null;
      try {
        latest = await api('/api/refresh', 'POST');
        const elapsed = Date.now() - started;
        if (elapsed < 420) await new Promise(r => setTimeout(r, 420 - elapsed));
      } catch (e) {
        const elapsed = Date.now() - started;
        if (elapsed < 320) await new Promise(r => setTimeout(r, 320 - elapsed));
        showToast('error', e.message);
      } finally {
        realmsRefreshing = false;
        if (btn) { btn.classList.remove('is-spinning'); btn.disabled = false; }
        if (btnSpan) btnSpan.textContent = 'Refresh';
        if (retryBtn) retryBtn.disabled = false;
        if (latest) renderState(latest);
        else if (state) renderRealms(state);
      }
    };
    document.getElementById('btn-refresh-realms').addEventListener('click', doRefresh);
    document.getElementById('btn-retry-portal').addEventListener('click', doRefresh);

    const doLogout = async () => {
      try {
        closeChatroom(true);
        closeDM();
        const res = await api('/api/auth/logout', 'POST');
        closeModal('settings-modal');
        window.LauncherArmory.close();
        renderState(res.state);
      } catch (_) {}
    };
    document.getElementById('btn-logout').addEventListener('click', doLogout);
    document.getElementById('settings-btn-logout').addEventListener('click', doLogout);

    // Auth tabs & form
    const setAuthMode = (mode) => {
      authMode = mode;
      const creating = mode === 'register';
      document.getElementById('tab-signin').classList.toggle('active', !creating);
      document.getElementById('tab-register').classList.toggle('active', creating);
      document.getElementById('auth-heading').textContent = creating ? 'Create Account' : 'Sign In';
      document.getElementById('auth-sub').textContent = creating
        ? 'Create your Dungeon Siege MMO account. Characters are backed up online automatically.'
        : 'Enter your Dungeon Siege MMO account to play across regional realms.';
      document.getElementById('auth-confirm-wrap').classList.toggle('hidden', !creating);
      document.getElementById('auth-submit').textContent = creating ? 'Create Account' : 'Sign In';
      document.getElementById('auth-error').classList.add('hidden');
    };
    document.getElementById('tab-signin').addEventListener('click', () => setAuthMode('signin'));
    document.getElementById('tab-register').addEventListener('click', () => setAuthMode('register'));

    document.querySelectorAll('.pw-toggle').forEach(btn => {
      btn.addEventListener('click', () => {
        const inp = document.getElementById(btn.dataset.target);
        if (!inp) return;
        const show = inp.type === 'password';
        inp.type = show ? 'text' : 'password';
        btn.textContent = show ? 'Hide' : 'Show';
      });
    });

    document.getElementById('auth-form').addEventListener('submit', async (ev) => {
      ev.preventDefault();
      const errEl = document.getElementById('auth-error');
      const btn = document.getElementById('auth-submit');
      errEl.classList.add('hidden');
      btn.disabled = true;
      try {
        const res = await api('/api/auth/login', 'POST', {
          name: document.getElementById('auth-name').value.trim(),
          password: document.getElementById('auth-pass').value,
          confirm_password: document.getElementById('auth-pass2').value,
          invite: document.getElementById('auth-invite').value.trim(),
          creating: authMode === 'register'
        });
        document.getElementById('auth-pass').value = '';
        document.getElementById('auth-pass2').value = '';
        renderState(res.state);
        if (res.notice) showToast('success', res.notice);
        refreshFriends(true);
      } catch (e) {
        errEl.textContent = e.message;
        errEl.classList.remove('hidden');
      } finally {
        btn.disabled = false;
      }
    });

    // New account password confirmation modal
    document.getElementById('pwconfirm-keep').addEventListener('click', async () => {
      try {
        const res = await api('/api/auth/confirm-password', 'POST', { keep_as_is: true });
        pwConfirmMismatch = false;
        closeModal('pwconfirm-modal');
        renderState(res.state);
      } catch (e) { showToast('error', e.message); }
    });
    document.getElementById('pwconfirm-form').addEventListener('submit', async (ev) => {
      ev.preventDefault();
      const errEl = document.getElementById('pwconfirm-error');
      errEl.classList.add('hidden');
      try {
        const payload = pwConfirmMismatch
          ? { new_password: document.getElementById('pwconfirm-new1').value, new_password_confirm: document.getElementById('pwconfirm-new2').value }
          : { confirm: document.getElementById('pwconfirm-input').value };
        const res = await api('/api/auth/confirm-password', 'POST', payload);
        pwConfirmMismatch = false;
        document.getElementById('pwconfirm-step1').classList.remove('hidden');
        document.getElementById('pwconfirm-step2').classList.add('hidden');
        document.getElementById('pwconfirm-input').value = '';
        document.getElementById('pwconfirm-new1').value = '';
        document.getElementById('pwconfirm-new2').value = '';
        closeModal('pwconfirm-modal');
        renderState(res.state);
        showToast('success', res.message || 'Password confirmed.');
      } catch (e) {
        if (e.data && e.data.mismatch) {
          pwConfirmMismatch = true;
          document.getElementById('pwconfirm-step1').classList.add('hidden');
          document.getElementById('pwconfirm-step2').classList.remove('hidden');
        }
        errEl.textContent = e.message;
        errEl.classList.remove('hidden');
      }
    });

    // Realm selection
    document.getElementById('realms-grid').addEventListener('click', async (e) => {
      const card = e.target.closest('[data-select-realm]');
      if (!card || card.disabled) return;
      try {
        const st = await api('/api/select-server', 'POST', { server_id: card.dataset.selectRealm });
        renderState(st);
      } catch (err) { showToast('error', err.message); }
    });

    // Play button
    async function triggerPlay(joinCode = '') {
      syncLatestPatchMeta(true);
      try {
        const res = await api('/api/play', 'POST', {
          server_id: pendingJoinServerId || (state && state.server_id) || '',
          join_code: joinCode
        });
        pendingJoinServerId = '';
        if (res.need_join_code) {
          pendingJoinServerId = res.server_id;
          document.getElementById('joincode-title').textContent = `Join Code: ${res.realm_name}`;
          document.getElementById('joincode-input').value = '';
          document.getElementById('joincode-error').classList.add('hidden');
          openModal('joincode-modal');
          setTimeout(() => document.getElementById('joincode-input').focus(), 40);
        }
      } catch (e) {
        showToast('error', e.message);
      }
    }
    document.getElementById('btn-play').addEventListener('click', () => triggerPlay(''));
    document.getElementById('joincode-form').addEventListener('submit', async (ev) => {
      ev.preventDefault();
      const code = document.getElementById('joincode-input').value.trim();
      if (!code) return;
      closeModal('joincode-modal');
      await triggerPlay(code);
    });

    // Public Chatroom & Direct Message modal events
    document.getElementById('btn-open-chatroom').addEventListener('click', openChatroom);
    document.getElementById('btn-leave-chatroom-dock').addEventListener('click', () => closeChatroom(true));
    document.getElementById('chatroom-minimize-btn').addEventListener('click', minimizeChatroom);
    document.getElementById('chatroom-close-btn').addEventListener('click', () => closeChatroom(true));
    document.getElementById('dm-close-btn').addEventListener('click', closeDM);
    document.getElementById('dm-btn-armory').addEventListener('click', () => {
      const peer = activeDMPeer;
      if (peer) window.LauncherArmory.openAccount(peer);
    });
    const handleChatAuthorClick = (e) => {
      const btn = e.target.closest('[data-open-armory]');
      if (!btn) return;
      const acct = btn.dataset.openArmory;
      if (acct) window.LauncherArmory.openAccount(acct);
    };
    document.getElementById('chatroom-messages').addEventListener('click', handleChatAuthorClick);
    document.getElementById('dm-messages').addEventListener('click', handleChatAuthorClick);

    document.getElementById('dm-form').addEventListener('submit', async (ev) => {
      ev.preventDefault();
      if (!activeDMPeer) return;
      const inp = document.getElementById('dm-input');
      const errEl = document.getElementById('dm-error');
      const btn = document.getElementById('dm-send-btn');
      const text = inp.value.trim();
      if (!text) return;
      errEl.classList.add('hidden');
      btn.disabled = true;
      try {
        const res = await api('/api/dm/send', 'POST', { to: activeDMPeer, text });
        inp.value = '';
        if (res && res.message) {
          if (!dmMessages.some(m => m.id === res.message.id)) {
            dmMessages.push(res.message);
            if (res.message.id > dmLastID) dmLastID = res.message.id;
          }
          renderDMMessages();
          const box = document.getElementById('dm-messages');
          if (box) box.scrollTop = box.scrollHeight;
        }
      } catch (e) {
        errEl.textContent = e.message;
        errEl.classList.remove('hidden');
      } finally {
        btn.disabled = false;
        inp.focus();
      }
    });

    document.getElementById('chatroom-form').addEventListener('submit', async (ev) => {
      ev.preventDefault();
      if (!chatroomOpen) return;
      const inp = document.getElementById('chatroom-input');
      const errEl = document.getElementById('chatroom-error');
      const btn = document.getElementById('chatroom-send-btn');
      const text = inp.value.trim();
      if (!text) return;
      errEl.classList.add('hidden');
      btn.disabled = true;
      try {
        const res = await api('/api/chatroom/send', 'POST', { text });
        inp.value = '';
        if (res && typeof res.open_count === 'number') updateChatroomOpenCount(res.open_count);
        if (res && res.message) {
          if (!chatroomMessages.some(m => m.id === res.message.id)) {
            chatroomMessages.push(res.message);
            if (res.message.id > chatroomLastID) chatroomLastID = res.message.id;
          }
          renderChatroomMessages();
        }
      } catch (e) {
        errEl.textContent = e.message;
        errEl.classList.remove('hidden');
      } finally {
        btn.disabled = false;
        inp.focus();
      }
    });

    window.addEventListener('beforeunload', () => {
      if (chatroomOpen) {
        chatroomMessages = [];
        try {
          fetch(`/api/chatroom/leave?nonce=${encodeURIComponent(NONCE)}`, { method: 'POST', keepalive: true });
        } catch (_) {}
      }
    });

    // Settings modal navigation & close
    document.querySelectorAll('[data-close-modal]').forEach(btn => {
      btn.addEventListener('click', () => closeModal(btn.dataset.closeModal));
    });
    document.querySelectorAll('.modal-backdrop').forEach(bg => {
      bg.addEventListener('click', (e) => {
        if (e.target !== bg || bg.id === 'pwconfirm-modal') return;
        if (bg.id === 'chatroom-modal') { minimizeChatroom(); return; }
        if (bg.id === 'dm-modal') { closeDM(); return; }
        closeModal(bg.id);
      });
    });
    document.querySelectorAll('.modal-tab').forEach(tab => {
      tab.addEventListener('click', () => openSettingsTab(tab.dataset.settingsTab));
    });

    // Resolution setting
    const resSelect = document.getElementById('set-res-select');
    resSelect.addEventListener('change', async () => {
      if (resSelect.value === '__custom__') {
        document.getElementById('custom-res-row').classList.remove('hidden');
        document.getElementById('set-res-custom').focus();
        return;
      }
      document.getElementById('custom-res-row').classList.add('hidden');
      try {
        const res = await api('/api/settings/resolution', 'POST', { resolution: resSelect.value });
        renderState(res.state);
        showToast('success', 'Screen resolution saved.');
      } catch (e) { showToast('error', e.message); }
    });
    document.getElementById('btn-save-custom-res').addEventListener('click', async () => {
      const v = document.getElementById('set-res-custom').value.trim();
      try {
        const res = await api('/api/settings/resolution', 'POST', { resolution: v });
        renderState(res.state);
        showToast('success', `Resolution set to ${v}.`);
      } catch (e) { showToast('error', e.message); }
    });

    // Language switcher
    document.querySelectorAll('[data-lang]').forEach(btn => {
      btn.addEventListener('click', async () => {
        try {
          const res = await api('/api/settings/language', 'POST', { language: btn.dataset.lang });
          renderState(res.state);
          if (res.downloading) {
            closeModal('settings-modal');
            showToast('', 'Downloading French language pack...');
          } else if (res.message) {
            showToast('success', res.message);
          }
        } catch (e) { showToast('error', e.message); }
      });
    });

    // Hotkeys presets & capture
    document.querySelectorAll('[data-preset]').forEach(btn => {
      btn.addEventListener('click', () => {
        stopHotkeyCapture();
        saveAbilityKeys(btn.dataset.preset.split(','));
      });
    });
    document.getElementById('hotkey-slots').addEventListener('click', (e) => {
      const bindBtn = e.target.closest('[data-bind-slot]');
      if (bindBtn) {
        const slot = parseInt(bindBtn.dataset.bindSlot, 10);
        if (listeningSlot === slot) { stopHotkeyCapture(); return; }
        stopHotkeyCapture();
        listeningSlot = slot;
        bindBtn.classList.add('listening');
        bindBtn.textContent = 'Press key...';
        document.getElementById('hotkey-capture-hint').classList.remove('hidden');
        return;
      }
      const unbindBtn = e.target.closest('[data-unbind-slot]');
      if (unbindBtn) {
        stopHotkeyCapture();
        const slot = parseInt(unbindBtn.dataset.unbindSlot, 10);
        const next = ((state && state.settings && state.settings.ability_keys) || ['Q', 'W', 'E', 'R']).slice();
        next[slot] = 'Off';
        saveAbilityKeys(next);
      }
    });

    document.addEventListener('keydown', (ev) => {
      if (listeningSlot >= 0) {
        ev.preventDefault();
        ev.stopPropagation();
        if (ev.key === 'Escape') { stopHotkeyCapture(); return; }
        const parsed = eventToAbilityKey(ev);
        if (parsed === null) return; // modifier only
        if (!parsed) {
          showToast('error', 'That key is not supported for ability bindings.');
          return;
        }
        const slot = listeningSlot;
        stopHotkeyCapture();
        const next = ((state && state.settings && state.settings.ability_keys) || ['Q', 'W', 'E', 'R']).slice();
        next[slot] = parsed;
        saveAbilityKeys(next);
        return;
      }
      if (ev.key === 'Escape') {
        if (window.LauncherArmory.isOpen()) { window.LauncherArmory.close(); return; }
        if (!document.getElementById('patchnotes-overlay').classList.contains('hidden')) { closePatchNotes(); return; }
        if (chatroomOpen && !chatroomMinimized) { minimizeChatroom(); return; }
        if (activeDMPeer) { closeDM(); return; }
        ['settings-modal', 'guidelines-modal', 'joincode-modal', 'remove-friend-modal'].forEach(id => {
          if (!document.getElementById(id).classList.contains('hidden')) closeModal(id);
        });
      }
    });

    // Change password form
    document.getElementById('form-change-password').addEventListener('submit', async (ev) => {
      ev.preventDefault();
      const msg = document.getElementById('cp-msg');
      msg.className = 'inline-msg';
      msg.textContent = '';
      try {
        const res = await api('/api/account/password', 'POST', {
          password: document.getElementById('cp-pass1').value,
          confirm: document.getElementById('cp-pass2').value
        });
        document.getElementById('cp-pass1').value = '';
        document.getElementById('cp-pass2').value = '';
        msg.textContent = res.message || 'Password updated.';
      } catch (e) {
        msg.className = 'inline-msg err';
        msg.textContent = e.message;
      }
    });

    // Rename account form
    document.getElementById('form-rename-account').addEventListener('submit', async (ev) => {
      ev.preventDefault();
      const msg = document.getElementById('rename-msg');
      msg.className = 'inline-msg';
      msg.textContent = '';
      try {
        const res = await api('/api/account/rename', 'POST', {
          new_name: document.getElementById('rename-input').value.trim()
        });
        document.getElementById('rename-input').value = '';
        renderState(res.state);
        msg.textContent = res.message || 'Account renamed.';
      } catch (e) {
        msg.className = 'inline-msg err';
        msg.textContent = e.message;
      }
    });

    // Friends actions
    document.getElementById('btn-refresh-friends').addEventListener('click', () => refreshFriends(true, true));
    document.getElementById('add-friend-form').addEventListener('submit', async (ev) => {
      ev.preventDefault();
      const inp = document.getElementById('add-friend-input');
      const target = inp.value.trim();
      if (!target) return;
      const btn = document.getElementById('add-friend-btn');
      btn.disabled = true;
      setFriendsFormMsg('');
      try {
        const res = await api('/api/friends/request', 'POST', { account: target });
        inp.value = '';
        renderFriends(res.friends);
        setFriendsFormMsg(res.message || 'Friend request sent.', false);
      } catch (e) {
        setFriendsFormMsg(e.message, true);
      } finally {
        btn.disabled = false;
      }
    });

    document.getElementById('friends-scroll').addEventListener('click', async (e) => {
      const dmBtn = e.target.closest('[data-open-dm]');
      if (dmBtn) {
        e.stopPropagation();
        openDM(dmBtn.dataset.openDm);
        return;
      }
      const actBtn = e.target.closest('[data-friend-act]');
      if (actBtn) {
        e.stopPropagation();
        try {
          const res = await api('/api/friends/action', 'POST', {
            action: actBtn.dataset.friendAct,
            account: actBtn.dataset.friendAcct
          });
          renderFriends(res.friends);
        } catch (err) { setFriendsFormMsg(err.message, true); }
        return;
      }
      const rmBtn = e.target.closest('[data-ask-remove]');
      if (rmBtn) {
        e.stopPropagation();
        pendingRemoveFriend = rmBtn.dataset.askRemove;
        document.getElementById('remove-friend-desc').textContent = `Remove ${pendingRemoveFriend} from your friends list?`;
        openModal('remove-friend-modal');
        return;
      }
      const armEl = e.target.closest('[data-open-armory]');
      if (armEl) {
        window.LauncherArmory.openAccount(armEl.dataset.openArmory);
      }
    });

    document.getElementById('remove-friend-confirm').addEventListener('click', async () => {
      if (!pendingRemoveFriend) return;
      const acct = pendingRemoveFriend;
      pendingRemoveFriend = '';
      closeModal('remove-friend-modal');
      try {
        const res = await api('/api/friends/action', 'POST', { action: 'remove', account: acct });
        renderFriends(res.friends);
      } catch (e) { setFriendsFormMsg(e.message, true); }
    });

    // Initial load + SSE
    try {
      const st = await api('/api/state');
      renderState(st);
      if (st.logged_in) refreshFriends(true);
      syncLatestPatchMeta();
    } catch (e) {
      const b = document.getElementById('folder-error-banner');
      b.classList.remove('hidden');
      document.getElementById('folder-error-text').textContent = 'Could not connect to local launcher service: ' + (e && e.message ? e.message : String(e));
    }
    connectEvents();
  });
})();
