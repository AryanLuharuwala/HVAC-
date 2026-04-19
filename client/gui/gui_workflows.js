// ════════════════════════════════════════════════════════════════════════════════
// Surds GUI Module: Workflows — Visual Workflow Builder & Management
// ════════════════════════════════════════════════════════════════════════════════
SurdsModules.register({
  id: 'workflows',
  pages: [{pageId:'workflows', title:'Workflows', subtitle:'Workflow definitions, instances & visual builder'}],
  navItems: [{section:'analytics', pageId:'workflows', icon:'&#10070;', label:'Workflows', order:30}],
  css: `
/* ── Workflows ── */
.wf-card{background:var(--card);border:1px solid var(--border);border-radius:10px;padding:16px}
.wf-card .wf-name{font-weight:600;font-size:1rem;color:var(--text);margin-bottom:12px}
.wf-steps{display:flex;align-items:center;gap:0;flex-wrap:wrap}
.wf-step{display:flex;align-items:center;gap:0}
.wf-step-node{padding:6px 14px;border-radius:6px;font-size:.78rem;font-weight:500;border:1px solid var(--border);background:var(--bg);color:var(--text-dim);white-space:nowrap}
.wf-step-node.initial{border-color:var(--cyan);color:var(--cyan)}
.wf-step-node.terminal{border-color:#22c55e;color:#22c55e}
.wf-step-node.active{background:var(--cyan);color:#000;border-color:var(--cyan);font-weight:700}
.wf-step-arrow{color:var(--text-dim);font-size:1.2rem;margin:0 4px}
.wf-instance-row{display:flex;align-items:center;gap:12px;padding:10px 14px;background:var(--card);border:1px solid var(--border);border-radius:8px}
.wf-instance-row .wf-inst-id{font-family:monospace;font-size:.78rem;color:var(--cyan);min-width:120px}
.wf-instance-row .wf-inst-def{font-weight:500;color:var(--text);min-width:140px}
.wf-instance-row .wf-inst-step{padding:3px 10px;border-radius:4px;font-size:.75rem;font-weight:600;background:rgba(14,165,233,.15);color:var(--cyan)}
.wf-instance-row .wf-inst-status{margin-left:auto;font-size:.75rem;font-weight:600;text-transform:uppercase}
.wf-instance-row .wf-inst-status.running{color:#22c55e}
.wf-instance-row .wf-inst-status.completed{color:var(--text-dim)}
.wf-start-btn{padding:4px 12px;border:1px solid var(--border);border-radius:4px;background:var(--bg);color:var(--text);cursor:pointer;font-size:.75rem;margin-top:10px}
.wf-start-btn:hover{border-color:var(--cyan);color:var(--cyan)}
/* Workflow step builder */
.wf-step-builder{border:1px solid var(--border);border-radius:8px;padding:12px;margin-bottom:8px;background:var(--bg)}
.wf-step-builder .step-header{display:flex;gap:8px;align-items:center;margin-bottom:8px}
.wf-step-builder input{margin-bottom:4px}
.wf-step-builder .step-transitions{margin-top:6px;padding-left:12px;border-left:2px solid var(--border)}
.wf-step-builder .step-transitions .tr-row{display:flex;gap:6px;align-items:center;margin-bottom:4px}
.wf-step-builder .step-transitions input{flex:1;padding:5px 8px;font-size:.78rem}
.step-remove-btn,.tr-remove-btn{background:none;border:1px solid rgba(239,68,68,.3);color:#ef4444;border-radius:4px;cursor:pointer;padding:2px 8px;font-size:.75rem}
.step-remove-btn:hover,.tr-remove-btn:hover{background:rgba(239,68,68,.1)}
.add-step-btn,.add-tr-btn{padding:4px 10px;border:1px dashed var(--border);border-radius:4px;background:transparent;color:var(--text-dim);cursor:pointer;font-size:.78rem;width:100%;text-align:center;margin-top:4px}
.add-step-btn:hover,.add-tr-btn:hover{border-color:var(--cyan);color:var(--cyan)}
  `,
  html: `
  <div class="page" id="page-workflows">
    <div class="metric-row">
      <div class="metric-card"><div class="label">Workflow Defs</div><div class="value" id="wf-defs">0</div><div class="sub info">templates</div><div class="card-icon temp">&#10070;</div></div>
      <div class="metric-card"><div class="label">Running</div><div class="value" id="wf-running">0</div><div class="sub info">active instances</div><div class="card-icon co2">&#9654;</div></div>
      <div class="metric-card"><div class="label">Completed</div><div class="value" id="wf-completed">0</div><div class="sub info">finished</div><div class="card-icon energy">&#10004;</div></div>
      <div class="metric-card"><div class="label">Total Steps</div><div class="value" id="wf-steps">0</div><div class="sub info">across all defs</div><div class="card-icon humid">&#9776;</div></div>
    </div>
    <div class="card" style="position:relative;overflow:hidden">
      <div class="card-header">
        <span class="card-title">Visual Workflow Builder</span>
        <div style="display:flex;gap:6px">
          <select id="wf-canvas-select" onchange="wfCanvasSelectDef()" style="padding:3px 8px;background:var(--bg);border:1px solid var(--border);border-radius:4px;color:var(--text);font-size:.78rem"></select>
          <button onclick="wfCanvasZoomIn()" style="padding:3px 8px;border:1px solid var(--border);border-radius:4px;background:var(--bg);color:var(--text);cursor:pointer;font-size:.85rem">+</button>
          <button onclick="wfCanvasZoomOut()" style="padding:3px 8px;border:1px solid var(--border);border-radius:4px;background:var(--bg);color:var(--text);cursor:pointer;font-size:.85rem">-</button>
          <button onclick="wfCanvasReset()" style="padding:3px 8px;border:1px solid var(--border);border-radius:4px;background:var(--bg);color:var(--text);cursor:pointer;font-size:.78rem">Reset</button>
        </div>
      </div>
      <canvas id="wf-canvas" style="width:100%;height:400px;background:#0a0e14;border-radius:0 0 8px 8px;cursor:grab"></canvas>
      <div id="wf-node-tooltip" style="display:none;position:absolute;background:var(--card);border:1px solid var(--cyan);border-radius:6px;padding:10px 14px;font-size:.8rem;color:var(--text);pointer-events:none;z-index:10;max-width:280px;box-shadow:0 4px 12px rgba(0,0,0,.4)"></div>
    </div>
    <div class="card-grid-2">
      <div class="card">
        <div class="card-header">
          <span class="card-title">Workflow Definitions</span>
          <div style="display:flex;gap:6px">
            <button onclick="showCreateWorkflow()" style="padding:4px 12px;border:1px solid var(--cyan);border-radius:4px;background:transparent;color:var(--cyan);cursor:pointer;font-size:.78rem">+ New Workflow</button>
            <span class="card-badge live">LIVE</span>
          </div>
        </div>
        <div id="wf-def-grid" style="display:flex;flex-direction:column;gap:12px"></div>
      </div>
      <div class="card">
        <div class="card-header"><span class="card-title">Active Instances</span></div>
        <div id="wf-instance-list" style="display:flex;flex-direction:column;gap:8px"></div>
      </div>
    </div>
  </div>
  `,

  onSwitch(page) { if (page === 'workflows') pollWorkflowsPage(); },
  onPoll(currentPage) { if (currentPage === 'workflows') pollWorkflowsPage(); },

  init() {
    window.workflowsData = {definitions:[], instances:[]};
    window.wfBuilderSteps = [];
    window.wfBuilderNextStep = 1;
    window.wfCanvasState = {
      zoom: 1, panX: 0, panY: 0,
      dragging: false, dragStartX: 0, dragStartY: 0,
      selectedDef: null,
      nodes: [],
      hoveredNode: null,
      dragNode: null, dragNodeOffX: 0, dragNodeOffY: 0
    };

    window.pollWorkflowsPage = async function() {
      try { const res = await fetch('/workflows'); workflowsData = await res.json(); }
      catch(e) { workflowsData = {definitions:[], instances:[]}; }
      renderWorkflowsPage();
    };

    window.renderWorkflowsPage = function() {
      const defs = workflowsData.definitions || [];
      const insts = workflowsData.instances || [];
      const running = insts.filter(i => i.status === 'running').length;
      const completed = insts.filter(i => i.status === 'completed').length;
      const totalSteps = defs.reduce((a, d) => a + (d.steps||[]).length, 0);
      document.getElementById('wf-defs').textContent = defs.length;
      document.getElementById('wf-running').textContent = running;
      document.getElementById('wf-completed').textContent = completed;
      document.getElementById('wf-steps').textContent = totalSteps;

      const sel = document.getElementById('wf-canvas-select');
      if (sel) {
        const prev = sel.value;
        sel.innerHTML = defs.map(d => `<option value="${d.id}" ${d.id===prev?'selected':''}>${d.label||d.id}</option>`).join('');
        if (!wfCanvasState.selectedDef && defs.length > 0) wfCanvasState.selectedDef = defs[0].id;
        if (prev && defs.find(d => d.id === prev)) wfCanvasState.selectedDef = prev;
        sel.value = wfCanvasState.selectedDef;
      }
      wfCanvasInit(); wfLayoutNodes(); wfCanvasDraw();

      const defGrid = document.getElementById('wf-def-grid');
      defGrid.innerHTML = defs.map(d => {
        const steps = d.steps || [];
        const initialId = d.initial_step;
        const terminalId = d.terminal_step;
        const activeInsts = insts.filter(i => i.def_id === d.id && i.status === 'running');
        const activeStep = activeInsts.length > 0 ? activeInsts[0].current_step : null;
        return `
          <div class="wf-card" onclick="document.getElementById('wf-canvas-select').value='${d.id}';wfCanvasSelectDef()" style="cursor:pointer">
            <div class="wf-name">${d.label || d.id}</div>
            <div class="wf-steps">
              ${steps.map((s, i) => `
                <div class="wf-step">
                  <div class="wf-step-node ${s.id===initialId?'initial':''} ${s.id===terminalId?'terminal':''} ${s.id===activeStep?'active':''}">
                    ${s.label || s.id}
                  </div>
                  ${i < steps.length - 1 ? '<span class="wf-step-arrow">&rarr;</span>' : ''}
                </div>
              `).join('')}
            </div>
            <div style="margin-top:10px;font-size:.75rem;color:var(--text-dim)">
              ${steps.length} steps &bull; ${activeInsts.length} active instance${activeInsts.length!==1?'s':''}
            </div>
            <div style="display:flex;gap:6px;margin-top:10px">
              <button class="wf-start-btn" onclick="event.stopPropagation();startWorkflow('${d.id}')" style="margin:0">&#9654; Start</button>
              <button class="wf-start-btn" onclick="event.stopPropagation();showCreateWorkflow('${d.id}')" style="margin:0">&#9998; Edit</button>
              <button class="wf-start-btn" onclick="event.stopPropagation();deleteWorkflow('${d.id}')" style="margin:0;border-color:rgba(239,68,68,.3);color:#ef4444">&#10005; Delete</button>
            </div>
          </div>
        `;
      }).join('');

      const instList = document.getElementById('wf-instance-list');
      if (insts.length === 0) {
        instList.innerHTML = '<p style="color:var(--text-dim);padding:20px;text-align:center;font-size:.85rem">No workflow instances. Start one from a definition above.</p>';
      } else {
        instList.innerHTML = insts.map(i => {
          const def = defs.find(d => d.id === i.def_id);
          return `
            <div class="wf-instance-row">
              <span class="wf-inst-id">${i.id}</span>
              <span class="wf-inst-def">${def?.label || i.def_id}</span>
              <span class="wf-inst-step">${i.current_step}</span>
              <span class="wf-inst-status ${i.status}">${i.status}</span>
            </div>
          `;
        }).join('');
      }
    };

    window.startWorkflow = async function(defId) {
      try { await fetch('/workflow/'+defId+'/start', {method:'POST', headers:{'Content-Type':'application/json'}, body:'{}'}); await pollWorkflowsPage(); }
      catch(e) { console.error('Start workflow failed:', e); }
    };

    window.deleteWorkflow = async function(defId) {
      if (!confirm('Delete workflow "'+defId+'"? This will NOT stop running instances.')) return;
      try { await fetch('/workflow/'+defId, {method:'DELETE'}); await pollWorkflowsPage(); }
      catch(e) { console.error('Delete workflow failed:', e); }
    };

    // ── Workflow Builder Modal ──
    window.showCreateWorkflow = function(editId) {
      const existing = editId ? (workflowsData.definitions||[]).find(d => d.id === editId) : null;
      const isEdit = !!existing;
      if (existing) {
        wfBuilderSteps = (existing.steps||[]).map(s => ({
          id: s.id, label: s.label || s.id,
          entry_script: s.entry_script || '', exit_script: s.exit_script || '',
          transitions: (s.transitions||[]).map(t => ({condition: t.condition||'', target: t.target||''}))
        }));
        wfBuilderNextStep = wfBuilderSteps.length + 1;
      } else {
        wfBuilderSteps = [
          {id:'start', label:'Start', entry_script:'', exit_script:'', transitions:[{condition:'', target:'processing'}]},
          {id:'processing', label:'Processing', entry_script:'', exit_script:'', transitions:[{condition:'done', target:'completed'}]},
          {id:'completed', label:'Completed', entry_script:'', exit_script:'', transitions:[]}
        ];
        wfBuilderNextStep = 4;
      }
      const overlay = document.createElement('div');
      overlay.className = 'create-modal-overlay';
      overlay.onclick = (e) => { if (e.target === overlay) overlay.remove(); };
      overlay.innerHTML = `
        <div class="create-modal" style="max-width:800px">
          <div class="modal-header">
            <h3>${isEdit ? 'Edit' : 'Create'} Workflow</h3>
            <button class="modal-close" onclick="this.closest('.create-modal-overlay').remove()">&times;</button>
          </div>
          <div class="modal-body">
            <div style="display:grid;grid-template-columns:1fr 1fr;gap:12px">
              <div class="form-group"><label>Workflow ID</label><input id="cw-id" value="${existing?.id||''}" placeholder="wf-my-workflow" ${isEdit?'readonly style="opacity:.6"':''}></div>
              <div class="form-group"><label>Label</label><input id="cw-label" value="${escapeHtml(existing?.label||'')}" placeholder="My Workflow"></div>
            </div>
            <div style="display:grid;grid-template-columns:1fr 1fr;gap:12px">
              <div class="form-group"><label>Initial Step ID</label><input id="cw-initial" value="${existing?.initial_step||wfBuilderSteps[0]?.id||'start'}" placeholder="start"></div>
              <div class="form-group"><label>Terminal Step ID</label><input id="cw-terminal" value="${existing?.terminal_step||wfBuilderSteps[wfBuilderSteps.length-1]?.id||'completed'}" placeholder="completed"></div>
            </div>
            <div class="form-group">
              <label>Steps</label>
              <div id="cw-steps-container"></div>
              <button class="add-step-btn" onclick="wfBuilderAddStep()">+ Add Step</button>
            </div>
          </div>
          <div class="modal-footer">
            <button onclick="this.closest('.create-modal-overlay').remove()">Cancel</button>
            <button class="primary" onclick="submitCreateWorkflow(${isEdit?'true':'false'})">${isEdit?'Save Changes':'Create Workflow'}</button>
          </div>
        </div>
      `;
      document.body.appendChild(overlay);
      renderWfBuilderSteps();
    };

    window.renderWfBuilderSteps = function() {
      const container = document.getElementById('cw-steps-container');
      if (!container) return;
      container.innerHTML = wfBuilderSteps.map((step, si) => `
        <div class="wf-step-builder" data-idx="${si}">
          <div class="step-header">
            <span style="color:var(--cyan);font-weight:600;font-size:.85rem">#${si+1}</span>
            <input value="${escapeHtml(step.id)}" placeholder="step-id" style="flex:1;padding:5px 8px;font-size:.82rem" onchange="wfBuilderSteps[${si}].id=this.value">
            <input value="${escapeHtml(step.label)}" placeholder="Step Label" style="flex:1.5;padding:5px 8px;font-size:.82rem" onchange="wfBuilderSteps[${si}].label=this.value">
            <button class="step-remove-btn" onclick="wfBuilderRemoveStep(${si})" ${wfBuilderSteps.length<=2?'disabled style="opacity:.3"':''}>Remove</button>
          </div>
          <details style="margin-top:4px">
            <summary style="cursor:pointer;font-size:.75rem;color:var(--text-dim)">Scripts & Transitions</summary>
            <div style="margin-top:6px">
              <div style="font-size:.75rem;color:var(--text-dim);margin-bottom:2px">Entry Script (Lua, optional)</div>
              <textarea rows="2" style="font-family:monospace;font-size:.75rem;min-height:40px" onchange="wfBuilderSteps[${si}].entry_script=this.value">${escapeHtml(step.entry_script)}</textarea>
              <div style="font-size:.75rem;color:var(--text-dim);margin-bottom:2px;margin-top:4px">Exit Script (Lua, optional)</div>
              <textarea rows="2" style="font-family:monospace;font-size:.75rem;min-height:40px" onchange="wfBuilderSteps[${si}].exit_script=this.value">${escapeHtml(step.exit_script)}</textarea>
            </div>
            <div class="step-transitions" style="margin-top:8px">
              <div style="font-size:.75rem;color:var(--text-dim);margin-bottom:4px">Transitions (condition &rarr; target step)</div>
              ${step.transitions.map((tr, ti) => `
                <div class="tr-row">
                  <input value="${escapeHtml(tr.condition)}" placeholder="condition (Lua expr)" onchange="wfBuilderSteps[${si}].transitions[${ti}].condition=this.value">
                  <span style="color:var(--text-dim)">&rarr;</span>
                  <input value="${escapeHtml(tr.target)}" placeholder="target step id" onchange="wfBuilderSteps[${si}].transitions[${ti}].target=this.value">
                  <button class="tr-remove-btn" onclick="wfBuilderRemoveTransition(${si},${ti})">x</button>
                </div>
              `).join('')}
              <button class="add-tr-btn" onclick="wfBuilderAddTransition(${si})">+ Add Transition</button>
            </div>
          </details>
        </div>
      `).join('');
    };

    window.wfBuilderAddStep = function() {
      const id = 'step-' + wfBuilderNextStep++;
      wfBuilderSteps.push({id, label:'New Step', entry_script:'', exit_script:'', transitions:[]});
      renderWfBuilderSteps();
    };
    window.wfBuilderRemoveStep = function(idx) { if (wfBuilderSteps.length <= 2) return; wfBuilderSteps.splice(idx, 1); renderWfBuilderSteps(); };
    window.wfBuilderAddTransition = function(si) { wfBuilderSteps[si].transitions.push({condition:'', target:''}); renderWfBuilderSteps(); };
    window.wfBuilderRemoveTransition = function(si, ti) { wfBuilderSteps[si].transitions.splice(ti, 1); renderWfBuilderSteps(); };

    window.submitCreateWorkflow = async function(isEdit) {
      const id = document.getElementById('cw-id').value.trim();
      const label = document.getElementById('cw-label').value.trim();
      const initialStep = document.getElementById('cw-initial').value.trim();
      const terminalStep = document.getElementById('cw-terminal').value.trim();
      if (!id) { alert('Workflow ID is required'); return; }
      if (!label) { alert('Workflow label is required'); return; }
      if (!initialStep || !terminalStep) { alert('Initial and terminal step IDs are required'); return; }
      if (wfBuilderSteps.length < 2) { alert('At least 2 steps are required'); return; }
      const stepIds = wfBuilderSteps.map(s => s.id);
      if (!stepIds.includes(initialStep)) { alert('Initial step "'+initialStep+'" not found in steps'); return; }
      if (!stepIds.includes(terminalStep)) { alert('Terminal step "'+terminalStep+'" not found in steps'); return; }
      const body = {
        id, label, initial_step: initialStep, terminal_step: terminalStep,
        steps: wfBuilderSteps.map(s => {
          const step = {id: s.id, label: s.label};
          if (s.entry_script) step.entry_script = s.entry_script;
          if (s.exit_script) step.exit_script = s.exit_script;
          step.transitions = s.transitions.filter(t => t.target).map(t => {
            const tr = {target: t.target};
            if (t.condition) tr.condition = t.condition;
            return tr;
          });
          return step;
        })
      };
      try {
        const url = isEdit ? '/workflow/'+id : '/workflows';
        const method = isEdit ? 'PUT' : 'POST';
        const res = await fetch(url, {method, headers:{'Content-Type':'application/json'}, body: JSON.stringify(body)});
        if (!res.ok) { const err = await res.json(); alert('Error: '+(err.error||'unknown')); return; }
        document.querySelector('.create-modal-overlay')?.remove();
        await pollWorkflowsPage();
        wfCanvasState.selectedDef = id;
        const sel = document.getElementById('wf-canvas-select');
        if (sel) sel.value = id;
        wfCanvasSelectDef();
      } catch(e) { alert('Failed: '+e.message); }
    };

    // ── Visual Canvas ──
    window.wfCanvasInit = function() {
      const canvas = document.getElementById('wf-canvas');
      if (!canvas || canvas._wfInit) return;
      canvas._wfInit = true;
      const rect = canvas.parentElement.getBoundingClientRect();
      canvas.width = rect.width;
      canvas.height = 400;
      canvas.addEventListener('mousedown', wfCanvasMouseDown);
      canvas.addEventListener('mousemove', wfCanvasMouseMove);
      canvas.addEventListener('mouseup', wfCanvasMouseUp);
      canvas.addEventListener('wheel', wfCanvasWheel, {passive:false});
    };

    window.wfCanvasSelectDef = function() {
      const sel = document.getElementById('wf-canvas-select');
      wfCanvasState.selectedDef = sel.value;
      wfLayoutNodes(); wfCanvasDraw();
    };
    window.wfCanvasZoomIn = function() { wfCanvasState.zoom = Math.min(3, wfCanvasState.zoom * 1.2); wfCanvasDraw(); };
    window.wfCanvasZoomOut = function() { wfCanvasState.zoom = Math.max(0.3, wfCanvasState.zoom / 1.2); wfCanvasDraw(); };
    window.wfCanvasReset = function() { wfCanvasState.zoom = 1; wfCanvasState.panX = 0; wfCanvasState.panY = 0; wfLayoutNodes(); wfCanvasDraw(); };

    window.wfLayoutNodes = function() {
      const defs = workflowsData.definitions || [];
      const def = defs.find(d => d.id === wfCanvasState.selectedDef);
      if (!def) { wfCanvasState.nodes = []; return; }
      const steps = def.steps || [];
      const insts = (workflowsData.instances || []).filter(i => i.def_id === def.id && i.status === 'running');
      const activeStep = insts.length > 0 ? insts[0].current_step : null;
      const canvas = document.getElementById('wf-canvas');
      const W = canvas ? canvas.width : 800;
      const nodeW = 160, nodeH = 60, gapX = 80, gapY = 80;
      const nodesPerRow = Math.max(1, Math.floor((W - 100) / (nodeW + gapX)));
      wfCanvasState.nodes = steps.map((s, i) => {
        const row = Math.floor(i / nodesPerRow);
        const col = i % nodesPerRow;
        const actualCol = row % 2 === 0 ? col : (nodesPerRow - 1 - col);
        return {
          id: s.id, label: s.label || s.id,
          x: 60 + actualCol * (nodeW + gapX), y: 50 + row * (nodeH + gapY),
          w: nodeW, h: nodeH,
          type: s.id === def.initial_step ? 'initial' : s.id === def.terminal_step ? 'terminal' : 'normal',
          isActive: s.id === activeStep,
          transitions: (s.transitions || []).map(t => ({condition: t.condition||'', target: t.target}))
        };
      });
    };

    window.roundRect = window.roundRect || function(ctx, x, y, w, h, r) {
      ctx.beginPath();
      ctx.moveTo(x+r, y);
      ctx.lineTo(x+w-r, y); ctx.quadraticCurveTo(x+w, y, x+w, y+r);
      ctx.lineTo(x+w, y+h-r); ctx.quadraticCurveTo(x+w, y+h, x+w-r, y+h);
      ctx.lineTo(x+r, y+h); ctx.quadraticCurveTo(x, y+h, x, y+h-r);
      ctx.lineTo(x, y+r); ctx.quadraticCurveTo(x, y, x+r, y);
      ctx.closePath();
    };

    window.wfCanvasDraw = function() {
      const canvas = document.getElementById('wf-canvas');
      if (!canvas) return;
      const ctx = canvas.getContext('2d');
      const {zoom, panX, panY, nodes, hoveredNode} = wfCanvasState;
      const rect = canvas.parentElement.getBoundingClientRect();
      if (canvas.width !== Math.floor(rect.width)) canvas.width = Math.floor(rect.width);
      ctx.clearRect(0, 0, canvas.width, canvas.height);
      ctx.save();
      ctx.translate(panX, panY);
      ctx.scale(zoom, zoom);
      // Grid dots
      ctx.fillStyle = '#1a2030';
      const gridSize = 30;
      const startX = -panX/zoom - 100, startY = -panY/zoom - 100;
      const endX = (canvas.width - panX)/zoom + 100, endY = (canvas.height - panY)/zoom + 100;
      for (let x = Math.floor(startX/gridSize)*gridSize; x < endX; x += gridSize) {
        for (let y = Math.floor(startY/gridSize)*gridSize; y < endY; y += gridSize) {
          ctx.beginPath(); ctx.arc(x, y, 1, 0, Math.PI*2); ctx.fill();
        }
      }
      // Connections
      nodes.forEach(node => {
        node.transitions.forEach(tr => {
          const target = nodes.find(n => n.id === tr.target);
          if (!target) return;
          const fromX = node.x + node.w, fromY = node.y + node.h/2;
          const toX = target.x, toY = target.y + target.h/2;
          ctx.beginPath();
          ctx.strokeStyle = node.isActive && target.id === tr.target ? '#22c55e' : 'rgba(14,165,233,.4)';
          ctx.lineWidth = 2;
          const cpX = (fromX + toX) / 2;
          ctx.moveTo(fromX, fromY);
          ctx.bezierCurveTo(cpX, fromY, cpX, toY, toX, toY);
          ctx.stroke();
          const angle = Math.atan2(toY - fromY, toX - fromX);
          ctx.fillStyle = ctx.strokeStyle;
          ctx.beginPath();
          ctx.moveTo(toX, toY);
          ctx.lineTo(toX - 10*Math.cos(angle-0.4), toY - 10*Math.sin(angle-0.4));
          ctx.lineTo(toX - 10*Math.cos(angle+0.4), toY - 10*Math.sin(angle+0.4));
          ctx.fill();
          if (tr.condition) {
            const midX = (fromX + toX)/2, midY = (fromY + toY)/2 - 8;
            ctx.font = '10px system-ui';
            ctx.fillStyle = 'rgba(255,255,255,.4)';
            ctx.textAlign = 'center';
            const label = tr.condition.length > 25 ? tr.condition.substring(0,22)+'...' : tr.condition;
            ctx.fillText(label, midX, midY);
          }
        });
      });
      // Nodes
      nodes.forEach(node => {
        const isHovered = hoveredNode === node.id;
        if (isHovered || node.isActive) { ctx.shadowColor = node.isActive ? '#22c55e' : '#0ea5e9'; ctx.shadowBlur = 15; }
        ctx.fillStyle = node.isActive ? 'rgba(34,197,94,.15)' : node.type === 'initial' ? 'rgba(14,165,233,.12)' : node.type === 'terminal' ? 'rgba(34,197,94,.08)' : '#141b24';
        ctx.strokeStyle = node.isActive ? '#22c55e' : node.type === 'initial' ? '#0ea5e9' : node.type === 'terminal' ? '#22c55e' : isHovered ? '#0ea5e9' : '#2a3548';
        ctx.lineWidth = node.isActive ? 2.5 : isHovered ? 2 : 1.5;
        roundRect(ctx, node.x, node.y, node.w, node.h, 8);
        ctx.fill(); ctx.stroke();
        ctx.shadowBlur = 0;
        ctx.fillStyle = node.type === 'initial' ? '#0ea5e9' : node.type === 'terminal' ? '#22c55e' : '#64748b';
        ctx.font = '16px system-ui'; ctx.textAlign = 'left'; ctx.textBaseline = 'middle';
        const icon = node.type === 'initial' ? '\u25B6' : node.type === 'terminal' ? '\u2714' : node.isActive ? '\u25CF' : '\u25CB';
        ctx.fillText(icon, node.x + 10, node.y + node.h/2);
        ctx.fillStyle = node.isActive ? '#22c55e' : '#e2e8f0';
        ctx.font = '12px system-ui'; ctx.textAlign = 'left'; ctx.textBaseline = 'middle';
        const maxLabelW = node.w - 40;
        let label = node.label;
        while (ctx.measureText(label).width > maxLabelW && label.length > 5) label = label.slice(0,-1);
        if (label !== node.label) label += '...';
        ctx.fillText(label, node.x + 30, node.y + node.h/2 - 6);
        ctx.fillStyle = '#64748b'; ctx.font = '9px system-ui';
        ctx.fillText(node.transitions.length + ' transition' + (node.transitions.length !== 1 ? 's' : ''), node.x + 30, node.y + node.h/2 + 10);
        if (node.isActive) { ctx.fillStyle = '#22c55e'; ctx.beginPath(); ctx.arc(node.x + node.w - 12, node.y + 12, 4, 0, Math.PI*2); ctx.fill(); }
      });
      ctx.restore();
    };

    window.wfCanvasMouseDown = function(e) {
      const {zoom, panX, panY, nodes} = wfCanvasState;
      const rect = e.target.getBoundingClientRect();
      const mx = (e.clientX - rect.left - panX) / zoom;
      const my = (e.clientY - rect.top - panY) / zoom;
      for (const node of nodes) {
        if (mx >= node.x && mx <= node.x + node.w && my >= node.y && my <= node.y + node.h) {
          wfCanvasState.dragNode = node;
          wfCanvasState.dragNodeOffX = mx - node.x;
          wfCanvasState.dragNodeOffY = my - node.y;
          e.target.style.cursor = 'grabbing';
          return;
        }
      }
      wfCanvasState.dragging = true;
      wfCanvasState.dragStartX = e.clientX - panX;
      wfCanvasState.dragStartY = e.clientY - panY;
      e.target.style.cursor = 'grabbing';
    };

    window.wfCanvasMouseMove = function(e) {
      const rect = e.target.getBoundingClientRect();
      const {zoom, panX, panY, nodes} = wfCanvasState;
      if (wfCanvasState.dragNode) {
        const mx = (e.clientX - rect.left - panX) / zoom;
        const my = (e.clientY - rect.top - panY) / zoom;
        wfCanvasState.dragNode.x = mx - wfCanvasState.dragNodeOffX;
        wfCanvasState.dragNode.y = my - wfCanvasState.dragNodeOffY;
        wfCanvasDraw(); return;
      }
      if (wfCanvasState.dragging) {
        wfCanvasState.panX = e.clientX - wfCanvasState.dragStartX;
        wfCanvasState.panY = e.clientY - wfCanvasState.dragStartY;
        wfCanvasDraw(); return;
      }
      const mx = (e.clientX - rect.left - panX) / zoom;
      const my = (e.clientY - rect.top - panY) / zoom;
      let hovered = null;
      for (const node of nodes) {
        if (mx >= node.x && mx <= node.x + node.w && my >= node.y && my <= node.y + node.h) { hovered = node.id; break; }
      }
      if (hovered !== wfCanvasState.hoveredNode) {
        wfCanvasState.hoveredNode = hovered;
        e.target.style.cursor = hovered ? 'pointer' : 'grab';
        wfCanvasDraw();
        const tooltip = document.getElementById('wf-node-tooltip');
        if (hovered) {
          const node = nodes.find(n => n.id === hovered);
          tooltip.style.display = 'block';
          tooltip.style.left = (e.clientX - rect.left + 12) + 'px';
          tooltip.style.top = (e.clientY - rect.top - 10) + 'px';
          tooltip.innerHTML = `
            <div style="font-weight:600;margin-bottom:4px">${node.label}</div>
            <div style="font-size:.72rem;color:var(--text-dim)">ID: ${node.id}</div>
            <div style="font-size:.72rem;color:var(--text-dim)">Type: ${node.type}${node.isActive?' (ACTIVE)':''}</div>
            ${node.transitions.length > 0 ? '<div style="margin-top:4px;font-size:.72rem;color:var(--text-dim)">Transitions:<br>' +
              node.transitions.map(t => '&rarr; '+t.target+(t.condition?' <em style="color:#64748b">if '+t.condition+'</em>':'')).join('<br>') + '</div>' : ''}
          `;
        } else { tooltip.style.display = 'none'; }
      }
    };

    window.wfCanvasMouseUp = function(e) {
      wfCanvasState.dragging = false;
      wfCanvasState.dragNode = null;
      e.target.style.cursor = 'grab';
    };

    window.wfCanvasWheel = function(e) {
      e.preventDefault();
      const delta = e.deltaY > 0 ? 0.9 : 1.1;
      wfCanvasState.zoom = Math.max(0.3, Math.min(3, wfCanvasState.zoom * delta));
      wfCanvasDraw();
    };
  }
});
