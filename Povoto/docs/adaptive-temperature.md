# Controle adaptativo de temperatura

A opção **Adaptive hysteresis control**, em Settings, aprende a resposta do
fermentador durante a operação normal. É desabilitada por padrão. O botão liga
ou desliga o recurso; os tempos de Cooling cycle e Heating cycle continuam
configurados como antes. `/temperaturestatus` mostra habilitação, estado,
estimativas, contagens, correção do centro e tendência.

## Limites de controle

O adaptativo aprende dois valores em °C: subida depois de ligar o frio e queda
depois de desligar. Uma compensação pode ficar em zero. Não é usado modelo de
segunda derivada: nos registros 999, 159 e 160 ele não melhorou consistentemente
a previsão. Planilhas e análises: `A:\Nuvem\Povoto\Calibracoes\Histerese`.

Para o alvo S e correção do centro C, a proposta é ligar em
`S + C + FMTOFFSET − subida` e desligar em `S + C − FMTOFFSET + queda`
(`FMTOFFSET` = 0,3 °C, em `include/TemperatureOffset.h`, a mesma meia-faixa da
regra original; as faixas de ±0,3 °C deste documento são esse valor). As propostas são
limitadas, em cada chamada, pelos limiares do controle original:

- O limiar de acionamento nunca fica acima do original. Permanece o descanso
  mínimo, inclusive nas retomadas de `CHILL (paused)`.
- Uma pausa (`CHILL (paused)`) só retoma o frio acima do meio da faixa em uso,
  `(partida + corte) / 2`, com ou sem o adaptativo (na regra original, o próprio
  alvo). Antes retomava logo acima do corte: a oscilação de um degrau do Dallas
  ligava o relé por cerca de 1 s (log 999, 29/10/2026, 17:44), e uma temperatura
  já assentada perto do corte gastava uma partida só para chegar nele (21:17, vale
  de 5,88 °C). Sem retomada, o frio volta pelo limiar normal de acionamento.
  O estado mostra `CHILL (paused)` só enquanto o descanso corre; depois dele,
  ainda abaixo do meio, mostra `IDLE` (desligado esperando temperatura), mas a
  retomada continua sendo no meio da faixa, não em `HystChillOn`.
- O limiar de desligamento nunca fica abaixo do original. Inclui a alteração
  original do limiar depois de cinco minutos ligado. Qualquer corte por
  temperatura que o controle anterior faria continua acontecendo. O prazo máximo
  ligado permanece o mesmo.
- A regra original corta em `alvo − FMTOFFSET` para qualquer alvo. Até 6 °C ela
  cortava no próprio alvo (faixa de 6,0 a 6,3 com alvo de 6), uma compensação
  grosseira da inércia que o adaptativo aprende como queda. Sem o adaptativo, ou
  antes de aprender a queda, o vale em alvos baixos fica mais fundo que antes
  (cerca de alvo − 0,45 com a queda de 0,144 °C medida no log 999).
- A correção do centro desloca os dois limiares juntos. Onde um deles chegaria
  ao limite original, o deslocamento para ali: o centro nunca estreita a faixa.
  Sem isso, no log 999 (corte travado em 6,0) a média acima do alvo baixava só a
  partida, e a faixa encolheria até 0,125 °C, com mais partidas.
- Existem pelo menos dois degraus de termômetro (0,125 °C) entre os limiares
  adaptativos; se a regra original não permite antecipar, prevalece a original.
- A faixa de ±0,3 °C é uma referência de regulação, não uma garantia de extremos.
  Os limites anteriores podem impedir centralização completa.

A garantia de não prolongamento compara pulsos iniciados no mesmo instante e
as regras originais aplicadas à temperatura observada. Antecipar uma partida
pode aumentar a duração contada desde seu início. Não há promessa de diminuir
horas acumuladas, número de partidas ou amplitude sem observar a operação.
Não foram ampliadas a faixa em temperaturas baixas nem as durações dos ciclos.

## Leitura, tendência e quantização

A biblioteca Dallas lê aproximadamente a cada segundo, em 12 bits
(0,0625 °C). O adaptativo coleta a cada segundo e usa a mediana de cada bloco
de 15 s. Nove pontos, separados por aproximadamente 15 s, formam a janela de
dois minutos da regressão linear. Ela é atualizada a cada bloco e descartada
na troca do estado efetivo das saídas (frio, calor, ambas desligadas).

A tendência só é confirmada quando a variação ajustada na janela corresponde
a pelo menos um degrau, e a diferença entre as médias dos três pontos finais
e iniciais confirma o sinal, com pelo menos meio degrau. Alternância de um
degrau sem tendência persistente fica como **unknown**, não como parada física
comprovada. Até completar a janela, a tendência também é desconhecida. Os
limiares e prazos originais não esperam por essa confirmação para desligar.

A velocidade é observada em todos os estados. Ela pode ser negativa com calor
ligado ou positiva com frio ligado. Representa a resposta conjunta de ambiente,
líquido, fermentação e equipamento; não identifica suas contribuições isoladas.

## Aprendizado por eventos

O controlador observa os níveis efetivos dos pinos de saída. A mediana do último
bloco de 15 s (até 30 s antes; sem ela, a leitura do instante) ancora cada
evento, em vez da primeira linha CHILL/IDLE do log de 30–60 s. Uma leitura
isolada não serve: a partida ocorre justamente na leitura do degrau de cima da
oscilação, e no log 999 de 29/10/2026 isso fez a subida ser aprendida como zero
em todas as partidas. As medianas seguintes fornecem extremos robustos; pico e
vale exigem dois degraus (0,125 °C) para serem confirmados (o vale também exige
tendência de subida). Um pulso de frio com
menos de um minuto (piscada do relé) não ensina subida nem queda.

- **Subida:** observa o pico após uma nova demanda, até dois blocos seguidos pelo
  menos dois degraus abaixo dele. Média móvel exponencial de peso 0,5, com variação
  máxima de um degrau por atualização e compensação limitada a 0,15 °C. Só aplica
  a antecipação de partida após três observações completas e duas positivas
  consecutivas. Retomadas de uma pausa temporizada não treinam esse valor.
- **Queda:** depois de um pulso completo observado, acompanha o vale até três
  blocos seguidos (45 s) dois degraus acima dele **e** tendência de subida
  confirmada (reta das 9 medianas em 2 min). A oscilação de dois degraus por
  30 s do DS18B20 produz no máximo duas medianas altas e, no fim da janela, pode
  sozinha tornar a reta positiva durante uma queda lenta: por isso os três
  blocos. Não há tempo mínimo após o desligamento (com calor de fermentação o
  vale pode vir cedo). Com 4–7 min de tempo morto entre o relé e o sensor, a
  queda após o corte chegou a 0,37–0,69 °C em FMT1 (29–30/11/2026). A primeira
  observação é adotada, até três vale a média simples, depois média móvel de
  peso 0,5 limitada a ±0,25 °C por observação; são aceitas respostas entre zero
  e `MaxDrop` (1,2 °C). Uma nova ação antes da
  recuperação fornece apenas um limite inferior: nos primeiros 15 min ele pode
  aumentar a estimativa, nunca diminuí-la como se fosse resposta completa.
  **Vale tardio** (2026-12-08): vale confirmado em até 30 min do corte
  (`EarlyValleyMs`) ensina sempre; entre 30 e 120 min (`LateValleyMs`) só ensina
  se o pulso partiu de uma **subida natural** — a mediana subiu pelo menos dois
  degraus (0,125 °C) do mínimo da fase parada até a partida, ou seja, o calor
  líquido (fermentação + ambiente) era positivo — **e** a temperatura ambiente,
  quando conhecida (Dallas próprio ou recebida há até 10 min), nunca ficou
  abaixo da cerveja desde o corte (veto, nunca critério de aceite). Sem ambiente
  decide só a subida natural; sem subida natural vale o limite de 30 min. A
  retomada de uma pausa temporizada mantém a evidência do pulso. Uma partida
  depois de um degrau de rampa ou mudança de alvo (o alvo desceu por baixo da
  temperatura) não tem subida natural. Sem vale em 120 min, descarta-se a
  observação: uma queda ambiental indefinida não vira uma inércia crescente do
  motor. Motivo: FMT1 07/12/2026, vales a 36–99 min do corte (inércia do
  chiller, ambiente a 24 °C com a cerveja a 12–21 °C) nunca ensinavam, e o
  vale passava de 1 °C abaixo do alvo. O risco é uma queda ambiental (sala
  esfriando de noite) depois de uma subida natural sem sensor ambiente: a queda
  aprendida fica maior, o corte seguinte antecipa, o ciclo seguinte mede uma
  queda menor e a média móvel corrige (±0,25 por ciclo). O resultado do último
  vale vai para o log Cold (`HystValley`: `coasting`, `learned`, `late learned`,
  `late, no rise`, `late, ambient`, `timeout`, `interrupted`) e o
  `/temperaturestatus` conta os vales tardios aprendidos e recusados.
- **Centro:** integra temperatura no tempo, a cada segundo. De uma nova demanda
  de frio à seguinte, havendo pelo menos dez minutos e nenhum aquecimento,
  corrige o centro por 25% de `alvo − média`, limitado a ±0,05 °C por ciclo e
  ±0,2 °C acumulados. Pausas intermediárias não são ciclos completos.

**Corte pela mediana.** O corte adaptativo (`cutReached`) compara a mediana de
15 s, a mesma âncora da queda aprendida; o corte original (alvo − FMTOFFSET)
continua na leitura e nunca espera. Com a queda no teto, o corte fica só dois
degraus abaixo da partida, a amplitude da oscilação do DS18B20, e no tempo morto
o termômetro fica parado: pela leitura, uma oscilação encerrava o pulso em
segundos (simulação com o platô de FMT1 em 30/11/2026: até 34 de 38 pulsos com
menos de 1 min). Sem mediana recente, vale a leitura.

Os ganhos e limites são valores iniciais conservadores da implementação,
testados em cenários do controlador. A previsão histórica não é uma validação
em malha fechada desses ganhos. Quando o centro encontra os limites originais,
a correção fica limitada; não autoriza resfriamento adicional para eliminar o
erro restante.

## Mudança de alvo, rampas e situações sem aprendizado

Queda, subida e centro são deltas em relação ao alvo: os limiares são sempre
calculados sobre o alvo do momento.

**Rampa (alvo lento).** Os degraus de 0,1 °C e o ajuste final para o alvo lento
só movem a referência: nada é descartado e os limiares acompanham o alvo. Queda
e subida continuam aprendendo (são excursões da temperatura depois do corte ou
da partida). O centro continua aplicado, mas não é atualizado: a média de um
ciclo contra um alvo que se move mede o atraso da rampa, não um desvio da
regulação. Um ciclo que incluiu tempo de rampa não corrige o centro; volta a
corrigir no ciclo completo seguinte ao fim da rampa. A regra original alarga em
FMTOFFSET o lado para onde o alvo anda (corte em alvo − 0,6 na descida, partida
em alvo + 0,6 na subida); com o adaptativo o controle continua centrado no alvo
do momento, dentro dos limites originais. Na descida o corte adaptativo fica
acima do alargado; na subida o frio parte em alvo + 0,3 em vez de + 0,6. No
lote de 06/12/2026 (FMT1, 21 °C, rampa de ~5 °C/dia) o descarte na rampa levou
o corte para alvo − 0,5 e o vale a cerca de 1 °C abaixo do alvo.

**Mudança direta** (qualquer tamanho; inclui a que cancela uma rampa e o alvo
atual que muda junto com o início de uma rampa). Mantém a queda e o tempo de
recuperação com confiança de uma observação: a primeira resposta no alvo novo
pesa metade, depois vale a média simples até três. Zera centro (carga térmica
contra o ambiente, própria do alvo; 0,188 em 18 °C e 0,054 em 21 °C no mesmo
lote) e subida, cancela a espera de recuperação e recomeça a aproximação. A
queda é a que menos muda com o alvo (0,386 em 18 °C; primeira observação em
21 °C, 0,375). Uma queda herdada maior que a real corta cedo (temperatura acima
do alvo e mais partidas até a revisão); menor, corta mais tarde, no máximo no
corte original.

Na aproximação a um alvo constante, começa a observar a
partir de 2,5 °C acima dele (inclusive). Nessa fase aprende **somente a queda
residual em pausas temporizadas do frio**, não em um IDLE comum. O desligamento
precisa ser observado entre o alvo e alvo + 2,5 °C; entrar nessa faixa já durante
uma pausa não reconstrói o evento anterior. Um pulso já ligado ao entrar na
faixa pode fornecer essa observação, sem exigir uma nova partida.

A queda aprendida nas pausas já pode antecipar o corte ao chegar perto do alvo,
sempre limitada pelos critérios originais. Uma recuperação incompleta continua
fornecendo apenas um limite inferior, nunca uma queda completa menor. O limite
de resposta aceita continua sendo `MaxDrop`: ampliar a faixa de observação não
amplia a compensação máxima. Essa estimativa inicial é atualizada pelos eventos
seguintes; pulsos de aproximação podem ter resposta diferente dos de manutenção.
Observar pausas na aproximação, por si só, não inicia a espera adaptativa de
aquecimento. O estado continua `learning` durante a aproximação, mesmo quando
já existe uma estimativa provisória de queda.

Ao entrar em ±0,3 °C, habilita o aprendizado de regulação. Subida e centro
esperam uma nova demanda de frio, sem confundir a retomada de uma pausa com um
ciclo novo. A média da aproximação não corrige o centro. A cauda de um pulso
iniciado na aproximação só pode ensinar queda se terminar em pausa temporizada
na faixa descrita acima; chegar a ±0,3 °C durante esse pulso não o transforma em
um ciclo de regulação. A oscilação normal ao redor de um alvo constante não
apaga o aprendizado.

Leituras inválidas do sensor por menos de 5 s são ignoradas: o acompanhamento
continua com a última leitura válida, inclusive se o relé mudar nesse intervalo.
No log 999 de 29/10/2026 a leitura falhava justamente ao desligar o frio para a
pausa (ruído do relé), e as quedas das pausas eram perdidas.
Leitura inválida por 5 s ou mais, salto superior a 0,5 °C entre observações ou
interrupção do acompanhamento superior a cinco segundos **interrompem** apenas o
que estava em observação (pico, vale, média do ciclo, tendência e o pulso em
andamento); as estimativas e a cópia na NVS são mantidas. O acompanhamento
recomeça na leitura válida seguinte; um pulso já ligado nesse instante não
ensina nada. Durante a falha do sensor valem os limiares originais. Só uma
falha que dure 60 s, o mesmo tempo em que a regra original mantém a última
temperatura, descarta as estimativas, inclusive na NVS.

Overrides das saídas, modo debug (`debugging`) e override artificial da
temperatura **suspendem** o adaptativo, mesmo com a opção habilitada: nada é
observado nem aplicado, valem os critérios originais e a espera adaptativa de
recuperação é cancelada. As estimativas e a cópia na NVS são mantidas, sem
gravações durante a suspensão; temperaturas artificiais nunca entram no
aprendizado. Ao final, o acompanhamento recomeça como depois de uma
interrupção. `/temperaturestatus` informa `suspended (debug)` ou
`paused (estimates kept)`.

Modo Off, transferência e opção desabilitada descartam aprendizado e
observações, inclusive na NVS. Retomar o automático começa pela regra anterior.
Fermenting, Conditioning e Manual control podem usar o adaptativo. Não modifica
pressão, headspace, CO2 ou SG. Um reinício pode recuperar as estimativas
conforme os critérios de persistência abaixo.

## Evitar a alternância frio/calor

A regra original só religa o aquecedor abaixo de `alvo − α × FMTOFFSET`, com α
de 3 nos primeiros 5 min sem frio, caindo linearmente até 2 aos 20 min (antes
ia até 1). Com o corte em `alvo − FMTOFFSET` em qualquer alvo, o vale passa de
`alvo − FMTOFFSET`; com α = 1 o aquecedor ligaria depois de quase todo ciclo.

Depois de desligar o frio, além da regra original de descanso e tolerância do
aquecedor, aplica-se uma espera de recuperação de no mínimo 20 min. Ela pode
usar o tempo aprendido da recuperação mais dois minutos, limitada a uma hora.
Uma observação de vale ainda em andamento pode estender a espera até 30 min.
Uma tendência positiva confirmada, a até 0,6 °C abaixo do alvo, permite aguardar
a recuperação natural até o limite de uma hora. Com o piso de α = 2 da regra
original, o aquecedor nunca é pedido acima de alvo − 0,6 °C, e essa condição
deixou de atuar; fica no código como proteção.

Um desvio maior que 3 × FMTOFFSET (0,9 °C) abaixo do alvo libera essa espera
adaptativa (o limite de 0,6 °C acima é 2 × FMTOFFSET); as
regras originais de aquecimento e descanso ainda precisam permitir aquecer.
Após uma hora a espera adaptativa sempre termina, mesmo sem tendência confiável.
Assim, ambiente frio persistente pode exigir calor. Se ele ligar, a observação
do vale é interrompida e não usa a ação do aquecedor como recuperação natural.

Desabilitar a opção volta aos limiares originais sem alterar o estado ou os
timers do ciclo. O bypass é completo: apaga estimativas, tendência e qualquer
espera adaptativa de recuperação. Não resta bloqueio adaptativo de aquecimento
com a opção desabilitada; as proteções originais ainda se aplicam. O
controle de corte do aquecedor continua sendo o original; não foi implementado
aprendizado de inércia do aquecedor.

## Persistência, diagnóstico e testes

A opção `FMTData.adaptiveTemperature` continua na chave booleana `adaptiveTemp`
em `pvt_settings`, ausente = false. Backup JSON inclui `adaptiveTemperature`;
arquivos antigos mantêm a opção atual. O aprendizado tem um registro separado,
`pvt_temp/learn`, de 92 bytes, com versão (3) e checksum; registros de versões
anteriores são descartados (um reaprendizado). Não faz parte do backup
de Settings, não muda schema, partições nem arquivos da partição persist.

O registro guarda queda, subida, centro, contagens, confirmações da subida,
tempo estimado de recuperação e se já entrou em regulação. Também guarda
modo, identidade do lote (número, data e nome), volume do tanque, ROM do
termômetro do fermentador e configurações dos ciclos de frio/calor. Qualquer
diferença nesse contexto descarta a cópia e o aprendizado em RAM. Volume inicial
e volume removido por Dump não fazem parte: um Dump ou a correção do volume
inicial não alteram a resposta o bastante para reaprender. O alvo também não:
um degrau de rampa não muda o registro, e uma mudança direta reduz as
estimativas em RAM, que regravam o registro. Uma mudança direta antes da
recuperação do boot (por exemplo, esperando o NTP) reduz o registro do mesmo
modo ao recuperá-lo; degraus de rampa nesse intervalo não. Novo lote, reset do
ciclo de controle, factory reset e reescrita de schema também invalidam o
registro. Voltar ao alvo anterior não recupera o que foi descartado.

Após reiniciar, lê o registro **uma única vez** e exige dez segundos de leituras
válidas, sem saltos maiores que 0,5 °C ou lacunas maiores que cinco segundos.
O boot concede até dois minutos para a primeira leitura do Dallas; depois da
primeira leitura válida, uma falha de 60 s invalida também a recuperação
pendente. Durante uma suspensão (override ou debug) a recuperação espera.
Com horário NTP válido nos dois lados, aceita um registro de até 24 horas e
rejeita registros futuros. São limites conservadores da política, não uma
medida exata do tempo desligado: o horário salvo é o do último checkpoint.

Se o NTP ainda não estiver disponível, mantém o registro completo **pendente e
intacto na NVS**, sem prazo de redução ou descarte por idade. Não restaura nem
sobrescreve o registro durante essa espera, inclusive se novas observações
produzirem aprendizado em RAM. O controle continua operando e coletando essas
observações. Ao chegar um horário válido, prefere o aprendizado novo se ele já
existir; caso contrário, confere a idade do registro e tenta recuperá-lo. As
invalidações por contexto, sensor, modo ou reset continuam valendo sem NTP.

Se o registro tiver sido **salvo sem horário**, esperar pelo NTP atual não
permite reconstruir sua idade. Nesse caso, depois que o NTP atual chegar,
recupera apenas a queda, com uma observação de confiança; subida, centro e tempo
de recuperação ficam zerados. Se só havia aprendizado de subida/centro, começa
do zero. O estado de aproximação ou
regulação é preservado, sem promover uma estimativa da aproximação a um ciclo
de regulação. A temperatura precisa estar a até 2,5 °C do alvo; um registro da
aproximação também exige temperatura maior ou igual a alvo − 0,3 °C.

Um registro de regulação compatível pode voltar a atuar abaixo da faixa de
±0,3 °C, sem esperar um novo cruzamento. Tendência, pico/vale pendente, média do
ciclo incompleto, estado dos relés, esperas em andamento e relógios de millis
não são restaurados. O pulso eventualmente ligado durante a recuperação não
é tratado como um pulso completo observado. Os limites originais continuam
valendo; não se reconstrói a trajetória ocorrida enquanto o equipamento estava
desligado.

Grava depois de uma atualização efetiva, no máximo uma vez por minuto, e renova
o horário a cada hora de acompanhamento válido mesmo se as estimativas não
mudarem. A primeira estimativa é gravada sem esperar esse minuto. Uma falha na
gravação mantém a atualização pendente para nova tentativa; uma falha ao apagar
é repetida com intervalo de cinco segundos. Alterações nos últimos 60 segundos
podem não ter sido gravadas antes de uma interrupção. A invalidação não espera
o intervalo das gravações normais. Na ausência de registro válido, o controle
reaprende normalmente.

`/temperaturestatus` acrescenta `Learning storage`: `pending restore`,
`restored`, `restored (drop only)`, `saved`, `empty` ou `invalidating`.

Também informa quantas vezes as estimativas foram descartadas desde o boot, com
o último motivo e há quanto tempo (`Learning discarded`: mudança direta de alvo,
com a queda mantida, opção desabilitada, modo/sem alvo, falha de sensor acima de 60 s, mudança de
lote ou Settings, reset de lote ou ciclo), e quantas vezes as observações foram
interrompidas mantendo as estimativas (`Observations interrupted`: leitura
inválida, intervalo do controle acima de 5 s, salto acima de 0,5 °C, override
ou debug). Só contam descartes em que havia aprendizado. Os contadores ficam em
RAM.

O diagnóstico separado `/temperaturestatus` mantém o orçamento de `/getstatus`
sem acrescentar campos nessa página. Valores **unknown** de velocidade são diagnósticos sem
autorização de tendência para o controle. Os ganhos são conferíveis em
`include/AdaptiveTemperature.h`.

O log Cold acrescenta as colunas abaixo ao final, preservando as posições
anteriores. Os valores refletem a última decisão do controle, na cadência já
configurada para o log; não é um registro de cada transição do relé.

| Coluna | Significado |
|---|---|
| HystState | `disabled`, `debug`, `paused` (falha do sensor de 5 s ou mais, ou override; estimativas mantidas), `waiting`, `learning` ou `regulating`; acrescido de `, heat blocked` quando o aquecimento seria permitido pelos critérios originais, mas foi bloqueado pela recuperação adaptativa |
| HystDrop / HystRise | Estimativas aprendidas em °C; vazio antes da primeira observação ou sem atuação adaptativa |
| HystCenter | Correção atual do centro em °C; vazio se o recurso não está apto |
| HystChillOn / HystChillOff | Limiares de acionamento e corte utilizados na última decisão, em °C |
| HystLegacyOn / HystLegacyOff | Limiares que a regra original usaria naquela mesma decisão, em °C |
| HystDropSamples / HystRiseSamples | Contagem das atualizações do aprendizado de queda/subida; zero se inativo |
| DallasFaults | Falhas do termômetro do fermentador desde o boot (as mesmas de `/getstatus`); um degrau localiza a falha no tempo |

A tendência (°C/min) não vai ao log; aparece em `/temperaturestatus`.

`HystChillOn` é o limiar para novas demandas. Retomadas de uma pausa por tempo
máximo usam o descanso da regra original e exigem passar do meio entre `HystChillOn` e `HystChillOff`;
por isso um `IDLE` que veio de pausa pode partir abaixo de `HystChillOn`. Os limiares
são os avaliados pelo controle automático, mesmo quando um override posterior
força a saída; nesse caso o adaptativo fica suspenso (`paused`) e os pares de
limiares coincidem.

`HystRise` mostra a estimativa, que ainda pode estar aguardando a
confirmação de repetição para antecipar a partida. Os limiares mostram a ação
efetiva e permitem essa distinção. O corte é sempre maior ou igual ao corte
original, e o limiar de partida nunca é superior ao original. Com a opção
desabilitada, os pares de limiares coincidem e não há `heat blocked`.
Temperatura/alvo inválidos deixam os limiares vazios, em vez de reutilizar uma
decisão anterior. Essas comparações não reconstroem a temperatura que ocorreria
com comandos diferentes, nem garantem menor tempo total ligado.

Teste do mesmo C++ usado no firmware: `tests/adaptive_temperature_test.hpp`.
É `.hpp` porque `src_dir=.` do PlatformIO não deve incorporar o main de teste
ao firmware. Compilar com C++11 ou superior, por exemplo:

```text
c++ -std=c++11 -UNDEBUG -x c++ tests/adaptive_temperature_test.hpp -o adaptive-test
./adaptive-test
```

No Windows sem compilador nativo, `pip install ziglang` e
`python -m ziglang c++` no lugar de `c++`. O `-UNDEBUG` é obrigatório: com
otimização (`-O1` ou mais) o zig define `NDEBUG` e os `assert` somem, e o teste
"passa" sem verificar nada.

O teste verifica limites originais, aprendizado e centro, mudanças de alvo e
rampas,
suspensão, oscilação de um degrau, tendência em todos os estados, dados
interrompidos, recuperação com saída do modo adaptativo, falhas e rollover de
millis. Também verifica pausas na aproximação até 2,5 °C acima do alvo,
observações parciais, exclusão de IDLE comum e separação de subida/centro.
`tests/temperature_learning_store_test.hpp`, compilado da mesma forma, exercita
a política real com armazenamento simulado: recuperação abaixo do alvo,
confiança reduzida, idade/contexto/checksum/versão, invalidações, falhas e
repetições de escrita, cadência e rollover. Não substitui uma verificação de
reinício na placa.
Compilar o firmware com `pio run -e Povoto`; nenhuma gravação em placa
é parte dessa verificação.
