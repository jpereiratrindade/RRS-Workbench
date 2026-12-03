(() => {
  "use strict";

  function isStructuredVerifyReport(payload) {
    return (
      payload &&
      typeof payload === "object" &&
      typeof payload.ok === "boolean" &&
      Boolean(
        payload.invariants ||
          payload.replay ||
          payload.validation ||
          (payload.error && payload.error.code === "INVARIANT_VIOLATION")
      )
    );
  }

  async function requestJson(url, options = {}) {
    const { allowStructuredStatus, ...fetchOpts } = options;
    const resp = await fetch(url, {
      cache: "no-store",
      ...fetchOpts,
      headers: {
        Accept: "application/json",
        ...(fetchOpts.headers || {}),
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

    if (
      Array.isArray(allowStructuredStatus) &&
      allowStructuredStatus.includes(resp.status) &&
      isStructuredVerifyReport(payload)
    ) {
      return { ...payload, _httpStatus: resp.status };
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

  async function contractGet(path, opts = {}) {
    const payload = await requestJson(`/api${path}`, opts);
    return payload && Object.prototype.hasOwnProperty.call(payload, "result")
      ? payload.result
      : payload;
  }

  async function contractPost(path, bodyObj, opts = {}) {
    const payload = await requestJson(`/api${path}`, {
      ...opts,
      method: "POST",
      headers: { "Content-Type": "application/json", ...(opts.headers || {}) },
      body: JSON.stringify(bodyObj),
    });
    return payload && Object.prototype.hasOwnProperty.call(payload, "result")
      ? payload.result
      : payload;
  }

  window.RRSWApi = {
    getWorkbenchInfo(opts = {}) {
      return requestJson("/workbench/info", opts);
    },
    getSessionStatus(opts = {}) {
      return requestJson("/workbench/session", opts);
    },
    authenticateSession(token, opts = {}) {
      return requestJson("/workbench/session", {
        ...opts,
        method: "POST",
        headers: { "Content-Type": "application/json", ...(opts.headers || {}) },
        body: JSON.stringify({ token }),
      });
    },
    logoutSession(opts = {}) {
      return requestJson("/workbench/session/logout", {
        ...opts,
        method: "POST",
      });
    },
    listAuditEvents(opts = {}) {
      return requestJson("/workbench/audit", opts);
    },
    setUpstream(upstreamUrl, opts = {}) {
      return requestJson("/workbench/upstream", {
        ...opts,
        method: "POST",
        headers: { "Content-Type": "application/json", ...(opts.headers || {}) },
        body: JSON.stringify({ upstream: upstreamUrl }),
      });
    },
    getHealth(opts = {}) {
      return requestJson("/api/health", opts);
    },
    verifyStore(opts = {}) {
      return requestJson("/api/v0.1/verify", {
        ...opts,
        allowStructuredStatus: [422],
      });
    },
    listMigrations(opts = {}) {
      return contractGet("/v0.1/migrations", opts);
    },
    listSpaces(opts = {}) {
      return contractGet("/v0.1/spaces", opts);
    },
    getSpaceState(spaceId, opts = {}) {
      return contractGet(`/v0.1/spaces/${encodeURIComponent(spaceId)}`, opts);
    },
    getState(stateId, opts = {}) {
      return contractGet(`/v0.1/states/${encodeURIComponent(stateId)}`, opts);
    },
    getTrajectory(spaceId, opts = {}) {
      return contractGet(`/v0.1/spaces/${encodeURIComponent(spaceId)}/trajectory`, opts);
    },
    traceProvenance(stateId, resourceId, opts = {}) {
      return contractGet(
        `/v0.1/states/${encodeURIComponent(stateId)}/provenance/${encodeURIComponent(resourceId)}`,
        opts
      );
    },
    projectConstituent(composedStateId, originSpaceId, opts = {}) {
      return contractGet(
        `/v0.1/states/${encodeURIComponent(composedStateId)}/constituents/${encodeURIComponent(originSpaceId)}`,
        opts
      );
    },
    exportSpaceBundle(spaceId, opts = {}) {
      return contractGet(`/v0.1/spaces/${encodeURIComponent(spaceId)}/bundle`, opts);
    },
    importSpaceBundle(bundle, opts = {}) {
      return contractPost("/v0.1/bundles/import", { bundle }, opts);
    },
    listIngestProposals(opts = {}) {
      return requestJson("/workbench/ingest/proposals", opts);
    },
    stageIngestProposal(filename, rawJson, opts = {}) {
      return requestJson("/workbench/ingest/proposals", {
        ...opts,
        method: "POST",
        headers: { "Content-Type": "application/json", ...(opts.headers || {}) },
        body: JSON.stringify({ filename, raw_json: rawJson }),
      });
    },
    getIngestProposal(proposalId, opts = {}) {
      return requestJson(`/workbench/ingest/proposals/${encodeURIComponent(proposalId)}`, opts);
    },
    incorporateIngestProposal(proposalId, payload, opts = {}) {
      return requestJson(
        `/workbench/ingest/proposals/${encodeURIComponent(proposalId)}/incorporate`,
        {
          ...opts,
          method: "POST",
          headers: { "Content-Type": "application/json", ...(opts.headers || {}) },
          body: JSON.stringify(payload),
        }
      );
    },
    listTranscripts(opts = {}) {
      return requestJson("/workbench/transcripts", opts);
    },
    getTranscript(recordId, opts = {}) {
      return requestJson(`/workbench/transcripts/${encodeURIComponent(recordId)}`, opts);
    },
    registerTranscript(payload, opts = {}) {
      return requestJson("/workbench/transcripts", {
        ...opts,
        method: "POST",
        headers: { "Content-Type": "application/json", ...(opts.headers || {}) },
        body: JSON.stringify(payload),
      });
    },
    listRequests(opts = {}) {
      return requestJson("/workbench/requests", opts);
    },
    getRequest(requestId, opts = {}) {
      return requestJson(`/workbench/requests/${encodeURIComponent(requestId)}`, opts);
    },
    createRequest(payload, opts = {}) {
      return requestJson("/workbench/requests", {
        ...opts,
        method: "POST",
        headers: { "Content-Type": "application/json", ...(opts.headers || {}) },
        body: JSON.stringify(payload),
      });
    },
    exportRequestUrl(requestId) {
      return `/workbench/requests/${encodeURIComponent(requestId)}/export`;
    },
    cancelRequest(requestId, reason = "", opts = {}) {
      return requestJson(`/workbench/requests/${encodeURIComponent(requestId)}/cancel`, {
        ...opts,
        method: "POST",
        headers: { "Content-Type": "application/json", ...(opts.headers || {}) },
        body: JSON.stringify({ reason }),
      });
    },
    submitRequestResponse(requestId, payload, opts = {}) {
      return requestJson(`/workbench/requests/${encodeURIComponent(requestId)}/responses`, {
        ...opts,
        method: "POST",
        headers: { "Content-Type": "application/json", ...(opts.headers || {}) },
        body: JSON.stringify(payload),
        allowStructuredStatus: [422],
      });
    },
    rejectRequestResponse(requestId, responseId, reason = "", opts = {}) {
      return requestJson(
        `/workbench/requests/${encodeURIComponent(requestId)}/responses/${encodeURIComponent(responseId)}/reject`,
        {
          ...opts,
          method: "POST",
          headers: { "Content-Type": "application/json", ...(opts.headers || {}) },
          body: JSON.stringify({ reason }),
        }
      );
    },
    incorporateRequestResponse(requestId, responseId, payload, opts = {}) {
      return requestJson(
        `/workbench/requests/${encodeURIComponent(requestId)}/responses/${encodeURIComponent(responseId)}/incorporate`,
        {
          ...opts,
          method: "POST",
          headers: { "Content-Type": "application/json", ...(opts.headers || {}) },
          body: JSON.stringify(payload),
        }
      );
    },
    investigateSpace(spaceId, opts = {}) {
      return requestJson(`/workbench/investigate/${encodeURIComponent(spaceId)}`, opts);
    },
  };
})();
