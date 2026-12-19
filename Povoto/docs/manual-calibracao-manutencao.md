# Povoto: manual de calibração e manutenção

Versão 1.3 (19/10/2026; unifica a v1.2 da cópia do projeto: P1b ponto B, P3 sem barômetro próprio,
P7b janela de nucleação, P10 na página Control sem controle de fases, seção 9 de parâmetros), método de **ventilação direta** (o vent não usa tanque de expansão; um tanque
simples de volume conhecido só serve para medir o volume do fermentador, P4b).
Firmware: branch `povoto-vent` (`docs/sem-te-plano.md`; detalhes em
`docs/vent.md`, `docs/venting-test.md`, `docs/expansion-tank-volume.md`,
`docs/valve-cleaning.md`, `docs/pressure-sensor-zero.md`,
`docs/atmospheric-pressure.md`). O método antigo com TE está na tag
`te-final-2026-10-11` (binários em `A:\Nuvem\Povoto\Firmware\te-final-2026-10-11`).

Regras gerais:

- Calibração e manutenção só com o equipamento em **OFF**, sem lote ativo e sem
  tarefa aberta.
- O botão de início de cada rotina (sensor zero, ponto B, volume, teste de perda, teste estanque,
  teste de ventilação, limpeza de válvula) pede confirmação no navegador.
- **Nenhum botão "Save" da página Calibration antes de analisar os dados.**
  O que vale é o CSV e o histórico.
- Telas e páginas do Povoto são em inglês; os nomes de botões e mensagens
  aparecem aqui como na tela.
- Navegação: `http://<ip>/menu` é o menu (o antigo `/config` redireciona para ele; o ícone de menu do
  dashboard e o QR da TFT abrem o menu). Toda página aberta do menu volta para o menu em Save e em Cancel;
  as ações de rotina da Calibration (Start, Abort, Save zero, Save curve, Save as new FMT volume)
  voltam para a aba da própria rotina (`/calibration?tab=pressure|volume|vent|physical`).
- Onde ficam os campos: **Fermenter settings** (botão "Fermenter Settings" do menu) — FMT volume, Povoto Number (0–99), Maximum security pressure (acima de 2,0 e até 2,3 bar; o sensor lê bem até esse
  limite), Maximum pressure setpoint (até 2,0 bar e abaixo da pressão de segurança; nenhum setpoint de
  pressão, nem de regra ou da nuvem, passa dele), Target drop of the gauge pressure per vent (1–15%), altitude, Cooling cycle, Heating cycle,
  Thermometers, Backup settings / Restore settings from backups. **User Configuration** — screensaver,
  PIN, brilho, Log interval e "Accept new setpoints and triggered actions from cloud". **Calibration**, em sete abas: **Sensor** (pontos A e B, reta; Point B reading, Sensor
  zero), **Volume** (o campo do volume do tanque de expansão, o Leak test e a Volume determination, na ordem de execução; um só campo e um botão Start para cada rotina),
  **Leaks** (teste estanque de 1 min a 72 h, com 1 a 4 patamares de pressão, `docs/hold-test.md`), **Vent** (Venting test e a curva τ(P) (k e β), editáveis e com o botão "Use last test curve", que só preenche os campos; vale com Save, entre lotes; a abertura
  mínima de 1,5 s e a queda de segurança de 2× a alvo são fixas) e **Physical** (Flow level factor, Effective Venting
  Exponent e Dissolved CO2 dynamics: Nucleation window), **Feedback** (valores aferidos no lote: expoente politrópico medido,
  estimativa da janela de nucleação, razão lado do fermentador / vazão, Vh aparente e o indicador de possível vazamento, com
  botões "Use" para o expoente e a janela; `docs/feedback.md`) e **Events** (os eventos de calibração, 30 mais recentes). Só a aba aberta é montada e enviada; o Save/Cancel
  no fim da aba grava os campos editáveis dela (o valor de um campo de outra aba não é tocado); as abas Volume, Feedback
  e Events só têm o botão Menu. O **Valve cleaning** fica na página **Control**, junto com o **Valve** (Auto / Open / Closed:
  Open segura a válvula aberta por até 10 min, Closed suspende os reliefs automáticos, mas nunca o de
  segurança) e o **Relief once** (recusado durante rotinas de calibração, com o Valve fora de Auto ou com
  um relief em andamento).
- Arquivos baixados: `PovotoCalibration-<tipo>-FMT<n>-yyyymmddhhmm.csv` (hora local do início do ensaio;
  `nodate` sem NTP). Tipos: `Venting`, `VentingHistory` (todos, hora do download) e `FermenterVolume`;
  `Incomplete-` na frente se baixado antes do fim; eventos: `PovotoCalibration-Events-FMT<n>-<hora>.txt`.
- Anote tudo na folha de registro (seção 6) e guarde os arquivos em
  `A:\Nuvem\Povoto\Calibracoes` (os nomes já trazem o tipo, o FMT e a data e hora).
- Todos os parâmetros de calibração e configuração, o que representam e de onde vêm: seção 9.
  Planilhas e arquivos que o Povoto gera e o significado das colunas: seção 10.

## 1. Fluxograma

```mermaid
flowchart TD
    A([Instalação nova, placa trocada<br/>ou fermentador novo]) --> B[P1 Ensaio de deriva<br/>zero e inclinação do sensor]
    B --> B2[P1b Ponto B do sensor<br/>manômetro digital de referência]
    B2 --> C[P2 Intercalibração dos Dallas<br/>fermentador × ambiente × headspace]
    C --> D[P3 Fonte da Patm<br/>SideKick / altitude]
    D --> E{Volume do fermentador<br/>conhecido?}
    E -- não --> F{Dá para pesar<br/>com água?}
    F -- sim --> G[P4a Pesagem com água]
    F -- não --> H[P4b Volume pelo tanque de expansão]
    E -- sim --> K
    G --> K
    H --> K
    K[P5 Ensaio de ventilação<br/>ar, fermentador vazio] --> L{Curva (k, β) e dispersão<br/>dentro do esperado?}
    L -- não --> M[Ver seção 5 e repetir]
    M --> K
    L -- sim --> N[Gravar a curva<br/>conversão para CO2 é automática]
    N --> O([Fermentar])
    O --> P[P6 SG desgaseificada<br/>no fim do lote]
    P --> Q[P7 Ajuste do fator de nível]
    Q --> R[P8 Manutenção de fim de lote]
    R --> O
```

### Manutenção de fim de lote (P8)

```mermaid
flowchart TD
    A([Fim do lote, fermentador vazio]) --> B[P11 Inspecionar garrafa testemunha]
    B --> C[P5 Ensaio de ventilação<br/>etiqueta: as-is]
    C --> D[P9 Limpar silenciador]
    D --> E[P5 Ensaio<br/>etiqueta: muffler-cleaned]
    E --> F[P10 Ciclo de limpeza da válvula]
    F --> G[P5 Ensaio<br/>etiqueta: after-cleaning-cycle]
    G --> H{Comparar com a<br/>curva de referência}
    H -- "< 1%" --> I([Ok])
    H -- "1–3%" --> J([Ok; acompanhar Vh aparente<br/>no próximo lote])
    H -- "> 3% ou não volta<br/>com a limpeza" --> K([Ver seção 5])
```

Enquanto o histórico for curto (primeiros lotes), faça a sequência completa em
todo fim de lote. Depois, os ensaios intermediários podem ser dispensados se as
perdas ficarem sempre < 1%.

## 2. Material

- Fermentador vazio, limpo e seco; compressor de ar com regulador.
- Manômetro digital de referência (ponto B do sensor, P1b) e regulador de pressão para um patamar
  estável. O manômetro analógico do fermentador serve só como conferência grosseira.
- Recipiente com água para a intercalibração dos Dallas.
- Só no FMT1: Dallas de 15 cm e poço longo para a porta tri-clamp (headspace).
- Garrafa PET seca com conexão de entrada pelo fundo (testemunha) e silenciador
  de baixa resistência, se for usar.
- Para P4a: balança para a massa de água do fermentador.
- Para P4b: tanque de expansão de 2–50 L, pesado vazio e cheio de água (balança de ~0,1 kg),
  mangueira para a porta A da válvula.
- Para P10: recipiente pressurizável com detergente neutro, água e álcool 70%; ar
  comprimido; mangueira para a porta A; recipiente de dreno.
- Densímetro e termômetro para a SG (P6).

## 3. Procedimentos de calibração

### P1. Zero do sensor de pressão

Quando: instalação, troca de sensor ou placa, antes de P4b e de P5.

Não confie na pressão do status para isso: o firmware corta em 0 qualquer
leitura abaixo do zero gravado, e um zero deslocado para baixo fica escondido. As
rotinas usam a corrente bruta do sensor.

Ordem: ensaio de deriva (dá o zero e a inclinação) → "Use test zero and slope" → ponto B (P1b). O zero
curto (5 min) serve depois, quando a inclinação já existe.

**Ensaio de deriva (instalação, troca de sensor ou placa)** — `docs/zero-drift.md`:

1. Modo OFF, fermentador sem lote.
2. Abra o fermentador para a atmosfera com bastante circulação: de preferência
   uma abertura em cima e outra embaixo (sem gradiente de pressão).
3. Calibration → aba Pressure → "Zero drift test": marque que o fermentador está aberto e aperte Start.
4. Deixe rodar pelo menos 1 dia, até a faixa de temperatura ambiente passar de 2 °C; Stop. Os primeiros
   30 min ficam fora do ajuste. Não reinicie a placa antes de baixar o CSV e gravar.
5. Confira na página: inclinação (µA/°C, com o equivalente em mbar/°C), R², desvio dos resíduos, o zero
   (`Ī` a `T̄` e Patm), a diferença para o zero gravado e, com o SideKick medindo a pressão, o tipo do sensor
   (vented, sealed ou undecided; precisa de 2 hPa de variação da Patm). Se o resultado servir, "Use test zero
   and slope" grava o zero, a inclinação e a compensação da Patm juntos (o ponto B se desloca pela mesma
   diferença, sem mudar o ganho). Se não, a página diz o motivo (faixa, R², desvio).
6. Ganho: a conversão é a reta pelos pontos A e B; o ponto B se mede em seguida, em P1b.

**Zero curto (reancoragem, com a inclinação já gravada):**

1. Modo OFF, fermentador sem lote, aberto como acima; espere alguns minutos.
2. Calibration → "Sensor zero (quick)": marque que o fermentador está aberto e aperte "Run sensor zero
   test". A rotina mede a corrente por 5 min (não abre válvula nenhuma, o tempo não é ajustável). A placa
   deve estar ligada há pelo menos 30 min (a página lembra; o firmware não impede a gravação).
3. Se aparecer "Unstable reading", a corrente variou demais durante a medição:
   confira as aberturas, se não há gás saindo da cerveja ou do compressor, e
   repita. O botão de gravar não aparece nesse caso.
4. Resultado: diferença entre a corrente medida e o zero gravado levado à temperatura do momento, em mA e
   em mbar (sem corte). Dentro de ±2 mbar: não precisa gravar.
5. Fora disso: "Save zero" (desloca os dois pontos da calibração pela mesma
   diferença, sem mudar o ganho). Repita para conferir.

### P1b. Ponto B do sensor de pressão

Quando: instalação, troca de sensor ou placa, depois de P1; se a pressão sem corte do `/getstatus`
divergir do manômetro digital. O Save zero desloca os dois pontos pela mesma diferença: faça P1 antes.

1. Modo OFF, fermentador fechado, sem lote. Ligue o ar comprimido pelo regulador num patamar estável
   acima de 0,5 bar (de preferência perto da pressão de trabalho, 1,5–1,9 bar), com o manômetro digital
   de referência no mesmo ponto.
2. Espere **5 min** com a pressão estável, para a temperatura do gás assentar.
3. Calibration → "Point B reading": digite a pressão do manômetro digital (3 casas), marque que a
   pressão está estável há 5 min e aperte "Run point B reading". A rotina mede a corrente por 2 min
   (não abre válvula nenhuma, o tempo não é ajustável). A placa deve estar ligada há pelo menos
   30 min (a página lembra; o firmware não impede a gravação).
4. Resultado: corrente média, desvio padrão, amplitude das médias de 10 s e tendência (os mesmos
   critérios do zero: 1, 3 e 2 mbar), a pressão que a reta gravada lê nessa corrente contra a
   referência (em mbar) e a diferença da corrente em relação ao ponto B gravado.
5. "Unstable reading": a pressão não estava estável (vazamento, regulador oscilando, temperatura ainda
   assentando) ou saiu gás. Corrija e repita; o botão de gravar não aparece.
6. "Save point B": a pressão de referência e a corrente média passam a ser o ponto B. Nada é gravado sem
   o botão; o mesmo resultado não é gravado duas vezes, e a gravação entra nos eventos de calibração.
7. Confira repetindo a leitura noutra pressão (por exemplo 1,0 bar): a diferença em mbar entre a reta e o
   manômetro deve ficar pequena. O erro de ganho que sobrar é o do próprio manômetro de referência.

### P2. Intercalibração dos Dallas (fermentador × ambiente × headspace)

Quando: instalação, troca de sensor; depois, uma vez por ano.

1. Coloque os sensores juntos num recipiente com água em temperatura ambiente
   (ou lado a lado, à sombra, por 1 h). O do headspace (só no FMT1) pode ser
   intercalibrado antes de ir para o poço.
2. Espere 30 min e anote as leituras por 10 min.
3. Diferença média esperada: ~0,2 °C (o ±0,5 °C do datasheet é 3σ). Registre a
   diferença. Mais de 0,7 °C: suspeite do sensor (sondas baratas podem ter chips
   não originais) e troque.

### P3. Fonte da pressão atmosférica

Prioridade: SideKick (broadcast `'A'`, um por site; o SideKick precisa do BMP581, nos
pinos SDA 32 / SCL 33) → altitude configurada. O Povoto não tem barômetro próprio.

1. Confira no `/getstatus` a fonte em uso e o valor (hPa).
2. Com duas fontes válidas, a diferença entre elas deve ficar em poucos hPa.
3. Confira a **altitude** na página Fermenter settings mesmo com o SideKick (é o fallback).
   Não mude a altitude no meio de um lote.

### P4a. Volume do fermentador por pesagem

Quando: fermentador novo. O volume não muda depois. Site principal: 129,6 L.

1. Pese a água que enche o fermentador até a tampa (ou pese o fermentador vazio e
   cheio). Volume = massa / densidade da água na temperatura medida.
2. Grave o FMT volume (Settings).

### P4b. Volume do fermentador pelo tanque de expansão

Quando: fermentador grande demais para pesar, ou para conferir a pesagem.

1. Tenha um tanque de expansão de volume conhecido V_E (pesado vazio e cheio de água: V_E = massa
   da água / densidade). Esvazie e seque.
2. Ligue o tanque na porta A da válvula, sem válvula de retenção na saída de ventilação.
3. P1 (zero) antes.
4. Tanque e fermentador à sombra, no mesmo lugar. O tanque se acerta com o ambiente sozinho; o
   fermentador (isolado, pressurizado com ar quente do compressor) fica com temperatura própria:
   o cálculo usa as duas.
5. Pressurize o fermentador a ~2,0 bar, espere pelo menos 15 min e aperte Start em Calibration → "Fermenter
   volume" (o campo traz o último volume do tanque; o número de reliefs é calculado e mostrado).
   A rotina leva 2–3 h e desce sozinha até ~0,5 bar: espera a pressão estável, abre a válvula
   para o tanque, espera de novo, fecha e ventila o tanque.
6. Resultado: V_F por relief e a média e o desvio dos reliefs estáveis ("n of m reliefs used"),
   com o FMT volume configurado ao lado. Reliefs instáveis ficam fora da média (e no CSV).
7. Aceito o resultado (pelo menos 2 reliefs estáveis), aperte "Save as new FMT volume" (pede
   confirmação; grava o FMT volume e um evento de calibração). O CSV fica em
   `PovotoCalibration-FermenterVolume-FMT<n>-yyyymmddhhmm.csv`.
8. Para conferir, repita partindo de ~1,2 bar: o volume deve ser o mesmo dentro de ~0,3–0,5%.

### P5. Ensaio de ventilação

Quando: calibração inicial; manutenção de fim de lote (P8); válvula nova;
mudança na saída (garrafa, silenciador); qualquer suspeita sobre a válvula.

1. Fermentador **vazio**, ar, volume correto no Settings, OFF.
2. Porta A para a atmosfera pela garrafa testemunha (montagem de uso).
3. Pressurize até a faixa que a seção "Venting test" mostra ("Pressurize to X–Y bar": a partida do nó de φ de
   1,9 bar com a curva em uso, no máximo 2,00–2,05 bar). O sensor é certificado até 2 bar: não passe de
   2,05. Espere ~15 min.
4. Calibration → "Venting test" (sempre ar e o FMT volume do Settings); escolha a **etiqueta** (`as-is` /
   `muffler-cleaned` / `valve-cleaned` / `new-valve` / `after-cleaning-cycle`).
5. O ensaio tem **duas etapas**. Etapa 1: aberturas de φ de 8 s, cada uma depois de 7 min, nos **nós** de 1,9
   (na partida), 1,0 e 0,5 bar; depois das de φ, e no patamar de 0,2 bar, alterna durações (0,5; 2; 8; 3; 1; 6;
   4; 5; 2 s; no de 0,2 bar sem as de 3, 6 e 5 s), com uma abertura longa entre os patamares. Depois a página
   (e a tela) pedem para **pressurizar de novo** até a pressão de partida (no máximo 2,00, no mínimo 0,95 bar): pressurize,
   confira a pressão e aperte **Continue**. Etapa 2: espera 15 min de assentamento e repete na nova partida
   (só as durações) e nos nós de 1,3, 0,8 e 0,3 bar (este só com as de φ). Mede o tempo real de cada abertura e
   grava cada liberação no histórico (~5 h mais a recarga). Não mexa no equipamento fora da recarga. Sem Continue em
2 h o ensaio termina só com a etapa 1. Durante o ensaio, "Current test CSV" baixa as liberações já
   concluídas (arquivo `Incomplete-...`).
6. Resultado: curva τ(P) = k/ψ_ef(P) (válvula + saída), resíduo de forma, deriva
   (por patamar) ± erro padrão, a diferença contra a curva de referência e a
   gravada em 1,8 / 1,2 / 0,8 bar, e a **tabela de φ** do expoente pós-alívio: por nó, P_close e φ médios,
   desvio e aberturas usadas (docs/venting-test.md, seção 8; um nó precisa de 2 aberturas, a tabela de 3 nós).
   `python tests/venting_fit.py arquivo.csv` refaz a curva e a tabela fora da placa.
7. Calibração: baixe o CSV, mande para análise e só então grave a curva
   ("Save curve", que leva junto a tabela de φ do mesmo ensaio); na primeira calibração, grave também a curva de
   referência ("Save as reference curve"). Manutenção: não grave nada; o
   histórico é o resultado.

**Faixa medida.** A maior e a menor pressão do ensaio aparecem com o resultado,
só como registro: o modelo é físico e vale fora delas, e nada é marcado no log.

A conversão ar → CO2 (teórica, em função da pressão) e o fator de
compressibilidade do CO2 são aplicados pelo firmware; não há ensaio com CO2.

### P6. SG desgaseificada

Quando: fim de cada lote (obrigatório) e, se quiser, em pontos intermediários com
a fermentação estável (pressão e temperatura estáveis há horas).

1. Retire ~250 mL, desgaseifique (passar várias vezes entre dois copos ou agitar
   até parar de formar espuma).
2. Meça com densímetro e corrija pela temperatura da amostra.
3. Anote data/hora, SG medida e a SG calculada pelo Povoto no mesmo momento.
4. Incerteza típica: ±0,5–1 ponto.

### P7. Ajuste do fator de nível

Cada 1% de CO2 contado a menos deixa a SG calculada ~0,4 ponto acima da medida
(cerveja 1,050 → 1,010).

```
correção (%) ≈ (SG calculada − SG medida) [pontos] / 0,4
fator novo = fator atual × (1 + correção)
```

Exemplo: calculada 1,012, medida 1,010 → 2 pontos → +5%.

Com leituras registradas em `/sg` (docs/sg-readings.md), use o candidato da coluna
`FlowLevelFactorCandidate` da aba Task (ou da tabela da página `/sg`) da última leitura do lote no lugar
da conta acima: ele escala só o CO2 ventado pelo modelo de fluxo.

- Não aplique a correção de um lote só por inteiro: use a média dos lotes (cada
  leitura vale ±1,5–2,5%). Sugestão: até 3 lotes, média simples; depois, média
  dos últimos 5.
- Não use leituras feitas em transição de pressão ou temperatura, nem logo depois
  de dry hop.
- Só entre lotes. Campo "Flow level factor" da aba Physical da página Calibration.

### P7b. Janela de nucleação (dry hop)

Quando: depois de cada dry hop ou dynamic hop, para decidir o campo "Nucleation window"
(Calibration, seção "Dissolved CO2 dynamics"; padrão **30 min**; placas com valor já gravado o mantêm).

A janela vale para as quatro tasks que a usam: **Gas, Liquid, Dry hopping e Dynamic hopping**. Com
30 min, depois de Gas e Liquid o dissolvido também fica parado e o headspace não é medido por 30 min
(a estimativa abaixo só roda para Dry hopping e Dynamic hopping).

1. O firmware estima a janela sozinho (docs/dissolved-co2.md, seção 8) e **não** altera o campo.
2. No início da task ele traça uma reta sobre os ~70 min de G (fase gasosa) anteriores; depois do fim da
   task observa 3 h em blocos de 10 min. Não mexa em setpoints (pressão ou temperatura), não rode outra
   task e não reinicie a placa nas 3 h; não deixe o fermentador aberto (pressão < 0,1 bar) durante a task.
3. 3 h depois do fim da task, o evento `nucleation-estimate` aparece em Calibration → "Calibration
   events" (e na linha "Last" abaixo do campo). Compare `EstimatedWindowMin` (resolução de 10 min) com
   `ConfiguredWindowMin`; `ExcessMolDuringTask` e `ExcessMolInsideWindow` com `ModelDissolvedDropMol`; e
   `ExcessMolAfterWindow` (que carrega o desvio da reta extrapolada por 3 h) como ordem de grandeza.
   `DissolvedCO2Mode` diz se o modelo mexeu em D (só no half-life e no armado).
4. Só vale com `Quality=ok`. `noisy baseline` (maior bloco < 4·σ_bloco), `not settled` (não assentou em
   3 h), `vented`, `no baseline` (menos de 60 amostras, gás adicionado ou qualquer task, inclusive um
   Dump, nos ~70 min antes) e `interrupted` não dão estimativa. Para ter estimativa, faça o dump de fundo
   pelo menos ~75 min antes do dry hop. `SettledOn=new rate` com `PostTaskRate` acima de `BaselineRate`
   indica hop creep: a janela vale, e a taxa nova é a do creep.
5. Decida o valor depois de vários lotes: a aba Feedback mostra a mediana das últimas 5 estimativas `ok`
   e oferece "Use" com pelo menos 3; ou grave à mão em "Nucleation window" (Save). Sem faixa de validação.

## 4. Procedimentos de manutenção

### P8. Fim de lote

Siga o segundo fluxograma da seção 1.

### P9. Silenciador

1. Retire o silenciador da garrafa testemunha (e o da porta R, se houver).
2. Lave com detergente neutro e água morna; álcool 70% se houver resina.
3. Seque com ar comprimido. Recoloque.

### P10. Ciclo de limpeza da válvula

1. Modo OFF.
2. Solte a porta **P** do fermentador e leve-a ao dreno. Retire o silenciador da
   porta **R** e leve-a ao dreno.
3. Ligue o líquido pressurizado (alguns décimos de bar) **só na porta A**.
4. Control → "Valve cleaning". A válvula alterna energizada (A→P)
   e desenergizada (A→R), 2 s + 2 s, pelo tempo que você escolher (padrão 4 min); o LED de venting
   fica aceso com a válvula fechada. O programa não controla as fases: você troca o líquido e aperta
   "Start valve cleaning" a cada rodada.
5. Rodadas sugeridas, trocando o líquido em A antes de cada uma:
   1. detergente neutro;
   2. água;
   3. álcool 70%;
   4. ar comprimido (secagem).
6. Na primeira vez, confira que a válvula comuta com A pressurizada (o líquido
   sai alternadamente por P e por R).
7. Religue P ao fermentador, recoloque o silenciador.

Não use soda nem Vanish em pó (corpo de alumínio). Não molhe a bobina.

### P11. Garrafa testemunha

- Garrafa PET **seca**, gás entrando pelo fundo, topo bem aberto (silenciador de
  baixa resistência no topo, se houver). Nunca com água.
- Inspecione a cada fim de lote. Qualquer líquido ou depósito: registre e veja a
  seção 5.

## 5. O que fazer se o resultado sair do esperado

| Sintoma | Provável causa | Ação |
|---|---|---|
| P1: "Unstable reading" | fermentador mal aberto, gás saindo, sensor derivando | mais aberturas (em cima e embaixo), esperar, repetir; se persistir, verificar o sensor |
| Zero do sensor fora de ±2 mbar | deriva do sensor ou do shunt | gravar o zero (P1); se voltar a sair entre lotes, verificar hardware (INA226, shunt, fonte do 4–20 mA) |
| Ganho fora (pressão sem corte muito diferente do manômetro analógico) | pontos A e B da calibração desatualizados | refazer o zero (P1) e o ponto B (P1b) |
| Diferença dos Dallas > 0,7 °C | sensor ruim ou não original | trocar e repetir P2 |
| Headspace (FMT1): leitura muda muito ao puxar a sonda 3–4 cm | condução pela haste/poço | isolar melhor a conexão por fora; registrar e avaliar se vale manter atribuído |
| P4b: volume muda com a pressão inicial | offset do sensor ou pressão residual no tanque | repetir P1; ventilar o tanque por mais tempo; conferir retenção na saída |
| P4b: dispersão entre reliefs > 0,5% | pressão não estabilizada | esperar mais antes de P1/P2 |
| P5: deriva maior que 2× o seu erro padrão | solenoide ou fonte da bobina instável | conferir a tensão; trocar a válvula |
| P5: resíduo de forma > 1% | leituras sem estabilizar, ou forma diferente | repetir com espera maior; mandar para análise (com ruído de leitura normal, ~0,15 mbar, ele fica em ~0,5%) |
| P5: curva > 3% abaixo da referência | sujeira na válvula ou no silenciador | P9 e P10 e repetir; se não voltar, trocar a válvula e registrar `new-valve` |
| P5: perda < 3% mas volta só com a limpeza | sujeira por lote | manter P10 em todo fim de lote |
| Líquido na garrafa testemunha | krausen chegando à válvula | registrar; avaliar separador antes da válvula; P10 |
| P7: correção > 5% num lote | leitura de SG ou condição atípica | não aplicar; medir de novo no próximo lote |
| Alarme de vent abaixo do esperado (2 vents seguidos com a queda < 80% da esperada) | válvula não abriu, saída obstruída, mudança brusca de volume (líquido adicionado fora de uma task) | verificar a montagem com o equipamento em OFF; esses vents foram contados pelo lado do fermentador e ficaram fora da média de 24 h e da EMA. Um vent isolado abaixo de 80% só fica marcado no log (`ReliefCheck` = partial / no-effect) |
| `HeadSpaceDaily` subindo devagar, sem alarme | sujeira gradual na válvula ou no silenciador (a razão do vent só enxerga mudanças bruscas, pois a referência vem do próprio modelo de vazão) | P8: ensaio de ventilação de fim de lote e comparação com a curva de referência |
| Alarme de válvula presa aberta | êmbolo preso, sujeira no assento, falha no acionamento | fechar a linha manualmente; P10 ou trocar a válvula. O alarme apaga sozinho quando a pressão volta a subir; o bipe espaça (1 por minuto nos primeiros 10 min, depois a cada 15 min e a cada hora) |

## 6. Folha de registro

Uma linha por evento. Guarde junto com os CSV.

| Data | Lote | Procedimento | Etiqueta | Fonte Patm | Resultado | Gravado? | Obs. |
|---|---|---|---|---|---|---|---|
| | | | | | | | |

## 7. Quando refazer

| Procedimento | Quando |
|---|---|
| P1 Ensaio de deriva (zero e inclinação) | instalação; troca de sensor/placa |
| P1 Zero curto | antes de P4b e P5 de calibração; se a pressão em repouso não for 0 (com a inclinação já gravada) |
| P1b Ponto B | instalação; troca de sensor/placa (depois do zero); se divergir do manômetro digital |
| P2 Dallas | instalação; troca de sensor; anual |
| P3 Patm | instalação; troca de placa ou de SideKick |
| P4 Volume | fermentador novo; alteração na tubulação |
| P5 calibração | instalação; válvula nova; mudança na saída (garrafa, silenciador) |
| P5 manutenção | fim de cada lote (sequência P8) |
| P6/P7 | fim de cada lote |
| P7b Janela de nucleação | depois de cada dry hop / dynamic hop (informativo; o campo só muda por decisão sua) |
| P9/P10/P11 | fim de cada lote |

## 8. Visita de migração do TE para a ventilação direta

Uma visita, no intervalo entre lotes, ~3–4 h (a maior parte é o equipamento
rodando sozinho).

**Antes de sair de casa**
- [ ] Firmware novo revisado; binário da tag `te-final-2026-10-11` guardado (fallback;
      `A:\Nuvem\Povoto\Firmware\te-final-2026-10-11`, com `littlefs.bin` das páginas).
- [ ] Backup das configurações do Povoto (Settings → "Backup settings", `povoto-settings.json`; volta com
      "Restore settings from backups").
- [ ] Garrafa PET preparada (entrada pelo fundo, topo aberto), conexões para a
      porta A, silenciador/filtro para a porta R.
- [ ] Compressor no local, recipiente com água para os Dallas; para o FMT1,
      Dallas de 15 cm, poço longo e material para isolar a conexão por fora.
- [ ] Este manual e a folha de registro.

**No local**
1. [ ] Lote anterior encerrado; fermentador vazio, limpo e seco; modo OFF.
2. [ ] OTA do firmware novo; conferir versão, Settings preservados e `/getstatus`.
3. [ ] Retirar o TE da porta A e o termômetro Dallas do TE e **guardá-los no
       local**; instalar a garrafa testemunha na porta A e o silenciador/filtro
       na porta R.
4. [ ] P2 Intercalibração dos Dallas (fermentador, ambiente e, no FMT1, o do
       headspace antes de instalá-lo).
5. [ ] Só no FMT1: instalar o poço pela porta tri-clamp mais próxima da saída
       do gás para a válvula, com a ponta alguns cm abaixo da tampa (na região
       de onde sai o gás dos vents, não no fundo do headspace; sem alcançar o
       líquido nem o krausen) e a sonda no fundo do poço;
       isolar a conexão por fora; Settings → Thermometers → "Rescan bus" e
       atribuir o papel "Headspace". Em todos: conferir que fermentador e
       ambiente continuam atribuídos.
6. [ ] P1 Zero do sensor e P1b ponto B com o manômetro digital.
7. [ ] P3 Conferir fonte da Patm e altitude.
8. [ ] P5 Ensaio de ventilação com ar, etiqueta `new-valve` ou `as-is`.
9. [ ] Baixar o CSV e mandar para análise. **Não gravar a curva ainda.**
10. [ ] Anotar tudo na folha de registro.

**Depois da visita, antes do próximo lote**
- [ ] Análise do ensaio (à distância): k, β, dispersão, deriva.
- [ ] Gravar a curva (botão), fator de nível = 1.
- [ ] Iniciar o lote; programar leituras de SG desgaseificada no fim.

**Fallback (se necessário, entre lotes)**
- [ ] OTA da tag `te-final-2026-10-11` (firmware e páginas), religar o TE na
      porta A e o Dallas do TE, conferir kCO2, Vr e o papel do Dallas do TE no
      Settings (as chaves ficaram gravadas).

## 9. Parâmetros de calibração e configuração

O que cada parâmetro representa e de onde vem o valor. "Onde": página do Povoto (Settings = Fermenter
Settings; Calibration; User Configuration). A coluna "Origem" cita o procedimento (P1, P4a...) ou a decisão
que define o valor.

### Sensor de pressão (Calibration → Sensor)

| Parâmetro | O que representa | Origem |
|---|---|---|
| Ponto A: pressão 0 bar, corrente (mA) | Corrente do transmissor com o fermentador aberto à atmosfera (pressão manométrica zero) | Ensaio de deriva, botão "Use test zero and slope" (P1); reancoragem pela rotina Sensor zero, 5 min, botão "Save zero"; ou "Use actual" |
| Ponto B: pressão (bar) | Pressão de referência em que se mediu a corrente do ponto B | Manômetro digital de referência, digitada na rotina "Point B reading" (P1b) |
| Ponto B: corrente (mA) | Corrente média do transmissor nessa pressão | Rotina "Point B reading", 2 min, botão "Save point B" (P1b); ou "Use actual" |
| Sealed reference (caixa) e Patm dos pontos A e B (hPa) | Sensor que lê a pressão atmosférica 1:1: o zero acompanha a Patm do SideKick a partir da Patm do ponto A | Veredito do ensaio de deriva, "Use test zero and slope" (P1); a Patm de cada ponto vem das rotinas de zero e de ponto B |
| Maximum security pressure | Pressão acima da qual a válvula abre sempre, com qualquer opção do Valve | Decisão de projeto: acima de 2,0 e até 2,3 bar, o limite em que o sensor de 0 a 2 bar lê bem |
| Maximum pressure setpoint | Maior setpoint de pressão aceito (página, regras e nuvem) | Decisão do operador: até 2,0 bar e abaixo da pressão de segurança |

### Fermentador e local (Settings)

| Parâmetro | O que representa | Origem |
|---|---|---|
| FMT Total Volume (L) | Volume interno total do fermentador; o headspace é esse volume menos a cerveja | Pesagem com água (P4a) ou rotina "Fermenter volume" com o tanque de expansão (P4b, "Save as new FMT volume") |
| Expansion tank volume (L), campo da rotina Fermenter volume | Volume do tanque de referência usado só nessa rotina | Tanque pesado vazio e cheio de água |
| Altitude (m) | Altitude do local, usada para a pressão atmosférica quando o SideKick não a fornece | Altitude do local |
| Povoto Number | Número do equipamento (0 a 99; no cloud, site × 100 + número) | Definido na instalação |
| Debug mode | Placa de bancada: sensores simulados, tempos curtos, TFT girado 180° | Decisão do operador |

### Vent (Calibration → Vent e Physical, e Settings)

| Parâmetro | O que representa | Origem |
|---|---|---|
| Target drop per vent (%) (Settings) | Queda alvo da pressão manométrica em cada relief; define o dente de serra em torno do setpoint (relief em setpoint/√(1 − queda)) | Decisão de projeto, padrão 6% |
| Flow curve: k, beta | Curva τ(P) = k/ψ_ef(P) (s) da válvula e da sua saída em série: k é a capacidade do bocal da válvula e β a resistência a jusante dele (válvula, conexões; o silenciador pesa ≤ ~3–4%, ensaio sem silenciador de 21/10/2026; docs/vent.md). τ é a constante de tempo da pressão absoluta de 100 L de ar a 20 °C, P manométrica; o firmware escala ao volume do headspace e à temperatura do gás. A faixa de pressão medida aparece só no resultado do ensaio | Ensaio de ventilação (botão "Use last test curve" só preenche os campos; vale com Save, entre lotes) |
| Reference curve | Curva fixa de comparação, para medir a perda de vazão (sujeira) em 1,8 / 1,2 / 0,8 bar | Primeiro ensaio de calibração, "Save as reference curve" |
| Flow level factor | Multiplicador (1,0 = teoria) da vazão molar de CO2 calculada. Representa o desvio entre a vazão real de CO2 e a teórica (conversão ar → CO2 do bocal ideal, Z do CO2 e curva medida com ar) | Ajustado entre lotes pela SG desgaseificada medida (P6 e P7) |
| Reserve venting exponent | Expoente politrópico n de reserva: usado no vent só sem a tabela de φ do ensaio de ventilação (aba Vent), e sempre no dump e no Valve Open da página Control | Padrão 1,29 (adiabático do CO2) |
| Post-relief exponent (aba Vent: até 6 linhas P close / φ; contagem e desvio do ensaio ao lado, só leitura) | Tabela de φ do ensaio de ventilação, interpolada em P_lida e constante fora dos nós; n = 1 + (γ − 1)·φ na pressão assentada e no resfriamento de cada vent (docs/vent.md, seção 1) | "Use last test curve" ou "Save curve" depois de um ensaio; digitada à mão (P e φ em cada linha, P crescente e 0,05 bar entre nós, φ 0,2–1,3, 2 nós ou mais); vazia = reserva; só entre lotes |
| Abertura mínima, queda de segurança, teto de abertura | 1,5 s; 2 × a queda alvo; 30 s | Fixos no código (docs/vent.md) |

### Temperatura (Settings)

| Parâmetro | O que representa | Origem |
|---|---|---|
| Thermometers: fermentador, ambiente, headspace | Qual sonda Dallas tem cada papel; a do headspace é opcional | "Rescan bus" e atribuição; intercalibração das sondas (P2) |
| Thermometers: offset do fermentador | Somado à leitura da sonda do fermentador (−6 a 6 °C, padrão 0); zera ao trocar o ROM | Comparação com termômetro de referência |
| Cooling cycle: tempo ligado e de descanso em 20, 10 e 0 °C | Cadência do chiller conforme a temperatura: interpolação linear entre os pontos (0 °C ancorado em 0,5 °C), constante fora deles; o tempo ligado é recalculado durante a rodada com a temperatura atual, o descanso é calculado no fim dela. Cada tempo de 0,01 a 1440 min; o tempo ligado não pode aumentar quando a temperatura cai (iguais valem), o descanso não tem ordem (página e restauração de backup) | Ajustado ao equipamento e à instalação |
| Adaptive hysteresis control | Antecipa acionamento/corte do frio em °C, respeitando cortes e tempos originais; reaprende a cada alvo; diagnóstico `/temperaturestatus` | Opcional, desabilitado por padrão; [controle adaptativo](adaptive-temperature.md) |
| Heating cycle: habilitar, tempo ligado e de descanso | Cadência do aquecedor | Ajustado ao equipamento e à instalação |

### CO2 dissolvido (Calibration)

| Parâmetro | O que representa | Origem |
|---|---|---|
| Nucleation window (min) | Tempo, depois de Gas, Liquid, Dry hopping e Dynamic hopping, em que o headspace não é medido e o dissolvido fica parado | Padrão 30 min; decidido depois de vários lotes pela estimativa do firmware (P7b) |

### Preferências (User Configuration)

| Parâmetro | O que representa | Origem |
|---|---|---|
| Screensaver Time, Keypad PIN, Display Brightness, LED Brightness | Comportamento da TFT e do LED RGB | Preferência do operador |
| Accept new setpoints and triggered actions from cloud | Se o Povoto aplica alterações vindas do cloud | Decisão do operador |
| Google Sheets Datalog (liga/desliga e pasta), Log interval | Destino e frequência do registro | Decisão do operador |

## 10. Planilhas e arquivos que o Povoto gera

Pressões em **bar manométrico**, salvo onde diz absoluta; mols em mol; volumes em L; temperaturas em °C
(onde não diz K). Horas são locais (NTP, UTC−3). Os CSV baixados da página usam `;` entre colunas e
vírgula decimal, e deixam em branco o valor que não existe.

Não incluídos: a exportação `povoto-graphs.csv` da página de gráficos, o backup de configurações
(`povoto-settings.json`) e as linhas JSON do cloud (docs/cloud-log.md).

### 10.1 Logs do Google Sheets (Cold, Relief e Task)

Uma planilha por lote (nome = número do lote com 3 dígitos), na pasta definida em User Configuration
("GambainoDebug" em modo debug). Cada planilha tem três abas, enviadas pelo SideKick. Sem lote nada é
enviado; o Cold também não sai em OFF, e em Conditioning só sai a última linha dele (o Relief não sai). O cabeçalho é
reenviado quando muda o lote ou a pasta. A primeira coluna das três abas é o carimbo de data e hora do
envio (`AAAA-MM-DDThh:mm:ss`, local).

#### Aba Cold: uma linha a cada "Log interval" (30 s a 10 min, padrão 1 min)

| Coluna | Significado |
|---|---|
| FMT | Número do Povoto |
| ReliefCount | Total de reliefs do lote até agora |
| Temperature | Temperatura da cerveja (termômetro do fermentador) |
| TempTarget | Setpoint de temperatura em vigor (direto; vazio se não houver) |
| Pressure | Pressão manométrica lida |
| PressureTarget | Setpoint de pressão em vigor |
| gCO2/L/d | Taxa de produção de CO2 informada, com sinal; a origem está em `gCO2Source` |
| HeadSpaceVolume | Volume de headspace aplicado nos cálculos (média de 24 h, valor retido, EMA ou inicial) |
| BeerVolume | Volume de cerveja = volume do fermentador − headspace |
| DumpedVolume | Cerveja retirada pelas tasks Dump no lote |
| SG | Densidade calculada pelo balanço de CO2 |
| ABV | Teor alcoólico calculado (% v/v) |
| HeadSpaceCO2Mols | CO2 no headspace (mols), com Z real |
| CO2MolsSol | CO2 dissolvido pelo modelo (mols) |
| CO2MolSolIfEq | Henry **instantâneo**: o CO2 que estaria dissolvido em equilíbrio com a pressão, temperatura, SG e volume de agora, sem média |
| CO2MolsEjected | CO2 total ventado desde o início do lote (mols) |
| TemperatureMode | Estado do controle: `CHILL`, `HEAT`, `IDLE`, ou `CHILL (paused)`/`HEAT (paused)` enquanto corre o descanso depois do tempo máximo ligado; terminado o descanso fica `IDLE`, e um frio interrompido retoma no meio da faixa ([detalhes](adaptive-temperature.md)) |
| TempState / PressState | Estabilidade da temperatura e da pressão: `STABLE`, `CHANGING_DIRECT`, `CHANGING_SLOW` ou `UNSTABLE` |
| TempStableSince / PressStableSince | Hora em que ficou `STABLE`; vazio se não está |
| taskWindowType | Task em curso ou em janela de descanso (`Dump`, `Gas`, `Addition`, `Dry Hopping`, `Dynamic Hopping`); vazio se nenhuma |
| ChillTime(h) / HeatTime(h) | Horas acumuladas de resfriamento e de aquecimento no lote |
| DissolvedCO2Mode | Estado do CO2 dissolvido: `initial`, `immediate`, `half-life` ou `half-life-armed` (docs/dissolved-co2.md) |
| DissolvedCO2CalculationPressure | Pressão de referência do equilíbrio de Henry nesta linha. Em `initial` e `immediate`: a **média da pressão dos últimos 30 min** (amostras de 60 s; fica constante ao longo do dente de serra dos reliefs e acompanha subidas, descidas e mudanças de setpoint); vale a pressão atual até a primeira amostra. Em `half-life` e `half-life-armed`: a **pressão atual**. Ver nota abaixo da tabela |
| DissolvedCO2MolsAtEquilibrium | CO2 que o equilíbrio de Henry diz que a cerveja teria dissolvido. Em `initial` e `immediate`: a **média de 30 min** do Henry de cada amostra (pressão, temperatura, SG e volume da própria amostra), e é esse valor que vira o dissolvido (`CO2MolsSol`). Em `half-life`: o Henry na pressão atual, usado como **teto** do que o líquido pode liberar |
| DissolvedCO2CriteriaState | Decisão da taxa de fase gasosa: `generating`, `between`, `idle` ou `no-decision` |
| OperatingMode | Modo do equipamento: 0 Off, 1 Brewing/Transferring, 2 Fermenting, 3 Conditioning |
| AtmosphericPressure / AtmosphericPressureSource | Pressão atmosférica em bar e a fonte em uso (`sidekick` ou `altitude`) |
| EnvironmentTemperature | Temperatura ambiente (SideKick ou Dallas ambiente); vazio se inválida |
| HeadSpaceEMA | Headspace pela média móvel exponencial dos reliefs |
| HeadSpaceDaily | Média de 24 h do headspace (média das médias horárias); vazio sem horas |
| DailyHours | Quantas horas de dados a média de 24 h tem (precisa de 18 para valer) |
| DailyState | `valid` (média de 24 h), `hold` (último valor válido retido) ou `ema` (usa a EMA) |
| gCO2Source | Origem de `gCO2/L/d`: `calculated`, `held` (valor retido depois de um reboot) ou `transition` (pressão ou temperatura em transição) |
| GasCO2Rate | Taxa da fase gasosa que decide o estado do dissolvido (g/L/d); vazia sem decisão |
| HeadspaceTemperature | Temperatura do termômetro do headspace; vazia sem sensor ou sem leitura |
| HystState | Estado do controle adaptativo: `disabled`, `debug`, `paused`, `waiting`, `learning` ou `regulating`; com `, heat blocked` se a recuperação adaptativa vetou um aquecimento que já seria permitido pelos critérios originais |
| HystDrop / HystRise / HystCenter | Queda/subida aprendidas e correção do centro, em °C; estimativas indisponíveis ficam vazias |
| HystChillOn / HystChillOff | Limiares de acionamento/corte realmente usados na última decisão do controle (°C) |
| HystLegacyOn / HystLegacyOff | Limiares originais para a mesma decisão (°C), para comparar a antecipação |
| HystDropSamples / HystRiseSamples | Quantidade de atualizações de queda/subida; zero se adaptativo inativo; [detalhes](adaptive-temperature.md) |
| DallasFaults | Falhas do termômetro do fermentador desde o boot; um degrau mostra quando houve falha ([termômetros](thermometers.md)) |
| AddedVolume | Volume das adições de material no lote ([adições](additions.md)) |

**Nota: as três colunas do equilíbrio de Henry.** O dissolvido (`CO2MolsSol`) em `initial` e `immediate`
é a média de 30 min de Henry, e não o Henry na pressão de agora: com o dente de serra dos reliefs a
pressão oscila ~6% e o Henry instantâneo oscilaria junto, o que é ruído, não CO2 saindo do líquido; a média
é constante no ciclo e ainda acompanha as subidas, descidas e mudanças de setpoint sem salto.
`DissolvedCO2CalculationPressure` mostra a pressão dessa média, `DissolvedCO2MolsAtEquilibrium` o valor
médio de Henry em mols (a média dos mols, que não é exatamente o Henry da pressão média) e `CO2MolSolIfEq` o
Henry instantâneo, para comparar. Em `half-life` o dissolvido não segue Henry: só muda com a fase gasosa
medida, e o Henry na pressão atual (as duas primeiras colunas, nesse estado) serve de limite.

#### Aba Relief: uma linha por relief (vent)

O nome ficou "Relief" por compatibilidade. Detalhes do ciclo e do modelo: docs/vent.md.

| Coluna | Significado |
|---|---|
| FMT | Número do Povoto |
| ReliefNumber | Número do relief no lote |
| ValveOpenedMillis | `millis()` da abertura da válvula (referência de tempo da placa, vale só dentro do boot) |
| Temperature | Temperatura da cerveja |
| PressureTarget | Setpoint de pressão |
| AtmosphericPressure / AtmosphericPressureSource | Patm (bar) e fonte (`sidekick` ou `altitude`) |
| EnvironmentTemperature | Temperatura ambiente |
| GasTemperature / GasTemperatureSource | Temperatura do gás usada na vazão e nos mols do headspace, e de onde veio (`headspace` ou `liquid`) |
| EffectiveVentingExponent | Expoente pós-alívio usado neste vent (φ(P, t) do ensaio ou a reserva) |
| PressureOnReliefMeasured | Pressão lida no instante de abrir |
| CurrentOnReliefMeasured | Corrente filtrada do sensor nesse instante (mA) |
| PressureReachedTarget / PressureReachedTargetMillis | Pressão e `millis()` do momento em que a pressão alcançou o setpoint; a subida desde aí estima a pressão no fim da abertura |
| PressureOnReliefExtrapolated | Pressão de abertura somada à subida da fermentação durante a abertura (no máximo 0,1 bar) |
| PressureAfterRelief / PressureAfterReliefMillis | Pressão lida logo depois de fechar (0,4 a 0,8 s; gás ainda frio) e seu `millis()` |
| CurrentAfterRelief | Corrente do sensor nessa leitura (mA) |
| AdjustedPressureAfterRelief | Pressão assentada (isotérmica), calculada com o expoente a partir da leitura anterior |
| VentEstimatedSeconds | Tempo estimado para a queda alvo com o headspace aplicado |
| VentSafetySeconds | Tempo da queda de segurança (2 × alvo) com o menor headspace plausível |
| VentPlannedSeconds | Tempo programado, depois do mínimo, da salvaguarda e do teto |
| VentLimit | O que decidiu o tempo: `estimate`, `minimum` ou `safety` |
| VentHeadspaceForTime | Headspace usado para calcular o tempo (L) |
| VentRealSeconds | Tempo real de abertura, medido nas linhas do `digitalWrite` |
| VentMeanPressure | Média logarítmica das pressões absolutas de abertura e de fechamento, em manométrica |
| VentCoolingFactor | Fator de resfriamento do gás durante a abertura (√(T0/T) em P̄) |
| VentFlowConstant | Constante de vazão do CO2 (curva, razão ar → CO2, Z e nível incluídos) |
| FlowLevelFactor | Fator de nível em uso |
| VentFlowMols | Mols pelo modelo de vazão (CO2 mais vapor) |
| VentFermenterSideMols | Mols pelo lado do fermentador (queda assentada de P/Z × headspace de referência ÷ RT) |
| VentCounted | O que foi contado: `flow`, `fermenter-side` ou `none` (fora de Fermenting) |
| VentDropPercent | Queda assentada em % da pressão de abertura |
| VentTargetDropPercent | Queda alvo configurada (%) |
| VentVaporFraction | Fração de vapor de água e etanol no gás ventado (0 a 1) |
| EjectedMolsWithVaporAtLog | Mols contados do vent, vapor incluído |
| InstantPressureDropFactor | Pressão assentada ÷ pressão de abertura extrapolada |
| HeadSpaceVolume | Headspace aplicado depois deste relief (L) |
| BeerVolume | Volume de cerveja (L) |
| EjectedMolsAtLog | Mols de CO2 deste vent (sem o vapor) |
| TotalEjectedMols | CO2 ventado acumulado no lote |
| HeadSpaceCO2Mols / DissolvedCO2Mols / TotalCO2Mols | CO2 no headspace, dissolvido e a soma dos três (ventado + dissolvido + headspace) |
| BeerSG | Densidade calculada |
| GasHeadspaceUpdateStatus | O que aconteceu com o headspace: `updated_daily_average`, `updated_ema`, `collecting_initial_samples`, `skipped_vent_check`, `skipped_task_window`, `missing_pressure_rise_reference`, `skipped_invalid_drop` ou `not_counted` |
| PolytropicEstimatedExponent | Expoente medido na recuperação de pressão depois do relief anterior (informação; a aba Feedback o compara com o previsto por faixa de pressão) |
| PolytropicSampleCount / PolytropicFitRMSEBar | Quantas leituras entraram no ajuste (parábola nas primeiras até 24 leituras de 30 s depois de 3 min; ≥ 12) e o resíduo rms (bar) |
| PolytropicBackExtrapolatedPressure / PolytropicFitSlopeBarPerMinute / PolytropicFitCurvature | Parábola do ajuste no instante da leitura logo após o vent: pressão assentada (bar), inclinação (bar/min) e curvatura (bar/min²; negativa com produção normal) |
| HeadSpaceMeasured | Headspace aparente deste vent quando ele alimentou a média; vazio se não alimentou |
| HeadSpaceApparent | Mols contados × RT ÷ queda assentada de P/Z, sempre (monitor passivo de sujeira) |
| HeadSpaceEMA / HeadSpaceDaily / DailyHours / DailyState | Como na aba Cold |
| ReliefDropRatio | Mols pelo lado do fermentador ÷ mols pelo modelo (= queda medida ÷ esperada) |
| ReliefCheck | Resultado da verificação: `ok`, `partial` (razão < 0,8), `no-effect` (< 0,25) ou vazio (não avaliado) |
| PolytropicSourceRelief | Vent a que se referem os `Polytropic*` e os `PostVentP_*` desta linha (o anterior); vazio no primeiro vent depois de um boot |
| FMTVolume / VRef | Volume do fermentador e volume de referência da cerveja em uso (L) |
| PhiTableEpoch | Data (epoch) da tabela de φ em uso (do ensaio ou da edição); vazia = a reserva (até 07/12/2026: PhiA / PhiB / PhiC) |
| FlowCurveK / FlowCurveBeta | Curva de vazão da válvula em uso |
| ZeroShiftBar / ZeroDriftSlope / ZeroCompTemperature / ZeroCompPatm | Compensação do zero na pressão de abertura: correção total (bar, temperatura + Patm), inclinação (mbar/°C, a gravada em µA/°C levada pelo ganho da reta), temperatura usada e Patm usada (hPa, vazia sem a compensação da Patm) |
| PostVentP_2s … PostVentP_180s | Pressão a 2, 5, 10, 20, 30, 45, 60, 90, 120, 150 e 180 s depois do fechamento do vent de `PolytropicSourceRelief`; vazias quando a coleta parou (válvula, rotina de calibração, task ou pressão inválida) |
| PostVentMaxLateMs | Maior atraso entre a leitura e o instante nominal dessas amostras (ms); vazio sem amostra |

Essas últimas colunas são só de log (detalhes em docs/vent.md, seção 9).

#### Aba Task: uma linha por task terminada ou cancelada

| Coluna | Significado |
|---|---|
| FMT | Número do Povoto |
| Task | `Dump`, `Gas`, `Addition`, `Dry Hopping`, `Dynamic Hopping` ou `Addition data` (registro de uma adição, [adições](additions.md)) |
| Outcome | `finished`, `timeout` ou `cancelled` |
| Start / End | Início e fim (hora local) |
| DurationSeconds | Duração (s) |
| Temperature / EnvironmentTemperature / AtmosphericPressure | Temperatura da cerveja ao fim, ambiente e Patm (bar) |
| DissolvedCO2Mode / GasCO2Rate | Estado do CO2 dissolvido ao fim e a taxa da fase gasosa (g/L/d; vazia sem decisão) |
| PressureStart / PressureEnd | Pressão no início (P1) e a lida ao fim (P2) |
| PressureEndIso | Dump: P2 depois da correção politrópica (a que entra no ΔH) |
| HeadSpaceBefore / HeadSpaceAfter | Headspace antes e depois da task (L) |
| DeltaH | Dump: variação do headspace aplicada; vazia se não foi aplicada |
| BeerVolume | Volume de cerveja depois da task |
| DumpedVolume | Total retirado no lote |
| Pressure+1min, +3min, +5min, +10min | Pressão 1, 3, 5 e 10 min depois do fim; vazia se não coletada |
| CO2NotCounted | Dump e Gas: variação do CO2 total (mol) que não entrou na produção até o fim da task ([CO2 dissolvido](dissolved-co2.md), seção 4). Na Gas, não inclui a janela de nucleação (a linha sai antes de ela acabar); o valor completo sai no Serial `[CO2 TASK]`. Depois das colunas de adição |
| DropStartToEndSeconds, DropEndToEndSeconds, PressureMin | Queda de pressão dentro da task (Dump, Gas; só registro, para estudar o expoente politrópico de uma queda lenta): segundos do início da queda (primeira leitura 3 mbar abaixo de PressureStart) até o fim da task, segundos do fim da queda (último mínimo novo, por mais de 0,5 mbar) até o fim da task, e a pressão mínima. Vazias sem queda e nas linhas que não são task. Últimas colunas |

### 10.2 CSV do ensaio de ventilação (`PovotoCalibration-Venting-FMT<n>-<hora>.csv`)

Calibration → "Last test CSV" (ou "All tests CSV", `VentingHistory`, do mais antigo ao mais novo; "Current
test CSV" durante o ensaio, com `Incomplete-` na frente e as colunas do ajuste vazias). **Uma linha por
liberação**. As colunas de `test` a `firmware` e as do ajuste (`fit_K_s` em diante) se repetem em todas
as linhas do mesmo ensaio. `python tests/venting_fit.py arquivo.csv` refaz o ajuste.

| Coluna | Significado |
|---|---|
| test | Posição no histórico (0 = o mais novo); `current` para o ensaio em andamento |
| date_time / epoch | Início do ensaio (hora local e época local em segundos) |
| batch | Número do lote em andamento (ou o último) |
| label | Etiqueta: `as-is`, `muffler-cleaned`, `valve-cleaned`, `new-valve` ou `after-cleaning-cycle` |
| gas | `air` (o ensaio de calibração é sempre com ar) |
| volume_L | Volume do fermentador usado nas contas (FMT volume) |
| patm_bar / patm_source | Pressão atmosférica e a fonte (`sidekick` ou `altitude`) |
| firmware | Data de compilação do firmware |
| release | Número da liberação no ensaio |
| level | Patamar de pressão, numerado nas duas etapas (etapa 1: partida, 1,1, 0,5, 0,25 bar; etapa 2: partida, 1,5, 0,8 bar) |
| kind | `level` (uma das aberturas de 2; 0,5; 8; 3; 1; 6; 4; 5; 2 s do patamar) ou `step` (abertura longa para descer ao patamar seguinte) |
| t_requested_s | Tempo de abertura pedido |
| t_real_s | Tempo real, medido nas linhas do `digitalWrite` de abrir e fechar |
| P1_bar | Pressão assentada antes da liberação (média de amostras, estável) |
| P_close_bar | Pressão lida logo depois de fechar (gás ainda frio); dá o expoente da liberação |
| P2_bar | Pressão assentada depois da liberação (é o P1 da seguinte) |
| Pinf_bar | Pressão assentada extrapolada pela recuperação exponencial da espera (só registro; o ajuste usa o P2) |
| Pinf_tau_s | Constante de tempo da recuperação (s) |
| Pinf_amp_mbar | Amplitude da recuperação (mbar): quanto o P2 ainda tinha por subir |
| end_slope_mbar_min | Inclinação da pressão nos últimos 60 s da espera (mbar/min); negativa = ainda caindo (vazamento ou o gás esfriando) |
| temp_end_K | Temperatura do fermentador ao fim da espera (K), para separar o vazamento da temperatura (~10 mbar/K a 2 bar) |
| temp_ferm_K | Temperatura do fermentador em P1 (K) |
| temp_amb_C | Temperatura ambiente (SideKick ou Dallas ambiente) quando a válvula abriu; vazia se não havia valor válido (o SideKick envia a cada 60 s). Só para correlações: não entra no ajuste |
| wait_s | Tempo de espera pela estabilização depois da liberação (máximo 300 s) |
| settled | `yes` se a pressão estabilizou (inclinação dos últimos 40 s < 0,6 mbar/min; < 0,3 mbar/min ao redor das liberações de 1 s ou menos); `no` se a espera terminou no máximo, e o P2 pode ainda estar subindo |
| P1_noise_mbar / P2_noise_mbar | Erro padrão da média de cada pressão assentada, em mbar |
| Tamb_end_C, Tamb_age_s | Temperatura ambiente que a compensação do zero aplicou no fim da espera, e a idade dessa leitura (s) |
| Tamb_same_reading | `yes` se o fim desta espera usou a mesma leitura ambiente do fim da anterior (o σ_zero sai 0, subestimado) |
| sigma_mean1_mbar / sigma_mean2_mbar | Erro padrão da média de P1 / P2 usado no qui-quadrado (mínimo 0,05 mbar) |
| sigma_zero_mbar | Mudança do zero entre a leitura do P1 e a do P2 no qui-quadrado; vazia sem compensação ou sem T_amb |
| pinf_pred_residual_ms | Resíduo que o P∞ preveria (diagnóstico); vazio sem P∞ nas duas esperas |
| fit_K_s, fit_beta | k (s; 100 L de ar a 20 °C) e β da curva τ(P) = k/ψ_ef(P) ajustada |
| shape_rms_pct | Resíduo rms de forma das aberturas ≥ 4 s (%), só informação |
| chi2_reduced | Qui-quadrado reduzido do ajuste, com o ruído da média, o assentamento e a deriva do zero (~1 bom; > 3 a forma, a espera ou a deriva saíram do esperado: compare com as colunas sem cada termo) |
| drift_pct / drift_se_pct | Deriva de vazão entre as duas aberturas de 2 s de cada patamar (a segunda e a última, %) e seu erro padrão |
| vs_ref_1_8_pct, vs_ref_1_2_pct, vs_ref_0_8_pct | Vazão do ensaio contra a da curva de referência a 1,8, 1,2 e 0,8 bar (%); em branco sem curva de referência |
| settle_const_mbar | Erro de assentamento por leitura usado no qui-quadrado (provisório, 0,3 mbar) |
| chi2_reduced_white / chi2_no_settle / chi2_no_zero | Qui-quadrado só com o ruído da média (o antigo) / sem o assentamento / sem a deriva do zero |
| pinf_residual_corr | Correlação entre o resíduo e o previsto pelo P∞ (perto de 1 se o P∞ explicasse o erro) |
| zero_comp, zero_slope_mbar_C, zero_slope_se, zero_slope_se_source | Compensação do zero (`on`/`off`), inclinação em uso, o σ dela usado (mbar/°C: a gravada em µA/°C levada pelo ganho da reta) e a origem (`stored`: gravado pelo ensaio de deriva; `10pct`: 10% da inclinação) |
| stage | Etapa (1 ou 2); a primeira liberação de cada etapa e a primeira depois de cada passo (0,5 s) ficam fora dos ajustes |
| close_delay_ms | Atraso entre fechar a válvula e a aquisição do P_close (ms; ≥ 500) |
| n_release, phi_release | Expoente da liberação, ln(P_close/P1)/ln(P2/P1), e a fração do adiabático do ar, φ = (n − 1)/0,40 |
| phi_in_fit | `yes` se a abertura de φ entrou no seu nó (φ em 0,2–1,3) |
| phi_node_bar | Setpoint do nó de uma abertura de φ (vazio nas outras liberações) |
| phiN_P_close_bar, phiN, phiN_sd, phiN_count (N = 3, 5, 8, 10, 13, 19) | Nó de φ do setpoint N/10 bar: P_close médio, φ médio, desvio padrão e aberturas usadas; vazios sem abertura válida (com menos de 2 o nó fica fora da tabela) |
| phi_table_nodes, phi_delay_ms | Nós da tabela (0 = sem tabela) e a mediana do atraso da leitura nas aberturas de φ |
| skipped_extras | Aberturas de 3, 6 e 5 s puladas para não passar do patamar seguinte |

### 10.3 CSV da determinação do volume (`PovotoCalibration-FermenterVolume-FMT<n>-<hora>.csv`)

Calibration → aba Volume → "Volume determination" → CSV. **Uma linha por relief** do tanque de expansão (todos, com as marcas
de estabilidade). O resultado é a média dos reliefs estáveis.

| Coluna | Significado |
|---|---|
| relief | Número do relief na rotina |
| date_time | Hora local do relief |
| tank_L | Volume do tanque de expansão informado |
| P1_bar / P2_bar | Pressão assentada do fermentador antes de abrir para o tanque e depois de equalizar |
| T_ferm1_C / T_ferm2_C | Temperatura do fermentador em P1 e em P2 |
| T_tank1_C / T_tank2_C | Temperatura do tanque em P1 e em P2 (a ambiente; a do fermentador se não houver ambiente) |
| patm1_bar / patm2_bar | Pressão atmosférica em P1 e em P2 |
| wait_P1_s / wait_P2_s | Espera até a pressão estabilizar antes de P1 e de P2 |
| vent_s | Tempo ventilando o tanque depois do relief |
| settled_P1 / settled_P2 | `yes` se a pressão estava estável: em P1, inclinação < 0,3 mbar/min (mínimo de 2 min); em P2, cauda da recuperação térmica estimada aos 480 s depois de abrir a válvula ≤ 0,3 mbar e sem queda de mais de 1 mbar entre 300 s e 480 s. `no` exclui o relief da média |
| V_fermenter_L | Volume do fermentador pelo balanço completo de mols |
| V_simple_L | Pela fórmula simples V = V_tanque · P2/(P1 − P2), com a razão de temperaturas |
| P2_30s_bar … P2_480s_bar | Pressão (média de 10 s) aos 30, 60, 120, 180, 300 e 480 s depois de abrir a válvula |
| Tferm_*s_C / Tenv_*s_C | Temperatura do fermentador e ambiente nos mesmos instantes |
| Pmin_open_bar | Menor pressão lida com a válvula aberta (cada leitura nova, já filtrada pela mediana e depois dos 400 ms de ruído da solenoide) |
| t_Pmin_s | Instante dessa menor leitura, em segundos depois de abrir |
| open_samples | Quantas leituras novas entraram nessa conta |
| P1_60s_bar … P1_300s_bar / Tferm_P1_*s_C | Pressão (média de 10 s) e temperatura do fermentador do P1 do relief, aos 60, 120, 180 e 300 s depois de fechar a válvula do relief anterior (a espera do P1 conta desde esse instante, durante a ventilação do tanque; vazio nos instantes que a espera não alcançou). Só registro: o cálculo usa o P1 do fim da espera |
| P2_tail_mbar / P2_tau_s | Cauda que faltava aos 480 s (assíntota do ajuste exponencial menos a leitura aos 480 s) e a constante de tempo do ajuste. `P2_bar` é a assíntota (vazio nas duas colunas = sem ajuste, `P2_bar` é a média dos últimos 10 s) |
| p0_mA / pB_mA / pB_bar | A reta do sensor de pressão em uso no P1 do relief: corrente do ponto A (zero), corrente e pressão do ponto B. Mostram se o zero ou o ponto B mudaram entre ensaios (a corrente bruta de cada leitura se recupera por `I = p0 + P · (pB_mA − p0) / pB_bar`) |
| weight | Peso do relief na média do ensaio: (P1 − P2)² dividido pela soma desses valores nos reliefs estáveis (0 = fora da média). A média e o desvio da página e o "Save as new FMT volume" usam essa ponderação (`docs/expansion-tank-volume.md`) |
| drift_mbar | Deriva térmica do zero tirada das leituras no P1 pela compensação (0 = sem compensação; `docs/pressure-sensor-zero.md`) |
| build | Identificação do firmware que gerou a linha: `aammdd-hhmm-xxxxxxxx` (data e hora da última alteração dos fontes e hash dos fontes). Dois arquivos com o mesmo valor vêm do mesmo código. Aparece também nos CSVs do teste de perda e do teste de ventilação, nos eventos de calibração (`[build ...]`), na página Calibration (rodapé, com o commit do git) e na serial ao ligar (`[BUILD]`) |

Como ler `Pmin_open_bar`: com a válvula aberta a pressão do fermentador cai de forma
monótona e, depois, sobe um pouco quando o gás reaquece. O mínimo vem então do resfriamento do
gás (`t_Pmin_s` de dezenas de segundos) e fica um pouco abaixo de P2. Uma zona de baixa pressão
local, causada pela liberação turbulenta, apareceria como um mínimo **cedo** (`t_Pmin_s` de
poucos segundos), bem abaixo da tendência, com recuperação em seguida. O sensor não lê nos
primeiros 400 ms depois de abrir e a mediana atenua vales de poucas dezenas de ms, então o valor
é um limite superior da profundidade real.

### 10.4 Eventos de calibração (`PovotoCalibration-Events-FMT<n>-<hora>.txt`)

Calibration → aba Events → "all". Texto, uma linha por evento: `hora local;tipo;detalhes`. Tipos:
`sensor-zero`, `sensor-point-b`, `zero-drift`, `zero-from-drift-test` (zero e inclinação do ensaio de deriva:
antigos e novos), `drift-compensation-edited`, `fermenter-volume`, `venting-test`, `flow-curve-saved`,
`reference-curve-saved`, `flow-curve-edited`, `exponent-table-edited` (tabela de φ digitada ou apagada na aba
Vent), `valve-cleaning`, `nucleation-estimate`, `exponent-from-feedback` e
`nucleation-from-feedback` (botões "Use" da aba Feedback: valor antigo e novo). Os detalhes trazem os
números do que foi gravado ou medido.
