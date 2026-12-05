# Потеря ответа ChatGPT Voice после close/open (2026-12-05)

## Границы

До снятия этого снимка `alisa-bridge.service` не перезапускался. Проверки выполнены read-only на Ubuntu24 и станции. Не менялись Chromium/профиль, микрофон/VQE, авторизация, сеть/SSH, аудиоустройства, Native Focus и механизм голосовой активации. Runtime Bridge живёт отдельно от этого репозитория; здесь сохраняются диагностика и переносимое исправление.

## Последний известный штатный первый запуск

В раннем коротком срезе после старта persistent Chromium зафиксировано: UDP `received=6081`, `played=6079`, `late=3`, `concealed=3`; host playback queue overruns/sequence gaps `0`, максимальный event-loop lag `73.6 ms`. Этот sample был idle/коротким, не привязан к произнесённому GPT-ответу и не доказывает полноценный звуковой сигнал в колонке. Source: [persistent Chromium lifecycle](alisa-persistent-chromium-lifecycle-2026-12-05.md).

До текущего отказа cumulative baseline перед persistent Chromium был значительно хуже по своевременности: UDP `late=27683`, `concealed=27688`; host queue overruns/sequence gaps `3`; event-loop lag максимум `182.2 ms`. Это отдельный старый процесс/snapshot и напрямую сравнивать absolute counters нельзя.

## Снимок после повторных открытий, до любого Bridge restart

Снимок снят 2026-12-05 около 14:38 MSK. Служба оставалась active с PID `963352`; `voice.py` PID `963530`; единственный выделенный Chromium master PID `965207`. Process age — примерно 8 ч, Browser Native Messaging host PID `965366`; отдельного параллельного Chromium master для Bridge-профиля не найдено.

Voice controller на момент выборки: `phase=running`, `successful_actions=6`, `voice_commands=6`, `last_action=close` в 14:35:48, `native_events_connected=true`, последняя команда пришла от `native-station`. Сразу после close журнал зафиксировал `Native Alice replies: normal`; в активном Voice до close были `handled by station agent` события. Значит open/close и переключение штатного поведения станции продолжали работать. Точного исторического `focus_ready` для каждого из двух запусков журнал не сохраняет; текущий срез после close не является показанием focus во время отсутствующего GPT-ответа.

PipeWire при закрытой сессии:

- `alice_station_capture` присутствовал, 16 kHz mono; непрерывный `AliceVoiceBridge/StationMicrophone` stream был не-corked, направлен в этот виртуальный capture. Это совместимо с тем, что GPT продолжал слышать владельца.
- `alice_station_speaker` присутствовал, 48 kHz stereo; его Bridge monitor recorder оставался подключён к `.monitor`.
- На момент среза Chromium sink-input отсутствовал; это ожидаемо после `close` и не позволяет установить его маршрут/уровень во время неудачного GPT-ответа.
- Ни один второй комплект виртуальных устройств/Bridge receiver не обнаружен.

Текущий корректный runtime-файл — `/home/user/.local/state/alisa-voice/bridge/runtime/state.json` (PID совпал с systemd MainPID; `updated_at` обновлялся). Cumulative значения с момента запуска около 8 ч: playback datagram bytes `531,673,096`; Bridge playback dropped `72,960` bytes = `19` queue overruns/sequence gaps, stale/socket-blocked drops `0`, max queue `120 ms`; `playback_monitor_gap_events=19`, max monitor gap `295.6 ms`; UDP receiver `received=1,493,290`, `played=1,493,448`, `late=41,922`, `concealed=42,098`, `underruns=0`, `invalid=0`, `duplicate=0`, `resync=4`. Эти значения показывают пропуски/своевременность, но являются cumulative за 8 ч и не доказывают, что именно они вызвали постоянную тишину после второго open. Нужна дельта вокруг одного ответа.

На станции был ровно один `aplay --alice-packet-playback` worker, и ALSA `hw_params` показывали S16_LE stereo 48 kHz, period 960, buffer 7680. Однако procfs `status` под packet-playback LD_PRELOAD выдавал `appl_ptr=0`, отрицательный `delay` и физически невозможное `avail`; поэтому его `RUNNING`/указатели не считаются свидетельством реального декодированного сигнала. Наличие работающего process и рост UDP played counters доказывают прохождение кадров, не ненулевой PCM на выходе.

PipeWire graph clock был `48000 Hz`, Chromium sink route должен быть 48 kHz stereo и Bridge monitor/Opus path — 48 kHz stereo. Отдельный mismatch частоты не выявлен на доступных endpoint-ах; фактическое Chromium stream во время сломанного ответа не был активен во время read-only среза.

## Что локализовано и чего пока не хватает

Сбой не находится в микрофонном направлении: capture graph жив, VQE/RX/voice open-close продолжают работать. У Bridge есть транспортные потери (19 локальных queue overrun и около 42k late/concealed за 8 ч), но нет новых признаков полного отказа receiver (`underruns=0`, нет invalid/duplicate; queue сейчас 0). Счётчики receiver показывают кадры, а не аудиосодержание. DIALOG focus возвращается в IDLE после close (`Native Alice replies: normal`), но для второго open отдельного исторического `focus_ready`/ошибки в текущем логе нет.

Во время самого GPT-ответа ещё не измерены три различающих факта: (1) появился ли Chromium sink-input и на `alice_station_speaker` ли он был назначен; (2) ненулевой ли PCM на `.monitor`; (3) соответствуют ли рост `played`/`late` дельте именно этого ответа. Без этого объявлять конкретную причину исчезновения сигнала преждевременно. Следующий краткий контрольный ответ следует снять дельтами без перезапуска: PipeWire свойства Chromium sink-input + RMS/peak только как агрегаты, runtime JSON до/после, DIALOG event/error, UDP delta. На станции ALSA procfs под shim не использовать как proof-of-signal.

## Контроль повторного lifecycle и idle-signal (около 14:47 MSK)

Native Agent history подтверждает 7 полных `open/close` пар после запуска persistent Chromium: все 7 `open` завершились `ok=true`, `close` завершились `ok=true`, все 7 close имеют `capture_released=true`. Активация до routed active capture: `2379.9, 2245.9, 2183.6, 2100.9, 2161.5, 2129.7, 2258.8 ms` (медиана `2183.6 ms`). Это подтверждает повторный lifecycle микрофона и focus command path, но не прохождение ответа GPT.

Во время 12-секундного sampler после последнего `close`: Chromium sink-input `0`; Bridge monitor recorder оставался источником измерения, но на `alice_station_speaker.monitor` получено `512` блоков PCM по 20 ms, RMS mean/max `0`, peak `0`, блоков с RMS >4 — `0`. Это настоящий цифровой ноль в PipeWire monitor за idle-интервал, ожидаемый при закрытой голосовой сессии, а не замер текущего GPT-ответа.

За эти же 12 секунд playback UDP `received` и `played` увеличились примерно на `600` кадров, но `late` и `concealed` также выросли примерно на `600` каждое; Bridge queue осталась `0 ms`, новых host overrun не было, `underruns=0`, UDP `resync` не изменился. Получается, при idle Bridge продолжает передавать регулярные тихие кадры; receiver counters могут классифицировать тихий/late playout и не доказывают потерю конкретного ненулевого речевого PCM. Нужна активная речевая дельта, иначе это не доказательство первопричины.

## Третий неуспешный сеанс и переключение устройства (около 14:56–15:00 MSK)

Запущен 60-секундный read-only sampler; PCM не сохранялся, считались только 20-мс RMS/peak. На исходной idle точке было `RMS=0`, Bridge `queue=0 ms`, `overruns=19`, `underruns=0`, `late=88979`, `concealed=89163`, `resync=5`.

На 51.4 секунде появился Chromium `Playback` sink-input (PID `1147153`, browser audio service выделенного профиля): `sink_id=8903` → `alice_station_speaker`, `float32le`, stereo 48 kHz, muted=no. Поток сначала был corked, затем через ~0.5 s стал uncorked; Native Agent сообщил `mode=chat`, `focus_ready=1`, Bridge `native_alice_paused=true`, а voice controller записал успешный `open` (17-й action). В последующие примерно 9 секунд монитор `.monitor` показывал RMS `0` и peak `0`; Bridge queue оставалась `0 ms`, overrun/stale/socket drops и underrun не росли, `resync` оставался `5`. UDP `received/played` продолжали идти примерно в realtime, при этом late/concealed также возрастали.

Это локализует наблюдённую тишину после Chromium sink-input: правильный sink, sample rate и Native DIALOG focus были подняты, но в этом измерительном окне нулевой PCM наблюдался на speaker monitor. Сам sampler не зафиксировал факт, что GPT именно в эти 9 секунд закончил генерировать устную реплику; поэтому zero-RMS является strong evidence на участке Chromium→PipeWire, но причинную связь с аудиоответом необходимо подтвердить тестом с известной ожидаемой фразой. Receiver `resync` не сбрасывался на open, и не видно роста локальной очереди.

После пользовательского переключения выходных устройств и возврата (read-only срез около 15:00): Voice уже `close`/IDLE, `focus_ready=0`, `native_alice_paused=false`, `capture_released=true`; активных Chromium sink/source streams нет. `default_sink` — физический аналоговый output Ubuntu, `default_source=alice_station_mic`; `alice_station_speaker` доступен как отдельный виртуальный sink (48 kHz stereo), сейчас suspended в idle. Bridge `microphone_rms=0.000006`, mic queue 0 ms; cumulative mic overrun `49,117` и dropped `15,728,640` bytes. При этом закрытая сессия ожидаемо не имела активного Chromium capture; этот idle срез не доказывает текущую аппаратную неисправность микрофона.

По состоянию станции проверено ровно по одному `socat` microphone worker и `aplay --version --process-id-file` packet-playback worker; дублей receiver не найдено. За период открытий receiver `resync=5` не менялся, значит отдельного явного reinitialization/reset playout clock между Voice-сессиями нет (одна инстанция продолжает жить с Bridge). Однако late/concealed cumulative достигли примерно `97,728/97,914`; эти числа не разбиты на сеансы и сами по себе не доказывают причину тишины.

## Сравнение по имеющимся фактам

| Сеанс | Доступное evidence | Вывод |
|---|---|---|
| Первый после restart | Ранний короткий snapshot: RX 6,081, played 6,079, late/concealed 3/3, host queue overrun 0; не снят во время речи | Сервис стартовал без видимой проблемы, но доказательство аудиовыхода неполное |
| Второй | Владелец сообщает искажение; session-specific counters/sink state не были записаны | Точную границу в прошлом восстановить нельзя; абсолютные cumulative values не позволяют ретроспективный вывод |
| Третий | Chromium Playback на правильном sink и 48 kHz, uncorked, focus ready; monitor в измеренном активном интервале был zero-RMS; UDP queue/underrun не показывали нового сбоя | В захваченном окне проблема выше Bridge/UDP (Chromium/WebRTC output → PipeWire PCM); нужен контрольный ожидаемый TTS ответ, чтобы подтвердить signal absence при действительно говорящем GPT |

## Контролируемый restart и новый baseline (15:02 MSK)

После сохранения предыдущих неисправных снимков выполнен ровно один контролируемый `systemctl --user restart alisa-bridge.service`. Service active, `NRestarts=0`, новый MainPID `1166134`; persistent Chromium PID `1166478`; Native Messaging connected. Voice controller перешёл в IDLE (`focus_ready=0`). PipeWire сохранил один и тот же комплект модулей `[536870913,536870914,536870915]`; один station packet-playback worker (`aplay` PID `28179`), два Native Agent helper процесса (agent + его штатный guardian), дублирующих playback workers нет.

Первый post-restart срез: `received=249`, `played=247`, `late=0`, `concealed=0`, `resync=0`, host queue `0`, queue overruns/stale/socket drops `0`, playback underruns `0`; Bridge clock `48 kHz`, UDP/jitter `40 ms`, opus stereo. Примерно через две минуты sampler baseline: RX/played `4725/4723`, late/concealed `63/63`, resync `0`, playback queue `0`, underruns `0`, Bridge event-loop lag max `90.1 ms` (2 события), microphone queue overruns `219` / dropped bytes `70,080` cumulative с этого старта. Эти две точки дают новое начало для трёх запрошенных пользовательских сеансов; они не являются доказательством исправления.

Выполнение сравнения первого, второго и третьего **после этого restart** зависит от трёх естественных Native Agent open/close тестов с фактическим коротким GPT spoken response. Sampler запущен на 240 s и автоматически пишет на сессию open/close: активный Chromium sink/format/cork/mute, focus, speaker monitor RMS aggregates, queue/underrun/late/concealed/resync deltas и mic counters. На момент этой записи новых open actions ещё не поступило; Bridge между тестами не перезапускать.

240-секундный sampler завершился без новых Native Agent действий (`voice_commands=0`, открытий после restart `0`, Voice — IDLE). Значит post-restart comparison 1/2/3 не удалось выполнить без подмены естественных голосовых тестов ручным запуском. На финише: playback queue `0`, overrun/stale/socket drops `0`, underruns `0`, `resync=0`, UDP `received/played=16,741/16,739`, `late/concealed=109/109`; PipeWire monitor в IDLE не имел активного Chromium output stream. За ~4 минуты накоплено `microphone_queue_overruns=770`, dropped `246,400` bytes; current source RMS `0.000217`. Это отдельный заметный mic-transport backlog, но без активного браузерного capture нельзя доказать, что он вызвал замеченное владельцем отсутствие реакции.

## Дальнейший шаг

После контрольного ответа исправить только доказанную причину в Bridge playback lifecycle. Не менять Chromium/profile, VQE/mic, authorization, network/SSH, focus/activation. Перезапускать Bridge можно только после сохранения этого снимка и подготовленного исправления; сам restart не является исправлением или проверкой.

## Состояние после контролируемого restart: восстановление не подтверждено

Сначала владелец написал «Работает», затем уточнил: «Так я поторопился, не работает сейчас». Последнее сообщение отменяет предыдущее предположение о восстановлении: Voice по-прежнему неисправен. Инструментального post-restart сравнения сеансов нет — 240-секундный sampler не зарегистрировал ни одного Voice open (`voice_commands=0`). Значит нет подтверждения исправления ни для микрофона, ни для ответа GPT; причина отказа остаётся неизвестной. Контролируемый restart предшествовал этим сообщениям, но это не локализует и не исправляет первопричину, и не должен применяться при каждом open.

## Поздние post-restart циклы и повторный idle-срез (15:12–15:54 MSK)

После окончания первого sampler Voice controller всё же зарегистрировал естественные циклы. Первые три после restart:

| Цикл | `open` / activation | `close` / capture release | Что подтверждено |
|---|---|---|---|
| 1 | 15:12:44 / 2,568.5 ms | 15:12:54 / `true` | Команда открыла Voice, close освободил capture |
| 2 | 15:13:06 / 2,170.3 ms | 15:13:17 / `true` | То же |
| 3 | 15:14:15 / 2,302.8 ms | 15:14:50 / `true` | То же |

Вызовы завершились `ok=true`; эти журналы подтверждают Native Agent → Voice lifecycle, но не содержат sink/monitor PCM и не доказывают, что ожидаемая речь прошла до динамика. Позднее журнал зарегистрировал ещё несколько открытий, включая три `open` без промежуточного `close` в интервале 15:44–15:45; это фиксирует повторы команды, но само по себе не доказывает дублирования playback worker/task. Текущий `voice.json` после закрытия показывает `phase=running` контроллера, Agent `mode=idle`, `focus_ready=0`, `capture_released=true`.

В `browser.log` есть `ASR: No room in socket buffer` с `Broken pipe (32)`/«Обрыв канала» около 15:13:16 и 15:45:23 — практически у соответствующих `close`. В Chromium этот лог исходит из `services/audio/sync_reader.cc`; источник описывает выходной audio sync reader и обнуление буфера при аномальном отставании renderer ([Chromium source](https://chromium.googlesource.com/chromium/src/+/HEAD/services/audio/sync_reader.cc)). Совпадение с `close` делает закрытие потока правдоподобным объяснением этих конкретных записей, но не устанавливает причину отсутствия TTS в следующем сеансе.

Новый 60-секундный sampler выполнен 15:53:28–15:54:28 MSK; аудио не сохранялось. Voice всё время оставался IDLE, `focus_ready=0`, новых open/close не было, активных Chromium sink-input на `alice_station_mic`/`alice_station_speaker` не было. Поэтому speaker monitor дал 2,994 блока, все цифровой ноль (ожидаемо в idle); source микрофона `alice_station_mic` дал 2,995 блоков, mean RMS `0.0001219`, max `0.0014078`, только 2 блока выше `0.001` — пользовательской речи во время замера не зафиксировано.

За ту же минуту UDP `received/played` выросли `2,983/2,983`, `late/concealed` также `2,983/2,983`; `queue=0`, host queue-overrun/sequence-gap остались `6/6`, monitor gaps `5` (max `243.7 ms`), receiver/host underruns `0`, resync/invalid/duplicate `0`. Поскольку дельта получена в IDLE при нулевом speaker PCM, эти receiver late/concealed counters нельзя приписать потере именно GPT-речи. Mic queue-overrun вырос на `534`, dropped bytes — на `170,880`; при отсутствии активной речи это показывает нагрузку/дропы постоянно работающего mic path, но не доказывает, что пользовательские слова терялись в одном из циклов.

На станции в этом срезе живы ровно один packet-playback `aplay` (PID `28179`) и один microphone `socat` (PID `28178`); это опровергает гипотезу об исчезнувшем receiver. Bridge остаётся тем же PID `1166134`, `NRestarts=0`; Native Messaging connected, PipeWire devices прежние. Значит обнаружены transport/timing аномалии и Chromium output-sync ошибки при close, но активного речевого замера после них всё ещё нет. **Конкретная первопричина и безопасное исправление не установлены; Bridge повторно не перезапускался.**

## Live-срез по запросу владельца в открытом сеансе (16:09 MSK)

Измерено без перезапуска Bridge и без записи сырого аудио. DIALOG был `mode=chat`, `focus_ready=1`. Chromium `Playback` stream PID `1171824` появился как sink-input `181420` → sink `8903 alice_station_speaker`: `float32le`, stereo, 48 kHz, `Corked=no`, `Mute=no`, volume 100%, `target.object=alice_station_speaker`; PipeWire сообщал `node.latency=512/48000` (≈10.7 ms). То есть маршрут/формат правильные, поток открыт и не заглушен.

В течение 15 секунд speaker monitor дал 739 блоков по 20 ms: RMS mean/max `0.0000024`, peak `0.0000305`, ни одного блока выше RMS `0.0001`. Это цифровая тишина на выходе Chromium→PipeWire monitor в данном активном окне — до входа Bridge. В том же окне mic source `alice_station_mic` был активен; RMS mean `0.0002235`, max `0.0003522`, ни одного блока выше RMS `0.001`. Это только уровень сигнала, не доказательство отсутствия/наличия разборчивой речи, поэтому микрофонный речевой тракт этим окном не проверен.

Bridge/UDP за эти 15 секунд: datagram bytes `+267,356`; receiver `received +756`, `played +756`; `late +756`, `concealed +756`; host queue drops/sequence gaps `+0/+0`, monitor gaps `+0`, host/receiver underruns `0`, resync/invalid/duplicate `0`. Следовательно, кадры продолжали передаваться и приниматься, но в этой выборке Chromium monitor не подавал ненулевой речевой PCM; транспорт не мог доставить речь, которой не было на его входе. Ранее за 30-секундный интервал speaker monitor имел ненулевые блоки, но тогда Chromium sink-input не наблюдался и источник этих блоков остался неизвестным — GPT-речью они не атрибутируются.

`late/concealed` росли ровно по одному на кадр и в предшествующих idle-замерах, поэтому их накопленные значения пока не доказывают, что jitter buffer отбросил именно TTS. При нулевом входном PCM этот срез локализует наблюдаемую тишину **выше Bridge, на содержимом Chromium output stream**, а не в маршрутизации PipeWire или UDP delivery. Это не объясняет, почему Chromium stream остаётся цифровой тишиной, и пока не устанавливает первопричину внутри WebRTC/Voice track или фактическую генерацию TTS. Физический PCM на ALSA/динамике станции отдельно не измерен: чтение по штатному маршруту SSH через namespace завершилось точной ошибкой `setting the network namespace "m4speech-ap" failed: Operation not permitted`. Счётчики receiver получены из Bridge status pipe; физическую слышимость не заявляю. Bridge не перезапускался.

## WebRTC/CDP readiness и сохранённый snapshot перед диагностическим restart (16:48 MSK)

Запрошенная проверка текущего Chromium показала, что к целевому экземпляру подключиться уже нельзя: Voice runtime помечен `phase=stopped`, `last_action=close` (16:11:51), `native_events_connected=false`; записанный browser PID `1166478` отсутствует в `/proc`. `browser.json` в runtime отсутствует. `DevToolsActivePort` в старом каталоге `/home/user/.local/state/alisa-voice/bridge/runtime/browser-profile/` содержит порт `37683`, но файл устарел, listener на этом порту отсутствует. Единственные слушатели CDP — `9222` и `18800`; их `--user-data-dir` указывает соответственно на отдельный Google Chrome debug profile и OpenClaw managed profile, поэтому они не являются целевым Alice Chromium и не использовались. В последнем известном profile Alice Chromium не было `DevToolsActivePort` и `--remote-debugging-*` флагов.

`chrome://webrtc-internals` и CDP не были включены во время ранее выполненных циклов. Поэтому по первому/второму/третьему прошлым сеансам **нет** исторических `RTCPeerConnection`, inbound audio `RTCStatsReport`, `totalAudioEnergy`, `jitterBufferDelay` или `concealedSamples`; восстановить эти значения задним числом невозможно. Последние имеющиеся данные — Voice action/capture-release history и Bridge/UDP counters, не WebRTC stats.

Перед любым диагностическим restart сохранено следующее последнее состояние: Bridge PID `1166134`, `state.json phase=stopping`, последнее обновление 16:21:41; пользовательский systemd manager остаётся active/linger, но обращение `systemctl --user show` возвращало `D-Bus endpoint disconnected`. Voice controller state — stopped; Agent mode idle, `focus_ready=0`, `recognition_active=0`, `output_active=0`. Накопительные Bridge counters на последней записи: mic overruns/dropped `10,526` / `3,378,240` bytes; playback queue overruns/sequence gaps `187/187`, playback monitor gaps `20`, max monitor gap `11,046.4 ms`; UDP `received=236,267`, `played=236,832`, `late=136,169`, `concealed=136,734`, underruns `0`, resync `0`, invalid/duplicate `0`.

В journal непосредственно перед последним обновлением state появились длительные паузы event loop/monitor: `event_loop_lag=8,967.5 ms` и `playback_monitor_gap=11,046.4 ms` в 16:21:46, после серии пауз от 127 до 2,375.8 ms. Это подтверждает host-side starvation/срыв deadline и объясняет рост queue/sequence gaps как отдельный фактор деградации, но не показывает WebRTC state и само по себе не доказывает первопричину Chromium silence.

Этот snapshot сохранён до включения любых дополнительных диагностик. Следующая WebRTC-сравнимая проверка требует запуска целевого браузера с временным loopback-only CDP и `chrome://webrtc-internals` до тестов; профиль/auth/UDP/аудиоустройства менять не требуется. После диагностического запуска надо естественно воспроизвести 1-й рабочий и последующие неисправные сеансы, сохраняя `RTCStatsReport` на open/close. Не смешивать с чужими CDP-профилями `9222/18800`.


## Повторная проверка WebRTC/CDP readiness (17:02 MSK)

Проверка выполнена read-only через Gateway. `systemctl --user --machine=user@.host show alisa-bridge.service` сообщает `ActiveState=active`, `SubState=running`, MainPID `1166134`, `NRestarts=0`; однако отдельного процесса `voice.py` и Chromium с Alice profile сейчас нет. `voice.json` содержит `phase=stopped`, PID `473624` (уже отсутствует), `native_events_connected=false`, Native Agent — `mode=idle`, `focus_ready=0`, `recognition_active=0`, `output_active=0`. Следовательно, сейчас нет активного `RTCPeerConnection`, inbound audio track или Chromium WebRTC stats для чтения; текущий WebRTC-запрос нельзя выполнить на несуществующем экземпляре.

Владелец CDP для Alice Chromium в исходнике — `Browser` в `browser_control.py`, который запускает Chromium с `--remote-debugging-pipe` (комментарий явно указывает, что TCP debugging port не открывается); этот pipe принадлежит контроллеру и недоступен после его завершения. Живые CDP endpoints `9222` и `18800` принадлежат другим профилям (`google-chrome-debug` и OpenClaw managed Chromium) и не использовались. Текущий runtime не имеет live `browser.json`; старый `DevToolsActivePort` остаётся устаревшим.

Последний журнал MainPID заканчивается 16:21:46 MSK и содержит `event_loop_lag_ms=8967.5`, `playback_monitor_gap_ms=11046.4`; после этой точки новые Bridge/WebRTC события в текущем срезе не доступны. Это наблюдение согласуется с уже сохранённой диагностикой host-side starvation, но **не доказывает** WebRTC packet loss/track mute и не позволяет сравнить первый/второй/третий сеанс. Исторических `RTCStatsReport` нет: `chrome://webrtc-internals` не собирался в прошлых сеансах, а CDP pipe уже закрыт.

На этом шаге не выполнялся restart, не открывался новый чат и не менялись профиль, авторизация, сеть, UDP, Chromium args или аудиоустройства. Для получения требуемого сравнения потребуется сначала восстановить Voice controller (Bridge unit сейчас числится active, но его обязательный helper отсутствует), подключить `chrome://webrtc-internals` в том же CDP pipe при живом Alice Chromium, затем снять snapshot и дельты во время естественных open → ответ → close циклов. При необходимости restart делать только как диагностический запуск после уже сохранённого pre-restart snapshot выше; restart сам по себе не будет считаться исправлением.


## Подготовка CDP/WebRTC-сравнения после сохранённого снимка (17:14–17:16 MSK)

Перед диагностическим запуском неисправный snapshot уже находился в commit `cd8b155`, а CDP readiness — в `dd56408`. Выполнен один контролируемый restart, потому что Bridge числился active, но обязательный `voice.py` helper был завершён; без него новый Alice WebRTC сеанс создать было невозможно. После restart: Bridge PID `1218292`, `NRestarts=0`; Voice PID `1218378`, Browser PID `1218387`, workspace `2`, Native Messaging и station events connected, Agent IDLE (`focus_ready=0`, `output_active=0`). Повторный запуск страницы через read-only `inspect` подтвердил origin `chatgpt.com`, `login=false`, видимую Voice control. Сам Voice вручную не запускался.

Штатный extension CDP channel ограничен `Runtime.evaluate`, `Page.navigate` на `chatgpt.com` и mouse input; `Target.createTarget` запрещён его allowlist, поэтому `chrome://webrtc-internals` не открывался и профиль/extension/флаги Chromium не менялись. Вместо отдельного debugging port включён временный, switch-guarded сбор через уже существующий CDP `Runtime.evaluate`: перед пользовательским open он оборачивает `RTCPeerConnection`/`AudioContext` конструкторы без изменения их аргументов или сигнализации, сохраняет состояние peer/receiver tracks, события, `getStats()` inbound audio metrics, media-element и AudioContext states. Sampler пишет JSONL только в private runtime state (`0600`), не сохраняет SDP, адреса, сообщения или PCM. Diagnostics switch: `/home/user/.local/state/alisa-voice/bridge/runtime/webrtc-diagnostics.enabled`; output: `/home/user/.local/state/alisa-voice/bridge/runtime/webrtc-diagnostics.jsonl`. Runtime исходники временно сохранены в private `.pre-webrtc-diagnostics.bak`; это instrumentation, не исправление.

Проверочный idle baseline через `voice.json`/`state.json` (примерно 17:16): новых Voice actions ещё нет; UDP received/played `2,299/2,508`, late/concealed `338/547`, resync/underruns `0/0`; host playback queue overruns/sequence gaps уже `188/208`, monitor gaps `53`, event-loop lag events `10`. Эти дельты появились без WebRTC-речевого теста и являются существенным host-side timing confounder; не считать их WebRTC packet loss и не сравнивать абсолютные значения с предыдущим процессом. Для сравнения нужны три последовательных естественных Voice open → короткий GPT spoken response → close цикла, с фиксацией номером цикла и сопоставлением inbound stats/track states с Bridge deltas.


## WebRTC capture после сообщения о пропаже звука на 3–4 цикле (17:20–17:27 MSK)

В private WebRTC JSONL записано 157 выборок, diagnostic cycle labels 1–5. Журнал контроллера показывает четыре успешных `open` (activation `2965.5`, `2180.4`, `2226.6`, `2158.6 ms`) и четыре `close` с `capture_released=true`; после них — два `close` с `ok=false`, последний `capture_released=false`, ожидание `7271.7 ms`, хотя `hangup_clicked=true`. Пятый recorder label не сопоставлен отдельному успешному `open`, поэтому ниже сравнение опирается на конкретные PC IDs и timestamps, а не только на этот label.

Два ранних измеренных inbound audio stream имели ненулевую энергию: PC `1` — `1691` packets, `208,293` bytes, `packetsLost=2`, `totalAudioEnergy=0.8241`, `totalSamplesReceived=1,622,400`, `concealedSamples=7,647`, `audioLevel=0.055`; PC `3` — `2466` packets, `301,172` bytes, `packetsLost=0`, `totalAudioEnergy=1.0285`, `totalSamplesReceived=2,364,480`, `concealedSamples=5,581`, `audioLevel=0.188`. Это подтверждает, что Chromium ранее получал inbound аудио с ненулевой энергией (не само по себе доказательство слышимости на физическом динамике).

На 4-м успешном open (около 17:24:49–17:24:59) PC `5` достиг `connectionState=connected`, ICE `connected`; аудиотрек был `enabled=true`, сначала `muted=true`, затем `muted=false`, `readyState=live`. При этом последний snapshot до close: `packetsReceived=426`, `bytesReceived=1278` (≈3 bytes/RTP packet), `packetsLost=0`, `totalSamplesReceived=403,680`, `totalAudioEnergy=0`, `audioLevel=0`, `concealedSamples=0`, jitter `0.001`. Во время active были работающие AudioContext на `48 kHz`; HTML media elements отсутствовали. После close PC перешёл в `closed`, аудиотрек — `ended`, все наблюдавшиеся контексты стали `closed`. То есть для этого цикла ресурсы действительно освободились; но inbound audio samples в зафиксированном интервале имели нулевую измеренную энергию без packet loss/concealment. По определению WebRTC Stats `totalAudioEnergy` вычисляется по энергии полученных аудиосэмплов, а `audioLevel=0` означает тишину ([W3C WebRTC Stats](https://www.w3.org/TR/webrtc-stats/)). Малый payload на пакет совместим с малобитовым silent/DTX режимом, но codecId не сохранялся, поэтому Opus DTX не считается доказанным. Непосредственная граница пропажи сигнала в этой выборке — **входящий WebRTC media до PipeWire**, а не UDP Bridge. Эти данные не различают, сформировал ли удалённый endpoint тишину или браузерный WebRTC декодировал её из принятого payload; их нельзя приравнивать к текстовому ответу без timestamp конкретной spoken-реплики.

После поздних неудачных close обнаружено отдельное нарушение teardown. На snapshot около 17:26:29 PC `7` всё ещё был `connected`/ICE `connected`, receiver audio track `enabled=false`, `muted=false`, `readyState=live`; inbound продолжал расти (`3666` packets, `10,998` bytes, `packetsLost=0`, `totalAudioEnergy=0`, `totalSamplesReceived=3,484,800`, `concealedSamples=1,200`, `audioLevel=0`). Созданный рядом PC `9` оставался в `new` без receivers. В то же время Voice controller/Native Agent показывали `IDLE`, `focus_ready=0`, `output_active=0`, но read-only page inspect всё ещё показывал «Завершить работу в голосовом режиме» и «Отключить микрофон»; Chromium source-output и sink-input оба были uncorked. `alice_station_speaker` route был правильный: float32 stereo 48 kHz, mute=no, volume=100%. Следовательно, контроллер и UI расходятся: последняя команда close не завершила call и не освободила браузерный capture, а connected RTP продолжал поступать в отключённый track.

Непосредственно после этого read-only PipeWire monitor `alice_station_speaker.monitor`, без сохранения PCM, дал за 5 s 154 блока: `RMS mean=0`, `peak=0`, ни одного блока `RMS>0.0001`. Bridge/receiver cumulative с момента последнего restart (не разбивка по циклам): `received/played=36,412/36,756`, `late/concealed=9,530/9,874`, `resync=0`, `underruns=0`, host queue overruns/sequence gaps `317/337`, monitor gaps `97`, event-loop lag events `40`. Эти host timing faults реальны, но не объясняют нулевую WebRTC `totalAudioEnergy` и нулевой PipeWire PCM как сетевую потерю в измеренном 4-м цикле.

**Вывод и границы исправления:** зафиксированная причина отсутствия PCM на локальном аудиотракте — inbound WebRTC аудио в беззвучном 4-м цикле имеет нулевой energy level при нулевых потерях/консилменте; поэтому изменение Bridge/UDP не восстановит отсутствующий ненулевой RTP audio. Отдельно доказан teardown defect на последующих close: Voice controller перешёл в IDLE, тогда как UI, mic capture и один PeerConnection остались живыми. Это объясняет, почему последующие open/close стали несогласованными, но не объясняет задним числом нулевую энергию PC `5`, чей track перед close был enabled/unmuted. В этом проходе код поведения не менялся, Bridge после diagnostic restart не перезапускался, а работающую пользовательскую Voice UI принудительно не закрывали. Дальнейший безопасный шаг — сохранить эти данные, затем отдельно исправлять/проверять teardown по явному UI confirmation; источник silent audio до/внутри WebRTC требует корреляции с конкретным ожидаемым GPT spoken response и codec stats, прежде чем менять локальный playback.


## Ограничение диагностической инъекции и cleanup (17:27 MSK)

WebRTC snapshots были собраны через CDP `Runtime.evaluate` с временной JS `Proxy`-обёрткой конструкторов `RTCPeerConnection` и `AudioContext`, поскольку штатный Native Messaging CDP allowlist не разрешает открывать отдельный `chrome://webrtc-internals` target или расширять CDP-команды без изменения extension. Обёртка не меняла ICE/SDP, аргументы создания, кодек или параметры аудиоустройств, но это всё же page instrumentation, а не полностью пассивное чтение. Поэтому `totalAudioEnergy=0` в цикле 4 — сильное наблюдение и согласуется с пользовательским симптомом, но не окончательное доказательство поведения неинструментированного Chromium. Для строгого подтверждения нужен пассивный `webrtc-internals` export или повторный сбор без page constructor wrappers, привязанный к известной spoken-реплике.

После снимка diagnostic switch удалён, исходные runtime-файлы `browser_native_control.py`/`voice.py` восстановлены из private pre-instrumentation copies, syntax check прошёл. Bridge/Voice не перезапускались. JS wrapper остаётся в текущем ChatGPT document до его естественной выгрузки/перезагрузки; страницу не перезагружали, чтобы не прерывать текущую активную UI-сессию. Private JSONL сохранён вне репозитория под правами `0600`; сырой PCM не сохранялся.


## Естественный open/close после отключения sampler (17:31 MSK)

После двух зафиксированных неудачных close контроллер зарегистрировал новый Native Agent `open` в 17:31:43 (`activation_ms=508.7`) и `close` в 17:31:56: `hangup_clicked=true`, `capture_released=true`, освобождение за `2397.8 ms`, без ошибки. Bridge PID остался `1218292`; после close Agent — IDLE, `focus_ready=0`. Значит teardown отказ был воспроизведён, но не постоянен; нового Bridge restart не было. Этот цикл прошёл после отключения WebRTC sampler, поэтому per-call RTCStats отсутствуют и он не может служить подтверждением восстановления звука.


## Baseline перед исправлением lifecycle close/open (2026-12-05, перед изменениями)

Снимок сохранён в private runtime directory `/home/user/.local/state/alisa-voice/bridge/runtime/pre-webrtc-lifecycle-2026-12-05` (mode `0700`): копии `voice.json`, `state.json`, `browser.json` и неизменённых `voice.py`/`browser_native_control.py` (`0600`). До изменений: Bridge PID `1218292`; Voice PID `1218378`; выделенный Chromium PID `1218387`, тот же профиль `/home/user/.local/state/alisa-voice-chromium/bridge/runtime/browser-profile`, workspace `2`, Native Messaging connected. Последний `close` завершился успешно: `hangup_clicked=true`, `capture_released=true` (418.7 ms); Agent — IDLE. Это baseline процесса до кода lifecycle fix.

Текущие накопительные receiver/host counters на этом baseline: UDP `received=115,608`, `played=115,960`, `late=88,724`, `concealed=89,076`, `resync=0`, `underruns=0`; host playback overruns/sequence gaps `325/345`, monitor gaps `101`, event-loop-lag events `43`. Сравнивать их далее можно только дельтами после этого snapshot. Эти counters не относятся к конкретному open/close циклу.

Существующие настройки и единственный постоянный Chromium master не менялись при снятии baseline. При rollout потребуется однократная загрузка новой версии Voice controller; fallback внутри close/open реализуется через reload только текущей ChatGPT вкладки и не вызывает закрытие Chromium-процесса. UDP, PipeWire graph, network, профиль/auth и voice activation thresholds остаются вне diff.

## WebRTC close/open lifecycle correction (5 December 2026)

### Причина и изменение

Подтверждённый дефект — не переход самого PeerConnection в failed, а неверное утверждение Bridge о завершении: `end_voice()` нажимал кнопку завершения один раз, ждал только исчезновения PipeWire microphone capture до 7 секунд, а caller в любом случае отправлял Native Agent `IDLE`. Зафиксированы два случая: Bridge/Native Agent уже были `IDLE`, а Voice UI и capture оставались активными. Следующий `open` создавал/активировал новый вызов поверх незавершённого старого lifecycle. Это конкретная причина гонки close/open; она могла оставлять WebRTC/Voice в противоречивом состоянии, но **сама по себе ещё не доказывает**, что именно она породила remote inbound RTP с нулевой энергией.

В локальном Bridge controller внесено:

- Перед `OPEN`: установка лёгкого page-local списка новых `RTCPeerConnection`, проверка предыдущего Voice UI/PC/microphone capture и запрет новой активации, если предыдущая сессия не подтверждённо очищена.
- `CLOSE`: штатный клик завершения Voice в ChatGPT → ожидание отсутствия Voice UI, незакрытых tracked PeerConnection и dedicated Chromium mic capture → ровно одна повторная попытка тем же UI действием.
- Если повтор не помог: `Page.navigate` только текущей ChatGPT вкладки на сохранённый URL внутри `https://chatgpt.com/`; Chromium master/profile и Native Messaging host не закрываются. После reload проверяются готовность документа и освобождение capture.
- Bridge отправляет `IDLE` и играет close cue **только** при совокупном подтверждении. При неуспехе сохраняет текущий DIALOG/focus, сообщает `voice_session_teardown_unconfirmed_focus_retained`, а `OPEN` блокируется до успешного cleanup.
- В `voice.json` сохраняются ограниченные lifecycle поля последнего close/open preflight: подтверждения UI/PC/capture, число retry и факт tab reload; без текста разговора, PCM или credentials.

Патч для переноса: `patches/alisa-voice/bridge-webrtc-session-lifecycle.patch`. Изменялись только `voice.py` и `browser_native_control.py`. UDP receiver/jitter buffer, PipeWire graph, сеть, профиль/авторизация, Chromium launch flags и постоянный Chromium lifecycle не менялись.

### Результаты и пределы проверки

До правки сохранён приватный baseline в `/home/user/.local/state/alisa-voice/bridge/runtime/pre-webrtc-lifecycle-2026-12-05` (0700; файлы 0600). Bridge PID `1218292`, Voice helper PID `1218378`, один Chromium master PID `1218387`, тот же выделенный профиль, workspace 2, Native Messaging connected; на момент снимка Voice был IDLE после успешного close (`capture_released=true`, 418.7 ms). До изменений cumulative host counters: UDP received/played `115608/115960`, late/concealed `88724/89076`, resync/underrun `0/0`, host queue overruns/sequence gaps `325/345`, monitor gaps `101`, event-loop-lag events `43`. Счётчики накопительные и не являются per-session WebRTC сравнением.

Runtime исходники прошли `python3 -m py_compile`. Page tracker регистрирует PeerConnection/receiver state и считывает агрегированные `inbound-rtp` поля раз в секунду (`packetsReceived`, `bytesReceived`, `packetsLost`, `totalAudioEnergy`, `totalSamplesReceived`, jitter/concealment, `audioLevel`); аудио и содержимое страниц не записывает. Последний ограниченный snapshot прикладывается к lifecycle status для связи с каждым close. Инструментация устанавливается в текущий документ перед первой Voice-сессией, поэтому сама по себе не восстанавливает исторические stats.

**Нулевую inbound WebRTC audio energy после lifecycle fix пока нельзя объявить исчезнувшей.** Предыдущий измеренный беззвучный сеанс имел `packetsReceived=426`, `bytesReceived=1278`, `packetsLost=0`, `totalAudioEnergy=0`, `audioLevel=0`, `concealedSamples=0`; это остаётся свидетельством тишины на WebRTC input при том сэмпле, но не отделяет молчание удалённого источника от локального decoder/render дефекта. Исторических `RTCStatsReport` по сеансам 1–3 нет. Для честной проверки нужны новые последовательные пользовательские Voice-сессии с ожидаемой голосовой репликой GPT; проверять отдельно надо RTP energy/sample deltas и lifecycle confirmation. Поэтому исправление устраняет доказанную ошибку teardown/IDLE, но аудиовосстановление помечается как **не подтверждено до контрольных spoken cycles**.

### Rollout и проверка чистого close после изменения (18:02 MSK)

Загружен runtime controller commit-а `375ad8c`; systemd unit `alisa-bridge.service` active, `NRestarts=0`, UDP transport по-прежнему `opus-64k-stereo`/40 ms. Voice helper и единственный managed Chromium поднялись на том же профиле `/home/user/.local/state/alisa-voice-chromium/bridge/runtime/browser-profile`; Native Messaging подключён. Launcher/config Chromium не менялись. Вкладка ChatGPT готова (`ready=complete`, `login=false`, сохранённый conversation совпадает).

В уже пустом Voice состоянии вызван штатный close: `confirmed=true`, `voice_ui_ended=true`, `webrtc_ended=true`, `capture_released=true`, `retry_count=0`, `tab_reloaded=false`, elapsed `134.7 ms`. На этом чистом close `peer_count=0`, поэтому `rtc_audio=[]` ожидаемо; это не является измерением звучащего ответа.

Для завершения проверки восстановления нулевой inbound audio energy нужен пользовательский цикл: открыть Voice обычной голосовой командой, запросить у GPT короткий ответ именно голосом, затем закрыть. На каждом close теперь сохраняется свежий inbound RTP stats snapshot; сравнить ненулевые `totalAudioEnergy`/`totalSamplesReceived` и рост `bytesReceived` с lifecycle полями. Пока такой пост-изменения spoken cycle не был выполнен, исчезновение тишины остаётся **не проверенным**, а не объявляется исправленным.
