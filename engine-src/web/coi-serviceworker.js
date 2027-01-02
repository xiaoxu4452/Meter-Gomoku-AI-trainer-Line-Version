// SPDX-License-Identifier: GPL-3.0-only
// Minimal Cross-Origin Isolation Service Worker for static hosts (e.g. GitHub Pages).
// Adds COOP/COEP headers to same-origin responses so browsers enable SharedArrayBuffer
// for multi-threaded WebAssembly, while failing gracefully to single-threaded WASM if blocked.

if (typeof window === "undefined") {
  const ASSET_CACHE_PREFIX = "momoku-assets-";
  const MAX_RETAINED_ASSET_CACHES = 2;
  const inFlightVersioned = new Map();
  const recentCacheNames = [];

  function withIsolationHeaders(rawHeaders) {
    const headers = new Headers(rawHeaders);
    headers.set("Cross-Origin-Embedder-Policy", "require-corp");
    headers.set("Cross-Origin-Opener-Policy", "same-origin");
    headers.set("Cross-Origin-Resource-Policy", "same-origin");
    return headers;
  }

  function recordAndPruneAssetCaches(keepName) {
    const existingIdx = recentCacheNames.indexOf(keepName);
    if (existingIdx >= 0) {
      recentCacheNames.splice(existingIdx, 1);
    }
    recentCacheNames.push(keepName);
    while (recentCacheNames.length > MAX_RETAINED_ASSET_CACHES) {
      recentCacheNames.shift();
    }
    if (typeof caches === "undefined") return Promise.resolve();
    const retained = new Set(recentCacheNames);
    return caches
      .keys()
      .then((names) => {
        const assetNames = names.filter((name) => name.startsWith(ASSET_CACHE_PREFIX));
        // Only prune once more than MAX_RETAINED_ASSET_CACHES versions exist so an idle-restarted
        // SW serving an older tab never deletes a coexisting newer tab's cache.
        if (assetNames.length <= MAX_RETAINED_ASSET_CACHES) return;
        // CacheStorage.keys() returns caches in creation order; fill retained slots from
        // newest to oldest so an idle-restarted SW evicts the oldest version first.
        for (let i = assetNames.length - 1; i >= 0; --i) {
          if (retained.size >= MAX_RETAINED_ASSET_CACHES) break;
          retained.add(assetNames[i]);
        }
        return Promise.all(
          assetNames
            .filter((name) => !retained.has(name))
            .map((name) => caches.delete(name))
        );
      })
      .catch(() => {});
  }

  function buildResponseFromEntry(entry) {
    const noBody = entry.status === 204 || entry.status === 205 || entry.status === 304;
    return new Response(noBody ? null : entry.body, {
      status: entry.status,
      statusText: entry.statusText,
      headers: new Headers(entry.headers),
    });
  }

  function withTimeout(promise, timeoutMs, fallbackValue) {
    let timer = null;
    return Promise.race([
      Promise.resolve(promise).catch(() => fallbackValue),
      new Promise((resolve) => {
        timer = setTimeout(() => resolve(fallbackValue), timeoutMs);
      }),
    ]).finally(() => {
      if (timer !== null) clearTimeout(timer);
    });
  }

  function matchCacheWithTimeout(cacheName, cacheKey, timeoutMs = 400) {
    if (typeof caches === "undefined") return Promise.resolve(null);
    return withTimeout(
      caches.open(cacheName).then((cache) => cache.match(cacheKey)),
      timeoutMs,
      null
    );
  }

  // Immutable versioned (?v=<sha>) same-origin assets (app.js, worker.js, wasm/*.js, wasm/*.wasm):
  // - Serve immediately from Cache Storage across visits and across all Emscripten pthread sub-workers.
  // - Deduplicate concurrent cold-load fetches so 16-32+ pthread workers share a single network request.
  // - Guard Cache Storage reads with a short timeout so Safari Private Browsing never hangs on ephemeral storage.
  async function serveVersionedAsset(event, req, url, assetVer) {
    const cacheName = ASSET_CACHE_PREFIX + assetVer;
    const cacheKey = url.href;

    const hit = await matchCacheWithTimeout(cacheName, cacheKey, 400);
    if (hit) {
      const pruneTask = recordAndPruneAssetCaches(cacheName);
      if (typeof event.waitUntil === "function") event.waitUntil(pruneTask);
      return hit;
    }

    let loadPromise = inFlightVersioned.get(cacheKey);
    if (!loadPromise) {
      let cacheWriteDone = Promise.resolve();
      loadPromise = (async () => {
        const response = await fetch(req);
        if (response.status === 0) {
          return { opaque: true };
        }
        const headers = withIsolationHeaders(response.headers);
        const noBody = response.status === 204 || response.status === 205 || response.status === 304;
        const body = noBody ? null : await response.arrayBuffer();
        const entry = {
          opaque: false,
          status: response.status,
          statusText: response.statusText,
          headers: Array.from(headers.entries()),
          body,
        };
        if (response.ok && response.status === 200 && typeof caches !== "undefined") {
          cacheWriteDone = withTimeout(
            caches
              .open(cacheName)
              .then((cache) => cache.put(cacheKey, buildResponseFromEntry(entry)))
              .then(() => recordAndPruneAssetCaches(cacheName)),
            1500,
            undefined
          );
          if (typeof event.waitUntil === "function") {
            event.waitUntil(cacheWriteDone);
          }
        }
        return entry;
      })();
      inFlightVersioned.set(cacheKey, loadPromise);
      const cleanup = () => {
        if (inFlightVersioned.get(cacheKey) === loadPromise) {
          inFlightVersioned.delete(cacheKey);
        }
      };
      // Keep dedup entry alive until background cache.put settles so staggered sub-workers
      // never miss Cache Storage and issue a duplicate network fetch; swallow rejections here
      // because callers await loadPromise directly (prevents extra unhandledrejection events).
      loadPromise.then(() => cacheWriteDone.then(cleanup, cleanup), cleanup);
    }

    const entry = await loadPromise;
    if (entry.opaque) {
      return fetch(req);
    }
    return buildResponseFromEntry(entry);
  }

  self.addEventListener("install", () => self.skipWaiting());
  self.addEventListener("activate", (event) => event.waitUntil(self.clients.claim()));

  self.addEventListener("fetch", (event) => {
    const req = event.request;
    if (req.cache === "only-if-cached" && req.mode !== "same-origin") {
      return;
    }
    const url = new URL(req.url);
    if (url.origin !== self.location.origin) {
      return;
    }

    const assetVer = url.searchParams.get("v");
    const isImmutableAsset =
      req.method === "GET" &&
      req.mode !== "navigate" &&
      !req.headers.has("range") &&
      Boolean(assetVer) &&
      /^[A-Za-z0-9._-]{1,64}$/.test(assetVer) &&
      !url.pathname.endsWith("/coi-serviceworker.js");

    if (isImmutableAsset) {
      event.respondWith(
        serveVersionedAsset(event, req, url, assetVer).catch((err) => {
          console.error("[coi-sw] versioned fetch error:", err);
          return Response.error();
        })
      );
      return;
    }

    // Always revalidate HTML navigations (ETag / 304) and SW script updates so mobile Safari
    // never stays pinned to a stale index.html or legacy uncached coi-serviceworker.js.
    const mustRevalidate =
      req.mode === "navigate" || url.pathname.endsWith("/coi-serviceworker.js");
    const fetchPromise = mustRevalidate
      ? fetch(req.url, { cache: "no-cache", credentials: "same-origin" }).catch(() => fetch(req))
      : fetch(req);

    event.respondWith(
      fetchPromise
        .then((response) => {
          if (response.status === 0) return response;
          return new Response(response.body, {
            status: response.status,
            statusText: response.statusText,
            headers: withIsolationHeaders(response.headers),
          });
        })
        .catch((err) => {
          console.error("[coi-sw] fetch error:", err);
          return Response.error();
        })
    );
  });
} else {
  (function registerCoiServiceWorker() {
    if (!("serviceWorker" in navigator)) return;
    if (!window.isSecureContext) return;
    // Allow opting out via ?coi=0 for debugging single-thread fallback.
    if (new URLSearchParams(window.location.search).get("coi") === "0") return;
    // On hosts with native HTTP COOP/COEP (e.g. Cloudflare Pages), crossOriginIsolated is
    // already true without any Service Worker controller — skip registration completely.
    // On static hosts where coi-serviceworker IS controlling the page, still call register()
    // with updateViaCache: "none" so existing devices upgrade immediately to newer SW builds.
    if (window.crossOriginIsolated && !navigator.serviceWorker.controller) return;

    const RELOAD_KEY = "momoku-coi-reloaded";
    navigator.serviceWorker
      .register("./coi-serviceworker.js", { updateViaCache: "none" })
      .then((reg) => {
        if (navigator.serviceWorker.controller) {
          reg.update().catch(() => {});
        }
        const triggerReload = () => {
          try {
            if (!window.crossOriginIsolated && sessionStorage.getItem(RELOAD_KEY) !== "1") {
              sessionStorage.setItem(RELOAD_KEY, "1");
              window.location.reload();
            }
          } catch {}
        };
        if (reg.active && !navigator.serviceWorker.controller) {
          triggerReload();
        }
        reg.addEventListener("updatefound", () => {
          const worker = reg.installing;
          if (!worker) return;
          worker.addEventListener("statechange", () => {
            if (worker.state === "activated") {
              triggerReload();
            }
          });
        });
      })
      .catch(() => {
        // Ignore: app automatically falls back to single-threaded WASM.
      });
  })();
}
