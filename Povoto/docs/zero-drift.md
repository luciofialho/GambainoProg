# Deriva térmica do zero do sensor de pressão

Página Calibration, aba **Pressure**, primeira das rotinas ("Zero drift test"): as outras já usam a compensação que ele dá. Código: `src/ZeroDrift.cpp`.
A compensação que usa o resultado está em `docs/pressure-sensor-zero.md`.

## Para que serve

Com o fermentador aberto à atmosfera a pressão manométrica real é zero, então qualquer variação da leitura é do sensor
(e do laço de 4–20 mA). O ensaio mede essa leitura ao longo de um ou mais dias, com a temperatura variando de verdade,
e ajusta a corrente contra a temperatura ambiente. A temperatura do gás do fermentador fica só no CSV (`T_gas_C`).
O ensaio dá a inclinação da compensação e o zero (ponto A) juntos ("Use test zero and slope"), ou só a inclinação
("Use test slope"). A rotina curta "Sensor zero" (`docs/pressure-sensor-zero.md`) passa a ser a reancoragem rápida
do zero quando a inclinação já existe.

Os ensaios de volume de 26/10 pediram, para chegar a 131,312 L, um erro de leitura de −6, +3, +13 e +35 mbar com a
temperatura ambiente em 20,9, 20,5, 19,6 e 16,8 °C (cerca de 9 mbar/°C), e os quatro pontos medidos em 27/10 deram
8 mbar/°C. Este ensaio troca esses pontos esparsos por um registro contínuo.

## Como usar

1. Abra o fermentador à atmosfera (a pressão real tem de ser zero).
2. Modo OFF, sem tarefa em andamento. Marque a confirmação e pressione **Start**.
3. Deixe rodar pelo menos 1 dia. Acompanhe na página o tempo registrado e o mínimo e o máximo das temperaturas; pare
   com **Stop** quando a faixa de temperatura passar de 2 °C. Para sozinho quando a memória enche (7 dias).
4. Baixe o CSV. Os dados ficam só na PSRAM: não reinicie a placa nem faça OTA antes de baixar (nem antes de gravar
   o zero e a inclinação).
5. Com o resultado ok, **"Use test zero and slope"**.

A válvula fica desenergizada. O protetor de tela pode entrar. Se o modo deixar de ser OFF ou uma tarefa começar, o ensaio
termina e guarda o que registrou.

## O que é registrado

Uma amostra por minuto, média das leituras de 1 s do intervalo:

| Coluna | Significado |
|---|---|
| date_time | Hora local da amostra |
| t_s | Segundos desde o início |
| T_amb_C | Temperatura ambiente (Dallas, SideKick ou BrewCore: a fonte usada pelo ensaio de volume) |
| T_gas_C | Temperatura do gás do fermentador (com o fermentador vazio é o ar; o termômetro do líquido, se não houver o do headspace) |
| T_chip_C | Temperatura interna do ESP32 (`temperatureRead()`), média do intervalo, com uma casa decimal; apenas diagnóstico, não usada no ajuste |
| I_mA, I_min_mA, I_max_mA | Corrente filtrada do INA226: média, mínimo e máximo das leituras do intervalo |
| P_bar | Leitura sem corte (negativa abaixo do zero calibrado), a partir da corrente média, pela reta do início do ensaio |
| p0_mA, pB_mA, pB_bar | A reta do sensor no início do ensaio |
| build | Versão do firmware |

## Ajustes mostrados na página

Mínimos quadrados da corrente (mA) contra a temperatura ambiente (°C), sobre as amostras com temperatura ambiente e
corrente > 0, **descartados os primeiros 30 min** (aquecimento da placa; `DRIFT_WARMUP_SECONDS`). No domínio da
corrente o ajuste não depende da reta gravada; as grandezas em mbar usam o ganho da reta gravada,
`1000 · pB_bar / (pB − p0)`, como antes. A tabela mostra: número de amostras do ajuste, faixa de temperatura,
**inclinação** (mbar/°C), seu erro-padrão, R², o desvio-padrão dos resíduos, a variação da reta ao longo da faixa e
a inclinação dos resíduos contra o tempo (mbar/dia: deriva que não é térmica; só informação). O ajuste só aparece
com 10 amostras e 0,5 °C de faixa.

Abaixo da tabela: o zero do ensaio, `Ī` (mA) a `T̄` (°C), e a diferença para o zero gravado levado a `T̄` pela
inclinação do ensaio (mA e mbar).

FMT1, 27–28/10 (24,7 h, 15,9–21,2 °C, `tests/zero_drift_bench.py`): sem o descarte, −7,28 mbar/°C, R² 0,981, desvio
1,48 mbar, 1481 amostras; com o descarte, −7,27 ± 0,03 mbar/°C, R² 0,980, desvio 1,49 mbar, 1452 amostras,
`Ī` = 2,6319 mA a `T̄` = 17,57 °C, +26,0 mbar acima do p0 da época (2,4680 mA, sem temperatura), resíduos
+2,5 mbar/dia contra o tempo.

## Zero e inclinação

O zero com menor incerteza de uma reta de mínimos quadrados é o seu ponto médio: a corrente média na temperatura
média. Os dois só são coerentes juntos (o zero em `T̄` vale com a inclinação do mesmo ensaio), então são gravados
numa operação só.

- **"Use test slope"** (no campo da compensação; grava com Save): faixa ≥ 2 °C, R² ≥ 0,8, |inclinação| ≥ 3
  erros-padrão, inclinação válida, ensaio parado.
- **"Use test zero and slope"**: os mesmos critérios e desvio dos resíduos ≤ 2 mbar
  (`DRIFT_ZERO_MAX_RESIDUAL_MBAR`). Só em OFF, sem task, relief nem outra rotina; confirmação no navegador. Grava:
  - `pressure0Current = Ī`, `pressure0Celsius = T̄`;
  - `pressure1Current += Ī − (p0 + s·(T̄ − T0))`, com `s` a inclinação **do ensaio** em mA/°C e `T0` o
    `pressure0Celsius` antigo (sem ele, o p0 antigo como está). `pressure1Celsius` não muda. É a inclinação nova
    porque depois de gravar os dois pontos são levados à temperatura por ela: o desvio aditivo que o ensaio vê em
    `T̄` é o que sobra contra o ponto A antigo levado por essa mesma inclinação;
  - `pressureDriftSlope` em mbar/°C pelo vão que fica gravado (`pB − p0` novos), para que a compensação desloque
    o zero exatamente pelos mA/°C medidos (o vão muda uma fração de 1% quando `T0 ≠ T̄`);
  - `pressureDriftSlopeError` (NVS `driftSlopeSe`): o erro padrão da inclinação na mesma escala,
    `slopeError × newSlope / slope`, porque o resultado do ensaio se perde no reboot. Ele entra no qui-quadrado do
    ensaio de ventilação (`docs/venting-test.md`, seção 2). Uma inclinação digitada, ou posta pelo "Use test slope"
    (que só preenche o campo), fica sem erro padrão (NAN; o ensaio de ventilação usa 10% dela); mudar só as
    temperaturas de referência não o apaga.
  Depois de gravar, a pressão lida com as amostras do próprio ensaio fica em 0 em toda a faixa (bench).
- Sem `pressure1Celsius` (placa nova, ponto B ainda não medido) a compensação fica desligada até o P1b gravar o
  ponto B com a sua temperatura; a página avisa.
- O mesmo resultado não é gravado duas vezes (até o próximo Start). O resultado é recalculado das amostras na
  PSRAM: vale depois do Stop, não depois de um reboot.
- Evento `zero-from-drift-test`: zero antigo e novo (mA e °C), inclinação antiga e nova (a nova com o erro padrão), diferença (mA e mbar),
  amostras, faixa de temperatura, desvio dos resíduos e build.

Quanto menor o desvio dos resíduos e o erro da inclinação, melhor a entrada. Uma inclinação estável entre ensaios de
dias diferentes sustenta a compensação; inclinações diferentes sugerem que a variável escolhida é só um substituto da
temperatura que o sensor realmente sente.

## Limites

- A faixa de temperatura do ensaio é o que limita a conclusão: um dia comum varia 3–5 °C.
- A temperatura ambiente pode vir de outro equipamento (ESP-NOW); se faltar, a coluna fica vazia e o ajuste correspondente
  não aparece.
- O ensaio só muda a calibração pelos botões. A leitura ao vivo do ensaio na página é a da reta gravada, sem a
  compensação; a do CSV, a da reta do início do ensaio.
