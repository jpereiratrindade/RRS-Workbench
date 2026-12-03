# RRS-Workbench (`rrsw`) — v0.1.0

Ambiente experimental de exploração, visualização e articulação de espaços de representação constituídos pelo **RRS-K**.

> **Simples, leve. Sempre pronto. Sempre incompleto.**

Documentação fundadora e notas arquiteturais:
- [docs/documento-fundador.md](docs/documento-fundador.md)
- [docs/arquitetura-experimental.md](docs/arquitetura-experimental.md)
- [docs/contrato-rrsw-analysis-0.1.md](docs/contrato-rrsw-analysis-0.1.md) (protocolo de análise externa `rrsw-analysis/0.1` + [JSON Schema](docs/schemas/rrsw-analysis-0.1.schema.json))

## Pré-requisitos

- Compilador C++26 (`g++ >= 14`)
- `cmake >= 3.28`
- `ninja`
- Uma instância em execução do `RRS-K` (`rrsk serve`)
- Opcional para a suíte completa de testes: `node` (`rrsw_ui_tests`) e `python3` + binário `rrsk` (`rrsw_integration_rrsk`)

Zero dependências externas de rede, bibliotecas C++ terceiras ou frameworks JS.

## Compilação e Testes

```bash
cmake -B build -G Ninja -DCMAKE_CXX_COMPILER=g++ -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

Para incluir explicitamente o teste de integração contra um binário `rrsk` específico:

```bash
cmake -B build -G Ninja -DCMAKE_CXX_COMPILER=g++ -DCMAKE_BUILD_TYPE=Release -DRRSW_RRSK_BIN=/caminho/para/rrsk
cmake --build build
ctest --test-dir build --output-on-failure
```

## Execução

1. Suba uma instância do `RRS-K` apontando para um store real:

```bash
rrsk serve --store ~/.local/share/rrsk/store.json --host 127.0.0.1 --port 8099
```

2. Em outro terminal, inicie o `RRS-Workbench` (modo estrito `read-only` por padrão):

```bash
./build/rrsw --host 127.0.0.1 --port 8090 --upstream http://127.0.0.1:8099
```

Para habilitar importação portátil de `SpaceBundle` (`read+import`), adicione `--allow-import`. Para habilitar autorização e incorporação de propostas externas (`read+ingest`), adicione `--allow-ingest`:

```bash
./build/rrsw --host 127.0.0.1 --port 8090 --upstream http://127.0.0.1:8099 --allow-ingest
```

3. Abra no navegador a URL autenticada exibida na saída do `rrsw` (`http://127.0.0.1:8090/?token=...`) ou execute `./deploy/rrsw-open`. O Workbench exibirá o estado **Logado · `<usuário>`** diretamente abaixo de **Conectado** no topo esquerdo.

## Opções da CLI (`rrsw`)

- `--host <ip>`: endereço de escuta local (padrão `127.0.0.1`)
- `--port <porta>`: porta HTTP do Workbench (padrão `8090`; use `0` para porta efêmera em hosts multiusuário)
- `--upstream <url>`: URL da REST API do `RRS-K` (padrão `http://127.0.0.1:8080`)
- `--web-dir <caminho>`: diretório de arquivos estáticos (padrão `web/` do repositório)
- `--ingest-dir <caminho>`: diretório para preservação de propostas externas recebidas (padrão `~/.local/share/rrsw/ingest`)
- `--rrsk-bin <caminho>`: executável `rrsk` usado para staging atômico com `rrsk exec` (autodetectado no `PATH` ou `~/.local/bin/rrsk`)
- `--max-body-mb <N>`: limite de corpo HTTP em MiB, de `1` a `512` (padrão `16`)
- `--identity-mode <modo>`: vínculo com a identidade do OS (`os-enforced`, padrão, trava e valida atores contra o usuário do processo via `geteuid()`/`getpwuid_r()`; `os-default` apenas pré-preenche e carimba metadados `os_*`)
- `--session-token <token>`: define explicitamente o token de sessão OS (`>= 16` caracteres)
- `--no-session-token`: desabilita a proteção por token de sessão local (não recomendado em máquinas compartilhadas)
- `--session-file <caminho>`: arquivo `0600` onde a URL autenticada e o token são gravados (padrão `$XDG_RUNTIME_DIR/rrsw/session-<porta>.json`)
- `--allow-import`: habilita `POST /api/v0.1/bundles/import` sobre o modo de leitura (`read+import`)
- `--allow-ingest`: habilita autorização e incorporação atômica de propostas externas (`read+ingest`)
- `--allow-mutations`: habilita encaminhamento de todas as operações mutantes em `/api/*` (`read-write`)
- `--allow-remote-bind`: permite vincular `--host` fora de loopback (não recomendado sem proxy autenticado e TLS)
- `--allow-remote-upstream`: permite apontar `--upstream` ou `/workbench/upstream` para hosts não-loopback
- `--version`, `--help`

### Operação por login do OS (estações individuais ou hosts multiusuário)

Para uso contínuo em cada login Linux sem serviço global compartilhado, instale `deploy/systemd/rrsw-user.service` (`systemctl --user enable --now rrsw-user`) e abra a sessão ativa com `deploy/rrsw-open`.

## Recepção de Elaborações Externas vs Importação de `SpaceBundle`

- **Propostas de Constituição (Ingestão Externa — aba `Ingestão`):** recebem arquivos JSON com sequências de operações nativas `rrsk/0.1` elaboradas externamente (a partir de relatos previamente transcritos), preservam o arquivo `original.json` byte a byte com SHA-256, verificam conformidade estrutural e recortes UTF-8, expõem a materialidade e fundamentações para inspeção e exigem autorização explícita (`authorized_by`) antes da incorporação atômica em dois estágios (`rrsk exec` em staging isolado + `POST /v0.1/bundles/import` no `RRS-K` vivo).
- **Portabilidade (`SpaceBundle`):** exporta e importa espaços já constituídos e selados criptograficamente por outra instância `RRS-K`.
- **Acervo Primário, Solicitações e Investigação (Diretriz `RRS-DIR-INGEST-001` — abas `Acervo` e `Investigações`):**
  - **`Acervo` (`POST /workbench/transcripts`):** preserva transcrições `.txt` UTF-8 originais como materialidades em espaços `tr_<record_id>` do `RRS-K` (sem endosso factual, com detecção de duplicata por SHA-256 e controle `restricted_no_external`).
  - **Solicitações Congeladas e Pacotes ZIP (`POST /workbench/requests`, `GET /workbench/requests/{id}/export`):** geram pacotes determinísticos (`RRS_REQUEST_<id>.zip` com `manifest.json`, `INSTRUCOES_ANALISE.md`, `transcricoes/*.txt` e eventuais `analises_anteriores/*.json`) imunes a edições posteriores do acervo.
  - **Validação `rrsw-analysis/0.1` e Proteção contra Loops/Degeneração (`POST /workbench/requests/{id}/responses`):** verifica hashes do manifesto e fontes, offsets exatos em bytes UTF-8 (rejeitando citações ambíguas sem `occurrence`/contexto), bloqueio de auto-aprovação, limites estruturais (`ValidationLimits`), repetição exata (`EXACT_DUPLICATE_ASSERTION`), ciclos operacionais (`OPERATIONAL_CYCLE`, preservando ciclos legítimos do domínio em `relations`) e alertas de repetição semântica. Limites padrão sugeridos para futuros controladores LLM externos: `4096` tokens por chamada, `120s` de timeout, `2` tentativas e encerramento após `2` lotes sem ganho informacional.
  - **Constituição Atômica e Consulta Investigativa (`incorporate`, `GET /workbench/investigate/{space_id}`):** compila deterministicamente para `env_<tag>` + `compose_spaces` em `an_<tag>` com âncoras `evidence_anchor` via `rrsk exec` isolado + `bundles/import` e recupera afirmações, achados ACTR/Eureka, divergências e questões em aberto com citações clicáveis no texto integral.

## Garantias de Segurança e Contrato

- **Modo `read-only` por padrão:** qualquer operação mutante (inclusive `bundles/import`) é bloqueada com `405`, salvo habilitação explícita por `--allow-import` ou `--allow-mutations` e confirmação explícita na interface antes de importar.
- **Validação prévia de contrato no `/workbench/upstream`:** o destino candidato é sondado em `GET /health` exigindo HTTP `200` e `"contract":"rrsk/0.1"` + `"ok":true` antes de substituir o upstream ativo.
- **Identidade do OS, Isolamento de Sessão e Auditoria:** o `rrsw` resolve a identidade real do processo (`geteuid()` + `getpwuid_r()` + `gethostname()`), protege `/workbench/*` e `/api/*` por token aleatório de 256 bits gravado em arquivo `0600` (`$XDG_RUNTIME_DIR/rrsw/session-*.json`, cookie `HttpOnly; SameSite=Strict` ou `Authorization: Bearer`), impõe correspondência de identidade no modo `os-enforced` (`403 IDENTITY_MISMATCH`), carimba metadados `os_*` imutáveis pelo cliente na proveniência do `RRS-K` e mantém trilha local de auditoria em `<ingest_dir>/audit.jsonl` (`GET /workbench/audit`).
- **Proteção contra CSRF local:** requisições mutantes validam `Sec-Fetch-Site`, `Origin` vs `Host` e `Content-Type: application/json`, além de cabeçalhos `CSP`, `X-Content-Type-Options: nosniff` e `Referrer-Policy: no-referrer`.

## Perspectivas Disponíveis na v0.1.0

- **Rede**: grafo relacional SVG interativo (arrastar nós, zoom/pan, busca sem perda de foco, filtro por espaço constituinte, arestas direcionadas de relações e tracejadas de correspondências).
- **Matriz**: matriz interativa pré-indexada alternável entre *Relações*, *Correspondências* e *Materialidades compartilhadas* (suportando múltiplas relações por par).
- **Descritores**: tabela filtrável por dimensão, status (`active`/todos) e texto, conectando descritores às identidades alvo.
- **Trajetória**: linha do tempo das revisões do espaço (`r0..rN`), com recuperação direta de estados históricos e barra inferior de revisões.
- **Comparar**: comparação lado a lado entre dois espaços ou revisões históricas (identidades exclusivas/comuns, materialidades por `digest`, dimensões de descritores e correspondências).
- **Inspeção do recurso selecionado**: descritores agrupados por dimensão (incluindo `supersedes`), relações de entrada/saída, correspondências, proveniência e materialidades resolvidas sob demanda via `RRS-K`.
- **Portabilidade e Integridade**: exportação/importação confirmada de `SpaceBundle` e relatório completo de integridade/migrações (incluindo exibição estruturada de violações quando `/v0.1/verify` retorna HTTP `422`).
