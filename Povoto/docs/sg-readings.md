# Leituras de SG

Implementação: `src/SGReadings.cpp` (página `/sg`, botão "SG reading" na página Tasks, "SG reading
(pending)" com uma leitura aberta). Bench da inversão: `python tests/extract_bench.py`.

## O que faz

O operador coleta uma amostra e, depois de medi-la, digita a SG (amostra **desgaseificada**, SG 20/20
corrigida para 20 °C). O firmware calcula o **ajuste de CO2** do lote: o CO2 a somar ao integral de CO2
produzido para que a SG calculada (`docs/extract.md`) no momento da coleta dê a SG medida. O ajuste segue o lote e entra na SG, no ABV, no Brewfather, na nuvem e
nas regras ("SG ≤" pode disparar no degrau do registro; aceito). A taxa gCO2/L/d não muda: o ajuste é
constante.

- Permitido em **Fermenting** e em **Conditioning** (a FG costuma ser medida já em Conditioning).
- Cada leitura **substitui** o ajuste: `a = P_m − P_c`, onde P_c é o integral (`CO2MolsProducedPerLiter`)
  no início da coleta e P_m o CO2 que dá a SG medida. Uma leitura errada se corrige com outra leitura; para remover o ajuste,
  campo "CO2 Adjustment Per Liter" da página Counters = 0.
- O ajuste é por litro da mistura (`co2AdjustPerLiter`, mol/L) e é diluído pelas adições como o
  integral. Em mol, nos logs e nas estatísticas: `a × V_ref` (docs/volume-rebase.md).
- **Rebase do volume** (docs/volume-rebase.md): a última leitura registrada continua exata. O CO2 da
  coleta é refeito com o volume novo e o ajuste fica com a diferença; um erro do volume ou do nível de
  vazão só pesa depois da última leitura.
- Não mexe no `flowLevelFactor` nem no pool de açúcar das adições (Q): o ajuste não muda o excesso de CO2
  já realizado dos açúcares adicionados (aproximação).

## Estados

Uma leitura de cada vez, sempre a última do registro (`SGReadingEntry_t.state`, gravado a cada passo):

1. **Coleta** ("Start sample collection"): guarda a hora e o estado do CO2 (SG calculada, integral, e_L,
   ajuste em vigor, fator, `additionDilution`). Em Fermenting abre a task **SG sample**: um Dump com outro
   nome (recálculo do headspace e do volume pela queda de pressão, janela Dump no integral, volume e contagem
   de dumps, linha "SG sample" no log Task); recusada com outra task correndo. Em Conditioning (tasks
   desligadas) só marca a hora.
2. **Pendente** ("Sample collected", "Task completed" na TFT ou timeout da task): espera a SG. Na grade da
   página a linha fica "pending"; sair e voltar mantém o estado, também depois de um reboot (uma coleta
   interrompida pelo reboot vira pendente).
3. **Registrada**: ao digitar a SG. Só então o ajuste muda.

"Cancel measurement" (coleta ou pendente) tira a leitura da grade: na coleta em Fermenting cancela a task
(como o Cancel de um Dump: sem recálculo); senão grava uma linha "SG" cancelled. Outra task iniciada
durante a coleta também a cancela. A TFT mostra a task como "SG sample" e, ao concluí-la, o QR de `/sg`.

Adições entre a coleta e o registro diluem o integral e o e_L guardados pela razão de `additionDilution`;
a inversão usa as entradas atuais (aproximação).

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

F é o fator configurado na coleta e e_L o da coleta. Vazio (NAN) com e_L < 0,05 mol/L (≈ 2,2 g/L: no início do lote o erro da leitura
é amplificado) ou F_cand ≤ 0. Fica em `CountersData.flowLevelCandidate` e no registro da leitura; nunca é
aplicado (nem nos gráficos). Aproximações: a dívida do integral, os vents "fermenter-side" e um fator
alterado no meio do lote não entram.

**Com o rebase do volume a fórmula precisa mudar** (não implementado): ela supõe que só o CO2 ventado
escala com o fator. Com V_ref vindo do vent (V_ref = FMTVolume − Vh, e o Vh aparente também escala com
o fator), o CO2 por litro varia ≈ (1 + Vh/V) vezes mais, e F_cand sairia exagerado. Se um dia o fator for
calibrado pela SG, o candidato deve ser resolvido junto com V_ref (busca numérica: o CO2 por litro na
coleta, com o ventado, o Vh e V_ref refeitos para F, igual a P_m).

## Gráficos

As linhas de SG e ABV são **substituídas** (não há linha extra) pelas corrigidas. Cada leitura tem um
fator sobre a queda desde a OG (`BatchData.batchOG`):

```
f_i  = (OG − SG medida) / (OG − SG calculada antes)
SG'  = OG − (OG − SG) · Π f_i        ABV' = ABV · Π f_i
```

O produto é das leituras registradas depois do ponto (hora do ponto < hora em que a SG foi digitada:
também os pontos entre a coleta e o registro trazem o ajuste antigo). Depois da última leitura os pontos
ficam como gravados (já com o ajuste); antes da primeira de duas leituras valem os dois fatores, e a linha
não tem degrau, porque os pontos gravados entre elas já trazem o ajuste da primeira. f_i = 1 (leitura ignorada) com OG − SG antes
< 0,002 ou f fora de 0,5–1,5. Pontos sintéticos ficam como estão.

Aproximação: a correção é proporcional à queda inteira, inclusive ao CO2 dissolvido e do headspace, que não
dependem do modelo de fluxo; adições mudam a OG efetiva e o trecho com adição fica menos preciso. Bench (fluxo
contando 5% a menos): erro máximo contra a SG verdadeira de 0,25 ponto com uma leitura no fim, 0,55–0,82 com
outra a 60% do lote; degrau na leitura de 0,03 ponto. Editar o ajuste na página Counters não muda os fatores.

- Web `/graphs` e TFT: a correção é feita na leitura (CSV e snapshot da TFT). A TFT refaz o snapshot
  quando chega uma leitura.
- CSV: `SG` e `ABV_percent` corrigidos; no fim, `SGStored` e `ABVStored`.
- `/graphs/meta.json` traz `readings` ([hora da coleta, SG medida], só registradas); o gráfico
  Attenuation as desenha como pontos.
- Nuvem: a mesma conta, com as leituras recebidas no estado do batch (`docs/cloud-log.md`).

## Registro

Blob `sgReadings` em pvt_counters (até 16 leituras de 50 bytes; cheio, sai a mais antiga): hora da
coleta e do registro, estado, SG medida, SG calculada, integral, ajuste antes e depois (mol/L), e_L,
`additionDilution`, volume, fator e candidato, modo. A página `/sg` mostra o registro.

## Logs

- **Task**: em Fermenting, a linha "SG sample" da coleta (a de um Dump). Ao registrar, uma linha "SG"
  (outcome "registered", da coleta ao registro) com as colunas `SGMeasured`, `SGBefore`, `CO2AdjustMols`
  (novo ajuste × volume), `CO2AdjustPrevMols` e `FlowLevelFactorCandidate` (no fim; vazias nas outras
  linhas); ao cancelar uma pendente, "SG" cancelled.
- **Cold**: `CO2MolsAdjust` depois de `CO2MolsEjected`.
- **Relief**: `CO2AdjustMols` depois de `TotalCO2Mols` (que continua sem o ajuste).

## Estatísticas

Linha "CO2 adjustment" (mol e g) depois de "CO2 vented" na página 2 do dashboard web e da aba STAT da TFT
(chave `co2Adjust` em `/dashboard/status.json`; o espaço entre "Total reliefs" e a linha das unidades saiu
para caber). Na nuvem, do `ma` do estado do batch.
