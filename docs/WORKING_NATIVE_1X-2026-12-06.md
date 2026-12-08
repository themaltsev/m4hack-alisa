# WORKING_NATIVE_1X — контрольная точка и пассивный монитор

Дата фиксации: 2026-12-06 (Europe/Moscow). Контрольная точка создана по запросу владельца. Снимок хранит только состояния, счётчики, сведения о процессах/компонентах и метрики; аудио и распознанный текст не записываются.

## Важная оговорка о рабочем состоянии

Имя `WORKING_NATIVE_1X` сохранено как запрошенная метка. Последний корректно разобранный снимок (15:05:05 UTC) показывает Native process живым, но диалог уже в `idle`, `focus_ready=0`, `native_state=0`. Поэтому именно на момент baseline рабочий активный разговор не подтверждён. Более ранний мониторный baseline (15:00:57 UTC) был `active`, focus=1, ICE completed, Peer connected, DataChannel open, mic socket bound, server `listening`, но assistant text и audible blocks ещё не наблюдались. В 15:02:42 UTC зафиксирован переход `active/focus=1 → idle/focus=0`. В первой версии сбора AUX-парсер был ошибочен; её лог сохранён отдельно и не используется как достоверное измерение AUX.

## Снимок компонентов и состояния

Подробный машиночитаемый снимок (права 0600):

`~/.local/state/alisa-voice/native/checkpoints/WORKING_NATIVE_1X.json`

Станция: firmware `0.377.1.17.4889504775.20261125.307`; пакет Native `0.3.12`; runtime gain env не задан, launcher default — 1×. SHA-256 компонентов перечислены в JSON-снимке.

В свежем baseline:

- Native PID 26421 существует; Quasar launcher PID 26166; штатные `maind` PID 26168/26169/26840/27090.
- Native phase `idle`, source `voice_command`, `agent_connected=true`, calls=4; focus=0, native state=0, mode=idle, recognition starts=5, commands=7.
- ALSA `AUX Headphone=on`; `AUX DAC=197 [77%] [3.00dB]`.
- Маршрут из текущих конфигурационных файлов: `alice_native_tts → ALSA default`; настройки не менялись.
- Gain не менялся. AUX физически не переключался и состояние физического кабеля программно не установлено.
- В idle API не предоставляет текущие mic/VQE/Opus/ICE/DataChannel/server/audible counters; это отсутствие показаний, а не нулевые значения.
- Контрольная точка содержит process PID/state/start ticks/RSS/CPU counters и allowlisted env, но не значения секретов.

## Пассивный монитор

Локальный сборщик: `scripts/native_working_monitor.py`. Работает как foreground-процесс текущего shell session, интервал закреплён на 5 секунд. Не запускает/останавливает/перезапускает процессы станции и не меняет конфигурацию. Опрос идёт read-only через уже используемый SSH hop.

Журнал (права 0600):

`~/.local/state/alisa-voice/native/monitoring/WORKING_NATIVE_1X.jsonl`

Каждая запись имеет UTC и monotonic timestamps на стороне хоста и удалённой станции, сравнение состояния, PID/process state, CPU/RSS, mixer/route/socket, mic frame counters/deltas, server event deltas, audible blocks, ICE/DataChannel/NetEq и VQE/Opus метрики, когда их отдаёт status API. Строки ограничены allowlist; сырые JSON статуса, разговор, аудиобуферы, транскрипты, адреса ICE и токены не сохраняются.

Интервальный RMS VQE рассчитывается по дельтам cumulative `samples` и `rms² × samples`; если агрегат сброшен, sample count не вырос или API не отдаёт метрики, интервал отмечается недоступным. Экспортируемый `peak` — накопительный high-water mark: точный максимум интервала доступен только если high-water вырос; иначе peak интервала честно помечается недоступным. CPU — доля одного ядра по дельте process ticks с фактическим `CLK_TCK`; RSS — снимок `/proc` в KiB.

Монитор обнаруживает изменение агрегированного состояния между опросами и записывает предыдущее/новое состояние с monotonic timestamp. Событие внутри пятисекундного окна локализуется только до границ соседних опросов; краткие переходы, полностью укладывающиеся между ними, могут быть не видны. При смене Native PID набор PID изменится, что будет отражено в записи состояния.

Первая запись нового мониторного журнала: 2026-12-06 около 15:07:15 UTC, `idle/focus=0`. Следующие записи в 15:07:20 и 15:07:25 UTC также `idle/focus=0`; счётчики audio в API отсутствуют. AUX-парсер в свежем журнале использует поле Mono mixer value, не имя control.

Предыдущий журнал с ошибочным AUX-парсером сохранён как:

`~/.local/state/alisa-voice/native/monitoring/WORKING_NATIVE_1X-pre-parser-fix.jsonl`

Он нужен лишь для истории перехода и не является источником измерения AUX.

## Граница изменений

Станция, Native, maind, Quasar, gain, AUX, сеть и прошивка не менялись. Перезапусков и live-тестов не проводилось. Новые локальные артефакты этой задачи — мониторный скрипт, этот документ и частные snapshot/log-файлы вне checkout; ранее существовавшие пользовательские изменения и артефакты не включались в них.
