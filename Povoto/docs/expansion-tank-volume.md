# Volume do fermentador pelo tanque de expansão

Código: `src/ExpansionTank.cpp`; página Calibration, seção "Fermenter volume".
Procedimento: `docs/manual-calibracao-manutencao.md`, P4b. É a rotina lenta de
volume da época do TE com um tanque simples (sem pesagem), sem os tempos fixos
(3 min aberta, 4 min de espera) nem o ajuste de 35 ciclos.

## Sequência

- Só em OFF, sem task nem outra rotina, a partir de 0,3 bar. Único campo: volume do
  tanque de expansão V_E (conhecido), cujo valor inicial é o último usado (NVS
  `lastExpTankVol`). Sem campo de reliefs: o número vem da razão dos volumes,
  `f = V_F/(V_F + V_E)` por relief (V_F = FMT volume configurado), para descer da pressão de
  partida P a ~0,5 bar numa só execução: `n = ceil(ln(0,5/P) / ln f)`, de 1 a 12. O
  número planejado aparece na página (antes de iniciar) e no status.
- Tanque vazio e seco na porta A, sem válvula de retenção na saída de ventilação.
  Zero do sensor antes (P1 do manual). Pressurize a ~2,0 bar, espere 15 min e aperte Start.
- Para cada relief:
  1. **P1**: espera a pressão estável (a espera conta desde o fechamento da válvula do relief anterior, durante
     a ventilação do tanque) — inclinação dos últimos 2 min abaixo de
     **0,3 mbar/min** (era 0,1: abaixo da deriva do próprio sensor e do gás; a página
     mostra a inclinação atual e o limite), mínimo 2 min (**5 min no primeiro relief**, cuja espera conta desde o
     Start: com 2 min ele saía 0,3–1 L acima dos demais nos ensaios de 28–29/10), máximo 15 min (ao bater o máximo, segue e
     marca "stable: no"). P1 = média dos últimos 10 s; T_F1 (Dallas do
     fermentador), T_E1 (ambiente: o tanque acompanha o ambiente), Patm1. Durante a espera registra, aos 60, 120,
     180 e 300 s depois do fechamento, a pressão (média de 10 s) e a temperatura do fermentador
     (colunas `P1_*s_bar` e `Tferm_P1_*s_C` do CSV): só registro, para avaliar a recuperação do P1; o cálculo
     continua usando o P1 do fim da espera.
  2. **Abre a válvula** (fermentador → tanque) e lê P2 num **tempo fixo de 8 min** (sem critério
     de inclinação). Depois do mínimo de pressão (10–27 mbar abaixo do valor final, a ~17–27 s) a pressão
     se recupera com constante de tempo de 65–87 s (ensaio de 23/10, sem vazamento; em 21/10 a perda de gás
     escondia a cauda); esperas mais longas só acumulam deriva (reliefs de 766 e 888 s em 21/10).
     **P2 vem do ajuste** de `P(t) = P∞ − A·exp(−t/τ) + b·t` aos 6 checkpoints
     (30, 60, 120, 180, 300 e 480 s; mínimos quadrados para P∞, A e b em cada τ de 20 a 150 s, e o melhor τ):
     P2 é o valor do ajuste aos 480 s sem o que resta da exponencial (`P∞ + b·480 s`), na mesma hora de T_F2 e T_E2.
     Aos 300 s ainda faltavam 0,5–1 mbar (28/10, τ de 55–85 s), por isso a leitura passou para 480 s
     (0,2–0,9% de volume por mbar, pela amplificação de ~7,7×). O termo linear `b` é a deriva lenta do gás acompanhando o
     ambiente (até ~0,4 mbar/min em 29/10, com o fermentador subindo 0,06–0,12 °C a cada 3 min); o balanço de mols já a
     corrige pela temperatura. Sem ele, a exponencial pura não ajustava essa deriva e 5 dos 11 reliefs de 29/10 saíam
     "stable: no" no limite (cauda de 0,34 mbar, ou 1,06–1,17 mbar entre 300 e 480 s contra 1 mbar); com ele, os 11 ficam
     com o que resta da exponencial ≤ 0,07 mbar, |b| ≤ 0,4 mbar/min e rms ≤ 0,4 mbar, e a média ponderada passa de 131,70 para 131,52 L.
     τ vai só até 150 s: acima disso a exponencial se confunde com a reta.
     Só entram no ajuste os checkpoints mais de **15 s depois da menor pressão** (`t_Pmin_s`), no mínimo 4: antes do
     mínimo a pressão ainda está caindo. No FMT2 (13/11, 14:02) o mínimo foi a 29–34 s, o checkpoint de 30 s ficava abaixo
     do de 60 s, e com ele τ batia em 150 s, rms 1,6–4 mbar e nenhum relief era estável; sem ele os 5 ficam estáveis
     (rms ≤ 0,24 mbar, τ 50–60 s). No FMT1 (mínimo a 17–24 s) o de 30 s também sai, e os 11 reliefs de 29/10 continuam
     estáveis (rms ≤ 0,25 mbar), média 131,55 L.
     Sem ajuste possível (checkpoint ausente, A ≤ 0 ou mais de 3 mbar restando da exponencial) usa a média dos últimos 10 s.
     O relief só é "stable: yes" com ajuste, o que resta da exponencial ≤ **0,3 mbar**, |b| ≤ **0,5 mbar/min** e rms dos
     resíduos ≤ **1 mbar**. Uma curva caindo (perda de gás) não ajusta e fica fora da média: antes ela caía na regra de
     |P(480) − P(300)| < 1 mbar, e no FMT2 em 13/11 um relief com P2 = 0 entrou com 100% do peso. No ensaio de 20/10 a espera de ~2 min
     (limite de 0,3 mbar/min) subestimava o volume em 1,3–2%. P2, T_F2, T_E2, Patm2. Durante a
     espera registra, aos 30, 60, 120, 180, 300 e 480 s, a pressão (média de 10 s), a temperatura do
     fermentador e a ambiente (colunas `P2_*s_bar`, `Tferm_*s_C`, `Tenv_*s_C` do CSV). Registra também a menor pressão lida com a válvula aberta, o instante
     dela e o número de leituras (`Pmin_open_bar`, `t_Pmin_s`, `open_samples`), para avaliar se a
     liberação turbulenta cria uma zona de baixa pressão no sensor.
  3. **Fecha**: o tanque ventila pela porta R. Espera ~6 constantes de tempo do
     tanque pela válvula (curva atual, com ar), 3–15 min. O fermentador, fechado,
     continua a espera do P1 seguinte.
- **Perda de gás**: a partir de 60 s depois de a válvula mudar de posição (passado o mínimo da abertura), a pressão
  só se recupera ou acompanha o ambiente devagar. Se a média de 10 s cair **20 mbar** abaixo da maior média desde então,
  a rotina é abortada ("Aborted (gas loss)"): com a válvula aberta, perda no lado do tanque (tanque, conexões, porta R
  ou válvula); com o fermentador fechado (ventilação do tanque e espera do P1), perda no fermentador. Um relief
  interrompido com a válvula aberta entra na tabela e no CSV (checkpoints até ali), não estável. Caso de 13/11 no
  FMT2: o relief 1 equalizou certo (P2 ≈ 1,72 bar até 300 s) e perdeu 1 bar antes dos 480 s; o relief 2 foi a zero
  com a válvula aberta. Só esse caso catastrófico gera alerta: um relief com deriva acima do limite fica apenas
  "stable: no" (o alerta de relief caindo foi retirado em 13/11, disparava com −0,1 mbar entre 300 e 480 s).
  O alerta aparece em vermelho no topo de todas as abas da página Calibration até o próximo Start, e vai para o
  arquivo de eventos (`fermenter-volume-alert`).
- Fim no número planejado (ou abaixo de 0,15 bar). O último relief termina assim que o P2 é lido: a válvula é
  desenergizada (o tanque ventila sozinho pela porta R) e a rotina é encerrada, sem esperar a ventilação. Mudança de modo, task ou
  pressão acima da máxima aborta. Dura cerca de 2–3 h.

## Cálculo

Balanço de mols completo (ar ideal): o que o fermentador perde, o tanque
ganha; o tanque começa ventilado, à Patm do início, na temperatura ambiente:

```
V_F = V_E · [(P2 + Patm2)/T_E2 − Patm1/T_E1] / [(P1 + Patm1)/T_F1 − (P2 + Patm2)/T_F2]
```

Com as temperaturas e a Patm constantes, é a fórmula do plano,
`V_E · (T_F/T_E) · P2/(P1 − P2)` (manométricas), mostrada ao lado para
comparação. Sem leitura ambiente válida, usa a do fermentador.

Erro por relief (±0,5 mbar), fermentador de 130 L: 2,5% com 2 L, 0,31% com
19 L, 0,16% com 50 L. Os níveis de pressão devem dar o mesmo volume dentro de
~0,3–0,5%.

### Média do ensaio: ponderada por (P1 − P2)²

O resultado é a média dos reliefs estáveis **ponderada por (P1 − P2)²** (manométricas), o mesmo critério para
qualquer ensaio, sem descartar nenhum relief à mão. O erro de um relief que vem do ruído da pressão vai com
1/(P1 − P2): a 1,8 bar a queda é de ~230 mbar e a 0,5 bar é de ~65 mbar, então um erro de 1 mbar vale 0,4% num
e 1,5% no outro. O peso é o inverso da variância desse erro, e o primeiro relief pesa cerca de 26% enquanto o último pesa
~2%. O desvio padrão também é ponderado (pesos de confiabilidade, `Σw(V − V̄)² / (Σw − Σw²/Σw)`). A página mostra a
média, o desvio, a faixa e o peso do maior relief; o CSV traz a coluna `weight` (parte de cada relief, 0 para os
instáveis). Nos três ensaios de 23/10 e 26/10 (referência pesada: 130,925 kg = 131,312 L) a média ponderada deu
131,28, 130,65 e 131,72 L, em média 131,21 L (−0,07%), com desvio de 0,54 L entre os ensaios; a média simples dava
130,98 L (−0,25%) e a média sem o último relief, 131,11 L.

## Saídas e gravação

- Reliefs que não estabilizaram (`settled1`/`settled2` falsos, "stable: no") ficam na tabela e
  no CSV, mas **fora da média e do desvio padrão**. A página mostra "n of m reliefs used",
  o FMT volume configurado ao lado do resultado, o volume e o peso por relief.
- O botão **Save as new FMT volume** só aparece com a rotina parada e **pelo menos 2 reliefs
  estáveis**; pede confirmação no navegador, grava o `FMTVolume` e um evento de calibração
  `fmt-volume-saved` (volume anterior e novo, desvio, reliefs usados, tanque). Antes, o
  resultado só vai para a RAM (até o próximo uso ou um reboot). Evento ao fim da rotina:
  `fermenter-volume`.
- CSV `/calibration/expansion.csv`: `PovotoCalibration-FermenterVolume-FMT<n>-yyyymmddhhmm.csv`
  (hora local de início; `nodate` sem NTP; prefixo `Incomplete-` se baixado durante a rotina).
  Com a rotina em andamento, o CSV é montado de uma cópia dos reliefs medidos tirada sob
  trava (a página roda na task web, a rotina no loop), sem escrita na flash. Um relief entra na
  tabela, no CSV, na média e no resultado assim que o P2 e o volume são calculados, sem esperar a
  ventilação do tanque; `vent_s` fica vazio até a ventilação terminar (e continua vazio no último relief e se o
  ensaio for abortado durante ela).

Modo debug: a equalização é simulada com o FMT volume (τ 3 s) e esperas
curtas (10–30 s); ao fim da espera máxima o relief é dado como estável (o critério
de 120 s não cabe nela), e a média deve devolver o FMT volume configurado.
