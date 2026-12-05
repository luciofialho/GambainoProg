# Volume de referência da cerveja (V_ref) e rebase

Implementação: `src/VolumeRebase.cpp` (volume sugerido, rebase, página `/volume`, `[VREF]` no Serial),
`src/PressureControl.cpp` (`co2BeerVolume()`, `fixBeerVolumeRefIfNeeded()`, `applyDumpToBeerVolume()`,
`scaleDissolvedCO2ForReferenceVolume()`). Análise que originou a mudança (lote de 29/11–02/12/2026) e
replay sobre o log: `python tests/air_vref_replay.py "<xlsx do Google>"`.

## 1. O problema

O CO2 produzido por litro (`CO2MolsProducedPerLiter`, docs/extract.md) era somado em incrementos divididos
pelo `beerVolume = FMTVolume − headspace aplicado`. O headspace aplicado é a média de 24 h do Vh aparente
dos vents, que anda sozinha (no lote de 29/11: 43 L digitados, depois 44,55, 42,6, 43,05 e 40,90 L). Cada
parcela do integral ficava dividida por um volume diferente, e não havia como refazer a conta com um volume
melhor. O volume digitado no início do lote é sempre uma estimativa.

## 2. V_ref

`CountersData.beerVolumeRef` (chave `vRef`): o divisor de todas as grandezas de CO2 por litro (integral,
`ventFlowPerLiter`, ajuste das leituras de SG), o volume do CO2 dissolvido (Henry por litro × V_ref), o
divisor do gCO2/L/d e da taxa da fase gasosa, o volume das adições e o "Volume" das telas e da nuvem. O
`beerVolume` (FMTVolume − headspace) continua existindo e indo para os logs (`BeerVolume`), mas não entra
mais na SG.

- **Fixado uma vez**, no primeiro vent em Fermenting, com o volume digitado (menos os dumps, mais as
  adições); sem volume digitado, no terceiro vent, com o `beerVolume` do headspace. Até lá o CO2 usa o
  `beerVolume`, que tem o mesmo valor: nada salta.
- **Depois só muda por evento**:
  - **Dump** (e SG sample): V_ref cai o volume que o recálculo do headspace achou; o por litro não muda
    (sai cerveja da mesma composição); o dissolvido acompanha.
  - **Adição** registrada: V_ref += Vₐ (o undo tira); a diluição f = V/(V + Vₐ) usa V_ref.
  - **Rebase** (seção 3).
  - **Volume digitado corrigido** na página Batch depois de fixado: V_ref anda a mesma diferença (rebase
    de origem "typed"); um volume digitado só depois de V_ref ter sido fixado pelo headspace o define.
- A média de 24 h do headspace continua servindo ao CO2 do headspace e ao tempo do vent.

Gravar entre lotes (decisão de 02/12/2026): sem as chaves novas (lote começado por um firmware anterior) o
ar não é acompanhado e V_ref é fixado no próximo vent com o `beerVolume`. O firmware continua gravando
`co2MolsPerLiter` (= N/V_ref), o que permite voltar ao firmware anterior entre lotes.

## 3. Rebase

Página **Beer volume** (`/volume`, link na página Batch). Manual: o firmware nunca faz rebase sozinho.

**Volume sugerido** = FMTVolume − média do Vh aparente de uma janela de vents (o Vh da vazão da mistura,
docs/vent.md, seção 5). Entram os vents que alimentam a média de 24 h, em Fermenting. A janela recomeça
(volta a zero) quando um vent chega com: pressão fora de STABLE, task aberta ou terminada há menos de 80 min,
ar ≥ 1%, setpoint de pressão diferente do da janela, ou fora de Fermenting; e em todo início de task, dump,
adição, fim de Liquid e lote novo (fim de Dry/Dynamic Hopping até 05/12/2026). Só na RAM: um reboot recomeça a janela. Até 24 h.

Estatísticas: compartimentos horários com as somas de uma reta de mínimos quadrados.

| Grandeza | Cálculo |
|---|---|
| Média | média das médias horárias (como a média de 24 h) |
| EP da média | desvio padrão das médias horárias / √horas (robusto à correlação dentro da hora) |
| Inclinação ± EP | mínimos quadrados sobre todos os vents (L/h) |
| Janela | do primeiro ao último vent (h), vents, horas com vents, pressão média, setpoint, ar |

Critérios (todos; o botão "Rebase to X L" só aparece com eles; constantes em `include/VolumeRebase.h`):
janela ≥ 6 h; EP da inclinação ≤ 0,05 L/h; |inclinação| ≤ 0,03 L/h e dentro de 1,96 EP (IC de 95% com o
zero); EP da média < 0,3 L; ar < 1%; V_ref já fixado.

Lote de 29/11, depois de corrigido o ar: a 1,0 bar desde 02/12 01:03, 27,84 ± 0,13 L (EP por 9 horas),
inclinação −0,021 ± 0,041 L/h em 8,9 h (41 vents) → 40,41 L, aprovado; a 0,5 bar em 01/12, 26,73 L com
+1,74 ± 0,37 L/h → recusado ("headspace still moving").

**Janela de 6 h e o ciclo diário**: a temperatura ambiente move o Vh em até ±1 L ao longo do dia
(docs/spec_headspace_24h.md); uma janela de 6–9 h perto de um pico pode passar no teste da inclinação
(decisão de 02/12/2026: 6 h).

**Pressão**: o Vh aparente do lote de 29/11 subiu ~2,2 L/bar (questão em aberto, separada). O volume
sugerido depende da pressão em que foi medido (por isso ela fica registrada): 1,1 L entre os patamares de
0,5 e 1,0 bar desse lote, 0,7 ponto de SG no fim.

**O que o rebase faz** (k = V_antigo/V_novo):
- N (mol) fica; o por litro × k, menos a parte do dissolvido, que é Henry por litro:
  `c_novo = k·c + (1 − k)·d` (d = dissolvido por litro agora); o dissolvido em mol × 1/k, com as amostras
  de Henry e as linhas de base (nada vira produção);
- `ventFlowPerLiter` × k;
- leitura de SG: a última registrada continua exata. O CO2 da coleta sob o volume novo é
  `k·raw + (1 − k)·d`, e o ajuste fica com a diferença: `a_novo = a + raw − raw_novo`. Se o ajuste foi
  editado na página Counters depois da leitura, ele não muda. As leituras abertas também são reescaladas;
- as grandezas das adições (extrato, etanol, pool) ficam com os volumes da sua época (aproximação).

**Sensibilidade ao nível de vazão** (mostrada na página): o Vh aparente e o CO2 ventado escalam juntos
com a vazão (1 + ε); com V_ref = FMTVolume − Vh, o CO2 por litro varia ≈ (1 + ε)·V/(V − ε·Vh) − 1, isto
é ~(1 + Vh/V)·ε. No lote de 29/11, por 3% de erro de vazão: 0,84 L de cerveja, 5,2% no CO2 por litro,
~1,35 ponto de SG. O volume do rebase **não é uma medida independente da cerveja**: vem do vent.

**Leituras de SG limitam o efeito**: com a âncora da leitura (o CO2 da coleta e a SG medida), um erro de
nível só pesa no trecho depois da última leitura. Replay (ε = ±5%, V_ref do patamar de 1,0 bar): sem
leitura ±1,9 ponto no fim; com uma leitura em 01/12 18:00, ±0,6; em 02/12 04:00, ±0,25.

**Registro**: `/store/rebases.bin` (até 8; cheio, sai o mais antigo): época, origem (vents ou digitado),
V antes e depois, média do Vh e EP, inclinação e EP, pressão, setpoint, ar, início e duração da janela,
vents, horas, `flowLevelFactor` em vigor, FMTVolume, SG antes e depois, e a âncora dos gráficos. Com a
origem gravada, V_ref pode ser refeito sem medir de novo: `V = FMTVolume − Vh × F_novo / F_antigo` (o Vh
aparente é linear no fator). Esvaziado no lote novo.

## 4. Gráficos

Mesma ideia das leituras de SG (docs/sg-readings.md), sem degrau: cada rebase tem uma âncora A — a última
leitura de SG registrada antes dele (SG medida, desde a hora da coleta) ou a OG — e um fator
`f = (A − SG depois)/(A − SG antes)` (limites das leituras: 1 com A − SG antes < 0,002, ou f fora de
0,5–1,5). Os pontos entre a âncora e o rebase ficam `SG' = A − (A − SG)·f`; o ABV na proporção da queda
desde a OG. Os pontos antes da âncora ficam presos à leitura. Aplicado depois das leituras, rebase a rebase
em ordem. Web `/graphs`, TFT (o snapshot é refeito num rebase) e nuvem.

## 5. Logs, status e nuvem

- **Cold**: `AirPartialPressure` (bar abs), `VRef` (L), `CO2ProducedMols` (por litro × V_ref, sem o ajuste).
- **Task**: linha "Volume rebase" (outcome `vent` ou `typed`), com `SGBefore` e as colunas
  `VolumeRefBefore`, `VolumeRefAfter`, `RebaseHeadspace`, `RebaseHeadspaceSE`, `RebaseSlope`,
  `RebaseSlopeSE`, `RebaseVents`, `RebaseSGAfter` (vazias nas outras linhas).
- **/getstatus** (Volumes): V_ref, de onde veio, o ar no headspace e o volume sugerido (ou o critério que
  falta).
- **Nuvem**: o estado leva o último rebase (`xu` época, `xa` âncora, `xs` SG da âncora, `xb` e `xf` SG
  antes e depois), em revezamento com a última leitura de SG (um por estado: limite de 400 bytes do
  SideKick); a nuvem guarda todos os que vê (`volume_rebases`, migração 0009) e corrige o CSV e os gráficos
  como a placa. O "vol" dos registros é V_ref.

## 6. Nível de vazão (por último)

O `flowLevelFactor` não muda com isto. Se um dia for calibrado pela SG, o candidato precisa ser resolvido
junto com V_ref, porque V_ref também muda com o fator (docs/sg-readings.md, "Candidato a
flowLevelFactor").
