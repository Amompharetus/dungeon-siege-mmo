/* Exact Dungeon Siege MMO Account Armory & Character Armory viewer inside the launcher */
(function () {
  const esc = (s) => String(s == null ? '' : s)
    .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;').replace(/'/g, '&#39;');

  const rarityClass = (r) => {
    const k = (r || 'normal').toLowerCase();
    return (k === 'set' || k === 'unique' || k === 'rare' || k === 'magic') ? k : 'normal';
  };

  const rarityLabel = (r) => {
    const k = rarityClass(r);
    if (k === 'set') return 'Set Item';
    if (k === 'unique') return 'Unique';
    if (k === 'rare') return 'Rare';
    if (k === 'magic') return 'Magic';
    return 'Standard';
  };

  const fmtStat = (v) => {
    if (v == null || isNaN(v)) return '';
    const n = Number(v);
    return Math.abs(n - Math.round(n)) < 0.01 ? String(Math.round(n)) : n.toFixed(1);
  };

  const fallbackPortraitSvg = (size) =>
    `<svg viewBox="0 0 64 64" width="${size}" height="${size}" fill="none"><circle cx="32" cy="23" r="11" stroke="#b8944c" stroke-width="2.4"/><path d="M14 54c2-11 10-17 18-17s16 6 18 17" stroke="#b8944c" stroke-width="2.4" stroke-linecap="round"/></svg>`;

  window.armoryPortraitFallback = (img, sz) => {
    const p = img && img.parentElement;
    if (p) p.innerHTML = fallbackPortraitSvg(sz || 28);
  };

  let itemIndex = {};
  let spellIndex = {};
  let viewStack = []; // [{type: 'account', account}, {type: 'character', account, name}]
  let currentWebPath = '/';
  let fetchSeq = 0;

  function apiHeaders() {
    return { 'X-Launcher-Token': window.__LAUNCHER_NONCE__ || '' };
  }

  function hideTooltip() {
    const tt = document.getElementById('armory-floating-tooltip');
    if (tt) tt.style.display = 'none';
  }

  function positionTooltip(ev) {
    const tt = document.getElementById('armory-floating-tooltip');
    if (!tt || tt.style.display === 'none') return;
    const pad = 12;
    const r = tt.getBoundingClientRect();
    let x = ev.clientX + 14;
    let y = ev.clientY + 14;
    if (x + r.width > window.innerWidth - pad) x = Math.max(pad, ev.clientX - r.width - 14);
    if (y + r.height > window.innerHeight - pad) y = Math.max(pad, window.innerHeight - r.height - pad);
    tt.style.left = x + 'px';
    tt.style.top = y + 'px';
  }

  function showTooltip(html, rarKey, ev) {
    const tt = document.getElementById('armory-floating-tooltip');
    if (!tt || !html) return;
    tt.className = 'armory-tooltip' + (rarKey ? ' rar-' + rarKey : '');
    tt.innerHTML = html;
    tt.style.display = 'block';
    if (ev) positionTooltip(ev);
  }

  function buildItemTooltip(item) {
    const rk = rarityClass(item.rarity);
    const iconHtml = item.icon
      ? `<img src="${esc(item.icon)}" alt="">`
      : `<span style="color:#666;font-size:16px;">&#x2726;</span>`;
    const metaParts = [rarityLabel(rk)];
    if (item.sub_category) metaParts.push(item.sub_category);
    if (item.is_two_handed) metaParts.push('Two-Handed');

    let statsHtml = '';
    if (item.damage_min != null || item.damage_max != null) {
      const dMin = item.damage_min != null ? fmtStat(item.damage_min) : '0';
      const dMax = item.damage_max != null ? fmtStat(item.damage_max) : dMin;
      statsHtml += `<div>Damage: <strong>${dMin} - ${dMax}</strong></div>`;
    }
    if (item.attack_speed) statsHtml += `<div>Attack Speed: <strong>${esc(item.attack_speed)}</strong></div>`;
    if (item.defense != null && Number(item.defense) > 0) {
      statsHtml += `<div>Defense: <strong>${fmtStat(item.defense)}</strong></div>`;
    }

    let bonusesHtml = '';
    (item.innate_bonuses || []).forEach(b => { bonusesHtml += `<div class="armory-tt-bonus-innate">&bull; ${esc(b)}</div>`; });
    (item.prefix_bonuses || []).forEach(b => { bonusesHtml += `<div class="armory-tt-bonus-mod">&bull; ${esc(b)}</div>`; });
    (item.suffix_bonuses || []).forEach(b => { bonusesHtml += `<div class="armory-tt-bonus-mod">&bull; ${esc(b)}</div>`; });

    let setHtml = '';
    if (item.set_name) {
      const eq = item.set_equipped_count || 1;
      const tot = item.set_num_items || eq;
      const lines = (item.set_item_bonuses || []).map(ln => `<div class="armory-tt-set-line">&#x2713; ${esc(ln.text)}</div>`).join('');
      setHtml = `<div class="armory-tt-set-box"><div class="armory-tt-set-name">${esc(item.set_name)} (${eq}/${tot} equipped)</div>${lines}</div>`;
    }

    return `
      <div class="armory-tt-head">
        <div class="armory-tt-icon">${iconHtml}</div>
        <div style="min-width:0;">
          <div class="armory-tt-title rar-txt-${rk}">${esc(item.full_name || item.base_name)}</div>
          <div class="armory-tt-meta">${esc(metaParts.join(' \u00b7 '))}</div>
        </div>
      </div>
      ${statsHtml ? `<div class="armory-tt-stats">${statsHtml}</div>` : ''}
      ${item.requirements ? `<div class="armory-tt-req">Requires: ${esc(item.requirements)}</div>` : ''}
      ${bonusesHtml ? `<div class="armory-tt-bonuses">${bonusesHtml}</div>` : ''}
      ${setHtml}
      ${item.desc ? `<div class="armory-tt-desc">${esc(item.desc)}</div>` : ''}
    `;
  }

  function buildSpellTooltip(sp) {
    const cat = (sp.category || '').toLowerCase();
    const schoolLabel = cat.includes('nature') ? 'Nature Magic' : (cat.includes('combat') ? 'Combat Magic' : 'Magic Spell');
    const schoolColor = cat.includes('nature') ? '#00bcd4' : (cat.includes('combat') ? '#ff7043' : '#e5b85c');
    const role = sp.is_primary ? 'Primary Active Slot (1)' : (sp.is_secondary ? 'Secondary Active Slot (2)' : `Spellbook Slot ${sp.slot}`);
    const iconHtml = sp.icon ? `<img src="${esc(sp.icon)}" alt="">` : `<span style="color:#e5b85c;">&#x2728;</span>`;
    let statsHtml = '';
    if (sp.mana_cost) statsHtml += `<div>Mana Cost: <strong>${esc(sp.mana_cost)}</strong></div>`;
    if (sp.required_level != null || sp.max_level != null) {
      const req = sp.required_level != null ? sp.required_level : 0;
      const max = sp.max_level != null ? ` (Max Level ${sp.max_level})` : '';
      statsHtml += `<div>Required Level: <strong>${req}</strong>${esc(max)}</div>`;
    }
    return `
      <div class="armory-tt-head">
        <div class="armory-tt-icon">${iconHtml}</div>
        <div style="min-width:0;">
          <div class="armory-tt-title" style="color:${schoolColor};">${esc(sp.name)}</div>
          <div class="armory-tt-meta">${esc(schoolLabel)} &middot; ${esc(role)}</div>
        </div>
      </div>
      ${statsHtml ? `<div class="armory-tt-stats">${statsHtml}</div>` : ''}
      ${sp.desc ? `<div class="armory-tt-desc">${esc(sp.desc)}</div>` : ''}
    `;
  }

  function updateHeaderBar() {
    const backBtn = document.getElementById('armory-back-btn');
    const titleEl = document.getElementById('armory-header-title');
    if (viewStack.length <= 1) {
      backBtn.innerHTML = '&larr; Back to launcher';
    } else {
      const prev = viewStack[viewStack.length - 2];
      backBtn.innerHTML = prev.type === 'account'
        ? `&larr; Back to ${esc(prev.account)}`
        : '&larr; Back';
    }
    const cur = viewStack[viewStack.length - 1];
    if (cur) {
      titleEl.textContent = cur.type === 'account' ? 'Account Armory' : 'Character Armory';
    }
  }

  function renderUnlockPrompt(account, retryFn) {
    const root = document.getElementById('armory-root');
    const acct = (window.__LAUNCHER_STATE__ && window.__LAUNCHER_STATE__.account) || '';
    root.innerHTML = `
      <div class="armory-state-card">
        <div class="armory-state-title">Unlock Armory Session</div>
        <div class="armory-state-desc">Confirm your password for <strong>${esc(acct)}</strong> once to view Account &amp; Character Armories and live friend presence inside the launcher.</div>
        <form class="armory-unlock-form" id="armory-unlock-form">
          <input type="password" id="armory-unlock-pass" class="ds-input" placeholder="Account password" required>
          <div class="form-error hidden" id="armory-unlock-err"></div>
          <button type="submit" class="btn-primary">Unlock Armory</button>
        </form>
      </div>
    `;
    const form = document.getElementById('armory-unlock-form');
    const errEl = document.getElementById('armory-unlock-err');
    const pwEl = document.getElementById('armory-unlock-pass');
    setTimeout(() => pwEl && pwEl.focus(), 40);
    form.addEventListener('submit', async (ev) => {
      ev.preventDefault();
      errEl.classList.add('hidden');
      try {
        const res = await fetch('/api/auth/web-signin', {
          method: 'POST',
          headers: Object.assign({ 'Content-Type': 'application/json' }, apiHeaders()),
          body: JSON.stringify({ password: pwEl.value })
        });
        const data = await res.json();
        if (!res.ok) {
          errEl.textContent = data.error || 'Unable to verify password.';
          errEl.classList.remove('hidden');
          return;
        }
        retryFn();
      } catch (e) {
        errEl.textContent = 'Connection error while unlocking Armory.';
        errEl.classList.remove('hidden');
      }
    });
  }

  function renderAccountArmory(data) {
    const root = document.getElementById('armory-root');
    const chars = Array.isArray(data.characters) ? data.characters : [];
    const statusText = data.is_online
      ? `Online${data.online_shard ? ' \u00b7 ' + data.online_shard : ''}`
      : `Last seen ${data.last_seen || 'Unknown'}`;

    const heroHtml = `
      <section class="armory-hero-card">
        <div class="armory-hero-left">
          <div class="armory-hero-meta">
            <div class="acct-armory-eyebrow">Account Armory</div>
            <div class="armory-char-title-row">
              <h1 class="armory-char-name">${esc(data.account_name)}</h1>
              <span class="armory-status-pill ${data.is_online ? 'is-online' : ''}">
                <span class="armory-status-dot"></span>
                <span>${esc(statusText)}</span>
              </span>
            </div>
          </div>
        </div>
        <div class="armory-hero-right">
          <div class="armory-badge-box">
            <div class="armory-badge-label">Characters</div>
            <div class="armory-badge-val">${chars.length}</div>
            <div class="armory-badge-sub">Verified</div>
          </div>
          <div class="armory-badge-box">
            <div class="armory-badge-label">Highest Lvl</div>
            <div class="armory-badge-val">${Number(data.highest_level || 0)}</div>
            <div class="armory-badge-sub">${data.total_xp ? Number(data.total_xp).toLocaleString() + ' XP' : '0 XP'}</div>
          </div>
        </div>
      </section>
    `;

    let listHtml = '';
    if (chars.length === 0) {
      listHtml = `<div class="armory-state-desc" style="padding:18px 6px;">No verified characters found on this account yet.</div>`;
    } else {
      listHtml = `<div class="acct-armory-list">` + chars.map(ch => {
        const portraitHtml = ch.has_portrait && ch.portrait_url
          ? `<img src="${esc(ch.portrait_url)}" alt="" onerror="armoryPortraitFallback(this, 26)">`
          : fallbackPortraitSvg(26);
        const rankVal = ch.rank > 0 ? `#${ch.rank}` : '&mdash;';
        const rankSub = ch.rank > 0 && ch.total_ladder > 0 ? `of ${ch.total_ladder}` : 'Unranked';
        const xpText = ch.xp ? `${Number(ch.xp).toLocaleString()} XP` : '0 XP';
        const metaRight = ch.is_online
          ? `<span class="armory-status-pill is-online" style="padding:1px 8px;font-size:10.5px;"><span class="armory-status-dot"></span><span>Online${ch.online_shard ? ' \u00b7 ' + esc(ch.online_shard) : ''}</span></span>`
          : `<span>Last seen ${esc(ch.last_seen || 'Unknown')}</span>`;

        return `
          <div class="acct-armory-row" data-open-char-acct="${esc(data.account_name)}" data-open-char-name="${esc(ch.character_name)}">
            <div class="acct-armory-row-left">
              <div class="acct-armory-portrait"><div class="acct-armory-portrait-inner">${portraitHtml}</div></div>
              <div class="acct-armory-main">
                <div class="acct-armory-name-row">
                  <span class="acct-armory-char-name">${esc(ch.character_name)}</span>
                  <span class="class-pill">${esc(ch.class || 'Adventurer')}</span>
                </div>
                <div class="acct-armory-meta">
                  <span>${esc(ch.race || 'Human')}</span>
                  <span class="armory-sub-sep">&middot;</span>
                  ${metaRight}
                </div>
              </div>
            </div>
            <div class="acct-armory-row-right">
              <div class="acct-armory-stat">
                <span class="acct-armory-stat-label">Level</span>
                <span class="acct-armory-stat-val">${Number(ch.level || 0)}</span>
                <span class="acct-armory-stat-sub">${esc(xpText)}</span>
              </div>
              <div class="acct-armory-stat">
                <span class="acct-armory-stat-label">Rank</span>
                <span class="acct-armory-stat-val">${rankVal}</span>
                <span class="acct-armory-stat-sub">${esc(rankSub)}</span>
              </div>
              <span class="acct-armory-chevron">&rarr;</span>
            </div>
          </div>
        `;
      }).join('') + `</div>`;
    }

    root.innerHTML = `
      ${heroHtml}
      <section class="armory-card">
        <div class="armory-card-head">
          <div class="armory-card-title">Characters</div>
          <div class="armory-card-meta">${chars.length} Total</div>
        </div>
        ${listHtml}
      </section>
    `;
  }

  function renderCharacterArmory(prof) {
    const root = document.getElementById('armory-root');
    itemIndex = {};
    spellIndex = {};
    const eq = prof.equipment || {};
    const skills = prof.skills || {};
    const cs = prof.combat_stats || {};

    const portraitHtml = prof.has_portrait && prof.portrait_url
      ? `<img src="${esc(prof.portrait_url)}" alt="" onerror="armoryPortraitFallback(this, 40)">`
      : fallbackPortraitSvg(40);
    const statusText = prof.is_online
      ? `Online${prof.online_shard ? ' \u00b7 ' + prof.online_shard : ''}`
      : `Last seen ${prof.last_seen || 'Unknown'}`;
    const rankVal = prof.rank > 0 ? `#${prof.rank}` : '&mdash;';
    const rankSub = prof.total_ladder > 0 ? `of ${prof.total_ladder}` : 'Ladder';

    let exactLevel = Number(prof.level || 0).toFixed(2);
    if (prof.level != null && prof.uber_exact != null) {
      if (prof.level === 0 && prof.uber_exact >= 1) exactLevel = '0.00';
      else if (prof.level > Math.floor(prof.uber_exact)) exactLevel = Number(prof.level).toFixed(2);
      else exactLevel = Number(prof.uber_exact).toFixed(2);
    }

    const heroHtml = `
      <section class="armory-hero-card">
        <div class="armory-hero-left">
          <div class="armory-portrait-frame"><div class="armory-portrait-inner">${portraitHtml}</div></div>
          <div class="armory-hero-meta">
            <div class="armory-char-title-row">
              <h1 class="armory-char-name">${esc(prof.character_name)}</h1>
              <span class="armory-status-pill ${prof.is_online ? 'is-online' : ''}">
                <span class="armory-status-dot"></span>
                <span>${esc(statusText)}</span>
              </span>
            </div>
            <div class="armory-sub-pills">
              <span>Account: <a href="#" class="armory-account-link" data-open-acct="${esc(prof.account_name)}">${esc(prof.account_name)}</a></span>
              <span class="class-pill">${esc(prof.class || 'Adventurer')}</span>
            </div>
          </div>
        </div>
        <div class="armory-hero-right">
          <div class="armory-badge-box">
            <div class="armory-badge-label">Level</div>
            <div class="armory-badge-val">${esc(exactLevel)}</div>
            <div class="armory-badge-sub">${prof.xp ? Number(prof.xp).toLocaleString() + ' XP' : 'Adventurer'}</div>
          </div>
          <div class="armory-badge-box">
            <div class="armory-badge-label">Rank</div>
            <div class="armory-badge-val">${rankVal}</div>
            <div class="armory-badge-sub">${esc(rankSub)}</div>
          </div>
        </div>
      </section>
    `;

    const renderSlot = (slotKey, label) => {
      const it = eq[slotKey];
      if (!it) {
        return `
          <div class="armory-slot-card is-empty">
            <div class="armory-slot-icon-box"><span class="armory-slot-empty-glyph">&#x25C7;</span></div>
            <div class="armory-slot-info">
              <div class="armory-slot-label">${esc(label)}</div>
              <div class="armory-slot-item-name" style="color:#657080;font-weight:500;">Empty</div>
            </div>
          </div>
        `;
      }
      itemIndex[slotKey] = it;
      const rk = rarityClass(it.rarity);
      const subParts = [];
      if (it.damage_min != null || it.damage_max != null) {
        const dMin = it.damage_min != null ? fmtStat(it.damage_min) : '0';
        const dMax = it.damage_max != null ? fmtStat(it.damage_max) : dMin;
        subParts.push(`Damage ${dMin} - ${dMax}`);
      }
      if (it.defense != null && Number(it.defense) > 0) subParts.push(`Defense ${fmtStat(it.defense)}`);
      if (it.set_name) subParts.push(`Set (${it.set_equipped_count || 1}/${it.set_num_items || 1})`);
      else if (subParts.length === 0) subParts.push(rarityLabel(rk));
      const iconTag = it.icon ? `<img src="${esc(it.icon)}" alt="">` : `<span class="armory-slot-empty-glyph">&#x2726;</span>`;
      return `
        <div class="armory-slot-card has-item rarity-${rk}" data-armory-item-slot="${esc(slotKey)}">
          <div class="armory-slot-icon-box">${iconTag}</div>
          <div class="armory-slot-info">
            <div class="armory-slot-label">${esc(label)}</div>
            <div class="armory-slot-item-name rar-txt-${rk}">${esc(it.full_name || it.base_name)}</div>
            <div class="armory-slot-item-sub">${esc(subParts.join(' \u00b7 '))}</div>
          </div>
        </div>
      `;
    };

    const gearHtml = `
      <section class="armory-card">
        <div class="armory-card-head">
          <div class="armory-card-title">Equipped Gear</div>
          <div class="armory-card-meta">Hover any item for details</div>
        </div>
        <div class="armory-paperdoll">
          <div class="armory-pd-col">
            <div class="armory-pd-col-title">Armor</div>
            ${renderSlot('head', 'Helm')}
            ${renderSlot('chest', 'Chest')}
            ${renderSlot('forearms', 'Gloves')}
            ${renderSlot('feet', 'Boots')}
          </div>
          <div class="armory-pd-col">
            <div class="armory-pd-col-title">Weapons</div>
            ${renderSlot('melee', 'Melee')}
            ${renderSlot('shield', 'Shield')}
            ${renderSlot('ranged', 'Ranged')}
            ${renderSlot('spellbook', 'Spellbook')}
          </div>
          <div class="armory-pd-col">
            <div class="armory-pd-col-title">Jewelry</div>
            ${renderSlot('amulet', 'Amulet')}
            ${renderSlot('ring_0', 'Ring 1')}
            ${renderSlot('ring_1', 'Ring 2')}
            ${renderSlot('ring_2', 'Ring 3')}
            ${renderSlot('ring_3', 'Ring 4')}
          </div>
        </div>
      </section>
    `;

    const splitStat = (v) => {
      const n = Number(v || 0);
      const whole = Math.floor(n);
      return { whole, frac: (n - whole).toFixed(2).slice(1) };
    };
    const strS = splitStat(skills.strength);
    const dexS = splitStat(skills.dexterity);
    const intS = splitStat(skills.intelligence);

    const skillBars = [
      { label: 'Melee', val: Number(skills.melee || 0), cls: 'sk-melee' },
      { label: 'Ranged', val: Number(skills.ranged || 0), cls: 'sk-ranged' },
      { label: 'Nature Magic', val: Number(skills.nature_magic || 0), cls: 'sk-nmagic' },
      { label: 'Combat Magic', val: Number(skills.combat_magic || 0), cls: 'sk-cmagic' }
    ].map(s => {
      const pct = Math.min(100, Math.max(0, (s.val / 150) * 100));
      return `
        <div class="armory-skill-row">
          <div class="armory-skill-top">
            <span class="armory-skill-label">${esc(s.label)}</span>
            <span class="armory-skill-num">${s.val.toFixed(2)}</span>
          </div>
          <div class="armory-skill-track"><div class="armory-skill-fill ${s.cls}" style="width:${pct.toFixed(2)}%;"></div></div>
        </div>
      `;
    }).join('');

    const meleeDmg = (cs.melee_damage_min != null && cs.melee_damage_max != null) ? `${cs.melee_damage_min} - ${cs.melee_damage_max}` : '2 - 4';
    const hasRanged = !!cs.has_ranged_weapon;
    const rangedDmg = hasRanged ? `${cs.ranged_damage_min} - ${cs.ranged_damage_max}` : 'None';

    const statsHtml = `
      <section class="armory-card">
        <div class="armory-card-head"><div class="armory-card-title">Character Stats</div></div>
        <div class="armory-vitals-grid">
          <div class="armory-vital-tile vital-health"><span class="armory-vital-label">Health</span><span class="armory-vital-val">${Number(cs.health || 0).toLocaleString()}</span></div>
          <div class="armory-vital-tile vital-mana"><span class="armory-vital-label">Mana</span><span class="armory-vital-val">${Number(cs.mana || 0).toLocaleString()}</span></div>
        </div>
        <div class="armory-attr-grid">
          <div class="armory-attr-tile"><div class="armory-attr-name">Strength</div><div class="armory-attr-val">${strS.whole}<span class="armory-attr-dec">${strS.frac}</span></div></div>
          <div class="armory-attr-tile"><div class="armory-attr-name">Dexterity</div><div class="armory-attr-val">${dexS.whole}<span class="armory-attr-dec">${dexS.frac}</span></div></div>
          <div class="armory-attr-tile"><div class="armory-attr-name">Intelligence</div><div class="armory-attr-val">${intS.whole}<span class="armory-attr-dec">${intS.frac}</span></div></div>
        </div>
        <div class="armory-skills-list">${skillBars}</div>
        <div class="armory-combat-grid">
          <div class="armory-combat-tile"><div class="armory-combat-label">Melee Damage</div><div class="armory-combat-val">${esc(meleeDmg)}</div></div>
          <div class="armory-combat-tile"><div class="armory-combat-label">Ranged Damage</div><div class="armory-combat-val ${hasRanged ? '' : 'is-none'}">${esc(rangedDmg)}</div></div>
          <div class="armory-combat-tile"><div class="armory-combat-label">Armor Rating</div><div class="armory-combat-val">${Number(cs.armor_rating || 0).toLocaleString()}</div></div>
        </div>
      </section>
    `;

    // Spellbook
    const sb = prof.spellbook;
    let sbHtml = '';
    if (!sb) {
      sbHtml = `
        <section class="armory-card">
          <div class="armory-card-head"><div class="armory-card-title">Equipped Spellbook</div><div class="armory-card-meta">None Equipped</div></div>
          <div style="font-size:12px;color:#7d8796;">No spellbook currently equipped.</div>
        </section>
      `;
    } else {
      const bySlot = {};
      (sb.spells || []).forEach(sp => { bySlot[sp.slot] = sp; spellIndex[String(sp.slot)] = sp; });
      const catCls = (sp) => {
        const c = (sp && sp.category ? sp.category : '').toLowerCase();
        return c.includes('nature') ? 'cat-nature' : (c.includes('combat') ? 'cat-combat' : '');
      };
      const feat = (n, role) => {
        const sp = bySlot[n];
        if (!sp) return `<div class="armory-spell-featured is-empty"><div class="armory-spell-icon"><span style="color:#4b5563;">${n}</span></div><div><div class="armory-slot-label">${esc(role)}</div><div style="font-size:11.5px;color:#657080;">Empty</div></div></div>`;
        const icon = sp.icon ? `<img src="${esc(sp.icon)}" alt="">` : `<span>&#x2728;</span>`;
        const sub = [sp.mana_cost ? `Mana ${sp.mana_cost}` : '', sp.required_level != null ? `Lvl ${sp.required_level}` : ''].filter(Boolean).join(' \u00b7 ');
        return `<div class="armory-spell-featured" data-armory-spell-slot="${n}"><div class="armory-spell-icon ${catCls(sp)}">${icon}</div><div style="min-width:0;flex:1;"><div class="armory-slot-label">${esc(role)}</div><div style="font-size:12px;font-weight:600;color:#f3f4f6;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;">${esc(sp.name)}</div>${sub ? `<div style="font-size:10.5px;color:#8b949e;">${esc(sub)}</div>` : ''}</div></div>`;
      };
      let quick = '';
      for (let s = 3; s <= 12; s++) {
        const sp = bySlot[s];
        if (!sp) quick += `<div class="armory-spell-mini is-empty"><span class="armory-spell-slot-badge">${s}</span><div class="armory-spell-icon"><span style="color:#3f4856;">&mdash;</span></div><div class="armory-spell-mini-name" style="color:#5a6474;">Empty</div></div>`;
        else quick += `<div class="armory-spell-mini has-spell" data-armory-spell-slot="${s}"><span class="armory-spell-slot-badge">${s}</span><div class="armory-spell-icon ${catCls(sp)}">${sp.icon ? `<img src="${esc(sp.icon)}" alt="">` : '&#x2728;'}</div><div class="armory-spell-mini-name">${esc(sp.name)}</div></div>`;
      }
      sbHtml = `
        <section class="armory-card">
          <div class="armory-card-head">
            <div class="armory-card-title">${sb.book_icon ? `<img src="${esc(sb.book_icon)}" alt="" style="width:18px;height:18px;object-fit:contain;">` : ''}<span>${esc(sb.book_name || 'Spell Book')}</span></div>
            <div class="armory-card-meta">${(sb.spells || []).length} / 12 Spells</div>
          </div>
          <div class="armory-spell-active-grid">${feat(1, 'Primary Spell')}${feat(2, 'Secondary Spell')}</div>
          <div class="armory-spell-quick-grid">${quick}</div>
        </section>
      `;
    }

    // Active Sets
    const sets = prof.active_sets || [];
    const setsBody = sets.length === 0
      ? `<div style="font-size:12px;color:#7d8796;">No set items currently equipped.</div>`
      : sets.map(st => {
          const lines = (st.bonuses || []).map(b =>
            `<div class="armory-set-bonus-line ${b.active ? 'is-active' : 'is-locked'}"><span>${b.active ? '&#x2713;' : '&#x25CB;'}</span><span>${esc((b.req > 1 ? `(${b.req} pieces) ` : '') + b.text)}</span></div>`
          ).join('');
          return `
            <div class="armory-set-block">
              <div class="armory-set-head"><div class="armory-set-title">${esc(st.set_name)}</div><div class="armory-set-count">${st.equipped_count} / ${st.total_pieces} Equipped</div></div>
              <div class="armory-set-pieces">${esc((st.equipped_items || []).join(' \u00b7 '))}</div>
              <div class="armory-set-bonus-list">${lines || '<div style="font-size:11px;color:#7d8796;">Equip more pieces to unlock bonuses.</div>'}</div>
            </div>
          `;
        }).join('');
    const setsHtml = `
      <section class="armory-card">
        <div class="armory-card-head">
          <div class="armory-card-title">Active Set Bonuses</div>
          <div class="armory-card-meta">${sets.length ? sets.length + (sets.length === 1 ? ' Set' : ' Sets') : 'None Active'}</div>
        </div>
        ${setsBody}
      </section>
    `;

    root.innerHTML = `
      ${heroHtml}
      <div class="armory-main-grid">${gearHtml}${statsHtml}</div>
      <div class="armory-bottom-grid">${sbHtml}${setsHtml}</div>
    `;
  }

  async function loadAccount(account, push) {
    if (push) viewStack.push({ type: 'account', account });
    currentWebPath = `/account/${encodeURIComponent(account)}`;
    updateHeaderBar();
    hideTooltip();

    const overlay = document.getElementById('armory-overlay');
    const root = document.getElementById('armory-root');
    overlay.classList.remove('hidden');
    root.innerHTML = `<div class="armory-state-card"><div class="armory-state-title">Loading Account Armory...</div><div class="armory-state-desc">Retrieving characters for ${esc(account)}...</div></div>`;

    const seq = ++fetchSeq;
    try {
      const res = await fetch(`/api/armory/account?account=${encodeURIComponent(account)}`, { headers: apiHeaders() });
      const data = await res.json();
      if (seq !== fetchSeq) return;
      if (res.status === 401 && data.need_web_signin) {
        renderUnlockPrompt(account, () => loadAccount(account, false));
        return;
      }
      if (!res.ok) {
        root.innerHTML = `<div class="armory-state-card"><div class="armory-state-title">Account Not Found</div><div class="armory-state-desc">${esc(data.message || data.error || 'Could not load this account.')}</div></div>`;
        return;
      }
      currentWebPath = `/account/${encodeURIComponent(data.account_name || account)}`;
      renderAccountArmory(data);
    } catch (e) {
      if (seq !== fetchSeq) return;
      root.innerHTML = `<div class="armory-state-card"><div class="armory-state-title">Unable to Load Armory</div><div class="armory-state-desc">Could not reach the Armory service right now.</div></div>`;
    }
  }

  async function loadCharacter(account, name, push) {
    if (push) viewStack.push({ type: 'character', account, name });
    currentWebPath = `/character/${encodeURIComponent(account)}/${encodeURIComponent(name)}`;
    updateHeaderBar();
    hideTooltip();

    const root = document.getElementById('armory-root');
    root.innerHTML = `<div class="armory-state-card"><div class="armory-state-title">Loading Character Armory...</div><div class="armory-state-desc">Inspecting ${esc(name)}...</div></div>`;

    const seq = ++fetchSeq;
    try {
      const res = await fetch(`/api/armory/character?account=${encodeURIComponent(account)}&name=${encodeURIComponent(name)}`, { headers: apiHeaders() });
      const data = await res.json();
      if (seq !== fetchSeq) return;
      if (res.status === 401 && data.need_web_signin) {
        renderUnlockPrompt(account, () => loadCharacter(account, name, false));
        return;
      }
      if (!res.ok) {
        root.innerHTML = `<div class="armory-state-card"><div class="armory-state-title">Character Not Found</div><div class="armory-state-desc">${esc(data.message || data.error || 'Could not load this character.')}</div></div>`;
        return;
      }
      renderCharacterArmory(data);
    } catch (e) {
      if (seq !== fetchSeq) return;
      root.innerHTML = `<div class="armory-state-card"><div class="armory-state-title">Unable to Load Character</div><div class="armory-state-desc">Could not reach the Armory service right now.</div></div>`;
    }
  }

  function closeArmory() {
    hideTooltip();
    viewStack = [];
    document.getElementById('armory-overlay').classList.add('hidden');
  }

  function goBack() {
    if (viewStack.length <= 1) {
      closeArmory();
      return;
    }
    viewStack.pop();
    const prev = viewStack[viewStack.length - 1];
    if (prev.type === 'account') loadAccount(prev.account, false);
    else loadCharacter(prev.account, prev.name, false);
  }

  document.addEventListener('DOMContentLoaded', () => {
    document.getElementById('armory-close-btn').addEventListener('click', closeArmory);
    document.getElementById('armory-back-btn').addEventListener('click', goBack);
    document.getElementById('armory-open-web-btn').addEventListener('click', () => {
      fetch('/api/open-website-armory', {
        method: 'POST',
        headers: Object.assign({ 'Content-Type': 'application/json' }, apiHeaders()),
        body: JSON.stringify({ path: currentWebPath })
      });
    });

    const overlay = document.getElementById('armory-overlay');
    overlay.addEventListener('click', (e) => {
      if (e.target === overlay) closeArmory();
    });

    const root = document.getElementById('armory-root');
    root.addEventListener('click', (e) => {
      const charRow = e.target.closest('[data-open-char-acct]');
      if (charRow) {
        loadCharacter(charRow.getAttribute('data-open-char-acct'), charRow.getAttribute('data-open-char-name'), true);
        return;
      }
      const acctLink = e.target.closest('[data-open-acct]');
      if (acctLink) {
        e.preventDefault();
        loadAccount(acctLink.getAttribute('data-open-acct'), true);
      }
    });

    root.addEventListener('mouseover', (e) => {
      const ic = e.target.closest('[data-armory-item-slot]');
      if (ic) {
        const it = itemIndex[ic.getAttribute('data-armory-item-slot')];
        if (it) showTooltip(buildItemTooltip(it), rarityClass(it.rarity), e);
        return;
      }
      const sc = e.target.closest('[data-armory-spell-slot]');
      if (sc) {
        const sp = spellIndex[sc.getAttribute('data-armory-spell-slot')];
        if (sp) showTooltip(buildSpellTooltip(sp), '', e);
      }
    });

    root.addEventListener('mousemove', (e) => {
      if (e.target.closest('[data-armory-item-slot],[data-armory-spell-slot]')) {
        positionTooltip(e);
      } else {
        hideTooltip();
      }
    });

    root.addEventListener('mouseout', (e) => {
      const card = e.target.closest('[data-armory-item-slot],[data-armory-spell-slot]');
      if (card && !card.contains(e.relatedTarget)) hideTooltip();
    });
  });

  window.LauncherArmory = {
    openAccount(account) {
      viewStack = [];
      loadAccount(account, true);
    },
    close: closeArmory,
    isOpen() {
      return !document.getElementById('armory-overlay').classList.contains('hidden');
    }
  };
})();
