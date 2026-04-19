// gui_hvac.js — Energy Overview module (extracted from hvac.html)
(function () {

let enDistChart = null, enFloorChart = null;

async function pollEnergyPage() {
  // Gather data from existing sources
  const acUnits = entsBySchema('ac_unit');
  const dampers = entsBySchema('damper');
  const rooms = entsBySchema('room');
  const airHandlers = entsBySchema('air_handler');
  const racks = dcRacks || [];

  // Calculate power metrics
  const hvacPower = acUnits.reduce((s,u) => s + prop(u, 'power_draw_kw', 0), 0);
  const lightPower = (anData && anData.light_power_w || 0) / 1000;
  const dcPower = racks.reduce((s,r) => s + (r.power_draw_w || 0), 0) / 1000;
  const totalPower = hvacPower + lightPower + dcPower;

  // BMS meter total
  let bmsTotalPower = 0;
  if (bmsData && bmsData.power_meters) {
    bmsTotalPower = bmsData.power_meters.reduce((s,m) => s + (m.active_power_total || 0), 0);
  }
  const displayTotal = bmsTotalPower > 0 ? bmsTotalPower : totalPower;

  // PUE calculation (total facility / IT load)
  const itLoad = dcPower > 0 ? dcPower : displayTotal * 0.6; // estimate if no DC
  const pue = itLoad > 0 ? (displayTotal / itLoad) : 1.0;

  // Update metric cards
  document.getElementById('en-total-power').textContent = displayTotal.toFixed(1) + ' kW';
  document.getElementById('en-power-sub').textContent = `HVAC: ${hvacPower.toFixed(1)} | IT: ${dcPower.toFixed(1)} | Light: ${lightPower.toFixed(1)} kW`;
  document.getElementById('en-pue').textContent = pue.toFixed(2);
  const pueEl = document.getElementById('en-pue-sub');
  pueEl.textContent = pue <= 1.4 ? 'Excellent' : pue <= 1.7 ? 'Good' : pue <= 2.0 ? 'Average' : 'Needs improvement';
  pueEl.className = 'sub ' + (pue <= 1.4 ? 'good' : pue <= 2.0 ? 'info' : 'warn');
  document.getElementById('en-cooling').textContent = hvacPower.toFixed(1) + ' kW';
  document.getElementById('en-cooling-sub').textContent = `${acUnits.length} AC units, ${dampers.length} dampers`;

  // Energy today estimate
  const totalEnergy = bmsData && bmsData.power_meters ? bmsData.power_meters.reduce((s,m) => s + (m.energy_delivered_kwh || 0), 0) : 0;
  document.getElementById('en-energy-today').textContent = totalEnergy > 0 ? (totalEnergy/1000).toFixed(1) + ' MWh' : (displayTotal * 8).toFixed(0) + ' kWh';

  // HVAC Units grid — AC units + air handlers
  renderHVACUnitsGrid(acUnits, airHandlers, dampers);

  // Energy distribution chart
  renderEnergyDistChart(hvacPower, dcPower, lightPower);

  // Floor power chart
  renderFloorPowerChart();

  // Efficiency metrics
  renderEfficiencyGrid(acUnits, rooms, pue);
}

function renderHVACUnitsGrid(acUnits, airHandlers, dampers) {
  const grid = document.getElementById('en-hvac-grid');
  let html = '';

  // AC Units as PAHU-like cards
  acUnits.forEach((u, i) => {
    const mode = propStr(u, 'mode', 'off');
    const power = prop(u, 'power_draw_kw', 0);
    const capacity = prop(u, 'cooling_capacity_kw', 10);
    const status = propStr(u, 'status', 'unknown');
    const isOn = mode !== 'off' && status === 'online';
    const loadPct = capacity > 0 ? Math.min(100, (power / capacity) * 100) : 0;
    const room = state.entities[u.parent_id];
    const roomLabel = room ? propStr(room, 'label', u.parent_id) : u.parent_id;
    const barCol = loadPct > 80 ? 'var(--orange)' : loadPct > 50 ? 'var(--cyan)' : 'var(--accent)';
    const modeIcon = mode === 'cool' ? '&#10052;' : mode === 'heat' ? '&#9832;' : mode === 'fan' ? '&#127744;' : '&#9711;';
    const modeColor = mode === 'cool' ? 'var(--blue)' : mode === 'heat' ? 'var(--red)' : mode === 'fan' ? 'var(--cyan)' : 'var(--fg3)';

    html += `<div class="card" style="padding:14px;border-left:3px solid ${isOn ? 'var(--accent)' : 'var(--border)'}">
      <div style="display:flex;align-items:center;justify-content:space-between;margin-bottom:8px">
        <div style="display:flex;align-items:center;gap:8px">
          <span style="font-size:18px;color:${modeColor}">${modeIcon}</span>
          <div>
            <div style="font-size:13px;font-weight:600">${propStr(u, 'label', 'AC Unit ' + (i+1))}</div>
            <div style="font-size:10px;color:var(--fg3)">${roomLabel}</div>
          </div>
        </div>
        <span style="font-size:10px;padding:2px 8px;border-radius:10px;font-weight:600;background:${isOn ? 'rgba(34,211,167,.15)' : 'rgba(100,116,139,.15)'};color:${isOn ? 'var(--accent)' : 'var(--fg3)'}">${isOn ? mode.toUpperCase() : 'OFF'}</span>
      </div>
      <div style="display:grid;grid-template-columns:1fr 1fr 1fr;gap:6px;margin-bottom:8px">
        <div style="text-align:center;padding:6px;background:var(--bg-input);border-radius:var(--radius-sm)"><div style="font-size:16px;font-weight:700">${power.toFixed(1)}</div><div style="font-size:9px;color:var(--fg3)">kW</div></div>
        <div style="text-align:center;padding:6px;background:var(--bg-input);border-radius:var(--radius-sm)"><div style="font-size:16px;font-weight:700">${loadPct.toFixed(0)}%</div><div style="font-size:9px;color:var(--fg3)">LOAD</div></div>
        <div style="text-align:center;padding:6px;background:var(--bg-input);border-radius:var(--radius-sm)"><div style="font-size:16px;font-weight:700">${capacity.toFixed(0)}</div><div style="font-size:9px;color:var(--fg3)">kW cap</div></div>
      </div>
      <div style="height:3px;border-radius:2px;background:var(--bg-input);overflow:hidden"><div style="height:100%;width:${loadPct}%;background:${barCol};border-radius:2px;transition:width .3s"></div></div>
    </div>`;
  });

  // Air handlers
  airHandlers.forEach(ah => {
    const filter = propStr(ah, 'filter_status', 'clean');
    const filterOk = filter === 'clean';
    html += `<div class="card" style="padding:14px;border-left:3px solid ${filterOk ? 'var(--accent)' : 'var(--orange)'}">
      <div style="display:flex;align-items:center;gap:8px;margin-bottom:8px">
        <span style="font-size:18px">&#127744;</span>
        <div>
          <div style="font-size:13px;font-weight:600">${propStr(ah, 'label', 'Air Handler')}</div>
          <div style="font-size:10px;color:var(--fg3)">Air Handling Unit</div>
        </div>
      </div>
      <div style="display:flex;gap:8px">
        <div style="flex:1;padding:6px;background:var(--bg-input);border-radius:var(--radius-sm);font-size:11px"><span style="color:var(--fg3)">Supply:</span> <b>${prop(ah,'supply_temp_c',0).toFixed(1)}°C</b></div>
        <div style="flex:1;padding:6px;background:var(--bg-input);border-radius:var(--radius-sm);font-size:11px"><span style="color:var(--fg3)">Filter:</span> <b style="color:${filterOk?'var(--green)':'var(--orange)'}">${filter}</b></div>
      </div>
    </div>`;
  });

  // Dampers summary card
  if (dampers.length > 0) {
    const avgPos = dampers.reduce((s,d) => s + prop(d, 'position_pct', 50), 0) / dampers.length;
    html += `<div class="card" style="padding:14px;border-left:3px solid var(--cyan)">
      <div style="display:flex;align-items:center;gap:8px;margin-bottom:8px">
        <span style="font-size:18px">&#9649;</span>
        <div>
          <div style="font-size:13px;font-weight:600">VAV Dampers</div>
          <div style="font-size:10px;color:var(--fg3)">${dampers.length} units</div>
        </div>
      </div>
      <div style="font-size:24px;font-weight:700;margin-bottom:4px">${avgPos.toFixed(0)}%<span style="font-size:12px;font-weight:400;color:var(--fg3);margin-left:4px">avg position</span></div>
      <div style="height:3px;border-radius:2px;background:var(--bg-input);overflow:hidden"><div style="height:100%;width:${avgPos}%;background:var(--cyan);border-radius:2px"></div></div>
    </div>`;
  }

  grid.innerHTML = html || '<div style="padding:20px;text-align:center;color:var(--fg3)">No HVAC units found</div>';
}

function renderEnergyDistChart(hvac, dc, light) {
  const ctx = document.getElementById('en-dist-chart');
  if (!ctx) return;
  const data = [hvac, dc, light, Math.max(0.1, (hvac+dc+light)*0.05)];
  const labels = ['HVAC', 'IT/Datacenter', 'Lighting', 'Other'];
  const colors = ['rgba(59,130,246,.7)', 'rgba(167,139,250,.7)', 'rgba(245,158,11,.7)', 'rgba(100,116,139,.5)'];

  if (enDistChart) { enDistChart.data.datasets[0].data = data; enDistChart.update('none'); return; }
  enDistChart = new Chart(ctx, {type:'doughnut', data:{labels, datasets:[{data, backgroundColor:colors, borderWidth:0, borderRadius:4}]}, options:{responsive:true, maintainAspectRatio:false, cutout:'65%', plugins:{legend:{position:'bottom', labels:{color:cssVar('--fg2'), font:{size:11}, padding:12}}}}});
}

function renderFloorPowerChart() {
  const ctx = document.getElementById('en-floor-chart');
  if (!ctx) return;
  if (!dashboard || !dashboard.floors) return;
  const labels = dashboard.floors.map(f => f.label || f.id);
  const hvacData = dashboard.floors.map(f => (f.avg_temp_c || 22) * 2.5);
  const lightData = dashboard.floors.map(f => (f.lights_on || 0) * 0.06);

  if (enFloorChart) { enFloorChart.data.datasets[0].data = hvacData; enFloorChart.data.datasets[1].data = lightData; enFloorChart.update('none'); return; }
  enFloorChart = new Chart(ctx, {type:'bar', data:{labels, datasets:[
    {label:'HVAC kW', data:hvacData, backgroundColor:'rgba(59,130,246,.5)', borderRadius:4, barPercentage:.4},
    {label:'Lighting kW', data:lightData, backgroundColor:'rgba(245,158,11,.5)', borderRadius:4, barPercentage:.4}
  ]}, options:{responsive:true, maintainAspectRatio:false, plugins:{legend:{labels:{color:cssVar('--fg2'), font:{size:11}}}}, scales:{x:{stacked:true, ticks:{color:cssVar('--fg3')}, grid:{display:false}}, y:{stacked:true, ticks:{color:cssVar('--fg3')}, grid:{color:cssVar('--border')}}}}});
}

function renderEfficiencyGrid(acUnits, rooms, pue) {
  const grid = document.getElementById('en-efficiency-grid');
  const avgTemp = rooms.length ? rooms.reduce((s,r) => s + prop(r,'current_temp_c',22), 0) / rooms.length : 22;
  const avgTarget = rooms.length ? rooms.reduce((s,r) => s + prop(r,'target_temp_c',22), 0) / rooms.length : 22;
  const deviation = Math.abs(avgTemp - avgTarget);
  const avgComfort = rooms.length ? rooms.reduce((s,r) => s + prop(r,'comfort_score',50), 0) / rooms.length : 50;
  const onCount = acUnits.filter(u => propStr(u,'mode','off') !== 'off').length;
  const coolingMargin = ((1 - (onCount / Math.max(1, acUnits.length))) * 100);

  const metrics = [
    {label: 'PUE', value: pue.toFixed(2), sub: pue <= 1.4 ? 'Excellent' : pue <= 1.7 ? 'Good' : 'Average', color: pue <= 1.4 ? 'var(--green)' : pue <= 2.0 ? 'var(--cyan)' : 'var(--orange)', pct: Math.max(0, 100 - (pue - 1) * 100)},
    {label: 'Temp Deviation', value: deviation.toFixed(1) + '°C', sub: deviation < 1 ? 'On target' : deviation < 3 ? 'Minor drift' : 'Needs attention', color: deviation < 1 ? 'var(--green)' : deviation < 3 ? 'var(--orange)' : 'var(--red)', pct: Math.max(0, 100 - deviation * 20)},
    {label: 'Avg Comfort', value: avgComfort.toFixed(0) + '%', sub: avgComfort >= 70 ? 'Comfortable' : 'Below target', color: avgComfort >= 70 ? 'var(--green)' : 'var(--orange)', pct: avgComfort},
    {label: 'Cooling Margin', value: coolingMargin.toFixed(0) + '%', sub: `${onCount}/${acUnits.length} units active`, color: coolingMargin > 30 ? 'var(--green)' : coolingMargin > 10 ? 'var(--orange)' : 'var(--red)', pct: coolingMargin},
    {label: 'Energy Stability', value: deviation < 2 ? 'Stable' : 'Fluctuating', sub: 'Based on temp variance', color: deviation < 2 ? 'var(--green)' : 'var(--orange)', pct: deviation < 2 ? 85 : 50}
  ];

  grid.innerHTML = metrics.map(m => `<div style="padding:12px;background:var(--bg-card2);border-radius:var(--radius-sm);border:1px solid var(--border)">
    <div style="font-size:10px;color:var(--fg3);text-transform:uppercase;letter-spacing:.5px;margin-bottom:6px">${m.label}</div>
    <div style="font-size:20px;font-weight:700;color:${m.color};margin-bottom:2px">${m.value}</div>
    <div style="font-size:10px;color:var(--fg3);margin-bottom:6px">${m.sub}</div>
    <div style="height:3px;border-radius:2px;background:var(--bg-input);overflow:hidden"><div style="height:100%;width:${m.pct}%;background:${m.color};border-radius:2px;transition:width .3s"></div></div>
  </div>`).join('');
}

// Expose globally
window.pollEnergyPage = pollEnergyPage;

SurdsModules.register({
  id: "hvac",
  pages: [{
    pageId: "energy",
    title: "Energy Overview",
    subtitle: "Power usage, cooling efficiency, and HVAC unit status"
  }],
  navItems: [{
    section: "Energy & BMS",
    pageId: "energy",
    icon: "&#9889;",
    label: "Energy Overview",
    order: 10
  }],
  html: `
    <div class="metric-row">
      <div class="metric-card"><div class="label">Total Power</div><div class="value" id="en-total-power">--</div><div class="sub info" id="en-power-sub">IT + HVAC + Lighting</div><div class="card-icon energy">&#9889;</div></div>
      <div class="metric-card"><div class="label">PUE</div><div class="value" id="en-pue">--</div><div class="sub" id="en-pue-sub">Power Usage Effectiveness</div><div class="card-icon" style="background:rgba(34,211,167,.15);color:var(--accent)">&#9883;</div></div>
      <div class="metric-card"><div class="label">Cooling Load</div><div class="value" id="en-cooling">--</div><div class="sub info" id="en-cooling-sub">HVAC power draw</div><div class="card-icon" style="background:rgba(59,130,246,.15);color:var(--blue)">&#10052;</div></div>
      <div class="metric-card"><div class="label">Energy Today</div><div class="value" id="en-energy-today">--</div><div class="sub info">Cumulative kWh</div><div class="card-icon" style="background:rgba(167,139,250,.15);color:var(--purple)">&#9211;</div></div>
    </div>

    <!-- HVAC Units Grid -->
    <div class="card" style="margin-bottom:16px">
      <div class="card-header"><span class="card-title">HVAC Units &amp; Cooling</span><span class="card-badge live">LIVE</span></div>
      <div id="en-hvac-grid" style="display:grid;grid-template-columns:repeat(auto-fill,minmax(280px,1fr));gap:12px"></div>
    </div>

    <div class="card-grid-2">
      <!-- Energy Distribution -->
      <div class="card">
        <div class="card-header"><span class="card-title">Energy Distribution</span></div>
        <div id="en-distribution" style="min-height:200px">
          <canvas id="en-dist-chart" style="width:100%;height:200px"></canvas>
        </div>
      </div>
      <!-- Power by Zone -->
      <div class="card">
        <div class="card-header"><span class="card-title">Power by Floor</span></div>
        <div id="en-floor-power" style="min-height:200px">
          <canvas id="en-floor-chart" style="width:100%;height:200px"></canvas>
        </div>
      </div>
    </div>

    <!-- Efficiency Metrics -->
    <div class="card" style="margin-top:16px">
      <div class="card-header"><span class="card-title">System Efficiency</span></div>
      <div id="en-efficiency-grid" style="display:grid;grid-template-columns:repeat(auto-fill,minmax(200px,1fr));gap:12px"></div>
    </div>
  `,
  css: "",
  onSwitch: function () { pollEnergyPage(); },
  onPoll: function () { if (currentPage === 'energy') pollEnergyPage(); },
  init: null
});

})();
