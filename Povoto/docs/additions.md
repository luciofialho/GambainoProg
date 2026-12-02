# Adições de material (extrato, álcool, volume)

Implementação: `src/Additions.cpp` (`[ADDITIONS]`), cálculo em `calculateFermentationState()`
(`src/PressureControl.cpp`). Especificação: `docs/spec_adicoes.md` (v3). Bench:
`python tests/additions_bench.py`.

## Uso

1. Tasks → **Addition** (antes "Liquid addition"; o Povoto guarda o volume de cerveja do início).
2. Fazer a adição e encerrar a task: a página `/additions` abre em seguida (ou Tasks → Register addition,
   Batch → Additions).
3. **What are you adding?**: descrição (texto livre) e o material. O formulário seguinte mostra só os
   campos dele (kg e L, 3 casas); Back volta à escolha do material:

| Material | Preencher |
|---|---|
| Sucrose / candi sugar (solid), dextrose, DME, lactose, maltodextrin | massa |
| Honey | massa |
| Candi syrup, LME, maple syrup, other syrup | massa e Brix (padrão 79 / 80 / 67 / sem padrão; conferir no rótulo) |
| Fruit (whole, puree, concentrate) | massa e Brix (refratômetro ou ficha técnica) |
| Wort; juice or other fermentable liquid | volume e densidade (SG ou °P/°Brix) |
| Tincture or spirit | volume e ABV (açúcares em kg, opcional) |
| Beer, wine or cider | volume, densidade e ABV |
| Water | volume |
| Other | volume; extrato (None / SG / °P / kg, depois o valor); ABV |

4. **Preview**: volume, extrato e etanol que vão entrar, e OE equivalente,
   SG e ABV antes → depois. **Confirm** registra; **Back** volta ao formulário.

Só em Fermenting. O registro guarda até 16 adições por lote; "Undo last addition" desfaz a última.
Consulta: página `/additions`, página Batch, dashboard (estatísticas), `/getstatus` (seção Gravity e
"Volumes") e a coluna `AddedVolume` do log Cold. O volume adicionado no lote é a soma do registro, como o
`dumpedVolume` das tasks Dump, e entra no headspace informado usado pelo vent
(`initialBeerVolume − dumpedVolume + volume adicionado`). Cada adição (e cada undo) gera uma linha
`Addition data` no log Task do Google; a task em si aparece como `Addition` (antes `Liquid`).

## O que o Povoto calcula

Com `V` (volume antes: o V_ref, docs/volume-rebase.md, que passa a `V + Vₐ` no registro e volta no
undo), `Vₐ`, extrato `S` (g) e etanol `m_eth` (g), `f = V/(V + Vₐ)` dilui tudo o que é
"por litro": a diluição do mosto original `D`, o extrato adicionado `A`, o etanol adicionado `X`, o CO₂
produzido `c` e o pool de açúcar. O extrato original equivalente é `E = E₀(OG)·D + A`, invertido em °P
(`OE_eq`), e substitui o OE em todo o cálculo de SG e ABV.

- **Rendimento de CO₂ dos açúcares simples**: o cálculo usa o fator de Balling (0,463 g de CO₂ por g de
  extrato). Sacarose rende 0,494 g/g (Pasteur, razão 1,067) e glicose 0,469 g/g (1,014). O excesso é
  guardado num pool que fermenta primeiro; o excesso realizado `Q` é descontado do extrato fermentado.
- **Etanol externo** (`X`, e o excesso `Q/2,0665` dos açúcares): entra na SG pelo princípio de Tabarié
  com a densidade água-etanol da OIML R 22 a 20 °C, e no ABV.
- **Líquido com álcool e densidade**: o extrato sai da densidade menos o efeito do álcool (Tabarié).
- **Headspace**: se a adição vem logo depois de uma task Liquid, sem relief no meio, o headspace aplicado
  passa a `H − Vₐ` na hora. Sem task Liquid, a média de 24 h é limpa e o EMA reconverge.
- **Estado do CO₂ dissolvido**: uma adição com extrato arma o half-life (`docs/dissolved-co2.md`).
- **Nucleação e compressão** (half-life e armado): durante a task Addition e a janela de nucleação, o gás
  que aparece sai do CO₂ dissolvido, como no dry hopping. O líquido comprime o headspace e a pressão sobe
  sem gás novo; com o headspace provisório `H − Vₐ`, esse gás volta para o dissolvido no registro
  (`docs/dissolved-co2.md`, seção 4). Por isso registrar logo depois da task, antes do primeiro relief.

## Materiais

Frações de extrato, volumes dissolvidos, valores padrão de Brix e fatores de CO₂: `docs/spec_adicoes.md`,
seções 3.1 a 3.3. Lactose e maltodextrina não fermentam (ou quase): o extrato fica na cerveja, e o CO₂
medido mostra o que fermentou.

## Limitações

- O volume vem do operador (`Vₐ`) ou da massa; o volume medido pelo headspace só aparece na página, sem
  correção automática.
- Pool: supõe que o açúcar adicionado fermenta antes do resto. O glicerol e o ácido succínico (~3,9% do
  açúcar, Pasteur) ficam no extrato e não são modelados (~0,4 g/L por kg em 100 L).
- Contração de volume água-etanol desprezada.
- Undo: exato se nada fermentou desde a adição; o CO₂ creditado depois é reescalado por 1/f, e o estado
  armado do CO₂ dissolvido não é desfeito (expira em 7 dias).
- Depois de refermentar açúcar, a SG fica abaixo da de antes (o açúcar é todo fermentável): 1 kg de
  sacarose em 100 L parado em 1,010 termina em ≈ 1,0091.
