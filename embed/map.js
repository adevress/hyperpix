// Leaflet maps for Hyperpix: the /map page (clustered photo markers on OSM
// tiles, tinted for the dark UI) and the asset location editor injected by
// HTMX into #modal-root. Loaded only on pages that need it.
(() => {
  const escapeHtml = (value) =>
    String(value ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));

  const tileOptions = (el) => ({
    maxZoom: 19,
    className: 'map-tiles-dark',
    attribution: el.dataset.attribution || '',
  });

  const initPhotoMap = (el) => {
    el.dataset.ready = '1';
    const map = L.map(el, { scrollWheelZoom: true, worldCopyJump: true });
    L.tileLayer(el.dataset.tiles, tileOptions(el)).addTo(map);

    let markers = [];
    try {
      markers = JSON.parse(document.getElementById('map-data')?.textContent || '[]');
    } catch {}
    const cluster = L.markerClusterGroup({ showCoverageOnHover: false, maxClusterRadius: 45 });
    const bounds = [];
    for (const photo of markers) {
      const marker = L.marker([photo.lat, photo.lon], {
        icon: L.divIcon({ className: 'map-marker', html: '<span></span>', iconSize: [18, 18], iconAnchor: [9, 9], popupAnchor: [0, -12] }),
      });
      marker.bindPopup(
        `<div class="map-popup"><img loading="lazy" src="${escapeHtml(photo.thumb)}" alt=""><div>` +
          `<b>${escapeHtml(photo.name)}</b>` +
          (photo.city ? `<span>${escapeHtml(photo.city)}</span>` : '') +
          `<a href="/photos/${escapeHtml(photo.id)}">Open</a></div></div>`
      );
      cluster.addLayer(marker);
      bounds.push([photo.lat, photo.lon]);
    }
    map.addLayer(cluster);
    if (bounds.length) {
      map.fitBounds(bounds, { padding: [50, 50], maxZoom: 11 });
    } else {
      map.setView([25, 5], 2);
    }
  };

  const initLocationPicker = (el) => {
    el.dataset.ready = '1';
    const lat = Number.parseFloat(el.dataset.lat);
    const lon = Number.parseFloat(el.dataset.lon);
    const has = Number.isFinite(lat) && Number.isFinite(lon) && (lat !== 0 || lon !== 0);
    const map = L.map(el).setView(has ? [lat, lon] : [25, 5], has ? 11 : 2);
    L.tileLayer(el.dataset.tiles, tileOptions(el)).addTo(map);

    const latInput = document.getElementById('loc-lat');
    const lonInput = document.getElementById('loc-lon');
    let marker = null;
    const sync = (p) => {
      if (latInput) latInput.value = p.lat.toFixed(6);
      if (lonInput) lonInput.value = p.lng.toFixed(6);
    };
    const place = (p) => {
      if (marker) {
        marker.setLatLng(p);
      } else {
        marker = L.marker(p, { draggable: true }).addTo(map);
        marker.on('dragend', () => sync(marker.getLatLng()));
      }
      sync(p);
    };
    if (has) place({ lat, lng: lon });
    map.on('click', (event) => place(event.latlng));
    setTimeout(() => map.invalidateSize(), 80);
  };

  const initMaps = (root) => {
    if (!window.L) return;
    for (const el of root.querySelectorAll('#map[data-tiles]:not([data-ready])')) initPhotoMap(el);
    for (const el of root.querySelectorAll('.location-picker:not([data-ready])')) initLocationPicker(el);
  };

  // Leaflet is loaded lazily: HTMX hx-boost replaces the body without running
  // the new page's <head> scripts, so map.js (always included) pulls Leaflet in
  // the first time a map or picker actually appears.
  const leafletAssets = {
    css: ['/static/leaflet.css', '/static/markercluster.css'],
    js: ['/static/leaflet.js', '/static/leaflet.markercluster.js'],
  };
  let leafletPromise = null;
  const ensureLeaflet = () => {
    if (window.L && window.L.markerClusterGroup) return Promise.resolve();
    if (leafletPromise) return leafletPromise;
    leafletPromise = new Promise((resolve, reject) => {
      for (const href of leafletAssets.css) {
        const link = document.createElement('link');
        link.rel = 'stylesheet';
        link.href = href;
        document.head.appendChild(link);
      }
      const loadScript = (src) =>
        new Promise((res, rej) => {
          const script = document.createElement('script');
          script.src = src;
          script.async = false;
          script.onload = res;
          script.onerror = rej;
          document.head.appendChild(script);
        });
      (async () => {
        for (const src of leafletAssets.js) await loadScript(src);
        resolve();
      })().catch((error) => {
        leafletPromise = null;
        reject(error);
      });
    });
    return leafletPromise;
  };

  const needsMap = (root) =>
    root.querySelector('#map[data-tiles]:not([data-ready])') || root.querySelector('.location-picker:not([data-ready])');
  const maybeInit = (root) => {
    if (!needsMap(root)) return;
    ensureLeaflet().then(() => initMaps(root)).catch(() => {});
  };

  document.addEventListener('DOMContentLoaded', () => maybeInit(document));
  document.addEventListener('htmx:afterSwap', (event) => maybeInit(event.target instanceof Element ? event.target : document));
  // HTMX can settle before layout; make sure a freshly shown modal map sizes up.
  document.addEventListener('htmx:afterSettle', (event) => maybeInit(event.target instanceof Element ? event.target : document));
  if (document.readyState !== 'loading') maybeInit(document);
})();
