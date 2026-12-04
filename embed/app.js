// Hyperpix progressive script. HTMX drives navigation, the timeline, modals and
// every form/action; this file only covers what HTMX cannot: theming, the
// clipboard, the upload overlay/progress + drag & drop, the mobile sidebar, the
// viewer info drawer/keyboard and modal dismissal.
//
// Everything is delegated on `document`: HTMX hx-boost replaces the whole <body>
// on navigation, so per-element listeners would be lost after the first swap.
(() => {
  const $ = (sel, root = document) => root.querySelector(sel);
  const $$ = (sel, root = document) => Array.from(root.querySelectorAll(sel));
  const toast = (msg) => {
    const el = $('#toast');
    if (!el) return;
    el.textContent = msg;
    el.hidden = false;
    clearTimeout(el._t);
    el._t = setTimeout(() => { el.hidden = true; }, 2800);
  };
  const isMobile = () => window.matchMedia('(max-width: 850px)').matches;
  const closeSidebar = () => document.body.classList.remove('sidebar-open');

  // ---- theme -------------------------------------------------------------
  try {
    const stored = localStorage.getItem('hyperpix-theme');
    if (stored === 'light' || stored === 'dark') {
      document.documentElement.classList.toggle('light', stored === 'light');
      document.documentElement.classList.toggle('dark', stored !== 'light');
      document.cookie = `hyperpix_theme=${stored}; path=/; max-age=31536000; samesite=lax`;
    }
  } catch {}

  // ---- clipboard (with a fallback for plain HTTP / non-secure contexts) ---
  const copyText = async (text) => {
    try {
      if (navigator.clipboard && window.isSecureContext) {
        await navigator.clipboard.writeText(text);
        return true;
      }
    } catch {}
    try {
      const area = document.createElement('textarea');
      area.value = text;
      area.setAttribute('readonly', '');
      area.style.position = 'fixed';
      area.style.opacity = '0';
      document.body.appendChild(area);
      area.select();
      const ok = document.execCommand('copy');
      document.body.removeChild(area);
      return ok;
    } catch {
      return false;
    }
  };

  const modalRoot = () => $('#modal-root');
  const closeModal = () => { const root = modalRoot(); if (root) root.innerHTML = ''; };

  // ---- one delegated click handler ---------------------------------------
  document.addEventListener('click', async (event) => {
    const toggle = event.target.closest('[data-toggle-sidebar]');
    if (toggle) {
      document.body.classList.toggle('sidebar-open');
      return;
    }

    const theme = event.target.closest('#theme-toggle, [data-theme-toggle]');
    if (theme) {
      const light = document.documentElement.classList.toggle('light');
      document.documentElement.classList.toggle('dark', !light);
      const value = light ? 'light' : 'dark';
      localStorage.setItem('hyperpix-theme', value);
      document.cookie = `hyperpix_theme=${value}; path=/; max-age=31536000; samesite=lax`;
      return;
    }

    if (event.target.closest('[data-close-modal]') || event.target.classList.contains('modal')) {
      closeModal();
      return;
    }
    if (event.target.closest('[data-toggle-info]')) {
      $('#info-panel')?.classList.toggle('open');
      return;
    }
    if (event.target.closest('[data-close-info]')) {
      $('#info-panel')?.classList.remove('open');
      return;
    }

    const copy = event.target.closest('[data-copy]');
    if (copy) {
      event.preventDefault();
      const text = copy.dataset.copy || copy.closest('.share-url')?.querySelector('input')?.value || '';
      toast((await copyText(text)) ? 'Link copied' : 'Copy failed — select the link and press Ctrl+C');
      return;
    }

    // Mobile off-canvas sidebar: close on a tab/link tap, or a tap outside.
    if (isMobile() && document.body.classList.contains('sidebar-open')) {
      if (event.target.closest('.sidebar a') || (!event.target.closest('.sidebar') && !toggle)) closeSidebar();
    }
  });

  // ---- viewer + sidebar keyboard -----------------------------------------
  document.addEventListener('keydown', (event) => {
    if (event.key !== 'Escape') {
      const viewer = $('.viewer');
      if (!viewer) return;
      if (event.key === 'i') $('#info-panel')?.classList.toggle('open');
      if (event.key === 'ArrowLeft' && viewer.dataset.prev) window.location.href = `/photos/${viewer.dataset.prev}`;
      if (event.key === 'ArrowRight' && viewer.dataset.next) window.location.href = `/photos/${viewer.dataset.next}`;
      return;
    }
    if (document.body.classList.contains('sidebar-open')) { closeSidebar(); return; }
    const root = modalRoot();
    if (root && root.innerHTML) { closeModal(); return; }
    if ($('.viewer')) window.location.href = '/photos';
  });

  // ---- upload: HTMX does the request; JS shows progress + drag & drop -----
  const overlay = () => $('#upload-overlay');
  const progress = () => $('#upload-progress');
  const status = () => $('#upload-status');
  document.addEventListener('htmx:beforeRequest', (event) => {
    if (!event.detail.elt?.closest?.('.upload-form')) return;
    if (overlay()) overlay().hidden = false;
    if (progress()) progress().style.width = '0%';
    if (status()) status().textContent = 'Uploading…';
  });
  document.addEventListener('htmx:xhr:progress', (event) => {
    if (!event.detail.total || !progress()) return;
    progress().style.width = `${Math.round((event.detail.loaded / event.detail.total) * 100)}%`;
  });
  document.addEventListener('htmx:afterRequest', (event) => {
    if (!event.detail.elt?.closest?.('.upload-form')) return;
    const el = overlay();
    if (el) setTimeout(() => { el.hidden = true; }, 400);
  });
  document.addEventListener('htmx:responseError', () => {
    if (status()) status().textContent = 'Upload failed';
    toast('Upload failed');
  });
  for (const type of ['dragenter', 'dragover']) {
    document.addEventListener(type, (event) => { if (event.dataTransfer?.types?.includes('Files')) event.preventDefault(); });
  }
  document.addEventListener('drop', (event) => {
    const input = $('#upload-input');
    if (!event.dataTransfer?.files?.length || !input) return;
    event.preventDefault();
    input.files = event.dataTransfer.files;
    input.dispatchEvent(new Event('change', { bubbles: true }));
  });
})();
