// ═══════════════════════════════════════════════════════════════════════════════
//  CONTROLS & AUTOMATIONS PAGE — extracted module
// ═══════════════════════════════════════════════════════════════════════════════

let cachedRules = [];
let expandedRules = new Set();
let controlTab = 'rules';

function switchControlTab(tab) {
  controlTab = tab;
  document.querySelectorAll('.ctrl-tab').forEach(t => t.classList.remove('active'));
  const btn = document.getElementById('ctab-' + tab);
  if (btn) btn.classList.add('active');
  ['rules','activity','create'].forEach(t => {
    const el = document.getElementById('ctrl-panel-' + t);
    if (el) el.style.display = (t === tab) ? '' : 'none';
  });
  if (tab === 'create') updateCreateForm();
}

async function pollAutomations() {
  try {
    const res = await fetch('/automations');
    if (!res.ok) return;
    cachedRules = await res.json();
    renderRulesList();
    renderActivityFeed();
    renderMetricCards();
  } catch(e) {}
}

function renderMetricCards() {
  const rules = cachedRules;
  const total = rules.length;
  const active = rules.filter(r => r.enabled).length;
  const firings = rules.reduce((s, r) => s + (r.fire_count || 0), 0);
  const cats = new Set(rules.map(r => r.category).filter(Boolean));
  const el = id => document.getElementById(id);
  if(el('auto-total')) el('auto-total').textContent = total;
  if(el('auto-active')) el('auto-active').textContent = active;
  if(el('auto-firings')) el('auto-firings').textContent = firings.toLocaleString();
  if(el('auto-categories')) el('auto-categories').textContent = cats.size;
}

function renderRulesList() {
  const listEl = document.getElementById('rules-list');
  if (!listEl) return;
  const rules = cachedRules;
  if (!rules.length) { listEl.innerHTML = '<div style="color:var(--fg3);padding:20px;text-align:center">No automation rules defined.</div>'; return; }

  let html = '';
  rules.forEach(r => {
    const expanded = expandedRules.has(r.id);
    const triggerDesc = `${r.trigger.schema_id || '?'}.${r.trigger.property || '*'}`;
    const lastFired = r.last_fired_ms > 0 ? timeSince(r.last_fired_ms) : 'never';

    html += `<div class="rule-card ${r.enabled ? '' : 'disabled'}">`;
    html += `<div class="rule-header">`;
    html += `<span class="rule-name">${esc(r.name)}</span>`;
    html += `<span class="rule-badge ${r.category || ''}">${r.category || 'general'}</span>`;
    html += `<div class="rule-toggle ${r.enabled ? 'on' : ''}" onclick="toggleRule('${r.id}', ${!r.enabled})" title="${r.enabled ? 'Disable' : 'Enable'}"></div>`;
    html += `</div>`;
    if (r.description) html += `<div class="rule-desc">${esc(r.description)}</div>`;
    html += `<div class="rule-meta">`;
    html += `<span class="rule-trigger"><span class="rt-icon">&#9889;</span> ${r.trigger.type}: <b>${triggerDesc}</b></span>`;
    html += `<span>Fired: <b>${r.fire_count || 0}</b></span>`;
    html += `<span>Last: <b>${lastFired}</b></span>`;
    if (r.cooldown_ms > 0) html += `<span>Cooldown: <b>${(r.cooldown_ms/1000).toFixed(0)}s</b></span>`;
    html += `<button class="rule-expand" onclick="toggleRuleExpand('${r.id}')">${expanded ? 'Hide' : 'Script'}</button>`;
    html += `<button class="rule-expand" onclick="deleteRule('${r.id}')" style="color:var(--red)">Delete</button>`;
    html += `</div>`;

    if (expanded) {
      html += `<div class="rule-script">`;
      if (r.condition) html += `<span style="color:var(--accent)">-- Condition:</span>\n${esc(r.condition)}\n\n`;
      html += `<span style="color:var(--accent)">-- Script:</span>\n${esc(r.script || '-- (empty)')}`;
      html += `</div>`;
    }
    html += `</div>`;
  });
  listEl.innerHTML = html;
}

function renderActivityFeed() {
  const actEl = document.getElementById('rules-activity');
  if (!actEl) return;
  let allHistory = [];
  cachedRules.forEach(r => {
    (r.history || []).forEach(h => {
      allHistory.push({...h, rule_name: r.name, rule_id: r.id, category: r.category});
    });
  });
  allHistory.sort((a, b) => (b.timestamp || 0) - (a.timestamp || 0));
  allHistory = allHistory.slice(0, 80);

  if (!allHistory.length) {
    actEl.innerHTML = '<div style="color:var(--fg3);font-size:12px;padding:20px;text-align:center">No rule firings yet. Rules fire as the simulation runs.</div>';
    return;
  }
  let html = '';
  allHistory.forEach(h => {
    html += `<div class="activity-item">`;
    html += `<div class="activity-dot" style="background:${catColor(h.category)}"></div>`;
    html += `<div style="flex:1">`;
    html += `<div><b>${esc(h.rule_name||h.rule_id)}</b> on <span style="color:var(--accent)">${esc(h.entity_label||h.entity_id)}</span></div>`;
    if (h.actions && h.actions.length) html += `<div class="activity-actions">${h.actions.join(', ')}</div>`;
    html += `<div class="activity-time">${timeSince(h.timestamp)}</div>`;
    html += `</div></div>`;
  });
  actEl.innerHTML = html;
}

function toggleRule(id, enable) {
  fetch(`/automation/${id}/${enable?'enable':'disable'}`, {method:'POST'}).then(() => pollAutomations());
}
function toggleRuleExpand(id) {
  expandedRules.has(id) ? expandedRules.delete(id) : expandedRules.add(id);
  renderRulesList();
}
function deleteRule(id) {
  if (!confirm('Delete rule "'+id+'"?')) return;
  fetch('/automation/'+id, {method:'DELETE'}).then(() => pollAutomations());
}

// ── Create Rule Form ──
function addConditionRow() {
  const container = document.getElementById('cr-conditions');
  const div = document.createElement('div');
  div.className = 'cond-row';
  div.style = 'display:grid;grid-template-columns:1fr 100px 1fr 30px;gap:6px;align-items:center';
  div.innerHTML = `<input type="text" class="cr-cond-prop" placeholder="entity.props.reading" style="font-size:12px">
    <select class="cr-cond-op" style="font-size:12px"><option value=">">&#62;</option><option value="<">&#60;</option><option value=">=">&#8805;</option><option value="<=">&#8804;</option><option value="==">==</option><option value="~=">&#8800;</option></select>
    <input type="text" class="cr-cond-val" placeholder="value" style="font-size:12px">
    <button onclick="this.closest('.cond-row').remove()" style="padding:4px;font-size:14px;background:none;color:var(--red)">&#10005;</button>`;
  container.appendChild(div);
}

function addActionRow() {
  const container = document.getElementById('cr-actions');
  const div = document.createElement('div');
  div.className = 'action-row';
  div.style = 'display:grid;grid-template-columns:140px 1fr 1fr 1fr 30px;gap:6px;align-items:center';
  div.innerHTML = `<select class="cr-act-type" style="font-size:12px" onchange="updateActionRow(this)"><option value="set_property">Set Property</option><option value="emit_event">Emit Event</option></select>
    <input type="text" class="cr-act-target" placeholder="entity.id" style="font-size:12px">
    <input type="text" class="cr-act-prop" placeholder="property" style="font-size:12px">
    <input type="text" class="cr-act-val" placeholder="value" style="font-size:12px">
    <button onclick="this.closest('.action-row').remove()" style="padding:4px;font-size:14px;background:none;color:var(--red)">&#10005;</button>`;
  container.appendChild(div);
}

function updateActionRow(sel) {
  const row = sel.closest('.action-row');
  const inputs = row.querySelectorAll('input');
  if (sel.value === 'emit_event') {
    inputs[0].placeholder = 'event name';
    inputs[1].placeholder = 'entity.id';
    inputs[2].placeholder = 'payload JSON string';
  } else {
    inputs[0].placeholder = 'entity.id';
    inputs[1].placeholder = 'property';
    inputs[2].placeholder = 'value';
  }
}

function updateCreateForm() {
  // Auto-suggest property based on schema
  const schema = document.getElementById('cr-trigger-schema').value;
  const propEl = document.getElementById('cr-trigger-prop');
  const propSuggestions = {
    room: 'current_temp_c', sensor: 'reading', light: '*',
    damper: 'position_pct', air_handler: 'filter_status',
    thermostat: 'setpoint_c', ac_unit: 'current_power_w'
  };
  if (propEl.value === '*' || propEl.value === '') {
    propEl.value = propSuggestions[schema] || '*';
  }
}

function previewRule() {
  // Build condition from form
  const condRows = document.querySelectorAll('#cr-conditions .cond-row');
  let condParts = [];
  condRows.forEach(row => {
    const prop = row.querySelector('.cr-cond-prop').value.trim();
    const op = row.querySelector('.cr-cond-op').value;
    const val = row.querySelector('.cr-cond-val').value.trim();
    if (prop && val) {
      // If value looks numeric, don't quote it; otherwise quote as string
      const isNum = !isNaN(val) && val !== '';
      const isStr = val.startsWith('"') || (!isNum && !val.startsWith('entity'));
      const luaVal = isStr && !val.startsWith('"') ? `"${val}"` : val;
      condParts.push(`${prop} ${op} ${luaVal}`);
    }
  });
  document.getElementById('cr-lua-condition').value = condParts.join(' and ');

  // Build script from actions
  const actRows = document.querySelectorAll('#cr-actions .action-row');
  let scriptLines = [];
  actRows.forEach(row => {
    const type = row.querySelector('.cr-act-type').value;
    const f1 = row.querySelectorAll('input')[0].value.trim();
    const f2 = row.querySelectorAll('input')[1].value.trim();
    const f3 = row.querySelectorAll('input')[2].value.trim();
    if (type === 'set_property' && f1 && f2) {
      const isNum = !isNaN(f3) && f3 !== '';
      const luaVal = isNum ? f3 : `"${f3}"`;
      scriptLines.push(`set_property(${f1}, "${f2}", ${luaVal})`);
    } else if (type === 'emit_event' && f1) {
      scriptLines.push(`emit_event("${f1}", ${f2 || 'entity.id'}, '${f3 || '{}'}')`);
    }
  });
  document.getElementById('cr-lua-script').value = scriptLines.join('\n');
}

async function submitRule() {
  previewRule(); // ensure Lua is up to date
  const name = document.getElementById('cr-name').value.trim();
  if (!name) { alert('Rule name is required'); return; }

  const id = 'rule-' + name.toLowerCase().replace(/[^a-z0-9]+/g, '-').replace(/-+$/,'');
  const rule = {
    id: id,
    name: name,
    description: document.getElementById('cr-desc').value.trim(),
    enabled: true,
    trigger: {
      type: document.getElementById('cr-trigger-type').value,
      schema_id: document.getElementById('cr-trigger-schema').value,
      property: document.getElementById('cr-trigger-prop').value.trim() || '*',
      event_name: ''
    },
    condition: document.getElementById('cr-lua-condition').value.trim(),
    script: document.getElementById('cr-lua-script').value.trim(),
    category: document.getElementById('cr-category').value,
    cooldown_ms: parseInt(document.getElementById('cr-cooldown').value || '0') * 1000
  };

  try {
    const res = await fetch('/automation', {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify(rule)
    });
    if (res.ok) {
      // Reset form
      document.getElementById('cr-name').value = '';
      document.getElementById('cr-desc').value = '';
      document.getElementById('cr-lua-condition').value = '';
      document.getElementById('cr-lua-script').value = '';
      document.getElementById('cr-cooldown').value = '0';
      switchControlTab('rules');
      pollAutomations();
    } else {
      const err = await res.json();
      alert('Error: ' + (err.error || 'Failed to create rule'));
    }
  } catch(e) { alert('Network error: ' + e.message); }
}

// ── Helpers ──
function catColor(cat) {
  return {thermal:'#ef4444',lighting:'#f59e0b',ventilation:'#06b6d4',safety:'#f87171',maintenance:'#94a3b8'}[cat] || 'var(--accent)';
}
function timeSince(ms) {
  const diff = Date.now() - ms;
  if (diff < 1000) return 'just now';
  if (diff < 60000) return Math.floor(diff/1000) + 's ago';
  if (diff < 3600000) return Math.floor(diff/60000) + 'm ago';
  if (diff < 86400000) return Math.floor(diff/3600000) + 'h ago';
  return Math.floor(diff/86400000) + 'd ago';
}
function esc(s) {
  if (!s) return '';
  return s.replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;').replace(/"/g,'&quot;');
}

// ═══════════════════════════════════════════════════════════════════════════════
//  Module Registration
// ═══════════════════════════════════════════════════════════════════════════════
SurdsModules.register({
  id: "automation",
  pages: [{
    pageId: "control",
    title: "Controls & Automations",
    subtitle: "HVAC automation rules, events, and system controls"
  }],
  navItems: [{
    section: "Infrastructure",
    pageId: "control",
    icon: "&#9881;",
    label: "Automations",
    order: 20
  }],
  css: `
.rule-card{background:var(--bg-card);border:1px solid var(--border);border-radius:var(--radius);padding:16px;margin-bottom:10px;transition:all .2s}
.rule-card:hover{border-color:var(--border2);background:var(--bg-card2)}
.rule-card.disabled{opacity:.5}
.rule-header{display:flex;align-items:center;gap:10px;margin-bottom:8px}
.rule-header .rule-name{font-size:14px;font-weight:600;flex:1}
.rule-badge{display:inline-block;padding:2px 8px;border-radius:10px;font-size:10px;font-weight:600;text-transform:uppercase;letter-spacing:.5px}
.rule-badge.thermal{background:rgba(239,68,68,.15);color:#ef4444}
.rule-badge.lighting{background:rgba(245,158,11,.15);color:#f59e0b}
.rule-badge.ventilation{background:rgba(6,182,212,.15);color:#06b6d4}
.rule-badge.safety{background:rgba(239,68,68,.2);color:#f87171}
.rule-badge.maintenance{background:rgba(148,163,184,.15);color:#94a3b8}
.rule-desc{font-size:12px;color:var(--fg2);margin-bottom:8px;line-height:1.5}
.rule-meta{display:flex;gap:16px;font-size:11px;color:var(--fg3);align-items:center;flex-wrap:wrap}
.rule-meta b{color:var(--fg);font-variant-numeric:tabular-nums}
.rule-toggle{position:relative;width:36px;height:20px;border-radius:10px;background:var(--bg-input);border:1px solid var(--border2);cursor:pointer;transition:all .2s;flex-shrink:0}
.rule-toggle.on{background:var(--accent);border-color:var(--accent)}
.rule-toggle::after{content:'';position:absolute;top:2px;left:2px;width:14px;height:14px;border-radius:50%;background:white;transition:transform .2s}
.rule-toggle.on::after{transform:translateX(16px)}
.rule-trigger{font-size:11px;color:var(--fg3);background:var(--bg);padding:4px 8px;border-radius:4px;display:inline-flex;align-items:center;gap:4px}
.rule-trigger .rt-icon{color:var(--accent)}
.rule-expand{cursor:pointer;color:var(--fg3);font-size:11px;padding:4px 8px;border-radius:4px;background:var(--bg);border:1px solid var(--border)}
.rule-expand:hover{background:var(--bg-card2);color:var(--fg)}
.rule-script{background:var(--bg);border:1px solid var(--border);border-radius:var(--radius-sm);padding:12px;margin-top:10px;font-family:'JetBrains Mono','Fira Code',monospace;font-size:11px;line-height:1.6;color:var(--fg2);white-space:pre-wrap;max-height:300px;overflow-y:auto}
.activity-item{display:flex;gap:10px;padding:10px 12px;border-bottom:1px solid var(--border);font-size:12px;align-items:flex-start}
.activity-dot{width:8px;height:8px;border-radius:50%;background:var(--accent);margin-top:4px;flex-shrink:0}
.activity-time{font-size:10px;color:var(--fg3);margin-top:2px}
.activity-actions{font-size:11px;color:var(--fg3)}
.ctrl-tabs{display:flex;gap:2px;background:var(--bg);border-radius:var(--radius);padding:3px;margin-bottom:16px;width:fit-content}
.ctrl-tab{padding:8px 16px;border-radius:var(--radius-sm);font-size:12px;font-weight:500;background:none;color:var(--fg2);border:none;cursor:pointer;transition:all .15s}
.ctrl-tab:hover{color:var(--fg);background:var(--bg-card2)}
.ctrl-tab.active{background:var(--accent);color:#000;font-weight:600}
.form-label{display:block;font-size:11px;font-weight:600;color:var(--fg2);margin-bottom:4px;text-transform:uppercase;letter-spacing:.5px}
`,
  html: `
  <div class="page" id="page-control">
    <!-- Tab bar -->
    <div class="ctrl-tabs">
      <button class="ctrl-tab active" onclick="switchControlTab('rules')" id="ctab-rules">&#9889; Automation Rules</button>
      <button class="ctrl-tab" onclick="switchControlTab('activity')" id="ctab-activity">&#9201; Activity Log</button>
      <button class="ctrl-tab" onclick="switchControlTab('create')" id="ctab-create">&#10010; Create Rule</button>
    </div>

    <!-- Metrics row -->
    <div class="metric-row" style="margin-bottom:16px">
      <div class="metric-card"><div class="label">Total Rules</div><div class="value" id="auto-total">0</div><div class="sub info">Automation rules</div><div class="card-icon temp">&#9889;</div></div>
      <div class="metric-card"><div class="label">Active</div><div class="value" id="auto-active">0</div><div class="sub good">Enabled rules</div><div class="card-icon energy">&#9745;</div></div>
      <div class="metric-card"><div class="label">Total Firings</div><div class="value" id="auto-firings">0</div><div class="sub info">All time</div><div class="card-icon humid">&#9733;</div></div>
      <div class="metric-card"><div class="label">Categories</div><div class="value" id="auto-categories">0</div><div class="sub info">Rule types</div><div class="card-icon co2">&#9673;</div></div>
    </div>

    <!-- Tab: Rules List -->
    <div id="ctrl-panel-rules">
      <div id="rules-list"></div>
    </div>

    <!-- Tab: Activity -->
    <div id="ctrl-panel-activity" style="display:none">
      <div id="rules-activity" style="max-height:700px;overflow-y:auto"></div>
    </div>

    <!-- Tab: Create Rule -->
    <div id="ctrl-panel-create" style="display:none">
      <div class="card" style="max-width:800px">
        <div class="card-header"><span class="card-title">Create Automation Rule</span></div>
        <div style="padding:16px;display:flex;flex-direction:column;gap:14px">
          <!-- Row 1: Name + Category -->
          <div style="display:grid;grid-template-columns:1fr 160px;gap:10px">
            <div><label class="form-label">Rule Name</label><input type="text" id="cr-name" placeholder="e.g. High Humidity Alert" style="width:100%"></div>
            <div><label class="form-label">Category</label><select id="cr-category" style="width:100%"><option value="thermal">Thermal</option><option value="lighting">Lighting</option><option value="ventilation">Ventilation</option><option value="safety">Safety</option><option value="maintenance">Maintenance</option></select></div>
          </div>
          <!-- Row 2: Description -->
          <div><label class="form-label">Description</label><input type="text" id="cr-desc" placeholder="What does this rule do?" style="width:100%"></div>
          <!-- Row 3: Trigger -->
          <div style="display:grid;grid-template-columns:160px 1fr 1fr;gap:10px">
            <div><label class="form-label">When</label><select id="cr-trigger-type" style="width:100%" onchange="updateCreateForm()"><option value="property_change">Property Changes</option><option value="threshold">Threshold Exceeded</option><option value="periodic">Every Tick (Periodic)</option></select></div>
            <div><label class="form-label">On Schema</label><select id="cr-trigger-schema" style="width:100%" onchange="updateCreateForm()"><option value="room">Room</option><option value="sensor">Sensor</option><option value="light">Light</option><option value="damper">Damper</option><option value="air_handler">Air Handler</option><option value="thermostat">Thermostat</option><option value="ac_unit">AC Unit</option></select></div>
            <div><label class="form-label">Property</label><input type="text" id="cr-trigger-prop" value="*" placeholder="property name or *" style="width:100%"></div>
          </div>
          <!-- Row 4: Condition builder -->
          <div>
            <label class="form-label">Condition <span style="color:var(--fg3);font-weight:400">(when should it fire?)</span></label>
            <div id="cr-conditions" style="display:flex;flex-direction:column;gap:6px">
              <div class="cond-row" style="display:grid;grid-template-columns:1fr 100px 1fr 30px;gap:6px;align-items:center">
                <input type="text" class="cr-cond-prop" placeholder="entity.props.reading" style="font-size:12px">
                <select class="cr-cond-op" style="font-size:12px"><option value=">">&#62;</option><option value="<">&#60;</option><option value=">=">&#8805;</option><option value="<=">&#8804;</option><option value="==">&#61;&#61;</option><option value="~=">&#8800;</option></select>
                <input type="text" class="cr-cond-val" placeholder="value" style="font-size:12px">
                <button onclick="this.closest('.cond-row').remove()" style="padding:4px;font-size:14px;background:none;color:var(--red)">&#10005;</button>
              </div>
            </div>
            <button onclick="addConditionRow()" style="margin-top:6px;font-size:11px;padding:4px 10px">+ Add Condition</button>
          </div>
          <!-- Row 5: Actions builder -->
          <div>
            <label class="form-label">Then <span style="color:var(--fg3);font-weight:400">(what should happen?)</span></label>
            <div id="cr-actions" style="display:flex;flex-direction:column;gap:6px">
              <div class="action-row" style="display:grid;grid-template-columns:140px 1fr 1fr 1fr 30px;gap:6px;align-items:center">
                <select class="cr-act-type" style="font-size:12px" onchange="updateActionRow(this)"><option value="set_property">Set Property</option><option value="emit_event">Emit Event</option></select>
                <input type="text" class="cr-act-target" placeholder="entity.id or child.id" style="font-size:12px">
                <input type="text" class="cr-act-prop" placeholder="property" style="font-size:12px">
                <input type="text" class="cr-act-val" placeholder="value" style="font-size:12px">
                <button onclick="this.closest('.action-row').remove()" style="padding:4px;font-size:14px;background:none;color:var(--red)">&#10005;</button>
              </div>
            </div>
            <button onclick="addActionRow()" style="margin-top:6px;font-size:11px;padding:4px 10px">+ Add Action</button>
          </div>
          <!-- Row 6: Cooldown -->
          <div style="display:grid;grid-template-columns:160px 1fr;gap:10px">
            <div><label class="form-label">Cooldown (sec)</label><input type="number" id="cr-cooldown" value="0" min="0" style="width:100%"></div>
            <div style="font-size:11px;color:var(--fg3);align-self:end;padding-bottom:8px">Minimum seconds between firings. 0 = no cooldown.</div>
          </div>
          <!-- Preview -->
          <div>
            <label class="form-label">Generated Lua <span style="color:var(--fg3);font-weight:400">(auto-generated from above, or edit directly)</span></label>
            <div style="display:grid;grid-template-columns:1fr 1fr;gap:10px">
              <div><div style="font-size:10px;color:var(--fg3);margin-bottom:4px">CONDITION</div><textarea id="cr-lua-condition" style="width:100%;min-height:40px;font-family:monospace;font-size:11px;background:var(--bg);color:var(--fg);border:1px solid var(--border);border-radius:var(--radius-sm);padding:8px;resize:vertical" placeholder="(empty = always fire)"></textarea></div>
              <div><div style="font-size:10px;color:var(--fg3);margin-bottom:4px">SCRIPT</div><textarea id="cr-lua-script" style="width:100%;min-height:100px;font-family:monospace;font-size:11px;background:var(--bg);color:var(--fg);border:1px solid var(--border);border-radius:var(--radius-sm);padding:8px;resize:vertical" placeholder="set_property(entity_id, key, value)&#10;emit_event(name, entity_id, payload)"></textarea></div>
            </div>
          </div>
          <!-- Submit -->
          <div style="display:flex;gap:10px;justify-content:flex-end">
            <button onclick="previewRule()" style="background:var(--bg-card2)">Preview Lua</button>
            <button onclick="submitRule()" class="btn-accent" style="font-weight:600">Create Rule</button>
          </div>
        </div>
      </div>
    </div>
  </div>
`,
  onSwitch: function() {
    pollAutomations();
  },
  onPoll: function() {
    if (currentPage === 'control') pollAutomations();
  }
});
