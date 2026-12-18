# Ensaio local de uma entrega Canary

O piloto reproduz jogo, site, Brain, Observatório e publicação de cópias em rede interna com um MariaDB próprio. Acesse a [validação de releases](../../../RELEASE_VALIDATION.md) no workspace antes de trocar os serviços. Execute no WSL, a partir do repositório da revisão candidata.

## Preparação

Use dois arquivos JSON privados com as chaves `game`, `web`, `brain`, `monitor`, `monitor-snapshot` e `database`. Cada valor é o ID local completo `sha256:...` de uma imagem verificada. Para reversão, obtenha os IDs com `docker inspect` dos contêineres em execução. Preserve a mesma imagem de banco nos dois conjuntos.

```bash
export LAB="$HOME/.local/state/canary-release-qa"
pilot() { python3 -B deployment/wsl/release_pilot.py --root "$LAB" "$@"; }
pilot prepare --images "$OLD_IMAGES" --baseline
pilot up-db
pilot ids
```

Restaure uma cópia saneada do dump em um banco vazio. Remova credenciais pessoais, filas pendentes, sessões, chaves e integrações do conjunto de teste. Use apenas o ID de `database` retornado por `pilot ids`, confira os rótulos `canary.qa.pilot` e `canary.qa.role` e a rede interna. Crie a conta descartável só nele. A raiz privada contém senhas aleatórias geradas para o laboratório. Preserve as permissões dos arquivos e o diretório em modo 0700.

## Ciclo

```bash
pilot up
pilot status
python3 deployment/wsl/smoke.py --pilot-ports 18080 17171 17172 17173
pilot stop
pilot prepare --images "$NEW_IMAGES"
pilot up
```

O jogo recebe o mapa copiado e as opções de teste. O Brain usa o provedor simulado. As portas 18080, 18091 e 18092 oferecem o site, a supervisão e o monitor. A ponte aceita somente o loopback e destinos fixos na rede privada. Os arquivos de configuração publicados ficam em `$LAB/monitor`. Durante a medição, alimente `population.log` com o último censo v2 do ID de jogo do piloto, em UTC, com leitura para o monitor. O coletor instalado no host acompanha o jogo real.

Espere a população estabilizar. Compare em janelas iguais o censo, os ciclos de sono, a retomada e a carga, identificando a origem de cada percentil. Valide dois perfis de tela, a gravação de demonstração, as fontes de gasto, a entrada 15.25, as duas modalidades de câmera e a persistência de uma transferência na conta descartável. Ao repetir `stop`, `prepare` e `up`, preserve o banco. Alterne candidata, reinício, reversão e reaplicação. Compare os IDs efetivos em cada passagem com `release_checks.verified_images`.

## Janela de troca

Use `python3 deployment/wsl/release_guard.py` para gerar localmente a imagem auxiliar. Passe o ID exato validado pelo ensaio em `RELEASE_GUARD_IMAGE`. O auxiliar se liga apenas ao espaço de rede do jogo identificado, sem montar o socket Docker. A regra expira se o operador for interrompido. Valide a tentativa de nova entrada, a continuidade de uma sessão e a reabertura no piloto.

Sob trava exclusiva, confira identidade, jogadores, espectadores, transações e progresso. Dentro de `release_guard.barrier`, exija `guard.assert_drained()`, registre o instante e espere um novo censo. Passe a `release_checks.quiet_world` o log com carimbos UTC, a contagem pública e a soma de espectadores de livestream. Confira o progresso do Grizzle e as conexões novamente imediatamente antes do SIGTERM. Mantenha o banco ativo, preserve o log e confira a saída e o progresso persistido com `release_checks.final_save`. Um erro exige diagnóstico antes de trocar imagens. Não restaure um dump antigo sobre progresso recente.

Ao encerrar, inclusive se houver erro, execute `pilot clean` e confira `docker ps -a` com o rótulo exato da execução. Os serviços externos, imagens, volumes e dados ficam preservados. Os logs privados de cada contêiner ficam em `$LAB/logs`. O piloto não publica em produção.

### Catálogo de cidades

A partir da sincronização transacional, confira no jogo do piloto a linha
`[TownSync] Committed and verified N towns` antes da abertura do servidor.
Compare `SELECT id, name, posx, posy, posz FROM towns ORDER BY id` com os
registros do mapa principal e dos mapas personalizados habilitados. Repita
após o reinício. A tabela anterior pode estar incompleta e a contagem sozinha
não detecta um templo incorreto. Uma imagem anterior à correção ainda pode
reescrever parte da tabela ao iniciar. Repita a conferência após a reversão.

O servidor exige uma tabela InnoDB e uma lista de cidades não vazia.
Uma falha de gravação ou divergência na leitura dentro da transação impede
a abertura do jogo. Antes de tentar novamente, verifique as linhas persistidas
e a causa registrada no log. Um erro de comunicação durante COMMIT pode
deixar o resultado incerto. O teste de integração
`DatabaseTransaction.TownSnapshotReplacesAllRowsOrPreservesThePreviousMap`
cobre a recusa por chave duplicada, a preservação da versão anterior e a
repetição do mesmo catálogo em MariaDB descartável.
