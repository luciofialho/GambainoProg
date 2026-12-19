# Vent: ventilação direta do fermentador

Plano: `docs/sem-te-plano.md`; operação e calibração:
`docs/manual-calibracao-manutencao.md`. Código: `src/PressureControl.cpp`
(`planVent()`, `processReliefCycle()`, `processPressure()`), modelo em
`include/VentModel.h` (funções puras; espelho em Python, `tests/vent_model.py`).
Fallback e histórico (tag do método antigo, colunas que saíram): última seção.

## 1. Ciclo

A válvula (saída `PINTRANSFERVALVE`, VT307) ventila o fermentador direto para a
atmosfera: porta P no fermentador, porta A na garrafa testemunha.

- **Disparo**: a pressão chega a `setPoint / √f`, com `f = 1 − alvo` (alvo:
  `ventTargetDropPercent`, 6%); o mesmo dente de serra de antes em torno do
  setpoint. Fora de Conditioning; nas janelas de task, espera o fim da janela.
  Acima de `maximumPressure`, vent de segurança em qualquer modo (sem contagem em
  Conditioning).
- **Abertura**: com uma leitura de pressão nova (`P_on`), o tempo é calculado
  (seção 2) e a válvula abre; o instante é medido com `esp_timer_get_time()` na
  mesma linha do `digitalWrite`.
- **Fechamento**: no loop, quando o tempo passa (um loop atrasado só aumenta a
  queda); o instante também é medido na linha do `digitalWrite`. Tempo real =
  fechamento − abertura.
- **Leitura** (02/12/2026): a primeira aquisição pelo menos 0,5 s depois de fechar
  (`VENT_CLOSE_READING_MS`, `pressureAfterRelief`, gás ainda frio), o mesmo instante do `P_close` do
  ensaio de ventilação. O filtro de mediana é zerado ao fechar e a leitura volta depois dos 0,4 s de
  ruído do solenoide: as duas rotinas leem a mediana das conversões de 0,4 a 0,5 s. Antes a fermentação
  lia uma conversão só, a ~0,40 s (lote de 29/11: 400–427 ms), e o ensaio a mediana até ≥ 0,5 s pelo
  relógio do loop (~0,45 s efetivos). O atraso real vai para o log (`VentReadingDelayMs`) e para o CSV
  do ensaio (`close_delay_ms`).
- **Pressão assentada** (`adjustedPressureForPostRelief`): `P_s = P_on·(P_lida/P_on)^(1/n)`, com o
  **expoente pós-alívio medido no ensaio** de ventilação, como fração do adiabático, numa **tabela de φ**
  (desde 07/12/2026; antes, a reta φ = a + b·P + c·t):
  ```
  φ(P_lida) = interpolação linear entre os nós (P_close médio, φ médio) do ensaio, constante fora deles
  n = 1 + (γ_gás − 1)·φ     (γ do CO2, 1,29, ou da mistura ar/CO2 enquanto houver ar)
  ```
  Os nós são medidos nas pressões dos setpoints de fermentação, 0,3 / 0,5 / 0,8 / 1,0 / 1,3 / 1,9 bar, cada um
  no P_lida de um vent daquele setpoint (~0,956·S com a queda de 6%; docs/venting-test.md, seção 8). Uma
  passada, com P = P_lida (`VentModel::exponentAt`); fora do primeiro e do último nó vale o φ dele (origem
  `table-edge`). Por quê: nos ensaios de 07/12/2026 (FMT1 e FMT2) φ ficou ~0,9 até 1,0 bar e ~0,55 a partir
  de 1,3 bar, com a transição entre os dois; uma reta erra nos dois patamares. A tabela não passa de um
  fermentador para outro (geometria e volume diferentes): cada um tem o seu ensaio. n − 1 = (γ − 1)·φ é a
  primeira ordem do balanço de energia do gás que fica no headspace (a queda de temperatura é (γ − 1) vezes a
  fração de mols que saiu, filtrada pela troca de calor). O mesmo n entra no resfriamento da contagem
  (seção 4) e no tempo planejado (φ no P_lida previsto do vent, `closeReadingFor` com a reserva). **Sem
  tabela** (placa sem ensaio novo; a reta de antes é rejeitada pelo tamanho na NVS) vale a reserva
  `ventExponent` (1,29), como antes; a reserva continua no dump e no Valve Open da página Control (leituras em
  outros instantes) e no planejamento do teste estanque.
  - Por quê (análise de 02/12/2026, `python tests/vent_exponent_calibration.py`): com n fixo, o
    `HeadSpaceApparent` do lote de 29/11 subia com a pressão, +2,20 ± 0,72 L/bar (26,74 / 26,67 / 27,18 /
    27,83 L de 0,45 a 1,05 bar). A correção pós-alívio é 25–35% da queda e ~0,2 L de headspace por 0,01 de n.
    Nos ensaios de 26–27/10 (Aimbere, ar, 38 liberações de 2–8 s) φ = 1,269 − 0,188·P − 0,040·t; aplicado ao
    lote, a inclinação vai a +0,07 L/bar e o patamar de 1,0 bar de 27,84 para 27,00 L (os V_ref dos patamares
    de 0,5 e 1,0 bar passam a concordar em ~41,3 L). O efeito da pressão não é a troca com a parede (a
    constante térmica da espera cresce com a pressão, o que daria o efeito oposto): é empírico, do primeiro
    meio segundo; vale porque o ensaio mede a mesma grandeza, no mesmo instante. A reta só vale em 1,5–8 s
    (nos passos de 35–62 s φ é 0,3–0,4 e a reta daria < 0): por isso t fica preso.
  - Tabela: página Calibration, aba Vent (com k e β; "Use last test curve" e "Save curve" levam a do
    ensaio; também digitável, P e φ por nó), só entre lotes. Log Relief: `EffectiveVentingExponent` (o n
    usado), `VentExponentPhi`, `VentExponentSource` (`table`, `table-edge`, `reserve`), `PhiTableEpoch` (a
    data da tabela em uso).
  O expoente medido depois de cada vent (`PolytropicEstimatedExponent`, só diagnóstico) sai de uma
  parábola nas primeiras leituras depois de 3 min (`docs/feedback.md`, seção 2); a aba Feedback o mostra
  por faixa de pressão ao lado do n previsto.
- Um vent nunca sobrepõe outro.

## 2. Tempo de abertura

```
t_estimado = mols(P_on → P_on·(1 − alvo)) / vazão(P̄)     (VentModel::ventSeconds)
t_seg      = o mesmo para a queda de segurança (2 × a queda alvo) com o menor Vh plausível
t          = máx(mín(t_estimado, t_seg), 1,5 s)
```

- Vh do tempo: o headspace aplicado (média de 24 h, valor retido ou EMA; antes
  dos 3 primeiros vents, FMTVolume − cerveja informada).
- Menor Vh plausível: o menor entre o aplicado, a EMA e FMTVolume − cerveja
  informada.
- **O mínimo de 1,5 s (`VENT_MIN_SECONDS`, fixo no código) vence a salvaguarda** (decisão de
  11/10/2026). Teto absoluto: 30 s.
- A queda obtida é aceita, mesmo diferente do alvo.
- Log Relief: `VentEstimatedSeconds`, `VentSafetySeconds`, `VentPlannedSeconds`,
  `VentLimit` (`estimate` / `minimum` / `safety`), `VentHeadspaceForTime`.

## 3. Modelo de vazão

- **Curva**: τ(P) = k / ψ_ef(P) (s, P manométrica), a constante de tempo da pressão absoluta de
  **100 L de ar a 20 °C**, medida pelo ensaio de ventilação (fermentador vazio, ar). É um modelo
  **físico de dois elementos em série** ("modelo K–β": K do bocal, β da restrição a jusante), não um polinômio (decisão de 21/10/2026; a cúbica da
  versão anterior era só empírica, sem sentido fora da faixa do ensaio e dependente da geometria):
  - **válvula**: bocal ideal (`VentModel::nozzlePsi`, γ 1,40 no ar), vazão molar ∝ P_m ψ(r), com
    r = P_i/P_m, P_i a pressão entre a válvula e a saída; sônica abaixo da razão crítica;
  - **saída**: restrição dissipativa **quadrática, sem estrangulamento**,
    (P_i² − Patm²)/Patm = β·n² (n: vazão em unidades de P_m·ψ);
  - a mesma vazão atravessa os dois: P_m²·Patm·β·ψ(r)² = P_m²·r² − Patm² (uma raiz em
    (Patm/P_m, 1), por Newton com bisecção, ~5 iterações: `VentModel::seriesPsi`). ψ_ef(P) = ψ(r).
    **k** é a capacidade do bocal e **β** a resistência que segura a vazão depois dele. Na faixa
    de uso o bocal nunca chega a ser sônico (r ≈ 0,55–0,95); por isso a curva é quase plana acima
    de ~1 bar e sobe em pressão baixa.
  - **sem faixa**: vale em qualquer pressão acima de 5 mbar manométricos (`TAU_MIN_GAUGE`);
    `pMin`–`pMax` só registram onde o ensaio mediu: aparecem com os resultados do ensaio, não são
    editáveis e não entram em nenhuma conta (decisão de 27/10/2026; o aviso de vent fora da faixa
    e a coluna `VentOutOfRange` saíram). A checagem de sanidade da curva (`validCurve`) avalia τ
    de 0,1 a 2,3 bar.
  - Escolha entre 10 famílias nos dois primeiros ensaios de 20–21/10/2026 (48 e 41 liberações, com o
    silenciador): com um fator de escala livre por ensaio (o de 21/10 saiu 2,6% mais rápido), a
    válvula + saída quadrática (2 parâmetros) ficou no mesmo resíduo (70 ms ponderados) do
    modelo em série com orifício e Cd linear (3 parâmetros) e muito abaixo do cúbico (101 ms,
    4 parâmetros). Em baixa pressão (treino ≥ 0,4 bar, previsão < 0,4 bar) o viés a 0,15–0,30 bar
    foi +1,6% contra +12,8% da cúbica extrapolada. O Cd linear, quando liberado, vai a +0,8%: não é
    necessário. Ressalvas: a seleção foi feita nos mesmos dois ensaios e k e β são correlacionados
    (por ensaio, k = 77,7 e 84,6 s e β = 1,22 e 0,63, com curvas quase iguais).
  - **Ensaio sem o silenciador (21/10/2026 15:58, 48 liberações)**: previa-se que β caísse e a
    vazão subisse até ~27% a 0,2 bar. **Não foi o que se viu**: k = 80,4 s, β = 0,83, a mesma forma
    dos ensaios com silenciador (a forma dos dois primeiros descreve o terceiro com 67,8 ms contra
    67,6 ms do ajuste próprio), e só um fator uniforme de 4% mais rápido em todas as pressões
    (0,960; o ensaio de 21/10 de manhã já tinha dado 0,974 contra o de 20/10). Portanto **o
    silenciador não é a resistência que β representa**: β e k descrevem a válvula e suas
    conexões; o silenciador pesa ≤ ~3–4%, da ordem da variação entre ensaios.
  - k e β indicam o estado do conjunto válvula + conexões (e do silenciador, se pesar), não só um
    elemento; os dois ficam no histórico dos ensaios.
- Vazão molar do ar: `C_ar(P)·P_abs/√T`, `C_ar = 100 / (R·√293,15·τ(P))`.
- **Ar → CO2**: √(M_ar/M_CO2) (o bocal e a saída vão com 1/√M) vezes a razão da função de
  vazão do par (γ 1,29 / 1,40), `VentModel::co2AirRatio(β, P, Patm)`: **0,80–0,81 com a saída
  quadrática** (0,798 a 2 bar, 0,803 a 1 bar, 0,806 a 0,5 bar); 0,788 (sônico) a 0,796 (0,5 bar)
  só para o bocal sozinho (o valor da versão anterior, ~2% mais baixo; o fator de nível absorve).
  **Não validada com CO2** (sem ensaio com CO2, decisão do usuário): o erro da conversão entra no
  fator de nível, ajustado pela SG de fermentações reais.
- **Z do CO2**: `Z = 1 + B·P/(R·T)`, B pela correlação de Tsonopoulos
  (−0,129 L/mol a 20 °C): 0,992 a 0,5 bar, 0,985 a 1,9 bar. Na vazão, a vazão
  molar de um gás real num bocal é ∝ P/√(Z·T): o fator é **1/√Z** (+0,4% a
  +0,8%). Nos mols do headspace, n = P·V/(Z·R·T).
- **Fator de nível** `flowLevelFactor` (1,0): ajustado entre lotes pela SG
  desgaseificada (manual, P7).
- **Sem t0** (decisão de 21/10/2026): o atraso de abertura da válvula é tomado igual ao de
  fechamento (t0 = δ_abre − δ_fecha = 0), então o tempo aberto medido é o tempo de vazão. Os dois
  atrasos da VT307 são da ordem de 20 ms cada (estimativa; confirmar no catálogo SMC), então a
  diferença deve ser de poucos ms. O t0 ajustado nos quatro ensaios foi +4,7, +9,5, +12,6 e −89 ms
  (erro padrão 12–18 ms cada), com uma dispersão entre ensaios muito maior que o erro de cada um: o
  ajuste não o mede (o P assentado das liberações curtas pesa demais), só mostra que a diferença
  fica abaixo da resolução dos ensaios. Resíduo adotado: ±5 ms, que erra os mols em ±0,25% a 2 s
  de abertura (±0,33% no mínimo de 1,5 s; ±0,17% a 3 s; o erro é ±t0/t_real). A suposição entra
  na incerteza (±0,25–0,33%).
- **Curva padrão** (antes do primeiro ensaio): os dois ensaios de **22/10/2026 depois do reparo do
  vazamento** (E às 13:10 e F às 15:32; 130,9 L, ar, com o silenciador, Patm 0,9286 bar, 0,18–2,1 bar)
  ajustados juntos **sem t0 e sem a primeira liberação**, cada ensaio com a sua escala (1,000 e 0,997; os dois
  repetem a 0,2%): k = 82,8 s e β = 1,06. Os ensaios de 20–21/10, feitos com um vazamento de ~1 mbar/min,
  deram uma vazão ~5% mais rápida (k = 81,6; β = 0,88) e não entram no conjunto. Se a placa já tem uma curva
  gravada (qualquer "Save" da página grava a curva em uso), o padrão novo não a substitui: digite k e β na página.
  Ajuste: `python tests/venting_fit.py`.
- **Restrição na saída da válvula** (fermentadores com headspace pequeno): um tubo curto na saída da
  VT307 reduz a vazão por um fator ~constante na faixa de uso (estimativa por modelo de tubo com atrito, ±25%:
  vale confirmar com o ensaio). Tubo de 20 mm de comprimento: 1,0 mm (0,79 mm²) → 5,7–6,5×; 1,25 mm → 4,0×;
  1,38 mm (1,5 mm²) → 3,3×; 1,5 mm → 2,8×; 1,6 mm → 2,5×. A queda de 6% pede 0,3–1,4 s com 10–20 L e a
  abertura mínima é 1,5 s: com o fator ≥ ~3 a abertura fica em 2–10 s e o erro do atraso da válvula (±8 ms)
  cai de ~0,8% (1 s) para ≤ 0,3%. Escolhas: Aimbere (68 L), tubo de 1,0 mm; FMT1 (130 L), 1,5 mm se for
  restringido (o ensaio de calibração precisa ser refeito; o padrão do firmware não muda). O ensaio sem
  restrição do Aimbere (25/10/2026, 68,25 L, 37 liberações, 2,03–0,08 bar) deu k 87,84 s e β 0,613, com
  tau 1,7% (1,9 bar) a 4,5% (0,3 bar) abaixo do FMT1; acima de 0,5 bar o ajuste é bom (qui-quadrado 2,8, resíduo de
  forma 0,19%), abaixo ele piora (qui-quadrado 6,5, 0,85%: vazão real 1–2% mais lenta que o modelo).

## 4. Contagem

```
P̄    = média logarítmica de P_on,abs e da pressão lida logo após o fechamento (abs)
fator = (P_on/P̄)^((n−1)/(2n)),  n = expoente pós-alívio (seção 1)   (resfriamento: √(T0/T) em P̄)
mols  = C_ar(P̄)·razão(P̄)/√Z(P̄)·nível · P̄/√T_gás · fator · t_real
```

- Sem Vh e sem ler o sensor durante o transiente.
- **T_gás**: o Dallas do headspace se atribuído e válido; senão Tferm
  (`docs/thermometers.md`). Henry e o CO2 dissolvido continuam com a do líquido.
- **Vapor no gás ventilado** (sem parâmetro; substitui a antiga "massa líquida"): o gás
  que sai é saturado de vapor na temperatura do líquido (Tferm). Fração de vapor
  `y = (p_água + p_etanol) / P_abs`, com P_abs = P̄ do vent + Patm
  (`VentModel::ventVaporFraction`):
  - `p_água = a_w · p_sat,água(Tferm)`, Buck, a_w = 0,98 (23,4 mbar a 20 °C; 12,3 a 10 °C);
  - `p_etanol = x_etanol · γ · p_sat,etanol(Tferm)`, Antoine, γ = 5 (diluição infinita em
    água), x_etanol pela fração molar a partir do ABV que o firmware já estima
    (`beerABV`; etanol 0,789 g/mL, resto do volume como água): 4,7 mbar com 5% ABV a
    20 °C, ~0 no início do lote.
  - Mols de CO2 = mols contados × (1 − y − x_ar), tanto na contagem pela vazão quanto na do
    lado do fermentador (aplicada ao valor escolhido; x_ar: ar do enchimento, abaixo). O Vh
    aparente e a razão entre as duas contagens continuam com os mols totais (a queda inclui o
    vapor e o ar).
  - Exemplos: y = 2,0% (20 °C, 0,2 bar, sem ABV), 2,4% (5% ABV), 1,0% (5% ABV, 1,9 bar),
    0,75% (10 °C, 5% ABV, 1 bar). `python tests/vent_bench.py` confere as pressões de
    saturação e estes valores.
  - `/ventstatus` mostra a fração do último vent.
  - A mesma fração também é usada no Henry (`CO2DissolvedMols`): a lei vale para a pressão
    parcial do CO2, `P_abs·(1 − y)` (`docs/dissolved-co2.md`).
- **Ar do enchimento no headspace** (02/12/2026; análise do lote de 29/11 em
  `tests/air_vref_replay.py`): no início do lote o headspace é ar e vapor. A pressão parcial do
  ar é acompanhada **sem volume** (`CountersData.airPartialRef`, bar abs na temperatura de
  início do lote, chave `airRef`):
  - lote novo: `P_ar = startPressure + Patm − p_vapor(startTemperature)`; segue a temperatura do
    gás (mols e volume constantes);
  - todo vent (contado ou não, inclusive o de segurança no Conditioning), o Dump/SG sample (P2
    assentada / P1), a queda de pressão de uma task Gas e o Valve Open da página Control (leitura
    2 s depois do fechamento, pelo expoente politrópico): `P_ar ×= P_depois/P_antes`
    (absolutas, assentadas), porque a saída leva a mesma fração de todo gás; uma subida (CO2
    injetado) não muda nada; a adição de líquido comprime o ar com o resto (`H/(H − Vₐ)`);
  - abaixo de 0,1% da pressão o ar deixa de ser acompanhado (0). No lote de 29/11: < 1% a partir
    do vent ~214, < 0,1% a partir do 325 (cada vent de 6% da pressão manométrica tira só ~2% da
    absoluta);
  - x_ar = P_ar / P_abs na abertura. A vazão é a da **mistura**: M e γ pela fração molar (cv
    ponderado), Z só na parte de CO2 (`VentModel::gasAirRatio`, `gasZ`; fração 0 = o modelo do
    CO2, idêntico). A 65% de ar a mistura sai ~13,5% mais rápido em mols. O vapor continua como
    antes (com a vazão do CO2, fração y descontada); a conversão ar → CO2 e o expoente 1,29 não
    mudam;
  - o tempo do vent também usa a mistura; o Henry usa `p_CO2 = P_abs·(1 − y) − P_ar`
    (docs/dissolved-co2.md), e o CO2 do headspace só a pressão parcial do CO2 (seção 5);
  - Relief: `VentAirFraction`, `VentAirMols`; Cold: `AirPartialPressure`.
  - Lote começado por um firmware anterior: sem a chave, nada é acompanhado (como antes).
- Só em Fermenting; nos outros modos o vent controla a pressão sem contar
  (`VentCounted` = `none`).
- **Duas contagens, sempre**: a do modelo de vazão (`VentFlowMols`) e a do lado
  do fermentador (`VentFermenterSideMols` = queda assentada de P/Z × headspace de
  referência / RT, o aplicado: média de 24 h). A razão lado do fermentador /
  vazão (`ReliefDropRatio`, = queda medida / esperada) vai para o log Relief em
  todo vent. **Razão < 0,8**
  (`VENT_FERMENTER_SIDE_RATIO`): a saída passou menos que a curva diz (válvula
  que não abriu, saída parcial ou totalmente obstruída):
  o vent é contado pelo lado do fermentador (`VentCounted` = `fermenter-side`) e
  fica fora da média de 24 h e da EMA. Contado pela vazão, uma queda de 60% da
  esperada seria contada 67% a mais. A troca só vale onde a verificação vale
  (docs/alarms.md). **Limite da razão**: a referência é o Vh de 24 h, que vem do
  próprio modelo de vazão; a razão só enxerga mudanças bruscas (válvula que não
  abre, obstrução súbita, líquido adicionado). A sujeira gradual não aparece
  nela: aparece no `HeadSpaceDaily` subindo e no ensaio de fim de lote. O rebase
  da média de 24 h no Dump e a limpeza dela no Liquid (no Dry Hopping e no Dynamic
  Hopping não, desde 05/12/2026) continuam valendo; sem eles, uma adição de líquido daria razão ~0,83
  por até 24 h.
- **Fora da faixa do ensaio**: o modelo é físico e vale em qualquer pressão
  (seção 3); nada é marcado. O ensaio P5 desce a 0,25 bar, o que cobre os
  setpoints usuais.
- **Bench** (`python tests/vent_bench.py`): contra uma simulação com o gás real
  expandindo pelo politrópico que define o 1,29 e a vazão instantânea, a
  contagem erra ≤ 0,11% a 0,5 / 1,0 / 1,9 bar com Vh de 20 / 30 / 50 L. Com uma
  curva plana é exata (< 0,002%): o resto vem de avaliar C em P̄ quando a cúbica
  de 18/09 muda ~8% dentro de um vent perto de 1,9 bar. Sensibilidades (1,9 bar,
  30 L): t0 real de ±20 ms (suposto 0) ±1,0% (linear: o resíduo adotado de ±5 ms dá ±0,25%); válvula 3% mais lenta +3,0%; gás 2 K mais quente
  +0,25%; gás 6 K mais quente com a T do líquido +1,0%; expoente real 1,20 ou
  1,40: < 0,25% na contagem (mas ±7% no Vh aparente). Abaixo de `pMin` o bench confere a
  continuidade em `pMin`, o τ de ponta acima de `pMax`, a escala do bocal e a contagem de um
  vent a 0,25 bar (≤ 0,5%).

### Incerteza dos mols ventados (1σ, a ~1 bar, versão final planejada)

Incerteza **sistemática** nos mols de CO2 ventados por lote, inerente ao modelo e ao equipamento (o ruído de cada
vent se cancela nos 100–160 vents por dia). Dados dos ensaios E, F e G de 22/10/2026.

**Premissas** (não entram na tabela; sem elas o erro não tem limite):
- fermentador **sem vazamento** (`end_slope_mbar_min` perto de zero; docs/venting-test.md);
- **calibração mantida em dia**, compensando derivas da válvula, do silenciador e do sensor (reensaio de tempos em
  tempos);
- **barômetro BMP580/581** instalado (Patm em tempo real; resta ~0,02%);
- **`flowLevelFactor` calibrado** com a DG degaseificada de lotes reais, o que absorve nível e conversão CO2/ar
  (resta a incerteza da própria referência, a DG: ±1,5–2,5% por lote, ~1% com vários lotes).

| Fonte | Incerteza |
|---|---|
| Nível da curva (repetibilidade entre ensaios, pós-reparo) | 0,4% |
| Forma da curva (resíduo do ajuste, rms) | 0,35% |
| Atraso da válvula: t0 = +5 ± 8 ms (ajuste livre de E+F+G; compatível com 0), numa abertura de 2 s | 0,4% |
| Pressão de vapor (estimativa: gás saturado na T do líquido; a_w, γ e ABV; ~0,3% se saísse a 80% de saturação) | 0,2% |
| Temperatura do gás (sem termômetro de headspace; ~0,1% com ele) | 0,35% |
| Exatidão do sensor de pressão (XDB401-G1-W7-A, 0–2 bar), calibrado em dois pontos: zero com o sensor aberto para a atmosfera (erro desprezível) e ~2 bar contra um manômetro de referência de 0,5% FS em 0–250 kPa (12,5 mbar, limite retangular, σ 7,2 mbar); o erro do ponto de 2 bar cresce linearmente com a pressão, então a ~1 bar são 3,6 mbar, sobre a pressão absoluta de ~1,93 bar; deriva do sensor de 0,03% FS (0,6 mbar) desprezível; não linearidade e histerese do sensor não incluídas (a medir) | 0,19% |
| **Total (soma quadrática)** | **~0,8%** |

O erro do atraso vai com 1/t: ±0,8% numa abertura de 1 s. O erro do sensor: 0,24% a 1,9 bar (perto do ponto de calibração) e
0,13% a 0,5 bar.

## 5. Vh aparente e headspace

`Vh_aparente = mols·R·T_gás / Δ(P/Z)`, com Δ entre `P_on` extrapolada (a
subida pela fermentação, pela taxa antes do vent, da aquisição de `P_on` até a leitura depois de fechar;
até 02/12/2026 só durante a abertura) e a pressão assentada. Mols e Z são os
da mistura com o ar do enchimento (seção 4): no lote de 29/11, os vents 1–6 (60–65% de ar) davam
23,1–25,1 L como CO2 puro e dão 26,4–28,4 L com a mistura.

**CO2 no headspace** (`headSpaceCO2Mols`): só o CO2, `V·p_CO2/(Z·R·T)`, com
`p_CO2 = P_abs − p_vapor − P_ar` (antes: os mols acima da pressão de início do lote, com o ar
contado como CO2 nos vents). Como os vents também contam só o CO2, o ar nunca entra no balanço; e
uma mudança da Patm não vira gás. A soma "CO2 ventado + CO2 do headspace" é a mesma das duas formas
(replay do lote de 29/11: 23,616 contra 23,613 mol), sem contar o ar duas vezes.

- Alimenta a média de 24 h e a EMA com as regras de antes (janelas de task não
  medem; os 3 primeiros vents inicializam a EMA pela média geométrica).
- Coluna `HeadSpaceApparent` (sempre) e `HeadSpaceMeasured` (quando alimentou a
  média): o monitor passivo de sujeira é a média de 24 h (`HeadSpaceDaily`); o
  volume de cerveja quase não muda na fermentação.
- A leitura a 0,5 s já tem parte da recuperação térmica: o expoente medido pelo ensaio no mesmo
  instante a inclui (seção 1).
- O Vh aparente **herda o nível da vazão**: ele é proporcional aos mols contados,
  então mudar o `flowLevelFactor` (ajuste pela SG) desloca o Vh aparente, a média
  de 24 h e o headspace aplicado na mesma proporção; uma curva de vazão errada
  aparece também como um Vh errado. O significado de `HeadSpaceMeasured` não
  mudou (o valor de cada vent que alimentou a média).

## 6. Verificações (docs/alarms.md)

- **Razão < 0,8** (`ReliefCheck` = `partial`): contado pelo lado do fermentador,
  fora da média de 24 h e da EMA. Um vent isolado só fica marcado no log; **dois
  seguidos** abaixo de 0,8 dão alarme.
- **Vent sem efeito**, razão < 0,25 (`no-effect`): contado do mesmo jeito; conta
  para os dois seguidos.
- **Válvula presa aberta**: 30 s depois da leitura de fechamento, a pressão caiu
  mais de 5 mbar (a recuperação térmica e a fermentação só sobem a pressão):
  alarme na hora.

## 7. Diagnóstico: `/ventstatus`

Página própria (link na página Calibration), fora do `/getstatus`: o Povoto
monta o `/getstatus` no seu próprio handler, num buffer de
`POVOTO_STATUS_SIZE` (16 KB na PSRAM, `webStatusBuffer` em `Povoto.cpp`,
independente do `MAXSTATUSLEN` da biblioteca), e a página fica com ≥ 10% de
folga (`tests/check_status_sizes.py`). A seção de pressão tem o seu próprio
limite (`PRESSURE_STATUS_SIZE`, 4 KB). Mostra os parâmetros e as curvas, a Patm e a
T_gás em uso, o próximo vent (tempo, Vh, Vh mínimo plausível), o último vent
(tempos estimado/segurança/planejado/real, pressões, P̄, resfriamento,
constante de vazão, as duas contagens e a razão, o que foi contado, Vh
aparente, queda), as verificações (razão, alarme, válvula presa aberta) e o
estágio do ciclo da válvula. Atualiza a cada 10 s. O `/getstatus` fica com uma
linha: os dois alarmes do vent.

## 8. Parâmetros (páginas Settings e Calibration)

| Parâmetro | Chave NVS | Padrão |
|---|---|---|
| Queda alvo (%) — página Settings | `ventDrop` | 6 |
| Fator de nível — Calibration | `flowLevel` | 1,0 |
| Expoente de reserva (sem φ do ensaio; dump, Valve Open) — Calibration | `ventExponent` | 1,29 |
| Tabela de φ do expoente pós-alívio (blob de 85 bytes, `VentModel::PhiTable`: até 6 nós P_close / φ / desvio / contagem, atraso da leitura, data; editável na aba Vent ou pelo "Save curve" do ensaio; a reta de 52 bytes de antes de 07/12/2026 é rejeitada pelo tamanho) | `ventPhi` | nenhum (reserva) |
| Tabela de φ de referência ("Save as reference curve") | `ventPhiRef` | nenhum |
| Curva de vazão k, β (blob de 20 bytes, com a faixa medida e a data só como registro; k e β editáveis na página Calibration, entre lotes, ou pelo "Save curve" do ensaio) | `ventFlow2` | ensaios de 22/10 (k 82,8; β 1,06) |
| Curva de referência (blob) | `ventFlowRef2` | nenhuma |

A abertura mínima (1,5 s) e a queda de segurança (2 × a alvo) são fixas no código. As chaves antigas
`ventMinSec`, `ventSafeDrop` e `liquidGasMass` ficam na NVS, sem uso (fallback).

## 9. Log Relief

O nome da planilha continua **Relief**. Colunas novas: `GasTemperature`,
`GasTemperatureSource`, `VentEstimatedSeconds`, `VentSafetySeconds`,
`VentPlannedSeconds`, `VentLimit`, `VentHeadspaceForTime`, `VentRealSeconds`,
`VentMeanPressure`, `VentCoolingFactor`, `VentFlowConstant`,
`FlowLevelFactor`, `VentFlowMols`, `VentFermenterSideMols`,
`VentCounted`, `VentDropPercent`, `VentVaporFraction` (no lugar de `LiquidMassInGasVentingPercent`),
`VentTargetDropPercent`, `HeadSpaceApparent`, `VentAirFraction` e `VentAirMols` (desde
02/12/2026 `VentFlowMols` e `HeadSpaceApparent` são da mistura com o ar), `VentExponentPhi`,
`VentExponentSource` e `VentReadingDelayMs` (no fim, 02/12/2026; `EffectiveVentingExponent` passou a
ser o expoente usado em cada vent, com 4 casas). `EjectedMolsWithVaporAtLog` são os mols contados
do vent com o vapor (`EjectedMolsAtLog` é só o CO2). A coluna `VentOutOfRange` saiu em 27/10/2026.

**Colunas só de log (06/12/2026, no fim, depois de `VentReadingDelayMs`).** Nenhum cálculo, decisão ou
calibração as lê; servem à análise de volume por trecho.

- `PolytropicSourceRelief`: o vent a que se referem os `Polytropic*` e os `PostVentP_*` da linha, que é
  o anterior (o ajuste e a recuperação usam as leituras depois dele). Vazio no primeiro vent depois de um
  boot.
- `FMTVolume` e `VRef` (`co2BeerVolume()`, o divisor do CO2 produzido; muda com dumps e com o ajuste do
  volume de referência).
- `PhiTableEpoch` (a data de `FMTData.ventPhi`, vazia sem tabela válida; antes de 07/12/2026 `PhiA`, `PhiB`,
  `PhiC`) e `FlowCurveK`, `FlowCurveBeta` (`FMTData.ventCurve`): a calibração em uso.
- Compensação do zero pela temperatura ambiente: `ZeroShiftBar` = pressão compensada − sem compensação na
  corrente de P_on (bar; não é um offset puro, porque o zero e o ponto B se deslocam), `ZeroDriftSlope`
  (mbar/°C) e `ZeroCompTemperature` (a Tc guardada em P_on). As três ficam vazias sem compensação
  configurada; configurada mas sem Tc válida, `ZeroShiftBar` = 0 e a Tc fica vazia. Desde 10/12/2026
  `ZeroShiftBar` inclui a compensação da Patm (referência selada) e `ZeroCompPatm` é a Patm usada em P_on (hPa;
  vazia com essa compensação desligada).
- `PostVentP_2s` … `PostVentP_180s`: pressão filtrada a 2, 5, 10, 20, 30, 45, 60, 90, 120, 150 e 180 s do
  fechamento da válvula do vent de `PolytropicSourceRelief`, escrita na linha do vent seguinte. Cada instante
  recebe a primeira aquisição feita nele ou depois dele (`pressureAcquiredMillis`; depois de um loop travado,
  uma aquisição pode preencher mais de um instante). `PostVentMaxLateMs` é o maior atraso entre a aquisição
  e o instante nominal (vazio sem amostra; normalmente < 0,5 s, pela janela de ruído de 400 ms). A coleta
  para de vez quando a válvula se move (vent, Valve da página Control ou rotina), quando uma rotina de
  calibração está ativa (também o Sensor zero), quando uma task começa ou termina, ou quando a pressão fica
  inválida; as amostras que faltam ficam vazias. Um vent que fecha com task em andamento é coletado (filtrar
  pelo `GasHeadspaceUpdateStatus` da linha de origem). Perdas aceitas: o último vent do lote e a coleta em
  andamento num reboot.
- O cabeçalho do Relief tem de caber num pacote (2048 bytes, `MAXPACKETSIZE`; acima disso o IOTK_GLog corta o
  JSON sem aviso e o cabeçalho se perde). O tamanho vai para o Serial a cada envio:
  `[LOG] Relief header: N bytes of 2048 (M free)`; com estas colunas, ~1844 bytes com nome de pasta de 19
  caracteres.

## 10. Válvula: Valve da página Control e Relief once

- **Valve** (Auto / Open / Closed; não é gravado, um boot volta para Auto):
  - *Open* mantém a válvula aberta por no máximo 10 min e volta para Auto. A pressão cai e nada
    é contado nem entra no CO2; a verificação de válvula presa aberta fica desligada
    enquanto durar. Um relief em andamento termina antes.
  - *Closed* suspende os reliefs automáticos. O relief acima da pressão máxima de segurança
    **continua**, qualquer que seja a opção.
  - Uma rotina de calibração que comanda a válvula (ensaio de ventilação, limpeza, volume pelo
    tanque de expansão) cancela a opção (volta para Auto), e a página recusa Open/Closed
    enquanto ela roda.
- **Relief once** (POST): recusado durante uma rotina de calibração, com o Valve fora de Auto
  ou com um relief em andamento. Em OFF funciona.

## 11. Fallback e histórico

O método antigo, com tanque de expansão (TE), está na tag `te-final-2026-10-11`
(`docs/historico-te/`; fallback só entre lotes). Para a volta ser limpa, este firmware não
reaproveita as chaves de NVS do TE (`docs/NVS-storage.md`).

- A verificação de queda grande do TE (vazamento entre a válvula e o tanque) saiu.
- Colunas do log Relief que saíram: `TankReferenceTemperature`, `ReliefVolume`,
  `AdjustedEquilibriumPressure`, `TankPressureAtClose`, `GasVentingResidual`, `PreviousTank*`,
  `ExpansionTankResidualMoles`, `PressureDropFactor`, `Gas*` do ciclo do tanque,
  `VentingElapsedAtLogSeconds`, `KCO2FromBeerVolume`, `ExpansionTankTemperature` e
  `LiquidMassInGasVentingPercent` (agora `VentVaporFraction`).
