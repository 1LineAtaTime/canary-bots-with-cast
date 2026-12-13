"""Contrato opcional entre a avaliação S1 do Canary e o Operador, com dados fictícios."""

import json
import os
import runpy
import subprocess
import sys
import unittest
from datetime import UTC, datetime
from pathlib import Path
from unittest.mock import patch


RAIZ = Path(__file__).resolve().parents[1]
COLETOR = RAIZ.parent / "wsl/ops-digest.py"
EXEMPLO = RAIZ / "exemplos/operador-atual.json"
NODE = """
import { readFileSync } from "node:fs";
import { analisarOperacao } from "./agent/lib/operador.ts";
const dados = JSON.parse(readFileSync(0, "utf8"));
console.log(JSON.stringify(dados.map((atual) => analisarOperacao(atual))));
"""


@unittest.skipUnless(COLETOR.is_file(), "Coletor S1 do Canary ausente")
class ContratoS1(unittest.TestCase):
    def test_aviso_preserva_veredito_servico_e_acao(self):
        # Apenas evaluate() transforma entradas em achados. Nenhum coletor é iniciado.
        casos = [
            ("web", "AMBER", "web indisponível. Confira a resposta HTTP do site"),
            ("supervision_panel", "AMBER", "supervision_panel indisponível. Confira o acesso"),
            ("starting", "AMBER", "game ainda estava iniciando"),
            ("reinicio", "AMBER", "Reinícios de game"),
            ("salvamento", "RED", "gravou zero personagens"),
        ]
        relatorios = []
        with (
            patch.object(sys, "path", sys.path.copy()),
            patch("subprocess.Popen", side_effect=AssertionError("comando externo")),
            patch("socket.socket", side_effect=AssertionError("acesso à rede")),
        ):
            avaliar = runpy.run_path(str(COLETOR))["evaluate"]
            for tipo, esperado, _ in casos:
                dados = json.loads(EXEMPLO.read_text(encoding="utf-8"))
                agora = datetime.now(UTC)
                dados["generated_at"] = agora.isoformat()
                dados["grizzle_live"].update(
                    last_observation=agora.timestamp() - 3,
                    xp=dados["grizzle_persisted"]["experience"],
                )
                dados["logs"]["game"]["census"]["sampled_at"] = agora.isoformat()
                dados["logs"]["game"]["census"]["age_seconds"] = 0
                if tipo == "salvamento":
                    dados["logs"]["game"]["save_health"]["last_save_count"] = 0
                elif tipo == "reinicio":
                    dados["services"][0].update(restarts=2, uptime_seconds=12)
                elif tipo == "starting":
                    dados["services"][0]["health"] = "starting"
                else:
                    dados["endpoints"] = {tipo: {"reachable": False, "url": "DADO_PRIVADO"}}
                relatorio = avaliar(dados)
                self.assertEqual(relatorio["verdict"], esperado, tipo)
                relatorios.append(relatorio)

        saida = subprocess.run(
            ["node", "--input-type=module", "-e", NODE],
            cwd=RAIZ,
            input=json.dumps(relatorios),
            capture_output=True,
            encoding="utf-8",
            timeout=15,
            check=True,
            env={k: v for k, v in os.environ.items() if not k.upper().startswith("TIBIA_")},
        )
        for (_, veredito, sinal), texto in zip(casos, json.loads(saida.stdout), strict=True):
            self.assertIn("Simulação · Operador", texto)
            self.assertIn(veredito, texto)
            self.assertIn(sinal, texto)
            self.assertNotIn("DADO_PRIVADO", texto)
