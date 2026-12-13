// Só a primeira linha identifica a origem. Uma CI real também pode ser inconclusiva.
export function relatorio(fonte: string, respostas: { papel: string; texto: string }[]) {
  if (fonte === "arquivo") {
    const origens = new Set(
      respostas
        .filter(({ texto }) => !texto.startsWith("Inconclusivo."))
        .map(({ texto }) => (texto.startsWith("Simulação") ? "exemplo" : "registro")),
    );
    if (origens.size > 1) return "Inconclusivo. Separe os arquivos simulados das evidências reais.";
  }
  return respostas
    .map(({ papel, texto }) => `## ${papel.charAt(0).toUpperCase()}${papel.slice(1)}\n${texto}`)
    .join("\n\n");
}
