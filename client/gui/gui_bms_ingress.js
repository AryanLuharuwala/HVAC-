// ═══════════════════════════════════════════════════════════════════════════════
//  BMS METERS PAGE  (gui_bms_ingress.js)
// ═══════════════════════════════════════════════════════════════════════════════

let bmsData = null;

async function pollMeters() {
  try {
    bmsData = await fetch(API + '/ingress/meters').then(r => r.json());
    renderBmsMetrics();
    renderPowerGrid();
    renderSubstation();
    renderUtilGrid();
  } catch(e) { console.error('BMS poll error:', e); }
}

function renderBmsMetrics() {
  if (!bmsData) return;
  const pm = bmsData.power_meters || [];
  const subs = bmsData.substations || [];
  const utils = bmsData.utility_meters || [];

  document.getElementById('bms-meter-count').textContent = pm.length;
  const totalPower = pm.reduce((s,m) => s + (m.active_power_total || 0), 0);
  document.getElementById('bms-total-power').textContent = totalPower.toFixed(1) + ' kW';

  if (subs.length > 0) {
    const sub = subs[0];
    document.getElementById('bms-sub-status').textContent = sub.breaker_status === 'closed' ? 'Normal' : sub.breaker_status;
    const kw = sub.active_power_kw || 0;
    document.getElementById('bms-sub-detail').textContent = kw.toFixed(0) + ' kW @ ' + (sub.voltage_kv || 11) + ' kV';
  }

  document.getElementById('bms-util-count').textContent = utils.length;
}

function renderPowerGrid() {
  const grid = document.getElementById('bms-power-grid');
  const pm = (bmsData && bmsData.power_meters) || [];
  if (!pm.length) { grid.innerHTML = '<div style="padding:20px;text-align:center;color:var(--fg3)">No power meters connected</div>'; return; }
  grid.innerHTML = pm.map(m => {
    const pf = m.power_factor || 0;
    const pfColor = pf >= 0.95 ? 'var(--green)' : pf >= 0.85 ? 'var(--orange)' : 'var(--red)';
    return `<div class="meter-card">
      <div class="meter-header">
        <div>
          <div class="meter-name">${esc(m.label)}</div>
          <div class="meter-model">${esc(m.model || 'Generic')}</div>
        </div>
        <span class="meter-proto">${esc(m.protocol || 'modbus')}</span>
      </div>
      <div class="meter-readings three-col">
        <div class="meter-reading"><div class="mr-val">${(m.active_power_total||0).toFixed(1)}</div><div class="mr-unit">kW</div><div class="mr-label">Active Power</div></div>
        <div class="meter-reading"><div class="mr-val">${(m.voltage_l1||0).toFixed(1)}</div><div class="mr-unit">V</div><div class="mr-label">Voltage L1</div></div>
        <div class="meter-reading"><div class="mr-val">${(m.current_l1||0).toFixed(1)}</div><div class="mr-unit">A</div><div class="mr-label">Current L1</div></div>
        <div class="meter-reading"><div class="mr-val" style="color:${pfColor}">${pf.toFixed(3)}</div><div class="mr-label">Power Factor</div></div>
        <div class="meter-reading"><div class="mr-val">${(m.frequency||0).toFixed(2)}</div><div class="mr-unit">Hz</div><div class="mr-label">Frequency</div></div>
        <div class="meter-reading"><div class="mr-val">${((m.energy_delivered_kwh||0)/1000).toFixed(1)}</div><div class="mr-unit">MWh</div><div class="mr-label">Energy Total</div></div>
      </div>
    </div>`;
  }).join('');
}

function renderSubstation() {
  const el = document.getElementById('bms-sub-grid');
  const subs = (bmsData && bmsData.substations) || [];
  if (!subs.length) { el.innerHTML = '<div style="padding:20px;text-align:center;color:var(--fg3)">No substation connected</div>'; return; }
  const s = subs[0];
  const statusDot = s.status === 'online' ? 'online' : 'offline';
  const breakerOk = s.breaker_status === 'closed';
  const tripOk = s.trip_status === 'normal';
  const earthOk = s.earth_fault === 'none';
  el.innerHTML = `<div class="sub-panel">
    <div class="sub-title"><span class="sub-status ${statusDot}"></span>${esc(s.label)}</div>
    <div class="sub-readings">
      <div class="meter-reading"><div class="mr-val">${(s.active_power_kw||0).toFixed(1)}</div><div class="mr-unit">kW</div><div class="mr-label">Active Power</div></div>
      <div class="meter-reading"><div class="mr-val">${(s.reactive_power_kvar||0).toFixed(1)}</div><div class="mr-unit">kVAR</div><div class="mr-label">Reactive</div></div>
      <div class="meter-reading"><div class="mr-val">${(s.frequency_hz||0).toFixed(2)}</div><div class="mr-unit">Hz</div><div class="mr-label">Frequency</div></div>
      <div class="meter-reading"><div class="mr-val">${(s.voltage_a||0).toFixed(0)}</div><div class="mr-unit">V</div><div class="mr-label">Phase A</div></div>
      <div class="meter-reading"><div class="mr-val">${(s.voltage_b||0).toFixed(0)}</div><div class="mr-unit">V</div><div class="mr-label">Phase B</div></div>
      <div class="meter-reading"><div class="mr-val">${(s.voltage_c||0).toFixed(0)}</div><div class="mr-unit">V</div><div class="mr-label">Phase C</div></div>
    </div>
    <div class="sub-protections">
      <div class="prot-item"><div class="prot-dot ${breakerOk ? 'ok' : 'alarm'}"></div>Breaker: ${esc(s.breaker_status||'unknown')}</div>
      <div class="prot-item"><div class="prot-dot ${tripOk ? 'ok' : 'alarm'}"></div>Trip: ${esc(s.trip_status||'unknown')}</div>
      <div class="prot-item"><div class="prot-dot ${earthOk ? 'ok' : 'alarm'}"></div>Earth Fault: ${esc(s.earth_fault||'unknown')}</div>
    </div>
  </div>`;
}

function renderUtilGrid() {
  const grid = document.getElementById('bms-util-grid');
  const utils = (bmsData && bmsData.utility_meters) || [];
  if (!utils.length) { grid.innerHTML = '<div style="padding:20px;text-align:center;color:var(--fg3)">No utility meters connected</div>'; return; }
  grid.innerHTML = utils.map(u => {
    const type = u.meter_type || 'water';
    const icon = type === 'water' ? '&#9748;' : type === 'gas' ? '&#9832;' : '&#9832;';
    let readings = '';
    if (type === 'water' || type === 'gas') {
      readings = `
        <div class="meter-reading"><div class="mr-val">${(u.volume_total||0).toFixed(1)}</div><div class="mr-unit">m&sup3;</div><div class="mr-label">Total Volume</div></div>
        <div class="meter-reading"><div class="mr-val">${(u.volume_flow||0).toFixed(2)}</div><div class="mr-unit">${type==='water'?'L/min':'m&sup3;/h'}</div><div class="mr-label">Flow Rate</div></div>`;
    } else {
      readings = `
        <div class="meter-reading"><div class="mr-val">${(u.energy_total||0).toFixed(0)}</div><div class="mr-unit">kWh</div><div class="mr-label">Energy</div></div>
        <div class="meter-reading"><div class="mr-val">${(u.power||0).toFixed(1)}</div><div class="mr-unit">kW</div><div class="mr-label">Power</div></div>
        <div class="meter-reading"><div class="mr-val">${(u.volume_flow||0).toFixed(2)}</div><div class="mr-unit">m&sup3;/h</div><div class="mr-label">Flow Rate</div></div>`;
    }
    return `<div class="util-card">
      <div class="util-header">
        <div class="util-name">${icon} ${esc(u.label)}</div>
        <span class="util-type ${type}">${type}</span>
      </div>
      <div class="meter-readings${type==='heat'?' three-col':''}">
        ${readings}
      </div>
    </div>`;
  }).join('');
}

// ─── Module Registration ─────────────────────────────────────────────────────
SurdsModules.register({
  id: "bms_ingress",

  pages: [{
    pageId:   "meters",
    title:    "Power & Meters",
    subtitle: "BMS electrical metering, substation, and utility meters"
  }],

  navItems: [{
    section: "Energy & BMS",
    pageId:  "meters",
    icon:    "&#9876;",
    label:   "Power Meters",
    order:   20
  }],

  css: `
/* BMS Meters page */
.meter-card{background:var(--bg-card2);border:1px solid var(--border);border-radius:var(--radius-sm);padding:14px;position:relative;transition:all .2s}
.meter-card:hover{border-color:var(--accent);box-shadow:0 0 12px var(--accent-glow)}
.meter-card .meter-header{display:flex;justify-content:space-between;align-items:center;margin-bottom:10px}
.meter-card .meter-name{font-weight:600;font-size:13px}
.meter-card .meter-model{font-size:10px;color:var(--fg3);font-family:monospace}
.meter-card .meter-proto{font-size:9px;padding:2px 6px;border-radius:3px;background:var(--accent);color:#fff;text-transform:uppercase;font-weight:600}
.meter-readings{display:grid;grid-template-columns:1fr 1fr;gap:8px}
.meter-readings.three-col{grid-template-columns:1fr 1fr 1fr}
.meter-reading{text-align:center;padding:6px;background:var(--bg-input);border-radius:var(--radius-sm)}
.meter-reading .mr-val{font-size:16px;font-weight:700;font-variant-numeric:tabular-nums;color:var(--fg)}
.meter-reading .mr-label{font-size:9px;color:var(--fg3);text-transform:uppercase;margin-top:2px}
.meter-reading .mr-unit{font-size:10px;color:var(--fg3)}
.sub-panel{background:var(--bg-card2);border:1px solid var(--border);border-radius:var(--radius-sm);padding:16px}
.sub-panel .sub-title{font-weight:700;font-size:15px;margin-bottom:12px;display:flex;align-items:center;gap:8px}
.sub-panel .sub-status{display:inline-block;width:8px;height:8px;border-radius:50%}
.sub-panel .sub-status.online{background:var(--green)} .sub-panel .sub-status.offline{background:var(--red)} .sub-panel .sub-status.warning{background:var(--orange)}
.sub-panel .sub-readings{display:grid;grid-template-columns:repeat(3,1fr);gap:10px;margin-bottom:12px}
.sub-panel .sub-protections{display:flex;gap:12px;flex-wrap:wrap}
.sub-panel .prot-item{display:flex;align-items:center;gap:6px;font-size:12px;padding:6px 10px;background:var(--bg-input);border-radius:var(--radius-sm)}
.sub-panel .prot-dot{width:8px;height:8px;border-radius:50%}
.sub-panel .prot-dot.ok{background:var(--green)} .sub-panel .prot-dot.alarm{background:var(--red);animation:pulse-border 1s infinite}
.util-card{background:var(--bg-card2);border:1px solid var(--border);border-radius:var(--radius-sm);padding:14px}
.util-card .util-header{display:flex;justify-content:space-between;align-items:center;margin-bottom:10px}
.util-card .util-name{font-weight:600;font-size:13px}
.util-card .util-type{font-size:10px;padding:2px 8px;border-radius:3px;font-weight:600}
.util-card .util-type.water{background:rgba(59,130,246,.15);color:#60a5fa}
.util-card .util-type.gas{background:rgba(245,158,11,.15);color:#f59e0b}
.util-card .util-type.heat{background:rgba(239,68,68,.15);color:#ef4444}
`,

  html: `
  <div class="page" id="page-meters">
    <div class="metric-row">
      <div class="metric-card"><div class="label">Power Meters</div><div class="value" id="bms-meter-count">0</div><div class="sub info">Modbus TCP</div><div class="card-icon energy">&#9889;</div></div>
      <div class="metric-card"><div class="label">Total Power</div><div class="value" id="bms-total-power">--</div><div class="sub info">kW active</div><div class="card-icon temp">&#9876;</div></div>
      <div class="metric-card"><div class="label">Substation</div><div class="value" id="bms-sub-status">--</div><div class="sub" id="bms-sub-detail">IEC 61850</div><div class="card-icon co2">&#9211;</div></div>
      <div class="metric-card"><div class="label">Utility Meters</div><div class="value" id="bms-util-count">0</div><div class="sub info">M-Bus</div><div class="card-icon humid">&#9748;</div></div>
    </div>
    <div class="card-grid-2">
      <div class="card">
        <div class="card-header"><span class="card-title">Electrical Power Meters</span><span class="card-badge live">LIVE</span></div>
        <div id="bms-power-grid" style="display:grid;grid-template-columns:repeat(auto-fill,minmax(300px,1fr));gap:10px"></div>
      </div>
      <div class="card">
        <div class="card-header"><span class="card-title">HT Substation</span><span class="card-badge" id="bms-sub-badge">IEC 61850</span></div>
        <div id="bms-sub-grid"></div>
      </div>
    </div>
    <div class="card">
      <div class="card-header"><span class="card-title">Utility Meters</span><span class="card-badge">M-Bus</span></div>
      <div id="bms-util-grid" style="display:grid;grid-template-columns:repeat(auto-fill,minmax(280px,1fr));gap:10px"></div>
    </div>
  </div>
`,

  onSwitch() {
    pollMeters();
  },

  onPoll() {
    if (currentPage === 'meters') pollMeters();
  }
});
