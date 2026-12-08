# Alisa Voice Native — переход на Яндекс Станции Мини 2

Статус на 2026-12-05: preflight пройден; Bridge и его автозапуск выключены; Native обновлён до проверенного официального пакета, но **не запускался**. Нативный вход ChatGPT отсутствует; окно штатной авторизации открыто и ждёт ручного входа. Приёмочные голосовые тесты не выполнялись. Автозапуск Native выключен.

## 1. Сохранение SSH Bridge и откат

До изменения runtime создана копия checkout и истории Git; все существовавшие пользовательские правки, включая изменённый `README.md` и untracked файлы, сохранены, не перезаписывались, не индексировались и не включались в этот отчёт.

- Workspace snapshot: `/home/user/.local/state/m4hack-alisa/backups/native-transition-20261205T201101Z/` — `git-history.bundle`, полный worktree tar (с untracked файлами, без вложенного `.git`), исходный Git status и HEAD. SHA-256 прошли; `git bundle verify` подтвердил полную историю.
- Снимок runtime на ubuntu24: `/home/user/.local/state/m4hack-alisa/backups/bridge-ssh-native-transition-20261205T201101Z/` (каталог `0700`, архивы `0600`, владелец `user`). Он содержит точный systemd-unit и состояние до/после перехода, дерево `/home/user/.local/state/alisa-voice`, весь Chromium Bridge-профиль `/home/user/.local/state/alisa-voice-chromium/bridge/runtime/browser-profile`, диагностику и исходники `/home/user/.local/share/alisa-voice/engines/bridge`. Все SHA-256 прошли; архив профиля — 945,720,645 байт, архив кода — 503,166 байт. Профиль скопирован после штатного завершения Chromium; cookie/session-значения не читались и в журнал не переносились.
- Предварительно исходный Bridge был `active` и `enabled`; Native Agent был `idle`. После снимка `alisa-bridge.service` штатно остановлен и отключён от автозапуска. Файл unit оставлен на месте.
- Существовавший Native config `/home/user/.local/state/alisa-voice/native/config.json` сохранён и использован; до обновления `installed=true`, `autostart=false`. Настройки/VPN-поля не выводились; VPN выключен. На станции уже были компоненты Native, но saved ChatGPT login отсутствовал.

Быстрый ручной откат к рабочему Bridge выполняется **только после проверки, что Native остановлен**:

```bash
ip netns exec m4speech-ap runuser -u user -- env \
  ALISA_HOME=/home/user/.local/state/alisa-voice \
  python3 /home/user/.local/share/m4hack-alisa-native/releases/v0.3.12/alisa-voice-linux/alisa.py native stop
sudo -u user env XDG_RUNTIME_DIR=/run/user/1000 systemctl --user enable --now alisa-bridge.service
```

Для обратного переключения порядок строго такой: `systemctl --user disable --now alisa-bridge.service`, затем `ip netns exec m4speech-ap runuser -u user -- env ALISA_HOME=/home/user/.local/state/alisa-voice python3 <release>/alisa-voice-linux/alisa.py native start`. Не запускать второй режим, пока первый не остановлен и не подтверждён как stopped.

## 2. Upstream и совместимость Mini 2

- Последний стабильный релиз на момент проверки — [Alisa Voice v0.3.12](https://github.com/rison1337/Alisa-ChatGPT-voice-assistant/releases/tag/v0.3.12), опубликован 2026-12-03. Официальный Linux asset `alisa-voice-linux.tar.gz` (61,821,211 байт) сверён с GitHub digest **до распаковки**: `7a4994edbfcd8de00831b00bc1cae99dea8b70765d87d0bdc7cfb13fcc90456f`. Проверенный пакет сохранён отдельно от Bridge в `/home/user/.local/share/m4hack-alisa-native/releases/v0.3.12/`.
- Upstream заявляет Native для Mini 2; сводка автора и известная проверенная firmware-пара приведены в [docs/mini2.md](https://github.com/rison1337/Alisa-ChatGPT-voice-assistant/blob/main/docs/mini2.md). Документация проекта описывает [нативный ChatGPT Voice](https://hackalice.me/recipes/llm/).
- Текущая станция: `yandex,station-mini2`, firmware `0.377.1.17.4889504775.20261125.307`, aarch64. `native doctor` v0.3.12 и `native install --dry-run` оба прошли обязательные проверки: SSH/root, модель, читаемость `maind`/VQE, архитектура, необходимые программы и место.
- Важное различие: firmware **не совпадает** с парой, на которой автор проверял Mini 2. Doctor вернул `firmware_abi_supported=false`, `firmware_status=unverified` и явное предупреждение о негарантированном звуке, микрофоне и командах. SHA-256 текущих файлов в doctor: `maind=b203a471a50dd52994cbb52a098d28686d4b3202747d56b7cdfc005791f66be6`, VQE `930b85e6351f59b2db995a79d6dc54e0475db93cf3ba784f84463426ed2af954`. Upstream v0.3.12 разрешает распознанную модель с неизвестной парой после предупреждения, но это не сертифицирует текущую прошивку. Обновление firmware/OTA не выполнялось.
- Станция имеет Amlogic SoC, 4 CPU на ARMv8 (CPU part `0xd03`; отнесение к Cortex-A53 — вывод по идентификатору, не отдельное бенчмарк-измерение), RAM 243,996 KiB, из них было доступно около 130 MiB. В `/data` было свободно ~70 MiB при dry-run; требовалось 8,392,704 байт с 8 MiB резервом. Host dependencies отсутствовали (`host_missing=[]`), station dependencies отсутствовали (`station_missing=[]`). CPU-нагрузочный тест не проводился.
- Read-only проверка egress станции из её текущей AP namespace получила ответ внешнего IP-сервиса. Сеть и правила маршрутизации не изменялись. SSH-ключи, firmware, OTA и сетевые настройки не менялись.

## 3. Native install и конфликт режимов

- Перед обновлением Native status показывал `stopped`, Native autostart — `false`; в установленном payload совпадали 34/35 файлов. После проверки снимков Bridge был остановлен и disabled до записи Native. Повторный dry-run на существующей конфигурации подтвердил 35 проверяемых файлов, достаточный запас на `/data`, `computer_free_bytes` более 9 GiB и отсутствие обязательных dependency.
- Официальный `native install --yes --no-start` выполнил обновление: **1 файл обновлён, 34 не менялись**. Вход и настройки клиентом сохранены; выход `started=false`. Изменения касались Native payload под `/data/opt/alisa-standalone` и `/data/opt/alisa-cli`; Native profile не запускался. Firmware, `/etc/init.d` boot entry, SSH и Bridge unit не заменялись. Native autostart остался `false`.
- После установки проверено: Native `phase=stopped`, `agent_connected=false`, Native autostart `enabled=false`; `alisa-bridge.service` `inactive` и `disabled`. Одновременной работы Bridge и Native нет. Клиент Native не стартовал и системный автозапуск не включался.
- Native login отсутствовал на станции (`login_saved=false`, `web-session.json` не было). Bridge Chrome profile сохранён целиком; его сессия не переносилась вручную. Запущен штатный `native login` в отдельном профиле Chromium `.../alisa-voice/native/browser-profile` на активном Ubuntu X display. Профиль имеет mode `0700`. Вход ещё не завершён, токены/cookies не помещаются в диагностику.

## 4. Диагностика и приёмка — pending

Исходник и документация v0.3.12 показывают, что `alisa native status capture` даёт `open_source`, phase, audio focus и счётчики захвата (`microphone_bound`, frames/nonzero/read errors/muted), без аудиосэмплов. `last_call` дополнительно сохраняет ICE/PeerConnection/data-channel state, известное состояние сервера, `milestones_ms` (в т. ч. первый кадр/отправку/`goodbye`), `uplink_rejected` и транспортные счётчики. В этих полях нет SDP, ICE-кандидатов, текста переписки, cookies и chat ID. Это полезная диагностика, но upstream не выдаёт отдельный уникальный Voice session ID, WebRTC jitter/packet-loss/energy и PCM RMS, CPU/RAM-ряд, либо отдельные timestamps фактического старта/окончания звукового close cue. `native verify` может показать NetEq и ALSA underruns, но это краткий сценарий проверки, не непрерывный трейс.

Подготовлен host-side allowlist collector [`scripts/alisa_native_telemetry.py`](../scripts/alisa_native_telemetry.py): генерирует UUID на наблюдаемый переход IDLE→CONNECTING/ACTIVE, пишет UTC и monotonic timestamps, только разрешённые enum/numeric counters из `status` и CPU/RAM станции из `/proc` каждые 2 секунды. JSONL ограничен ротацией, каталог `0700`, файл `0600`; collector не читает и не сохраняет аудио, текст, cookies, токены, SDP или ICE addresses. `tests/test_native_telemetry.py` проверяет sanitization, lifecycle ID и CPU delta; syntax check и три теста прошли. Сборщик пока только подготовлен локально: не скопирован на Ubuntu и не запущен, пока не завершён ручной login. Отдельно недоступны из upstream метрики WebRTC jitter/packet-loss/energy, PCM RMS и фактическая акустическая задержка close cue; `goodbye` milestone не подменяет акустическую метку. `native verify` может показать NetEq и ALSA underruns в кратком сценарии, но это не непрерывный трейс.

Пока не выполнены: 10 OPEN/CLOSE циклов, быстрый повторный OPEN, длительный разговор, перебивание, возврат к штатной Алисе, работа с полностью остановленными Bridge/Chromium. Native автозапуск остаётся выключенным до успешной приёмки. Непроверенная firmware-пара — ограничение результатов даже после успешного live-run.

## Текущее состояние и следующий шаг

Открыто отдельное окно ChatGPT-входа на Ubuntu24 `DISPLAY=:0`; штатный watcher автоматически импортирует вход и проверит сессию на колонке. Требуется завершить авторизацию владельцу в этом окне. После успешного сохранения collector следует скопировать на Ubuntu, выполнить `--once` и просмотреть только схему/allowlist (не значения секретов), затем включить непрерывный сбор и провести Native smoke/приёмочную матрицу. Не запускать Bridge параллельно. Если окно недоступно, остановить login-процесс и восстановить Bridge командами раздела 1, не меняя профиль/сеть.

Изменения локальны: коммит и push не выполнялись. Исходный кастомный Bridge не заменялся upstream-файлами.
