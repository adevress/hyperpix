// Hyperpix progressive script. HTMX drives navigation, the timeline, modals and
// every form/action; this file only covers what HTMX cannot: theming, the
// clipboard, the upload overlay/progress + drag & drop, the mobile sidebar, the
// viewer info drawer/keyboard and modal dismissal.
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

  // ---- theme -------------------------------------------------------------
  try {
    const stored = localStorage.getItem('hyperpix-theme');
    if (stored === 'light' || stored === 'dark') {
      document.documentElement.classList.toggle('light', stored === 'light');
      document.documentElement.classList.toggle('dark', stored !== 'light');
      document.cookie = `hyperpix_theme=${stored}; path=/; max-age=31536000; samesite=lax`;
    }
  } catch {}
  const themeToggle = $('#theme-toggle');
  themeToggle?.addEventListener('click', () => {
    const light = document.documentElement.classList.toggle('light');
    document.documentElement.classList.toggle('dark', !light);
    const theme = light ? 'light' : 'dark';
    localStorage.setItem('hyperpix-theme', theme);
    document.cookie = `hyperpix_theme=${theme}; path=/; max-age=31536000; samesite=lax`;
    themeToggle.classList.toggle('light', light);
  });

  // ---- mobile sidebar ----------------------------------------------------
  $('[data-toggle-sidebar]')?.addEventListener('click', () => document.body.classList.toggle('sidebar-open'));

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
  document.addEventListener('click', async (event) => {
    const trigger = event.target.closest('[data-copy]');
    if (!trigger) return;
    event.preventDefault();
    const text = trigger.dataset.copy || trigger.closest('.share-url')?.querySelector('input')?.value || '';
    toast((await copyText(text)) ? 'Link copied' : 'Copy failed — select the link and press Ctrl+C');
  });

  // ---- modals: HTMX loads them into #modal-root; close clears it ----------
  const modalRoot = $('#modal-root');
  const closeModal = () => { if (modalRoot) modalRoot.innerHTML = ''; };
  document.addEventListener('click', (event) => {
    if (event.target.closest('[data-close-modal]') || event.target.classList.contains('modal')) closeModal();
  });

  // ---- viewer: info drawer + keyboard ------------------------------------
  const viewer = $('.viewer');
  document.addEventListener('keydown', (event) => {
    if (event.key === 'Escape') {
      if (modalRoot && modalRoot.innerHTML) { closeModal(); return; }
      if (viewer) window.location.href = '/photos';
      return;
    }
    if (!viewer) return;
    if (event.key === 'i') $('#info-panel')?.classList.toggle('open');
    if (event.key === 'ArrowLeft' && viewer.dataset.prev) window.location.href = `/photos/${viewer.dataset.prev}`;
    if (event.key === 'ArrowRight' && viewer.dataset.next) window.location.href = `/photos/${viewer.dataset.next}`;
  });
  $('[data-toggle-info]')?.addEventListener('click', () => $('#info-panel')?.classList.toggle('open'));
  $('[data-close-info]')?.addEventListener('click', () => $('#info-panel')?.classList.remove('open'));

  // ---- upload: HTMX does the request; JS shows progress + drag & drop -----
  const overlay = $('#upload-overlay');
  const progress = $('#upload-progress');
  const status = $('#upload-status');
  const uploadInput = $('#upload-input');
  document.addEventListener('htmx:beforeRequest', (event) => {
    if (!event.detail.elt?.closest?.('.upload-form')) return;
    if (overlay) overlay.hidden = false;
    if (progress) progress.style.width = '0%';
    if (status) status.textContent = 'Uploading…';
  });
  document.body.addEventListener('htmx:xhr:progress', (event) => {
    if (!event.detail.total || !progress) return;
    progress.style.width = `${Math.round((event.detail.loaded / event.detail.total) * 100)}%`;
  });
  document.body.addEventListener('htmx:afterRequest', (event) => {
    if (!event.detail.elt?.closest?.('.upload-form')) return;
    if (overlay) setTimeout(() => { overlay.hidden = true; }, 400);
  });
  document.body.addEventListener('htmx:responseError', () => {
    if (status) status.textContent = 'Upload failed';
    toast('Upload failed');
  });
  for (const type of ['dragenter', 'dragover']) {
    document.addEventListener(type, (event) => { if (event.dataTransfer?.types?.includes('Files')) event.preventDefault(); });
  }
  document.addEventListener('drop', (event) => {
    if (!event.dataTransfer?.files?.length || !uploadInput) return;
    event.preventDefault();
    uploadInput.files = event.dataTransfer.files;
    uploadInput.dispatchEvent(new Event('change', { bubbles: true }));
  });
})();
