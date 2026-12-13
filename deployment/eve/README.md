# Eve para o Canary

O serviço local atende consultas em português. O Operador compara o progresso ao vivo com o último valor gravado e resume o S1. O Investigador explica até 40 episódios recentes do bot 65001. O Revisor confere a execução do workflow `CI` para a revisão da `main` de cada repositório. A aprovação do workflow separado [Eve Tibia](../../.github/workflows/eve.yml) deve ser conferida no GitHub.

O SDK Eve coordena os especialistas. As respostas usam regras e dados validados. Qwen3-0.6B é um classificador local para perguntas livres. Ele só recebe a pergunta. Comandos explícitos como `equipe agora` dispensam inferência.

## Consultas no servidor

```bash
eve() { docker exec canary-bots-wsl-eve-1 node tools/consultar.mjs "$@"; }
eve equipe exemplo
eve equipe agora
eve investigador agora
eve '? agora O banco salvou o progresso do Grizzle?'
eve revisor agora
```

`exemplo` indica simulação. `agora` lê os arquivos montados. Uma fonte ausente ou vencida produz um parecer inconclusivo. Os horários dos registros incluem o fuso. Uma diferença de XP entre jogo e banco mede o progresso pendente naquela leitura. Para confirmar um recuo, compare observações anteriores e posteriores com recibos de gravação.

## Fronteira de leitura

O [coletor no host](../wsl/eve-export.py) consulta o S1 de 45 minutos, a trajetória do Observatório e a API do GitHub. A cada 30 segundos ele substitui arquivos JSON filtrados de forma atômica. Para CI, tenta o programa indicado em `CANARY_EVE_GH` ou o GitHub CLI do Windows com cache de 5 minutos. A alternativa pública usa 15 minutos. Uma falha remove o arquivo daquela fonte. O serviço verifica a data de origem e admite até 180 segundos para S1 e trajetória, 60 para o XP ao vivo, 120 para o censo e 18 minutos para CI. Confira o horário e a revisão antes de tomar decisões.

O [Compose](../wsl/eve.compose.yaml) executa Eve como usuário sem privilégios, sem porta publicada e sem rede externa, banco, socket Docker ou comandos de bot. Modelo e dados entram como volumes somente leitura. O volume privado `eve-state` guarda o histórico técnico do SDK, que pode conter perguntas e respostas. Restrinja o acesso administrativo ao host e aos volumes. Evite incluir informações pessoais nas perguntas. O S1 sinaliza em amarelo uma falha isolada do Eve.

## Validação local

Use Node 24, Python 3.12 e Docker em Linux. A partir de `deployment/eve` execute

```bash
npm ci --ignore-scripts --no-audit --no-fund
npm test
python3 -B -m unittest discover -s ../wsl -p test_eve_export.py
python3 -B -m unittest discover -s tests -p test_coletor.py
```

A CI usa dados sintéticos, valida o Compose, constrói a imagem e exercita os três especialistas e a falta de fontes. Para a bateria de linguagem em uma máquina com os pacotes do [Dockerfile](Dockerfile) e o modelo local, exporte `EVE_QWEN_PATH` apontando para o snapshot e rode `python3 -B -m unittest tests.test_classificar tests.test_parafrases` e `npm run test:qwen`. Não publique amostras do servidor, pesos ou recibos no repositório.

## Piloto e implantação no WSL

Use uma cópia limpa da `main` remota integrada em `~/.local/share/canary-eve/releases/<SHA completo>`. Inclua `deployment/eve`, `deployment/wsl` e `deployment/brain/src`. No host, o usuário precisa ter acesso ao Docker, systemd de usuário e aos endpoints de operação. Prepare o snapshot local completo de `Qwen/Qwen3-0.6B` na revisão abaixo, legível pelo UID 1000. Os pesos ficam fora da imagem.

Na raiz dessa cópia, confira a revisão e valide a imagem antes da primeira ativação.

```bash
set -eu
base="$HOME/.local/share/canary-eve"
state="$HOME/.local/state/canary-eve"
sha=$(git rev-parse HEAD)
test "$sha" = "$(git ls-remote origin refs/heads/main | cut -f1)"
test -z "$(git status --porcelain)"
export CANARY_EVE_IMAGE="canary-bots-wsl-eve:$sha"
export CANARY_EVE_MODEL="$base/models/c1899de289a04d12100db370d81485cdf75e47ca"
export CANARY_EVE_FEED="$state/feed"
test -s "$CANARY_EVE_MODEL/model.safetensors"
docker build --build-arg REVISION="$sha" -t "$CANARY_EVE_IMAGE" deployment/eve
bash deployment/eve/tools/smoke.sh "$CANARY_EVE_IMAGE"
docker compose -f deployment/wsl/eve.compose.yaml config -q
```

Para uma primeira instalação, use o mesmo terminal. Preserve instalações existentes. Em uma atualização guarde a revisão e o arquivo de ambiente anteriores, valide a nova versão e só então troque o link e a imagem.

```bash
umask 077
install -d -m 700 "$state"
ln -sT "$PWD" "$base/current"
printf '%s\n' "CANARY_EVE_IMAGE=$CANARY_EVE_IMAGE" "CANARY_EVE_FEED=$CANARY_EVE_FEED" \
  "CANARY_EVE_MODEL=$CANARY_EVE_MODEL" > "$state/compose.env"
mkdir -p "$HOME/.config/systemd/user"
install -m 644 deployment/wsl/canary-eve-export.{service,timer} "$HOME/.config/systemd/user/"
systemctl --user daemon-reload
systemctl --user start canary-eve-export.service
systemctl --user enable --now canary-eve-export.timer
docker compose --env-file "$state/compose.env" -p canary-bots-wsl \
  -f "$base/current/deployment/wsl/eve.compose.yaml" up -d --no-deps --wait eve
docker inspect -f '{{.State.Health.Status}} {{index .Config.Labels "org.opencontainers.image.revision"}}' canary-bots-wsl-eve-1
docker exec canary-bots-wsl-eve-1 node tools/consultar.mjs equipe agora
```

A unidade expõe resultado parcial com código 1 e falha de diretório com código 2. Verifique o timer após dois ciclos, a atualização das quatro fontes, a revisão da imagem e os horários de início dos demais serviços. O timer depende do gerenciador de usuário ativo no WSL.

## Reversão

Desative apenas o timer com `systemctl --user disable --now canary-eve-export.timer` e pare somente `eve` com `docker compose --env-file "$state/compose.env" -p canary-bots-wsl -f "$base/current/deployment/wsl/eve.compose.yaml" stop eve`. Preserve os volumes. Para voltar à versão anterior, restaure o link, as duas units e o arquivo de ambiente, recarregue o systemd e repita a ativação em um terminal sem variáveis da versão nova. O projeto Compose é compartilhado com o jogo. Evite `down` e `--remove-orphans`.
