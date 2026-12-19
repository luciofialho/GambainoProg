# Termômetros Dallas

Vários DS18B20 no mesmo barramento (pino `PINDALLAS`), cada um com um papel.
Código: `DallasSensors.cpp`; resolução das temperaturas em
`updateEnvironmentTemperatures()` (`TermperatureControl.cpp`).

| Papel | Com sensor atribuído | Sem sensor atribuído |
|---|---|---|
| Fermentador (`dallasTemperature`) | o sensor atribuído | sem leitura: controle de temperatura em IDLE |
| Ambiente (`environmentTemp`) | o sensor atribuído | o valor recebido por ESP-NOW (pacote `'V'`, expira em 10 min): o do SideKick (Dallas próprio, opcional, no GPIO 17; é procurado de novo a cada minuto) antes do do BrewCore |
| Headspace (`gasTemperature()`) | o sensor atribuído, enquanto tiver leitura válida (60 s); depois, o do fermentador | o do fermentador |

- Com sensor atribuído não há fallback: se ele parar de responder, a última
  leitura válida vale por 60 s (a mesma tolerância do fermentador) e depois o
  valor passa a inválido (`NOTaTEMP`). O ambiente não volta ao ESP-NOW.
- Nada é escolhido automaticamente, nem na atualização a partir do firmware de
  um sensor só: todo papel é atribuído na página. Se o termômetro do fermentador
  falhar, outro sensor (o do ambiente, por exemplo) nunca assume o controle, o
  que poderia congelar a cerveja.
- Alarme: em Fermenting ou Conditioning, com alvo de temperatura definido, sem
  termômetro do fermentador (não atribuído, ou sem leitura válida há 2 min) o
  Povoto alarma (3 bipes por minuto, tela vermelha,
  LEDs; `docs/alarms.md`). Com 85 ou -127 por 60 s, a temperatura considerada
  deixa de ser a última boa e o controle fica parado; o alarme vem aos 2 min.
  Vale também no modo debug (os 18 °C fictícios
  esconderiam o problema); não toca com a temperatura sobrescrita na página de
  debug.
- O remetente do `'V'` é reconhecido pelo MAC do peer SideKick; qualquer outro
  é tratado como BrewCore. O `/getstatus` mostra a fonte em uso (`Dallas`,
  `SideKick`, `BrewCore` ou `none received`). docs/atmospheric-pressure.md.
- Sem ambiente válido (nada recebido há mais de 10 min e sem Dallas de
  ambiente), `environmentTemp` fica inválido e as colunas ficam vazias.
  `environmentTemp` vai para os logs (EnvironmentTemperature) e para o
  Brewfather (`ext_temp`).
- **Headspace** (opcional; por ora só no FMT1: sonda de 15 cm em poço longo pela
  porta tri-clamp, ponta no gás, sem tocar o líquido nem o krausen alto): a
  temperatura do gás, `gasTemperature()`. Sem chave de configuração: atribuído e
  com leitura válida, vale ele; sem atribuição ou sem leitura válida por 60 s
  (a tolerância dos outros papéis), vale a do fermentador, sem alarme. Nunca
  assume o controle de temperatura. Henry e o CO2 dissolvido continuam com a
  temperatura do líquido. Origem: `gasTemperatureSource()`, `headspace` ou
  `liquid`. Uma sonda curta perto da tampa erra por condução pela haste
  (~10–20% da diferença ambiente–gás com ~10 cm de imersão): conferir puxando a
  sonda 3–4 cm num dia com o ambiente bem diferente da cerveja e isolar a
  conexão por fora. Log Cold: coluna `HeadspaceTemperature` (vazia sem sensor
  ou sem leitura). `/getstatus`: o papel, a leitura e "Gas temperature: ...
  (headspace / liquid)". O vent usa essa temperatura na vazão e nos mols do
  headspace (`docs/vent.md`; colunas `GasTemperature` e `GasTemperatureSource`
  do Relief).

## Configuração

Página Fermenter settings (`/fmtsettings`; `/fmtdata` redireciona), seção "Thermometers (Dallas)": tabela com os IDs
(ROM, `XX-XX-XX-XX-XX-XX-XX-XX`) encontrados na última varredura, a leitura de cada um e o
papel atual, e um seletor por papel. Um sensor atribuído que não está no
barramento aparece como "not found" e continua selecionável, para que salvar a
página não apague a atribuição. O mesmo sensor não pode ter dois papéis.

Para identificar um sensor: aqueça-o com a mão e use "Rescan bus".

**Offset** (desde 2026-11-16 na página `/dallas`, `IOTK_DallasMgr`; ao lado do
seletor do fermentador só aparece o valor): por ROM, em qualquer papel (fermentador,
ambiente, headspace), até ±10 °C em centésimos, guardado na NVS
(`dallastrim`/`offsets`). Somado pela `dallasMgrCorrect()` dentro do `processDallas`
a cada leitura válida (85 e −127 passam sem offset), então `dallasTemperature`
já vem corrigida. "Set offset" digita o valor; "Calibrate" pede a temperatura da
referência onde o sensor está (gelo: 0) e usa a média de pelo menos 5 leituras em
30 s, abortando se variarem mais de 0,3 °C. Segue o sensor: trocar o ROM do
fermentador traz o offset do novo sensor. Mudar o offset do sensor do fermentador
invalida o aprendizado do controle adaptativo. O backup
continua exportando `fermenterThermometerOffset` (o do sensor do fermentador) e,
ao carregar, grava-o no sensor do fermentador restaurado. A tabela e as opções do
seletor mostram a leitura crua; o rótulo do papel ("now"), a corrigida.

As leituras da tabela e das opções são ao vivo nos sensores com papel; nos
outros, são as da última varredura (boot ou "Rescan bus").

**Original ou clone** (botão "Identify", ao lado do seletor do fermentador): roda
`identifyDallas()` da `IOTK_Dallas` no sensor selecionado, no loop principal
(`POST /fmtsettings/dallasidentify`, resultado por `GET` na mesma rota, em caixa
de mensagem). Só comandos de leitura (ROM, scratchpad, alimentação), sem
escrita nem espera de conversão (~10 ms). Em ROM da família A
(`28-xx-xx-xx-xx-00-00-xx`) lê também o trim (calibração interna) por 0x93/0x68,
leituras descritas na nota Maxim AN247 (DS18x20 EEPROM Corruption Issue): linha
"Trim: T1 T2, ...". Só o die B7 (Trim2 = BB) tem regra: Trim1 terminado em
101 ou 011, senão `CORRUPTED` e o Rating vira `Unreliable`. Nos demais os
valores variam por sensor (A3 lendo certo no Aimbere: 9E 35) e só o teste em
água com gelo diz se a calibração está boa. Caso real (nov/2026): o sensor do
SideKick perdeu um bit (Trim1 FE) e lia ~4 °C a menos; regravar FF pela
sequência da AN247 (0x95, 0x63, 0x94, 0x64; sketch `diagToolBox/DallasRaw`,
comando `P`) corrigiu de vez. A escrita não é feita pelo Identify. Critérios de
[cpetrich/counterfeit_DS18B20](https://github.com/cpetrich/counterfeit_DS18B20)
(nov/2024): padrão do ROM `28-xx-xx-xx-xx-00-00-xx` (A3: `…-00-00-00-xx`),
prefixos dos clones e o byte 6 do scratchpad (`0x10 − (byte0 & 0x0F)` no
original). O original e os clones A3/H só se separam por outros comandos não
documentados, que podem danificar o sensor e não são usados (nem a
`checkupDallas` antiga, que escreve nos registros de trim e bloqueia ~3 s por
sensor). O offset típico da família a 0 °C é só informativo: não é aplicado.
Última linha, "Rating": `Original` (A1); `Fair` (clone com offset médio pequeno
e dispersão comum: A3, B1, B1v2, B2, C, E, F, G, H); `Unreliable` (A2, D1, D2,
família desconhecida ou ROM de original com scratchpad de clone); `Unknown (try
again)` quando a leitura do momento não decide.

A varredura roda no loop principal (no boot e pelo botão "Rescan bus"), nunca no
handler web, para não disputar o OneWire com `processDallas()`.

**Espera da conversão** (desde 2026-12-14): em modo parasita o sensor tira a
alimentação da linha de dados enquanto converte (até 750 ms em 12 bits); um reset
nesse tempo fica sem presença ("No answer on the bus", visto no Identify do FMT2).
O `processDallas()` avisa a `IOTK_DallasMgr` a cada `requestTemperatures()`
(`dallasMgrConversionStarted()`), e todo o tráfego fora da leitura espera
`DALLAS_MGR_CONVERSION_MS` (800 ms) depois dela (`dallasMgrBusIdle()`): varredura,
Identify, diagnóstico de falha e as operações e verificações da página `/dallas`.
Com o intervalo de 1,5 s do Povoto a janela livre é de ~700 ms em cada ciclo.

O `/getstatus` mostra cada papel (ID, OK / NO READING, leitura, se apareceu na
última varredura) e os sensores da varredura sem papel.

## Falhas do termômetro do fermentador

Leitura 85 °C (valor de power-on do DS18B20) ou -127 °C (sem resposta). O
controle segura a última leitura boa por 60 s e o alarme vem aos 2 min
(`docs/alarms.md`). Em `DallasSensors.cpp`:

- Conta cada falha (qualquer leitura inválida depois da primeira boa) e guarda
  a última (horário), a duração dela e a maior desde o boot.
- Após 4 s de falha, e a cada 5 s enquanto durar, diagnostica o sensor:
  presença no barramento, bytes do scratchpad com CRC, e se o VDD caiu
  (`readPowerSupply`: sensor vivendo da linha de dados). Reescreve a resolução
  de 12 bits se o sensor a perdeu. Scratchpad `50 05 ...` = o sensor reiniciou
  (VDD caiu); `FF 07 ...` = conversão falhou; sem presença = barramento ou fio.
- Log Cold, coluna `DallasFaults`: a mesma contagem desde o boot, para localizar
  as falhas no tempo.
- `/getstatus`: "Dallas fermenter faults: ..." e a "last diagnosis"; serial:
  `[DALLAS] fermenter thermometer invalid ...` e `... back after N ms`.
- `/getstatus`, "Loop: ...": a maior passada do `loop()` desde o boot e quantas
  passaram de 1 s, para separar um sensor ruim de um loop travado.

## Persistência

`FMTData.dallasAddress[3][8]` (índices `DALLAS_ROLE_*`), em `pvt_settings`, um
blob de 8 bytes por papel: `dallasFerm` (fermentador), `dallasEnv` (ambiente),
`dallasHeadspace` (headspace); zeros = não atribuído. `dallasExpTank` fica no
NVS sem uso. Chave ausente ou de
outro tamanho = não atribuído: incluir um papel novo é acrescentar uma chave, e
retirar um papel deixa a chave dele sem uso, sem afetar os demais. No `povoto-settings.json`:
`dallasFermenter`, `dallasEnvironment`, `dallasHeadspace` (um
`dallasExpansionTank` de arquivos antigos é ignorado)
(`XX-XX-XX-XX-XX-XX-XX-XX`, "" = não atribuído; aceita também 16 dígitos hex sem
hífen). Os endereços são do hardware: ao carregar o backup em outra placa,
os papéis apontam para sensores ausentes até serem reatribuídos.

## IOTK_Dallas

A biblioteca não foi alterada. Ela guarda um ponteiro para o endereço de cada
termômetro registrado e o lê a cada segundo; `DallasSensors.cpp` registra um
buffer fixo por papel e troca o conteúdo dele (sempre no loop principal). O slot
do fermentador é sempre registrado; os outros, na primeira vez que o papel
recebe um endereço (até lá não há tráfego extra no barramento). A biblioteca não
permite remover um registro: um papel desatribuído fica com endereço zero e lê
`DEVICE_DISCONNECTED_C`.
