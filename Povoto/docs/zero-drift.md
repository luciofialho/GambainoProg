# Deriva térmica do zero do sensor de pressão

Página Calibration, aba **Pressure**, primeira das rotinas ("Zero drift test"): as outras já usam a compensação que ele dá. Código: `src/ZeroDrift.cpp`.
A compensação que usa o resultado está em `docs/pressure-sensor-zero.md`.

## Para que serve

Com o fermentador aberto à atmosfera a pressão manométrica real é zero, então qualquer variação da leitura é do sensor
(e do laço de 4–20 mA). O ensaio mede essa leitura ao longo de um ou mais dias, com a temperatura variando de verdade,
e ajusta a corrente contra a temperatura ambiente. As temperaturas do fermentador (`T_ferm_C`, `T_gas_C`) ficam só no CSV.
O ensaio dá a inclinação da compensação e o zero (ponto A) juntos ("Use test zero and slope"), ou só a inclinação
("Use test slope"). A rotina curta "Sensor zero" (`docs/pressure-sensor-zero.md`) passa a ser a reancoragem rápida
do zero quando a inclinação já existe.

Os ensaios de volume de 26/10 pediram, para chegar a 131,312 L, um erro de leitura de −6, +3, +13 e +35 mbar com a
temperatura ambiente em 20,9, 20,5, 19,6 e 16,8 °C (cerca de 9 mbar/°C), e os quatro pontos medidos em 27/10 deram
8 mbar/°C. Este ensaio troca esses pontos esparsos por um registro contínuo.

## Como usar

1. Abra o fermentador à atmosfera (a pressão real tem de ser zero).
2. Modo OFF, sem tarefa em andamento, com temperatura ambiente e Patm medida (SideKick) chegando. Marque a confirmação
   e pressione **Start**.
3. Deixe rodar pelo menos 1 dia. Acompanhe na página o tempo registrado e o mínimo e o máximo das temperaturas; pare
   com **Stop** quando a faixa de temperatura passar de 2 °C. Para sozinho quando a memória enche (7 dias).
4. Baixe o CSV. Os dados ficam só na PSRAM: não reinicie a placa nem faça OTA antes de baixar (nem antes de gravar
   o zero e a inclinação).
5. Com o resultado ok, **"Use test zero and slope"**.

A válvula fica desenergizada. O protetor de tela pode entrar. Se o modo deixar de ser OFF ou uma tarefa começar, o ensaio
termina e guarda o que registrou.

Temperatura ambiente e Patm são obrigatórias (desde 20/12/2026; o ensaio do Aimbere de 20/12 seguiu sem as duas desde
~19:43, e nenhuma dessas amostras entrava no ajuste). Sem as duas o **Start** recusa ("No ambient temperature", "No
measured Patm (SideKick)"). Durante o ensaio, uma leitura com mais de 2 min (`DRIFT_SOURCE_MAX_AGE_MS`; o SideKick manda
as duas a cada 10 s) não conta, e um intervalo inteiro sem uma delas termina o ensaio ("Stopped (ambient temperature
lost)" / "Stopped (Patm lost)"), sem esse intervalo e com o resto guardado: a perda aparece em até ~3 min, e não depois
dos 10 min em que as fontes expiram. O ambiente de um Dallas próprio da placa conta sempre como novo.

## O que é registrado

Uma amostra por minuto, média das leituras de 1 s do intervalo:

| Coluna | Significado |
|---|---|
| date_time | Hora local da amostra |
| t_s | Segundos desde o início |
| T_amb_C | Temperatura ambiente (Dallas, SideKick ou BrewCore: a fonte usada pelo ensaio de volume) |
| T_ferm_C | Termômetro do fermentador (o do controle, do líquido), com o offset. Desde 14/12/2026 |
| T_gas_C | Temperatura do gás do fermentador (com o fermentador vazio é o ar): o termômetro do headspace; sem ele, o do líquido (igual a T_ferm_C) |
| Patm_hPa | Pressão atmosférica medida (SideKick, BMP581), média do intervalo das leituras com até 2 min (o valor da altitude é constante e não entra). Desde 09/12/2026 |
| I_mA, I_min_mA, I_max_mA | Corrente filtrada do INA226: média, mínimo e máximo das leituras do intervalo |
| P_bar | Leitura sem corte (negativa abaixo do zero calibrado), a partir da corrente média, pela reta do início do ensaio |
| p0_mA, pB_mA, pB_bar | A reta do sensor no início do ensaio |
| build | Versão do firmware |

## Ajustes mostrados na página

Mínimos quadrados da corrente (mA) contra a temperatura ambiente (°C), sobre as amostras com temperatura ambiente e
corrente > 0, **descartados os primeiros 30 min** (aquecimento da placa; `DRIFT_WARMUP_SECONDS`). No domínio da
corrente o ajuste não depende da reta gravada; as grandezas em mbar usam o ganho da reta gravada,
`1000 · pB_bar / (pB − p0)`, como antes. A tabela mostra: número de amostras do ajuste, faixa de temperatura,
**inclinação** em µA/°C (a que é gravada) e seu erro-padrão, a mesma em mbar/°C pelo ganho da reta gravada, R², o
desvio-padrão dos resíduos, a variação da reta ao longo da faixa e a inclinação dos resíduos contra o tempo
(mbar/dia: deriva que não é térmica; só informação). O ajuste só aparece com 10 amostras e 0,5 °C de faixa.

Desde 09/12/2026 a inclinação é gravada em **µA/°C**, a corrente do transmissor por grau: não depende do ganho da
reta (um ganho errado, ou o ponto B medido de novo, não muda a correção) nem do shunt da placa. Antes era mbar/°C
pelo vão gravado; esse valor não é lido nem convertido (`docs/NVS-storage.md`).

**Ajuste com a pressão atmosférica** (só informação, nunca gravado): com pelo menos 10 amostras com `Patm_hPa`,
0,5 °C e 0,5 hPa de faixa, a corrente é ajustada contra a temperatura ambiente **e** a pressão atmosférica. A página
mostra a inclinação em µA/°C com a pressão no ajuste, o coeficiente da pressão em mbar/hPa com o erro-padrão e o
desvio dos resíduos. Um sensor manométrico com o respiro livre não vê a pressão atmosférica com o fermentador
aberto (≈ 0 mbar/hPa); perto de +1 mbar/hPa a leitura segue o barômetro como a de um sensor de referência selada
(respiro bloqueado), e então parte da "deriva térmica" pode ser o gás de referência preso (≈ −3 mbar/°C a 930 hPa)
somado à correlação diária entre pressão e temperatura. Motivo: os ensaios cruzados de 08–09/12/2026 (sensores
do FMT1 e do FMT2 trocados) deram −5,3 e −5,8 mbar/°C, com as duas leituras andando juntas (correlação 0,999),
quando antes da troca eram −7,6 e −1,0.

Abaixo da tabela: o zero do ensaio, `Ī` (mA) a `T̄` (°C), e a diferença para o zero gravado levado a `T̄` pela
inclinação do ensaio (mA e mbar).

FMT1, 27–28/10 (24,7 h, 15,9–21,2 °C, `tests/zero_drift_bench.py`): sem o descarte, −7,28 mbar/°C, R² 0,981, desvio
1,48 mbar, 1481 amostras; com o descarte, −45,85 ± 0,17 µA/°C = −7,27 ± 0,03 mbar/°C, R² 0,980, desvio 1,49 mbar, 1452 amostras,
`Ī` = 2,6319 mA a `T̄` = 17,57 °C, +26,0 mbar acima do p0 da época (2,4680 mA, sem temperatura), resíduos
+2,5 mbar/dia contra o tempo.

## Tipo do sensor: respiro livre ou referência selada

Desde 10/12/2026 o ensaio decide se a leitura segue a pressão atmosférica. Sobre as amostras do ajuste que têm
`Patm_hPa`, a corrente é ajustada contra a temperatura com o coeficiente da pressão **fixo** em 0 (respiro livre) e em
1 mbar/hPa (referência selada: cada corrente é levada à Patm média pelo ganho da reta gravada). A página mostra as
duas linhas (amostras, µA/°C, mbar/°C, desvio dos resíduos) e o veredito:

- **sealed** quando o desvio do ajuste com 0 é pelo menos 15% maior que o do ajuste com 1 (`DRIFT_PATM_MIN_RATIO`);
  **vented** no caso contrário;
- **undecided** com menos de 2 hPa de faixa de Patm (`DRIFT_PATM_MIN_RANGE_HPA`), com |correlação| entre a
  temperatura e a Patm acima de 0,7 (`DRIFT_PATM_MAX_CORRELATION`: as duas hipóteses se confundem) ou com os
  desvios a menos de 15% um do outro.

O ajuste da tabela principal (o que é gravado) é o da hipótese do veredito; indecidido, o da caixa atual. O ajuste com
o coeficiente livre continua na página, só como informação. Em 09–10/12/2026 o FMT1 daria sealed (1,60 contra
1,16 mbar) e o FMT2 undecided (4,59 contra 4,95 mbar: a deriva noturna de ~16 mbar do FMT2 domina).

## Zero e inclinação

O zero com menor incerteza de uma reta de mínimos quadrados é o seu ponto médio: a corrente média na temperatura
média. Os dois só são coerentes juntos (o zero em `T̄` vale com a inclinação do mesmo ensaio), então são gravados
numa operação só.

- **"Use test slope"** (no campo da compensação; grava com Save): faixa ≥ 2 °C, R² ≥ 0,8, |inclinação| ≥ 3
  erros-padrão, inclinação válida, ensaio parado.
- **"Use test zero and slope"**: os mesmos critérios e desvio dos resíduos ≤ 4 mbar
  (`DRIFT_ZERO_MAX_RESIDUAL_MBAR`; era 2 até 14/12/2026: o ensaio de 11–14/12, de 20 a 29 °C, deixou 1,8 mbar no
  FMT1 e 3,2 no FMT2, a maior parte comum aos dois sensores, ou seja, do termômetro ambiente e não do sensor; a
  noite do salto do zero do FMT2, 09–10/12, deixou 5,4). Só em OFF, sem task, relief nem outra rotina; confirmação no navegador. Grava:
  - `pressure0Current = Ī`, `pressure0Celsius = T̄`, `pressure0Patm` = Patm média das amostras do ajuste;
  - `pressurePatmCompensation` = a hipótese do ajuste (sealed = ligada);
  - `pressure1Current += Ī − (p0 + s·(T̄ − T0))`, com `s` a inclinação **do ensaio** em mA/°C e `T0` o
    `pressure0Celsius` antigo (sem ele, o p0 antigo como está); num ajuste sealed o p0 antigo também é levado da sua
    Patm à Patm média, quando a tem. `pressure1Celsius` e `pressure1Patm` não mudam. É a inclinação nova
    porque depois de gravar os dois pontos são levados à temperatura por ela: o desvio aditivo que o ensaio vê em
    `T̄` é o que sobra contra o ponto A antigo levado por essa mesma inclinação;
  - `pressureDriftMicroamp` (NVS `driftUa`): a inclinação medida, em µA/°C;
  - `pressureDriftMicroampError` (NVS `driftUaSe`): o erro padrão dela, em µA/°C, porque o resultado do ensaio se
    perde no reboot. Convertido para mbar/°C pelo ganho da reta, ele entra no qui-quadrado do
    ensaio de ventilação (`docs/venting-test.md`, seção 2). Uma inclinação digitada, ou posta pelo "Use test slope"
    (que só preenche o campo), fica sem erro padrão (NAN; o ensaio de ventilação usa 10% dela); mudar só as
    temperaturas de referência não o apaga.
  Depois de gravar, a pressão lida com as amostras do próprio ensaio fica em 0 em toda a faixa (bench).
- Sem `pressure1Celsius` (placa nova, ponto B ainda não medido) a compensação fica desligada até o P1b gravar o
  ponto B com a sua temperatura; a página avisa.
- O mesmo resultado não é gravado duas vezes (até o próximo Start). O resultado é recalculado das amostras na
  PSRAM: vale depois do Stop, não depois de um reboot.
- Evento `zero-from-drift-test`: zero antigo e novo (mA, °C e hPa), compensação da Patm antiga e nova e o veredito,
  inclinação antiga e nova em µA/°C (a nova com o erro
  padrão e o equivalente em mbar/°C), diferença (mA e mbar), amostras, faixa de temperatura, desvio dos resíduos e
  build. O evento `zero-drift` (fim do ensaio) traz a inclinação em µA/°C e mbar/°C e, com pressão medida, o ajuste
  com a pressão atmosférica livre e os ajustes vented/sealed com o veredito.

Quanto menor o desvio dos resíduos e o erro da inclinação, melhor a entrada. Uma inclinação estável entre ensaios de
dias diferentes sustenta a compensação; inclinações diferentes sugerem que a variável escolhida é só um substituto da
temperatura que o sensor realmente sente.

## Limites

- A faixa de temperatura do ensaio é o que limita a conclusão: um dia comum varia 3–5 °C.
- A temperatura ambiente e a Patm vêm de outro equipamento (ESP-NOW); se uma delas faltar o ensaio termina (seção
  "Como usar").
- O ensaio só muda a calibração pelos botões. A leitura ao vivo do ensaio na página é a da reta gravada, sem a
  compensação; a do CSV, a da reta do início do ensaio.
