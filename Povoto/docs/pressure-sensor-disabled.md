# Sensor de pressão desabilitado

Contingência para uma falha do sensor de pressão (transmissor, loop ou INA226):
o Povoto segue como controlador de temperatura, sem alarme contínuo. Pode ser
ligado e desligado a qualquer momento, inclusive no meio de um lote.

## Onde

Calibração, aba Pressure: "Disable pressure sensor" e Save. O estado fica no
NVS (`pressDisabled`, docs/NVS-storage.md) e sobrevive a reboot. Não entra no
backup JSON. A troca é recusada enquanto uma rotina de calibração roda; o
handler só grava o flag, e o loop principal aplica a mudança
(`applyPressureSensorDisabledChange()` em `src/PressureControl.cpp`).

## Com o sensor desabilitado

| Item | Comportamento |
|---|---|
| Leitura | o INA226 continua lido e filtrado (`currentReading`) e sondado a cada 2 s; a conversão corrente → pressão não é feita; `ControlData.pressure` = 0 |
| `pressureReadingValid()` | false (gráficos, regras automáticas por pressão, Feedback "pressure sensor") |
| TFT, menu, dashboard, página Control | pressão "N/A" |
| `/getstatus` | "Measured pressure: N/A"; a linha INA (corrente filtrada e momentânea, shunt) continua |
| Nuvem | `pr` null e bit `flags & 8` (`GRAPH_PRESSURE_DISABLED`): dashboard mostra N/A em vez de ERR |
| Google log | coluna Pressure vazia; Brewfather sem pressão |
| Alarme do sensor de pressão | não dispara |
| Vents | nenhum: nem no set point nem na pressão máxima de segurança; "Relief once" bloqueado. Valve override Open/Closed continua manual |
| Set point de pressão | mantido e ignorado |
| Rotinas de calibração com pressão (zero, ponto B, ensaio de deriva, venting test, leak, hold test, tanque de expansão) | não iniciam; os campos dos pontos A/B, temperaturas e inclinação ficam readonly e o Save os mantém |

**Segurança:** sem vent de segurança, o fermentador fica protegido só pela
válvula de alívio mecânica.

## Balanço de CO2 congelado

Como no Conditioning (docs/conditioning.md): `processPressure()` só recalcula
SG/ABV a partir dos contadores; ejetado, headspace, dissolvido, estados do CO2
dissolvido e janelas Dump/Gas não andam. Ao desabilitar, a janela do gCO2/L/d
(e a média de Henry) é esvaziada e o arquivo de buffers invalidado: gCO2/L/d
informado = 0 e as regras por taxa não disparam com uma taxa velha.

O CO2 produzido enquanto desabilitado não é contado; SG e ABV ficam parados
no valor do momento em que o sensor foi desabilitado.

## Volta (habilitar)

- As referências recomeçam (`requestDerivedStateRestoreFromCounters()`):
  buffer do gCO2, base do CO2 produzido, baseline do gás. A diferença entre o
  estado congelado e a pressão nova não entra como produção nem como dívida.
- O estado do CO2 dissolvido não muda (diferente da volta do Conditioning, a
  fermentação pode estar ativa); a transição do gCO2 recomeça.
- A estabilidade de pressão volta a UNSTABLE: precisa entrar na faixa de novo.

## Limitações

- Após um reboot com o sensor desabilitado, o CO2 no headspace (não
  persistido) é recalculado com 0 bar: o total de CO2 exibido cai por essa
  parcela. SG e ABV não mudam (vêm do integral persistido).
- Um lote iniciado com o sensor desabilitado grava a pressão inicial 0.
