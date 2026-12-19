# Pressão atmosférica (Patm)

Código: `src/AtmosphericPressure.cpp`. A variável global `Patm` (bar) converte a
leitura do sensor, que é manométrica, em pressão absoluta em toda conta de gás e
de Henry. A leitura do sensor e o controle de pressão (alvos e limiares em bar
manométrico) não a usam, nem o controle de temperatura e as regras automáticas.

## Onde entra

No lote (`PressureControl.cpp`, salvo indicação):

- **CO2 dissolvido** (`CO2DissolvedMols`): Henry com
  `p_CO2 = P_abs·(1 − fração de vapor) − P_ar`; a fração de vapor também depende
  de `P_abs`.
- **Vent** (docs/vent.md):
  - tempo de abertura (`planVent`): `ventSeconds`, leitura esperada ao fechar
    (`closeReadingFor`) e limite de segurança;
  - mols ventados (`VentModel::ventMoles`): média logarítmica das pressões
    absolutas; a Patm é a pressão de saída do modelo bocal + saída quadrática
    (`seriesPsi`, β) e entra na razão de vazão CO2/ar;
  - pressão assentada depois do alívio (`isothermalAfter`) e ajuste do expoente
    (`PolytropicFit`), em pressão absoluta;
  - Vh aparente (`apparentHeadspace`): Δ(P/Z) em pressão absoluta.
- **CO2 do headspace** (`headspaceCO2Moles`): `V·p_CO2/(Z·R·T)`, com `p_CO2`
  tirado de `P_abs`.
- **Ar do enchimento** (docs/vent.md, seção 4): a pressão parcial de referência no
  início do lote (`startPressure + Patm`), a redução pela razão das pressões
  absolutas a cada vent, dump ou abertura manual da válvula, e a fração de ar do
  gás ventado.
- **Dump**: o headspace depois do dump por `H·P1_abs/P2_abs`, com a correção
  politrópica.
- **Feedback** (`Feedback.cpp`): o ajuste de `P_abs/T` do teste de vazamento e a
  fração de ar.

Nas calibrações:

- **Ensaio de ventilação** (`VentingTest.cpp`): ajuste da curva (`tauRef`),
  simulação do decaimento, expoente de cada alívio e phi.
- **Hold test** (`HoldTest.cpp`): tempo do vent entre patamares.
- **Tanque de expansão e leak hold** (`ExpansionTank.cpp`, `LeakHold.cpp`):
  pressão de equalização e volume do fermentador.

Só registro: logs Cold e Relief, adições, leituras de SG, rebase de volume,
tarefas, registros dos ensaios e nuvem.

## Sensibilidade do vent

Um erro δ na Patm usada (com a leitura manométrica certa) muda os mols de um vent
e o Vh aparente no mesmo sentido de δ, e o tempo planejado no sentido oposto.
`tests/vent_model.py`, curva k 82,8 / β 1,06, Vh 30 L, queda de 6%, n 1,29,
Patm 0,9286 bar:

| δ | 0,3 bar | 1,0 bar | 1,9 bar |
|---|---|---|---|
| 1 hPa | 0,025% | 0,019% | 0,013% |
| 5 hPa | 0,12% | 0,09% | 0,06% |
| 10 hPa | 0,24% | 0,18% | 0,13% |

Com o SideKick a Patm acompanha o tempo e resta o erro do BMP581. Com a altitude,
δ é a diferença entre a pressão real e a da atmosfera padrão naquela altitude: a
oscilação do dia e as frentes, mais um desvio fixo do local.

## Fontes, em ordem de prioridade

O Povoto **não tem barômetro próprio**: a pressão atmosférica vem do SideKick (o BMP581 fica no
SideKick). Os registros de ensaio de ventilação guardam a fonte como 0 (`sidekick`) ou 1 (`altitude`).

| Fonte | Rótulo | Validade |
|---|---|---|
| Broadcast ESP-NOW do SideKick, pacote `'A'` ("hPa") | `sidekick` | pacote há no máximo 10 min (mesma validade da temperatura ambiente) |
| Altitude configurada na página Settings | `altitude` | sempre |

- Cada fonte medida é a **média móvel de 1 min** (as amostras do último minuto
  antes da mais recente) e precisa estar entre **700 e 1100 hPa**.
- Fonte inválida: a próxima assume, sem intervenção. A troca de fonte não mexe em
  nada acumulado; só afeta os cálculos seguintes.
- Troca automática para uma fonte de prioridade menor: aviso no `/getstatus`
  ("fell back from ... at ..."), sem alarme sonoro, até a fonte melhor voltar.
- A altitude continua sendo o fallback: confira-a mesmo com o SideKick ligado e não a
  mude no meio de um lote. Com a altitude, uma variação real da Patm durante uma rotina longa
  (por exemplo o volume do fermentador, 2–3 h) não é vista.

## Logs e status

- Cold e Relief: `AtmosphericPressure` (bar) e `AtmosphericPressureSource`
  (`sidekick` / `altitude`).
- `/getstatus` (seção de pressão): o valor em uso e a fonte; cada fonte com valor,
  idade e validade (a do SideKick e a altitude).

## SideKick (envio)

Firmware do SideKick, `SideKick/src/Sidekick-ambient.cpp`:

- BMP581 no I²C (SDA 32, SCL 33), lido a 1 Hz;
  a cada 10 s, broadcast `'A'` com a média das leituras válidas desses 10 s.
- Logo depois do `'A'`, no mesmo ciclo de 10 s, vai o `'V'` (Dallas opcional do
  SideKick, docs/thermometers.md): uma leitura, com a conversão pedida 2 s antes;
  leitura inválida não é enviada.
- O pacote `'A'` é novo: Povotos e SideKicks antigos o ignoram, e um Povoto
  novo com um SideKick antigo usa a altitude. O `'V'` continua com um número
  só: os Povotos antigos rejeitam qualquer outro formato.
- O driver do BMP581 (`Common/GambainoBMP581`) é usado só pelo SideKick; o Povoto não o inclui mais.
