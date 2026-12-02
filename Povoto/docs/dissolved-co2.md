# CO2 dissolvido: estados e cálculo

Implementação em `src/PressureControl.cpp` (bloco `CO2DissolvedState`, `recomputeDissolvedCO2MolsFromCurrentState()`, `gasPhaseCO2Rate()`). Bench: `python tests/dissolved_co2_bench.py`.

O CO2 dissolvido (`CountersData.CO2InSolution`, D) entra no balanço que dá a densidade e o gCO2/L/d:

```
total = totalMolsEjected + CO2InSolution + headSpaceCO2Mols
```

A fase gasosa medida é `G = totalMolsEjected + headSpaceCO2Mols` (`gasPhaseCO2Mols()`), que não depende do modelo de D. H é o equilíbrio de Henry de `CO2DissolvedMols(P, SG, T, volume)`.

O Henry usa a **pressão parcial do CO2**, `P_abs·(1 − y)`, com P_abs = P + Patm e `y` a fração de vapor de água e etanol do gás saturado, pela mesma função do vent (`VentModel::ventVaporFraction`, `docs/vent.md` seção 4; T do líquido e `beerABV`). Isso reduz H em 1–2% (≈0,1–0,25 mol em 100 L, ~0,05–0,1 ponto de SG, quase constante no lote). Desde 02/12/2026 também se desconta o **ar do enchimento** ainda no headspace: `p_CO2 = P_abs·(1 − y) − P_ar` (docs/vent.md, seção 4). No lote de 29/11 o Henry com o headspace tomado como CO2 puro dava 1,462 mol na primeira linha, num mosto fervido sem CO2; esse valor entrou na linha de base do integral e a produção ficou ~1,46 mol abaixo (~1,5 ponto de SG). Agora o dissolvido começa perto de zero. O volume é o V_ref (docs/volume-rebase.md). A troca de firmware deve ser feita entre lotes: no equilíbrio o dissolvido desce em 30 min, enquanto o buffer de Henry restaurado se renova.

## 1. Estados

| Valor (`co2Mode`) | Estado | Rótulo no log | D |
|---|---|---|---|
| 2 | inicial | `initial` | Henry médio de 30 min (seção 2a) |
| 1 | equilíbrio | `immediate` | Henry médio de 30 min (seção 2a) |
| 0 | half-life | `half-life` | híbrido pela medição (seção 3) |
| 3 | half-life armado | `half-life-armed` | igual ao half-life; volta ao equilíbrio mais fácil |

Os valores 0 e 1 mantêm o significado da versão anterior (um aparelho atualizado no meio do lote continua no mesmo modo). Um lote novo começa em 2.

## 2. Transições

| De | Para | Condição |
|---|---|---|
| inicial | equilíbrio | ≥ 3 reliefs em Fermenting |
| equilíbrio | half-life | taxa da fase gasosa < 0,3 g/L/d por **3 h** ininterruptas |
| half-life | equilíbrio | taxa > 0,5 g/L/d por **6 h** ininterruptas |
| half-life | armado | adição com extrato registrada (página `/additions`, `docs/additions.md`) |
| armado | equilíbrio | taxa > 0,3 g/L/d por **1 h** ininterrupta |
| armado | half-life | 7 dias desde o armado (época NTP em `co2ArmedAt`; sem NTP, espera) |

Uma nova adição no estado armado renova os 7 dias. No equilíbrio ou no inicial, a adição não muda nada (já há geração).

"Ininterrupta": qualquer amostra fora da condição, ou sem decisão, reinicia a contagem. Na dúvida, o estado não muda.

**Taxa da fase gasosa** (`gasPhaseCO2Rate()`): a mesma janela e a mesma média nas pontas do gCO2/L/d (docs/gco2-rate.md), aplicadas a G em vez do total. Sem decisão (NAN) quando:
- há menos de 60 amostras (~1 h depois do boot);
- há uma task aberta, ou a última terminou há menos de 80 min (janela + 10 min);
- alguma amostra da janela tem um degrau externo: G subiu mais que o equivalente a 50 g/L/d em uma amostra sem relief (gás injetado fora de uma task);
- volume de cerveja inválido.

Fora de Fermenting não há decisão; no Conditioning o estado fica congelado (docs/conditioning.md). Calibração com os lotes 159 e 160: na fermentação ativa a taxa fica muito acima de 0,5; no fim do 159 o half-life entra em 14/09 03:26 e nenhuma sequência > 0,5 passou de 73 min até o fim do lote (dry hops, dynamic hops, cold crash), longe das 6 h. Os reboots do 160, que no critério antigo derrubavam o modo para half-life por ~30 min, não mudam o estado.

## 2a. Dissolvido nos estados inicial e equilíbrio

```
D = média, nas amostras de 60 s dos últimos 30 min, de Henry na pressão e na temperatura de cada amostra
```

No ciclo de relief a média do dente de serra é constante; numa subida ou descida de pressão, ou numa mudança de temperatura, ela acompanha. A troca de CO2 entre a cerveja e o gás não é modelada:

- O gCO2/L/d é o saldo de CO2 liberado pela cerveja (docs/gco2-rate.md), medido, sem o dissolvido.
- No SG, a transição dá um erro temporário: numa subida de pressão ou num resfriamento a cerveja absorve devagar e o modelo conta antes; o erro se desfaz quando a cerveja volta ao equilíbrio (bench: +0,47 pt no pior momento de uma subida de 0,8 para 1,5 bar a 8,6 g/L/d, de volta ao nível anterior 10 h depois).

**Histórico** (lote 160, 30/09): o equilíbrio usava Henry no limiar de relief (setpoint/√f), que saltava quando o setpoint mudava (+4,29 mol às 12:18, −1,9 pt de SG). Depois foram testados Henry instantâneo (a produção parecia triplicar durante uma subida), um modelo de supersaturação x = τs·F (acertou a subida com a fermentação forte, errou a com ela fraca: 7,5 contra ~2,5 g/L/d) e um atraso de 2 h (acertou as duas, mas com só dois eventos). Estimar a produção durante as transições exigiria um parâmetro que varia com a atividade e que o Povoto não mede; por isso a taxa passou a ser o saldo liberado pela cerveja, com a transição sinalizada.

## 3. Half-life híbrido

Sem geração confirmada, D só muda com a fase gasosa medida, limitado por H na pressão atual:

- **G sobe** (ΔG > 0): o gás sai primeiro do excesso do líquido, `liberado = min(ΔG, max(0, D − H))`, `D −= liberado`. O resto é produção.
- **G cai** (ΔG < 0): o gás vai para o líquido até o equilíbrio, `D += min(−ΔG, max(0, H − D))`. O resto é dívida (no `CO2MolsProducedPerLiter`).

Consequências:
- Cold crash: a queda de G é absorvida (H sobe com o frio), não aparece como consumo. No 159, o artefato do cold crash cai de +1,84 mol (0,8 pt, como no firmware antigo) para ~0.
- Hop creep: com D ≈ H, a geração lenta aparece em G e é contada. No bench, 94% de 0,2 g/L/d em 5 dias.
- Não há meia-vida: a velocidade vem da medição. O antigo `FMTData.co2TransferTime` foi removido (a chave `co2TransferTime` fica esquecida no NVS, sem efeito).

**Banda morta:** variações de G menores que 0,05 mol em relação à baseline são ignoradas (a baseline fica). Sem ela, a oscilação de G (ciclos de frio: o gás do headspace muda de temperatura mais que a cerveja; ruído do sensor) vira uma catraca: cada queda é absorvida e cada subida é contada como produção. No bench, +0,39 pt espúrios em 3 dias sem a banda; ~0 com ela. 0,05 mol ≈ 0,02 pt em 100 L.

**Baseline de G inválida** (a próxima amostra só define a baseline): nos 2 primeiros minutos depois do boot, na troca de estado, no restore dos contadores (reboot ou edição na página Counters) e quando o headspace aplicado muda (o `headSpaceCO2Mols` é recalculado com outro volume, não é movimento de gás).

## 4. Tasks

| Task | No half-life / armado |
|---|---|
| Addition (3, antiga Liquid), Dry hopping (4), Dynamic hopping (5), inclusive a janela de nucleação | todo gás que aparece sai do líquido: `D −= ΔG` até 0 (a nucleação libera CO2 dissolvido, não é produção); se G cai, a absorção vai até H. Depois da janela, a seção 3. Na Addition, o registro da adição devolve a compressão (abaixo). |
| Dump (1) | D fica parado (G é lido com o headspace antigo até o fim); no fim, D é escalado pelo volume de cerveja depois/antes (`scaleDissolvedCO2ForBeerVolume()`), com rebase do buffer do gCO2 |
| Gas (2) | D segue a seção 3 (sai de D só o gás acima de H; se G cai, a absorção vai até H), também durante a janela de nucleação (30 min por padrão: a janela vale para Gas, Addition, Dry hopping e Dynamic hopping). Não é a regra da lupulagem: o gás que aparece pode ser o injetado. Antes D ficava parado, e o gás injetado que se dissolvia na janela ficava fora de D e voltava como produção. |

Nos estados de equilíbrio e inicial, D segue Henry durante as tasks, como antes. No Dump, as amostras de Henry
(tiradas com o volume antigo) também são escaladas, e a média de 30 min cai de uma vez.

**Dump e Gas na produção de CO2.** As duas tasks mudam o total por motivos que não são produção: o Dump
retira cerveja com o CO2 dissolvido, a Gas purga ou injeta gás sem medir. Enquanto a janela delas está aberta
(na Gas, até o fim da janela de nucleação), a integral da produção (`updateCO2MolsProducedPerLiter()`) não
conta a variação de G; também não conta a de D no half-life e no armado (lá D só se move contra G), mas conta
no equilíbrio e no inicial (D é Henry, e a pressão voltando desfaz). O CO2 dissolvido que sai no Dump é tirado
da baseline da integral: não vira dívida. Cada início e fim de janela amostra a integral na hora, sem esperar
os 30 s (`co2ProducedTaskChange()`). Não há snapshot nem nada persistido: a task some num reboot, e a baseline
recomeça. A produção real durante a janela é descartada.

Por que, no equilíbrio, D conta na janela (em vez de congelar o total): no equilíbrio D é Henry, função da
pressão. Congelar o total só acerta quando a troca gás–líquido termina dentro da janela (dessorção rápida
depois de uma purga). Quando a troca continua depois da janela (constante de ~2 h medida no lote 160), o salto
de Henry descartado na janela volta depois como dívida ou crédito, do tamanho de kH·V·ΔP. Contando D, o erro
fica limitado à troca que acontece dentro da janela. Bench (100 L a 20 °C; erro com a dívida que sobra):

| Gas no equilíbrio | G congelado, D conta | Total congelado | Antes |
|---|---|---|---|
| Purga de 0,8 mol, 5 g/L/d, dessorção rápida (0,1 h) | −0,17 pt | +0,04 pt | −0,23 pt |
| Purga de 0,8 mol, 5 g/L/d, troca de 2 h | −0,14 pt | +0,41 pt | −0,23 pt |
| Injeção de 1,3 mol, 5 g/L/d, troca de 2 h | +0,34 pt | −1,01 pt | +0,70 pt |
| Injeção de 1,3 mol em repouso, dissolução lenta (24 h) | +0,04 pt | −1,67 pt | +0,58 pt |

Na purga com dessorção rápida, a perda de "G congelado" é kH·V·ΔP com o ΔP que sobra depois da dessorção: a
queda de D vira dívida, e o gás dessorvido sobe G, que está congelado. Como a dessorção rápida devolve quase
toda a pressão, o ΔP que sobra é pequeno.

Bench (`tests/dissolved_co2_bench.py`, seção 16; erro na produção por litro, já descontada a produção da janela;
"antes" entre parênteses):

| Caso | Erro |
|---|---|
| Dump de 0,4 L, 60 L a 2 °C e 1,9 bar, half-life sem produção | +0,023 pt (0, mas dívida de 0,052 mol que a produção futura paga) |
| Dump de 0,4 L, equilíbrio a 5 g/L/d | +0,012 pt (−0,038 pt) |
| Purga de 0,8 mol, half-life, 100 L a 20 °C, sem produção | +0,019 pt (0, mas dívida de 0,353 mol) |
| Injeção de 1,3 mol, half-life, sem produção / com 0,3 g/L/d | +0,022 / +0,020 pt (+0,562 / +0,582 pt) |

O resto no half-life (~0,02 pt) é a zona morta de 0,05 mol: o gás que sai da cerveja depois da queda de pressão
fica abaixo dela e é contado. A janela terminando entre duas amostras: +0,017 pt; sem a amostra na fronteira
o degrau entraria na amostra seguinte (+0,043 pt).

Log Task: coluna `CO2NotCounted`, a variação não contada até o fim da task. Na Gas, ela não inclui a janela de
nucleação: a linha é enviada 10 min depois do fim da task, antes de a janela acabar. O valor da janela inteira
sai no Serial: `[CO2 TASK] Dump|Gas window: <mol> not counted`, no fim da janela.

**Addition: nucleação e compressão.** Açúcar, fruta, mel e outros materiais são núcleos, como o lúpulo. Antes,
a Addition deixava D parado e o CO2 liberado entrava duas vezes no total (no gás e em D). Há ainda a
compressão: o líquido entra com o fermentador fechado, a pressão sobe sem gás novo, e o G calculado com o
headspace antigo lê a subida como gás (`P·Vₐ/RT`, ≈ 0,4 mol para 5 L em 30 L de headspace a ~1 bar). Na janela,
essa subida sai de D como a nucleação, e o total fica constante. Ao registrar a adição com o headspace
provisório `H − Vₐ` (`shiftHeadspaceForAddition()`, docs/additions.md), o CO2 do headspace cai exatamente
desse gás, que volta para D; a baseline de G é deslocada pelo mesmo salto e continua válida, então o total
não salta. Desfazer a adição (com o headspace restaurado) faz o inverso. Só no half-life e no armado.

A escolha "todo gás sai do líquido" (e não só o acima de Henry): o líquido adicionado entra sem CO2 e a
mistura fica abaixo de Henry, então a regra do half-life contaria toda a nucleação como produção. A produção
real na janela é pequena: no half-life fica abaixo de 0,3 g/L/d (0,019 mol em 40 min em 100 L; 0,063 mol a
1 g/L/d), e o açúcar adicionado ainda passa pela latência da levedura.

Bench (100 L, headspace 30 L, 20 °C, sem produção; integral do CO2 produzido depois de 2 dias): 4,78 L de
purê sem CO2 com 0,27 mol de nucleação, +0,476 mol (+0,20 pt) creditados antes, 0 agora; 10 L de água,
+1,0 mol (+0,40 pt) antes, 0 agora. O erro de antes aparecia na integral (a subida da compressão era
creditada e a queda no registro virava dívida, que só a produção futura paga), não no total.

Limitações: sem registro, ou registrado depois de um relief que mediu o headspace (sem o headspace
provisório), a compressão fica em D (≈ −0,44 mol em 5 L) até a volta ao equilíbrio; a SG não é afetada,
mas a primeira produção desse tamanho paga a dívida da reconvergência do headspace. Adição sem task: como
antes (o gás da compressão conta como produção). Vent pela válvula aberta à mão (Control → Valve Open)
durante a task não é contado: a queda de G vai para D até H; use "Relief once".

Reliefs abertos durante qualquer task (inclusive a janela de nucleação) não medem o headspace: nem a EMA nem a média de 24 h. Status `skipped_task_window` no log Relief.

Nucleação mais longa que a janela: o que sai depois da janela, com D < H, conta como produção e volta como dívida quando o gás é reabsorvido. No bench (0,27 mol em 90 min, janela de 40 min): +0,06 pt no pico, transitório.

## 5. Persistência

- As 30 amostras de Henry são restauradas do LittleFS num boot rápido (docs/gco2-rate.md, seção 4), e o dissolvido continua igual; sem o arquivo, o dissolvido usa Henry na pressão atual até a primeira amostra (2 min).

- `CountersData.co2DissolvedMode` (chave `co2Mode`, 0..3; outro valor lido vira 2) é gravado a cada troca de estado.
- `CountersData.co2ArmedAt` (chave `co2ArmedAt`): época NTP local do armado; 0 fora do armado ou armado sem NTP (é preenchido na primeira hora NTP válida).
- Depois de um reboot o estado volta igual; o buffer da taxa recomeça (1 h sem decisão) e as contagens de tempo recomeçam.
- **Intervenção manual**: página **Counters** (`/counters`, seção "States"), campo "Dissolved CO2 state". Usa o mesmo caminho das transições automáticas (`setCO2DissolvedState(..., "manual")`): grava, marca a hora do armado, invalida a baseline do gás e, ao entrar no equilíbrio, faz o rebase do buffer do gCO2. O estado escolhido vale até os critérios automáticos o mudarem (por exemplo, equilíbrio escolhido à mão com taxa < 0,3 volta a half-life em 3 h).

## 6. Logs e status

- Cold `DissolvedCO2Mode`: rótulo do estado. `DissolvedCO2CriteriaState`: `generating` / `between` / `idle` / `no-decision` (os tempos da condição saíram do log; o /getstatus ainda mostra).
- Cold `GasCO2Rate`: taxa da fase gasosa, vazia sem decisão.
- As colunas dos critérios antigos (`CO2WithReliefsState`, `CO2WithReliefsElapsedMillis`, `CO2WithoutReliefsState`, `Pressure10MinAgo`) saíram do Cold em 2026-10-09.
- Serial: `[CO2 STATE] de -> para (motivo)`, `[CO2 REBASE]`, `[CO2 DUMP]` (com o estado), `[CO2 TASK]` (fim da janela de Dump ou Gas).
- `/getstatus`: `CO2 dissolved estimation: <estado>; gas-phase rate <taxa> g/L/d (<decisão>) for <min> / <min> min`.

## 7. Limitações conhecidas

- Gás injetado fora de uma task, com D < H, conta como produção no half-life (no 159, 28/09: +0,8 mol). A taxa ignora o degrau, mas o balanço não. Use a task Gas.
- Dump e Gas (seção 4): a produção real durante a janela é descartada; na Gas, a janela de nucleação inteira
  (~0,1 g/L em 30 min a 5 g/L/d).
- Gas no equilíbrio: o modelo toma a troca gás–líquido como imediata (D = Henry). A troca real que acontece
  dentro da janela passa por G, que está congelado, e não aparece em D; depois da janela, ela aparece na
  integral. No bench (100 L a 20 °C, 5 g/L/d): injeção de 1,3 mol com troca de 2 h +0,34 pt (antes +0,70);
  purga de 0,8 mol −0,14 pt com troca de 2 h e −0,17 pt com dessorção rápida (antes −0,23). Limitação do
  modelo de equilíbrio, não da task. Comparação com congelar o total: seção 4.
- Purga no half-life com produção: a cerveja volta a Henry com CO2 produzido que o half-life não vê (ele só
  enxerga G). No bench, 0,8 mol a 0,3 g/L/d: −0,20 pt (antes −0,41). O mesmo vale para qualquer queda de
  pressão no half-life.
- O ar do enchimento é acompanhado supondo o headspace bem misturado (cada vent tira a mesma fração de todo gás). Estratificação (CO2 mais denso perto do líquido) não é modelada; o teste é o Vh aparente corrigido ficar plano ao longo da purga (docs/vent.md, seção 5).
- Os limiares do armado (0,3 por 1 h) não têm dados de calibração: nenhum lote registrou adição de fermentáveis. Com hop creep, 0,3 por 1 h pode ser atingido sem refermentação (no 159 houve sequências > 0,5 de até 73 min); o custo é voltar ao equilíbrio (Henry no limiar), que foi o comportamento de sempre durante a fermentação.

## 8. Estimativa da janela de nucleação

Código: `include/NucleationEstimate.h` (núcleo puro, espelho `tests/nucleation_estimate.py`) e
`src/NucleationEstimate.cpp` (tasks, eventos). **Só registro**: o firmware nunca altera
`nucleationWindow`; quem decide o valor é o operador, olhando os eventos.

- **Padrão**: `nucleationWindow` = **30 min** (era 5). Placas com a chave NVS `nucleation` gravada
  mantêm o valor gravado (sem migração). Não há faixa de validação do campo (página Calibration:
  `min=0`, `step=1`, sem máximo; o restore do backup lê o inteiro sem checar faixa).
- **A janela vale para quatro tasks**: as que chamam `endTask(FMTData.nucleationWindow)` — Gas, Addition,
  Dry hopping e Dynamic hopping. Com 30 min, Gas fica 30 min com D parado, e a Addition 30 min com a regra
  da lupulagem (seção 4); nas quatro o headspace não é medido. A estimativa roda **só** para Dry hopping (4)
  e Dynamic hopping (5): depois de uma adição, G mistura a nucleação com a absorção pelo líquido adicionado
  sem CO2 (`H·Vₐ/V`, ≈ 0,34 mol em 4,78 L, τ ≈ 2 h, do tamanho da nucleação e com o sinal oposto), e o
  critério dos blocos não separa as duas.
- **Grandeza**: a fase gasosa `G = totalMolsEjected + headSpaceCO2Mols` (`gasPhaseCO2Mols()`, a mesma do
  `GasCO2Rate`): subida de pressão mais mols ventados. Não é a SG nem o resultado do modelo de D.
  (Atualizações do volume do headspace somam saltos em G, como no `GasCO2Rate`: entram no σ da referência.)
- **Sem buffer próprio**:
  - **Referência**, no início da task: reta de mínimos quadrados de G sobre todo o `co2EvolutionHistory`
    (71 amostras de 60 s, ~70 min; mesmo molde de `co2BufferTailSlope()`, com o buffer inteiro). Guarda a
    inclinação (taxa de referência, mol/s) e o σ dos resíduos. Exige ≥ 60 amostras, nenhuma com
    `externalStep` e nenhuma task (qualquer tipo, inclusive o Dump e a janela de repouso) desde a primeira
    amostra do buffer; senão, `no baseline`. A task é vista pelo início dela na fila de eventos (um Dump
    curto cabe entre duas amostras) e por `taskWindowType` em cada amostra; o registro fica só na RAM (um
    reboot o perde, e o buffer restaurado pode trazer uma task de antes do reboot). Caso do lote 159: dump
    de 0,33 L 55 min antes do dry hop, a dessorção dobrou a subida e contaminou a reta. A referência é de
    ~70 min, não de 1–2 h.
  - **Observação**: do fim da task até 3 h depois, em 18 blocos de 10 min. Excesso do bloco =
    ΔG do bloco − inclinação × duração do bloco. Guarda os 18 blocos (18 floats) e o excesso durante a task
    (ΔG da task − inclinação × duração). Nada é gravado na flash durante a observação (só o marcador
    "pendente" `pvt_nucl/pend`, 1 byte, gravado ao começar e apagado ao terminar, que permite ao boot
    seguinte registrar `interrupted (reboot)`). RAM do estimador: ~150 bytes; a fila de eventos das tasks,
    96 bytes.
  - **Ruído de um bloco**: `σ_bloco = √2 · σ` dos resíduos (a diferença de duas leituras de G).
- **Janela estimada**: o fim do primeiro bloco j, contado do fim da task e depois do maior bloco (antes
  dele ainda não houve nucleação), a partir do qual G volta a seguir uma reta (`settleIndex()`):
  - **a reta de referência** (`SettledOn=reference`): **3 blocos seguidos** com excesso
    < `max(10% do maior bloco, 2·σ_bloco)`;
  - **uma reta nova** (`SettledOn=new rate`, hop creep): todos os blocos de j ao último a menos de
    `max(10% do maior bloco, 3·σ_bloco)` da média deles, tendência (mínimos quadrados, ao longo do trecho)
    abaixo da metade desse limite (uma cauda ainda caindo não é reta) e média pelo menos o limite do
    primeiro critério longe de zero (perto da reta de referência só o primeiro critério vale, e a janela
    sem creep não muda).

  **Resolução de 10 min** (registrada como `ResolutionMin=10`). `PostTaskRate` (g/L/d) = referência +
  excesso médio dos blocos de j em diante: a taxa depois da janela (com hop creep, acima da referência).
  Limite visto no bench: com a troca líquido–gás de ~2 h do lote 160, um degrau de produção chega a G
  como uma subida de horas e não vira reta em 3 h (`not settled`); a reta nova só aparece quando o gás
  acompanha a produção dentro da observação.
- **Mols em excesso, três parcelas**: durante a task, dentro da janela configurada (contada do fim da
  task; o bloco que cruza o limite é dividido proporcionalmente) e depois da janela, até 3 h; ao lado da
  queda de D que o half-life aplicou na task e na janela (`ModelDissolvedDropMol`; 0 nos estados em que D
  segue Henry — por isso o `DissolvedCO2Mode` entra no registro: a janela só muda D no half-life e no
  armado). A parcela "depois da janela" acumula o desvio da reta de ~70 min extrapolada por até 3 h: o
  sinal e o tamanho dela dependem da tendência do fundo (no bench, −0,065 mol com a produção caindo); a
  de "durante a task" e "dentro da janela" são as que se comparam com a queda de D.
- **Flag de qualidade** (`Quality`, um só, nesta ordem de prioridade):
  1. `interrupted (<motivo>)`: reboot, outra task (uma nova de lupulagem encerra a anterior), mudança de
     setpoint de pressão ou temperatura (direto ou lento), mudança de modo, ou `externalStep` durante a
     observação;
  2. `no baseline (<motivo>)`: menos de 60 amostras, `externalStep` ou task na referência
     (`task in reference`) (sem observação);
  3. `vented`: pressão manométrica abaixo de 0,1 bar durante a task, o fermentador estava aberto (sem
     observação);
  4. `noisy baseline`: o maior bloco de excesso < **4·σ_bloco**;
  5. `not settled`: nenhum dos dois critérios da janela foi atingido em 3 h;
  6. `ok`.
  Só `ok` traz `EstimatedWindowMin`; nos outros ele é `n/a`.
- **Registro**: um evento de calibração por task, tipo `nucleation-estimate` (arquivo `/calevents.txt`,
  seção "Calibration events" da página, `/calibration/events.txt`; nenhum arquivo de log novo), com
  TaskType, TaskDurationMin, DissolvedCO2Mode, ConfiguredWindowMin, EstimatedWindowMin,
  ExcessMolDuringTask, ExcessMolInsideWindow, ExcessMolAfterWindow, ModelDissolvedDropMol,
  BaselineRate (g/L/d, a unidade do `GasCO2Rate`), BlockSigma (mol), PeakBlockExcess (mol), SettledOn
  (`reference`, `new rate` ou `n/a`), PostTaskRate (g/L/d), Quality, e ainda ObservedMin e ResolutionMin.
- **Página Calibration**, seção "Dissolved CO2 dynamics": a última estimativa (e o andamento da
  observação) abaixo do campo "Nucleation window", só informativa. O "Use" fica na aba Feedback
  ([feedback.md](feedback.md)): **mediana das últimas 5 estimativas `ok`** (no arquivo de eventos, entre
  lotes), com no mínimo 3; o firmware nunca aplica sozinho.
- **Threads**: as tasks terminam na task web; os ganchos só enfileiram o evento e o loop principal o
  trata na amostra de CO2 seguinte (até 60 s de atraso, usados como instantes da referência e do fim).
- **Bench**: `python tests/dissolved_co2_bench.py`, casos "nucleation estimate": 0,27 mol em 90 min sobre
  produção com tendência, fundo ruidoso, não assenta, interrompido, sem referência (buffer recém-iniciado
  e `externalStep`) e `vented`.
