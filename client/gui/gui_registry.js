// ════════════════════════════════════════════════════════════════════════════════
// Surds GUI Module Registry
// ════════════════════════════════════════════════════════════════════════════════
// Each module GUI file calls SurdsModules.register({...}) to add pages, nav, CSS, JS.
// The shell (surds.html) calls SurdsModules.loadModules() on init.
window.SurdsModules = {
  registry: [],
  _loaded: false,

  // Called by each gui_*.js file
  register(descriptor) {
    // descriptor: { id, pages:[{pageId,title,subtitle}], navItems:[{section,pageId,icon,label,order}],
    //   html, css, onSwitch(pageId), onPoll(currentPage), init() }
    this.registry.push(descriptor);
  },

  // Fetch /modules, then load gui_<id>.js for each active server module
  async loadModules() {
    try {
      const resp = await fetch('/modules');
      const modules = await resp.json();
      const promises = modules.map(mod => {
        return new Promise((resolve, reject) => {
          const script = document.createElement('script');
          script.src = '/gui/gui_' + mod.id + '.js';
          script.onload = resolve;
          script.onerror = () => { console.warn('GUI module not found: gui_' + mod.id + '.js'); resolve(); };
          document.head.appendChild(script);
        });
      });
      await Promise.all(promises);
      this._loaded = true;
    } catch (e) {
      console.error('Failed to load modules:', e);
    }
  },

  // Inject module nav items into sidebar sections
  injectNav() {
    const sections = {};
    // Find existing nav section markers
    document.querySelectorAll('.nav-section-slot').forEach(slot => {
      sections[slot.dataset.section] = slot;
    });

    // Sort by order within each section
    const sorted = [...this.registry].flatMap(m => (m.navItems || []).map(n => ({...n, modId: m.id})));
    sorted.sort((a, b) => (a.order || 50) - (b.order || 50));

    for (const nav of sorted) {
      const slot = sections[nav.section];
      if (!slot) continue;
      const a = document.createElement('a');
      a.className = 'nav-item';
      a.id = 'nav-' + nav.pageId;
      a.setAttribute('onclick', "switchPage('" + nav.pageId + "')");
      a.innerHTML = '<span class="icon">' + nav.icon + '</span> ' + nav.label;
      slot.appendChild(a);
    }
  },

  // Inject module page HTML and CSS
  injectPages() {
    const container = document.getElementById('module-pages');
    if (!container) return;
    for (const mod of this.registry) {
      if (mod.html) container.insertAdjacentHTML('beforeend', mod.html);
      if (mod.css) {
        const style = document.createElement('style');
        style.textContent = mod.css;
        document.head.appendChild(style);
      }
    }
  },

  // Initialize all modules (call after inject)
  initAll() {
    for (const mod of this.registry) {
      if (mod.init) {
        try { mod.init(); } catch(e) { console.error('Module init error (' + mod.id + '):', e); }
      }
    }
  },

  // Called by switchPage for non-core pages
  handleSwitch(page) {
    for (const mod of this.registry) {
      const pg = (mod.pages || []).find(p => p.pageId === page);
      if (pg) {
        const el = document.getElementById('page-' + page);
        if (el) el.classList.add('active');
        document.getElementById('page-title').textContent = pg.title;
        document.getElementById('page-subtitle').textContent = pg.subtitle;
        const nav = document.getElementById('nav-' + page);
        if (nav) nav.classList.add('active');
        if (mod.onSwitch) mod.onSwitch(page);
        return true;
      }
    }
    return false;
  },

  // Called by poll() every 2s
  handlePoll(currentPage) {
    for (const mod of this.registry) {
      if (mod.onPoll) {
        try { mod.onPoll(currentPage); } catch(e) { /* silent */ }
      }
    }
  },

  // Check if a page belongs to a module
  isModulePage(page) {
    return this.registry.some(m => (m.pages || []).some(p => p.pageId === page));
  }
};
