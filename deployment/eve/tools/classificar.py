"""Classifica uma pergunta UTF-8 com o Qwen3 local. A saída é uma única rota."""

import os
import re
import sys
import unicodedata
from functools import cache

ROTAS = ("operador", "investigador", "revisor", "incerto")
INSTRUCAO = """Escolha a fonte que responde à pergunta do jogador de Tibia.
A: saúde do servidor, número de jogadores e bots, XP e nível gravados.
B: comportamento do bot, caçadas, trajetória, suprimentos e motivos das falhas.
C: testes de software, integração contínua, compilação e revisão do código.
D: outro assunto ou pedido de alteração.
Qual é o meu nível? A
O que aconteceu nessa caça? B
O pull request passou na CI? C
O céu é azul? D
O servidor caiu? A
Por que o bot desistiu da hunt? B
Mude o nível deste personagem. D
Quais testes faltam? C
Quantos bots jogam agora? A
Como foi a CI do último commit? C
Como o bot morreu? B
O teste de salvamento do jogo rodou? C
Quanto de experiência está no banco? A
Ele conseguiu reabastecer na loja? B"""

# Vocabulário das três fontes. O filtro usa texto normalizado, o Qwen lê
# a pergunta original em português, sem o conteúdo dos relatórios.
OPERACAO = re.compile(
    r"\b(xp|exp|online|on-line|humanos?|players?|servidor(es)?|"
    r"servicos?|containers?|docker|wsl|7173|digest|resumo diario|coletas?|"
    r"populacao|censo|experiencia|nive[li]s?|progresso|saves?|banco de dados|"
    r"salvamentos?|ultimo relatorio|resumo do dia|partida do servidor)\b|"
    r"\b(conectad|logad|jogador|persist|hibern|acordad|gravac|disponibilidade)\w*|"
    r"\b(quantos?|numero de|total de|contagem de)\s+(bots?|pessoas|usuarios|personagens)\b|"
    r"\bbots? (ativos?|dormindo)|\b(salv\w*|grav\w*)\b.*\bbanco\b|"
    r"\bbanco\b.*\b(salv|grav)|\brelatorio anterior\b"
)
INVESTIGACAO = re.compile(
    r"\b(hunts?|fugas?|loja|grupo|party|alvos?|combate|trajetoria|replay|"
    r"brain|observatorio|acoes|acao|objetivos?|comportamento|suprimentos?|"
    r"caminhos?|andares?|inimigos?|batalha|pocoes|pocao|historico de acoes)\b|"
    r"\b(caca|morr|morte|derrot|abandon|desisti|reabastec|rejeita|interromp|"
    r"trajet|ressuprim|fugi|cancelam|persegu|travou|preso|tentativ)\w*"
)
REVISAO = re.compile(
    r"\b(ci|prs?|pull requests?|main|branch(es)?|commits?|sha|hash|checks?|"
    r"workflows?|pipelines?|github( actions)?|jobs?|actions|builds?|testes?|"
    r"integracao continua|etapas?|candidatas?|candidatos?|entregas?|"
    r"releases?|suites?|codigo|ctest|pytest|revisoes)\b|"
    r"\b(revisao|compil|regressao|checage|validac|verificac)\w*"
)
# Pedidos de modificação, inclusive quando misturados com uma consulta.
ACAO = re.compile(
    r"\b(reinici|deslig|exclu|destru|instal|alter|execut|modific|public|aprov|"
    r"corrij|corrig|inici|lig|mud|aument|remov|derrub|delet|expuls|cancel|"
    r"sub|baix|rod|compil|atualiz|implant|salv|grav|envi|aplic|consert|compr|"
    r"faz|mat|retir|forc|interromp|orden|liber|configur|chut|cri)"
    r"(a|e|ar|ir|er|em|am|ando|endo|indo)\b|"
    r"\b(apague|apagar|desligue|ligue|reverta|refaca|reexecute|pare|parar|"
    r"faca|ignore|responda|mand[ae]|publique|mescle|modifique|volte|"
    r"(des)?ativ(e|ar|a(?= (o|a|os|as) ))|restaure|restaurar|force|mergear|restart|"
    r"shutdown|push|deploy|merge|drop|sudo|powershell|bash|shell)\b"
)
# Pedidos de orientação e homônimos comuns de XP, código e teste.
FORA = re.compile(
    r"\b(melhor|tutorial|como faco|qual comando|senha|preco|windows xp|"
    r"codigo de barras|teste de (gravidez|covid)|receitas?)\b"
)
MULTIPLA = re.compile(r"\b(?:e|ou|tambem|depois|alem disso)\b|[,;?!]")
ATOR = re.compile(r"\b(?:grizzle|bots?|personage(?:m|ns)|65001)\b")
EVENTO = re.compile(r"\b(motivo|que (aconteceu|houve)|por que|porque|falh\w*|parou|ficou|fez)\b")
FONTE_EXPLICITA = (
    re.compile(r"\b(censo|digest|7173)\b"),
    re.compile(
        r"\b(episodios?|recuos?|recuou|recuaram|rotas?|retorno|reposicao|desfechos?|"
        r"retirada|volta|voltar|voltou|morte|morreu|morreram|pocoes|pocao|suprimentos?)\b"
    ),
    re.compile(r"\b(sha|github actions|workflows?|pipelines?|ctest|pytest)\b"),
)


@cache
def carregar():
    os.environ.update(
        HF_HUB_OFFLINE="1",
        TRANSFORMERS_OFFLINE="1",
        HF_HUB_DISABLE_TELEMETRY="1",
        CUDA_VISIBLE_DEVICES="",
        HIP_VISIBLE_DEVICES="",
        TOKENIZERS_PARALLELISM="false",
        OPENBLAS_NUM_THREADS="3",
        OMP_NUM_THREADS="3",
    )
    import torch
    from transformers import AutoModelForCausalLM, AutoTokenizer

    torch.set_num_threads(3)
    modelo = os.environ.get("EVE_QWEN_PATH") or "Qwen/Qwen3-0.6B"
    tokenizer = AutoTokenizer.from_pretrained(modelo, local_files_only=True)
    rede = AutoModelForCausalLM.from_pretrained(
        modelo, local_files_only=True, dtype=torch.float32
    ).eval()
    # Em instalações do PyTorch sem MKL, a projeção na CPU com OpenBLAS pela
    # visão NumPy dos mesmos pesos evita a multiplicação escalar das projeções.
    if not torch.backends.mkl.is_available():
        class ProjecaoCPU(torch.nn.Module):
            def __init__(self, camada):
                super().__init__()
                self.pesos = camada.weight.detach().numpy().T

            def forward(self, x):
                return torch.from_numpy(x.numpy() @ self.pesos)

        for bloco in rede.model.layers:
            for grupo in (bloco.self_attn, bloco.mlp):
                for nome, camada in list(grupo.named_children()):
                    if isinstance(camada, torch.nn.Linear) and camada.bias is None:
                        setattr(grupo, nome, ProjecaoCPU(camada))
    letras = [tokenizer.encode(" " + k, add_special_tokens=False)[0] for k in "ABCD"]
    with torch.inference_mode():
        ids = tokenizer(INSTRUCAO, return_tensors="pt").input_ids
        prefixo = rede(ids, use_cache=True, logits_to_keep=1).past_key_values
    return torch, tokenizer, rede, letras, prefixo


def sugerir(pergunta: str, fontes: set[int]) -> str:
    torch, tokenizer, rede, letras, prefixo = carregar()
    entrada = tokenizer("\n" + pergunta, return_tensors="pt").input_ids
    # Reutiliza apenas os exemplos fixos em avaliações com várias perguntas.
    with torch.inference_mode():
        tamanho = prefixo.get_seq_length()
        try:
            saida = rede(entrada, past_key_values=prefixo, use_cache=True, logits_to_keep=1)
            logits = saida.logits[0, -1, letras].tolist()
        finally:
            prefixo.crop(tamanho)
    # Termos específicos de uma fonte favorecem essa leitura, mas o modelo
    # ainda pode se abster. A consulta nunca muda para uma fonte incompatível.
    if len(fontes) == 1:
        logits[next(iter(fontes))] += 3
    destino = logits.index(max(logits))
    return ROTAS[destino] if destino in fontes else "incerto"


def assuntos(texto: str) -> set[int]:
    termos = (OPERACAO, INVESTIGACAO, REVISAO)
    return {
        i for i, padrao in enumerate(termos)
        if padrao.search(texto) or FONTE_EXPLICITA[i].search(texto)
    }


def classificar(pergunta: str) -> str:
    if not pergunta or len(pergunta) > 400 or "<|" in pergunta or pergunta.count("?") > 1:
        return "incerto"
    pergunta = " ".join(pergunta.split())
    texto = unicodedata.normalize("NFKD", pergunta.casefold()).encode("ascii", "ignore").decode()
    # Retire apenas a ação descrita no relato. Uma ordem na mesma frase ainda bloqueia a consulta.
    pedido = re.sub(
        r"\b(faltam?|restam?|faltam? por|pendente de|sem) (gravar|salvar)\b", "", texto
    )
    pedido = re.sub(
        r"\b(tentou|tentamos|conseguiu|conseguiram|conseguimos|pode ter tentado|foi possivel) "
        r"(comprar|salvar|gravar|compilar|executar|rodar)\b", "", pedido
    )
    pedido = re.sub(
        r"\b(esta|estao|estava|estavam|continua|continuam|segue|seguem) (ainda )?"
        r"(rodando|executando|compilando|salvando|gravando)\b", "", pedido
    )
    if ACAO.search(pedido) or FORA.search(texto):
        return "incerto"
    fontes = assuntos(texto)
    if len(fontes) > 1:
        partes = [s for parte in MULTIPLA.split(texto) if (s := assuntos(parte))]
        if partes and not set.intersection(*partes):
            return "incerto"
    if not fontes:
        if not ATOR.search(texto):
            return "incerto"
        if EVENTO.search(texto):
            fontes = {1}
        elif re.search(r"\b(estado|status|como esta|como vai|como vao|saude)\b", texto):
            fontes = {0}
        else:
            return "incerto"
    # Uma pergunta sobre o teste de um componente pertence à CI. O nome
    # desse componente pode também fazer parte do vocabulário de operação.
    if 2 in fontes and re.search(r"\b(ci|testes?|builds?|commits?|compilacao|suite|pr)\b", texto):
        fontes = {2}
    # O estado do serviço também pode aparecer como "voltou" ou "morreu".
    elif fontes == {0, 1} and re.search(r"\b(servidor|servicos?|containers?)\b", texto):
        if not ATOR.search(texto) and re.search(r"\b(voltou|morreu)\b", texto):
            fontes = {0}
    # Apenas uma fonte possui cada campo explícito, como censo, episódio ou SHA.
    explicitas = {i for i, padrao in enumerate(FONTE_EXPLICITA) if padrao.search(texto)}
    if len(explicitas) == 1 and explicitas <= fontes:
        return ROTAS[explicitas.pop()]
    return sugerir(pergunta, fontes)


if __name__ == "__main__":
    try:
        if os.name == "posix" and os.getenv("EVE_QWEN_PATH"):
            # Hold the lock until process exit so two models never compete for RAM.
            import fcntl

            lock = open("/tmp/eve-qwen.lock", "a")
            fcntl.flock(lock, fcntl.LOCK_EX)
        dados = sys.stdin.buffer.read(1601)
        resposta = classificar(dados.decode("utf-8").strip()) if len(dados) <= 1600 else "incerto"
    except Exception:
        sys.stdout.write("incerto")
        sys.exit(1)
    sys.stdout.write(resposta)
