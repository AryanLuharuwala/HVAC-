// ════════════════════════════════════════════════════════════════════════════════
// Surds GUI Module: Analytics — Movement Heatmap, Dwell Time, Lighting, Scripts
// ════════════════════════════════════════════════════════════════════════════════
SurdsModules.register({
  id: 'analytics',
  pages: [
    {pageId:'analytics', title:'Analytics', subtitle:'Movement heatmap, dwell time & lighting'},
    {pageId:'scripts',   title:'Analytics Scripts', subtitle:'Custom Lua analytics scripts'}
  ],
  navItems: [
    {section:'analytics', pageId:'analytics', icon:'&#128200;', label:'Movement', order:10},
    {section:'analytics', pageId:'scripts',   icon:'&#9998;',   label:'Scripts',  order:20}
  ],
  css: `
/* ── Analytics Page ── */
#analytics-canvas-wrap{position:relative;min-height:480px;border:1px solid var(--border);border-radius:var(--radius);overflow:hidden;background:var(--canvas-bg)}
#analytics-canvas{display:block;width:100%;height:480px;cursor:grab}
#analytics-canvas:active{cursor:grabbing}
.an-main{display:grid;grid-template-columns:1fr 340px;gap:16px;margin-bottom:16px}
.an-sidebar{display:flex;flex-direction:column;gap:16px}
.analytics-legend{display:flex;gap:12px;align-items:center;margin-top:10px;flex-wrap:wrap}
.analytics-legend .al-item{display:flex;align-items:center;gap:5px;font-size:10px;color:var(--fg3)}
.analytics-legend .al-swatch{width:10px;height:10px;border-radius:2px}
.dwell-table{width:100%;border-collapse:collapse;font-size:12px}
.dwell-table th{text-align:left;color:var(--fg3);text-transform:uppercase;letter-spacing:.5px;font-size:10px;padding:6px 8px;border-bottom:1px solid var(--border)}
.dwell-table td{padding:6px 8px;border-bottom:1px solid var(--border)}
.dwell-table tr:hover{background:var(--bg-card2)}
.dwell-bar{height:5px;border-radius:3px;background:var(--accent);min-width:2px}
.lights-grid{display:grid;grid-template-columns:1fr 1fr;gap:6px}
.light-chip{display:flex;align-items:center;gap:6px;padding:8px 10px;border-radius:var(--radius-sm);background:var(--bg-card2);font-size:11px}
.light-dot{width:8px;height:8px;border-radius:50%;flex-shrink:0}
.light-dot.on{background:var(--orange);box-shadow:0 0 6px rgba(245,158,11,.5)}
.light-dot.off{background:var(--fg3);opacity:.4}
.light-chip .lc-name{flex:1;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.light-chip .lc-status{font-size:10px;color:var(--fg3)}
.light-chip.on{border:1px solid rgba(245,158,11,.2)}
.light-chip.off{border:1px solid transparent}
.trail-toggle{display:flex;gap:2px;background:var(--bg);border-radius:var(--radius-sm);padding:2px}
.trail-btn{padding:5px 10px;border-radius:5px;font-size:11px;background:none;color:var(--fg2);border:none;cursor:pointer}
.trail-btn.active{background:var(--accent);color:#000}
.an-toolbar{display:flex;align-items:center;gap:10px;margin-bottom:4px}
.an-stat{font-size:11px;color:var(--fg3);display:flex;align-items:center;gap:4px}
.an-stat b{color:var(--fg);font-variant-numeric:tabular-nums}
@media(max-width:1100px){.an-main{grid-template-columns:1fr}.lights-grid{grid-template-columns:repeat(3,1fr)}}

/* ── Analytics Scripts ── */
.script-item{background:var(--card);border:1px solid var(--border);border-radius:8px;padding:12px 16px;cursor:pointer;transition:border-color .2s}
.script-item:hover,.script-item.selected{border-color:var(--cyan)}
.script-item .script-name{font-weight:600;color:var(--text)}
.script-item .script-schedule{font-size:.75rem;color:var(--text-dim);margin-top:2px}
.script-item .script-meta{display:flex;gap:12px;margin-top:6px;font-size:.75rem;color:var(--text-dim)}
.script-item .script-meta span{display:flex;align-items:center;gap:4px}
.script-badge{display:inline-block;padding:2px 8px;border-radius:4px;font-size:.7rem;font-weight:600;text-transform:uppercase}
.script-badge.enabled{background:rgba(34,197,94,.15);color:#22c55e}
.script-badge.disabled{background:rgba(239,68,68,.15);color:#ef4444}
.script-badge.on_demand{background:rgba(59,130,246,.15);color:#60a5fa}
.script-badge.periodic{background:rgba(168,85,247,.15);color:#a855f7}
.code-block{background:#0d1117;border:1px solid var(--border);border-radius:6px;padding:12px;font-family:'JetBrains Mono',monospace;font-size:.8rem;color:#e6edf3;overflow-x:auto;white-space:pre;max-height:300px;overflow-y:auto;line-height:1.5}
.result-row{display:flex;justify-content:space-between;padding:6px 10px;border-bottom:1px solid var(--border);font-size:.8rem}
.result-row:last-child{border-bottom:none}
.result-row .result-entity{color:var(--cyan);font-weight:500}
.result-row .result-data{color:var(--text-dim)}
.result-row .result-time{color:var(--text-dim);font-size:.7rem}
  `,
  html: `
  <div class="page" id="page-analytics">
    <div class="metric-row">
      <div class="metric-card"><div class="label">Motion Detections</div><div class="value" id="an-detections">0</div><div class="sub info">Total trail points</div><div class="card-icon temp">&#128694;</div></div>
      <div class="metric-card"><div class="label">Lights On</div><div class="value" id="an-lights-on">0 / 0</div><div class="sub good" id="an-light-power">0 W</div><div class="card-icon energy">&#128161;</div></div>
      <div class="metric-card"><div class="label">Avg Dwell Time</div><div class="value" id="an-avg-dwell">--</div><div class="sub info">Per visit</div><div class="card-icon humid">&#9201;</div></div>
      <div class="metric-card"><div class="label">Active Zones</div><div class="value" id="an-active-zones">0</div><div class="sub info">Rooms with recent motion</div><div class="card-icon co2">&#9673;</div></div>
    </div>
    <div class="an-main">
      <div class="card">
        <div class="an-toolbar">
          <span class="card-title" style="flex:1">Movement Heatmap</span>
          <div class="trail-toggle">
            <button class="trail-btn active" id="an-mode-heat" onclick="setAnalyticsMode('heatmap')">Heatmap</button>
            <button class="trail-btn" id="an-mode-trail" onclick="setAnalyticsMode('trail')">Trail</button>
          </div>
          <select id="an-floor-sel" onchange="updateAnRoomSel();drawAnalytics()" style="font-size:11px;padding:4px 8px;background:var(--bg-input);color:var(--fg);border:1px solid var(--border);border-radius:var(--radius-sm)"></select>
          <select id="an-room-sel" onchange="drawAnalytics()" style="font-size:11px;padding:4px 8px;background:var(--bg-input);color:var(--fg);border:1px solid var(--border);border-radius:var(--radius-sm)"><option value="">All Rooms</option></select>
        </div>
        <div id="analytics-canvas-wrap"><canvas id="analytics-canvas"></canvas></div>
        <div class="analytics-legend">
          <div class="al-item"><div class="al-swatch" style="background:#22c55e"></div>Low</div>
          <div class="al-item"><div class="al-swatch" style="background:#f59e0b"></div>Medium</div>
          <div class="al-item"><div class="al-swatch" style="background:#ef4444"></div>High</div>
          <div class="al-item"><div class="al-swatch" style="background:rgba(34,211,167,.6)"></div>Trail</div>
          <div class="al-item"><div class="al-swatch" style="background:rgba(245,158,11,.6)"></div>Light ON</div>
        </div>
      </div>
      <div class="an-sidebar">
        <div class="card" style="flex:1;overflow:auto">
          <div class="card-header"><span class="card-title">Dwell Time</span></div>
          <table class="dwell-table">
            <thead><tr><th>Zone</th><th>Visits</th><th>Avg</th><th>Total</th><th style="width:60px"></th></tr></thead>
            <tbody id="dwell-table-body"></tbody>
          </table>
        </div>
        <div class="card">
          <div class="card-header"><span class="card-title">Lighting</span><span class="an-stat" id="an-light-summary"></span></div>
          <div class="lights-grid" id="light-status-list"></div>
        </div>
      </div>
    </div>
    <div class="card">
      <div class="card-header"><span class="card-title">Motion &rarr; Light Automation</span></div>
      <div style="display:flex;align-items:center;gap:24px;flex-wrap:wrap">
        <div class="control-item" style="flex:none"><div class="control-left"><div class="ctrl-icon" style="background:rgba(245,158,11,.15);color:var(--orange)">&#128161;</div><div><div class="control-label">Auto Lighting</div><div class="control-sub">Motion-triggered</div></div></div><label class="toggle"><input type="checkbox" checked id="auto-light-toggle"><span class="slider"></span></label></div>
        <div style="display:flex;align-items:center;gap:8px;flex:1;min-width:200px"><label style="font-size:12px;color:var(--fg2);min-width:60px">Off Delay</label><input type="range" id="light-off-delay" min="30" max="900" step="30" value="300" oninput="document.getElementById('delay-val').textContent=this.value+'s'" style="flex:1;accent-color:var(--accent)"><span style="font-size:13px;font-weight:600;min-width:40px;text-align:right" id="delay-val">300s</span></div>
        <div style="font-size:11px;color:var(--fg3);max-width:360px">Motion sensor detects movement &rarr; records (x,y) + timestamp &rarr; light turns on &rarr; stays on until no motion for off-delay &rarr; all detections feed heatmap</div>
      </div>
    </div>
  </div>

  <div class="page" id="page-scripts">
    <div class="metric-row">
      <div class="metric-card"><div class="label">Scripts</div><div class="value" id="as-total">0</div><div class="sub info">registered</div><div class="card-icon temp">&#9998;</div></div>
      <div class="metric-card"><div class="label">Active</div><div class="value" id="as-active">0</div><div class="sub info">running periodically</div><div class="card-icon co2">&#9654;</div></div>
      <div class="metric-card"><div class="label">Total Runs</div><div class="value" id="as-runs">0</div><div class="sub info">all time</div><div class="card-icon energy">&#9889;</div></div>
      <div class="metric-card"><div class="label">Results</div><div class="value" id="as-results">0</div><div class="sub info">collected</div><div class="card-icon humid">&#9776;</div></div>
    </div>
    <div class="card-grid-2">
      <div class="card" style="min-height:400px">
        <div class="card-header">
          <span class="card-title">Analytics Scripts</span>
          <div style="display:flex;gap:6px">
            <button onclick="showCreateScript()" style="padding:4px 12px;border:1px solid var(--cyan);border-radius:4px;background:transparent;color:var(--cyan);cursor:pointer;font-size:.78rem">+ New Script</button>
            <span class="card-badge live">LIVE</span>
          </div>
        </div>
        <div id="as-script-list" style="display:flex;flex-direction:column;gap:8px"></div>
      </div>
      <div class="card" style="min-height:400px">
        <div class="card-header"><span class="card-title">Script Details</span><span id="as-detail-name" class="card-badge">Select a script</span></div>
        <div id="as-detail-panel">
          <p style="color:var(--text-dim);padding:40px;text-align:center">Select a script from the list to view details, code, and results</p>
        </div>
      </div>
    </div>
  </div>
  `,

  onSwitch(page) {
    if (page === 'analytics') { initAnalytics(); pollAnalytics(); }
    if (page === 'scripts') { pollScriptsPage(); }
  },

  onPoll(currentPage) {
    if (currentPage === 'analytics') pollAnalytics();
    if (currentPage === 'scripts') pollScriptsPage();
  },

  init() {
    // Analytics state
    window.anCanvas = null; window.anCtx = null; window.anData = null; window.anMode = 'heatmap';
    window.anPan = {x:0, y:0}; window.anZoom = 1; window.anEventsAttached = false;
    window.cachedHeatmap = null; window.heatmapFetchTime = 0;
    window.cachedTrail = null; window.trailFetchTime = 0;

    // Scripts state
    window.scriptsData = [];
    window.selectedScript = null;

    // ── Analytics functions ──
    window.resizeAnalyticsCanvas = function() {
      if (!anCanvas) return;
      const wrap = document.getElementById('analytics-canvas-wrap');
      if (!wrap) return;
      const w = wrap.clientWidth || 600;
      const h = wrap.clientHeight || 400;
      if (w > 0 && h > 0) { anCanvas.width = w; anCanvas.height = h; }
    };

    window.initAnalytics = function() {
      anCanvas = document.getElementById('analytics-canvas');
      anCtx = anCanvas.getContext('2d');
      requestAnimationFrame(() => {
        resizeAnalyticsCanvas();
        updateAnRoomSel();
        autoCenterAnalytics();
        drawAnalytics();
      });
      if (anEventsAttached) return;
      anEventsAttached = true;
      let panning = false, psx, psy;
      anCanvas.addEventListener('mousedown', e => {
        panning = true; const r = anCanvas.getBoundingClientRect(); psx = e.clientX - r.left; psy = e.clientY - r.top;
      });
      anCanvas.addEventListener('mousemove', e => {
        if (!panning) return;
        const r = anCanvas.getBoundingClientRect();
        const sx = e.clientX - r.left, sy = e.clientY - r.top;
        anPan.x += sx - psx; anPan.y += sy - psy;
        psx = sx; psy = sy; drawAnalytics();
      });
      anCanvas.addEventListener('mouseup', () => panning = false);
      anCanvas.addEventListener('mouseleave', () => panning = false);
      anCanvas.addEventListener('contextmenu', e => e.preventDefault());
      anCanvas.addEventListener('wheel', e => {
        e.preventDefault();
        const r = anCanvas.getBoundingClientRect();
        const mx = e.clientX - r.left, my = e.clientY - r.top;
        const wb = anScreenToWorld(mx, my);
        anZoom *= e.deltaY < 0 ? 1.1 : 0.9;
        anZoom = Math.max(0.5, Math.min(100, anZoom));
        const wa = anScreenToWorld(mx, my);
        anPan.x += (wa.x - wb.x) * anZoom;
        anPan.y += (wa.y - wb.y) * anZoom;
        drawAnalytics();
      }, {passive:false});
    };

    window.anWorldToScreen = function(wx, wy) { return { x: wx * anZoom + anPan.x, y: wy * anZoom + anPan.y }; };
    window.anScreenToWorld = function(sx, sy) { return { x: (sx - anPan.x) / anZoom, y: (sy - anPan.y) / anZoom }; };

    window.autoCenterAnalytics = function() {
      if (!anCanvas || anCanvas.width < 1) return;
      const fid = document.getElementById('an-floor-sel').value;
      const bid = document.getElementById('sel-building').value;
      let rooms;
      if (fid) rooms = childrenOfSchema(fid, 'room');
      else { rooms = []; const floors = childrenOfSchema(bid, 'floor'); floors.forEach(f => rooms.push(...childrenOfSchema(f.id, 'room'))); }
      if (!rooms.length) rooms = entsBySchema('room');
      let mnX=1e9, mnY=1e9, mxX=-1e9, mxY=-1e9;
      rooms.forEach(r => {
        const b = r.bounds; if (!b) return;
        const mn = b.min||[0,0,0], mx = b.max||[0,0,0];
        mnX = Math.min(mnX, mn[0]||0); mnY = Math.min(mnY, mn[2]||0);
        mxX = Math.max(mxX, mx[0]||0); mxY = Math.max(mxY, mx[2]||0);
      });
      if (mnX < 1e9) {
        const ww = mxX - mnX + 10, wh = mxY - mnY + 10;
        anZoom = Math.min(anCanvas.width / ww, anCanvas.height / wh) * 0.8;
        anPan.x = anCanvas.width / 2 - ((mnX + mxX) / 2) * anZoom;
        anPan.y = anCanvas.height / 2 - ((mnY + mxY) / 2) * anZoom;
      } else { anZoom = 15; anPan.x = anCanvas.width/2; anPan.y = anCanvas.height/2; }
    };

    window.setAnalyticsMode = function(mode) {
      anMode = mode;
      document.getElementById('an-mode-heat').classList.toggle('active', mode === 'heatmap');
      document.getElementById('an-mode-trail').classList.toggle('active', mode === 'trail');
      cachedHeatmap = null; cachedTrail = null;
      pollAnalytics();
    };

    window.pollAnalytics = async function() {
      try {
        const [summary, heatmap, trail] = await Promise.all([
          fetch(API + '/analytics/summary').then(r => r.json()),
          fetch(API + '/analytics/heatmap').then(r => r.json()),
          fetch(API + '/analytics/trail?limit=500').then(r => r.json())
        ]);
        anData = summary; cachedHeatmap = heatmap; cachedTrail = trail;
        heatmapFetchTime = Date.now(); trailFetchTime = Date.now();
      } catch(e) { return; }
      document.getElementById('an-detections').textContent = anData.trail_size || 0;
      document.getElementById('an-lights-on').textContent = (anData.lights_on||0) + ' / ' + (anData.lights_total||0);
      document.getElementById('an-light-power').textContent = (anData.light_power_w||0).toFixed(0) + ' W active';
      const dwell = anData.dwell || {};
      const dwellVals = Object.values(dwell);
      let totalAvg = 0, cnt = 0;
      dwellVals.forEach(d => { if (d.avg_dwell_s > 0) { totalAvg += d.avg_dwell_s; cnt++; } });
      document.getElementById('an-avg-dwell').textContent = cnt > 0 ? formatDuration(totalAvg / cnt) : '--';
      let activeZones = 0;
      dwellVals.forEach(d => { if (d.current_dwell_s > 10) activeZones++; });
      document.getElementById('an-active-zones').textContent = activeZones;
      renderDwellTable(dwell);
      renderLightStatus(anData.lights || []);
      drawAnalytics();
    };

    window.formatDuration = function(s) {
      if (s < 60) return s.toFixed(0) + 's';
      if (s < 3600) return (s / 60).toFixed(1) + 'm';
      return (s / 3600).toFixed(1) + 'h';
    };

    window.renderDwellTable = function(dwell) {
      const tbody = document.getElementById('dwell-table-body');
      const entries = Object.entries(dwell).sort((a,b) => (b[1].total_dwell_s||0) - (a[1].total_dwell_s||0));
      const maxDwell = entries.reduce((m, [,d]) => Math.max(m, d.total_dwell_s||0), 1);
      tbody.innerHTML = entries.map(([rid, d]) => {
        const room = state.entities[rid];
        const label = room ? propStr(room, 'label', rid) : rid;
        const barW = Math.max(2, ((d.total_dwell_s||0) / maxDwell) * 80);
        return `<tr onclick="selectRoom('${rid}')" style="cursor:pointer"><td style="font-weight:500">${label}</td><td>${d.visit_count||0}</td><td>${formatDuration(d.avg_dwell_s||0)}</td><td>${formatDuration(d.total_dwell_s||0)}</td><td><div class="dwell-bar" style="width:${barW}px"></div></td></tr>`;
      }).join('');
    };

    window.renderLightStatus = function(lights) {
      const list = document.getElementById('light-status-list');
      const summary = document.getElementById('an-light-summary');
      if (!lights.length) { list.innerHTML = '<div style="color:var(--fg3);font-size:12px;padding:16px;text-align:center;grid-column:1/-1">No lights</div>'; return; }
      const onCount = lights.filter(l => l.status === 'on').length;
      if (summary) summary.innerHTML = `<b>${onCount}</b>/${lights.length} on`;
      list.innerHTML = lights.map(l => {
        const on = l.status === 'on';
        const room = state.entities[l.parent];
        const roomName = room ? propStr(room, 'label', l.parent) : l.parent;
        return `<div class="light-chip ${on?'on':'off'}"><div class="light-dot ${on?'on':'off'}"></div><span class="lc-name">${roomName}</span><span class="lc-status">${on?l.brightness_pct.toFixed(0)+'%':'OFF'}</span></div>`;
      }).join('');
    };

    window.updateAnRoomSel = function() {
      const fid = document.getElementById('an-floor-sel').value;
      const bid = document.getElementById('sel-building').value;
      const sel = document.getElementById('an-room-sel');
      const cur = sel.value;
      sel.innerHTML = '<option value="">All Rooms</option>';
      let rooms;
      if (fid) rooms = childrenOfSchema(fid, 'room');
      else { rooms = []; childrenOfSchema(bid, 'floor').forEach(f => rooms.push(...childrenOfSchema(f.id, 'room'))); }
      rooms.forEach(r => {
        const o = document.createElement('option');
        o.value = r.id; o.text = propStr(r, 'label', r.id);
        sel.appendChild(o);
      });
      if (cur && rooms.find(r => r.id === cur)) sel.value = cur;
    };

    window.getAnalyticsRooms = function() {
      const rid = document.getElementById('an-room-sel').value;
      if (rid && state.entities[rid]) return [state.entities[rid]];
      const fid = document.getElementById('an-floor-sel').value;
      const bid = document.getElementById('sel-building').value;
      let rooms;
      if (fid) rooms = childrenOfSchema(fid, 'room');
      else { rooms = []; childrenOfSchema(bid, 'floor').forEach(f => rooms.push(...childrenOfSchema(f.id, 'room'))); }
      return rooms;
    };

    window.drawAnalytics = function() {
      if (!anCtx || !anCanvas || anCanvas.width < 1) return;
      const ctx = anCtx, W = anCanvas.width, H = anCanvas.height;
      ctx.clearRect(0, 0, W, H);
      ctx.fillStyle = cssVar('--canvas-bg'); ctx.fillRect(0, 0, W, H);
      ctx.strokeStyle = isDark() ? 'rgba(255,255,255,0.03)' : 'rgba(0,0,0,0.06)'; ctx.lineWidth = 1;
      const tl = anScreenToWorld(0, 0), br = anScreenToWorld(W, H);
      const gs = 1;
      const startX = Math.floor(tl.x / gs) * gs, startY = Math.floor(tl.y / gs) * gs;
      for (let x = startX; x <= br.x; x += gs) { const sx = anWorldToScreen(x, 0).x; ctx.beginPath(); ctx.moveTo(sx, 0); ctx.lineTo(sx, H); ctx.stroke(); }
      for (let y = startY; y <= br.y; y += gs) { const sy = anWorldToScreen(0, y).y; ctx.beginPath(); ctx.moveTo(0, sy); ctx.lineTo(W, sy); ctx.stroke(); }
      const rooms = getAnalyticsRooms();
      rooms.forEach(r => {
        const b = r.bounds; if (!b) return;
        const mn = b.min||[0,0,0], mx = b.max||[10,10,10];
        const p0 = anWorldToScreen(mn[0]||0, mn[2]||0);
        const p1 = anWorldToScreen(mx[0]||0, mx[2]||0);
        const w = p1.x - p0.x, h = p1.y - p0.y;
        const _adk = isDark();
        ctx.fillStyle = _adk ? 'rgba(255,255,255,0.03)' : 'rgba(0,0,0,0.04)'; ctx.fillRect(p0.x, p0.y, w, h);
        ctx.strokeStyle = _adk ? 'rgba(255,255,255,0.15)' : 'rgba(0,0,0,0.15)'; ctx.lineWidth = 1;
        ctx.strokeRect(p0.x, p0.y, w, h);
        ctx.fillStyle = _adk ? 'rgba(255,255,255,0.6)' : 'rgba(0,0,0,0.6)'; ctx.font = '10px Inter, sans-serif'; ctx.textAlign = 'center';
        ctx.fillText(propStr(r, 'label', r.id), p0.x + w/2, p0.y + 12);
        const occ = prop(r, 'current_occupancy', 0);
        if (occ > 0) {
          ctx.fillStyle = 'rgba(34,211,167,0.7)'; ctx.font = '9px Inter';
          ctx.fillText(Math.round(occ) + ' ppl', p0.x + w/2, p0.y + h - 6);
        }
      });
      if (anMode === 'heatmap' && cachedHeatmap && cachedHeatmap.length) {
        const roomIds = new Set(rooms.map(r => r.id));
        cachedHeatmap.forEach(grid => {
          if (!roomIds.has(grid.room_id)) return;
          const maxC = grid.max_count || 1;
          const cs = grid.cell_size || 0.5;
          for (let row = 0; row < grid.rows; row++) {
            for (let col = 0; col < grid.cols; col++) {
              const count = grid.cells[row * grid.cols + col];
              if (count <= 0) continue;
              const intensity = Math.min(1, count / maxC);
              const wx = grid.origin[0] + col * cs;
              const wy = grid.origin[1] + row * cs;
              const p0 = anWorldToScreen(wx, wy);
              const p1 = anWorldToScreen(wx + cs, wy + cs);
              let cr, cg, cb;
              if (intensity < 0.5) { cr = Math.round(34 + (245-34)*intensity*2); cg = Math.round(197 + (158-197)*intensity*2); cb = Math.round(94 + (11-94)*intensity*2); }
              else { cr = Math.round(245 + (239-245)*(intensity-0.5)*2); cg = Math.round(158 + (68-158)*(intensity-0.5)*2); cb = Math.round(11 + (68-11)*(intensity-0.5)*2); }
              ctx.fillStyle = `rgba(${cr},${cg},${cb},${0.2 + intensity * 0.5})`;
              ctx.fillRect(p0.x, p0.y, p1.x - p0.x, p1.y - p0.y);
            }
          }
        });
      }
      if (anMode === 'trail' && cachedTrail && cachedTrail.length) {
        const roomIds = new Set(rooms.map(r => r.id));
        const total = cachedTrail.length;
        const byOccupant = {};
        cachedTrail.forEach((pt, i) => {
          if (pt.room && !roomIds.has(pt.room)) return;
          const oid = pt.oid || 0;
          if (!byOccupant[oid]) byOccupant[oid] = [];
          byOccupant[oid].push({...pt, idx: i});
        });
        const trailColors = ['34,211,167','59,130,246','245,158,11','167,139,250','239,68,68','6,182,212','34,197,94','249,115,22'];
        let colorIdx = 0;
        Object.entries(byOccupant).forEach(([oid, pts]) => {
          const col = trailColors[colorIdx % trailColors.length]; colorIdx++;
          pts.forEach(pt => {
            const sp = anWorldToScreen(pt.x, pt.y);
            const age = (total - pt.idx) / total;
            const alpha = 0.15 + (1 - age) * 0.6;
            const radius = 1.5 + (1 - age) * 2.5;
            ctx.beginPath(); ctx.arc(sp.x, sp.y, radius, 0, Math.PI * 2);
            ctx.fillStyle = `rgba(${col},${alpha})`; ctx.fill();
          });
          if (pts.length > 1) {
            ctx.strokeStyle = `rgba(${col},0.3)`; ctx.lineWidth = 1.5; ctx.beginPath();
            const sorted = pts.sort((a,b) => a.idx - b.idx);
            const sp0 = anWorldToScreen(sorted[0].x, sorted[0].y);
            ctx.moveTo(sp0.x, sp0.y);
            for (let i = 1; i < sorted.length; i++) { const sp = anWorldToScreen(sorted[i].x, sorted[i].y); ctx.lineTo(sp.x, sp.y); }
            ctx.stroke();
          }
          if (pts.length > 0) {
            const last = pts[pts.length - 1];
            const sp = anWorldToScreen(last.x, last.y);
            ctx.beginPath(); ctx.arc(sp.x, sp.y, 5, 0, Math.PI * 2);
            ctx.fillStyle = `rgba(${col},0.9)`; ctx.fill();
            ctx.strokeStyle = `rgba(${col},1)`; ctx.lineWidth = 2; ctx.stroke();
          }
        });
      }
      rooms.forEach(r => {
        const lights = descendantsOf(r.id, 'light');
        lights.forEach(l => {
          const pos = l.position; if (!pos) return;
          const sp = anWorldToScreen(pos[0]||0, pos[2]||0);
          const on = propStr(l, 'status', 'off') === 'on';
          ctx.beginPath(); ctx.arc(sp.x, sp.y, on ? 8 : 5, 0, Math.PI * 2);
          ctx.fillStyle = on ? 'rgba(245,158,11,0.5)' : 'rgba(100,116,139,0.3)'; ctx.fill();
          if (on) { ctx.beginPath(); ctx.arc(sp.x, sp.y, 14, 0, Math.PI * 2); ctx.fillStyle = 'rgba(245,158,11,0.1)'; ctx.fill(); }
          ctx.fillStyle = on ? '#f59e0b' : '#64748b'; ctx.font = 'bold 10px Inter'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
          ctx.fillText('L', sp.x, sp.y);
        });
      });
      rooms.forEach(r => {
        const sensors = descendantsOf(r.id, 'sensor');
        sensors.forEach(s => {
          if (propStr(s, 'sensor_type') !== 'motion') return;
          const pos = s.position; if (!pos) return;
          const sp = anWorldToScreen(pos[0]||0, pos[2]||0);
          const active = prop(s, 'reading', 0) > 0;
          ctx.beginPath(); ctx.arc(sp.x, sp.y, 5, 0, Math.PI * 2);
          ctx.fillStyle = active ? 'rgba(34,211,167,0.4)' : 'rgba(100,116,139,0.2)'; ctx.fill();
          ctx.strokeStyle = active ? '#22d3a7' : '#475569'; ctx.lineWidth = 1; ctx.stroke();
          ctx.fillStyle = active ? '#22d3a7' : '#64748b'; ctx.font = '7px Inter'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
          ctx.fillText('M', sp.x, sp.y);
        });
      });
    };

    // ── Scripts functions ──
    window.pollScriptsPage = async function() {
      try { const res = await fetch('/analytics/scripts'); scriptsData = await res.json(); } catch(e) { scriptsData = []; }
      renderScriptsPage();
    };

    window.renderScriptsPage = function() {
      const total = scriptsData.length;
      const active = scriptsData.filter(s => s.enabled && s.schedule !== 'on_demand').length;
      const runs = scriptsData.reduce((a,s) => a + (s.run_count||0), 0);
      const results = scriptsData.reduce((a,s) => a + (s.results||[]).length, 0);
      document.getElementById('as-total').textContent = total;
      document.getElementById('as-active').textContent = active;
      document.getElementById('as-runs').textContent = runs;
      document.getElementById('as-results').textContent = results;
      const list = document.getElementById('as-script-list');
      list.innerHTML = scriptsData.map(s => `
        <div class="script-item ${selectedScript===s.id?'selected':''}" onclick="selectScript('${s.id}')">
          <div style="display:flex;justify-content:space-between;align-items:center">
            <span class="script-name">${s.name||s.id}</span>
            <span class="script-badge ${s.enabled?'enabled':'disabled'}">${s.enabled?'ON':'OFF'}</span>
          </div>
          <div class="script-schedule">
            <span class="script-badge ${s.schedule==='on_demand'?'on_demand':'periodic'}">${s.schedule}</span>
            &mdash; ${s.description||'No description'}
          </div>
          <div class="script-meta">
            <span>&#9654; ${s.run_count||0} runs</span>
            <span>&#9776; ${(s.results||[]).length} results</span>
            <span>${s.target_schema||'all'} entities</span>
            ${s.last_error?'<span style="color:#ef4444">&#9888; Error</span>':''}
          </div>
        </div>
      `).join('');
    };

    window.selectScript = function(id) {
      selectedScript = id;
      renderScriptsPage();
      const s = scriptsData.find(x => x.id === id);
      if (!s) return;
      const panel = document.getElementById('as-detail-panel');
      document.getElementById('as-detail-name').textContent = s.name || s.id;
      const recentResults = (s.results||[]).slice(-20).reverse();
      panel.innerHTML = `
        <div style="margin-bottom:12px">
          <div style="display:flex;gap:8px;align-items:center;margin-bottom:8px">
            <span class="script-badge ${s.enabled?'enabled':'disabled'}">${s.enabled?'Enabled':'Disabled'}</span>
            <span class="script-badge ${s.schedule==='on_demand'?'on_demand':'periodic'}">${s.schedule}</span>
            <span style="color:var(--text-dim);font-size:.78rem">Target: ${s.target_schema||'all'}</span>
          </div>
          <p style="color:var(--text-dim);font-size:.82rem;margin:0 0 8px">${s.description||''}</p>
          <div style="display:flex;gap:8px;margin-bottom:12px">
            <button onclick="runScript('${s.id}')" style="padding:4px 14px;border:1px solid var(--cyan);border-radius:4px;background:transparent;color:var(--cyan);cursor:pointer;font-size:.78rem">&#9654; Run Now</button>
            <button onclick="showCreateScript('${s.id}')" style="padding:4px 14px;border:1px solid var(--border);border-radius:4px;background:transparent;color:var(--text);cursor:pointer;font-size:.78rem">&#9998; Edit</button>
            <button onclick="deleteScript('${s.id}')" style="padding:4px 14px;border:1px solid rgba(239,68,68,.3);border-radius:4px;background:transparent;color:#ef4444;cursor:pointer;font-size:.78rem">&#10005; Delete</button>
          </div>
        </div>
        <div style="margin-bottom:12px">
          <div style="font-weight:600;font-size:.85rem;color:var(--text);margin-bottom:6px">Script Code</div>
          <div class="code-block">${escapeHtml(s.script||'-- no code')}</div>
        </div>
        <div>
          <div style="font-weight:600;font-size:.85rem;color:var(--text);margin-bottom:6px">Recent Results (${recentResults.length})</div>
          ${recentResults.length === 0 ? '<p style="color:var(--text-dim);font-size:.8rem">No results yet. Run the script to generate results.</p>' :
            '<div style="max-height:250px;overflow-y:auto;border:1px solid var(--border);border-radius:6px">' +
            recentResults.map(r => `
              <div class="result-row">
                <span class="result-entity">${r.entity_id||''}</span>
                <span class="result-data">${JSON.stringify(r.data||{}).substring(0,80)}</span>
                <span class="result-time">${new Date(r.timestamp).toLocaleTimeString()}</span>
              </div>
            `).join('') + '</div>'}
        </div>
        ${s.last_error ? '<div style="margin-top:10px;padding:8px 12px;background:rgba(239,68,68,.1);border:1px solid rgba(239,68,68,.3);border-radius:6px;font-size:.8rem;color:#ef4444"><strong>Last Error:</strong> '+escapeHtml(s.last_error)+'</div>' : ''}
      `;
    };

    window.escapeHtml = window.escapeHtml || function(text) {
      const d = document.createElement('div');
      d.textContent = text;
      return d.innerHTML;
    };

    window.runScript = async function(id) {
      try { await fetch('/analytics/scripts/'+id+'/run', {method:'POST'}); await pollScriptsPage(); if (selectedScript === id) selectScript(id); }
      catch(e) { console.error('Run script failed:', e); }
    };

    window.deleteScript = async function(id) {
      if (!confirm('Delete analytics script "'+id+'"?')) return;
      try { await fetch('/analytics/scripts/'+id, {method:'DELETE'}); if (selectedScript === id) selectedScript = null; await pollScriptsPage(); }
      catch(e) { console.error('Delete script failed:', e); }
    };

    window.showCreateScript = function(editId) {
      const existing = editId ? scriptsData.find(s => s.id === editId) : null;
      const isEdit = !!existing;
      const overlay = document.createElement('div');
      overlay.className = 'create-modal-overlay';
      overlay.onclick = (e) => { if (e.target === overlay) overlay.remove(); };
      overlay.innerHTML = `
        <div class="create-modal">
          <div class="modal-header">
            <h3>${isEdit ? 'Edit' : 'Create'} Analytics Script</h3>
            <button class="modal-close" onclick="this.closest('.create-modal-overlay').remove()">&times;</button>
          </div>
          <div class="modal-body">
            <div class="form-group">
              <label>Script ID <span class="hint">(unique identifier)</span></label>
              <input id="cs-id" value="${existing?.id||''}" placeholder="as-my-script" ${isEdit?'readonly style="opacity:.6"':''}>
            </div>
            <div class="form-group">
              <label>Name</label>
              <input id="cs-name" value="${escapeHtml(existing?.name||'')}" placeholder="My Analytics Script">
            </div>
            <div class="form-group">
              <label>Description</label>
              <input id="cs-desc" value="${escapeHtml(existing?.description||'')}" placeholder="What does this script analyze?">
            </div>
            <div style="display:grid;grid-template-columns:1fr 1fr;gap:12px">
              <div class="form-group">
                <label>Schedule</label>
                <select id="cs-schedule">
                  <option value="on_demand" ${existing?.schedule==='on_demand'?'selected':''}>On Demand</option>
                  <option value="every_tick" ${existing?.schedule==='every_tick'?'selected':''}>Every Tick (~500ms)</option>
                  <option value="every_5s" ${existing?.schedule==='every_5s'?'selected':''}>Every 5 seconds</option>
                  <option value="every_30s" ${existing?.schedule==='every_30s'?'selected':''}>Every 30 seconds</option>
                  <option value="every_60s" ${existing?.schedule==='every_60s'?'selected':''}>Every 60 seconds</option>
                </select>
              </div>
              <div class="form-group">
                <label>Target Schema</label>
                <select id="cs-schema">
                  <option value="" ${!existing?.target_schema?'selected':''}>All entities</option>
                  <option value="room" ${existing?.target_schema==='room'?'selected':''}>room</option>
                  <option value="sensor" ${existing?.target_schema==='sensor'?'selected':''}>sensor</option>
                  <option value="air_handler" ${existing?.target_schema==='air_handler'?'selected':''}>air_handler</option>
                  <option value="ac_unit" ${existing?.target_schema==='ac_unit'?'selected':''}>ac_unit</option>
                  <option value="light" ${existing?.target_schema==='light'?'selected':''}>light</option>
                  <option value="damper" ${existing?.target_schema==='damper'?'selected':''}>damper</option>
                  <option value="rack" ${existing?.target_schema==='rack'?'selected':''}>rack</option>
                  <option value="power_meter" ${existing?.target_schema==='power_meter'?'selected':''}>power_meter</option>
                </select>
              </div>
            </div>
            <div class="form-group">
              <label>Lua Script</label>
              <textarea id="cs-code" rows="12" placeholder="-- entity.props.*, log_result(), set_property(), get_property(), emit_event()">${existing?.script||''}</textarea>
            </div>
          </div>
          <div class="modal-footer">
            <button onclick="this.closest('.create-modal-overlay').remove()">Cancel</button>
            <button class="primary" onclick="submitCreateScript(${isEdit?'true':'false'})">${isEdit?'Save Changes':'Create Script'}</button>
          </div>
        </div>
      `;
      document.body.appendChild(overlay);
      if (!isEdit) setTimeout(() => document.getElementById('cs-id')?.focus(), 100);
    };

    window.submitCreateScript = async function(isEdit) {
      const id = document.getElementById('cs-id').value.trim();
      const name = document.getElementById('cs-name').value.trim();
      const desc = document.getElementById('cs-desc').value.trim();
      const schedule = document.getElementById('cs-schedule').value;
      const schema = document.getElementById('cs-schema').value;
      const code = document.getElementById('cs-code').value;
      if (!id) { alert('Script ID is required'); return; }
      if (!name) { alert('Script name is required'); return; }
      if (!code.trim()) { alert('Script code is required'); return; }
      const body = { id, name, description: desc, schedule, target_schema: schema, script: code, enabled: true };
      try {
        const url = isEdit ? '/analytics/scripts/'+id : '/analytics/scripts';
        const method = isEdit ? 'PUT' : 'POST';
        const res = await fetch(url, {method, headers:{'Content-Type':'application/json'}, body: JSON.stringify(body)});
        if (!res.ok) { const err = await res.json(); alert('Error: '+(err.error||'unknown')); return; }
        document.querySelector('.create-modal-overlay')?.remove();
        await pollScriptsPage();
        selectScript(id);
      } catch(e) { alert('Failed: '+e.message); }
    };
  }
});
