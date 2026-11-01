# POVOTO – Especificação: adições de material (extrato, álcool, volume)

Versão 3 · 2026-11-01 (interface por material, prévia e conferência massa × volume) · Contexto: revisão do paper (seções 3.5 e 4.6), `docs/extract.md`,
`docs/dissolved-co2.md`. A versão 1 foi revista com o usuário (itens 1 a 8 da revisão de 01/11).

> Regras do repositório continuam valendo: preservar CRLF (exceto a lista LF); marcar o código novo com
> `[ADDITIONS]`. Gravação na placa autorizada pelo usuário em 01/11/2026 para esta implementação.

## 1. Motivação

Antes, o operador digitava `BatchData.addedPlato` (página Batch), **somado** ao extrato original:
`OE = SGToApparentPlato(OG) + addedPlato`. Isso só é exato quando o volume adicionado é desprezível:

- °P é fração mássica e não se soma entre volumes;
- o CO₂ produzido é acumulado **por litro** (`CountersData.CO2MolsProducedPerLiter`), e uma adição de
  volume dilui também o que já foi produzido por litro;
- o operador tinha de converter sozinho o que adicionou para o "referencial" do lote.

Não havia como registrar adição de álcool (por exemplo, vodka), que altera o ABV e a densidade.

A proposta: o operador registra **o que entrou** (volume, extrato, álcool) e o Povoto faz o balanço de
massa. `addedPlato` é removido (sem migração: não há lote em andamento com `addedPlato`; o valor gravado
na NVS é descartado).

## 2. Grandezas

Todas as grandezas "por litro" se referem a **um litro da mistura atual** (cerveja + adições), o mesmo
referencial em que `CO2MolsProducedPerLiter` já é acumulado.

| Símbolo | Campo (`CountersData`) | Chave NVS (`pvt_counters`) | Unidade | Significado |
|---|---|---|---|---|
| **c** | `CO2MolsProducedPerLiter` (já existe) | `co2MolsPerLiter` | mol/L | CO₂ produzido desde o início do lote |
| **D** | `additionDilution` | `addDilution` | – | diluição acumulada do mosto original (1 sem adições) |
| **A** | `addedExtractPerLiterG` | `addExtractGL` | g/L | extrato adicionado, já diluído pelas adições seguintes |
| **X** | `addedEthanolPerLiterG` | `addEthanolGL` | g/L | etanol adicionado (não produzido pela fermentação) |
| **P** | `addSugarPoolGL` | `addPoolGL` | g/L | açúcar adicionado ainda não fermentado (seção 5.2) |
| **Pₑ** | `addSugarPoolExcessGL` | `addPoolExcGL` | g/L | excesso equivalente de extrato que o pool ainda vai realizar |
| **Q** | `addCO2ExcessGL` | `addCO2ExcGL` | g/L | excesso equivalente de extrato já realizado (CO₂ "a mais" do açúcar) |

Todas `double`. Chaves com até 15 caracteres (limite da NVS). Valores no início do lote
(`resetCountersForNewBatch()`): `D = 1`, os demais 0. Sem a chave (primeiro boot do firmware): os mesmos
valores. `PVT_NVS_SCHEMA_VERSION` não muda (só chaves novas).

Extrato original equivalente:

```
E₀(OG) = 1000 · SG(OE₀) · 0,9982 · OE₀/100,  OE₀ = SGToApparentPlato(OG), SG(P) = ApparentPlatoToSG(P)
E      = E₀(OG) · D + A
```

Guardar **D** e **A** (e não E) mantém o cálculo correto se a OG for corrigida depois das adições.

## 3. Entrada do operador (somente interface web)

Página `/additions` (link nas páginas Batch e Tasks; encerrar uma task Liquid pela web leva direto a ela).
Sem TFT, sem comando cloud e sem SideKick nesta versão. **Só em Fermenting**: nos outros modos a página
mostra o registro e recusa adições (antes de Fermenting o início do lote zeraria tudo: corrigir a OG; em
Conditioning o balanço está congelado).

Fluxo: **(1)** "What are you adding?": descrição (texto livre) e lista de materiais em quatro grupos;
**(2)** o formulário daquele material, só com os campos dele, com unidade e o valor padrão (Back volta à
lista mantendo a descrição); **(3)** "Preview" (nada é gravado): o que
foi digitado, `Vₐ` (digitado ou estimado pela massa), a conferência massa/volume, extrato e etanol
adicionados, volume da cerveja, `OE_eq`, SG e ABV antes → depois (calculados por
`estimateFermentation()` sobre uma cópia do estado), avisos; **(4)** "Confirm" (valida de novo e
enfileira) ou "Back". Massas em kg e volumes em L, com 3 casas.

### 3.1 Materiais

| Material | Obrigatório | Opcional | Extrato `S` | `Vₐ` sem volume digitado | Fator de CO₂ |
|---|---|---|---|---|---|
| Sucrose / candi sugar (solid) | massa | — | massa · 1,00 | massa · 0,62 | 1,067 |
| Dextrose (monohydrate) | massa | — | massa · 0,909 | massa · 0,65 | 1,014 |
| Dry malt extract (DME) | massa | — | massa · 0,97 | massa · 0,62 | 1,000 |
| Lactose | massa | — | massa · 0,95 | massa · 0,63 | 1,000 (não fermenta) |
| Maltodextrin | massa | — | massa · 0,95 | massa · 0,62 | 1,000 (quase não fermenta) |
| Honey | massa | volume | massa · 0,80 | massa · 0,69 | 1,014 |
| Candi syrup | massa + Brix (79) | volume | massa · Brix/100 | massa · L(Brix) | 1,014 |
| Liquid malt extract (LME) | massa + Brix (80) | volume | idem | idem | 1,000 |
| Maple syrup | massa + Brix (67) | volume | idem | idem | 1,067 |
| Other syrup | massa + Brix | volume | idem | idem | 1,000 |
| Fruit (whole, puree, concentrate) | massa + Brix | volume | idem | idem | 1,014 |
| Wort | volume + densidade | massa | pela densidade | — | 1,000 |
| Juice or other fermentable liquid | volume + densidade | massa | pela densidade | — | 1,014 |
| Tincture or spirit | volume + ABV | açúcares (kg), massa | açúcares | — | 1,000 |
| Beer, wine or cider | volume + densidade + ABV | massa | pela densidade (Tabarié) | — | 1,000 |
| Water | volume | massa | 0 | — | — |
| Other | volume | extrato: combo None / SG / °P / kg e um valor; ABV | pela densidade, ou o kg | — | 1,000 |

- **Brix** (entre parênteses, o valor que vem preenchido e o operador confere no rótulo): candi syrup 79
  (78,5–80,5 Brix do xarope mais escuro, Williams Brewing; as lojas dão 1,032 PPG, que equivaleria a
  ~70%: por isso o campo vem preenchido mas é conferido); LME 80 (fichas Muntons, Briess e outras:
  79–82); xarope de bordo 67 (USDA Grade A: 66,0–68,9). Fruta e "other syrup" sem padrão (purês de
  8 a 24 Brix conforme a fruta; concentrado ≈ 64). A fruta usa o Brix e não a densidade: o densímetro
  não lê bem um purê, e o refratômetro ou a ficha técnica dão o Brix.
- **Densidade** (SG ou °P/°Brix do líquido): `S = Vₐ · 1000 · SG · 0,9982 · °P/100`,
  `°P = SGToApparentPlato(SG)`. Com ABV > 0 a leitura inclui o efeito do álcool: pelo princípio de
  Tabarié, `SG_extrato = SG − (SG_alc(w) − 1)`, `w = m_eth / (Vₐ · 1000 · SG · 0,9982)`.
- **Álcool**: `m_eth = Vₐ · 1000 · ABV/100 · 0,78924` g.
- Fator de CO₂ dos açúcares de fruta, mel, candi syrup e suco: o da glicose (hexoses).
- Descrição (primeira página): texto curto, até 23 caracteres; aspas e `<>&\` viram espaço.

### 3.2 Volume dissolvido

Volumes parciais específicos a diluição infinita: sacarose ≈ 211 cm³/mol → 0,62 L/kg; glicose
≈ 112 cm³/mol → 0,62 L/kg, e o monohidrato (90,9% de glicose + 9,1% de água) → 0,65 L/kg; maltose do DME
≈ 0,61 L/kg com 3% de água → 0,62 L/kg; mel (82% de açúcares + 18% de água) → 0,69 L/kg; lactose
monohidratada: volume molar aparente 224,7–226,4 cm³/mol a 25 °C (Sargent, Niederhauser & Woolley 2004,
J. Chem. Thermodyn. 36:603, dados do ThermoML) / 360,3 g/mol → 0,63 L/kg, com 95% de lactose;
maltodextrina: umidade ≤ 6% (fichas DE 10 de ADM, GPC, Tate & Lyle, Ingredion) → y 0,95, e volume como
a glicose (0,62, sem medição encontrada). Xarope e fruta de Brix `b`:
`L(b) = b/100 · 0,62 + (1 − b/100) / 0,9982` L/kg. O volume só entra no fator de diluição `f`; um erro de
5% em `Vₐ` de 0,6 L em 100 L é irrelevante. Com volume digitado (medido), ele é usado no lugar do
estimado.

### 3.3 Conferência massa × volume

Quando massa e volume são digitados, `ρ = massa/Vₐ` é comparada com a densidade esperada: mel 1/0,69;
xarope e fruta 1/L(Brix); líquido com densidade SG · 0,9982; água 0,9982; tintura: água-etanol (OIML)
pelo ABV mais os açúcares a 0,62 L/kg (ponto fixo). Diferença até 5% (fruta 10%, pela polpa e o ar):
passa; acima disso e até 15%: aviso na prévia; acima de 15%: recusa (provável erro de digitação). "Other"
não tem massa nem conferência. A razão `ρ/ρ_esperada` vai para o registro e o log.

### 3.4 Volume da cerveja antes da adição (V)

- `startLiquidTask()` grava `beerVolume`, `millis()` e `totalReliefCount` do início (só RAM).
- Se houve task Liquid nas últimas 24 h (desde o boot), `V` é o volume do início dela; senão, o
  `beerVolume` atual. A página mostra o V e a origem.
- Texto na página: abrir a task Liquid, fazer a adição, encerrar a task e então registrar.

## 4. O que o Povoto faz ao registrar uma adição

O pedido da página é validado e enfileirado; o `loop()` aplica (não há corrida com o acumulador de CO₂).
Com `V`, `Vₐ`, `S`, `m_eth` e o fator `k` do material:

```
f  = V / (V + Vₐ)
D ← D · f
A ← A · f + S     / (V + Vₐ)
X ← X · f + m_eth / (V + Vₐ)
c ← c · f
P ← P · f ;  Pₑ ← Pₑ · f ;  Q ← Q · f
se S > 0 e k ≠ 1:  P ← P + S/(V + Vₐ) ;  Pₑ ← Pₑ + S·(k − 1)/(V + Vₐ)
```

- `co2CorrectionDebt` e a referência do acumulador **não** mudam; `CO2InSolution` (mols absolutos) também
  não.
- **Headspace provisório**: se `V` veio de uma task Liquid e nenhum relief aconteceu desde o início dela,
  o headspace aplicado passa a `H − Vₐ` (pelo mesmo caminho do EMA, que invalida a referência do gás);
  assim o volume e o CO₂ do headspace já usam a mistura. Com reliefs no meio, o EMA já começou a
  reconvergir e nada é mudado. Sem task Liquid: a média de 24 h do headspace é limpa (como no fim da task
  Liquid) e o EMA reconverge sozinho.
- Se `S > 0`: `notifyFermentablesAdded()` (estado armado do CO₂ dissolvido, `docs/dissolved-co2.md`).
- Persistir (`writeCountersDataToNIV()` e o registro), linha no log Task (seção 6) e `[ADDITIONS] ...` no
  Serial.
- Validar: modo Fermenting; registro com menos de 16 entradas; `V > 0`; `Vₐ ≥ 0`; `V + Vₐ ≤ FMTVolume`;
  `S ≥ 0`; `0 ≤ ABVₐ ≤ 96`; recusar adição com tudo zero. Recusa com mensagem clara na página.

### 4.1 Desfazer a última adição

Botão na página (com confirmação). Inverte as contas com os valores gravados na entrada:

```
D ← D/f ;  A ← (A − S/(V+Vₐ))/f ;  X ← (X − m_eth/(V+Vₐ))/f ;  c ← c/f
P ← max(0, P − S/(V+Vₐ))/f ;  Pₑ ← max(0, Pₑ − S·(k−1)/(V+Vₐ))/f ;  Q ← Q/f
```

(A e X com piso 0.) Exato se nada fermentou desde a adição; com fermentação no meio, o CO₂ creditado
depois é reescalado por 1/f e o excesso já realizado fica (erro pequeno, documentado). Se o headspace
provisório foi aplicado e não houve relief desde o registro, ele volta a `H + Vₐ`. O estado armado do CO₂
dissolvido não é desfeito (expira sozinho em 7 dias). Linha `undone` no log Task.

## 5. Cálculo da SG e do ABV (`calculateFermentationState()`)

### 5.1 Extrato equivalente

`OE_eq` (°P) inverte `E = 1000 · SG(P) · 0,9982 · P/100` por ponto fixo `P ← 100·E/(1000·SG(P)·0,9982)`
(8 iterações; contração ≈ 0,04), com fallback para `OE₀` se não finito ou fora de 0–60 °P. Sem adições
(`D = 1` e `A = 0`), `OE_eq = OE₀` direto: o resultado é idêntico ao anterior. `OE_eq` substitui o `OE`
em todo o cálculo (massa inicial por litro, quociente `q`, extrato real e aparente).

### 5.2 Rendimento de CO₂ dos açúcares simples (pool)

O cálculo converte CO₂ em extrato fermentado pelo fator de Balling, 0,9565/2,0665 = 0,4629 g de CO₂ por g
de extrato. Pasteur (1860) mediu 49,4 g de CO₂ por 100 g de sacarose (0,494 g/g; razão 1,067); a glicose
dá 0,494/1,0526 = 0,469 g/g (razão 1,014). Sem correção, a fermentação de 1 kg de sacarose em 100 L seria
lida como 0,67 g/L de extrato a mais consumido (SG final ~0,3 ponto abaixo).

Hipótese: o açúcar adicionado fermenta primeiro (repressão catabólica). A cada CO₂ creditado ao
acumulador (`Δc`, mol/L), em `updateCO2MolsProducedPerLiter()`:

```
F_B  = 44,0095 · Δc · 2,0665/0,9565          (extrato de Balling correspondente)
usado = min(F_B, P + Pₑ) ;  r = usado/(P + Pₑ)
Q ← Q + Pₑ·r ;  P ← P·(1 − r) ;  Pₑ ← Pₑ·(1 − r)
```

Edição manual de `c` (página Counters) não passa pelo pool.

### 5.3 Etanol externo e densidade

Com `mCO2 = 44,0095·c`, `m0 = 1000·SG(OE_eq)·0,9982`, `m = m0 − mCO2 − mY`:

```
extrato fermentado = mCO2 · 2,0665/0,9565 − Q
etanol da fermentação  e_c = mCO2 / 0,9565
```

O quociente de Balling (`q`) supõe o etanol de Balling para o extrato fermentado, `e_c − Q/2,0665`. O
etanol que ele não vê (`X` e `Q/2,0665`) entra pelo princípio de Tabarié (a densidade da cerveja é a da
cerveja sem esse álcool somada à da solução água-etanol, menos a da água), só quando `X > 0` ou `Q > 0`:

```
w_ferm  = (e_c − Q/2,0665) / m
w_total = (e_c + X) / m
beerSG  = beerSG_ferm + [ SG_alc(w_total) − SG_alc(w_ferm) ]
ABV     = 100·(e_c + X)/m · beerSG · 0,9982 / 0,78924
```

`SG_alc(w) = ρ(w)/ρ(0)` pela fórmula da OIML R 22 (1975) a 20 °C:
`ρ = A1 + A2·w + … + A12·w¹¹` (kg/m³), A1 = 998,20123, A2 = −192,9769495, A3 = 389,1238958,
A4 = −1668,103923, A5 = 13522,15441, A6 = −88292,78388, A7 = 306287,4042, A8 = −613838,1234,
A9 = 747017,2998, A10 = −547846,1354, A11 = 223446,0334, A12 = −39032,85426. Conferida contra a Tabela I
da norma (coluna 20 °C, 14 pontos de 0 a 50% m/m): erro máximo 0,005 kg/m³.

O ABV alimenta a pressão de vapor do vent (`VentModel::ventVaporFraction`), o gráfico e as páginas.

## 6. Registro, log e consulta

- **Registro** (NVS, blob `additions` em `pvt_counters`, uma entrada por adição, até 16; tamanho do blob
  = número de entradas × tamanho da entrada; outro tamanho = registro vazio): hora NTP, `V`, `Vₐ`, `S`,
  `m_eth`, `ABVₐ`, fator `k`, material, os valores digitados (massa, Brix, SG, açúcares/extrato), se `Vₐ`
  foi digitado ou estimado, a razão da conferência massa × volume, `OE_eq` e `beerSG` logo depois,
  headspace provisório (sim/não), `totalReliefCount` no registro e observação. Gravado só ao registrar/desfazer; zerado no
  início do lote. Cheio: recusa novas adições (não sobrescreve).
- **Log Task (Google)**: linha com `Task = Addition`, `Outcome = registered` ou `undone`, as colunas comuns
  preenchidas com o estado do momento e colunas novas no fim do cabeçalho: `AddVolumeBefore`,
  `AddVolume`, `AddVolumeSource` (`typed`/`mass`), `AddMaterial`, `AddMassKg`, `AddBrix`, `AddSG`,
  `AddSugarsKg`, `AddABV`, `AddExtractG`, `AddEthanolG`, `AddCO2Factor`, `AddDensityRatio`, `AddOEeq`,
  `AddSGAfter`, `AddHeadspaceShift`, `AddDescription` (vazias nas outras tasks). Sem cloud/SideKick.
- **Consulta**: `/additions` (registro e totais), página Batch (totais) e `/getstatus` (seção Gravity:
  número de adições, `OE_eq`, °P adicionado equivalente `OE_eq − OE₀`, etanol adicionado em g/L; seção
  Volumes: volume adicionado ao lado do `dumpedVolume`). O bloco "Window" do Povoto.cpp virou uma linha
  só; o buffer do `/getstatus` passou depois a 16 KB na PSRAM (`POVOTO_STATUS_SIZE`).
- **Volume adicionado** (soma de `Vₐ` do registro, sem chave própria): `/getstatus`, dashboard, coluna
  `AddedVolume` no fim do log Cold, e o headspace informado do vent
  (`FMTVolume − (initialBeerVolume − dumpedVolume + volume adicionado)`).
- `correctionPlato` (seção 4.9 do paper): fora do escopo, não mexer.

## 7. Conferência pelo volume medido (somente informação)

A página mostra o volume de cerveja atual ao lado de `V + Vₐ` da última adição, sem correção automática.

## 8. Critérios de aceite

- Compila sem warnings novos; passam `tests/check_storage_schema.py`, `tests/check_log_sizes.py`,
  `tests/check_status_sizes.py` e `tests/check_eol.py`.
- `python tests/additions_bench.py` (verdades independentes, nunca o próprio modelo):
  - OIML contra a Tabela I a 20 °C: erro ≤ 0,01 kg/m³;
  - sem adições: SG e ABV idênticos aos do `extract_bench` (OG 1,040–1,060, c 0–0,6 mol/L);
  - água (10% do volume em 1,030): `c` e `E` caem 9,09%; SG e ABV iguais à mistura direta (≤ 0,2 ponto,
    ≤ 0,02% v/v);
  - açúcar (1 kg de sacarose em 100 L parado em 1,010): `OE_eq` sobe 0,80–0,86 °P (12,39 → 13,22); com a
    refermentação pelo rendimento de Pasteur, extrato remanescente igual ao balanço (≤ 0,15 g/L) e etanol
    ≤ 2%. A SG final fica em ≈ 1,0091 (abaixo de 1,010: o açúcar é todo fermentável). O glicerol e o
    ácido succínico de Pasteur (~3,9% do açúcar, que ficam no extrato) não são modelados: ~0,4 g/L;
  - vodka (1 L a 40% em 20 L a 5,0% e 1,010): ABV ≈ 6,66% v/v (≤ 0,05 do balanço); SG cai ≈ 2,95 pontos,
    ≤ 0,3 ponto da mistura direta com a densidade OIML da vodka;
  - OG corrigida depois de uma adição: `E = E₀·D + A`;
  - desfazer logo depois: estado restaurado.
  - materiais: lactose 0,63 L/kg pelos dados de Sargent 2004; mel 0,69 L/kg por L(82); densidade de
    xarope a 10 Brix ≈ mosto de 10 °P (≤ 0,5%); tintura a 40% coerente com a OIML (0,948 kg/L) e mais
    densa com açúcares; água 10 kg em 1 L recusada.
- Boot no meio do lote: D, A, X, P, Pₑ, Q e o registro voltam da NVS.

## 9. Documentação

- Novo `docs/additions.md` (uso, fórmulas, limitações).
- Atualizar `docs/extract.md` (OE equivalente, pool, Tabarié), `docs/dissolved-co2.md` (gatilho do estado
  armado), `docs/NVS-storage.md` (chaves e blob) e `CLAUDE.md`.
- `docs/povoto-backlog.md`: propagação para TFT/cloud/SideKick; `correctionPlato` (4.9).

## 10. Fora do escopo

- Adições pelo TFT, comando cloud e SideKick.
- Uso automático do volume medido pelo headspace.
- Fermentabilidade das adições: extrato não fermentável aumenta o `OE_eq` e não vira CO₂, o que mantém o
  extrato residual e a atenuação aparente corretos.
- `correctionPlato` e a seção 4.9 do paper.
