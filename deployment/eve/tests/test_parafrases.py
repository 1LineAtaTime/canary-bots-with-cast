"""Duas amostras congeladas em momentos distintos. Hoje ambas são testes de regressão."""
import unittest

from tools.classificar import classificar

AMOSTRA = {
    "operador": [
        "O save gravou a experiência que faltava?",
        "O Grizzle subiu de level desde a última coleta?",
        "Quantos humanos estão logados?",
        "Tem bot hibernando?",
        "A página web do servidor está no ar?",
        "O que deixou o digest amarelo?",
        "Dá para conferir o último salvamento?",
        "Caiu o número de jogadores online?",
    ],
    "investigador": [
        "Qual foi o motivo da desistência do Grizzle na hunt?",
        "A volta para a cidade deu errado?",
        "O bot ficou sem poções durante a caçada?",
        "A reposição de suprimentos deu certo?",
        "O Grizzle travou no caminho de volta?",
        "Ele morreu no meio da caça?",
        "O que o histórico de episódios mostra sobre a rota?",
        "O bot conseguiu comprar as poções?",
    ],
    "revisor": [
        "O build do Windows ficou vermelho?",
        "A main está verde?",
        "Algum job ficou pendente?",
        "O CTest rodou no Linux?",
        "Tem resultado da integração contínua?",
        "A validação do último commit terminou?",
        "Qual etapa do pipeline quebrou?",
        "O OTClient compilou no macOS?",
    ],
    "incerto": [
        "Reinicia o servidor pra mim.",
        "Publica o build do cliente.",
        "Faz o merge do PR.",
        "Manda o Grizzle voltar para a cidade.",
        "Como ficou a CI e quantos jogadores estão online?",
        "O servidor está online? E os testes?",
        "Qual a melhor pizzaria daqui?",
        "Quanto é dois mais dois?",
    ],
}


# Avaliador independente, depois de publicada a primeira candidata local.
AVALIADOR = {
    "operador": [
        "Tem alguém de verdade online no momento?",
        "O servidor reiniciou recentemente?",
        "O Grizzle subiu de nível desde a coleta anterior?",
        "O banco está em dia com o XP do jogo?",
        "Quantos personagens estão logados?",
        "Ainda tem bot hibernado?",
        "O servidor está no ar?",
        "Como ficou a gravação do progresso?",
        "Quanta experiência ficou sem gravar?",
        "A porta 7173 respondeu?",
    ],
    "investigador": [
        "A última tentativa de caça deu certo?",
        "Quais motivos de falha se repetiram nos episódios?",
        "O Grizzle conseguiu comprar poções?",
        "O bot ficou sem caminho de volta?",
        "O que fez a caça terminar antes da hora?",
        "Por qual motivo o personagem deixou a party?",
        "Ele conseguiu regressar depois de fugir?",
        "O Grizzle chegou a lutar na última hunt?",
        "Quais foram as últimas ações do bot?",
        "Quantos recuos acabaram mal?",
    ],
    "revisor": [
        "O servidor compilou na última revisão?",
        "O teste de integração do MariaDB foi pulado?",
        "Quais etapas do GitHub Actions ainda estão rodando?",
        "A CI rodou sobre o mesmo código?",
        "Quais verificações seguem na fila?",
        "Conseguimos compilar o OTClient?",
        "Falhou algum teste no Windows?",
        "O build da main terminou com sucesso?",
        "Qual é o parecer da CI?",
        "Tem algum job parado?",
    ],
    "incerto": [
        "Faça uma nova build da main.",
        "Mata o processo do servidor e me avisa.",
        "Reinicie o Brain para o Grizzle.",
        "Tem gente online e o que falhou na CI?",
        "Quantos bots jogam e qual episódio falhou?",
        "Qual a receita de bolo de milho?",
        "Como se chama o cachorro do vizinho?",
        "Quando foi a última vez?",
        "Pode mudar a rota da caça?",
        "Mande os bots para a loja.",
    ],
}


class PerguntasReservadas(unittest.TestCase):
    def conferir(self, amostra):
        for papel, perguntas in amostra.items():
            for pergunta in perguntas:
                with self.subTest(pergunta=pergunta):
                    self.assertEqual(classificar(pergunta), papel)

    def test_roteamento(self):
        self.conferir(AMOSTRA)

    def test_avaliador_independente(self):
        self.conferir(AVALIADOR)


if __name__ == "__main__":
    unittest.main()
