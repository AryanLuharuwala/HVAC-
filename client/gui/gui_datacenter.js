// ═══════════════════════════════════════════════════════════════════════════════
//  DATACENTER MONITORING — modular page
// ═══════════════════════════════════════════════════════════════════════════════
let dcRacks = [], dcSshLog = [];

async function pollDatacenter() {
  try {
    const [racks, sshLog] = await Promise.all([
      fetch(API + '/datacenter/racks').then(r => r.json()),
      fetch(API + '/ssh/log').then(r => r.json())
    ]);
    dcRacks = racks;
    dcSshLog = sshLog;
    renderDcMetrics();
    renderRackGrid();
    renderSshLog();
    renderNodeGrid();
  } catch(e) { console.error('DC poll error:', e); }
}

function rackTempColor(temp, alert, critical) {
  if (temp >= critical) return 'hot';
  if (temp >= alert) return 'warm';
  if (temp >= alert - 5) return 'moderate';
  return 'cool';
}

function renderDcMetrics() {
  if (!dcRacks.length) return;
  document.getElementById('dc-rack-count').textContent = dcRacks.length;
  const avgTemp = dcRacks.reduce((s,r) => s + r.exhaust_temp_c, 0) / dcRacks.length;
  document.getElementById('dc-avg-temp').textContent = avgTemp.toFixed(1) + '°C';
  const hotCount = dcRacks.filter(r => r.exhaust_temp_c > r.alert_temp_c).length;
  const tempEl = document.getElementById('dc-temp-status');
  tempEl.textContent = hotCount > 0 ? hotCount + ' racks above alert threshold' : 'All racks normal';
  tempEl.className = 'sub ' + (hotCount > 0 ? 'warn' : 'good');
  const totalPower = dcRacks.reduce((s,r) => s + r.power_draw_w, 0);
  document.getElementById('dc-total-power').textContent = (totalPower / 1000).toFixed(1) + ' kW';
  const maxPower = dcRacks.reduce((s,r) => s + r.max_power_w, 0);
  document.getElementById('dc-power-sub').textContent = ((totalPower/maxPower)*100).toFixed(0) + '% of capacity';
  const avgLoad = dcRacks.reduce((s,r) => s + r.cpu_load_pct, 0) / dcRacks.length;
  document.getElementById('dc-avg-load').textContent = avgLoad.toFixed(0) + '%';
  const loadEl = document.getElementById('dc-load-status');
  loadEl.textContent = avgLoad > 80 ? 'High utilization' : avgLoad > 50 ? 'Moderate' : 'Low';
  loadEl.className = 'sub ' + (avgLoad > 80 ? 'warn' : 'good');
}

function renderRackGrid() {
  const grid = document.getElementById('dc-rack-grid');
  grid.innerHTML = dcRacks.map(r => {
    const tc = rackTempColor(r.exhaust_temp_c, r.alert_temp_c, r.critical_temp_c);
    const cls = tc === 'hot' ? 'critical' : tc === 'warm' ? 'alert' : '';
    const loadPct = Math.min(100, r.cpu_load_pct);
    const barColor = loadPct > 80 ? 'var(--red)' : loadPct > 50 ? 'var(--orange)' : 'var(--accent)';
    // Gradient temperature visualization — calmer colors
    const tempPct = Math.min(100, Math.max(0, ((r.exhaust_temp_c - 20) / 30) * 100));
    const tempBarColor = tc === 'hot' ? 'var(--red)' : tc === 'warm' ? 'var(--orange)' : tc === 'moderate' ? 'var(--cyan)' : 'var(--accent)';
    return `<div class="rack-card ${cls}" onclick="expandRack('${r.id}')">
      <div class="rack-status ${r.status === 'throttled' ? 'throttled' : tc === 'warm' ? 'alert' : ''}"></div>
      <div class="rack-label">${esc(r.label)}</div>
      <div style="display:flex;align-items:baseline;gap:6px">
        <div class="rack-temp ${tc}">${r.exhaust_temp_c.toFixed(1)}°C</div>
        <span style="font-size:10px;color:var(--fg3)">exhaust</span>
      </div>
      <div class="rack-bar"><div class="rack-bar-fill" style="width:${tempPct}%;background:${tempBarColor}"></div></div>
      <div class="rack-meta">
        <span>CPU ${loadPct.toFixed(0)}%</span>
        <span>${(r.power_draw_w/1000).toFixed(1)} kW</span>
        <span>Fan ${r.fan_speed_pct.toFixed(0)}%</span>
      </div>
    </div>`;
  }).join('');
}

function renderSshLog() {
  const el = document.getElementById('dc-ssh-log');
  document.getElementById('dc-ssh-count').textContent = dcSshLog.length + ' executions';
  if (!dcSshLog.length) {
    el.innerHTML = '<div style="padding:20px;text-align:center;color:var(--fg3)">No SSH commands executed yet</div>';
    return;
  }
  el.innerHTML = dcSshLog.slice().reverse().slice(0, 50).map(s => {
    const iconCls = s.exit_code === 0 ? 'ok' : s.exit_code === -1 ? 'pending' : 'fail';
    return `<div class="ssh-entry">
      <div class="ssh-icon ${iconCls}"></div>
      <div style="flex:1;min-width:0">
        <div><span class="ssh-host">${esc(s.user)}@${esc(s.host)}</span></div>
        <div class="ssh-cmd">${esc(s.command)}</div>
        ${s.output ? '<div style="font-size:10px;color:var(--fg3);margin-top:2px;font-family:monospace">' + esc(s.output.substring(0,200)) + '</div>' : ''}
      </div>
      <div class="ssh-time">${timeSince(s.ts)}</div>
    </div>`;
  }).join('');
}

function renderNodeGrid() {
  const grid = document.getElementById('dc-nodes-grid');
  const allNodes = dcRacks.flatMap(r => r.nodes || []);
  grid.innerHTML = allNodes.map(n => {
    const tempColor = n.cpu_temp_c > 80 ? 'var(--red)' : n.cpu_temp_c > 60 ? 'var(--orange)' : 'var(--accent)';
    return `<div class="node-card">
      <div class="node-header">
        <span class="node-name">${esc(n.label)}</span>
        <span class="node-ip">${esc(n.ip_address)}</span>
      </div>
      <div class="node-stats">
        <div class="node-stat"><div class="ns-val" style="color:${tempColor}">${n.cpu_temp_c.toFixed(0)}°</div><div class="ns-label">CPU Temp</div></div>
        <div class="node-stat"><div class="ns-val">${n.load_pct.toFixed(0)}%</div><div class="ns-label">Load</div></div>
        <div class="node-stat"><div class="ns-val">${n.memory_used_pct.toFixed(0)}%</div><div class="ns-label">Memory</div></div>
      </div>
    </div>`;
  }).join('');
}

function expandRack(id) {
  // Could open detail panel — for now just highlight
  const r = dcRacks.find(r => r.id === id);
  if (!r) return;
  alert(`${r.label}\nInlet: ${r.inlet_temp_c.toFixed(1)}°C\nExhaust: ${r.exhaust_temp_c.toFixed(1)}°C\nPower: ${(r.power_draw_w/1000).toFixed(1)} kW\nSSH: ${r.ssh_host}\nStatus: ${r.status}`);
}

SurdsModules.register({
  id: "datacenter",
  pages: [
    { pageId: "datacenter", title: "Datacenter Monitoring", subtitle: "Server rack temperatures, CPU load, and SSH automation" }
  ],
  navItems: [
    { section: "Infrastructure", pageId: "datacenter", icon: "&#9707;", label: "Rack Monitor", order: 10 }
  ],
  html: `
  <div class="page" id="page-datacenter">
    <div class="metric-row">
      <div class="metric-card"><div class="label">Total Racks</div><div class="value" id="dc-rack-count">0</div><div class="sub info">Server racks monitored</div><div class="card-icon co2">&#9707;</div></div>
      <div class="metric-card"><div class="label">Avg Exhaust Temp</div><div class="value" id="dc-avg-temp">--</div><div class="sub" id="dc-temp-status">--</div><div class="card-icon temp">&#127777;</div></div>
      <div class="metric-card"><div class="label">Total Power</div><div class="value" id="dc-total-power">--</div><div class="sub info" id="dc-power-sub">--</div><div class="card-icon energy">&#9889;</div></div>
      <div class="metric-card"><div class="label">Avg CPU Load</div><div class="value" id="dc-avg-load">--</div><div class="sub" id="dc-load-status">--</div><div class="card-icon humid">&#9881;</div></div>
    </div>
    <div class="card-grid-2">
      <div class="card">
        <div class="card-header"><span class="card-title">Rack Temperature Map</span><span class="card-badge live">LIVE</span></div>
        <div id="dc-rack-grid" style="display:grid;grid-template-columns:repeat(4,1fr);gap:10px"></div>
      </div>
      <div class="card">
        <div class="card-header"><span class="card-title">SSH Execution Log</span><span class="card-badge" id="dc-ssh-count">0 executions</span></div>
        <div id="dc-ssh-log" style="max-height:400px;overflow-y:auto"></div>
      </div>
    </div>
    <div class="card">
      <div class="card-header"><span class="card-title">CPU Nodes</span></div>
      <div id="dc-nodes-grid" style="display:grid;grid-template-columns:repeat(auto-fill,minmax(280px,1fr));gap:10px"></div>
    </div>
  </div>
  `,
  css: `/* Datacenter rack cards */
.rack-card{background:var(--bg-card2);border:1px solid var(--border);border-radius:var(--radius-sm);padding:12px;position:relative;transition:all .2s;cursor:pointer}
.rack-card:hover{border-color:var(--accent);box-shadow:0 0 12px var(--accent-glow)}
.rack-card.alert{border-color:var(--orange);box-shadow:0 0 8px rgba(245,158,11,.2)}
.rack-card.critical{border-color:var(--red);box-shadow:0 0 6px rgba(239,68,68,.12)}
@keyframes pulse-border{0%,100%{border-color:var(--red)}50%{border-color:rgba(239,68,68,.3)}}
.rack-label{font-size:12px;font-weight:600;margin-bottom:6px}
.rack-temp{font-size:24px;font-weight:700;font-variant-numeric:tabular-nums}
.rack-temp.cool{color:var(--accent)} .rack-temp.moderate{color:var(--cyan)} .rack-temp.warm{color:var(--orange)} .rack-temp.hot{color:var(--red)}
.rack-bar{height:4px;border-radius:2px;background:var(--bg-input);margin:6px 0;overflow:hidden}
.rack-bar-fill{height:100%;border-radius:2px;transition:width .3s}
.rack-meta{display:flex;justify-content:space-between;font-size:10px;color:var(--fg3)}
.rack-status{position:absolute;top:8px;right:8px;width:8px;height:8px;border-radius:50%;background:var(--green)}
.rack-status.throttled{background:var(--red)}
.rack-status.alert{background:var(--orange)}
.node-card{background:var(--bg-card2);border:1px solid var(--border);border-radius:var(--radius-sm);padding:10px;font-size:12px}
.node-header{display:flex;justify-content:space-between;align-items:center;margin-bottom:6px}
.node-name{font-weight:600;font-size:11px}
.node-ip{font-size:10px;color:var(--fg3);font-family:monospace}
.node-stats{display:grid;grid-template-columns:1fr 1fr 1fr;gap:6px}
.node-stat{text-align:center}
.node-stat .ns-val{font-size:14px;font-weight:700;font-variant-numeric:tabular-nums}
.node-stat .ns-label{font-size:9px;color:var(--fg3);text-transform:uppercase}
.ssh-entry{display:flex;gap:8px;padding:8px 10px;border-bottom:1px solid var(--border);font-size:11px;align-items:flex-start}
.ssh-entry:last-child{border-bottom:none}
.ssh-icon{width:6px;height:6px;border-radius:50%;margin-top:5px;flex-shrink:0}
.ssh-icon.ok{background:var(--green)} .ssh-icon.fail{background:var(--red)} .ssh-icon.pending{background:var(--orange)}
.ssh-host{font-family:monospace;color:var(--accent);font-weight:600}
.ssh-cmd{font-family:monospace;color:var(--fg2);word-break:break-all}
.ssh-time{font-size:10px;color:var(--fg3);white-space:nowrap}`,
  onSwitch: function() {
    pollDatacenter();
  },
  onPoll: function() {
    if (currentPage === 'datacenter') pollDatacenter();
  }
});
