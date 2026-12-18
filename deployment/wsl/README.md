# Canary com bots e cast no WSL

## Overview

Para instalar do início, configurar LiteLLM com OpenAI/Gemini e preparar replay
e benchmark, use o [guia de configuração inicial](../brain/SETUP.pt-BR.md).

Implantação local em `/home/daniel/canary-bots-wsl`. O código executado fica no
disco Linux; os ajustes locais são preservados. As validações históricas abaixo
registram suas revisões; confira imagem/binário/configuração antes de atribuir
uma revisão da `main` ao runtime atual.
O projeto Compose é `canary-bots-wsl` e usa volumes próprios. O banco não publica
porta no host. Jogo e site publicam somente em `127.0.0.1`.

## Partida do jogo e histórico de status

### Logon e parada coordenada

No Windows, a tarefa de logon do usuário chama [start-canary.ps1](start-canary.ps1)
a partir de uma cópia local. Ela abre o Docker Desktop se necessário e executa
[autostart.py](autostart.py), instalado como
`~/.local/share/canary-autostart/start.py` no Ubuntu WSL. Use limite de 35 minutos
na tarefa, duas repetições com intervalo de três minutos e apenas uma instância.
O verificador aguarda até 30 minutos, confere os 11 serviços da instalação com
Eve e Observatório, depois o login, a porta do jogo e a API do Brain. Consulte
`startup.log` ao lado do script no Ubuntu. Apenas falhas de partida com erro do
Docker e política de reinício são repetidas. Uma parada manual limpa permanece
válida. O logon depende da máquina ligada e da sessão do usuário.

Para manutenção planejada, mantenha o banco disponível, aguarde a saída normal
do jogo após SIGTERM e confira os recibos de jogadores e bots, a flag
`should_restore_states` e o banco antes de parar o MariaDB. Se houver
`SHUTDOWN_SAVE_FAILED`, preserve o processo e investigue antes de uma nova
tentativa autorizada. A atividade é capturada antes de desconectar os jogadores.
A gravação dos estados e da flag usa uma transação com recibo após os demais
estágios. A limpeza da flag no próximo início é síncrona.

Para sinais simultâneos, os dois contêineres precisam montar o mesmo volume
local `shutdown-order` em `/run/canary-shutdown`. O jogo mantém uma trava
compartilhada até sair. [database-shutdown.sh](database-shutdown.sh) aguarda
a trava exclusiva antes de repassar SIGTERM ao MariaDB. Confira
`[ShutdownOrder]` nos logs do banco. O Compose reserva 120 segundos para o
jogo e 160 para o banco. O Docker ou o host pode impor um encerramento forçado
antes da conclusão. A trava não protege contra SIGKILL ou queda de energia.

### Conexão inicial

O processo do jogo só inicia depois que a conta do jogo conecta ao banco
`canary` e executa `SELECT 1`. O próprio contêiner faz a verificação, inclusive
quando o Docker reinicia os serviços sem passar pelo Compose. Cada tentativa
dispõe de até três segundos dentro do limite de 120 segundos. Confira
`[DatabaseReady] waiting`, `ready attempts=N` ou `timeout attempts=N`.
Se o prazo vencer, o processo encerra com falha e vale a política de reinício
do serviço.

O [coletor do Eve](../eve/README.md) passa `--status-journal` ao
`ops-digest.py` nas leituras agendadas de 30 segundos. Ele registra a
tentativa existente antes de coletar os demais dados. Não consulta o jogo
outra vez em caso de erro. Uma consulta avulsa sem essa opção continua
somente leitura. Ao medir de fora do contêiner em uma janela de manutenção,
pause o timer, aguarde a conclusão do serviço e deixe seis segundos livres
antes e depois das medições. Restaure o timer ao fechar a janela.

Leia `~/.local/state/canary-eve/status.jsonl` no host. O arquivo e seu
antecessor `status.jsonl.1` têm limite individual de 4 MiB e ficam fora
do diretório montado no Eve. Cada linha guarda a hora UTC em `at`, a porta,
a duração em `duration_ms` e um resultado em `outcome`.

- `valid` inclui o total online de uma resposta TSQP 15.25.
- `invalid` indica resposta vazia, incompleta ou inválida.
- `unavailable` indica falha de conexão ou limite de tempo.
- `no_measurement` aponta uma tentativa interrompida ou uma consulta
  evitada pelo intervalo mínimo de seis segundos ou pela recuperação de
  um registro de controle danificado. Após interrupção abrupta,
  a linha aparece na execução seguinte. Uma lacuna acima de 60 segundos
  entre tentativas aparece em `gap_seconds`. Se o coletor parar, compare
  a hora da última linha com o relógio. Ausência de medição deixa a
  disponibilidade daquele período desconhecida.

## Interface

- `[setup.py:here]` / `[rsa_key.py:ensure_rsa_key]` — Cria `.env`, uma chave RSA privada exclusiva em `runtime/secrets/canary-rsa-key.pem`, a chave pública correspondente em `runtime/config/canary-rsa-public.pem` e `runtime/config/{server,worker}.json` quando ausentes. Preserva a chave privada e regenera os scripts SQL em `initdb/` a cada execução.
- `[setup-gateway.py:prepare]` / `[setup-gateway.py:prepare_coordination]` / `[setup-gateway.py:add_coordination]` — CLI (`--directory`, `--coordination`) que prepara `runtime/config/litellm.yaml`, `runtime/config/litellm-coordination.yaml` e `runtime/secrets/litellm-{provider,worker,db,ui,redis}.env` com modo `0600`.
- `[game-entrypoint.py:main]` / `[game-entrypoint.py:render]` / `[game-entrypoint.py:port]` — Entrypoint do container `game` que renderiza `config.lua` com overrides de ambiente (`MARIADB_PASSWORD`, `GAME_PUBLIC_IP`, `GAME_LOGIN_PORT`, `GAME_PROTOCOL_PORT`, `GAME_STATUS_PORT`, `GAME_DISABLE_MAP_DOWNLOAD`, `GAME_DISABLE_GLOBAL_SAVE_SHUTDOWN`, `BOT_POPULATION_REFERENCE_BOTS`, `BOT_PLAYERS_ONLINE`), instala `/etc/canary-brain/server.json` em `data/bot/brain.json` e executa `/canary/canary`.
- `[verify-build-source.py:main]` / `[verify-build-source.py:verify]` — CLI (`--source`, `--revision`) que valida checkout Git standalone, limpo, sem `alternates` ou submódulos, conferindo o SHA-1 de cada blob rastreado.
- `[validate-native-unit-evidence.py:validate]` / `[validate-native-unit-evidence.py:main]` / `[native-release-unit.bake.hcl]` — Validador e definição Docker Buildx Bake para evidências de testes unitários nativos em release.
- [Observatório e censo](#observatório-canary) — `monitor.compose.yaml`, `monitor-population.py` e o serviço systemd publicam o painel, a cópia de leitura do Brain e o censo.
- `[monitor-bot.py:main]` / `[monitor-bot.py:sample]` / `[monitor-bot.py:assess]` / `[monitor-bot.py:command]` — CLI (`--seconds`, `--interval`, `--history`, `--require-floor`, `--require-xp-increase`, `--require-level-increase`) que amostra o progresso do piloto 65001 (`Grizzle Alyronia`) via `bot_commands` e SQLite do worker.
- `[ops-digest.py:main]` / `[ops-digest.py:build_digest]` / `[ops-digest.py:completed_save_health]` / `[ops-digest.py:evaluate]` / `[ops-digest.py:render]` — CLI (`--json`, `--out`, `--window`, `--history`, `--status-port`, `--status-journal`) que agrega saúde de containers, protocolo nativo (`7173`), estado de Grizzle, saúde de saves concluídos e logs em um veredito (`GREEN`, `AMBER`, `RED`).
- `[smoke.py:base]` — Smoke test de conectividade HTTP (`http://127.0.0.1:8080/`, `/index.php/worldmap`, `/login.php` com `@cast`) e portas TCP `7171`/`7172`/`7173`.
- `[runtime-schema.sql:bot_state_persistence]` / `[runtime-schema.sql:bot_startup_config]` / `[runtime-schema.sql:bot_nav_events]` / `[runtime-schema.sql:bot_test_commands]` / `[runtime-schema.sql:player_charms]` / `[runtime-schema.sql:players]` — Tabelas de persistência/telemetria de bots e migrações `INT UNSIGNED` / `BIGINT UNSIGNED`.
- `[web-entrypoint.sh:myaac-entrypoint]` / `[worldmap-menu.php:$db]` / `[patch-myaac-status.php:$path]` — Scripts de inicialização e patch do container MyAAC (`Web.Dockerfile`).
- `[compose.yaml:services]` / `[Dockerfile:build]` / `[Dockerfile.release:build]` / `[Dockerfile.release.arm64:build]` / `[Web.Dockerfile:ENTRYPOINT]` — Definições de build e serviços Docker Compose do projeto `canary-bots-wsl` (incluindo a chave RSA privada montada read-only em `/canary/key.pem`, o serviço `litellm-decisions` sob perfil `gemini-decisions`, override `config.lua.dist` no `game`, `litellm-client.env` no `brain` e mount read-only `./runtime/store-images` no `web`).

## Invariants

- `[game-entrypoint.py:render]` — `MARIADB_PASSWORD` deve estar definido; `GAME_LOGIN_PORT`, `GAME_PROTOCOL_PORT` e `GAME_STATUS_PORT` devem ser 3 portas distintas em `1..65535`; `GAME_DISABLE_GLOBAL_SAVE_SHUTDOWN` deve ser `''` ou `'1'`.
- `[setup-gateway.py:prepare]` cria os arquivos que gerencia de forma exclusiva, com modo `0600` e `umask 0077`. `add_coordination` mantém `cache=False` e `cache_responses=False`.
- `[verify-build-source.py:verify]` — `SOURCE_REVISION` deve ter 40 caracteres hexadecimais minúsculos idênticos ao `HEAD`, sem worktrees linkadas, `objects/info/alternates` ou alterações na árvore.
- `[ops-digest.py:evaluate]` — Marca `RED` para falha de serviço essencial, ausência do protocolo de status, observação do Grizzle vencida ou perda de progresso. Falhas de endpoints HTTP e reinícios dentro da janela de observação podem gerar `AMBER`. O Lens e o ClickHouse são considerados inativos quando ambos estão parados, e falhas parciais na pilha ativa geram aviso.

## Side Effects

- `[setup.py:here]` / `[rsa_key.py:ensure_rsa_key]` / `[setup-gateway.py:prepare]` — Cria diretórios `initdb/` e `runtime/{world,config,secrets}` e grava arquivos `.env`, `.sql`, `.json`, `.yaml` e as chaves RSA locais; a chave privada fica com modo `0600` e nunca entra na imagem.
- `[game-entrypoint.py:main]` — Escreve `/canary/config.lua`, copia `data/bot/brain.json` e substitui o processo atual por `/canary/canary` via `os.execv`.
- `[monitor-bot.py:command]` / `[monitor-bot.py:main]` — Executa `docker exec` para inserir comandos em `bot_commands` no MariaDB, lê `state.sqlite3` no container `brain` e acrescenta amostras a `runtime/monitor-grizzle.jsonl`.
- `[web-entrypoint.sh:myaac-entrypoint]` / `[worldmap-menu.php:$db]` / `[patch-myaac-status.php:file_put_contents]` — Atualiza `myaac_menu` e `myaac_settings` no banco, aplica patch em `/var/www/html/system/status.php` e limpa o cache do MyAAC.

## Verification

- Para os testes offline, utilize o [ambiente de QA](../../tests/fixture/README.md#verification) e execute `python -m pytest deployment/wsl` na raiz do repositório. Para conferir o Compose recém-configurado, execute `docker compose config --quiet` no diretório `deployment/wsl`.

## Operação

No Ubuntu/WSL:

```bash
cd /home/daniel/canary-bots-wsl/deployment/wsl
docker compose up -d database game web
docker compose ps
docker compose logs --tail=100 game
python3 smoke.py
```

Site: `http://127.0.0.1:8080/`. Serviço HTTP de login:
`http://127.0.0.1:8080/login.php`. Porta do jogo: `7172`; login binário: `7171`;
status: `7173`. A conta administrativa inicial deve ser configurada com credenciais locais seguras.
Use `@cast` ou `@livestream` com senha vazia após os bots carregarem. Consulte o [guia do cliente](../client/README.md#watch-a-cast) para as permissões e os casts de humanos. O cliente não
faz parte desta implantação; use OTClient Redemption com os assets compatíveis.
Confira o protocolo anunciado pelo status nativo em `7173`. Para a `main`,
selecione `1525` no OTClient. O [guia do cliente](../client/README.md) descreve
os assets e os endpoints.

O banco de referência foi importado com o schema e os sete seeds de `database/bots/` na ordem
documentada, mais `runtime-schema.sql`: persistência/telemetria ausentes da
migração distribuída e campos de charms com a mesma capacidade `uint32_t` do
código nativo. O `setup.py` grava `BOT_PLAYERS_ONLINE=997` em um `.env` novo.
O padrão do Compose sem a variável é 500. Preserve a população desejada em
uma atualização. Use `BOT_POPULATION_REFERENCE_BOTS` para incluir os pilotos
por GUID em uma população menor. Consulte a
[seleção da população](../BOT_POPULATION.md) para os requisitos e a ordem
de seleção.
Na `main`, a inicialização carrega um bot por vez e cede ao dispatcher após cada
carga com atraso adaptativo de `100 ms` até `1000 ms` (sem a antiga pausa fixa
de 35 segundos), publicando progresso `[BOT_BATCH]` e visibilidade online a cada
50 bots e ao final. O Grizzle carrega no início; os demais ficam disponíveis
gradualmente.

Use o [mapa da versão upstream v3.6.1](https://github.com/opentibiabr/canary/releases/download/v3.6.1/otservbr.otbm)
em `runtime/world/otservbr.otbm`. Em instalações anteriores, guarde o mapa antigo
junto ao backup antes de atualizá-lo. O mapa não é versionado.

A limpeza por inatividade e a cobrança automática de aluguel ficam desativadas
neste ambiente local. Os seeds têm datas antigas; os padrões de produção
retomariam as casas e transfeririam a decoração antes da ativação dos bots.

## Identidade do build nativo

O build de release usa `Dockerfile.release`; o Dockerfile legado e o Compose
fixado de core-qa permanecem inalterados para preservar seus recibos.
O build de release exige um clone independente nativo do Linux, completo, limpo e
com commit: não use um checkout Windows com conversão CRLF, linked worktree ou
clone com `objects/info/alternates`. Execute o build nesse clone, com
`SOURCE_REVISION` igual ao HEAD e
`BUILD_GIT_DIRECTORY` apontando para seu diretório Git absoluto:

```bash
export SOURCE_REVISION="$(git rev-parse HEAD)"
export BUILD_GIT_DIRECTORY="$(git rev-parse --absolute-git-dir)"
python3 verify-build-source.py --source "$(git rev-parse --show-toplevel)" --revision "$SOURCE_REVISION"
docker compose build game
```

No comando Docker direto, use `-f deployment/wsl/Dockerfile.release` e
`--build-context gitmeta="$BUILD_GIT_DIRECTORY"`. No build AMD64, o vcpkg
é obtido pelo `builtin-baseline` de `vcpkg.json`. O BuildKit monta o contexto
Git para leitura e extrai o commit em um tmpfs. A verificação compara os
arquivos rastreados dessa árvore com os objetos do commit antes de compilar.
A imagem recebe a mesma revisão no executável, na biblioteca, nos dados e na
label OCI. O diretório `.git` fica fora das camadas da imagem.

Construa as imagens em um checkout Linux limpo e independente. Confira
`verify-build-source.py` no checkout e valide a identidade nativa e a label OCI
antes de implantar. Preserve os arquivos privados e os volumes do runtime.

### Perfil ARM64 (aarch64)

`Dockerfile.release.arm64`: base `ubuntu:24.04` fixada pelo digest do manifesto
`linux/arm64`, triplets vcpkg target/host `arm64-linux` e
`CANARY_TARGET_ARCH=armv8-a` no lugar de `-march=native`, para que binário e
`libbot_engine.so` usem a mesma linha de base ARMv8-A portável em vez da
microarquitetura do host de build. Use o mesmo verificador de fonte,
`SOURCE_REVISION` e alvo `game`. Para WSL/x86-64, use `Dockerfile.release`.

O baseline fixado em `Dockerfile.release.arm64` diverge do manifesto atual
`vcpkg.json`. Alinhe a receita e valide a imagem ARM64 antes de implantá-la.
Os comandos abaixo são o roteiro de validação desse perfil. Há dois modos
de execução:

**Modo 1 — host AArch64 nativo.** Sem emulação; os triplets são coerentes
por construção. Build direto no clone limpo, como no perfil x86-64:

```bash
docker build -f deployment/wsl/Dockerfile.release.arm64 \
  --build-context gitmeta="$BUILD_GIT_DIRECTORY" \
  --build-arg SOURCE_REVISION="$SOURCE_REVISION" .
```

**Modo 2 — executor isolado amd64 (WSL) por cross-build.** O executor
designado (Pitagoras) roda WSL amd64: o build é feito por emulação (ou nó
ARM externo) com `--platform linux/arm64`. Sob emulação, todas as etapas —
apt, bootstrap e ferramentas de host do vcpkg, compilador — executam como
arm64, mantendo `--host-triplet=arm64-linux` coerente.

*Inventário do builder (readonly, autorizado no estágio atual; este*
*repositório não instala binfmt nem provisiona builder):* o build é
vinculado a um builder **nomeado** — escolha um, registre a identidade e
use o mesmo nome no comando de build:

```bash
docker buildx ls                          # lista builders; 'platforms' = capacidade ANUNCIADA, não prova
docker buildx inspect <BUILDER> --bootstrap=false
# registre no handoff: driver, nó(s) e endpoint(s) deste builder
```

*Aviso de identidade da sonda:* `docker run` executa pelo daemon Docker
corrente, que pode ser **diferente** do builder selecionado pelo
`buildx build` — sucesso local (QEMU) não atesta builder remoto, e um nó
ARM externo pode executar etapas ARM mesmo com o daemon local incapaz.
Uma sonda de execução só vale se rodar **pelo mesmo builder nomeado**
(por exemplo, um build mínimo `docker buildx build --builder <BUILDER>
--platform linux/arm64`); como execução de container é ação distinta do
inventário readonly autorizado, a capacidade de execução do builder fica
**explicitamente não comprovada** até o build autorizado estabelecê-la.

*Build (somente quando autorizado), com builder nomeado, plataforma*
*explícita, recursos limitados e saída identificada:*

```bash
docker buildx build --builder <BUILDER> \
  -f deployment/wsl/Dockerfile.release.arm64 \
  --platform linux/arm64 \
  --build-context gitmeta="$BUILD_GIT_DIRECTORY" \
  --build-arg SOURCE_REVISION="$SOURCE_REVISION" \
  --build-arg BUILD_JOBS=2 \
  -t canary-game:arm64-"$SOURCE_REVISION" \
  --output type=docker .
docker image inspect canary-game:arm64-"$SOURCE_REVISION" \
  --format '{{.Architecture}} {{index .Config.Labels "org.opencontainers.image.revision"}}'
# esperado: arm64 <SOURCE_REVISION>
```

*A imagem ARM64 preserva o banco de compilação em
`/canary/compile_commands.json` (exportado com
`CMAKE_EXPORT_COMPILE_COMMANDS=ON`), permitindo conferir offline os flags
efetivos — incluindo `-march=armv8-a` e os include paths do vcpkg — do par
canary/`libbot_engine.so` efetivamente construído.*

*Limites do modo emulado:* dependências do vcpkg dominam o tempo e podem
levar horas; mantenha `BUILD_JOBS` contido (o padrão do perfil é 3; 2 é um
ponto de partida seguro sob QEMU), execute apenas o build — nenhum serviço,
restart ou uso da máquina de produção nesta etapa — e exporte a imagem com
tag, label e identidade do builder (driver/nó/endpoint) registradas no
handoff antes de qualquer uso.

## Observatório Canary

Abra o [Observatório Canary](http://127.0.0.1:8092/monitor) para acompanhar o elenco, o uso do Brain, as trajetórias, as gravações e o diretório de casts. O painel aceita conexões do host pela porta local 8092. A supervisão com comandos continua na porta 8091.

```bash
cd /mnt/e/Development/tibia/canary-bots-with-cast
canary_monitor_data="$HOME/canary-bots-wsl/deployment/wsl/runtime/monitor"
python3 deployment/wsl/monitor-population.py --directory "$canary_monitor_data" --prepare
docker compose -f deployment/wsl/monitor.compose.yaml up -d --build --wait monitor
install -Dm0644 deployment/wsl/monitor-population.py "$HOME/.local/share/canary-monitor/monitor-population.py"
install -Dm0644 deployment/brain/src/canary_brain/population_census.py "$HOME/.local/share/canary-monitor/population_census.py"
install -Dm0644 deployment/wsl/canary-monitor-population.service "$HOME/.config/systemd/user/canary-monitor-population.service"
systemctl --user daemon-reload
systemctl --user enable canary-monitor-population.service
systemctl --user restart canary-monitor-population.service
```

O serviço de usuário `canary-monitor-population` publica o censo de bots acordados e hibernados a partir dos resumos do jogo. Com o `linger` ativo no Ubuntu, ele sobe quando o WSL inicia e aguarda os containers. O painel lê o resumo, as configurações públicas filtradas pelo comando de preparação, o status nativo e o World Map. O coletor `monitor-snapshot` abre o SQLite do Brain em modo de leitura e publica uma cópia consistente em memória a cada 8 segundos. O painel monta essa cópia e o arquivo de replay somente para leitura. As trajetórias novas são gravadas no volume próprio `monitor-history`, com retenção de 24 horas para o World Map e 4 horas para a telemetria do Brain.

O painel preserva o horário UTC do Docker e prioriza o censo nativo v2 por até 120 segundos. Ele mostra bots cadastrados, ativos, acordados, hibernados e materializados, humanos no jogo, bots com público real, sessões de espectadores e âncoras de vigília. O protocolo 7173 fornece o total online de forma independente. Um censo vencido ou uma publicação v2 indisponível deixa as contagens em branco. Após rollback, a linha Lua antiga permite mostrar a amostra iterada e, quando presentes, suas âncoras. A contagem global de humanos depende de v2.

Na atualização para v2, publique os leitores primeiro. O binding do censo pertence ao executável do Canary. Use o executável e a biblioteca `libbot_engine.so` da mesma compilação com o evento `bot_population.lua` correspondente.

**Verificar ao vivo** consulta a última amostra de cada fonte. O painel verifica as fontes a cada 12 segundos enquanto está visível. Em **Aprendizados**, cada ação abre um diagrama com o contexto, a pontuação e os episódios ainda disponíveis. **Ver cena animada** apresenta uma ilustração com os dados do episódio usado como referência. A cena pode ser parada e baixada em WebP animado. A ficha de dados pode ser exportada em PNG no navegador.

O Compose de referência monta `/home/daniel/canary-bots-wsl/deployment/wsl/runtime/monitor`, usa os volumes existentes da implantação e aponta para `replay-prod-20261108.sqlite3`. Em outra instalação, alinhe o bind ao diretório preparado por `--directory` e ao serviço de usuário. Ajuste os nomes dos volumes e o argumento `--replay` ao arquivo disponível. O painel lê gravações existentes e amostra coordenadas sem iniciar uma captura do jogo.

## Telemetria opcional com Lens

Lens recebe e exibe traces. O ClickHouse guarda esses traces. Os dois ficam
desligados por padrão. O jogo usa MariaDB e o Brain usa o LiteLLM para decisões.
O Observatório acompanha o jogo e o Brain com o perfil Lens desligado. A tarefa
de inicialização do Windows chama `~/.local/share/canary-autostart/start.py` no
WSL. A lista de dependências desse script deve incluir somente os serviços
necessários à inicialização do Canary.

Para uma coleta solicitada pelo operador, execute no checkout Canary no WSL.
Use o override versionado com o Compose da instalação do Lens:

```bash
lens_dir="$HOME/canary-bots-wsl/deployment/lens/deploy/lens"
lens_override="$(git rev-parse --show-toplevel)/deployment/wsl/lens.opt-in.compose.yaml"
docker compose -p canary-bots-wsl --env-file "$lens_dir/.env" \
  -f "$lens_dir/compose.yaml" -f "$lens_override" --profile lens \
  up -d --wait clickhouse lens
```

Configure os exportadores que farão a coleta conforme o
[guia de tracing do Brain](../brain/LENS.md). O override
`runtime/config/canary-lens-gateway.override.yaml` da instalação WSL é
opcional para o gateway LiteLLM. Use o override Redis para a operação normal.

Ao encerrar a coleta, retire a configuração de exportação dos serviços que a
usaram e pare Lens e ClickHouse. O volume ClickHouse fica disponível para outra
sessão de tracing.

```bash
docker compose -p canary-bots-wsl --env-file "$lens_dir/.env" \
  -f "$lens_dir/compose.yaml" -f "$lens_override" --profile lens \
  stop lens clickhouse
```

## Gateway LiteLLM no mesmo projeto

Os serviços opcionais `litellm`, `litellm-db` e `litellm-redis` pertencem ao projeto
`canary-bots-wsl`, junto de database/game/brain/web. O PostgreSQL exclusivo
persiste usuários, sessões e configurações do painel. O Redis permanente tem
volume próprio para coordenação/autenticação; ambos ficam sem portas no host.
Redis não substitui o ledger SQLite nem habilita cache de respostas: preserve
`litellm_settings.cache: false` e `router_settings.cache_responses: false`.
Na instalação nova, prepare os arquivos e inicie o gateway como abaixo.
Em uma atualização, os arquivos existentes são preservados: siga primeiro a
[migração de coordenação Redis](../brain/SETUP.pt-BR.md#redis-de-coordenação-e-número-de-workers)
para derivar a política e incluir o override ativo antes de recriar `litellm`.
O helper `--coordination` aceita JSON; o guia também cobre políticas YAML.

```bash
cd /home/daniel/canary-bots-wsl/deployment/wsl
python3 setup-gateway.py
docker compose --profile gateway up -d --build --wait litellm
docker compose --profile gateway ps litellm litellm-db litellm-redis
```

O endpoint local é `http://127.0.0.1:4000/v1`; outros serviços deste Compose podem
usar `http://litellm:4000/v1`. A preparação inicial deixa a lista de modelos vazia:
o container pode ficar saudável, mas as chamadas de inferência permanecem
bloqueadas até configurar modelos e credenciais autorizados. Isso não muda o
provider do worker existente nem inicia testes pagos.

O painel fica em `http://127.0.0.1:4000/ui`: usuário padrão `admin`; a senha é
`UI_PASSWORD` se definida em `runtime/secrets/litellm-ui.env`, senão
`LITELLM_MASTER_KEY` do arquivo protegido `runtime/secrets/litellm-worker.env`.
Não compartilhe essa chave. A imagem oficial inclui Prisma e executa as
migrações na inicialização. O erro `Not connected to DB!` indica ausência
da conexão PostgreSQL, mesmo quando as credenciais de login estão corretas.

Os arquivos locais são `runtime/config/litellm.yaml` e os arquivos protegidos
`runtime/secrets/litellm-{provider,worker,db,ui,redis}.env`. A preparação preserva
senhas e `LITELLM_SALT_KEY` existentes; mantenha essa salt junto do backup do
banco para conservar o acesso aos dados criptografados.
Para uma configuração preexistente, acrescente explicitamente
`general_settings.custom_auth_settings: {mode: auto}` e recrie o gateway:
isso permite que sessões administrativas sejam validadas pelo LiteLLM.
A credencial do worker continua restrita às rotas e à identidade do benchmark;
suas falhas de política nunca passam para a autenticação administrativa.
Reutilize as credenciais nomeadas `openai` e `gemini` cadastradas na UI e configure
os aliases `canary-openai`/`canary-gemini` pelo
[exemplo com credenciais nomeadas](../brain/gateway/gateway.named-credentials.example.json),
seguindo a [etapa de associação de modelos](../brain/SETUP.pt-BR.md#4-cadastrar-credenciais-e-associar-modelos).
Copie somente `model_list`, mantendo a política do gateway e a coordenação Redis.
Após alterar a configuração, recrie somente `litellm` e revalide sua identidade.
Use o serviço deste Compose para a implantação WSL; o Compose independente em
`deployment/brain/gateway/` fica disponível para outros ambientes isolados.

## Worker de IA

O perfil `ai` usa a imagem `canary-bots-wsl-brain:local`; um merge não recompila
essa imagem. Para a configuração inicial, siga a
[etapa do worker LiteLLM](../brain/SETUP.pt-BR.md#6-configurar-as-rotas-litellm-do-worker),
que inclui os comandos de build e inicialização: configure `provider: litellm`,
prepare `runtime/secrets/litellm-client.env` com permissão `0600` e apenas
`LITELLM_API_KEY`, e preserve o ledger canônico existente em `brain-state`.
As credenciais OpenAI/Gemini permanecem no gateway.

O template de `setup.py` começa em modo nativo até a seleção de uma rota.
O Compose monta a chave interna em `/etc/canary-brain/litellm-client.env`.
Ao ativar IA, informe esse caminho em `credential_file` e use a URL
`http://litellm:4000/v1` no perfil do gateway. Para Luna, selecione
`decision_api: decisions` e `reasoning: true` para preservar os esforços
de diálogo, planejamento e reflexão em Responses.

Para usar Gemini Decision 1 nas decisões, o perfil `gemini-decisions` expõe
o LiteLLM compatível somente na rede interna do Compose. Cadastre o alias
`canary-gemini-decision-1` com upstream `gemini/gemini-decision-1` e use
`http://litellm-decisions:4000/v1` no bloco `gateway` do worker. Informe a
rota do Luna em `responses_gateway`, com `decision_api: responses`, para
diálogo, planejamento e reflexão. Os dois usam a mesma chave interna do
worker e o mesmo ledger.

Copie o [exemplo de rota Decisions](../brain/gateway/gateway.decisions.example.json)
para `runtime/config/litellm-decisions.json`. No arquivo privado
`runtime/secrets/litellm-decisions.env`, configure `GEMINI_API_KEY`, a chave
compartilhada `LITELLM_WORKER_KEY` e uma `LITELLM_MASTER_KEY` própria do proxy.
O container usa um usuário sem privilégios e precisa conseguir ler o arquivo
de configuração. Use o ID em `model_info.id` e o SHA-256 da configuração no
perfil do worker. Inicie o proxy com
`docker compose --profile gemini-decisions up -d --build litellm-decisions`.

As configurações em `runtime/config/` selecionam os bots 65001, 65004 e 65003,
modo ativo, com o bot 65001 como explorador autônomo. O worker mantém o limite
de USD 50/mês da implementação. O aprendizado dos demais pilotos permanece
desativado; o explorador segue a política específica documentada em
`deployment/brain/README.md`. Sem heartbeat do worker, o motor nativo continua
responsável pelos bots.

## Build e dados

O Dockerfile compila `canary` e `bot_engine` juntos, com o baseline vcpkg fixado,
sem exigir credenciais de cache. Em um host novo, construa a base web com a
[receita pública do quickstart](../../docker/quickstart/myaac/Dockerfile) na raiz do repositório.
O SHA seleciona a revisão do MyAAC usada pelos patches de status e criação de Monk.

```bash
docker build -f docker/quickstart/myaac/Dockerfile \
  --build-arg MYAAC_REF=309bf4886a9e85a9ca17b4a6544adc51ccb5877c \
  -t canary-myaac-base:309bf4886a9e docker
```

O build do serviço `web` usa essa tag e acrescenta o login cast e o plugin worldmap.
Para ensaiar outra base local, defina `CANARY_MYAAC_BASE_IMAGE` ao chamar o Compose.
O artwork opcional da visão geral do worldmap não é distribuído.

O executável `canary` identifica o inventário inicial e a `libbot_engine.so` aplica o kit. Mantenha o par da mesma compilação e ensaie o rollback sobre uma cópia do banco. Ao reativar bots, a versão anterior pode substituir a mochila salva, descartar o loot e repor cargas já gastas.

`patch-myaac-status.php` aceita a porta numérica retornada pelo MyAAC; o código
original testava índices de string e recaía em 7171, exibindo offline mesmo com
7173 configurada. O World Map usa URLs relativas à origem para funcionar tanto
em `127.0.0.1` quanto em `localhost`. O smoke test verifica o banner online e a
origem do endpoint de posições nas duas formas de acesso.

O Compose WSL habilita a criação de Monk no site com `CANARY_ENABLE_MONK_CREATION=1`.
O site lê as vocações do mesmo XML do jogo e acrescenta `9=Monk Sample` à
configuração de personagens quando o Monk ainda não tem um modelo configurado.
O modelo padrão nasce no nível 8 no templo de Dawnport. A escolha de cidade das
outras vocações continua seguindo `core.character_towns`. Em um rollback da
imagem web, recupere o valor anterior de `core.character_samples` no MyAAC
antes de iniciar a imagem antiga.

```bash
cd /home/daniel/canary-bots-wsl
python3 deployment/wsl/setup.py
cd deployment/wsl
docker compose build game web
docker compose --profile ai build brain
```

`setup.py` preserva o `.env` e as configurações existentes. Os seeds são aplicados
pelo MariaDB apenas quando seu volume está vazio. Os volumes antigos `otbr_*`
não são utilizados. O volume `canary-bots-wsl_database` da primeira tentativa
incompleta foi preservado; o banco operacional usa
`canary-bots-wsl_database-seeded`.

O host precisa ter OpenSSL. O primeiro `setup.py` gera uma chave RSA de 1024 bits
compatível com o bloco fixo do protocolo; execuções posteriores validam e
preservam `runtime/secrets/canary-rsa-key.pem`. Distribua somente
`runtime/config/canary-rsa-public.pem` e configure o OTClient com essa chave
pública antes do login. Se a chave privada for rotacionada, atualize todos os
clientes antes de voltar a expor as portas do jogo.

Em um volume novo, o arquivo gerado `098_runtime.sql` cria a coluna
`bot_state_persistence.saved_at` usada para restaurar tarefas das últimas 24 horas.
Em um volume existente, confira a coluna antes de iniciar o jogo atualizado.
Se a tabela antiga ainda não tiver a coluna, ensaie com uma cópia do banco,
faça o backup e aplique a [migração 24](../../database/bots/24_bot_state_persistence_saved_at.sql).
Ela mantém as tarefas existentes e a segunda execução conserva seus timestamps.
Para verificar o instalador e o upgrade no Linux ou WSL, com a imagem
MariaDB 11.4 fixada por digest em `tools/qa/integration.py`, execute `python3 tests/wsl_bootstrap_test.py`
na raiz do repositório. O teste usa um container descartável com dados em memória.

### Zonas de perigo aprendidas

O instalador cria `bot_hunt_danger` pelo esquema 00. Reiniciar um volume antigo
não executa os arquivos de inicialização novamente. Confira a tabela antes da
atualização e ensaie o procedimento com uma cópia restaurada no piloto.

1. Com o jogo parado após o salvamento e o backup verificado, aplique somente a
   [migração 25](../../database/bots/25_bot_hunt_danger.sql) no banco selecionado.
   Compare `SHOW CREATE TABLE bot_hunt_danger` com a definição da migração.
   Ela cria a tabela ausente e conserva tabelas existentes.
2. Caso existam zonas salvas fora do banco, revise o último registro cumulativo
   de cada centro. Na raiz do repositório, execute
   `python3 deployment/wsl/danger_recovery.py arquivo.json > restaurar.sql`.
   O arquivo privado contém uma lista `latest` com os campos inteiros da tabela
   exceto `expires_at`. O gerador ignora `raw` para evitar duplicar eventos.
   Confira o SQL antes de aplicá-lo com o jogo parado.
3. Confira a contagem, os centros, o andar, o risco e o horário de cada evento.
   O SQL ignora datas futuras, zonas vencidas, centros existentes e áreas ativas
   próximas. Em caso de sobreposição, reconcilie o histórico antes de continuar.
   O vencimento ocorre sete dias após o último evento. Reaplicar o mesmo arquivo
   deve inserir zero linhas.
4. Suba o binário e a biblioteca compilados juntos. Compare `[DANGER] load` no
   log com as zonas ativas no banco. Confira o salvamento, reinicie o piloto
   e repita a comparação. Em caso de retorno à imagem anterior, preserve a tabela
   e o arquivo privado. A versão anterior pode ignorar as zonas ao iniciar.

Durante a validação de status, use a [sonda do piloto](QA_STATUS.md) para
registrar cada tentativa e as falhas de leitura. Execute o smoke e cada rodada
separadamente. Preserve também as rodadas com perdas.

### Salvamento ao parar o serviço

Na parada planejada, mantenha o banco ativo enquanto o jogo salva. Com os
mesmos arquivos e overrides ativos, envie SIGTERM por
docker compose kill -s SIGTERM game e acompanhe com
timeout 210s docker compose wait game. Após a saída 0 e o log Server saved,
pare os demais serviços.

Quando ocorrer SHUTDOWN_SAVE_FAILED ou a espera expirar, preserve o mesmo
processo e o banco. Reconcilie qualquer commit incerto pela conexão
administrativa e envie outro SIGTERM quando o banco estiver disponível.
Configure supervisores externos para preservar o processo em recuperação.
Os comandos stop e down podem escalar para SIGKILL e só entram na parada
normal depois da saída do jogo.

As edições de rotas feitas dentro do jogo são preservadas no volume
`authored-data`. Uma atualização dos CSVs da imagem não substitui automaticamente
esse volume: compare e sincronize as alterações antes de atualizar seus dados.

## Monitorar o explorador

O painel de supervisão está em **http://127.0.0.1:8091/**. Ele permite conversar
com Grizzle, guardar orientações para as próximas decisões, evitar rotas por
30 minutos, pausar, retomar e recuperar uma tarefa sem reiniciar o jogo.
No modo **Conversar**, a mensagem não altera o objetivo. **Orientar e agir**
permite ações atualmente oferecidas pelo servidor. O histórico distingue um
pedido de uma ação aceita ou concluída. A proteção automática espera cinco
minutos sem progresso e respeita combate, HP e limites de repetição.
Orientações e restrições persistem no volume `brain-state`; não são treinamento
dos pesos do modelo. Veja os limites e a interface em `deployment/brain/README.md`.

Com o Docker disponível no Windows ou WSL, execute:

```bash
python deployment/wsl/monitor-bot.py --seconds 300 --interval 30
```

O monitor registra posição, andar, objetivo, script e waypoint da IA, abates,
vida, suprimentos e XP real em `deployment/wsl/runtime/monitor-grizzle.jsonl`.
Uma execução sem `--seconds` coleta uma amostra e compara com o histórico.
`--require-floor 8` termina com falha se nenhuma amostra alcançar esse andar.
`--require-xp-increase` exige aumento real de XP durante a janela, e
`--require-level-increase` exige uma subida de nível; use uma janela que inclua
combate para essas verificações.
Suspeita de travamento exige cinco minutos sem movimento, avanço ou novos
abates durante uma tarefa que deveria progredir. Combate parado e espera
precisam ser avaliados junto com o objetivo.

Todos os bots nativos recebem XP real e sobem de nível pelo mesmo fluxo dos
jogadores, incluindo os aumentos normais de atributos, mesmo sem o brain ativo.
Nível e experiência são carregados e salvos pelos registros normais do personagem.
Os checkpoints preservam o progresso durante hibernação e reconexão; gravações
pendentes ou com falha retêm o Player para reutilização e nova tentativa de save.
A simulação de hibernação não fabrica XP. O Grizzle começou no nível 8 com 4.200 XP.
O cast e o monitor mostram o objetivo e waypoint da IA para evitar confusão com
o estado ambiente anterior `City Walk`.

### Conferir salvamentos periódicos dos bots

O rodízio verifica os bots online por GUID a cada 250 ms. A cada rodada ele
escolhe no máximo um personagem elegível com alterações ou sem gravação
confirmada. O intervalo mínimo por personagem é de 30 segundos. Com 100 bots
elegíveis ao mesmo tempo, uma volta sem atrasos ocupa 25 segundos. Fila SQL
cheia, falha no banco, troca de itens e uma transação financeira em aberto
podem prolongar a espera. O salvamento global e o de encerramento continuam
independentes.

Para conferir o resultado, consulte os registros com
`docker logs --timestamps --tail 1500 canary-bots-wsl-game-1`.
A linha `[ProgressSave]` confirma uma gravação completa. Nos salvamentos do
rodízio há também uma linha `[BotCheckpoint]` com o mesmo GUID, nível e XP,
`source=periodic` e `elapsed_ms` desde a seleção até a confirmação. Esse
tempo exclui a espera pela vez no rodízio. Uma interrupção pode perder o
progresso posterior à última confirmação. Compare a próxima gravação com o
valor anterior no banco e com o XP observado pelo Brain.

## Validação desta implantação

Os três serviços `database`, `game` e `web` ficaram saudáveis. Após uma parada
normal (código 0), os 997 estados foram salvos e restaurados; as 794 casas dos
bots foram mantidas. O teste HTTP de cast retornou 997 personagens e o protocolo
nativo de status anunciou 15.0 com 997 jogadores. O novo boot não apresentou
erros de SQL nem tabelas ausentes. Há mensagens herdadas de callbacks de NPC
quando um bot fica indisponível; esse teste não é uma validação completa de
gameplay pelo cliente.

A imagem do worker passou em 34 testes Python e na checagem de tipos. O lint
encontrou 10 problemas de ordenação de imports nos testes/ferramentas já existentes.
Após autorização, a credencial foi instalada no arquivo protegido do WSL e o
perfil `ai` foi iniciado. O servidor confirmou `mode=active` e
`worker_alive=true` para os pilotos 65001, 65004 e 65003. O explorador 65001
publicou observações recentes; chamadas reais de Responses e Decisions foram
concluídas sem erros e contabilizadas no ledger persistente, mantendo o teto
de USD 50/mês. Os outros dois pilotos recebem objetivos de IA quando integram
uma party humana.

Na atualização para a `main` `7a61f9540`, o explorador deixou de aceitar uma
continuação vazia como trabalho quando há ações úteis disponíveis. O caso real
ficava em `TRAVEL_TO`, waypoint 102, sem movimento ou objetivo de IA. Após a
atualização, o servidor aceitou `resupply` e o Grizzle avançou de
`(32937,32096,6)` para `(32962,32076,6)` na janela de 25 segundos. Os testes de
Lua/LuaJIT, a publicação do mapa e o login cast também passaram. As imagens de
jogo e worker carregam o label OCI com a revisão completa implantada.

Na correção local seguinte, a IA passou a usar o planejador de portais quando
o próximo waypoint está em outro andar. Portais de caminhada são reconhecidos
pelo seguidor antes desse desvio, para que uma descida bem-sucedida não provoque
uma tentativa de voltar ao andar anterior. A progressão foi liberada para o
explorador autônomo pelo fluxo normal de XP e avanço de atributos do Player.
O cast também mostra o objetivo e waypoint do brain, nível e XP reais.

A validação usou o mapa e combate reais: XP de 4.200 para 4.581, entrada no andar
8 a partir do 7 e avanço de waypoints. O XP de 4.341 foi mantido durante a
recarga da biblioteca. Essa recarga reposicionou o personagem em Carlin; a
posição anterior em Venore foi restaurada antes da validação de caminhada,
sem colocar o personagem no destino subterrâneo. A imagem de jogo recebeu a
mesma biblioteca recarregada, preservando a correção no próximo reinício. Os
34 testes do worker, a checagem de tipos e o smoke de web/mapa/cast passaram.
O monitor do servidor verifica a navegação nativa; os testes Python do worker
não substituem essa validação com o mapa carregado.

Na correção seguinte, objetivos do brain passaram a usar o detector nativo de
caminhada bloqueada antes de esperar pela fila de passos. Uma fila parada agora
provoca recálculo do caminho; a chegada encerra a retirada sem iniciar outra
caminhada. Os campos `walk_queue`, `pending_walk_pause`, `floor_change` e `home`
do comando `brain status` permitem distinguir fila bloqueada de pausa normal.

O salvamento também passou a ignorar intervalos de login ausentes ou futuros.
Bots sem login convencional tinham `lastLoginSaved=0`, somando segundos desde
1970 ao contador de tempo online; o estouro do `INT` impedia salvar o restante
do personagem, incluindo XP e nível. A migração 63 amplia `players.onlinetime`
para `BIGINT UNSIGNED`, preservando os valores existentes. O schema inicial e
o complemento WSL usam o mesmo tipo. A imagem foi recompilada com a correção.
Uma parada normal e o novo boot preservaram o Grizzle no nível 9 com 8.825 XP;
uma gravação posterior salvou 8.944 XP sem alterar o contador legado de tempo.

As regressões de caminhada e duração de login podem ser executadas com:

```bash
python3 tools/bot_brain/test_movement.py
g++ -std=c++20 -Isrc tools/bot_brain/test_online_time.cpp -o /tmp/test_online_time
/tmp/test_online_time
```

### Checkpoints concorrentes e deadlocks

Uma disputa entre os intervalos de chaves de `player_items` pode fazer o
InnoDB reverter uma transação inteira com erro 1213. O checkpoint repete a
transação desde o início, usando o mesmo snapshot imutável, em até cinco
tentativas com espera curta no worker SQL. A transação não é reiniciada em
erros de conexão, SQL inválido ou COMMIT sem confirmação; o tratamento de
reconexão da camada `Database` mantém sua política existente. Se o limite for
atingido, o save continua pendente; isso não garante durabilidade em uma
parada com banco indisponível.

O contexto inclui a identidade da conexão e um contador de recuperações da
thread. Se houver falha de transporte ou troca de conexão durante a tentativa,
um 1213 posterior não autoriza reiniciar o snapshot. As regressões usam o
classificador real de erros e cobrem falha mista na mesma instrução, em uma
instrução anterior e reconexão transparente.

O CTest `checkpoint_deadlock_retry` cobre rollback parcial, limite de tentativas
e retenção da pendência. O ensaio com quatro conexões reais exige Docker e uma
imagem local com compilador e dependências de build:

```bash
BOT_TEST_BUILD_IMAGE=<imagem-local-de-build> \
  python3 tools/bot_brain/test_checkpoint_deadlock_db.py
```

Esse ensaio usa o MariaDB 11.4 já presente localmente, fixado pelo ID, com rede
interna e banco em tmpfs próprios. Verifica vinte checkpoints e deadlocks
provocados, incluindo XP e inventário; remove seus containers e rede no fim.
`BOT_TEST_EVIDENCE=<diretorio>` preserva os logs do banco descartável.

### Pulso do Brain e progresso entre salvamentos

O ciclo do worker emite `Brain worker loop active` ao iniciar e a cada 30 segundos, sem dados de jogadores ou de provedores. O coletor exige um pulso com no máximo 90 segundos. Ausência de logs, pulso vencido e erros continuam acionando alertas. O pulso mostra que o ciclo avançou. A observação do Grizzle e as consultas do banco continuam independentes.

O Eve mostra o progresso pendente mesmo quando o estado geral está verde. A diferença positiva só deixa de gerar AMBER se a observação estiver vigente e o último recibo `ProgressSave` do Grizzle tiver até 45 segundos e coincidir com o nível e XP do banco. A janela soma a espera mínima de 30 segundos da fila e 15 de tolerância de coleta. O recibo e o pulso precisam pertencer à execução atual de cada serviço. A observação deve ser do mesmo instante ou posterior ao recibo. Sem essa confirmação, confira a próxima gravação. Nível ou XP abaixo do banco gera RED mesmo se o outro campo aumentou. Verifique a ordem das leituras e os eventos do jogo antes de concluir que houve perda.

### Alertas durante um piloto

O relatório de produção confere o nome do contêiner, o serviço Compose e os rótulos
`canary.qa.pilot` e `canary.qa.role` antes de excluir uma instância temporária do
piloto. O encerramento esperado do jogo de teste deixa de gerar RED no Eve.
Instâncias com identificação incompleta continuam na avaliação. Verifique o piloto
pelos recibos do ensaio e por `release_pilot.py --root "$LAB" ids`.
