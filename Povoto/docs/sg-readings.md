# Leituras de SG

Implementação: `src/SGReadings.cpp` (página `/sg`, link "Register SG" na página Tasks). Bench da
inversão: `python tests/extract_bench.py`.

## O que faz

O operador digita uma SG medida (amostra **desgaseificada**, SG 20/20 corrigida para 20 °C). O firmware
calcula o **ajuste de CO2** do lote: o CO2 a somar ao integral de CO2 produzido para que a SG calculada
(`docs/extract.md`) dê a SG medida. O ajuste segue o lote e entra na SG, no ABV, no Brewfather, na nuvem e
nas regras ("SG <" pode disparar no degrau do registro; aceito). A taxa gCO2/L/d não muda: o ajuste é
constante.

- Permitido em **Fermenting** e em **Conditioning** (a FG costuma ser medida já em Conditioning). Não é
  uma task: não há janela, e a SG vale para o momento do registro.
- Cada leitura **substitui** o ajuste: `a = P_m − P`, onde P é o integral (`CO2MolsProducedPerLiter`) e
  P_m o CO2 que dá a SG medida. Uma leitura errada se corrige com outra leitura; para remover o ajuste,
  campo "CO2 Adjustment Per Liter" da página Counters = 0.
- O ajuste é por litro da mistura (`co2AdjustPerLiter`, mol/L) e é diluído pelas adições como o
  integral. Em mol, nos logs e nas estatísticas: `a × beerVolume`.
- Não mexe no `flowLevelFactor` nem no pool de açúcar das adições (Q): o ajuste não muda o excesso de CO2
  já realizado dos açúcares adicionados (aproximação).

## Inversão

A SG cai monotonicamente com o CO2 entre nenhuma fermentação (P = 0) e todo o extrato fermentado
(`P_full = (mE0 + Q) · 0,9565 / (2,0665 · 44,0095)`, extrato real zero). Bissecção de 40 passos em
`estimateFermentation()` com as entradas atuais (diluição, extrato e etanol adicionados, Q). Uma SG fora
de `[SG(P_full), SG(0)]` é recusada com a faixa na mensagem. Exemplo do bench: OG 1,050, calculada 1,012,
medida 1,010 → +0,045 mol/L (+5,2% do CO2), o mesmo que a regra do P7.

## Candidato a flowLevelFactor (só log)

As moles de um vent contado pelo modelo de fluxo são lineares no fator (`co2FlowConstant · level`,
`include/VentModel.h`). O contador `ventFlowPerLiter` (e_L, mol/L) soma o CO2 desses vents por litro de
cerveja no vent: só Fermenting, sem vents "fermenter-side" (sem efeito) e fora das janelas Dump/Gas, onde a
fase gasosa não entra no integral (`docs/dissolved-co2.md`, seção 4). É diluído pelas adições.

Assumindo todo o ajuste como erro do fator:

```
F_cand = F · (1 + a / e_L)
```

F é o fator configurado. Vazio (NAN) com e_L < 0,05 mol/L (≈ 2,2 g/L: no início do lote o erro da leitura
é amplificado) ou F_cand ≤ 0. Fica em `CountersData.flowLevelCandidate` e no registro da leitura; nunca é
aplicado. Aproximações: a dívida do integral, os vents "fermenter-side" e um fator alterado no meio do lote
não entram. Editar o ajuste na página Counters apaga o candidato (e desliga a correção dos gráficos).

## Gráficos

Cada ponto do histórico (`docs/graph-history.md`, formato PGH2) guarda e_L(t) e o ajuste em vigor a(t). Até
a hora da última leitura, as linhas de SG e ABV são **substituídas** (não há linha extra) pelas corrigidas
com o candidato:

```
ΔP(t) = k · e_L(t) − a(t)        k = F_cand / F_leitura − 1
SG'   = SG + (dSG/dP) · ΔP       ABV' = ABV + (dABV/dP) · ΔP
```

O erro do modelo de fluxo cresce com o CO2 ventado, e na leitura `k · e_L = a`, então a linha não tem degrau.
Depois da última leitura os pontos ficam como gravados (já com o ajuste). As inclinações são uma só, no
estado atual (diferença central de ±0,01 mol/L): no bench o erro contra o recálculo exato fica em 0,02
ponto. Sem candidato válido (fora de 0,5–1,5, ou vazio), sem correção; pontos PGH1 (sem e_L) e sintéticos
ficam como estão.

- Web `/graphs` e TFT: a correção é feita na leitura (CSV e snapshot da TFT). A TFT refaz o snapshot
  quando chega uma leitura ou muda o candidato.
- CSV: `SG` e `ABV_percent` corrigidos; no fim, `SGStored`, `ABVStored`, `VentFlow_mol_L` e
  `CO2Adjust_mol_L`.
- `/graphs/meta.json` traz `readings` ([hora, SG medida]); o gráfico Attenuation as desenha como pontos.
- Nuvem: fase seguinte (item 7), com os mesmos dados por ponto.

## Registro

Blob `sgReadings` em pvt_counters (até 16 leituras de 37 bytes; cheio, sai a mais antiga): hora, SG
medida, SG calculada antes, ajuste antes e depois (mol/L), e_L, volume, fator e candidato, modo. A página
`/sg` mostra o registro.

## Logs

- **Task**: uma linha "SG" (outcome "registered") por leitura, com as colunas `SGMeasured`, `SGBefore`,
  `CO2AdjustMols` (novo ajuste × volume), `CO2AdjustPrevMols` e `FlowLevelFactorCandidate` (no fim;
  vazias nas outras linhas).
- **Cold**: `CO2MolsAdjust` depois de `CO2MolsEjected`.
- **Relief**: `CO2AdjustMols` depois de `TotalCO2Mols` (que continua sem o ajuste).

## Estatísticas

Linha "CO2 adjustment" (mol e g) depois de "CO2 vented" na página 2 do dashboard web e da aba STAT da TFT
(chave `co2Adjust` em `/dashboard/status.json`; o espaço entre "Total reliefs" e a linha das unidades saiu
para caber). A nuvem é a fase seguinte.
