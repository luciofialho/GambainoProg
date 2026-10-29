# POVOTO – contexto para o Claude Code

Firmware ESP32 que monitora e controla fermentação de cerveja (pressão e temperatura). A válvula ventila o fermentador direto para a atmosfera (**vent**) por um tempo estimado; o CO2 que sai é contado por um modelo de vazão da válvula (calibrado com ar no fermentador vazio, convertido para CO2 pela teoria e afinado pela SG desgaseificada). Daí saem o headspace, o balanço de CO2 e, principalmente, a densidade (SG). Converse em português.

O método antigo, com tanque de expansão (TE), está na tag `te-final-2026-10-11` (fallback só entre lotes; `docs/historico-te/README.md`). Plano da mudança: `docs/sem-te-plano.md`; manual de calibração e manutenção: `docs/manual-calibracao-manutencao.md`.

## Arquivos principais
- `PressureControl.cpp`: leitura de pressão (INA226, shunt 3 Ω, sensor 4–20 mA 0–2 bar YD6080), ciclo do vent (`planVent`, `processReliefCycle`, `processPressure`), verificação do vent e válvula presa aberta, headspace, CO2 dissolvido e SG. Modelo do vent: `include/VentModel.h` (funções puras; espelho `tests/vent_model.py`). Documentação: `docs/vent.md`.
- Rotinas de calibração (página Calibration, só em OFF): zero do sensor (`SensorZero.cpp`, `docs/pressure-sensor-zero.md`), ensaio de ventilação (`VentingTest.cpp`, `docs/venting-test.md`, histórico de 50 em `/venttests.bin`), volume do fermentador pelo tanque de expansão (`ExpansionTank.cpp`, `docs/expansion-tank-volume.md`), ciclo de limpeza da válvula, na página Control (`ValveCleaning.cpp`, `docs/valve-cleaning.md`). Eventos de calibração: `CalibrationEvents.cpp`.
- Pressão atmosférica (SideKick → altitude; o Povoto não tem barômetro próprio): `AtmosphericPressure.cpp`, `docs/atmospheric-pressure.md`. O SideKick (`SideKick/src/Sidekick-ambient.cpp`) envia a pressão (pacote `'A'`) e, com Dallas, a temperatura ambiente (`'V'`).
- `datalog.cpp`: logs "Cold" (periódico), "Relief" (um por vent; o nome ficou) e "Task".
- `PovotoTasks.cpp`: janelas de tarefa (Dump, Gas, Liquid, Dry Hopping, Dynamic Hopping).
- `AutoSetpoints.cpp` (+ `PovotoMail.cpp`): ações disparadas (triggered actions; nomes internos, chaves NVS, rotas e XML continuam "AutoSetpoints"). Documentação: `docs/triggered-actions.md`.
- Persistência: `docs/NVS-storage.md` (as chaves do TE ficam gravadas, sem uso: nunca reaproveitá-las); teste estrutural: `python tests/check_storage_schema.py`.
- CO2 dissolvido (estados inicial/equilíbrio/half-life/armado): `docs/dissolved-co2.md`; bench: `python tests/dissolved_co2_bench.py`. Estimativa (só registro) da janela de nucleação após dry hop: seção 8 do mesmo doc, `NucleationEstimate.h/.cpp`.
- Termômetros Dallas (fermentador, ambiente, headspace; papéis na página Settings): `docs/thermometers.md`.
- Controle adaptativo opcional de temperatura: `include/AdaptiveTemperature.h`, integrado em `TermperatureControl.cpp`; Settings → Adaptive hysteresis control (padrão desabilitado), diagnóstico `/temperaturestatus`, documentação `docs/adaptive-temperature.md`. Aprende em °C a subida após ligar, queda após desligar e correção da média; tendência por reta em 2 min (medianas de 15 s). Nunca posterga corte original, estende prazo ligado ou encurta descanso; pode antecipar a partida. Qualquer mudança de alvo apaga aprendizado; rampas suspendem e a aproximação aprende somente queda nas pausas até +2,5 °C. A opção é NVS (`adaptiveTemp`); estimativas têm checkpoint versionado em `pvt_temp/learn`, restaurado uma vez por boot após validar sensor/contexto/idade (24 h; sem NTP atual preserva o registro completo pendente, sem sobrescrever; registro originalmente sem data recupera apenas queda após o NTP chegar). Tendência, eventos e timers ficam em RAM. Debug (`debugging` ou override artificial da temperatura) e overrides das saídas suspendem o adaptativo sem apagar estimativas nem checkpoint (cancelam a espera de recuperação). Falha curta do sensor, intervalo > 5 s ou salto > 0,5 °C só interrompem as observações em andamento; falha de sensor de 60 s apaga. `/temperaturestatus` conta descartes e interrupções com o último motivo. Contexto do checkpoint (v2, 96 bytes) sem volumes da cerveja. Meia-faixa `FMTOFFSET` em `include/TemperatureOffset.h`, usada também pelo adaptativo. Benches do mesmo C++: `tests/adaptive_temperature_test.hpp` e `tests/temperature_learning_store_test.hpp` (compilar no PC; main de teste não entra no ESP32). Análises 999/159/160 fora do repo: `A:\Nuvem\Povoto\Calibracoes\Histerese`.
- Rastreabilidade adaptativa no Cold: `TempAdaptiveState`, estimativas de queda/subida/centro, tendência, limiares aplicados versus originais, veto de calor e contagens (ver `docs/adaptive-temperature.md`). Desabilitar em Settings é bypass completo, inclusive da espera de recuperação; critérios originais permanecem. O limite por pulso não equivale a garantir menor duração desde uma partida antecipada ou menor tempo total ligado.
- Alarmes de equipamento (sensor de pressão, válvula presa aberta, vent sem efeito, termômetro; bipes, tela, LEDs, attention LED): `docs/alarms.md`.
- Modo Conditioning (geladeira simples, balanço congelado, tasks bloqueadas): `docs/conditioning.md`.
- Taxa gCO2/L/d: `docs/gco2-rate.md`. Ao acrescentar colunas de log ou linhas no /getstatus, rodar `python tests/check_log_sizes.py` e `python tests/check_status_sizes.py` (limites de buffer; o /getstatus guarda ≥ 10% de folga do MAXSTATUSLEN (buffer estático `webStatusBuffer` do handler próprio do Povoto): diagnósticos novos do vent vão para o `/ventstatus`).
- Benches do vent: `python tests/vent_bench.py` (contagem contra simulação) e `python tests/venting_fit.py --selftest` (ajuste do ensaio).

## Regras de trabalho
- Pode haver fermentação em andamento com o equipamento em produção. Nunca gravar na placa (upload/OTA) sem confirmação explícita.
- Mudanças de diagnóstico não podem alterar controle, headspace, CO2 nem SG.
- Final de linha: CRLF, exceto os arquivos de `tests/eol_lf_files.txt` (LF). Editar com Edit (preserva); `sed -i` do Git Bash e o Write deixam LF. Antes de cada commit: `python tests/check_eol.py --fix` (arquivo novo entra como CRLF).
- Compatibilidade com o fallback: não apagar nem reaproveitar chaves NVS do TE, não mudar partições, mudar o magic de qualquer arquivo da `persist` cujo formato mude.
- Todo texto de tela, página web, `/getstatus` e alarme em inglês.
- O usuário confere os números: verificar antes de afirmar. Prefere versões completas (sem etapas intermediárias) e soluções com base física ou em análise de dados.
- Build: `IOTK_NTP.h` não pode ser incluído em arquivos que o LDF do PlatformIO varre primeiro (ordem alfabética, ex. `AtmosphericPressure.cpp`): ele monta mal os includes do `__IOTK_ESPAsyncServer`. Usar a declaração `unsigned long int NTPEpoch();`.

## Estado atual (11/10/2026)
- Branch `povoto-vent`: firmware só de vent, implementado e não gravado em placa nenhuma. Próximo passo: visita ao local (manual, seção 8), ensaio de ventilação com ar, análise do CSV e gravação da curva e do t0.
- Curva padrão até o primeiro ensaio: modelo K–β (k 82,8 s; β 1,06) dos ensaios de 22/10/2026 depois do reparo do vazamento, sem t0 (docs/vent.md).
- O expoente politrópico fixo 1,29 (recuperação medida na média diária, τ ≈ 30 s) continua na contagem (resfriamento) e na pressão assentada. Não mudar.
- Limites: pressão máxima de segurança até 2,3 bar (o sensor, 0–2 bar, lê bem até aí); pressão máxima de setpoint até 2 bar; número do Povoto 0–99 (o cloud usa site × 100 + número).
- Nomes: o evento de ventilação é "relief" nas telas, páginas e no cloud (`reliefs`, chave `rc`); "vent" nos docs e no código novo. TBLV = tempo entre os últimos vents (o maior entre o último intervalo e o tempo desde o último vent).
- Página Control: Valve (Auto/Open/Closed) e Relief once (POST); ver `docs/vent.md` seção 10.

Backlog e análise completos: `docs/povoto-backlog.md` e `docs/analise-160-headspace-vs-Tenv.md` (cópias do projeto Povoto no claude.ai).
