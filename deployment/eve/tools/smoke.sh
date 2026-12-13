#!/bin/bash
set -euo pipefail
image=${1:?Pass a local image}
args=()
if [[ -n ${CANARY_EVE_MODEL:-} ]]; then
  args+=(--mount "type=bind,src=$CANARY_EVE_MODEL,dst=/model,readonly" -e EVE_QWEN_PATH=/model)
fi
id=$(docker run --rm --init --network none --read-only --cap-drop ALL \
  --cpus 2 --memory 5g --pids-limit 180 \
  --label com.docker.compose.project=canary-bots-wsl \
  --security-opt no-new-privileges --tmpfs /tmp:size=128m,mode=1777 \
  --tmpfs /home/node:size=64m,uid=1000,gid=1000 \
  --tmpfs /app/.eve/.workflow-data:size=128m,uid=1000,gid=1000 \
  "${args[@]}" -d "$image")
cleanup() {
  docker logs --timestamps --tail 15 "$id" || true
  docker stop --time 10 "$id" >/dev/null || true
  for i in {1..20}; do
    if [[ -z $(docker ps -a -q --filter "id=$id") ]]; then return 0; fi
    sleep 0.5
  done
  return 1
}
trap cleanup EXIT
client() { docker exec "$id" node tools/consultar.mjs "$@"; }
for i in {1..30}; do
  if client --health 2>/dev/null; then break; fi
  sleep 1
done
client --health
report=$(client equipe exemplo)
for line in '500 XP a mais' 'rota indisponível' 'é de outra revisão'; do
  grep -Fq "$line" <<< "$report"
done
missing=$(client equipe agora)
for line in Operação Brain Canary OTClient; do
  grep -Fq "$line · Inconclusivo" <<< "$missing"
done
if [[ -n ${CANARY_EVE_MODEL:-} ]]; then
  result=$(client '? exemplo O banco salvou o progresso do Grizzle?')
  grep -Fq '500 XP a mais' <<< "$result"
fi
echo 'Eve ready. Simulations and missing sources verified.'
