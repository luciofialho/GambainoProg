# Zero do sensor de pressão

Código: `src/SensorZero.cpp`; página Calibration, aba **Pressure**, seção "Sensor zero".
Procedimento de operação: `docs/manual-calibracao-manutencao.md`, P1.

O zero de calibração vem do ensaio de deriva (`docs/zero-drift.md`), que dá o zero e a inclinação juntos ("Use
test zero and slope"). Esta rotina de 5 min é a **reancoragem rápida** do zero quando a inclinação já existe: ela
leva o zero gravado à temperatura do momento pela compensação e grava a diferença que sobra.

## Por que pela corrente

`convertCurrentToPressure()` corta em 0 qualquer corrente abaixo de
`FMTData.pressure0Current` (e qualquer pressão negativa). Ler "0,000 bar" com o
fermentador aberto não prova que o zero está certo: um zero gravado acima da
corrente real fica escondido. A rotina trabalha com a corrente filtrada (a
mediana de 9 amostras do INA226) e com `convertCurrentToPressureUnclipped()`, a
mesma curva de calibração sem o corte.

## Rotina

- Só em OFF, sem task nem outra rotina de calibração, com o INA226 presente.
- **Não abre válvula nenhuma**: o operador abre o fermentador para a atmosfera
  (de preferência uma abertura em cima e outra embaixo) e confirma na página.
- Mede por 5 min (fixo, sem opção) uma amostra por segundo, só de
  leituras novas; uma leitura 0 (o filtro sinaliza instabilidade assim) é
  descartada. Mudança de modo, task ou sensor aborta.
- Resultado: corrente média, desvio padrão, amplitude das médias de 10 s,
  tendência (inclinação dos mínimos quadrados × duração), zero gravado e a
  diferença em mA e em mbar, sem corte. A conversão para mbar usa a inclinação
  da calibração perto do zero, `pressure1Bar / (pressure1Current − pressure0Current)`.
- **"Unstable reading"** (sem botão de gravar): desvio padrão > 1 mbar,
  amplitude das médias de 10 s > 3 mbar, |tendência| > 2 mbar ou mais de 5%
  das leituras descartadas. A amplitude é das médias de 10 s, não das leituras:
  com o ruído de uma leitura (~0,5 mbar), a amplitude de 300 leituras passaria
  de 1 mbar sem nenhum problema. Os limites de amplitude e tendência (antes 1 e
  0,5 mbar) foram afrouxados após testes na bancada: a placa recém-aquecida
  mostrou deriva lenta repetível de ~1,3 mbar em 5 min, abaixo da precisão do
  sensor (~5-10 mbar), e gás fluindo ou fermentador fechado dão desvios maiores.
- Aquecimento (transmissor e INA226): a página orienta manter a placa ligada há pelo menos 30 min.
  O firmware não mede nem exige: quem calibra é responsável por isso (um reinício por OTA não
  esfria a placa, e o relógio de boot não saberia).
- A rotina registra a média da temperatura ambiente (a da compensação, abaixo; vazia se menos da metade das
  amostras a tiver). Com a compensação ativa, o zero gravado é levado a essa temperatura antes da diferença:
  a diferença mostrada é só o que a deriva térmica não explica.
- **"Save zero"**: `pressure0Current` passa a ser a corrente média e `pressure0Celsius` a temperatura média;
  `pressure1Current` se desloca pela mesma diferença (um desvio de zero do transmissor ou do shunt é aditivo:
  o ganho fica; `pressure1Celsius` não muda). Com a compensação ativa e sem temperatura no ensaio, não grava.
  Nada é gravado sem o botão;
  o mesmo resultado não é gravado duas vezes. A gravação entra nos eventos de
  calibração.

## Ponto B (ganho)

O ponto B grava também a Patm medida (`pressure1Patm`; ver a seção da referência selada).

A conversão é uma reta pelos pontos A (0 bar) e B (página Calibration). A corrente filtrada e a
pressão sem corte ficam no `/getstatus`. O ponto B se mede com a rotina "Point B reading"
(`startSensorPointB`, mesmo motor do zero):

- Só em OFF, sem task nem outra rotina, com o INA226 presente e a calibração válida. Não abre válvula:
  o operador mantém um patamar estável de pressão (acima de 0,5 bar e abaixo da pressão de segurança)
  com o regulador e **espera 5 min** antes de iniciar, para a temperatura do gás assentar.
- O operador digita a pressão lida no manômetro digital de referência e confirma que está estável.
- Mede por 2 min (fixo): uma amostra por segundo, blocos de 10 s, os mesmos critérios do zero
  (desvio padrão ≤ 1 mbar, amplitude das médias de 10 s ≤ 3 mbar, |tendência| ≤ 2 mbar ao longo
  dos 2 min, no máximo 5% das leituras descartadas, em mbar pela inclinação da reta gravada). Placa
  ligada há pelo menos 30 min: orientação na página, sem bloqueio.
- Resultado: corrente média, desvio, amplitude, tendência, a pressão que a reta gravada lê nessa
  corrente contra a referência (mbar) e a diferença da corrente em relação ao ponto B gravado.
- **"Save point B"**: a pressão de referência, a corrente média e a temperatura ambiente média passam a ser
  `pressure1Bar`, `pressure1Current` e `pressure1Celsius` (exige corrente acima do ponto A e referência acima de 0,5 bar e abaixo da pressão
  de segurança). Nada é gravado sem o botão; o mesmo resultado não é gravado duas vezes; evento
  `sensor-point-b`. Faça o zero antes: o Save zero desloca os dois pontos.
- A incerteza do ganho passa a ser a do manômetro de referência. Um ganho constante também é absorvido
  pela curva do ensaio de ventilação e pela SG.

## Compensação da deriva térmica do zero

Aba Pressure, logo depois dos pontos A e B (o ensaio de deriva é a primeira das rotinas, abaixo). O zero do sensor deriva com a temperatura ambiente (FMT1, 27/10: −45,9 µA/°C
= −7,3 mbar/°C). O atraso está em aberto: no ensaio de 27/10 a temperatura atrasada ~10 min melhora o ajuste
(desvio 1,49 → 1,32 mbar), e o ensaio de ventilação de 08/12 também pede um atraso; nos ensaios cruzados de
08–09/12 o melhor ajuste é sem atraso. O ganho não é compensado.

- Campos: temperatura de referência dos pontos A e B (`pressure0Celsius`, `pressure1Celsius`; vazio =
  desconhecida), na terceira coluna ao lado da corrente, e a deriva `pressureDriftMicroamp` (µA/°C, 0 = sem
  compensação; abaixo do campo, o equivalente em mbar/°C pelo ganho da reta). Os três são editáveis; as rotinas
  de zero e de ponto B gravam as temperaturas, e o botão "Use test slope" copia a inclinação do ensaio de deriva
  (`docs/zero-drift.md`) para o campo (grava com Save).
- Conversão (`convertCurrentToPressureAt`): cada ponto é levado da sua temperatura de referência à
  temperatura ambiente T, deslocando a corrente em `s / 1000 × (T − T_ponto)` mA (s em µA/°C: não depende do
  ganho); a reta passa pelos dois pontos deslocados. Com os pontos em temperaturas diferentes o ganho sai dos
  dois levados à mesma temperatura.
- Ativa só com a deriva diferente de 0 e as duas temperaturas de referência. O Save recusa deriva sem as duas.
- T é a temperatura ambiente (Dallas, SideKick ou BrewCore); a última válida vale por 10 min e depois disso a
  conversão usa a reta gravada (sem compensação) e a página avisa.
- O alarme do sensor (faixa de corrente) usa a reta gravada: a margem de 1,5 mA cobre a deriva.
- "Use test slope" só aparece com o ensaio parado, faixa de temperatura ≥ 2 °C, R² ≥ 0,8 e |inclinação| ≥ 3
  erros-padrão. O erro-padrão supõe resíduos independentes, e as amostras de 1 min são correlacionadas: a
  faixa e o R² são os critérios que pesam. "Use test zero and slope" grava também o zero (desvio dos resíduos
  ≤ 4 mbar; evento `zero-from-drift-test`; `docs/zero-drift.md`).
- Mudanças digitadas entram nos eventos (`drift-compensation-edited`).

## Compensação da pressão atmosférica (referência selada)

Os sensores do FMT1 e do FMT2 (wzyddz YD6080, manométricos) leem a pressão atmosférica 1:1: no ensaio de deriva de
09–10/12/2026 (2,9 hPa de variação, correlação −0,2 com a temperatura) o coeficiente fixo em +1 mbar/hPa deixou o
desvio dos resíduos do FMT1 em 1,16 mbar contra 1,60 com 0, e o coeficiente livre deu +0,99 ± 0,06 com a temperatura
atrasada 10 min. É a assinatura de uma referência selada: a leitura é a pressão absoluta menos a de uma câmara
fechada. Não há meio-termo (0 = respiro livre, 1 = selado), por isso é uma caixa de seleção e não um coeficiente.

- Campos: caixa "Sealed reference: compensate the atmospheric pressure (1 mbar/hPa)"
  (`pressurePatmCompensation`) e a Patm de referência dos pontos A e B (`pressure0Patm`, `pressure1Patm`, hPa;
  vazio = desconhecida), editáveis. As rotinas de zero, de ponto B e o "Use test zero and slope" gravam a Patm
  medida pelo SideKick (média das amostras; ela precisa existir em pelo menos metade delas).
- Conversão (`convertCurrentToPressureAt`): além da temperatura, cada ponto é levado da sua Patm à Patm atual,
  deslocando a corrente em `(Patm − Patm_ponto) / g` mA, com `g` o ganho da reta em mbar/mA. O ganho sai do ponto B
  levado à temperatura e à Patm do ponto A: `g = (1000·pB + Patm_B − Patm_A) / (I_B + s·(T_A − T_B) − I_A)`. Um
  ponto B sem Patm usa a do ponto A (os pontos B anteriores a 10/12/2026; o erro de ganho fica abaixo de ~0,5%).
- Ativa só com a caixa marcada e a Patm do ponto A. O Save recusa a caixa sem ela. As rotinas recusam gravar com a
  caixa marcada e sem Patm medida durante a medição.
- Patm atual: só a medida do SideKick (a estimativa pela altitude é constante). A última medida vale sem limite de
  tempo; o `/getstatus` mostra a idade dela. Antes da primeira medida depois do boot não há compensação da Patm.
- `/getstatus`, linha "Zero compensation": quanto cada parte tira da leitura (mbar), a temperatura e a Patm usadas
  e as de referência.
- A pressão absoluta dos cálculos de CO2 continua sendo a manométrica + Patm.
- Mudanças digitadas entram nos eventos (`patm-compensation-edited`).

## Casas decimais

Os campos de corrente (pontos A e B) e a pressão do ponto B mostram 3 casas (0,001 mA ≈ 0,125 mbar, perto
do LSB do INA226 de ~0,0008 mA); as rotinas mostram 4. O Save da página só altera um ponto que difere do
gravado por mais que o arredondamento, para não regravar arredondado o que o Sensor zero e o Point B
guardam com mais dígitos.

## Eventos de calibração

`src/CalibrationEvents.cpp`: uma linha por evento em `/calevents.txt` na
partição `persist` ("hora local;tipo;detalhes"); acima de 16 KB a metade mais
antiga sai. A página Calibration mostra os 10 últimos; `/calibration/events.txt`
baixa o arquivo. A tag `te-final` não lê esse arquivo.
