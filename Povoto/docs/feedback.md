# Aba Feedback da calibração

Calibration → **Feedback**: valores aferidos durante o lote, só leitura, com o botão "Use" da janela de
nucleação. O expoente politrópico medido é só diagnóstico (o botão "Use" dele saiu em 02/12/2026: o expoente
em uso vem da tabela de φ do ensaio de ventilação, docs/vent.md seção 1). Nada é aplicado automaticamente. Os indicadores ficam só nesta aba
(sem dashboard, cloud, TFT ou e-mail). Código: `src/Feedback.cpp`, funções puras em
`include/FeedbackMath.h`, espelho e bench em `tests/feedback_bench.py`.

## Premissas

- **`initialBeerVolume` não é usado para nada que exija precisão.** É uma estimativa grosseira do volume
  enchido; serve só para o tempo de abertura dos primeiros vents, antes de haver Vh medido.
- **Krausen e espuma** contam como headspace, não como líquido.
- **Sujeira** da válvula / silenciador não é monitorada: a rotina de limpeza é a prevenção.
- **Nenhuma task admite ar** (o dry hopping é feito por câmara estanque).
- **Calibração do vent dentro do lote: não há.** Todo sinal de pressão do vent determina só a razão
  V / (k · nível); sem um volume conhecido o nível da curva não pode ser verificado no lote. As âncoras
  continuam sendo o ensaio de ventilação e o `flowLevelFactor` pela DG degaseificada (manual P7). A forma
  da curva também não é verificada.

## 1. Conteúdo

| Seção | Mostra | Ação |
|---|---|---|
| Polytropic exponent | em uso (tabela de φ do ensaio ou a reserva); mediana e quantidade dos expoentes válidos (até 32), último; ar residual estimado; por faixa de pressão no vent (< 0,45, 0,45–0,75, 0,75–1,25, ≥ 1,25 bar, os últimos 16 de cada): mediana e intervalo interquartil do medido ao lado da mediana do n que o ensaio previu para os mesmos vents (só os vents com φ em uso) | — |
| Nucleation window | configurada; última estimativa (`nucleation-estimate`) com a qualidade; mediana das últimas 5 estimativas `ok` (arquivo de eventos, entre lotes) | "Use" da mediana com ≥ 3 estimativas `ok` e mediana diferente da configurada |
| Vent | razão lado do fermentador / vazão (mediana dos últimos 32 vents em que a verificação valeu, último); Vh aparente (último, média de 24 h com estado e horas, EMA); Vh aparente por faixa de pressão (as mesmas faixas do expoente, os últimos 16 de cada): mediana, intervalo interquartil e o degrau para a faixa de baixo | — |
| Leak | estado (`no data`, `ok`, `possible leak`), última janela (inclinação ± erro, mbar/min), janelas no lote, quantas seguidas; janela em curso ou o motivo da espera | — |

A seção Nucleation window da aba Physical continua lá; a Feedback só repete o valor configurado.

"Use" grava na hora, também durante o lote, e registra um evento de calibração (`nucleation-from-feedback`)
com o valor antigo e o novo.

A comparação por faixa é o teste do expoente do ensaio na fermentação: o parabólico vê também a troca de
CO2 com a cerveja (no lote de 29/11, mediana 1,266 a 1,0 bar contra 1,250 previsto). Uma diferença
sistemática que cresça com a pressão indicaria que a tabela de φ do ensaio não vale para o CO2.

O teste direto é o **Vh aparente por faixa** (05/12/2026): o volume do headspace não muda com a pressão, então
um degrau entre as faixas é o erro do expoente em uso, já em litros (φ medido com ar e usado com o γ do CO2;
o CO2 tende a reter mais o resfriamento, φ maior). Não depende da recuperação depois da leitura, que mistura o
reaquecimento com o CO2 que a cerveja devolve. Entram os vents contados em Fermenting (fora de janela de task,
com efeito) com ar abaixo de 5%. O Dump desloca os valores guardados pelo seu ΔH (como a média de 24 h); o
Liquid e as adições os apagam (volume mudado por um valor desconhecido); o Dry/Dynamic Hopping não. No Aimbere
(lote de 29/11, n fixo 1,29) o degrau de 1,0 para 1,9 bar foi +1,1 L; com o φ(P_close) dos FMTs, −0,2 L
(replay só ilustrativo: o φ de outro fermentador não vale para o Aimbere, que precisa do próprio ensaio).

## 2. Expoente: só sem ar no headspace

O lote começa com o headspace só de ar (gamma 1,40), que puxa o expoente medido para cima. A fração de ar é
estimada só por pressões:

    ar = Π (P/Z depois / P/Z antes) · (P_início / T_início) / (P_agora / (Z · T_agora))

com as pressões assentadas de cada vent (P_on extrapolada; a medida quando não há referência de subida, o
que só deixa mais ar) e P_início, T_início do lote (`startPressure`, `startTemperature`). O volume do
headspace cancela. Conservador: tudo ar no início; um vent sem pressões utilizáveis não tira ar.

O expoente de um vent (estimado quando o seguinte abre, `PolytropicEstimatedExponent`) entra só se:
- o vent foi contado em Fermenting, fora de janela de task e com efeito;
- o ar estimado logo depois dele estava abaixo de 5%;
- nenhuma task aconteceu até o vent seguinte abrir;
- o resíduo rms do ajuste da recuperação ≤ 2 mbar (provisório: a definir com os logs de lotes);
- o ajuste existiu: parábola `P = a + b·x + c·x²` (x em min a partir da leitura logo após o vent, `a` é a
  pressão assentada) nas primeiras até 24 leituras de 30 s depois de 3 min do fechamento, com ≥ 12 leituras
  e a primeira até 4 min do fechamento. Uma leitura faltando no meio não atrapalha (o ajuste usa o instante
  de cada uma). Intervalos de vent abaixo de ~8,5 min não medem.

O ajuste antigo era uma reta nas últimas 16 leituras (os últimos 8 min antes do vent seguinte). A subida é
côncava (troca de CO₂ com a cerveja, curvatura típica −0,02 a −0,09 mbar/min²), e a reta do fim do ciclo,
extrapolada até o vent, dava pressão assentada e expoente altos: no lote 160 (vents 1055–1107, intervalos
de 17–42 min) mediana 1,375 com a reta, 1,227 com a parábola. Função pura em `include/PolytropicFit.h`,
espelho e bench em `tests/polytropic_fit_bench.py` (com a planilha do lote, compara os ajustes). Quem gravou
um expoente pelo "Use" com o firmware antigo (~1,35–1,45) deve voltar a reserva para 1,29.

Pendência: se a curvatura vem da degaseificação, ela é mais rápida entre 0 e 3 min, onde não há leituras, e
a parábola não a captura (`a` ficaria alto). A aba Recovery (0,4–60 s) pode mostrar se sobra excesso além
da exponencial térmica de τ ≈ 30 s.

Com queda de 6% e início a 0 bar, o ar fica abaixo de 5% depois de ~70 vents a 1 bar e ~120 a 0,5 bar
(bench).

## 3. Possível vazamento

Inclinação de (P + Patm) / T_gás contra o tempo com a válvula fechada (a mesma conta do LeakHold), em
janelas de 60 min com uma leitura a cada 30 s (no mínimo 96). Fermentando ela é positiva; negativa de forma
sustentada só pode ser perda de gás.

- **Modos**: Fermenting e Conditioning. Off e Manual control não avaliam.
- **Invalida a janela em curso e zera as seguidas**: mudança de modo, rotina de calibração, sensor de pressão
  inválido ou em alarme, qualquer task (inclusive o repouso de nucleação), em Fermenting o setpoint de pressão
  mudando (`CHANGING_*`), vent (ou válvula aberta à mão), temperatura fora de estável.
- **Equilíbrio antes de voltar a avaliar**: a janela de nucleação configurada (no mínimo 30 min) depois de
  task, mudança de setpoint, mudança de modo ou boot; 3 min depois de um vent; temperatura `STABLE` há 2 h em
  Fermenting e 6 h em Conditioning (no frio o CO2 continua se dissolvendo por horas e derruba a pressão).
- **Janela parecida com vazamento**: inclinação < −0,05 mbar/min e mais negativa que 3 erros-padrão.
  **3 seguidas** → `possible leak`. Uma janela que não parece vazamento → `ok` e zera as seguidas.
- Limitação: com fermentação ativa só aparece vazamento maior que a geração (e os vents interrompem as
  janelas); funciona melhor no fim da fermentação e em Conditioning estável.
- Bench: sem vazamento, com ruído de 0,5 mbar (branco ou autocorrelacionado, rho 0,9) nenhuma janela em 2000
  parece vazamento; com 1 mbar e rho 0,95, 1,2% delas (3 seguidas: ~2e-6). Uma perda de −0,1 mbar/min é
  vista em todas; um resfriamento de 0,5 K/h sem perda dá inclinação ~0.

## 4. Persistência

Arquivo `/store/feedback.bin` (até 11/2026 a NVS `pvt_feedback`): produto do ar, os últimos 32 expoentes e
razões, os últimos valores, o estado do vazamento, os pares medido / previsto por faixa e o Vh aparente por
faixa (versão 3 desde 05/12/2026; um registro de versão anterior não é lido e a aba recomeça vazia). Gravado uma vez por hora quando mudou, no início de um OTA (`ElegantOTA.onStart`) e no novo
lote (quando é zerado). Um flash por USB ou queda de energia perde no máximo uma hora. A janela de vazamento
em curso fica só na RAM: um boot começa outra, depois do equilíbrio. O factory reset limpa o namespace.
