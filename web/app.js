(() => {
  "use strict";

  const Api = window.RRSWApi;
  const Views = window.RRSWViews;
  const { el, truncate, getIdentityLabel, getDescriptorsFor, getResourceOrigins } = Views;

  const appState = {
    info: null,
    spaces: [],
    activeSpaceId: null,
    activeHeadStateId: null,
    activeState: null,
    trajectory: [],
    activeTab: "network",
    selection: null,
    provenanceCache: new Map(),
    constituentFilterSpace: null,
    constituentFilterIds: null,
    ingestProposals: [],
    activeProposalId: null,
    activeProposalDetail: null,
    transcripts: [],
    priorAnalyses: [],
    activeTranscriptDetail: null,
    requests: [],
    activeRequestId: null,
    activeRequestDetail: null,
    activeInvestigation: null,
    uiState: {
      networkSearch: "",
      showEdgeLabels: false,
      showCorrespondences: true,
      viewport: { x: 0, y: 0, scale: 1 },
      nodePositions: new Map(),
      matrixMode: "relations",
      matrixSearch: "",
      descriptorDimension: "",
      descriptorStatus: "active",
      descriptorSearch: "",
      compareLeftId: "",
      compareRightId: "",
      compareStates: new Map(),
      archiveSearch: "",
      archiveRegisteredBy: "",
      selectedRecordIds: new Set(),
      investigateSourceFilter: "",
      investigateEpiFilter: "",
      investigateAnchor: null,
      hideMetaNodes: false,
      researchSubtab: "overview",
      investigateSelectedId: null,
      investigateQuery: "",
    },
  };

  const guards = {
    upstreamEpoch: 0,
    spaceSeq: 0,
    stateSeq: 0,
    constituentSeq: 0,
    compareSeq: 0,
    provenanceSeq: 0,
    ingestSeq: 0,
    archiveSeq: 0,
    researchSeq: 0,
    investigateSeq: 0,
    refreshCtrl: null,
    spaceCtrl: null,
    stateCtrl: null,
    constituentCtrl: null,
    compareCtrl: null,
    provenanceCtrl: null,
    ingestCtrl: null,
    archiveCtrl: null,
    researchCtrl: null,
    investigateCtrl: null,
  };

  function nextSignal(ctrlKey) {
    if (guards[ctrlKey]) {
      guards[ctrlKey].abort();
    }
    const ctrl = typeof AbortController === "function" ? new AbortController() : null;
    guards[ctrlKey] = ctrl;
    return ctrl ? ctrl.signal : undefined;
  }

  function abortFlows(keys) {
    for (const k of keys) {
      if (guards[k]) {
        guards[k].abort();
        guards[k] = null;
      }
    }
  }

  function isAbortError(err) {
    return Boolean(err && err.name === "AbortError");
  }

  const dom = {
    shell: document.getElementById("workbench-shell") || document.querySelector?.(".workbench-shell"),
    connBadge: document.getElementById("conn-badge"),
    connText: document.getElementById("conn-text"),
    osIdentityRow: document.getElementById("os-identity-row"),
    osIdentityBadge: document.getElementById("os-identity-badge"),
    osIdentityText: document.getElementById("os-identity-text"),
    upstreamForm: document.getElementById("upstream-form"),
    upstreamInput: document.getElementById("upstream-input"),
    adapterMode: document.getElementById("adapter-mode"),
    workbenchVersion: document.getElementById("workbench-version"),
    verifyBtn: document.getElementById("verify-btn"),
    refreshBtn: document.getElementById("refresh-btn"),
    spacesList: document.getElementById("spaces-list"),
    exportBundleBtn: document.getElementById("export-bundle-btn"),
    importBundleLabel: document.getElementById("import-bundle-label"),
    importBundleInput: document.getElementById("import-bundle-input"),
    openArchiveTabBtn: document.getElementById("open-archive-tab-btn"),
    archiveCount: document.getElementById("archive-count"),
    openResearchTabBtn: document.getElementById("open-research-tab-btn"),
    requestsCount: document.getElementById("requests-count"),
    ingestProposalInput: document.getElementById("ingest-proposal-input"),
    openIngestTabBtn: document.getElementById("open-ingest-tab-btn"),
    ingestCount: document.getElementById("ingest-count"),
    benchNavSection: document.getElementById("bench-nav-section"),
    benchNavKicker: document.getElementById("bench-nav-kicker"),
    benchSidebarNav: document.getElementById("bench-sidebar-nav"),
    structNavBtns: Array.from(document.querySelectorAll(".struct-tab-btn")),
    activeSpaceLabel: document.getElementById("active-space-label"),
    activeStateBadge: document.getElementById("active-state-badge"),
    historicalBadge: document.getElementById("historical-badge"),
    backToHeadBtn: document.getElementById("back-to-head-btn"),
    activeDigest: document.getElementById("active-digest"),
    copyDigestBtn: document.getElementById("copy-digest-btn"),
    stateCounters: document.getElementById("state-counters"),
    constituentsBar: document.getElementById("constituents-bar"),
    constituentsPills: document.getElementById("constituents-pills"),
    tabBtns: Array.from(document.querySelectorAll(".tab-btn")),
    mainStage: document.getElementById("main-stage"),
    revisionBar: document.getElementById("revision-bar"),
    revisionPills: document.getElementById("revision-pills"),
    inspectorBody: document.getElementById("inspector-body"),
    clearSelectionBtn: document.getElementById("clear-selection-btn"),
    notice: document.getElementById("notice"),
    modal: document.getElementById("modal"),
    modalTitle: document.getElementById("modal-title"),
    modalBody: document.getElementById("modal-body"),
    modalCloseBtn: document.getElementById("modal-close-btn"),
  };

  let noticeTimer = null;
  function showNotice(message, isError = false) {
    if (noticeTimer) clearTimeout(noticeTimer);
    dom.notice.textContent = message;
    dom.notice.className = `notice${isError ? " error" : ""}`;
    dom.notice.hidden = false;
    noticeTimer = setTimeout(() => {
      dom.notice.hidden = true;
    }, 4800);
  }

  function setConnectionStatus(ok, label) {
    dom.connBadge.className = `status-pill ${ok ? "status-ok" : "status-err"}`;
    dom.connText.textContent = label;
  }

  function renderOsIdentityBadge(info, authenticated = true) {
    if (!dom.osIdentityRow || !dom.osIdentityBadge || !dom.osIdentityText) return;
    const osId = info?.os_identity;
    if (!osId && authenticated) {
      dom.osIdentityRow.hidden = true;
      return;
    }
    dom.osIdentityRow.hidden = false;
    if (authenticated) {
      const shortName = osId.username || osId.account || "OS";
      const fullActor = osId.canonical_actor || osId.account || shortName;
      const modeLabel = info?.identity_mode || "os-enforced";
      const sessLabel = info?.session_auth_required ? "token OS" : "local";
      dom.osIdentityBadge.className = "status-pill status-logged";
      dom.osIdentityText.textContent = `Logado · ${shortName}`;
      dom.osIdentityBadge.title = `Logado via OS: ${fullActor} · uid=${osId.uid ?? "—"} · modo=${modeLabel} · sessão=${sessLabel}`;
    } else {
      dom.osIdentityBadge.className = "status-pill status-unauth";
      dom.osIdentityText.textContent = "Não autenticado";
      dom.osIdentityBadge.title = osId?.account
        ? `Sessão OS de ${osId.account} aguardando desbloqueio por token`
        : "Sessão OS aguardando token";
    }
  }

  function renderSessionUnlock(sessionInfo) {
    const osId = sessionInfo?.os_identity;
    const ownerLabel = osId?.canonical_actor || osId?.account || "usuário local do OS";
    const tokenInput = el("input", {
      type: "password",
      placeholder: "Cole o token da sessão OS",
      autocomplete: "off",
      required: true,
    });
    const submitBtn = el("button", {
      type: "submit",
      className: "btn btn-sm",
      textContent: "Desbloquear sessão OS",
    });
    const errMsg = el("p", { className: "muted-small", hidden: true });
    const form = el(
      "form",
      {
        className: "auth-form",
        onSubmit: async (ev) => {
          ev.preventDefault();
          const tok = tokenInput.value.trim();
          if (!tok) return;
          submitBtn.disabled = true;
          errMsg.hidden = true;
          try {
            await Api.authenticateSession(tok);
            await refreshSpacesAndHealth();
          } catch (authErr) {
            errMsg.textContent = authErr.message || "Token inválido.";
            errMsg.hidden = false;
            submitBtn.disabled = false;
          }
        },
      },
      [
        el("label", { className: "kv-key", textContent: "Token de sessão OS" }),
        tokenInput,
        errMsg,
        el("div", { className: "modal-actions" }, [submitBtn]),
      ]
    );
    dom.mainStage.replaceChildren(
      el("div", { className: "session-lock-card" }, [
        el("h2", { textContent: "Sessão OS protegida por token" }),
        el("p", {
          textContent: `Esta instância do RRS-Workbench pertence a '${ownerLabel}'. Abra pela URL exibida na inicialização do servidor (ou pelo script rrsw-open) ou informe o token de sessão gravado no arquivo 0600 do seu login.`,
        }),
        form,
      ])
    );
  }

  function openModal(title, contentNodes) {
    dom.modalTitle.textContent = title;
    dom.modalBody.replaceChildren(...(Array.isArray(contentNodes) ? contentNodes : [contentNodes]));
    dom.modal.showModal();
  }

  function renderSpacesList() {
    dom.spacesList.innerHTML = "";
    if (appState.spaces.length === 0) {
      dom.spacesList.appendChild(
        el("li", { className: "muted-small", textContent: "Nenhum espaço encontrado no store." })
      );
      return;
    }

    const groups = [
      { title: "Transcrições", items: [], isAux: false },
      { title: "Análises", items: [], isAux: false },
      { title: "Espaços", items: [], isAux: false },
      { title: "Envelopes auxiliares", items: [], isAux: true },
    ];
    for (const sp of appState.spaces) {
      const id = sp.space_id || "";
      if (id.startsWith("tr_")) groups[0].items.push(sp);
      else if (id.startsWith("an_")) groups[1].items.push(sp);
      else if (id.startsWith("env_")) groups[3].items.push(sp);
      else groups[2].items.push(sp);
    }

    const nonEmptyGroups = groups.filter((g) => g.items.length > 0);
    const showGroupHeaders =
      nonEmptyGroups.length > 1 ||
      groups[0].items.length > 0 ||
      groups[1].items.length > 0 ||
      groups[3].items.length > 0;

    for (const g of nonEmptyGroups) {
      if (showGroupHeaders) {
        dom.spacesList.appendChild(el("li", { className: "space-group-label", textContent: g.title }));
      }
      for (const sp of g.items) {
        const revTag = sp.head_state_id.includes("@")
          ? sp.head_state_id.split("@").pop()
          : `r${sp.revisions}`;
        const btn = el(
          "button",
          {
            type: "button",
            className: `space-item-btn${g.isAux ? " aux-space" : ""}${
              sp.space_id === appState.activeSpaceId ? " active" : ""
            }`,
            onClick: () => selectSpace(sp.space_id),
          },
          [
            el("span", { className: "space-item-name", textContent: sp.space_id }),
            el("span", { className: "space-item-rev", textContent: revTag }),
          ]
        );
        dom.spacesList.appendChild(el("li", {}, btn));
      }
    }
  }

  function renderHeader() {
    const st = appState.activeState;
    if (!st) {
      dom.activeSpaceLabel.textContent = "Nenhum espaço selecionado";
      dom.activeStateBadge.hidden = true;
      dom.historicalBadge.hidden = true;
      dom.backToHeadBtn.hidden = true;
      dom.activeDigest.textContent = "—";
      dom.copyDigestBtn.hidden = true;
      dom.stateCounters.innerHTML = "";
      dom.constituentsBar.hidden = true;
      dom.exportBundleBtn.disabled = true;
      return;
    }

    const isHistorical =
      appState.activeHeadStateId && st.state_id !== appState.activeHeadStateId;

    dom.activeSpaceLabel.textContent = st.space_id;
    dom.activeStateBadge.textContent = st.state_id;
    dom.activeStateBadge.hidden = false;
    dom.historicalBadge.hidden = !isHistorical;
    dom.backToHeadBtn.hidden = !isHistorical;

    dom.activeDigest.textContent = truncate(st.state_digest, 24);
    dom.activeDigest.title = st.state_digest;
    dom.copyDigestBtn.hidden = false;
    dom.exportBundleBtn.disabled = false;

    const counters = [
      ["identidades", (st.identities || []).length],
      ["descritores", (st.descriptors || []).length],
      ["relações", (st.relations || []).length],
      ["correspondências", (st.correspondences || []).length],
      ["materialidades", (st.materialities || []).length],
      ["contextos", (st.contexts || []).length],
    ];
    dom.stateCounters.replaceChildren(
      ...counters.map(([label, count]) =>
        el("span", { className: "counter-chip" }, [el("strong", { textContent: String(count) }), ` ${label}`])
      )
    );

    const constituentStates = st.constituent_states || [];
    if (constituentStates.length > 0) {
      const originSpaces = constituentStates.map((cs) => cs.split("@")[0]);
      const pills = [
        el("button", {
          type: "button",
          className: `constituent-pill${appState.constituentFilterSpace === null ? " active" : ""}`,
          textContent: "Todos os constituintes",
          onClick: () => setConstituentFilter(null),
        }),
        ...originSpaces.map((originSpaceId, idx) =>
          el("button", {
            type: "button",
            className: `constituent-pill${
              appState.constituentFilterSpace === originSpaceId ? " active" : ""
            }`,
            textContent: `${originSpaceId} (${constituentStates[idx]})`,
            onClick: () => setConstituentFilter(originSpaceId),
          })
        ),
      ];
      dom.constituentsPills.replaceChildren(...pills);
      dom.constituentsBar.hidden = false;
    } else {
      dom.constituentsBar.hidden = true;
    }
  }

  function renderRevisionBar() {
    const labTab =
      appState.activeTab === "archive" ||
      appState.activeTab === "research" ||
      appState.activeTab === "ingest";
    if (labTab || !appState.activeState || appState.trajectory.length === 0) {
      dom.revisionBar.hidden = true;
      return;
    }

    dom.revisionBar.hidden = false;
    dom.revisionPills.replaceChildren(
      ...appState.trajectory.map((item) =>
        el("button", {
          type: "button",
          className: `rev-pill${item.state_id === appState.activeState.state_id ? " active" : ""}`,
          textContent: `r${item.revision}`,
          title: `${item.state_id} · ${item.operation}`,
          onClick: () => loadStateById(item.state_id),
        })
      )
    );
  }

  function selectResource(sel) {
    appState.selection = sel;
    renderStage();
    renderInspector();
  }

  function renderActiveTabButtons() {
    for (const btn of dom.tabBtns) {
      btn.classList.toggle("active", btn.dataset.tab === appState.activeTab);
    }
    for (const btn of dom.structNavBtns || []) {
      btn.classList.toggle("active", btn.dataset.structTab === appState.activeTab);
    }
    if (dom.openArchiveTabBtn) {
      dom.openArchiveTabBtn.classList.toggle("active", appState.activeTab === "archive");
    }
    if (dom.openResearchTabBtn) {
      dom.openResearchTabBtn.classList.toggle(
        "active",
        appState.activeTab === "research" &&
          (!appState.activeInvestigation?.ok || appState.uiState.researchSubtab === "requests")
      );
    }
    if (dom.openIngestTabBtn) {
      dom.openIngestTabBtn.classList.toggle("active", appState.activeTab === "ingest");
    }
  }

  function syncLayoutChrome() {
    const hasBench = Boolean(appState.activeInvestigation?.ok);
    const isBancada =
      appState.activeTab === "research" &&
      hasBench &&
      appState.uiState.researchSubtab !== "requests";

    if (dom.benchNavSection) {
      dom.benchNavSection.hidden = !hasBench;
    }
    if (dom.benchSidebarNav && typeof Views.renderBenchSidebarNav === "function") {
      Views.renderBenchSidebarNav(dom.benchSidebarNav, dom.benchNavKicker, {
        activeInvestigation: appState.activeInvestigation,
        activeTab: appState.activeTab,
        uiState: appState.uiState,
        onSelectSubtab: (subtabId) => {
          appState.activeTab = "research";
          appState.uiState.researchSubtab = subtabId;
          appState.uiState.investigateQuery = "";
          renderStage();
          renderInspector();
        },
      });
    }

    if (dom.shell?.classList) {
      const wide =
        appState.activeTab === "archive" ||
        (appState.activeTab === "research" && !isBancada && !appState.selection);
      dom.shell.classList.toggle("wide-stage", wide);
      dom.shell.classList.toggle("bancada-mode", isBancada);
    }
  }

  function renderStage() {
    renderActiveTabButtons();
    syncLayoutChrome();
    renderRevisionBar();

    if (appState.activeTab === "archive") {
      const analyses =
        appState.priorAnalyses && appState.priorAnalyses.length > 0
          ? appState.priorAnalyses
          : (appState.spaces || []).filter((s) => s.space_id && s.space_id.startsWith("an_"));
      Views.renderArchiveView(dom.mainStage, {
        info: appState.info,
        transcripts: appState.transcripts,
        analyses,
        activeTranscriptDetail: appState.activeTranscriptDetail,
        uiState: appState.uiState,
        onUploadTranscripts: (files, opts) => handleUploadTranscripts(files, opts),
        onSelectTranscript: (recordId) => loadTranscriptDetail(recordId),
        onOpenRequestComposer: (mode, recordIds, availAnalyses) =>
          openRequestComposer(mode, recordIds, availAnalyses, []),
        onLoadInvestigation: (spaceId) => loadInvestigation(spaceId, true),
      });
      return;
    }

    if (appState.activeTab === "research") {
      Views.renderResearchView(dom.mainStage, {
        info: appState.info,
        requests: appState.requests,
        activeRequestDetail: appState.activeRequestDetail,
        activeInvestigation: appState.activeInvestigation,
        uiState: appState.uiState,
        sidebarNavContainer: dom.benchSidebarNav,
        sidebarNavKicker: dom.benchNavKicker,
        onSelectRequest: (requestId) => loadRequestDetail(requestId, false),
        onExportRequestZip: (requestId) => handleExportRequestZip(requestId),
        onCancelRequest: (requestId) => handleCancelRequest(requestId),
        onSubmitResponse: (requestId, filename, rawJson) =>
          handleSubmitRequestResponse(requestId, filename, rawJson),
        onRejectResponse: (requestId, responseId) =>
          handleRejectRequestResponse(requestId, responseId),
        onIncorporateResponse: (requestId, responseId, payload) =>
          handleIncorporateRequestResponse(requestId, responseId, payload),
        onLoadInvestigation: (spaceId) => loadInvestigation(spaceId, true),
        onNewRequestFromAnalysis: (inv) => handleNewRequestFromAnalysis(inv),
        onOpenSpace: (spaceId, targetTab = "network") => {
          appState.activeTab = targetTab;
          selectSpace(spaceId, { stayStructural: true });
        },
        onSelect: (sel) => selectResource(sel),
        onInspectSelect: (itemId, rerenderStage = false) => {
          if (itemId) appState.uiState.investigateSelectedId = itemId;
          if (rerenderStage) renderStage();
          renderInspector();
        },
      });
      return;
    }

    if (appState.activeTab === "ingest") {
      Views.renderIngestView(dom.mainStage, {
        info: appState.info,
        proposals: appState.ingestProposals,
        activeProposalDetail: appState.activeProposalDetail,
        selection: appState.selection,
        onSelectProposal: (proposalId) => loadIngestProposal(proposalId),
        onRequestUploadProposal: () => dom.ingestProposalInput?.click(),
        onSelect: (sel) => selectResource(sel),
        onIncorporate: (proposalId, payload) => handleIncorporateProposal(proposalId, payload),
        onOpenSpace: (spaceId) => {
          appState.activeTab = "network";
          selectSpace(spaceId);
        },
      });
      return;
    }

    if (!appState.activeState) {
      dom.mainStage.replaceChildren(
        el("div", { className: "empty-stage" }, [
          el("h2", { textContent: "Nenhum espaço carregado" }),
          el("p", {
            textContent: "Conecte-se a uma instância do RRS-K e escolha um espaço na barra lateral ou abra o Acervo.",
          }),
          el("button", {
            type: "button",
            className: "btn btn-sm",
            textContent: "Ir para o Acervo",
            onClick: () => {
              appState.activeTab = "archive";
              refreshArchive();
            },
          }),
        ])
      );
      return;
    }

    const ctx = {
      state: appState.activeState,
      spaces: appState.spaces,
      trajectory: appState.trajectory,
      uiState: appState.uiState,
      selection: appState.selection,
      constituentFilterIds: appState.constituentFilterIds,
      onSelect: (sel) => selectResource(sel),
      onSelectRevision: (stateId) => loadStateById(stateId),
      onSelectCompare: (leftId, rightId) => ensureCompareStates(leftId, rightId),
    };

    if (appState.activeTab === "network") {
      Views.renderNetworkView(dom.mainStage, ctx);
    } else if (appState.activeTab === "matrix") {
      Views.renderMatrixView(dom.mainStage, ctx);
    } else if (appState.activeTab === "descriptors") {
      Views.renderDescriptorsView(dom.mainStage, ctx);
    } else if (appState.activeTab === "trajectory") {
      Views.renderTrajectoryView(dom.mainStage, ctx);
    } else if (appState.activeTab === "compare") {
      Views.renderCompareView(dom.mainStage, ctx);
    }
  }

  function renderProvenanceSection(stateId, resourceId, container) {
    const cacheKey = `${stateId}::${resourceId}`;
    const card = el("div", { className: "inspector-card" }, [
      el("h4", { textContent: "Proveniência & Fundamentações" }),
    ]);

    const buildBody = (trace) => {
      const prov = trace.provenance || {};
      const kv = el("div", { className: "kv-grid" }, [
        el("span", { className: "kv-key", textContent: "Tipo" }),
        el("span", { className: "mono", textContent: trace.kind || "—" }),
        el("span", { className: "kv-key", textContent: "Método" }),
        el("span", { className: "mono", textContent: prov.method || "—" }),
        el("span", { className: "kv-key", textContent: "Elaborado por" }),
        el("span", { textContent: prov.elaborated_by || "—" }),
        el("span", { className: "kv-key", textContent: "Autorizado por" }),
        el("span", { textContent: prov.authorized_by || "—" }),
        el("span", { className: "kv-key", textContent: "Timestamp" }),
        el("span", { className: "mono", textContent: prov.timestamp || "—" }),
      ]);
      if (prov.rationale_ref) {
        kv.appendChild(el("span", { className: "kv-key", textContent: "Justificativa" }));
        kv.appendChild(el("span", { textContent: prov.rationale_ref }));
      }
      if (prov.metadata?.os_account) {
        kv.appendChild(el("span", { className: "kv-key", textContent: "Conta OS" }));
        kv.appendChild(
          el("span", {
            className: "mono",
            textContent: `${prov.metadata.os_account}${
              prov.metadata.identity_mode ? ` (${prov.metadata.identity_mode})` : ""
            }`,
          })
        );
      }
      card.appendChild(kv);

      const origins = trace.origins || [];
      if (origins.length > 0) {
        card.appendChild(
          el("div", {}, [
            el("span", { className: "kv-key", textContent: "Origens:" }),
            " ",
            ...origins.map((o) =>
              el("span", { className: "tag mono", textContent: `${o.space_id} (${o.state_id})` })
            ),
          ])
        );
      }

      const mats = trace.resolved_materialities || [];
      card.appendChild(el("strong", { textContent: `Materialidades resolvidas (${mats.length})` }));
      if (mats.length === 0) {
        card.appendChild(el("p", { className: "muted-small", textContent: "Nenhuma materialidade direta." }));
      } else {
        card.appendChild(
          el(
            "ul",
            { className: "inspector-list" },
            mats.map((m) =>
              el("li", {}, [
                el("button", {
                  type: "button",
                  className: "link-btn mono",
                  textContent: m.id,
                  onClick: () => selectResource({ type: "materiality", id: m.id, data: m }),
                }),
                el("div", { className: "muted-small", textContent: `${m.kind} · ${m.locator}` }),
              ])
            )
          )
        );
      }
    };

    if (appState.provenanceCache.has(cacheKey)) {
      buildBody(appState.provenanceCache.get(cacheKey));
      container.appendChild(card);
      return;
    }

    const loading = el("p", { className: "muted-small", textContent: "Consultando proveniência no RRS-K…" });
    card.appendChild(loading);
    container.appendChild(card);

    const epoch = guards.upstreamEpoch;
    const seq = ++guards.provenanceSeq;
    const signal = nextSignal("provenanceCtrl");

    Api.traceProvenance(stateId, resourceId, { signal })
      .then((trace) => {
        if (epoch !== guards.upstreamEpoch) return;
        appState.provenanceCache.set(cacheKey, trace);
        if (seq !== guards.provenanceSeq || !card.isConnected) return;
        loading.remove();
        buildBody(trace);
      })
      .catch((err) => {
        if (isAbortError(err)) return;
        if (epoch !== guards.upstreamEpoch || seq !== guards.provenanceSeq || !card.isConnected) return;
        loading.textContent = `Erro ao consultar proveniência: ${err.message}`;
      });
  }

  function renderInspector() {
    if (
      appState.activeTab === "research" &&
      appState.activeInvestigation?.ok &&
      appState.uiState.researchSubtab !== "requests" &&
      typeof Views.renderInvestigativeInspector === "function"
    ) {
      dom.clearSelectionBtn.hidden = true;
      Views.renderInvestigativeInspector(dom.inspectorBody, {
        activeInvestigation: appState.activeInvestigation,
        uiState: appState.uiState,
        onInspectSelect: (itemId, rerenderStage = false) => {
          if (itemId) appState.uiState.investigateSelectedId = itemId;
          if (rerenderStage) renderStage();
          renderInspector();
        },
      });
      return;
    }

    const st = appState.activeState;
    const sel = appState.selection;
    dom.clearSelectionBtn.hidden = !sel;

    if (sel && sel.type === "proposal-item") {
      const it = sel.data || {};
      const prov = it.provenance || {};
      const pmeta = prov.metadata || {};
      const cards = [
        el("div", { className: "inspector-card" }, [
          el("span", { className: "tag mono", textContent: `${it.kindLabel || "recurso proposto"} · op #${it.op_index ?? "—"}` }),
          el("h3", { textContent: it.id || it.dimension || it.kind || "Operação" }),
          el("div", { className: "kv-grid" }, [
            el("span", { className: "kv-key", textContent: "Espaço" }),
            el("span", { className: "mono", textContent: it.space_id || "—" }),
            it.dimension ? el("span", { className: "kv-key", textContent: "Dimensão" }) : null,
            it.dimension ? el("span", { className: "mono", textContent: it.dimension }) : null,
            it.value ? el("span", { className: "kv-key", textContent: "Valor" }) : null,
            it.value ? el("span", { textContent: it.value }) : null,
            it.source_id ? el("span", { className: "kv-key", textContent: "Origem → Destino" }) : null,
            it.source_id ? el("span", { className: "mono", textContent: `${it.source_id} → ${it.target_id}` }) : null,
            it.target_id && !it.source_id ? el("span", { className: "kv-key", textContent: "Alvo" }) : null,
            it.target_id && !it.source_id ? el("span", { className: "mono", textContent: it.target_id }) : null,
            it.digest ? el("span", { className: "kv-key", textContent: "Digest" }) : null,
            it.digest ? el("span", { className: "mono", textContent: it.digest }) : null,
            it.metadata?.epistemic_nature ? el("span", { className: "kv-key", textContent: "Natureza" }) : null,
            it.metadata?.epistemic_nature ? el("span", { className: "mono", textContent: it.metadata.epistemic_nature }) : null,
          ]),
        ]),
        el("div", { className: "inspector-card" }, [
          el("h4", { textContent: "Fundamentação & Proveniência (proposta)" }),
          el("div", { className: "kv-grid" }, [
            el("span", { className: "kv-key", textContent: "Elaborado por" }),
            el("span", { textContent: prov.elaborated_by || "—" }),
            el("span", { className: "kv-key", textContent: "Método" }),
            el("span", { className: "mono", textContent: prov.method || "—" }),
            el("span", { className: "kv-key", textContent: "Autorizado por" }),
            el("span", { className: "mono", textContent: prov.authorized_by || "(pendente)" }),
            el("span", { className: "kv-key", textContent: "Timestamp" }),
            el("span", { className: "mono", textContent: prov.timestamp || "—" }),
            el("span", { className: "kv-key", textContent: "Materialidades" }),
            el("span", { className: "mono", textContent: (prov.materiality_ids || []).join(", ") || "—" }),
            prov.rationale_ref ? el("span", { className: "kv-key", textContent: "Referência" }) : null,
            prov.rationale_ref ? el("span", { className: "mono", textContent: prov.rationale_ref }) : null,
            pmeta.os_account ? el("span", { className: "kv-key", textContent: "Conta OS" }) : null,
            pmeta.os_account
              ? el("span", {
                  className: "mono",
                  textContent: `${pmeta.os_account}${pmeta.identity_mode ? ` (${pmeta.identity_mode})` : ""}`,
                })
              : null,
          ]),
          prov.evidence_quote
            ? el("div", {}, [
                el("span", { className: "kv-key", textContent: "Citação no relato:" }),
                el("blockquote", { className: "source-text-box", textContent: prov.evidence_quote }),
              ])
            : null,
          typeof prov.utf8_byte_start === "number"
            ? el("span", {
                className: "muted-small mono",
                textContent: `Bytes UTF-8: [${prov.utf8_byte_start}, ${prov.utf8_byte_end_exclusive}) · ${
                  prov.quote_verified === true
                    ? "verificado"
                    : prov.quote_verified === false
                      ? "divergente"
                      : "não verificado"
                }`,
              })
            : null,
          pmeta.authorization_status
            ? el("span", {
                className: "muted-small mono",
                textContent: `authorization_status: ${pmeta.authorization_status}`,
              })
            : null,
        ]),
      ];
      dom.inspectorBody.replaceChildren(...cards);
      return;
    }

    if (!st) {
      dom.inspectorBody.replaceChildren(
        el("p", { className: "muted", textContent: "Nenhum estado ativo para inspeção." })
      );
      return;
    }

    if (!sel) {
      const tr = st.transition || {};
      const stateCard = el("div", { className: "inspector-card" }, [
        el("h3", { textContent: st.state_id }),
        el("div", { className: "kv-grid" }, [
          el("span", { className: "kv-key", textContent: "Espaço" }),
          el("span", { className: "mono", textContent: st.space_id }),
          el("span", { className: "kv-key", textContent: "Revisão" }),
          el("span", { className: "mono", textContent: `r${st.revision}` }),
          el("span", { className: "kv-key", textContent: "Operação" }),
          el("span", { className: "mono", textContent: `${tr.operation || "—"} (seq #${tr.sequence ?? "—"})` }),
          el("span", { className: "kv-key", textContent: "Recurso afetado" }),
          el("span", { className: "mono", textContent: tr.affected_resource_id || "—" }),
          el("span", { className: "kv-key", textContent: "Pais" }),
          el("span", { className: "mono", textContent: (st.parent_state_ids || []).join(", ") || "—" }),
        ]),
      ]);

      const matsCard = el("div", { className: "inspector-card" }, [
        el("h4", { textContent: `Materialidades do estado (${(st.materialities || []).length})` }),
        el(
          "ul",
          { className: "inspector-list" },
          (st.materialities || []).map((m) =>
            el("li", {}, [
              el("button", {
                type: "button",
                className: "link-btn mono",
                textContent: m.id,
                onClick: () => selectResource({ type: "materiality", id: m.id, data: m }),
              }),
              el("div", { className: "muted-small", textContent: `${m.kind} · ${m.locator}` }),
            ])
          )
        ),
      ]);

      dom.inspectorBody.replaceChildren(stateCard, matsCard);
      return;
    }

    const cards = [];

    if (sel.type === "identity") {
      const ident = sel.data;
      const descs = getDescriptorsFor(st, ident.id);
      const outRels = (st.relations || []).filter((r) => r.source_id === ident.id);
      const inRels = (st.relations || []).filter((r) => r.target_id === ident.id);
      const corrs = (st.correspondences || []).filter(
        (c) => c.left_resource_id === ident.id || c.right_resource_id === ident.id
      );

      cards.push(
        el("div", { className: "inspector-card" }, [
          el("span", { className: "tag mono", textContent: `identidade · ${ident.id}` }),
          el("h3", { textContent: getIdentityLabel(st, ident.id) }),
          el("div", { className: "kv-grid" }, [
            el("span", { className: "kv-key", textContent: "Status" }),
            el("span", { className: "mono", textContent: ident.status }),
            el("span", { className: "kv-key", textContent: "Contexto" }),
            el("span", { className: "mono", textContent: ident.context_id || "—" }),
            el("span", { className: "kv-key", textContent: "Origens" }),
            el("span", { className: "mono", textContent: getResourceOrigins(st, ident.id).join(", ") }),
          ]),
        ])
      );

      cards.push(
        el("div", { className: "inspector-card" }, [
          el("h4", { textContent: `Descritores (${descs.length})` }),
          descs.length === 0
            ? el("p", { className: "muted-small", textContent: "Sem descritores." })
            : el(
                "ul",
                { className: "inspector-list" },
                descs.map((d) =>
                  el("li", {}, [
                    el("div", {}, [
                      el("strong", { className: "mono", textContent: d.dimension }),
                      " · ",
                      el("button", {
                        type: "button",
                        className: "link-btn mono",
                        textContent: d.id,
                        onClick: () => selectResource({ type: "descriptor", id: d.id, data: d }),
                      }),
                    ]),
                    el("div", { textContent: d.value }),
                    el("div", {
                      className: "muted-small mono",
                      textContent: `status: ${d.status}${d.supersedes ? ` · supersedes: ${d.supersedes}` : ""}`,
                    }),
                  ])
                )
              ),
        ])
      );

      cards.push(
        el("div", { className: "inspector-card" }, [
          el("h4", { textContent: `Relações (${outRels.length + inRels.length})` }),
          outRels.length + inRels.length === 0
            ? el("p", { className: "muted-small", textContent: "Nenhuma relação." })
            : el("ul", { className: "inspector-list" }, [
                ...outRels.map((r) =>
                  el("li", {}, [
                    el("button", {
                      type: "button",
                      className: "link-btn mono",
                      textContent: `→ ${r.target_id}`,
                      onClick: () => {
                        const target = (st.identities || []).find((i) => i.id === r.target_id);
                        if (target) selectResource({ type: "identity", id: target.id, data: target });
                      },
                    }),
                    el("div", { className: "muted-small", textContent: `${r.id}: ${r.kind}` }),
                  ])
                ),
                ...inRels.map((r) =>
                  el("li", {}, [
                    el("button", {
                      type: "button",
                      className: "link-btn mono",
                      textContent: `← ${r.source_id}`,
                      onClick: () => {
                        const src = (st.identities || []).find((i) => i.id === r.source_id);
                        if (src) selectResource({ type: "identity", id: src.id, data: src });
                      },
                    }),
                    el("div", { className: "muted-small", textContent: `${r.id}: ${r.kind}` }),
                  ])
                ),
              ]),
        ])
      );

      if (corrs.length > 0) {
        cards.push(
          el("div", { className: "inspector-card" }, [
            el("h4", { textContent: `Correspondências (${corrs.length})` }),
            el(
              "ul",
              { className: "inspector-list" },
              corrs.map((c) => {
                const otherId =
                  c.left_resource_id === ident.id ? c.right_resource_id : c.left_resource_id;
                return el("li", {}, [
                  el("button", {
                    type: "button",
                    className: "link-btn mono",
                    textContent: `↔ ${otherId}`,
                    onClick: () => selectResource({ type: "correspondence", id: c.id, data: c }),
                  }),
                  el("div", { className: "muted-small", textContent: `${c.id}: ${c.kind}` }),
                ]);
              })
            ),
          ])
        );
      }

      dom.inspectorBody.replaceChildren(...cards);
      renderProvenanceSection(st.state_id, ident.id, dom.inspectorBody);
      return;
    }

    if (sel.type === "relation") {
      const r = sel.data;
      cards.push(
        el("div", { className: "inspector-card" }, [
          el("span", { className: "tag mono", textContent: `relação · ${r.id}` }),
          el("h3", { textContent: r.kind }),
          el("div", { className: "kv-grid" }, [
            el("span", { className: "kv-key", textContent: "Origem" }),
            el("button", {
              type: "button",
              className: "link-btn mono",
              textContent: r.source_id,
              onClick: () => {
                const src = (st.identities || []).find((i) => i.id === r.source_id);
                if (src) selectResource({ type: "identity", id: src.id, data: src });
              },
            }),
            el("span", { className: "kv-key", textContent: "Destino" }),
            el("button", {
              type: "button",
              className: "link-btn mono",
              textContent: r.target_id,
              onClick: () => {
                const tgt = (st.identities || []).find((i) => i.id === r.target_id);
                if (tgt) selectResource({ type: "identity", id: tgt.id, data: tgt });
              },
            }),
            el("span", { className: "kv-key", textContent: "Status" }),
            el("span", { className: "mono", textContent: r.status }),
            el("span", { className: "kv-key", textContent: "Supersedes" }),
            el("span", { className: "mono", textContent: r.supersedes || "—" }),
          ]),
        ])
      );
      dom.inspectorBody.replaceChildren(...cards);
      renderProvenanceSection(st.state_id, r.id, dom.inspectorBody);
      return;
    }

    if (sel.type === "relation-group") {
      const { source, target, items } = sel.data;
      cards.push(
        el("div", { className: "inspector-card" }, [
          el("h3", { textContent: `${source.id} → ${target.id}` }),
          el("p", {
            className: "muted-small",
            textContent: `${items.length} relações registradas entre estas identidades:`,
          }),
          el(
            "ul",
            { className: "inspector-list" },
            items.map((r) =>
              el("li", {}, [
                el("button", {
                  type: "button",
                  className: "link-btn mono",
                  textContent: `${r.id}: ${r.kind}`,
                  onClick: () => selectResource({ type: "relation", id: r.id, data: r }),
                }),
                el("div", { className: "muted-small mono", textContent: `status: ${r.status}` }),
              ])
            )
          ),
        ])
      );
      dom.inspectorBody.replaceChildren(...cards);
      return;
    }

    if (sel.type === "correspondence") {
      const c = sel.data;
      cards.push(
        el("div", { className: "inspector-card" }, [
          el("span", { className: "tag mono", textContent: `correspondência · ${c.id}` }),
          el("h3", { textContent: c.kind }),
          el("div", { className: "kv-grid" }, [
            el("span", { className: "kv-key", textContent: "Esquerda" }),
            el("button", {
              type: "button",
              className: "link-btn mono",
              textContent: `${c.left_resource_id} (${c.left_state_id})`,
              onClick: () => {
                const left = (st.identities || []).find((i) => i.id === c.left_resource_id);
                if (left) selectResource({ type: "identity", id: left.id, data: left });
              },
            }),
            el("span", { className: "kv-key", textContent: "Direita" }),
            el("button", {
              type: "button",
              className: "link-btn mono",
              textContent: `${c.right_resource_id} (${c.right_state_id})`,
              onClick: () => {
                const right = (st.identities || []).find((i) => i.id === c.right_resource_id);
                if (right) selectResource({ type: "identity", id: right.id, data: right });
              },
            }),
            el("span", { className: "kv-key", textContent: "Status" }),
            el("span", { className: "mono", textContent: c.status }),
          ]),
        ])
      );
      dom.inspectorBody.replaceChildren(...cards);
      renderProvenanceSection(st.state_id, c.id, dom.inspectorBody);
      return;
    }

    if (sel.type === "correspondence-group") {
      const { source, target, items } = sel.data;
      cards.push(
        el("div", { className: "inspector-card" }, [
          el("h3", { textContent: `${source.id} ↔ ${target.id}` }),
          el("p", {
            className: "muted-small",
            textContent: `${items.length} correspondências registradas entre estas identidades:`,
          }),
          el(
            "ul",
            { className: "inspector-list" },
            items.map((c) =>
              el("li", {}, [
                el("button", {
                  type: "button",
                  className: "link-btn mono",
                  textContent: `${c.id}: ${c.kind}`,
                  onClick: () => selectResource({ type: "correspondence", id: c.id, data: c }),
                }),
                el("div", { className: "muted-small mono", textContent: `status: ${c.status}` }),
              ])
            )
          ),
        ])
      );
      dom.inspectorBody.replaceChildren(...cards);
      return;
    }

    if (sel.type === "descriptor") {
      const d = sel.data;
      cards.push(
        el("div", { className: "inspector-card" }, [
          el("span", { className: "tag mono", textContent: `descritor · ${d.id}` }),
          el("h3", { textContent: d.dimension }),
          el("p", { textContent: d.value }),
          el("div", { className: "kv-grid" }, [
            el("span", { className: "kv-key", textContent: "Alvo" }),
            el("button", {
              type: "button",
              className: "link-btn mono",
              textContent: d.target_id,
              onClick: () => {
                const tgt = (st.identities || []).find((i) => i.id === d.target_id);
                if (tgt) selectResource({ type: "identity", id: tgt.id, data: tgt });
              },
            }),
            el("span", { className: "kv-key", textContent: "Status" }),
            el("span", { className: "mono", textContent: d.status }),
            el("span", { className: "kv-key", textContent: "Supersedes" }),
            el("span", { className: "mono", textContent: d.supersedes || "—" }),
          ]),
        ])
      );
      dom.inspectorBody.replaceChildren(...cards);
      renderProvenanceSection(st.state_id, d.id, dom.inspectorBody);
      return;
    }

    if (sel.type === "materiality") {
      const m = sel.data;
      const refs = [];
      for (const ident of st.identities || []) {
        if ((ident.provenance?.materiality_ids || []).includes(m.id)) {
          refs.push({ type: "identity", id: ident.id, data: ident });
        }
      }
      for (const rel of st.relations || []) {
        if ((rel.provenance?.materiality_ids || []).includes(m.id)) {
          refs.push({ type: "relation", id: rel.id, data: rel });
        }
      }

      cards.push(
        el("div", { className: "inspector-card" }, [
          el("span", { className: "tag mono", textContent: `materialidade · ${m.id}` }),
          el("h3", { textContent: m.kind }),
          el("div", { className: "kv-grid" }, [
            el("span", { className: "kv-key", textContent: "Locator" }),
            el("span", { className: "mono", textContent: m.locator }),
            el("span", { className: "kv-key", textContent: "Digest" }),
            el("span", { className: "mono", textContent: m.digest }),
          ]),
        ]),
        el("div", { className: "inspector-card" }, [
          el("h4", { textContent: `Referenciada por (${refs.length})` }),
          refs.length === 0
            ? el("p", { className: "muted-small", textContent: "Sem referências diretas neste recorte." })
            : el(
                "ul",
                { className: "inspector-list" },
                refs.map((ref) =>
                  el("li", {}, [
                    el("button", {
                      type: "button",
                      className: "link-btn mono",
                      textContent: `${ref.type}: ${ref.id}`,
                      onClick: () => selectResource(ref),
                    }),
                  ])
                )
              ),
        ])
      );
      dom.inspectorBody.replaceChildren(...cards);
      return;
    }

    if (sel.type === "shared-materialities") {
      const { left, right, materialityIds } = sel.data;
      const mats = (st.materialities || []).filter((m) => materialityIds.includes(m.id));
      cards.push(
        el("div", { className: "inspector-card" }, [
          el("h3", { textContent: `${left.id} ↔ ${right.id}` }),
          el("p", {
            className: "muted-small",
            textContent: "Materialidades compartilhadas na proveniência direta:",
          }),
          el(
            "ul",
            { className: "inspector-list" },
            mats.map((m) =>
              el("li", {}, [
                el("button", {
                  type: "button",
                  className: "link-btn mono",
                  textContent: m.id,
                  onClick: () => selectResource({ type: "materiality", id: m.id, data: m }),
                }),
                el("div", { className: "muted-small", textContent: `${m.kind} · ${m.locator}` }),
              ])
            )
          ),
        ])
      );
      dom.inspectorBody.replaceChildren(...cards);
    }
  }

  async function setConstituentFilter(originSpaceId) {
    const epoch = guards.upstreamEpoch;
    const seq = ++guards.constituentSeq;
    const signal = nextSignal("constituentCtrl");

    if (!originSpaceId || !appState.activeState) {
      appState.constituentFilterSpace = null;
      appState.constituentFilterIds = null;
      renderHeader();
      renderStage();
      return;
    }
    try {
      const res = await Api.projectConstituent(
        appState.activeState.state_id,
        originSpaceId,
        { signal }
      );
      if (epoch !== guards.upstreamEpoch || seq !== guards.constituentSeq) return;
      appState.constituentFilterSpace = originSpaceId;
      appState.constituentFilterIds = new Set(res.resource_ids || []);
      renderHeader();
      renderStage();
    } catch (err) {
      if (isAbortError(err)) return;
      if (epoch !== guards.upstreamEpoch || seq !== guards.constituentSeq) return;
      showNotice(`Falha ao projetar constituinte ${originSpaceId}: ${err.message}`, true);
    }
  }

  async function ensureCompareStates(leftId, rightId) {
    const epoch = guards.upstreamEpoch;
    const seq = ++guards.compareSeq;
    const signal = nextSignal("compareCtrl");

    appState.uiState.compareLeftId = leftId;
    appState.uiState.compareRightId = rightId;
    renderStage();
    try {
      const fetches = [];
      for (const id of [leftId, rightId]) {
        if (id && !appState.uiState.compareStates.has(id)) {
          fetches.push(
            Api.getState(id, { signal }).then((st) => {
              if (epoch === guards.upstreamEpoch) {
                appState.uiState.compareStates.set(id, st);
              }
            })
          );
        }
      }
      await Promise.all(fetches);
      if (epoch !== guards.upstreamEpoch || seq !== guards.compareSeq) return;
      if (appState.activeTab === "compare") {
        renderStage();
      }
    } catch (err) {
      if (isAbortError(err)) return;
      if (epoch !== guards.upstreamEpoch || seq !== guards.compareSeq) return;
      showNotice(`Erro ao carregar estado para comparação: ${err.message}`, true);
    }
  }

  async function loadStateById(stateId) {
    const epoch = guards.upstreamEpoch;
    const seq = ++guards.stateSeq;
    guards.constituentSeq += 1;
    guards.provenanceSeq += 1;
    abortFlows(["constituentCtrl", "provenanceCtrl"]);
    const signal = nextSignal("stateCtrl");

    try {
      const st = await Api.getState(stateId, { signal });
      if (epoch !== guards.upstreamEpoch || seq !== guards.stateSeq) return;
      appState.activeState = st;
      appState.selection = null;
      appState.constituentFilterSpace = null;
      appState.constituentFilterIds = null;
      renderHeader();
      renderRevisionBar();
      renderStage();
      renderInspector();
    } catch (err) {
      if (isAbortError(err)) return;
      if (epoch !== guards.upstreamEpoch || seq !== guards.stateSeq) return;
      showNotice(`Erro ao carregar estado ${stateId}: ${err.message}`, true);
    }
  }

  async function selectSpace(spaceId, opts = {}) {
    const epoch = guards.upstreamEpoch;
    const seq = ++guards.spaceSeq;
    guards.stateSeq += 1;
    guards.constituentSeq += 1;
    guards.provenanceSeq += 1;
    abortFlows(["stateCtrl", "constituentCtrl", "provenanceCtrl"]);
    const signal = nextSignal("spaceCtrl");

    appState.activeSpaceId = spaceId;
    const sp = appState.spaces.find((s) => s.space_id === spaceId);
    appState.activeHeadStateId = sp ? sp.head_state_id : null;
    appState.selection = null;
    appState.constituentFilterSpace = null;
    appState.constituentFilterIds = null;
    appState.uiState.descriptorDimension = "";
    renderSpacesList();

    const shouldOpenBench = Boolean(spaceId && spaceId.startsWith("an_") && !opts.stayStructural);
    if (shouldOpenBench) {
      loadInvestigation(spaceId, true);
    }

    try {
      const [st, trajRes] = await Promise.all([
        Api.getSpaceState(spaceId, { signal }),
        Api.getTrajectory(spaceId, { signal }),
      ]);
      if (epoch !== guards.upstreamEpoch || seq !== guards.spaceSeq) return;
      appState.activeState = st;
      appState.trajectory = trajRes.trajectory || [];
      renderHeader();
      renderRevisionBar();
      if (!shouldOpenBench || appState.activeTab !== "research") {
        renderStage();
        renderInspector();
      }
    } catch (err) {
      if (isAbortError(err)) return;
      if (epoch !== guards.upstreamEpoch || seq !== guards.spaceSeq) return;
      showNotice(`Erro ao abrir espaço ${spaceId}: ${err.message}`, true);
    }
  }

  function syncImportPermissionUI(info) {
    const canImport = Boolean(info && info.allow_import);
    dom.importBundleInput.disabled = !canImport;
    if (dom.importBundleLabel) {
      dom.importBundleLabel.classList.toggle("disabled", !canImport);
      dom.importBundleLabel.setAttribute("aria-disabled", canImport ? "false" : "true");
      dom.importBundleLabel.title = canImport
        ? "Importar SpaceBundle (.json)"
        : "Importação desabilitada (reinicie o rrsw com --allow-import ou --allow-mutations)";
    }
  }

  function updateIngestCounter() {
    if (dom.ingestCount) {
      const pending = appState.ingestProposals.filter((p) => p.status !== "incorporated").length;
      dom.ingestCount.textContent = String(pending || appState.ingestProposals.length);
    }
  }

  async function refreshIngestProposals() {
    try {
      const res = await Api.listIngestProposals();
      appState.ingestProposals = res.proposals || [];
      updateIngestCounter();
      if (appState.activeProposalId) {
        const stillThere = appState.ingestProposals.some((p) => p.proposal_id === appState.activeProposalId);
        if (stillThere) {
          await loadIngestProposal(appState.activeProposalId, false);
        }
      } else if (appState.ingestProposals.length > 0 && appState.activeTab === "ingest") {
        await loadIngestProposal(appState.ingestProposals[0].proposal_id, false);
      } else if (appState.activeTab === "ingest") {
        renderStage();
      }
    } catch {
      // Non-fatal if workbench ingest endpoint is unavailable in mocked setups
    }
  }

  async function loadIngestProposal(proposalId, switchTab = false) {
    const seq = ++guards.ingestSeq;
    const signal = nextSignal("ingestCtrl");
    try {
      const detail = await Api.getIngestProposal(proposalId, { signal });
      if (seq !== guards.ingestSeq) return;
      appState.activeProposalId = proposalId;
      appState.activeProposalDetail = detail;
      appState.selection = null;
      if (switchTab) {
        appState.activeTab = "ingest";
      }
      renderStage();
      renderInspector();
    } catch (err) {
      if (isAbortError(err)) return;
      if (seq !== guards.ingestSeq) return;
      showNotice(`Erro ao carregar proposta ${proposalId}: ${err.message}`, true);
    }
  }

  async function refreshArchive() {
    try {
      const res = await Api.listTranscripts();
      appState.transcripts = res.transcripts || [];
      if (dom.archiveCount) {
        dom.archiveCount.textContent = String(appState.transcripts.length);
      }
      appState.priorAnalyses =
        res.analyses ||
        (appState.spaces || []).filter((s) => s.space_id && s.space_id.startsWith("an_"));
      if (appState.activeTranscriptDetail?.transcript?.record_id) {
        const stillThere = appState.transcripts.some(
          (t) => t.record_id === appState.activeTranscriptDetail.transcript.record_id
        );
        if (!stillThere) {
          appState.activeTranscriptDetail = null;
        }
      }
      if (appState.activeTab === "archive") {
        renderStage();
      }
    } catch {
      // Non-fatal in mocked or legacy environments without /workbench/transcripts
    }
  }

  async function refreshRequests() {
    try {
      const res = await Api.listRequests();
      appState.requests = res.requests || [];
      if (dom.requestsCount) {
        dom.requestsCount.textContent = String(appState.requests.length);
      }
      if (appState.activeRequestId) {
        const stillThere = appState.requests.some((r) => r.request_id === appState.activeRequestId);
        if (stillThere) {
          await loadRequestDetail(appState.activeRequestId, false);
          return;
        }
        appState.activeRequestId = null;
        appState.activeRequestDetail = null;
      } else if (appState.requests.length > 0 && appState.activeTab === "research") {
        await loadRequestDetail(appState.requests[0].request_id, false);
        return;
      }
      if (appState.activeTab === "research") {
        renderStage();
      }
    } catch {
      // Non-fatal in mocked environments without /workbench/requests
    }
  }

  async function loadTranscriptDetail(recordId) {
    const seq = ++guards.archiveSeq;
    const signal = nextSignal("archiveCtrl");
    try {
      const detail = await Api.getTranscript(recordId, { signal });
      if (seq !== guards.archiveSeq) return;
      appState.activeTranscriptDetail = detail;
      renderStage();
    } catch (err) {
      if (isAbortError(err) || seq !== guards.archiveSeq) return;
      showNotice(`Erro ao ler transcrição ${recordId}: ${err.message}`, true);
    }
  }

  async function handleUploadTranscripts(files, opts) {
    let okCount = 0;
    let lastRecordId = null;
    for (const f of files) {
      try {
        const buf = new Uint8Array(await f.arrayBuffer());
        let textUtf8 = "";
        try {
          textUtf8 = new TextDecoder("utf-8", { fatal: true }).decode(buf);
        } catch {
          showNotice(`Arquivo ${f.name} não é UTF-8 válido.`, true);
          continue;
        }
        const res = await Api.registerTranscript({
          filename: f.name || "transcricao.txt",
          registered_by: opts.registered_by,
          usage_authorization: opts.usage_authorization,
          allow_duplicate_acquisition: Boolean(opts.allow_duplicate_acquisition),
          duplicate_justification: opts.duplicate_justification || "",
          metadata: opts.metadata || {},
          text_utf8: textUtf8,
        });
        okCount += 1;
        lastRecordId = res.record_id || res.transcript?.record_id || lastRecordId;
      } catch (err) {
        if (err.code === "DUPLICATE_TRANSCRIPT_HASH" || err.code === "DUPLICATE_TRANSCRIPT") {
          const existingId = err.payload?.existing_record_id || err.payload?.error?.existing_record_id || "";
          openModal("Materialidade duplicada detectada", [
            el("p", {
              textContent: `O arquivo "${f.name}" tem conteúdo idêntico (mesmo SHA-256) a um registro já preservado${
                existingId ? ` (${existingId})` : ""
              }. Para registrar nova aquisição intencional, marque a opção "Permitir aquisição duplicada" e informe a justificativa.`,
            }),
          ]);
        } else {
          showNotice(`Erro ao registrar ${f.name}: ${err.message}`, true);
        }
      }
    }
    if (okCount > 0) {
      showNotice(`${okCount} transcrição(ões) preservada(s) no RRS-K.`);
      await Promise.all([refreshSpacesAndHealth(), refreshArchive()]);
      if (lastRecordId) {
        await loadTranscriptDetail(lastRecordId);
      }
    }
  }

  function openRequestComposer(mode, recordIds, availAnalyses, preselectedPriorIds = []) {
    const allowedTranscripts = (recordIds || [])
      .map((id) => appState.transcripts.find((t) => t.record_id === id))
      .filter(Boolean);
    const blocked = allowedTranscripts.filter(
      (t) => t.usage_authorization === "restricted_no_external"
    );
    if (blocked.length > 0) {
      showNotice(
        `Bloqueado: ${blocked.map((b) => b.original_filename || b.record_id).join(", ")} possui restrição de exportação externa.`,
        true
      );
      return;
    }

    const osActor = appState.info?.os_identity?.canonical_actor || "";
    const identityEnforced = appState.info?.identity_mode === "os-enforced" && Boolean(osActor);
    const reqByInput = el("input", {
      type: "text",
      className: identityEnforced ? "search-input input-locked" : "search-input",
      placeholder: "Solicitante (obrigatório)",
      readonly: identityEnforced,
    });
    reqByInput.value = identityEnforced
      ? osActor
      : appState.uiState.archiveRegisteredBy || osActor || "investigador";
    const objectiveInput = el("input", {
      type: "text",
      className: "search-input",
      placeholder: "Objetivo da investigação (ex.: mapear processos e divergências)",
    });
    objectiveInput.value =
      mode === "individual"
        ? "Elaborar análise estruturada da transcrição selecionada segundo rrsw-analysis/0.1."
        : "Elaborar análise comparativa/coletiva das fontes selecionadas segundo rrsw-analysis/0.1.";
    const questionsInput = el("textarea", {
      className: "search-input",
      rows: 4,
      placeholder: "Uma questão investigativa por linha (opcional)",
    });
    questionsInput.value =
      "Quais processos, mudanças de prática e evidências sustentadas pelos relatos?\nQuais divergências ou lacunas permanecem abertas?";

    const priorSelected = new Set(preselectedPriorIds || []);
    const analysesList =
      availAnalyses && availAnalyses.length > 0
        ? availAnalyses
        : appState.priorAnalyses && appState.priorAnalyses.length > 0
        ? appState.priorAnalyses
        : (appState.spaces || []).filter((s) => s.space_id && s.space_id.startsWith("an_"));

    const priorBox =
      analysesList.length > 0
        ? el(
            "div",
            { className: "checklist-box" },
            analysesList.map((a) => {
              const sid = a.space_id;
              const cb = el("input", { type: "checkbox", value: sid });
              cb.checked = priorSelected.has(sid);
              cb.addEventListener("change", () => {
                if (cb.checked) priorSelected.add(sid);
                else priorSelected.delete(sid);
              });
              return el("label", { className: "checkbox-inline" }, [
                cb,
                el("span", { className: "mono", textContent: `${sid} (${a.head_state_id || "head"})` }),
              ]);
            })
          )
        : el("p", { className: "muted-small", textContent: "Nenhuma análise prévia incorporada disponível." });

    const cancelBtn = el("button", {
      type: "button",
      className: "btn btn-ghost",
      textContent: "Cancelar",
      onClick: () => dom.modal.close(),
    });
    const createBtn = el("button", {
      type: "button",
      className: "btn btn-primary",
      textContent: "Congelar solicitação",
    });

    createBtn.addEventListener("click", async () => {
      const requestedBy = reqByInput.value.trim();
      const objective = objectiveInput.value.trim();
      if (!requestedBy || !objective) {
        showNotice("Informe solicitante e objetivo da solicitação.", true);
        return;
      }
      const questions = questionsInput.value
        .split(/\r?\n/)
        .map((q) => q.trim())
        .filter(Boolean);
      createBtn.disabled = true;
      try {
        const res = await Api.createRequest({
          mode,
          requested_by: requestedBy,
          objective,
          questions,
          record_ids: recordIds,
          prior_analysis_space_ids: Array.from(priorSelected),
        });
        dom.modal.close();
        appState.uiState.archiveRegisteredBy = requestedBy;
        appState.uiState.researchSubtab = "requests";
        appState.activeTab = "research";
        await refreshRequests();
        if (res.request?.request_id) {
          await loadRequestDetail(res.request.request_id, true);
        }
        showNotice(`Solicitação congelada: ${res.request?.request_id || "OK"}`);
      } catch (err) {
        showNotice(`Erro ao criar solicitação: ${err.message}`, true);
        createBtn.disabled = false;
      }
    });

    openModal("Preparar solicitação de análise externa", [
      el("div", { className: "kv-grid" }, [
        el("span", { className: "kv-key", textContent: "Modo" }),
        el("span", { className: "mono", textContent: mode }),
        el("span", { className: "kv-key", textContent: "Fontes congeladas" }),
        el("span", { className: "mono", textContent: recordIds.join(", ") }),
      ]),
      el("p", {
        className: "muted-small",
        textContent:
          "Após criada, esta solicitação preserva exatamente as fontes, versões e hashes selecionados; inclusões posteriores no acervo não a alteram.",
      }),
      el("label", { className: "modal-field" }, [el("span", { textContent: "Solicitante" }), reqByInput]),
      el("label", { className: "modal-field" }, [el("span", { textContent: "Objetivo" }), objectiveInput]),
      el("label", { className: "modal-field" }, [el("span", { textContent: "Questões (uma por linha)" }), questionsInput]),
      el("div", { className: "modal-field" }, [el("span", { textContent: "Análises prévias a incluir" }), priorBox]),
      el("div", { className: "modal-actions" }, [cancelBtn, createBtn]),
    ]);
  }

  async function loadRequestDetail(requestId, switchTab = false) {
    const seq = ++guards.researchSeq;
    const signal = nextSignal("researchCtrl");
    try {
      const detail = await Api.getRequest(requestId, { signal });
      if (seq !== guards.researchSeq) return;
      appState.activeRequestId = requestId;
      appState.activeRequestDetail = detail;
      if (switchTab) {
        appState.activeTab = "research";
      }
      renderStage();
    } catch (err) {
      if (isAbortError(err) || seq !== guards.researchSeq) return;
      showNotice(`Erro ao carregar solicitação ${requestId}: ${err.message}`, true);
    }
  }

  async function handleExportRequestZip(requestId) {
    try {
      const resp = await fetch(Api.exportRequestUrl(requestId), { cache: "no-store" });
      if (!resp.ok) {
        let msg = `Erro HTTP ${resp.status}`;
        try {
          const j = await resp.json();
          msg = j.error?.message || msg;
        } catch {}
        throw new Error(msg);
      }
      const blob = await resp.blob();
      const url = URL.createObjectURL(blob);
      const a = document.createElement("a");
      a.href = url;
      a.download = `RRS_REQUEST_${requestId}.zip`;
      document.body.appendChild(a);
      a.click();
      a.remove();
      URL.revokeObjectURL(url);
      showNotice(`Pacote RRS_REQUEST_${requestId}.zip exportado.`);
      await refreshRequests();
    } catch (err) {
      showNotice(`Erro ao exportar ZIP de ${requestId}: ${err.message}`, true);
    }
  }

  async function handleCancelRequest(requestId) {
    try {
      await Api.cancelRequest(requestId, "Cancelado na interface");
      showNotice(`Solicitação ${requestId} cancelada.`);
      await refreshRequests();
    } catch (err) {
      showNotice(`Erro ao cancelar ${requestId}: ${err.message}`, true);
    }
  }

  async function handleSubmitRequestResponse(requestId, filename, rawJson) {
    try {
      const res = await Api.submitRequestResponse(requestId, { filename, raw_json: rawJson });
      const val = res.validation || {};
      const rid = res.response?.response_id || res.response_id || "pronto para revisão";
      if (val.valid || res.ok) {
        showNotice(`Retorno recebido e validado: ${rid}.`);
      } else {
        showNotice(`Retorno preservado com ${(val.errors || []).length} erro(s) de validação.`, true);
      }
      await refreshRequests();
    } catch (err) {
      if (err.code === "RESPONSE_ID_CONFLICT") {
        showNotice(`Conflito de idempotência: response_id já existe com conteúdo diferente.`, true);
      } else {
        showNotice(`Erro ao receber retorno: ${err.message}`, true);
      }
    }
  }

  async function handleRejectRequestResponse(requestId, responseId) {
    try {
      await Api.rejectRequestResponse(requestId, responseId, "Rejeitado pelo investigador na revisão");
      showNotice(`Retorno ${responseId} rejeitado.`);
      await refreshRequests();
    } catch (err) {
      showNotice(`Erro ao rejeitar retorno ${responseId}: ${err.message}`, true);
    }
  }

  async function handleIncorporateRequestResponse(requestId, responseId, payload) {
    try {
      const res = await Api.incorporateRequestResponse(requestId, responseId, payload);
      const spId = res.incorporated_space_id || res.root_space_id;
      showNotice(
        `Análise constituída atomicamente em ${spId} (${res.applied_transitions} transições).`
      );
      await Promise.all([refreshSpacesAndHealth(), refreshRequests(), refreshArchive()]);
      if (spId) {
        await loadInvestigation(spId, true);
      }
    } catch (err) {
      await refreshRequests();
      const failedOp = err.payload?.failed_op_index;
      const diag = err.payload?.diagnostics || null;
      const nodes = [
        el("p", {
          textContent: `O RRS-K/staging rejeitou a constituição (${err.code || err.status || "erro"}${
            diag?.failed_stage ? ` na etapa '${diag.failed_stage}'` : ""
          }${
            typeof failedOp === "number" && failedOp >= 0 ? `, operação #${failedOp}` : ""
          }). Nenhuma alteração parcial foi aplicada ao store vivo.`,
        }),
        el("pre", {
          className: "pre-box",
          textContent: err.message || JSON.stringify(err.payload || {}, null, 2),
        }),
      ];
      if (diag) {
        nodes.push(
          el("strong", { textContent: "Diagnóstico de execução / staging" }),
          el("pre", { className: "pre-box", textContent: JSON.stringify(diag, null, 2) })
        );
      }
      if (err.payload?.rrsk_response) {
        nodes.push(
          el("strong", { textContent: "Resposta do kernel" }),
          el("pre", {
            className: "pre-box",
            textContent: JSON.stringify(err.payload.rrsk_response, null, 2),
          })
        );
      }
      openModal("Falha na incorporação da análise", nodes);
    }
  }

  async function loadInvestigation(spaceId, switchTab = true) {
    const seq = ++guards.investigateSeq;
    const signal = nextSignal("investigateCtrl");
    try {
      const inv = await Api.investigateSpace(spaceId, { signal });
      if (seq !== guards.investigateSeq) return;
      appState.activeInvestigation = inv;
      appState.uiState.investigateAnchor = null;
      appState.uiState.researchSubtab = "overview";
      appState.uiState.investigateSelectedId =
        inv?.findings?.[0]?.id || inv?.assertions?.[0]?.id || null;
      if (switchTab) {
        appState.activeTab = "research";
      }
      renderStage();
      renderInspector();
    } catch (err) {
      if (isAbortError(err) || seq !== guards.investigateSeq) return;
      showNotice(`Erro ao investigar ${spaceId}: ${err.message}`, true);
    }
  }

  function handleNewRequestFromAnalysis(inv) {
    const primaryIds = (inv?.primary_sources || [])
      .map((s) => s.record_id)
      .filter(Boolean);
    const analyses =
      appState.priorAnalyses && appState.priorAnalyses.length > 0
        ? appState.priorAnalyses
        : (appState.spaces || []).filter((s) => s.space_id && s.space_id.startsWith("an_"));
    openRequestComposer("collective", primaryIds, analyses, inv?.space_id ? [inv.space_id] : []);
  }

  async function handleIncorporateProposal(proposalId, payload) {
    try {
      const res = await Api.incorporateIngestProposal(proposalId, payload);
      showNotice(
        `Espaço constituído atomicamente: ${res.root_space_id} (${res.head_state_id}, ${res.applied_transitions} transições)`
      );
      appState.activeTab = "network";
      await Promise.all([refreshSpacesAndHealth(), refreshIngestProposals()]);
      if (res.root_space_id) {
        await selectSpace(res.root_space_id);
      }
    } catch (err) {
      await refreshIngestProposals();
      const failedOp = err.payload?.failed_op_index;
      openModal("Falha na incorporação da proposta", [
        el("p", {
          textContent: `O RRS-K rejeitou a incorporação (${err.code || err.status || "erro"})${
            typeof failedOp === "number" && failedOp >= 0 ? ` na operação #${failedOp}` : ""
          }. Nenhuma alteração parcial foi aplicada ao store vivo.`,
        }),
        el("pre", { className: "pre-box", textContent: err.message }),
      ]);
    }
  }

  async function refreshSpacesAndHealth() {
    const epoch = ++guards.upstreamEpoch;
    guards.spaceSeq += 1;
    guards.stateSeq += 1;
    guards.constituentSeq += 1;
    guards.compareSeq += 1;
    guards.provenanceSeq += 1;
    abortFlows(["spaceCtrl", "stateCtrl", "constituentCtrl", "compareCtrl", "provenanceCtrl"]);
    const signal = nextSignal("refreshCtrl");

    try {
      const [info, health] = await Promise.all([
        Api.getWorkbenchInfo({ signal }),
        Api.getHealth({ signal }),
      ]);
      if (epoch !== guards.upstreamEpoch) return;
      appState.info = info;
      dom.upstreamInput.value = info.upstream_url;
      dom.adapterMode.textContent = `modo: ${info.mode}`;
      dom.workbenchVersion.textContent = `RRS-W v${info.version}`;
      renderOsIdentityBadge(info, true);
      syncImportPermissionUI(info);
      setConnectionStatus(Boolean(health.ok), health.ok ? "Conectado" : "Instável");

      const spacesRes = await Api.listSpaces({ signal });
      if (epoch !== guards.upstreamEpoch) return;
      appState.spaces = spacesRes.spaces || [];
      renderSpacesList();

      if (appState.spaces.length > 0) {
        const preferredAnalysis =
          appState.activeSpaceId === null
            ? appState.spaces.find((s) => s.space_id && s.space_id.startsWith("an_"))
            : null;
        const targetSpace = appState.spaces.some((s) => s.space_id === appState.activeSpaceId)
          ? appState.activeSpaceId
          : preferredAnalysis
            ? preferredAnalysis.space_id
            : appState.spaces[0].space_id;
        await selectSpace(targetSpace);
      } else {
        appState.activeSpaceId = null;
        appState.activeHeadStateId = null;
        appState.activeState = null;
        appState.trajectory = [];
        appState.selection = null;
        renderHeader();
        renderRevisionBar();
        renderStage();
        renderInspector();
      }
      await refreshIngestProposals();
      await Promise.all([refreshArchive(), refreshRequests()]);
      return true;
    } catch (err) {
      if (isAbortError(err)) return false;
      if (epoch !== guards.upstreamEpoch) return false;
      if (err.status === 401 || err.code === "SESSION_AUTH_REQUIRED") {
        setConnectionStatus(false, "Sessão OS");
        const sess = await Api.getSessionStatus().catch(() => null);
        renderOsIdentityBadge(sess, false);
        renderSessionUnlock(sess);
        return false;
      }
      setConnectionStatus(false, "Desconectado");
      showNotice(`Não foi possível conectar ao RRS-K: ${err.message}`, true);
      return false;
    }
  }

  // Event bindings
  dom.upstreamForm.addEventListener("submit", async (ev) => {
    ev.preventDefault();
    const url = dom.upstreamInput.value.trim();
    if (!url) return;
    try {
      await Api.setUpstream(url);
      appState.provenanceCache.clear();
      appState.uiState.compareStates.clear();
      appState.uiState.nodePositions.clear();
      appState.uiState.compareLeftId = "";
      appState.uiState.compareRightId = "";
      appState.activeSpaceId = null;
      appState.activeHeadStateId = null;
      appState.activeState = null;
      appState.trajectory = [];
      appState.selection = null;
      appState.constituentFilterSpace = null;
      appState.constituentFilterIds = null;
      const refreshed = await refreshSpacesAndHealth();
      if (refreshed) {
        showNotice(`Conectado ao upstream ${url}`);
      }
    } catch (err) {
      dom.upstreamInput.value = appState.info?.upstream_url || "";
      showNotice(`Falha ao trocar upstream: ${err.message}`, true);
    }
  });

  dom.refreshBtn.addEventListener("click", () => refreshSpacesAndHealth());

  dom.verifyBtn.addEventListener("click", async () => {
    try {
      const [verifyRes, migRes] = await Promise.all([
        Api.verifyStore(),
        Api.listMigrations().catch(() => ({ migrations: [] })),
      ]);
      const summary = verifyRes.invariants?.summary || {};
      const rows = Object.entries(summary).map(([k, v]) =>
        el("span", { className: `tag ${v ? "tag-b" : "tag-err"}`, textContent: `${k}: ${v ? "OK" : "FALHA"}` })
      );

      const violations = Array.isArray(verifyRes.invariants?.violations)
        ? verifyRes.invariants.violations
        : [];
      const hasReplayInfo = Boolean(verifyRes.replay && typeof verifyRes.replay.deterministic_replay_ok === "boolean");
      const replayOk = hasReplayInfo ? verifyRes.replay.deterministic_replay_ok : !verifyRes.error;
      const topError = verifyRes.error || null;

      const modalNodes = [
        el("div", { className: "kv-grid" }, [
          el("span", { className: "kv-key", textContent: "Status geral" }),
          el("span", {}, [
            el("strong", {
              className: `tag ${verifyRes.ok ? "tag-b" : "tag-err"}`,
              textContent: verifyRes.ok ? "Íntegro (OK)" : "Violações detectadas",
            }),
          ]),
          el("span", { className: "kv-key", textContent: "Store format" }),
          el("span", { className: "mono", textContent: verifyRes.store_format || "—" }),
          el("span", { className: "kv-key", textContent: "Digest scheme" }),
          el("span", { className: "mono", textContent: verifyRes.digest_scheme || "—" }),
          el("span", { className: "kv-key", textContent: "Replay" }),
          el("span", {
            className: "mono",
            textContent: hasReplayInfo
              ? `${replayOk ? "OK" : "FALHA"} (${verifyRes.replay?.transitions_replayed ?? 0} transições)`
              : "Não executado (falha na carga do store)",
          }),
          el("span", { className: "kv-key", textContent: "Migrações" }),
          el("span", { className: "mono", textContent: String((migRes.migrations || []).length) }),
        ]),
        el("div", { className: "pill-list" }, rows),
      ];

      if (violations.length > 0 || !replayOk || topError) {
        const items = violations.map((v) => {
          const code = v.code || v.invariant || "VIOLATION";
          const resId = v.resource_id || v.state_id || v.space_id || "";
          const msg = v.message || v.detail || JSON.stringify(v);
          return el("li", {}, [
            el("strong", { className: "mono", textContent: code }),
            resId ? el("span", { className: "mono", textContent: ` (${resId})` }) : null,
            ": ",
            msg,
          ]);
        });
        if (topError) {
          items.push(
            el("li", {}, [
              el("strong", { className: "mono", textContent: topError.code || "VERIFY_ERROR" }),
              `: ${topError.message || "Falha na verificação do store."}`,
            ])
          );
        }
        if (hasReplayInfo && !replayOk) {
          items.push(
            el("li", {}, [
              el("strong", { className: "mono", textContent: "REPLAY_MISMATCH" }),
              `: ${verifyRes.replay?.error || "Divergência detectada durante o replay determinístico."}`,
            ])
          );
        }
        modalNodes.push(
          el("strong", { textContent: "Violações / Divergências detectadas" }),
          el("ul", { className: "violation-list" }, items)
        );
      }

      modalNodes.push(
        el("p", { className: "muted-small", textContent: verifyRes.verification_scope || "" }),
        el("pre", { className: "pre-box", textContent: JSON.stringify(verifyRes, null, 2) })
      );

      openModal("Verificação do Store (RRS-K)", modalNodes);
    } catch (err) {
      showNotice(`Erro ao verificar store: ${err.message}`, true);
    }
  });

  dom.exportBundleBtn.addEventListener("click", async () => {
    if (!appState.activeSpaceId) return;
    try {
      const bundle = await Api.exportSpaceBundle(appState.activeSpaceId);
      const blob = new Blob([JSON.stringify(bundle, null, 2)], { type: "application/json" });
      const url = URL.createObjectURL(blob);
      const a = document.createElement("a");
      a.href = url;
      a.download = `${appState.activeSpaceId}.bundle.json`;
      document.body.appendChild(a);
      a.click();
      a.remove();
      URL.revokeObjectURL(url);
      showNotice(`SpaceBundle exportado: ${appState.activeSpaceId}.bundle.json`);
    } catch (err) {
      showNotice(`Erro ao exportar SpaceBundle: ${err.message}`, true);
    }
  });

  function countCollection(val) {
    if (Array.isArray(val)) return String(val.length);
    if (val && typeof val === "object") return String(Object.keys(val).length);
    return "—";
  }

  dom.importBundleInput.addEventListener("change", async () => {
    const file = dom.importBundleInput.files?.[0];
    dom.importBundleInput.value = "";
    if (!file) return;

    let bundle = null;
    try {
      const text = await file.text();
      const parsed = JSON.parse(text);
      bundle = parsed && parsed.result && parsed.result.format ? parsed.result : parsed;
      if (!bundle || typeof bundle !== "object" || (!bundle.format && !bundle.root_space_id)) {
        throw new Error("Arquivo JSON não possui estrutura reconhecida de SpaceBundle (format/root_space_id).");
      }
    } catch (err) {
      openModal("SpaceBundle inválido", [
        el("p", { textContent: "Não foi possível ler o arquivo selecionado como SpaceBundle:" }),
        el("pre", { className: "pre-box", textContent: err.message }),
      ]);
      return;
    }

    const cancelBtn = el("button", {
      type: "button",
      className: "btn btn-ghost btn-sm",
      textContent: "Cancelar",
      onClick: () => dom.modal.close(),
    });
    const confirmBtn = el("button", {
      type: "button",
      className: "btn btn-sm",
      textContent: "Confirmar importação",
      onClick: async () => {
        confirmBtn.disabled = true;
        cancelBtn.disabled = true;
        try {
          const res = await Api.importSpaceBundle(bundle);
          dom.modal.close();
          showNotice(
            `SpaceBundle importado: ${res.root_space_id} (${res.applied_transitions} transições aplicadas)`
          );
          await refreshSpacesAndHealth();
        } catch (err) {
          openModal("Resultado da Importação de SpaceBundle", [
            el("p", {
              textContent: `O RRS-K rejeitou a importação (${err.code || err.status || "erro"}):`,
            }),
            el("pre", { className: "pre-box", textContent: err.message }),
          ]);
        }
      },
    });

    openModal("Confirmar importação de SpaceBundle", [
      el("p", {
        textContent:
          "Esta operação grava os estados e transições do bundle e altera o store do RRS-K conectado.",
      }),
      el("div", { className: "kv-grid" }, [
        el("span", { className: "kv-key", textContent: "Arquivo" }),
        el("span", { className: "mono", textContent: file.name || "bundle.json" }),
        el("span", { className: "kv-key", textContent: "Espaço raiz" }),
        el("span", { className: "mono", textContent: bundle.root_space_id || "—" }),
        el("span", { className: "kv-key", textContent: "Formato" }),
        el("span", { className: "mono", textContent: bundle.format || "—" }),
        el("span", { className: "kv-key", textContent: "Espaços no bundle" }),
        el("span", { className: "mono", textContent: countCollection(bundle.spaces) }),
        el("span", { className: "kv-key", textContent: "Transições" }),
        el("span", {
          className: "mono",
          textContent: countCollection(bundle.transitions || bundle.transition_log),
        }),
        el("span", { className: "kv-key", textContent: "Destino (RRS-K)" }),
        el("span", { className: "mono", textContent: appState.info?.upstream_url || "—" }),
      ]),
      el("div", { className: "modal-actions" }, [cancelBtn, confirmBtn]),
    ]);
  });

  dom.backToHeadBtn.addEventListener("click", () => {
    if (appState.activeHeadStateId) {
      loadStateById(appState.activeHeadStateId);
    }
  });

  dom.copyDigestBtn.addEventListener("click", async () => {
    if (!appState.activeState?.state_digest) return;
    try {
      await navigator.clipboard.writeText(appState.activeState.state_digest);
      showNotice("Digest SHA-256 copiado para a área de transferência.");
    } catch {
      showNotice(`Digest: ${appState.activeState.state_digest}`);
    }
  });

  dom.clearSelectionBtn.addEventListener("click", () => selectResource(null));

  function activateTab(tabName) {
    appState.activeTab = tabName;
    if (appState.activeTab === "compare") {
      const leftId =
        appState.uiState.compareLeftId ||
        appState.spaces[0]?.head_state_id ||
        appState.activeState?.state_id ||
        "";
      const rightId =
        appState.uiState.compareRightId ||
        appState.spaces[1]?.head_state_id ||
        appState.spaces[0]?.head_state_id ||
        "";
      ensureCompareStates(leftId, rightId);
    } else if (
      appState.activeTab === "ingest" &&
      !appState.activeProposalDetail &&
      appState.ingestProposals.length > 0
    ) {
      loadIngestProposal(appState.ingestProposals[0].proposal_id, true);
    } else if (appState.activeTab === "archive") {
      refreshArchive();
      renderStage();
      renderInspector();
    } else if (appState.activeTab === "research") {
      const anSpace = (appState.spaces || []).find((s) => s.space_id && s.space_id.startsWith("an_"));
      const hasPendingReview = (appState.requests || []).some((r) => r.status === "ready_for_review");
      if (!appState.activeInvestigation && anSpace && !hasPendingReview) {
        appState.uiState.researchSubtab = "overview";
        loadInvestigation(anSpace.space_id, false);
        refreshRequests();
      } else {
        if (appState.activeInvestigation) {
          appState.uiState.researchSubtab = "overview";
        }
        renderStage();
        renderInspector();
        refreshRequests();
      }
    } else {
      renderStage();
      renderInspector();
    }
  }

  dom.tabBtns.forEach((btn) => {
    btn.addEventListener("click", () => activateTab(btn.dataset.tab));
  });

  (dom.structNavBtns || []).forEach((btn) => {
    btn.addEventListener("click", () => activateTab(btn.dataset.structTab));
  });

  if (dom.openArchiveTabBtn) {
    dom.openArchiveTabBtn.addEventListener("click", () => {
      appState.activeTab = "archive";
      renderStage();
      renderInspector();
      refreshArchive();
    });
  }

  if (dom.openResearchTabBtn) {
    dom.openResearchTabBtn.addEventListener("click", () => {
      appState.activeTab = "research";
      appState.uiState.researchSubtab = "requests";
      renderStage();
      renderInspector();
      refreshRequests();
    });
  }

  if (dom.openIngestTabBtn) {
    dom.openIngestTabBtn.addEventListener("click", () => {
      appState.activeTab = "ingest";
      if (!appState.activeProposalDetail && appState.ingestProposals.length > 0) {
        loadIngestProposal(appState.ingestProposals[0].proposal_id, true);
      } else {
        renderStage();
        renderInspector();
      }
    });
  }

  if (dom.ingestProposalInput) {
    dom.ingestProposalInput.addEventListener("change", async () => {
      const file = dom.ingestProposalInput.files?.[0];
      dom.ingestProposalInput.value = "";
      if (!file) return;
      try {
        const rawText = await file.text();
        const staged = await Api.stageIngestProposal(file.name || "proposal.json", rawText);
        await refreshIngestProposals();
        appState.activeProposalId = staged.proposal.proposal_id;
        appState.activeProposalDetail = {
          proposal: staged.proposal,
          analysis: staged.analysis,
          original_json: rawText,
        };
        appState.selection = null;
        appState.activeTab = "ingest";
        renderStage();
        renderInspector();
        showNotice(
          `Proposta preservada (${staged.proposal.proposal_id}) — ${
            staged.analysis.conforming ? "conforme" : "com inconformidades"
          }`
        );
      } catch (err) {
        showNotice(`Erro ao receber proposta: ${err.message}`, true);
      }
    });
  }

  dom.modalCloseBtn.addEventListener("click", () => dom.modal.close());
  dom.modal.addEventListener("click", (ev) => {
    if (ev.target === dom.modal) dom.modal.close();
  });

  refreshSpacesAndHealth();
})();
