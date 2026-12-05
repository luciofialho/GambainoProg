# Ensaio de ventilação

Código: `src/VentingTest.cpp`; ajuste em `include/VentModel.h`
(`fitVentingTest`); página Calibration, seção "Venting test". Procedimento:
`docs/manual-calibracao-manutencao.md`, P5. Modelo: `docs/vent.md`.

## 1. Sequência

- Só em OFF, sem task nem outra rotina, a partir de ≥ 0,8 bar. Para calibrar,
  comece **acima da maior pressão de fermentação + ~3%** (dente de serra):
  ~2,05–2,10 bar para setpoint de 1,9, depois de ~15 min de espera (o sensor é
  certificado até 2 bar, mas mede razoavelmente um pouco acima). Escolhas: **etiqueta** (`as-is`,
  `muffler-cleaned`, `valve-cleaned`, `new-valve`, `after-cleaning-cycle`; depois
  de um ciclo de limpeza ela já vem em `after-cleaning-cycle`), gás (ar; CO2
  opcional) e volume do ensaio (padrão: o FMT volume; outro valor com água ou
  garrafas dentro do fermentador).
- **Duas etapas** (02/12/2026), cada uma partindo de ~2,0 bar:
  - etapa 1: a pressão de partida, **1,1 / 0,5 / 0,2** bar (0,25 até 04/12/2026);
  - entre as etapas a válvula fica fechada e a página pede para pressurizar de novo até a pressão de
    partida (no mínimo 0,95 bar) e apertar **Continue**; a etapa 2 começa depois de 15 min de
    assentamento e do critério de inclinação de sempre (sem Continue em 2 h, o ensaio termina com a etapa 1);
  - etapa 2: a nova partida, **1,5 / 0,8** bar.

  Em cada etapa só entram os patamares pelo menos 0,15 bar abaixo da partida. O de 0,2 bar cobre as
  fermentações a 0,3 bar: abaixo de ~0,4 bar (subsônico) o τ cresce rápido e o valor da ponta superestimaria
  a vazão. O espaçamento de 0,6–0,9 bar entre patamares (antes 0,3–0,4 bar, com o 1,9 a só 0,15–0,2 bar da
  partida) deixa lugar para as 9 aberturas de cada patamar sem passar do seguinte. Menos patamares não
  ajudaria: a abertura total de uma descida de ~2,0 a 0,35 bar é fixa (~0,79·τ), e com menos patamares
  entrariam menos liberações para o expoente e menos pontos em P. A primeira liberação de cada etapa e a
  primeira depois de cada passo ficam fora dos ajustes (seção 2).
- No início de cada patamar, as **aberturas de φ** (seção 8, desde 05/12/2026). Depois delas, as aberturas de
  **0,5; 2; 8; 3; 1; 6; 4; 5; 2 s** (alternadas, para a duração não andar
  junto com a pressão). A de 0,5 s condiciona o patamar: vem logo depois do passo (ou da partida), quando o
  gás ainda se recupera da abertura longa, e fica fora dos ajustes; a espera depois do passo usa o critério
  estrito (`VT_STABLE_SLOPE_STRICT_MBAR_MIN`, a de antes de uma abertura curta). Os dois 2 s (o segundo e o
  último) dão a deriva. Até 02/12 a ordem era 2; 0,5; 8; … e o 2 s logo depois do passo saía ~150 ms lento
  (9 de 10 casos nos ensaios do FMT1 e do FMT2 de 03/12): a deriva media o passo, e φ subia ~0,05. As de **3, 6 e 5 s** existem para o expoente
  pós-alívio (seção 2): não são feitas no patamar de 0,25 bar (fora do ajuste) e são **puladas** quando a
  pressão, depois delas e das aberturas que faltam no patamar, ficaria a menos de 0,05 bar do patamar
  seguinte da etapa (previsão pela queda exponencial com o τ da curva em uso em P1, conservadora). O
  número de puladas vai para o evento de calibração, a página e o CSV (`skipped_extras`).
- Entre patamares: uma abertura longa (3–240 s) que leva o P **assentado** ao patamar seguinte, calculada
  com o **próprio modelo do ajuste**: t = k·S(β; P1, P_alvo, e), a mesma integral da seção 2, com a curva em
  uso e o expoente politrópico e do passo anterior (na falta dele, a mediana das liberações de 4 s ou mais do
  patamar; na falta delas, 1,22). Ela também entra no ajuste. O modelo prevê o tempo de abertura dos passos
  dos ensaios de 20–21/10/2026 com erro de −1,5% a +2,5% (16 passos, dado o P1 e o P2 assentados de cada
  um), então espera-se pousar o P assentado a ±1–2% da queda do passo (3–6 mbar em passos de 100–300 mbar),
  mais o erro do nível da curva em uso (±1,5%) e o de P2 ainda não assentado (poucos mbar). A fórmula anterior
  (rebote constante r medido na liberação de 8 s e sem o resfriamento) pousava 18–47 mbar abaixo do alvo,
  porque o rebote de um passo de 10–30 s (14–18%) é menor que o da liberação de 8 s (19–27%).
- Cada espera termina quando a **inclinação** da pressão (reta de mínimos quadrados dos últimos 40 s) fica
  abaixo de **0,6 mbar/min**, ou de **0,3 mbar/min ao redor das liberações de 1 s ou menos** (a que acabou de
  terminar ou a seguinte), porque um erro de ~1 mbar no P assentado é 10% da queda de uma abertura de 0,5 s;
  mínimo 45 s, máximo 300 s. (Antes era a diferença de duas leituras únicas < 0,3 mbar em 30 s: com 0,2 mbar de
  ruído ela parava as esperas com a pressão ainda subindo 1–2 mbar/min, como mostrou a coluna `end_slope_mbar_min`
  dos ensaios de 22/10.) P1 e P2 = média dos últimos 10 s; P2 de uma
  liberação é o P1 da seguinte. `P_close` = a primeira **aquisição** ≥ 0,5 s depois de fechar
  (`VENT_CLOSE_READING_MS`, o mesmo instante da leitura de um vent de fermentação; até 02/12/2026 o critério
  era o relógio do loop); o atraso real vai para o CSV (`close_delay_ms`). A coluna `settled` do CSV diz `no` quando a espera terminou no máximo,
  sem a pressão estável (num ensaio com teto de 180 s, 8 de 21 esperas — as de 8 s,
  4 s e os passos — terminaram assim; por isso o teto subiu para 300 s).
- **Tempo real** de cada abertura: `esp_timer_get_time()` na linha do
  `digitalWrite` de abrir e de fechar (o fechamento é feito no loop).
- Fim: depois do último patamar da etapa 2 ou com 66 liberações; abaixo de 0,1 bar a etapa termina. Com
  partida em ~2,0 bar nas duas etapas: na etapa 1, três patamares de 9 aberturas, o de 0,25 bar com 6 e 3
  passos (36); na etapa 2, três patamares de 9 e 2 passos (29). Sem aberturas puladas, ~65 liberações,
  ~3 h mais a recarga e os 15 min de assentamento (~2,7 min por liberação). A 0,25 bar
  (τ ≈ 330 s com 130 L) a abertura de 0,5 s derruba só ~1,8 mbar: o ruído pesa
  mais nas aberturas curtas desse patamar, e os pesos P_abs² já as tratam
  com menos peso. A espera é a mesma (estável em 0,3 mbar/30 s, 45–300 s);
  a descida de 0,5 para 0,25 bar é uma abertura de ~55 s. Mudança de modo, task ou pressão acima da
  máxima aborta (o que já foi medido é ajustado e guardado).

## 2. Ajuste

Cada liberação é integrada (não a taxa no ponto médio): o gás assentado
passa de P1 a P2; durante a abertura, a pressão real segue o politrópico com
o expoente da própria liberação, `ln(P_close/P1)/ln(P2/P1)` (fora de
1,0–1,67, a mediana das outras):

```
t_real = k·S(β),   S = (V/100)·√(293,15/T0) ∫ √(T/T0) / (P_abs·ψ_ef(P)) dP_iso   (Simpson, 8 intervalos)
```

A **primeira liberação de cada etapa fica fora do ajuste** (continua no CSV): o P1 dela é a pressão do início, não o P2 assentado de uma liberação, e foi o ponto fora da curva em todos os ensaios (resíduo de −130 a −150 ms). A **primeira depois de cada passo** também (a de 0,5 s que condiciona o patamar): o gás ainda se recupera da abertura longa. `venting_fit.py` faz o mesmo (`--keep-first` as mantém).

Para cada β, os mínimos quadrados em k são fechados, com **pesos P_abs²**: um erro de
leitura da pressão vira um erro de tempo quase constante (~τ·σP/P_abs), não
proporcional à duração. O β sai de uma busca por seção áurea em ln β (de 0,01 a 30,
20 passos; ~22 avaliações do ajuste linear). Quando β para numa ponta da busca (o FMT1 em 03/12 deu
β 29,99 com k 28,0), a página avisa: k e β ficam mal determinados (um desvio de zero de ~20 mbar já os
devolve a valores usuais), e o τ só vale dentro da faixa medida. Na placa o ajuste leva alguns segundos (o tempo
vai no evento de calibração, `fit ... ms`). **Não há t0** no modelo: o atraso de abertura é tomado
igual ao de fechamento (docs/vent.md, seção 3). Num ensaio sintético com 0,15 mbar de ruído
(`python tests/venting_fit.py --selftest`, até 0,17 bar), a curva sai dentro de
0,15% e o qui-quadrado reduzido em ~0,7.

Saídas (página, CSV e eventos de calibração):

| Saída | Significado |
|---|---|
| k, β, faixa | a curva τ(P) = k/ψ_ef(P) de 100 L de ar a 20 °C (k: válvula; β: saída/silenciador); a faixa só diz onde o ensaio mediu |
| qui-quadrado reduzido | Σ resíduo² / var / (n − 2), com var = s₁²(σ_média,1² + σ_assent²) + s₂²(σ_média,2² + σ_assent²) + s₂²σ_zero² + σ_t² (s₁, s₂: sensibilidade do tempo a P1 e P2). σ_média: erro padrão da média de 10 s de cada leitura (mínimo 0,05 mbar); σ_assent: erro de assentamento de cada leitura, constante `VT_SETTLE_BAR` (0,3 mbar, **provisória**, ver abaixo); σ_zero: a mudança do zero entre a leitura do P1 e a do P2 (ver abaixo); σ_t: 2 ms. ~1: dentro do erro esperado da leitura; **> 3: a forma, a espera ou a deriva saíram do esperado**, a conferir pelos qui-quadrados sem cada termo (`chi2_reduced_white`, `chi2_no_settle`, `chi2_no_zero`). Os resíduos não são independentes (o P2 de uma liberação é o P1 da seguinte): o valor é um indicador, não segue uma distribuição χ² exata. A página mostra o qui-quadrado e o branco ao lado |
| `Pinf_bar`, `Pinf_tau_s`, `Pinf_amp_mbar` (por liberação, no CSV) | pressão assentada **extrapolada** pela recuperação da espera: P(t) = P∞ − A·e^(−t/τ) ajustada a todas as leituras da espera (`PressureWait::fitRecovery`, espelhada em `vent_model.fit_recovery`; vazia se a espera foi curta ou o τ não se determina). **Só diagnóstico: o ajuste usa o P2 lido.** A comparação foi feita (abaixo): o P∞ no lugar do P lido leva o qui-quadrado a 14,2 e não prevê o resíduo leitura a leitura (correlação 0,20), então boa parte de P∞ − P é erro da extrapolação. `pinf_pred_residual_ms` e `pinf_residual_corr` repetem essa conta em cada ensaio. O ensaio de validação de espera (seção 5) deu τ de 34 a 66 s e A de 18–25% da queda até o fechamento nas liberações de 2–8 s (8–10% nos passos); com um vazamento de ~1 mbar/min a extrapolação não vale, porque a queda se confunde com a recuperação |
| `end_slope_mbar_min`, `temp_end_K` (por liberação, no CSV) | inclinação (mínimos quadrados) dos últimos 60 s da espera e temperatura do fermentador ao fim dela. Uma pressão ainda caindo (inclinação negativa) é vazamento ou o gás ainda esfriando (~10 mbar por K a 2 bar: um Dallas caindo 8 mK/min explica 0,08 mbar/min); com o vazamento de 22/10 de manhã eram −1,4 mbar/min a 1,9 bar, e depois do reparo −0,25 a −0,35. Serve para ver o vazamento em todo ensaio, sem a rotina de espera |
| resíduo de forma | rms dos resíduos relativos das aberturas ≥ 4 s (informação) |
| deriva ± erro padrão | média, por patamar, da diferença de vazão entre o último e o primeiro 2 s (o segundo do patamar, depois da abertura de 0,5 s que condiciona; ~8 min de distância). Com o ruído de leitura, o erro padrão é ~0,7%: deriva < ~1,5% num ensaio não é separável do ruído; a deriva entre lotes vem do histórico |
| contra a referência / a curva gravada | vazão do ensaio ÷ vazão da outra curva − 1 a 1,8 / 1,2 / 0,8 bar |

O desvio padrão dos resíduos das aberturas curtas (~15–45 ms com 0,15 mbar)
mede o ruído da leitura: ele aparece só no script.

### Expoente pós-alívio φ(P, t) (02/12/2026)

**Desde 05/12/2026 o ajuste é φ = a + b·P_close, só com as aberturas de φ (seção 8).** O que segue vale para
os ensaios anteriores (a tabela e o CSV deles continuam assim).

O expoente de cada liberação, `n = ln(P_close/P1)/ln(P2/P1)` (P2 assentado), como fração do adiabático do
ar, `φ = (n − 1)/(1,40 − 1)`, é ajustado por mínimos quadrados sem peso a

```
φ = a + b·P + c·t        (P = média de P1 e P2, bar manométrico; t = abertura real, s)
```

(`VentModel::fitExponent`, espelho `vent_model.fit_exponent`). O vent de fermentação usa
`n = 1 + (γ_gás − 1)·φ` (docs/vent.md, seção 1).

- **Liberações**: as do patamar (não os passos) de 1,5–8 s, com P1 > 0,35 bar, fora a primeira de cada etapa
  e a primeira depois de cada passo, com `P_close` válido (coluna `phi_in_fit`). Sem peso: a dispersão de φ (rms ~0,16) é bem maior que a do
  ruído de leitura (~0,06 nas de 8 s), então não é ruído de leitura. As aberturas de 0,5 e 1 s (erro de
  0,2–1,5 em φ) ficam fora; o patamar de 0,25 bar também (as de 2–4 s saem 0,4–0,9 abaixo da reta; só a de
  8 s concorda). Os passos (35–62 s) dão φ = 0,3–0,4, abaixo do que a reta extrapolada daria: na fermentação
  t fica preso à faixa do ensaio.
- **Mínimo**: 12 liberações de 3 patamares cobrindo 0,6 bar de P; senão "not fitted" (vale a reserva).
  Com menos de 30 a página avisa que a base é pequena.
- **Saídas**: a, b, c com os erros padrão (`s²(X'X)⁻¹`), rms, contagem, faixa de P (menor P2 a maior P1) e de t,
  e a mediana do atraso da leitura; na página, a tabela de φ por patamar e abertura (em itálico o que ficou
  fora do ajuste).
- **Robustez** (ensaios de 26–27/10/2026, Aimbere, `python tests/vent_exponent_calibration.py`): os dois
  juntos sem a primeira liberação dão 1,269 − 0,188·P − 0,040·t (erros 0,077 / 0,056 / 0,011), n do CO2 1,251 a
  1,0 bar e 5,4 s; cada um sozinho dá 1,245 e 1,256, e a inclinação do headspace do lote de 29/11 vai a +0,75
  ou −0,55 L/bar: com o protocolo de 6 aberturas um ensaio não bastava. As 9 aberturas dão ~7 liberações
  úteis por patamar, ~35 por ensaio, a base dos dois ensaios juntos.
- O ajuste da placa e o do `venting_fit.py` são a mesma conta (conferida também contra a versão C++).

### Ruído esperado do qui-quadrado (03/11/2026)

Até 03/11/2026 o ruído esperado era só o erro padrão da média de 10 s (o qui-quadrado "branco", hoje
`chi2_reduced_white`): ele mede o ruído branco do sensor e ignora os erros que variam devagar entre uma leitura
assentada e a seguinte, e ensaios com a curva boa passavam do limite de 3. Caso: Aimbere, 26/10/2026 22:29 (68,25 L,
40 liberações válidas, **sem compensação do zero**), resíduo de 0,4–0,5 mbar em todas as durações (aberturas de
0,5–1 s, de 2–8 s e passos), resíduo de forma de 0,55%: o erro é de cada leitura, não de forma. Fora da placa:

| Variante | χ² reduzido |
|---|---|
| Só a média de 10 s (o antigo) | 4,77 |
| + 0,3 mbar por leitura (0,2 → 1,60; 0,4 → 0,55) | 0,89 |
| + \|P∞ − P lido\| da espera que deu a leitura | 0,60 |
| Ajuste com P∞ no lugar do P lido | 14,2 (curva quase igual: τ −0,14%) |

|P∞ − P lido| tem rms de 0,54 mbar, da ordem do excesso, mas não prevê o resíduo leitura a leitura: a correlação
entre o resíduo e o previsto pelo P∞ (s₁e₁ − s₂e₂, e = P∞ − P lido) é 0,20 nas 38 liberações com P∞ nas duas esperas,
e o previsto tem rms de 115 ms contra 85 ms observados. Usá-lo como σ de cada leitura seria uma conta circular e
ruidosa; por isso σ_assent é uma constante.

- **σ_assent = 0,3 mbar é provisória**: saiu de um ensaio sem compensação do zero, e parte dela é deriva do zero.
  Será fixada pelo rms dos resíduos de dois ou três ensaios novos com a compensação ativa.
- **σ_zero** entra uma vez, com s₂: o que conta é a mudança do zero entre a leitura do P1 (fim da espera anterior)
  e a do P2 (fim desta espera), σ_zero = σ_inclinação · |ΔT_amb|. A T_amb é a que a conversão compensada aplicou
  (`pressureCompensationCelsius`), gravada no fim de cada espera (`Tamb_end_C`) com a idade da leitura
  (`Tamb_age_s`). σ_inclinação é o erro padrão gravado com a inclinação por "Use test zero and slope"
  (`FMTData.pressureDriftSlopeError`); sem ele (inclinação digitada, ou gravada antes de 03/11/2026), 10% da
  inclinação (`zero_slope_se_source` = `stored` / `10pct`; as duas origens sem erro padrão não se distinguem).
  **Sem a compensação o termo é 0** (`zero_comp` = `off`, aviso "zero not compensated" no evento): o qui-quadrado
  inclui a deriva não compensada, e um valor alto pede refazer o ensaio com a compensação. Sem T_amb válida o termo
  também é 0 (coluna vazia).
- **Risco**: com a T_amb recebida do SideKick (um pacote a cada 60 s), duas esperas que terminam a menos de 60 s
  uma da outra usam a mesma leitura e o ΔT sai 0, subestimando o σ_zero (`Tamb_same_reading` = `yes`).
- **Tamanho do σ_zero** (FMT1, ensaio de deriva de 27–28/10: −7,27 ± 0,03 mbar/°C; T_amb a cada minuto, |ΔT| rms de
  0,046 / 0,063 / 0,096 °C em 2 / 3 / 5 min): com o erro padrão gravado, ~0,002 mbar (desprezível); com os 10%,
  0,03–0,07 mbar rms; **sem compensação, a deriva entre esperas seria de 0,33–0,70 mbar rms**, a mesma ordem do
  resíduo do ensaio de Aimbere. O erro padrão da inclinação não cobre a deriva não térmica nem o atraso entre o
  sensor e a T_amb (desvio dos resíduos do ensaio de deriva: 1,5 mbar ao longo de um dia); o que sobrar disso fica
  no σ_assent.
- `python tests/venting_fit.py arquivo.csv [--settle-mbar 0.3]` refaz as mesmas contas (σ_zero = 0, com aviso, nos
  CSVs sem `Tamb_end_C`) e compara a previsão do P∞ e o σ_zero com os da placa; no ensaio de Aimbere dá 0,89,
  branco 4,77 e correlação 0,20 (38 liberações). O `--selftest` usa σ_assent = 0 (o ensaio sintético não tem
  recuperação) e dá 0,71.

### Fermentador com restrição na saída da válvula

Para fermentadores com headspace pequeno (10–30 L) a vazão da válvula é alta demais: a abertura que dá a queda alvo
(6%) fica abaixo do mínimo de 1,5 s (0,3–1,4 s com 10–20 L) e o firmware perde o alvo. Uma restrição na saída
(tubo curto) reduz a vazão (docs/vent.md, seção 3). Com ela:
- digite antes do ensaio uma curva inicial para a vazão restringida, só para os passos pousarem nos patamares
  (Aimbere, tubo de 1,0 mm × 20 mm: k 590 s, β 0,09, faixa 0,1–2,1 bar); o ensaio mede a curva verdadeira;
- o passo entre patamares chega a 100–175 s (teto de 240 s) e cada patamar de 6 aberturas derruba pouca pressão,
  então a pressão desce principalmente pelos passos;
- o teto de ventilação entre patamares do teste estanque é de 600 s (`docs/hold-test.md`).

### Qual curva usar (procedimento)

- A curva de cada fermentador fica **gravada na própria placa** (e no backup de configuração). O padrão do
  firmware só vale para uma placa nunca calibrada e **não é alterado por calibração**: o firmware serve a vários
  fermentadores.
- Depois de um ensaio válido (sem vazamento visível em `end_slope_mbar_min`), use **Use last test curve** na página
  de Calibração e **Save**, entre lotes. Não é preciso fazer média de ensaios: a repetibilidade de um ensaio
  (~0,4% no nível) é bem menor que a incerteza total (~0,8%, docs/vent.md, seção 4).
- k e β andam juntos: um ensaio isolado pode trocar um pelo outro (22/10/2026: 83,4/1,02; 82,0/1,09; 80,5/1,24),
  mas a vazão (tau) que descrevem é quase a mesma. Compare ensaios pelo **tau** (colunas de comparação acima), não
  por k e β.
- Ensaios de versões diferentes do ensaio (regra de parada da espera, tempo de abertura) não se misturam: vale o
  último, feito com a versão atual. Ao repetir o ensaio, se o tau ficar a menos de ~0,5% do anterior, mantenha a
  curva gravada; se divergir, investigue (vazamento, volume, temperatura) antes de trocar.

## 3. Histórico e gravação

- `/venttest9.bin` na partição `persist` (magic `VTHB`, 05/12/2026): como o `VTHA` abaixo, com até 80
  liberações, as leituras da espera longa em cada liberação (antes em `/venttestlong.bin`) e as aberturas de φ
  puladas; ~8,3 KB por ensaio, ~415 KB no total. Começa vazio: o histórico dos arquivos anteriores não é lido
  (as atualizações são feitas entre lotes e os ensaios podem ser refeitos). Os arquivos antigos (`/venttests.bin`,
  `/venttest2.bin` a `/venttest8.bin`, `/venttestlong.bin`) ficam no sistema de arquivos, sem uso.
- `/venttest8.bin` (magic `VTHA`, 02/12/2026–04/12/2026): os últimos **50
  ensaios**, cada um com os dados brutos de cada liberação (tempo pedido e real,
  P1, P_close e o atraso dele, P2 e o ruído de P1 e P2, Tferm, espera, etapa, patamar, tipo, P∞, inclinação final,
  T_amb no fim da espera e a idade dela, resíduo previsto pelo P∞), data/hora
  NTP, lote, Patm e fonte, Tamb, Tferm, gás, volume, versão do firmware (data de
  compilação), etiqueta, a compensação do zero em uso (inclinação, σ usado e origem), o ajuste e os qui-quadrados,
  o ajuste de φ, as aberturas puladas e as etapas feitas. ~5,3 KB por ensaio (66 liberações), ~265 KB no total.
  Os σ de cada liberação não são gravados: o CSV os calcula.
- Sempre com ar e o FMT volume configurado (a página não tem opções de gás nem de volume; o histórico
  continua gravando gás e volume). Decisão do usuário: sem ensaio com CO2 (caro); o erro da conversão
  ar → CO2 entra no fator de nível, ajustado pela SG de fermentações reais.
- Nomes dos CSV: `PovotoCalibration-Venting-FMT<n>-yyyymmddhhmm.csv` (hora local de início do ensaio;
  `nodate` sem NTP), `...-VentingHistory-...` com `?test=all` (hora do download) e prefixo `Incomplete-`
  durante o ensaio. Durante o ensaio, o link **Current test CSV** (`?test=current`) baixa as liberações
  concluídas, de uma cópia tirada sob trava (sem escrita na flash).
- CSV: `/calibration/venting.csv?test=0` (o último), `?test=N` ou `?test=all`
  (todos, do mais antigo ao mais novo); `;` e vírgula decimal. Colunas de 02/12/2026, no fim: `stage`,
  `close_delay_ms`, `n_release` e `phi_release` (de cada liberação), `phi_in_fit`, os coeficientes e erros
  (`phi_a`, `phi_b_per_bar`, `phi_c_per_s`, `phi_se_*`, `phi_rms`, `phi_count`), as faixas (`phi_P_min_bar`,
  `phi_P_max_bar`, `phi_t_min_s`, `phi_t_max_s`), `phi_delay_ms` e `skipped_extras`.
- `python tests/venting_fit.py arquivo.csv` refaz o ajuste fora da placa
  (mesmas equações, `tests/vent_model.py`) e compara com o da placa.
- **Nada é gravado sem botão**: "Save curve" (a curva de vazão usada
  pelo vent) e "Save as reference curve" (a curva fixa das comparações), cada um com o φ do mesmo ensaio
  (`ventPhi` / `ventPhiRef`; um ensaio sem φ deixa o gravado como está). Só
  fora de Fermenting. Cada gravação vira um evento de calibração.

## 4. Modo debug

Sem válvula: a pressão é simulada (exponencial com a curva atual e o volume
do ensaio), com as mesmas esperas (5–10 s).

## 5. Ensaio de validação de espera (removido)

Uma rotina de uso único (`/settle/*`, 8 liberações com 20 min de espera, uma leitura por segundo) mediu a
recuperação da pressão depois de fechar a válvula. Resultados: recuperação exponencial com tau de 34–66 s e
amplitude de 18–25% da queda (liberações de 2–8 s), mais uma queda linear que era um **vazamento** (1,4–1,5
mbar/min a 1,9 bar), reparado em 22/10/2026 (depois 0,25–0,35 mbar/min). Esses resultados levaram à espera por
inclinação (seção 1) e às colunas `Pinf_*` e `end_slope_mbar_min`. O código foi removido da árvore principal; está
no commit marcado com a tag `vent-d-com-settle-2026-10-22`. `tests/recovery_fit_check.py` aceita o
`settle.csv` dessa rotina.

## 6. Esperas longas (opção de pesquisa, 04/12/2026; removida em 05/12/2026)

A caixa **Long waits** saiu do formulário em 05/12/2026: a resposta está abaixo e na seção 8. Os ensaios
feitos com ela continuam no histórico e no CSV (`long_wait` = yes, leituras de 3, 5 e 7 min em toda liberação).

Resultado (04/12/2026, FMT1 e FMT2, as duas etapas): com P1 assentado por 7 min o δ some (+0,2 ± 0,4 e
+0,35 ± 0,2 mbar), o termo de t também (−0,010 ± 0,008 por s) e as etapas dão o mesmo φ (diferença +0,06 ± 0,03 e
−0,04 ± 0,03); φ(P_close) = 1,083 − 0,250·P (FMT1) e 1,001 − 0,224·P (FMT2), rms 0,09–0,11. Esse φ fica 0,1–0,25
acima do dos ensaios de 03/12 com esperas pelo critério. No replay do lote do Aimbere (planilha de 04/12), o
degrau do headspace aparente de 1,0 para 1,9 bar vai de +1,1 L (n fixo 1,29) para −0,3 L; com o φ(P, t) de
03/12 ia para −1,4 L.

Pergunta: os ensaios de 03/12 (FMT1 e FMT2, manhã e tarde) ajustam melhor φ = constante + δ/queda do que φ(P):
um offset δ de 1–4 mbar no P2, sempre positivo, que pesa mais nas quedas pequenas (pressões baixas) e explica
a forma da diferença entre manhã e tarde (grande em 0,5 bar, nula em 2 bar). Os ensaios do Aimbere dão δ de
1–4 mbar também, com φ ainda caindo ~0,2/bar. Falta saber de onde vem o δ: resto da recuperação (diminui com
uma espera mais longa) ou subida de fundo durante a espera (cresce com ela, ~0,8 mbar/min). O δ só entra no
ajuste de φ depois desse ensaio.

- Caixa **Long waits** no formulário de início: toda espera segue até **7 min** depois do fechamento.
  O P2 do critério de parada (seção 1) é lido como sempre e é o que entra nos ajustes da curva e de φ.
- Leituras: média de 10 s aos 3, 5 e 7 min depois do fechamento (também quando o critério para depois dos 3 min),
  a inclinação dos últimos 2 min, a T_amb da compensação e a Tferm aos 7 min. O **P1 da liberação seguinte é a
  leitura dos 7 min** (nos ajustes, a queda vai do P1 assentado por 7 min ao P2 do critério).
- O termo de zero do qui-quadrado usa a T_amb do P2 do critério da liberação anterior, não a dos 7 min
  (diferença pequena; é só diagnóstico).
- Duração: ~8 h mais a recarga (65 liberações de ~7,5 min).
- As leituras ficam em `/venttestlong.bin` (`VTL1`, os 4 últimos ensaios com esperas longas, pela época do
  ensaio; o histórico `/venttest8.bin` não muda de formato, a marca fica em `flags`). CSV, colunas no fim:
  `long_wait`, `P_3min_bar`, `P_5min_bar`, `P_7min_bar`, `slope_7min_mbar_min`, `Tamb_7min_C`,
  `temp_ferm_7min_K` (vazias nos ensaios sem a opção). Modo debug: 12, 16 e 20 s.
- Análise: por liberação, φ com o P2 do critério e com o dos 7 min; se a pressão continua subindo em linha
  reta depois da exponencial (subida de fundo) ou encosta numa assíntota (resto); δ ajustado com cada P2.

## 7. Só a etapa 2 (04/12/2026)

Caixa **Stage 2 only** no formulário de início: para quando a etapa 1 rodou em outro ensaio (por exemplo, um
ensaio abortado entre as etapas). Pressurize a ~2,0 bar (mínimo 0,95 bar) e inicie: o ensaio faz a espera de
15 min como depois da recarga e segue com os patamares da etapa 2 a partir da pressão assentada; termina no fim
dela. Os patamares são numerados como num ensaio completo a partir da mesma pressão. Desde 05/12/2026 a
partida da etapa 2 tem 3 aberturas de φ nesse modo (no ensaio completo, nenhuma), mas 7 aberturas não bastam
para o ajuste da placa: φ sai da análise junto com o CSV da etapa 1.
O ensaio fica no histórico como os outros, com o ajuste só dessa etapa; a marca fica em `flags` (bit 0x02) e o
evento diz "stage 2 only". Para juntar com a etapa 1, combine os CSVs na análise.

## 8. Aberturas de φ (05/12/2026)

Os ensaios de 04/12 (seção 6) mostraram que φ depende da espera antes da abertura e não do tempo de abertura:
com P1 assentado, φ = a + b·P_close basta. A espera longa só importa antes das aberturas que medem φ; as da
curva de vazão continuam com o critério de sempre.

- **Aberturas de φ**: no início de cada patamar, antes das outras, aberturas de **8 s**, cada uma depois de
  **7 min** de espera (contados do fechamento da abertura anterior, do passo ou do início do ensaio). Quantas:
  3 na partida da etapa 1 e em 1,1 bar; 2 em 0,5, 1,5 e 0,8 bar; nenhuma em 0,2 bar (P1 abaixo de 0,35) nem na
  partida da etapa 2 (a etapa 1 já mede nessa pressão; no modo "stage 2 only", 3). São 12 por ensaio, em ~6
  pressões de ~0,45 a ~2,0 bar.
- **8 s**: um vent de fermentação abre até a queda de 6% da pressão manométrica: no FMT2, com 36 L de headspace,
  ~3,0 s a 1 bar e ~3,7 s a 2 bar. No fermentador vazio a mesma queda pede ~8 s (8 s dão 4,5% a 2 bar e 5,5% a
  1 bar). Como φ não depende do tempo de abertura, a escolha é pelo ruído: a queda maior divide o erro de leitura
  em φ por ~2.
- **Pressão**: cada uma é pulada (e contada, `skipped_phi`) se a pressão, depois delas e das aberturas do
  patamar, ficasse a menos de 0,05 bar do patamar seguinte (a mesma previsão das aberturas extras). Com as quedas
  do FMT2 de 04/12, o patamar de 0,5 bar termina em ~0,31 bar (por isso o de 0,25 passou a 0,2) e o início da
  etapa 2, sem aberturas de φ, termina em ~1,69 bar (com elas encostaria no 1,5).
- **Ajuste** (`VentModel::fitExponent`, espelho `vent_model.fit_exponent_pressure`): mínimos quadrados sem peso de
  φ = a + b·P com P = `P_close`, só as aberturas de φ com P1 > 0,35 bar (coluna `phi_in_fit`); mínimo de 8
  aberturas de 3 patamares cobrindo 0,6 bar. Gravado com **c = 0**, a faixa de P é a de `P_close`.
- **Fermentação** (`VentModel::postReliefExponent`): com c = 0, φ na leitura depois do fechamento, uma passada,
  sem t. Um φ gravado antes (c ≠ 0) continua como antes até o próximo "Save curve". Na aba Vent, c vazio ou 0 é
  a forma nova.
- **Curva de vazão**: as aberturas de φ não entram no ajuste de k e β. A primeira abertura depois delas (0,5 s)
  continua fora, como depois de um passo.
- **Leituras da espera longa**: as médias de 3, 5 e 7 min, a inclinação final e as temperaturas vão na
  liberação cuja espera foi longa (a que precede uma abertura de φ), colunas da seção 6. O P1 da abertura de φ é
  a leitura dos 7 min.
- **Duração**: ~5 h mais a recarga (~2 h 45 min no modo "stage 2 only"). CSV: `kind` = `phi`; coluna nova no fim,
  `skipped_phi`. Modo debug: espera de 20 s.
