# Постоянный Chromium и lifecycle Alisa Bridge (2026-12-05)

## Границы и сохранённая аудиодиагностика

Перед изменениями сохранён read-only снимок работающего Bridge и аудиотракта в [отчёте аудиотрека](alisa-audio-track-lifecycle-2026-12-05.md), раздел «Свежий снимок перед изменением lifecycle Chromium». На момент снимка Voice находился в IDLE после команды `close`, без активного Chromium sink-input; захватный virtual source-output принадлежал remap-модулю, а два speaker-monitor потока — Bridge/indicator. Сохранены накопительные UDP late/concealed, queue/sequence drops, underrun, event-loop и microphone counters.

Потери аудиокадров остаются отдельным незакрытым вопросом. Постоянная работа Chromium **не считается доказанным исправлением** заиканий: после изменений те же queue, sequence, late/concealed и monitor counters необходимо сравнить отдельно.

Профиль, cookies, история, сеть, SSH, firmware/OTA и устройство станции не очищались и не перенастраивались. Работающий аудио-режим — VQE + Native Focus + UDP — сохраняется.

## Подтверждённая причина прежнего lifecycle

- `voice.py` создавал/активировал Chromium только для `open`; `close` вызывал полный `browser.close()`.
- Полное закрытие завершало Chromium вместе с extension Native Messaging каналом; при следующем разговоре создавался новый процесс и новый Native Messaging handshake.
- В пользовательском systemd unit manager не было постоянного `alisa-bridge.service`; текущий Bridge был поднят через временную root/runuser обёртку и не имел штатного автозапуска/Restart policy на графическую сессию.
- Сохранённый рабочий профиль — `/home/user/.local/state/alisa-voice-chromium/bridge/runtime/browser-profile`. До изменения проверена только регистрация extension/Native Messaging host и допустимый origin; авторизация подтверждается исключительно по активной странице после старта, не по cookies/Preferences.

## Изменения

Переносимый runtime diff: [bridge-persistent-chromium-workspace.patch](../patches/alisa-voice/bridge-persistent-chromium-workspace.patch). Шаблон user unit: [alisa-bridge.service](../systemd/alisa-bridge.service).

- Chromium стартует один раз вместе с Bridge, использует исключительно выделенный профиль выше и остаётся запущенным между голосовыми сессиями. Путь этого профиля также стал runtime default.
- При запуске Chromium перемещается на свободную GNOME virtual workspace; текущая workspace не переключается. Если свободной нет, код просит оконный менеджер создать одну workspace. X11 helper использует системную `libX11`, без установки пакетов.
- Native Messaging остаётся установленным extension-host соединением между разговорами. Контроллер различает собственный persistent Chromium и посторонний процесс, использующий тот же профиль; посторонний экземпляр не завершается.
- Команда `open` повторно использует существующую страницу и активирует Voice. `close` нажимает штатное завершение Voice, возвращает Native Agent в IDLE и записывает факт/время освобождения capture; процесс Chromium и Native Messaging не завершаются.
- В Bridge status добавлены PID, Native Messaging connection, workspace и счётчик восстановлений; supervisor восстанавливает Chromium после падения/потери канала. systemd user unit запускается и останавливается вместе с `graphical-session.target`, перезапускает упавший Bridge и сохраняет старые VQE/UDP/Native Focus/SSH параметры.
- Добавлен тайминг от события команды Native Agent до фактически активного/маршрутизированного capture. Это не включает время произнесения wake word до распознавания станцией.

## Runtime-проверка после исправления workspace/recovery

- `alisa-bridge.service` включён через `graphical-session.target` и active; текущий MainPID 963352, `NRestarts=0`. Стандартный station prep завершился; Bridge/Native Agent остаются в штатной конфигурации `VQE + UDP + native focus`, аудиомодули не меняли IDs `[536870913,536870914,536870915]`.
- После повторного запуска EWMH подтвердил primary desktop `0`, Chromium — desktop `2`, число настроенных desktop `4`. Browser `965207` использует ровно `/home/user/.local/state/alisa-voice-chromium/bridge/runtime/browser-profile`; executable `/usr/lib/chromium/chromium`, без `--headless`. В списке 12 процессов Chromium для **одного** профиля: один browser master и его 11 штатных renderer/GPU/utility/zygote children, параллельного browser master нет.
- Native Messaging handshake/allowed origin/bidirectional channel валидны; controller сообщает `browser_native_connected=true`, workspace `2`. После теста завершения только master PID 963539 supervisor поднял PID 965207 на том же профиле и workspace; Bridge PID и DIALOG IDLE сохранились. `browser_starts=1`, `browser_recoveries=1`.
- Страница проверена в реально открытой вкладке, без чтения cookies/Preferences и без клика по Voice: `pageOrigin=https://chatgpt.com`, `login=false`, `verification=false`, `voiceButton=true` (видимая «Начать голосовой разговор»), `conversation_matches_saved=true`.
- В Pulse ровно один `alice_station_mic`, один `alice_station_speaker`, всего три Bridge модуля; в idle нет Chromium audio source-output/sink-input. Это проверяет отсутствие дубликатов, но не маршрутизацию активной Voice-сессии.
- Ранний post-restart audio sample: UDP `received=6081`, `played=6079`, `late=3`, `concealed=3`; host playback queue overruns/sequence gaps `0`, max event-loop lag `73.6 ms`; microphone queue overruns `27`. Это короткий sample, не доказательство устойчивого звука. Пятнадцатиминутный разговор и физический speaker output ещё не проверены.

Пять произнесённых open/close циклов пока не выполнены. Controller сохраняет последние 20 Native Agent command-events и завершённых действий, включая `activation_ms` (command-event → routed active capture) и `capture_released`/close latency. После пользовательского теста эти записи позволят подтвердить циклы без подмены их ручным Voice launch. До-изменений activation latency исторически не сохранялся; baseline остаётся недоступным, если не получен отдельный пользовательский pre-change замер.

## Промежуточный startup finding

Первый systemd запуск подтвердил Extension/Native Messaging handshake, но показал, что Chromium сам активировал workspace `2` до того, как post-launch mover перенёс окно. Это было заметно по EWMH: current desktop сменился с `0` на `2`, а при первом проходе окно оказалось на workspace `3`. Текущую сессию восстановил на workspace `0`, браузер перемещён на отдельную свободную workspace `2`; GNOME count вернулся к четырём настроенным столам. Runtime helper исправлен: исходная workspace снимается до spawn, окно перемещается на свободный desk, а возврат выполняется только если активным всё ещё является именно Chromium. Повторный запуск подтвердил: primary desktop `0` не изменился, Chromium workspace `2`; ручное переключение пользователя helper не отменяет.

Не выполнять commit/push без отдельного разрешения публикации.
