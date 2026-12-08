# Аудиотрек ChatGPT Voice: lifecycle и потери (2026-12-05)

## Границы и состояние до перезапуска

Канонический проект — `/home/user/Projects/m4hack-alisa` (`main`). Host runtime Bridge находится отдельно на Ubuntu24; репозиторий хранит документацию и переносимый patch. На момент снимка Bridge был `running` (PID 915351); до этого снимка его не перезапускали. Снимок `state.json` обновлён 2026-12-05 02:04:23 UTC, после последнего голосового `close`.

Профиль конфигурации оставался выделенным `~/.local/state/alisa-voice-chromium/bridge/runtime/browser-profile`; авторизация, cookies, сеть, SSH и настройки устройств не менялись.

## Подтверждённый снимок

- Voice controller: `successful_actions=13`, `voice_commands=12`, последний `last_recognized_action=close`, `command_source=native-station`; `auto_closed_calls=1`. На момент чтения сессия была закрыта.
- После `close` Chromium-процесса выделенного профиля, source-output и sink-input не было. Поэтому дубликатов активных Chromium-аудиопотоков не обнаружено; отсутствие потоков согласуется с закрытым Voice и не доказывает маршрут во время открытого разговора.
- PipeWire содержал ровно три модуля Bridge: `536870913` capture backend, `536870914` `alice_station_mic`, `536870915` `alice_station_speaker`. Имена и IDs стабильны. На Ubuntu наблюдался один Bridge UDP sender; на станции — по одному receiver/playback process и Native Agent. Старых Voice `pacat`/SSH задач после `close` не найдено. Отдельные давно работающие TCP `socat`-прокси не относятся к аудиотракту; их не останавливали.
- Native Agent был подключён и находился в `idle`; `focus_ready=0`, `focus_recovering=0`, `audio_focus_error` отсутствовал. Это согласуется с возвратом в IDLE, а не с залипшим DIALOG focus. `focus_releases=0` не равен утечке: счётчик растёт при явном stop ещё принадлежащей агенту activity; нормальное completion-событие очищает владение до `focus_yield`. После закрытия текущая activity не была ready.
- Буфер Bridge: до шести 20-мс кадров (120 мс), stale deadline — 60 мс; jitter receiver — 40 мс. Снимок содержал `playback_queue_ms=0`, `playback_dropped_bytes=168960` (44 кадра по 3840 байт суммарно), `playback_underruns=0`; UDP receiver: `received=36404`, `played=36449`, `late=14705`, `concealed=14750`, `redundant=0`, `duplicate=0`, `invalid=0`, `resync=0`.
- Максимальный `event_loop_lag_ms=1135.2`, `playback_monitor_gap_ms=1155.2`; микрофонные dropped bytes — 99520. Эти счётчики накопительные за жизнь Bridge, не разбиты по каждому Voice-циклу. Receiver counters подтверждают серьёзные временные пропуски, но без исходника receiver их нельзя трактовать как точный процент сетевых потерь.
- В отдельном read-only срезе было `loadavg=4.96`, Bridge работал с nice `5`, CPU PSI `some avg10=7.99%`; один посторонний Python-процесс занимал около одного ядра, также были нагружены несколько браузерных процессов. Никакой посторонний процесс не останавливался. Это вероятный фактор задержек, но единственный источник event-loop stalls не установлен.

## Причины и исправления

### Маршрут playback-потока при повторном открытии

Подтверждён пробел в lifecycle-коде: `prepare_browser_audio()` раньше возвращался сразу, если ещё не создан Chromium source-output. Sink-input обрабатывался только после этой проверки и только при открытии; фоновый `native_voice_mode()` далее следил лишь за микрофонным capture. WebRTC capture и playback stream могут появляться не одновременно, поэтому поздний sink-input после reopen мог остаться на default/старом sink. В сохранённом снимке активного Chromium-потока уже не было — фактический неверный sink в момент сбоя не наблюдался, но кодовая гонка подтверждена.

Исправление: capture и playback теперь перечисляются независимо; Bridge повторно применяет маршруты каждые 0.5 с только к потокам выделенного Bridge-профиля. Это не меняет global default и не создаёт/удаляет Pulse-модули. Ошибка мониторинга записывается в runtime state и не должна останавливать транспорт.

### Буферы, UDP и временные провалы

Накопленные `late`/`concealed`, host drops и совпадающие задержки event loop и monitor подтверждают проблему своевременной подачи кадров. Ограниченная очередь Bridge и receiver jitter buffer не смогли скрыть длинные задержки. Высокая системная нагрузка и nice `5` вероятно усиливали её; конкретный единственный виновный процесс не доказан, поэтому сеть, UDP-путь и посторонние процессы не менялись.

Для следующего цикла добавлены раздельные счётчики `playback_queue_overruns`, `playback_stale_drops`, `playback_socket_blocked_drops`, `playback_sender_sequence_gaps`, `playback_queue_ms_max`, `event_loop_lag_events`, `playback_monitor_gap_events`, а также microphone queue-overrun/stale counters. Это позволит отличить host backlog от socket drops и receiver late/conceal при пяти циклах и soak-тесте. Текущие накопленные UDP-счётчики сохранены выше до перезапуска.

### Остановка/повторный запуск и DIALOG

После закрытия Voice отдельные Chromium media streams исчезли; один транспортный набор Bridge остался намеренно, чтобы повторное открытие не создавало новые устройства или SSH/UDP workers. Станционный receiver находился в единственном экземпляре; stale Voice-задач не обнаружено. При штатном stop Bridge закрывает browser, завершает процессы/задачи, закрывает UDP socket и Opus encoder, оставляя стабильный набор трёх Pulse-модулей.

Проверенные focus fields соответствовали IDLE; ошибок acquire/release не было. Исправление маршрутизации не меняет команду/порог голосовой активации и не меняет focus protocol.

## Runtime patch и границы

Переносимое исправление: [bridge-audio-track-lifecycle.patch](../patches/alisa-voice/bridge-audio-track-lifecycle.patch). Runtime backup files созданы рядом с установленными исходниками перед правками. Bridge требуется штатно перезапустить для загрузки обновлённого route watcher и новых счётчиков; профиль, авторизация, cookies, аудиомодули, сеть и SSH при этом остаются прежними.

Пять последовательных голосовых `open/close` и минимум 15 минут разговора ещё не выполнены в рамках этой записи. Их критерии: на каждом открытии ровно один выделенный Chromium stream на `alice_station_mic` и `alice_station_speaker`, после закрытия — ноль; новые queue-overrun/stale/socket counters и UDP late/conceal не должны быстро расти; DIALOG возвращается в IDLE без auto-close и заиканий.

## Свежий снимок перед изменением lifecycle Chromium (2026-12-05 05:42:36 MSK)

До изменений зафиксирован второй runtime-снимок после пользовательских голосовых проверок. Bridge оставался `running` (PID 931333), выделенный профиль — `~/.local/state/alisa-voice-chromium/bridge/runtime/browser-profile`; `voice_commands=9`, последний action `close`, Native Agent `idle`, `focus_ready=0`, `focus_recovering=0`. Chromium-процесса в этот момент не было.

Pulse-состояние сверено по properties потоков, а не только по общему числу: Chromium sink-input отсутствовал; единственный source-output, создаваемый модулем `536870914` на `alice_station_mic`, является внутренним потоком модуля remap-source, не Chromium. Два source-output на `alice_station_speaker.monitor` принадлежат Bridge `StationSpeaker` и `AliceSpeakingIndicator`. Дополнительных Chromium потоков/дублей после `close` не обнаружено. Эта проверка отражает только закрытое состояние и не устанавливает, как должен звучать активный разговор.

Счётчики Bridge с момента старта процесса (накопительные, около 16 минут): UDP `received=48209`, `played=48214`, `late=27683`, `concealed=27688`, `underruns=0`; host playback `queue_overruns=3`, `stale_drops=0`, `socket_blocked_drops=0`, `sender_sequence_gaps=3`, `queue_ms_max=120`; event-loop lag max `182.2 ms` (2 события), playback-monitor gap max `197.6 ms` (3 события); microphone `queue_overruns=204`, `stale_drops=0`, `queue_ms_max=60`. Эти значения показывают, что аудиопотери остаются отдельным незакрытым вопросом; постоянный запуск Chromium сам по себе не считается исправлением.

Это read-only baseline до подготовки systemd user unit и изменения browser lifecycle. Сеть, SSH, станция, VQE/UDP/Native Focus, устройства, профиль и авторизация в ходе снимка не менялись.

## Снимок непосредственно перед переходом на systemd (2026-12-05 06:07:25 MSK)

Bridge оставался running (PID 931333), Voice/Native Agent — IDLE после последнего `close` (9 команд суммарно), модули прежние `536870913–536870915`, режимы `VQE` и `UDP`. Chromium с выделенным профилем отсутствовал; Chromium sink-input отсутствовал; активной голосовой сессии не было. Это позволяет выполнить плановый restart без обрыва разговора.

Счётчики накопились примерно за 41 минуту работы: UDP `received=120801`, `played=120805`, `late=77963`, `concealed=77967`, underrun `0`; Bridge queue overrun `3`, stale/socket-blocked drops `0`, sender sequence gaps `3`, queue max `120 ms`; event-loop lag max `182.2 ms`/3 события, monitor gap max `197.6 ms`/4 события; microphone queue overruns `904`, stale drops `0`. Рост late/concealed и microphone overrun подтверждает, что аудиопроблема остаётся открытой; эти cumulative значения сохранены до stop/start. Причину по одному счётчику/срезу не приписываю сети или Chromium.
