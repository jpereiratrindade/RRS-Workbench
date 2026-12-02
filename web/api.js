(() => {
  "use strict";

  async function requestJson(url, options = {}) {
    const resp = await fetch(url, {
      cache: "no-store",
      ...options,
      headers: {
        Accept: "application/json",
        ...(options.headers || {}),
      },
    });

    const text = await resp.text();
    let payload = null;
    try {
      payload = text ? JSON.parse(text) : {};
    } catch {
      const err = new Error(`Resposta não-JSON (${resp.status}) em ${url}`);
      err.status = resp.status;
      err.code = "INVALID_JSON";
      throw err;
    }

    if (!resp.ok || payload.ok === false) {
      const errObj = payload && payload.error ? payload.error : {};
      const err = new Error(errObj.message || `Erro HTTP ${resp.status} em ${url}`);
      err.status = resp.status;
      err.code = errObj.code || "HTTP_ERROR";
      err.detail = errObj.detail || "";
      err.payload = payload;
      throw err;
    }

    return payload;
  }

  async function contractGet(path) {
    const payload = await requestJson(`/api${path}`);
    return payload && Object.prototype.hasOwnProperty.call(payload, "result")
      ? payload.result
      : payload;
  }

  async function contractPost(path, bodyObj) {
    const payload = await requestJson(`/api${path}`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(bodyObj),
    });
    return payload && Object.prototype.hasOwnProperty.call(payload, "result")
      ? payload.result
      : payload;
  }

  window.RRSWApi = {
    getWorkbenchInfo() {
      return requestJson("/workbench/info");
    },
    setUpstream(upstreamUrl) {
      return requestJson("/workbench/upstream", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ upstream: upstreamUrl }),
      });
    },
    getHealth() {
      return requestJson("/api/health");
    },
    verifyStore() {
      return requestJson("/api/v0.1/verify");
    },
    listMigrations() {
      return contractGet("/v0.1/migrations");
    },
    listSpaces() {
      return contractGet("/v0.1/spaces");
    },
    getSpaceState(spaceId) {
      return contractGet(`/v0.1/spaces/${encodeURIComponent(spaceId)}`);
    },
    getState(stateId) {
      return contractGet(`/v0.1/states/${encodeURIComponent(stateId)}`);
    },
    getTrajectory(spaceId) {
      return contractGet(`/v0.1/spaces/${encodeURIComponent(spaceId)}/trajectory`);
    },
    traceProvenance(stateId, resourceId) {
      return contractGet(
        `/v0.1/states/${encodeURIComponent(stateId)}/provenance/${encodeURIComponent(resourceId)}`
      );
    },
    projectConstituent(composedStateId, originSpaceId) {
      return contractGet(
        `/v0.1/states/${encodeURIComponent(composedStateId)}/constituents/${encodeURIComponent(originSpaceId)}`
      );
    },
    exportSpaceBundle(spaceId) {
      return contractGet(`/v0.1/spaces/${encodeURIComponent(spaceId)}/bundle`);
    },
    importSpaceBundle(bundle) {
      return contractPost("/v0.1/bundles/import", { bundle });
    },
  };
})();

