# Arquitetura Experimental — RRS-Workbench (RRS-W)

**Versão:** 0.1.0  
**Data:** 02/12/2026  
**Contrato consumido:** `rrsk/0.1` (REST API local do `RRS-K`)

## 1. Arquitetura Híbrida Proposta

O **RRS-Workbench (RRS-W)** adota uma arquitetura híbrida que preserva a identidade tecnológica do ecossistema em **C++26** para processamento, composição e adaptação local, combinada com tecnologias web leves (**HTML5 + CSS3 + JavaScript + SVG/Canvas**) para exploração visual interativa.

| Componente      | Tecnologia              | Finalidade                                         |
| --------------- | ----------------------- | -------------------------------------------------- |
| Núcleo do RRS-W | **C++26**               | Adaptador local e futuras estratégias de utilização |
| Interface       | HTML5 + CSS3            | Organização visual e inspeção                    |
| Interatividade  | JavaScript (vanilla)    | Manipulação, navegação e perspectivas              |
| Visualizações   | SVG (e Canvas/D3 quando necessário) | Redes, matrizes, trajetórias e comparações |
| Comunicação     | REST API + JSON         | Consumo exclusivo do contrato público `rrsk/0.1`   |
| Compilação      | CMake + Ninja           | Padronização de build e testes                     |
| Versionamento   | GitHub + CI/CD          | Continuidade e verificação contínua                |

## 2. Distinção de Responsabilidades (`RRS-K` vs `RRS-W`)

> *O kernel representa a constituição do conhecimento. O Workbench deve representar o conhecimento constituído de maneira adequada ao trabalho intelectual.*

| RRS-K (Kernel)               | RRS-W (Workbench)              |
| ---------------------------- | ------------------------------ |
| Mecanismos fundamentais      | Estratégias de utilização      |
| Preservação dos invariantes  | Experimentação de algoritmos   |
| Constituição de espaços      | Exploração dos espaços         |
| Integridade estrutural       | Investigação do conhecimento   |
| Independência semântica      | Contextualização               |
| Representação persistente    | Perspectivas e projeções investigativas |

- **Camada de Projeção Investigativa (`web/projection.js`):** camada intermediária exclusivamente de leitura que projeta os recursos constituídos no `RRS-K` (via `/workbench/investigate/{space_id}`) para a **Bancada Investigativa** (achados em sequência *Antecedente → Processo → Estado resultante*, afirmações classificadas em português, relações explícitas vs inferidas, questões abertas, limitações e inspeção lateral com localização imediata no texto integral), sem exigir novas constituições no kernel a cada mudança visual. As perspectivas estruturais (`Rede`, `Matriz`, `Descritores`, `Trajetória`, `Comparar`) permanecem preservadas lado a lado.

## 3. Contrato REST Consumido (`rrsk/0.1`)

O `rrsw` atua como adaptador local mínimo: serve os arquivos estáticos em `web/` e encaminha requisições `/api/*` para uma instância local em execução do `RRS-K` (`rrsk serve`), preservando integralmente códigos HTTP, cabeçalhos de conteúdo e envelopes JSON retornados pelo kernel.

### Endpoints utilizados no incremento v0.1.0

- **Saúde e integridade do store**
  - `GET /health` → status do processo `RRS-K` (envelope direto: `{ contract, ok, status }`)
  - `GET /v0.1/verify` → verificação estrutural e replay (`{ contract, ok, store_format, digest_scheme, invariants, replay, ... }`)
  - `GET /v0.1/migrations` → registros de migração do store
- **Exploração de espaços e estados**
  - `GET /v0.1/spaces` → lista de espaços (`space_id`, `head_state_id`, `revisions`)
  - `GET /v0.1/spaces/{space_id}` → estado atual (`head`) completo
  - `GET /v0.1/spaces/{space_id}/trajectory` → histórico de revisões do espaço
  - `GET /v0.1/states/{state_id}` → estado histórico completo
  - `GET /v0.1/states/{state_id}/provenance/{resource_id}` → proveniência, origens e materialidades resolvidas
  - `GET /v0.1/states/{state_id}/constituents/{origin_space_id}` → projeção de recursos por espaço constituinte
- **Portabilidade (`SpaceBundle`)**
  - `GET /v0.1/spaces/{space_id}/bundle` → exportação portátil de espaço e dependências
  - `POST /v0.1/bundles/import` → importação portátil de `SpaceBundle`

## 4. Política de Leitura Estrita (`read-only`) no Incremento v0.1.0

Por padrão, o adaptador `rrsw` opera em modo estritamente **`read-only`**:

- Permite apenas requisições `GET` e `HEAD` em `/api/*` (exploração e exportação de `SpaceBundle`).
- Bloqueia todas as mutações (incluindo `POST /api/v0.1/bundles/import`) com HTTP `405 Method Not Allowed` (`READ_ONLY_MODE`).
- A importação portátil via `SpaceBundle` pode ser habilitada isoladamente com `--allow-import` (modo `read+import`, exigindo ainda confirmação explícita na interface antes da escrita).
- A autorização e incorporação de propostas externas de constituição pode ser habilitada isoladamente com `--allow-ingest` (modo `read+ingest`).
- Demais operações mutantes (`POST`, `PUT`, `PATCH`, `DELETE` sob `/api/*`) exigem `--allow-mutations` (modo `read-write`).
- Aceita troca dinâmica da instância `RRS-K` conectada via `POST /workbench/upstream` (restrita a endereços *loopback* `127.0.0.1` / `localhost`, salvo `--allow-remote-upstream`), somente após sondar `GET /health` e confirmar `"contract":"rrsk/0.1"` e `"ok":true`.
- Requisições mutantes validam `Sec-Fetch-Site`, `Origin` vs `Host` e `Content-Type: application/json`, e o servidor impõe `--allow-remote-bind` para escuta fora de *loopback*.
- **Identidade de Sessão do OS (`rrsw::identity`) e Isolamento Multiusuário:** sem introduzir banco de usuários ou senhas próprias, o `rrsw` resolve `geteuid()`, `getpwuid_r()` e `gethostname()`, gera um token efêmero de 256 bits gravado com permissão `0600` em `$XDG_RUNTIME_DIR/rrsw/session-<porta>.json` (autenticação via `/?token=...` -> cookie `HttpOnly; SameSite=Strict`, `Authorization: Bearer` ou `X-RRSW-Token`), vincula atores operacionais (`--identity-mode os-enforced`, com `403 IDENTITY_MISMATCH` em divergências), carimba metadados `os_user`, `os_uid`, `os_host`, `os_account`, `identity_mode` e `session_auth` nas operações `rrsk/0.1` e registra mutações locais em `<ingest_dir>/audit.jsonl` (`GET /workbench/audit`). Na interface, o estado autenticado aparece no topo esquerdo logo abaixo de **Conectado** (`Logado · <usuário>`).

## 4.1 Recepção de Elaborações Externas e Incorporação Atômica

- **Separação entre elaboração, autorização e constituição:** propostas externas (`rrsk/0.1` em JSON, ex. elaborações a partir de relatos transcritos) são recebidas via `POST /workbench/ingest/proposals`, preservadas byte a byte em `<ingest_dir>/<proposal_id>/original.json`, examinadas estruturalmente (`analyze_proposal` — SHA-256 de `text_utf8`, ordem de dependências, offsets UTF-8 de citações) e exibidas para revisão sem tocar o `RRS-K`.
- **Preservação da elaboração original:** somente no momento da autorização explícita (`POST /workbench/ingest/proposals/{id}/incorporate` com `authorized_by` e `confirm: true`), uma cópia `authorized.json` recebe `provenance.authorized_by` e `provenance.metadata.authorization_status = "authorized"`, mantendo intactos `elaborated_by`, `method`, `timestamp`, citações e `original.json`.
- **Avaliação do `rrsk exec` vs REST `/v0.1/exec`:** o endpoint REST `POST /v0.1/exec` executa apenas uma operação por vez e persiste imediatamente após cada operação; o envio sequencial deixaria espaços parcialmente constituídos em caso de falha na última operação. Já a CLI `rrsk exec` executa um array completo em memória sobre cópia de trabalho e só grava se todas as operações tiverem sucesso.
- **Estratégia adotada (sem escrita direta no store vivo):** `rrsw` executa `rrsk exec` em um store de *staging* temporário e isolado (semeado com eventuais espaços constituintes via `GET /v0.1/spaces/{id}/bundle`), exporta o `SpaceBundle` resultante (`rrsk export-bundle`) e envia o bundle em uma única chamada atômica `POST /v0.1/bundles/import` ao `rrsk serve` vivo. Falhas em qualquer etapa preservam o store vivo 100% intacto.
- **Execução segura de subprocessos (`rrsw::process::run_process`):** drenagem concorrente não-bloqueante (`poll()` + `O_NONBLOCK`) de `stdout` e `stderr` com limite de saída (`32 MiB`) e deadline efetivo (`SIGTERM` -> `SIGKILL` + `waitpid`), evitando deadlocks de pipe >64 KiB e travamentos indefinidos.

## 4.2 Fluxo de Pesquisa com Transcrições (`Acervo` -> `Solicitações ZIP` -> `rrsw-analysis/0.1` -> `Investigações`)

Conforme a diretriz **RRS-DIR-INGEST-001** e a especificação [docs/contrato-rrsw-analysis-0.1.md](contrato-rrsw-analysis-0.1.md):

- **Endpoints `/workbench/transcripts` e `/workbench/transcripts/{id}`:** reconstroem o catálogo do acervo diretamente dos espaços `tr_<record_id>` no `RRS-K`, registrando materialidades `.txt` UTF-8 byte a byte com verificação de duplicidade por SHA-256 (`409 DUPLICATE_TRANSCRIPT_HASH`, exigindo justificativa explícita em aquisições intencionais repetidas) e guarda de restrição externa (`restricted_no_external`).
- **Endpoints `/workbench/requests`, `/workbench/requests/{id}/export`, `/responses`, `/reject`, `/incorporate`:** congelam seleções individuais ou coletivas em pacotes ZIP Store determinísticos, versionam retornos externos mantendo `original.json` imutável e idempotência por `response_id` (`409 RESPONSE_ID_CONFLICT` em alterações conflitantes), compilam para `rrsk/0.1` reutilizando materialidades `tr_*` existentes via `compose_spaces` (sem duplicá-las) e incorporam após autorização humana.
- **Prevenção de Loops e Degeneração em LLMs:**
  - *Validação estática no Workbench:* bloqueia auto-autorização, citações inexistentes ou ambíguas sem desambiguador (`occurrence`/`context_before`/`context_after`), repetições exatas (`EXACT_DUPLICATE_ASSERTION`), ciclos operacionais auto-referentes (`OPERATIONAL_CYCLE`, sem proibir ciclos relacionais do domínio) e estouros de cota (`max_response_bytes = 4 MiB`, `max_assertions = 300`, `max_findings = 100`, `max_relations = 600`, `max_open_questions = 150`, `max_evidences_per_item = 32`); emite `SEMANTIC_REPETITION_WARNING` quando afirmações quase idênticas se acumulam e mantém `findings: []` legítimo quando não há descoberta consistente.
  - *Padrões experimentais recomendados para futuros controladores externos automatizados:* `max_output_tokens = 4096`, timeout de `120s` por chamada, máximo de `2` tentativas com diagnóstico de erro e parada após `2` lotes consecutivos sem novos achados válidos.
- **Endpoint `GET /workbench/investigate/{space_id}`:** recuperação determinística sobre o estado constituído no `RRS-K` (sem LLM local), agrupando afirmações por fonte e classe epistêmica (`explicit_report`, `narrator_perception`, `analytical_inference`, `hypothesis`, `divergence`), achados (`antecedent_state -> process -> resulting_state`, `gaps`), questões em aberto, limitações e âncoras verificáveis em bytes UTF-8.

## 5. O que foi evitado intencionalmente

- Sem React, Electron, Node.js como backend ou dependências externas/CDN.
- Sem banco de dados paralelo ou cache persistente próprio no Workbench.
- Sem replicação da lógica de verificação, hash, replay ou constituição do kernel.
- Sem dependência de LLM.
- Sem algoritmos C++ especulativos no `RRS-W` antes de sua necessidade emergir da experimentação real.

## 6. Registro Vivo de Insuficiências Observadas

> O consumidor passa a ser também um instrumento experimental de descoberta das insuficiências do kernel.

| Data | Fenômeno observado | Classificação | Onde resolver | Estado |
| ---- | ------------------ | ------------- | ------------- | ------ |
| 02/12/2026 | `RestServer` do `RRS-K` não envia cabeçalhos CORS para origens locais distintas | Esperado pela separação | **Workbench** (adaptador local `/api/*`) | Resolvido no `rrsw` |
| 02/12/2026 | `/health` e `/v0.1/verify` retornam campos na raiz enquanto `/v0.1/*` usam `{ contract, ok, op, result }` | Observação de contrato | **Workbench** / avaliar padronização futura no `RRS-K` | Tratado em `web/api.js` |
| 02/12/2026 | Store legado (`rrsk-store/0.1`) permite leitura completa, mas rejeita `export_space_bundle` e `import_space_bundle` com `409 MIGRATION_REQUIRED` | Comportamento intencional do `RRS-K` v0.2.1 | **RRS-K** (migração explícita via `rrsk migrate-store`) | Preservado e exibido na UI |
| 02/12/2026 | `GET /v0.1/verify` do `RRS-K` retorna HTTP `422` com relatório estruturado (`{ ok: false, invariants, replay }`) sem campo `error` quando há violações | Observação de contrato | **Workbench** (`web/api.js` e modal em `web/app.js`) | Resolvido e coberto por teste de integração |
| 02/12/2026 | Exceção automática de `bundles/import` em `read-first` e troca de upstream sem validação prévia de contrato comprometiam previsibilidade | Lacuna de segurança/UX | **Workbench** (`--allow-import`, probe `/health`, guardas assíncronos e CSRF) | Resolvido e coberto por testes |
| 02/12/2026 | Truncamento por índice de bytes (`short_label`) dividia caracteres multibyte UTF-8 (`ç`, `ã`) produzindo JSON inválido no estado do kernel | Bug de codificação | **Workbench** (`src/research.cpp`) | Corrigido por corte em fronteira de codepoint UTF-8 e testado com `RRS-K` real |
| 02/12/2026 | Primeira ingestão analítica real (`249 ops`) revelou custo $O(N^2)$ de snapshots por transição no `RRS-K` (`40,85s` no `export-bundle`, `49,4 MiB` excedendo `kMaxRequestBodyBytes = 16 MiB` e `SO_RCVTIMEO = 5s`) | Escalabilidade de bundle e replay | **Workbench** (compilação compacta `compact/1` para metadados, timeout `120s` e diagnóstico estruturado) e evolução futura no **RRS-K** (bundles sem snapshots redundantes / limite HTTP configurável) | Mitigado no `RRS-W` (`~104 ops`, `~9 MiB`) sem perder dados e sem alterar invariantes do kernel |

## 7. Princípio Orientador e Disciplina Experimental (Escalabilidade Cognitiva)

> *Preservar a complexidade na estrutura computacional, revelar a complexidade progressivamente na interface e produzir compreensão na atividade investigativa.*

A primeira ingestão analítica real (`EXP01`) demonstrou a capacidade do `RRS-K` de representar com rigor uma única transcrição (39 identidades, 39 descritores, 22 relações e 2 materialidades). Ao mesmo tempo, evidenciou a distinção crítica entre **capacidade de representação** (computacional) e **capacidade de síntese e compreensão** (cognitiva): com dezenas de transcrições, expor todos os elementos simultaneamente em um mesmo plano visual torna o produto da análise mais difícil de interpretar do que os próprios relatos.

### 7.1 Escalas investigativas e encaminhamento por componente

| Escala | Objeto | Finalidade |
| ------ | ------ | ---------- |
| Individual | Uma transcrição | Compreender o relato e identificar achados candidatos |
| Comparativa | Duas ou mais transcrições | Reconhecer convergências, divergências e complementaridades |
| Coletiva | Acervo de transcrições | Investigar processos, condicionantes, padrões e potenciais fenômenos emergentes |

| Componente | Encaminhamento |
| ---------- | -------------- |
| `RRS-K` | Preservar a capacidade expressiva e a granularidade dos registros |
| `Bancada` | Manter como interface investigativa principal (revelação progressiva a partir de achados) |
| `Rede` | Evoluir futuramente para apresentação contextual sob demanda (achado, transcrição, acervo) |
| `Matriz` | Priorizar comparações entre relatos e achados |
| `Trajetória` | Distinguir temporalidade dos acontecimentos e histórico técnico dos registros |
| `Acervo` | Atuar como base organizadora das investigações |
| `Ingestão` | Manter fluxo completo para análises individuais e coletivas |
| `Estrutura técnica` | Preservar para inspeção, auditoria e desenvolvimento |

### 7.2 Decisão experimental vigente

- **Congelamento deliberado de novas visualizações:** evitar adicionar novas visualizações de rede, posicionamento de nós ou widgets especulativos antes de realizar o primeiro experimento com um coletivo de **5 a 10 transcrições** (executando análise individual seguida de análise coletiva).
- **Critério empírico de utilidade:** observar diretamente o que o `RRS-W` acrescenta à capacidade investigativa em comparação com a leitura das transcrições e análises isoladas, deixando as necessidades emergentes desse uso coletivo guiarem os próximos passos.
