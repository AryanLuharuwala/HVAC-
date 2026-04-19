// ═══════════════════════════════════════════════════════════════════════════════
//  ML MODELS PAGE
// ═══════════════════════════════════════════════════════════════════════════════
let mlModelsData = [];

async function pollMLModelsPage() {
  try {
    const res = await fetch('/ml/models');
    mlModelsData = await res.json();
  } catch(e) { mlModelsData = []; }
  renderMLModelsPage();
}

function renderMLModelsPage() {
  const total = mlModelsData.length;
  const active = mlModelsData.filter(m => m.enabled).length;
  const inferences = mlModelsData.reduce((a,m) => a + (m.inference_count||0), 0);
  const latencies = mlModelsData.filter(m => m.last_latency_ms > 0).map(m => m.last_latency_ms);
  const avgLat = latencies.length > 0 ? (latencies.reduce((a,b)=>a+b,0)/latencies.length).toFixed(1) : '--';

  document.getElementById('ml-total').textContent = total;
  document.getElementById('ml-active').textContent = active;
  document.getElementById('ml-inferences').textContent = inferences;
  document.getElementById('ml-latency').textContent = avgLat;

  const grid = document.getElementById('ml-model-grid');
  grid.innerHTML = mlModelsData.map(m => `
    <div class="ml-card">
      <div class="ml-type ${m.model_type||''}">${m.model_type||'unknown'}</div>
      <div class="ml-name">${m.name||m.id}</div>
      <div class="ml-desc">${m.description||''}</div>
      <div class="ml-stats">
        <div class="ml-stat"><strong>${m.inference_count||0}</strong> inferences</div>
        <div class="ml-stat"><strong>${(m.last_latency_ms||0).toFixed(1)}</strong> ms last</div>
        <div class="ml-stat"><strong>${m.io?.trigger||'manual'}</strong> trigger</div>
        <div class="ml-stat"><strong>${m.io?.entity_schema||'any'}</strong> schema</div>
      </div>
      <div class="ml-endpoint">${m.endpoint||''}</div>
      <div style="margin-top:6px;font-size:.75rem;color:var(--text-dim)">
        Inputs: ${(m.io?.input_properties||[]).join(', ')} &rarr; Output: ${m.io?.output_property||'--'}
      </div>
      <div class="ml-actions">
        <button onclick="runMLInfer('${m.id}')">Run Inference</button>
        <button onclick="viewMLHistory('${m.id}')">History</button>
      </div>
    </div>
  `).join('');

  // Render history from all models combined, sorted by time
  const allHistory = [];
  mlModelsData.forEach(m => {
    (m.history||[]).forEach(h => allHistory.push({...h, model_name: m.name||m.id}));
  });
  allHistory.sort((a,b) => (b.timestamp||0) - (a.timestamp||0));
  const histList = document.getElementById('ml-history-list');
  if (allHistory.length === 0) {
    histList.innerHTML = '<p style="color:var(--text-dim);padding:20px;text-align:center;font-size:.85rem">No inference history yet</p>';
  } else {
    histList.innerHTML = allHistory.slice(0, 30).map(h => `
      <div class="ml-history-item">
        <span style="color:var(--cyan);min-width:100px;font-weight:500">${h.model_name}</span>
        <span style="color:var(--text-dim);min-width:100px">${h.entity_id||''}</span>
        <span style="color:var(--text);flex:1">${JSON.stringify(h.output||{}).substring(0,60)}</span>
        <span style="color:var(--text-dim);font-size:.7rem">${h.latency_ms?.toFixed(1)||'--'}ms</span>
        <span style="color:var(--text-dim);font-size:.7rem">${h.timestamp?new Date(h.timestamp).toLocaleTimeString():''}</span>
      </div>
    `).join('');
  }
}

async function runMLInfer(modelId) {
  // Pick first matching entity from state
  const model = mlModelsData.find(m => m.id === modelId);
  if (!model) return;
  const schema = model.io?.entity_schema || '';
  let entityId = '';
  if (schema && state.entities) {
    for (const [id, e] of Object.entries(state.entities)) {
      if (e.schema_id === schema) { entityId = id; break; }
    }
  }
  if (!entityId) { alert('No matching entity found for schema: '+schema); return; }
  try {
    await fetch(`/ml/models/${modelId}/infer/${entityId}`, {method:'POST'});
    await pollMLModelsPage();
  } catch(e) { console.error('ML inference failed:', e); }
}

async function viewMLHistory(modelId) {
  try {
    const res = await fetch(`/ml/models/${modelId}/history`);
    const data = await res.json();
    const histList = document.getElementById('ml-history-list');
    const model = mlModelsData.find(m => m.id === modelId);
    const name = model?.name || modelId;
    histList.innerHTML = '<div style="padding:6px 12px;font-weight:600;color:var(--cyan);border-bottom:1px solid var(--border);font-size:.85rem">History: '+name+'</div>' +
      (data.length === 0 ? '<p style="color:var(--text-dim);padding:20px;text-align:center;font-size:.85rem">No history</p>' :
      data.slice(-20).reverse().map(h => `
        <div class="ml-history-item">
          <span style="color:var(--text-dim);min-width:100px">${h.entity_id||''}</span>
          <span style="color:var(--text);flex:1">In: ${JSON.stringify(h.input||{}).substring(0,40)} &rarr; Out: ${JSON.stringify(h.output||{}).substring(0,40)}</span>
          <span style="color:var(--text-dim);font-size:.7rem">${h.latency_ms?.toFixed(1)||'--'}ms</span>
        </div>
      `).join(''));
  } catch(e) { console.error(e); }
}

SurdsModules.register({
  id: "ml",
  pages: [{
    pageId: "mlmodels",
    title: "ML Models",
    subtitle: "Anomaly detection, prediction, and forecasting models"
  }],
  navItems: [{
    section: "Intelligence",
    pageId: "mlmodels",
    icon: "&#9733;",
    label: "ML Models",
    order: 20
  }],
  html: `
  <div class="page" id="page-mlmodels">
    <div class="metric-row">
      <div class="metric-card"><div class="label">Models</div><div class="value" id="ml-total">0</div><div class="sub info">registered</div><div class="card-icon temp">&#9733;</div></div>
      <div class="metric-card"><div class="label">Active</div><div class="value" id="ml-active">0</div><div class="sub info">running inference</div><div class="card-icon co2">&#9654;</div></div>
      <div class="metric-card"><div class="label">Inferences</div><div class="value" id="ml-inferences">0</div><div class="sub info">total</div><div class="card-icon energy">&#9889;</div></div>
      <div class="metric-card"><div class="label">Avg Latency</div><div class="value" id="ml-latency">--</div><div class="sub info">ms</div><div class="card-icon humid">&#9201;</div></div>
    </div>
    <div class="card">
      <div class="card-header"><span class="card-title">ML Model Registry</span><span class="card-badge live">LIVE</span></div>
      <div id="ml-model-grid" style="display:grid;grid-template-columns:repeat(auto-fill,minmax(340px,1fr));gap:12px"></div>
    </div>
    <div class="card-grid-2">
      <div class="card">
        <div class="card-header"><span class="card-title">Inference History</span></div>
        <div id="ml-history-list" style="max-height:350px;overflow-y:auto"></div>
      </div>
      <div class="card">
        <div class="card-header"><span class="card-title">Model Performance</span></div>
        <canvas id="ml-perf-chart" height="250"></canvas>
      </div>
    </div>
  </div>
  `,
  css: `/* ── ML Models ── */
.ml-card{background:var(--card);border:1px solid var(--border);border-radius:10px;padding:16px;position:relative}
.ml-card .ml-type{position:absolute;top:12px;right:12px;font-size:.7rem;padding:2px 8px;border-radius:4px;font-weight:600;text-transform:uppercase}
.ml-card .ml-type.anomaly_detection{background:rgba(239,68,68,.15);color:#ef4444}
.ml-card .ml-type.prediction{background:rgba(245,158,11,.15);color:#f59e0b}
.ml-card .ml-type.forecasting{background:rgba(59,130,246,.15);color:#60a5fa}
.ml-card .ml-name{font-weight:600;font-size:.95rem;color:var(--text);margin-bottom:4px}
.ml-card .ml-desc{font-size:.78rem;color:var(--text-dim);margin-bottom:10px}
.ml-card .ml-stats{display:grid;grid-template-columns:1fr 1fr;gap:6px}
.ml-card .ml-stat{font-size:.75rem;color:var(--text-dim)}
.ml-card .ml-stat strong{color:var(--text);font-weight:500}
.ml-card .ml-endpoint{font-size:.7rem;color:var(--cyan);margin-top:8px;font-family:monospace}
.ml-card .ml-actions{margin-top:10px;display:flex;gap:6px}
.ml-card .ml-actions button{padding:4px 12px;border:1px solid var(--border);border-radius:4px;background:var(--bg);color:var(--text);cursor:pointer;font-size:.75rem}
.ml-card .ml-actions button:hover{border-color:var(--cyan);color:var(--cyan)}
.ml-history-item{display:flex;align-items:center;gap:10px;padding:8px 12px;border-bottom:1px solid var(--border);font-size:.8rem}
.ml-history-item:last-child{border-bottom:none}`,
  onSwitch: function() {
    pollMLModelsPage();
  },
  onPoll: function() {
    if (currentPage === 'mlmodels') pollMLModelsPage();
  }
});
