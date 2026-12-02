# RRS-Workbench (`rrsw`) — v0.1.0

Ambiente experimental de exploração, visualização e articulação de espaços de representação constituídos pelo **RRS-K**.

> **Simples, leve. Sempre pronto. Sempre incompleto.**

Documentação fundadora e notas arquiteturais:
- [docs/documento-fundador.md](docs/documento-fundador.md)
- [docs/arquitetura-experimental.md](docs/arquitetura-experimental.md)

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

Para habilitar também importação portátil de `SpaceBundle` pela interface (`read+import`), adicione `--allow-import`.

3. Abra `http://127.0.0.1:8090` no navegador.

## Opções da CLI (`rrsw`)

- `--host <ip>`: endereço de escuta local (padrão `127.0.0.1`)
- `--port <porta>`: porta HTTP do Workbench (padrão `8090`)
- `--upstream <url>`: URL da REST API do `RRS-K` (padrão `http://127.0.0.1:8080`)
- `--web-dir <caminho>`: diretório de arquivos estáticos (padrão `web/` do repositório)
- `--max-body-mb <N>`: limite de corpo HTTP em MiB, de `1` a `512` (padrão `16`)
- `--allow-import`: habilita `POST /api/v0.1/bundles/import` sobre o modo de leitura (`read+import`)
- `--allow-mutations`: habilita encaminhamento de todas as operações mutantes em `/api/*` (`read-write`)
- `--allow-remote-bind`: permite vincular `--host` fora de loopback (não recomendado sem proxy autenticado e TLS)
- `--allow-remote-upstream`: permite apontar `--upstream` ou `/workbench/upstream` para hosts não-loopback
- `--version`, `--help`

## Garantias de Segurança e Contrato

- **Modo `read-only` por padrão:** qualquer operação mutante (inclusive `bundles/import`) é bloqueada com `405`, salvo habilitação explícita por `--allow-import` ou `--allow-mutations` e confirmação explícita na interface antes de importar.
- **Validação prévia de contrato no `/workbench/upstream`:** o destino candidato é sondado em `GET /health` exigindo HTTP `200` e `"contract":"rrsk/0.1"` + `"ok":true` antes de substituir o upstream ativo.
- **Proteção contra CSRF local:** requisições mutantes validam `Sec-Fetch-Site`, `Origin` vs `Host` e `Content-Type: application/json`, além de cabeçalhos `CSP`, `X-Content-Type-Options: nosniff` e `Referrer-Policy: no-referrer`.

## Perspectivas Disponíveis na v0.1.0

- **Rede**: grafo relacional SVG interativo (arrastar nós, zoom/pan, busca sem perda de foco, filtro por espaço constituinte, arestas direcionadas de relações e tracejadas de correspondências).
- **Matriz**: matriz interativa pré-indexada alternável entre *Relações*, *Correspondências* e *Materialidades compartilhadas* (suportando múltiplas relações por par).
- **Descritores**: tabela filtrável por dimensão, status (`active`/todos) e texto, conectando descritores às identidades alvo.
- **Trajetória**: linha do tempo das revisões do espaço (`r0..rN`), com recuperação direta de estados históricos e barra inferior de revisões.
- **Comparar**: comparação lado a lado entre dois espaços ou revisões históricas (identidades exclusivas/comuns, materialidades por `digest`, dimensões de descritores e correspondências).
- **Inspeção do recurso selecionado**: descritores agrupados por dimensão (incluindo `supersedes`), relações de entrada/saída, correspondências, proveniência e materialidades resolvidas sob demanda via `RRS-K`.
- **Portabilidade e Integridade**: exportação/importação confirmada de `SpaceBundle` e relatório completo de integridade/migrações (incluindo exibição estruturada de violações quando `/v0.1/verify` retorna HTTP `422`).
