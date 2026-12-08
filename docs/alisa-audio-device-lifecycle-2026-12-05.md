# Алиса 2.0 — дубликаты аудиоустройств и проверка Voice (2026-12-05)

## Причина дубликатов

Снимок `pactl` на Ubuntu24 до исправления показывал пять источников с описанием `Yandex_Station_Lite_2_Microphone`, пять виртуальных sink-ов `alice_station_speaker` и пять back-end sink-ов `alice_station_capture`: всего пять одинаковых троек из `module-null-sink`, `module-remap-source`, `module-null-sink`.

Причина — `load_modules()` в установленном Linux Bridge без проверки состояния при каждом старте безусловно вызывал три `pactl load-module`. При прошлых аварийных/прерванных завершениях группы оставались в PipeWire. Имена были одинаковыми, поэтому Pulse-клиенты разрешали их в первый экземпляр: активные потоки были привязаны к первой тройке (модули `536870913–536870915`), тогда как состояние Bridge указывало последнюю созданную (`536870925–536870927`). Это делало список устройств неоднозначным и могло расходиться с выбранным Chromium устройством.

## Исправление

В установленном `/home/user/.local/share/alisa-voice/engines/bridge/bridge.py`:

- добавлена инвентаризация только трёх управляемых Bridge-модулей;
- активный набор выбирается по реальным `source-outputs`/`sink-inputs` и `owner_module`; если активны несколько наборов или отдельный модуль, очистка безопасно прекращается;
- если активного набора нет, сохраняется старейший полный набор; выгружаются только неиспользуемые дубликаты;
- единственный набор виртуальных устройств сохраняется при штатной остановке Bridge, поэтому новый старт переиспользует те же Pulse-имена вместо создания новых экземпляров;
- глобальные default source/sink не менялись.

Portable diff: [bridge-audio-device-lifecycle.patch](../patches/alisa-voice/bridge-audio-device-lifecycle.patch). Runtime backup создан рядом с установленным файлом: `bridge.py.backup-20261205-audio-dedupe` (SHA-256 исходника `b5564c313c65b670db30edde8878c7c658b99418d9181524d4873c658342bb0e`).

## Проверка устройств и Bridge

После перезапуска Bridge сохранена первая, реально используемая тройка `536870913–536870915`; четыре неиспользуемых набора удалены. Проверка после старта: ровно один Pulse source `alice_station_mic`, один sink `alice_station_speaker` и три управляемых модуля; имена Pulse остаются `alice_station_mic` и `alice_station_speaker`. Bridge подтвердил `phase=running`, `process_alive=true`; `voice.py close` успешно вернул станцию в IDLE. Физический микрофон Ubuntu восстановлен в исходное состояние (`Mute: нет`).

В Bridge уже есть автоматическая адресная маршрутизация Chromium: `prepare_browser_audio()` находит media-потоки только выделенного Bridge-профиля и перемещает capture в `alice_station_mic`, playback — в `alice_station_speaker`. Теперь имена однозначны; глобальный default устройства Ubuntu не менялся. Сам профиль Chromium не сбрасывался и не редактировался.

## Голосовые команды

Установленный `native_agent.c` и конфигурация подтверждают точное распознавание на станции: «открой чат», «создай новый чат»/«создай чат», «открой предыдущий чат»/«верни предыдущий чат», «закрой чат»/«выйди из чата». `voice.py` отображает эти события на действия `open`, `new`, `previous`, `close`. Те же контракты присутствуют в исходном репозитории: [native_agent.c](https://github.com/rison1337/Alisa-ChatGPT-voice-assistant/blob/main/engines/native/station/native_agent.c), [state.py](https://github.com/rison1337/Alisa-ChatGPT-voice-assistant/blob/main/alisa_cli/state.py), [voice.py](https://github.com/rison1337/Alisa-ChatGPT-voice-assistant/blob/main/engines/bridge/voice.py). Native agent подключён к Bridge; счётчик команд в момент проверки был 0, поэтому реальные произнесённые фразы не выдавались за проверенные.

## Границы проверки Voice

При попытке открыть ChatGPT Voice контроллер завершился с `Voice mode did not start`. `voice.py inspect` сообщил origin `https://chatgpt.com`, `verification=false`, `quota=false`, `login=true`, Voice-кнопки не обнаружены. Следовательно, автоматическую маршрутизацию активной WebRTC-сессии и несколько циклов `open/close` в этой проверке подтвердить нельзя. Авторизация и профиль не менялись. Повторять открытие до восстановления существующей ChatGPT-сессии не следует.

Физический микрофон Ubuntu был временно заглушён на время неудачной попытки открытия Voice, затем сразу восстановлен. Так как ChatGPT Voice не перешёл в активное состояние, это проверило, что мы не подменяли физический микрофон, но не заменяет проверку Chromium capture без него.

## Не затрагивалось

Сеть, SSH, настройки Cudy, firmware/OTA станции и профиль Chromium не менялись. Runtime-код станции не модифицировался. Изменения в проекте сохранены только как документация и переносимый patch; commit/push не выполнялись.

## Уточнение профиля Chromium и селектора Voice

Первичная проверка страницы искала слова `log in/sign in/войти` во всём `body`; это ненадёжно для чата и заменено проверкой адреса auth-страницы, видимых полей входа и конкретных видимых control-элементов. Поиск Voice теперь учитывает видимый текст, `<button>`, ссылки и `[role=button]`; произвольный контейнер `[data-testid]` больше не считается кнопкой. При выборе вкладки контроллер предпочитает сохранённый диалог, а не первый попавшийся ChatGPT target.

В профиле, который Bridge открывал до уточнения, был действительно отдельный каталог `.../alisa-voice-chromium/bridge/runtime/browser-profile`. AnyDesk-процесс Chromium использовал `/home/user/.config/chromium` (путь подтверждён открытыми файловыми дескрипторами активного процесса); `chrome-live`/`google-chrome-debug` — ещё один, не тот же профиль. Runtime default Bridge изменён на `/home/user/.config/chromium`; явный `ALISA_BRIDGE_BROWSER_PROFILE` по-прежнему может переопределить путь. Сам профиль/файлы cookies не удалялись и не переносились.

Для освобождения lock AnyDesk Chromium был завершён штатным `SIGTERM`; затем Bridge открыл тот же каталог. После этого DOM-проверка конкретно этого профиля обнаружила видимый sign-in control, не нашла Voice-контролов и показала `conversation_matches_saved=true`. Поэтому открытие Voice и захват Chromium не состоялись. Причина — текущий профиль показывает sign-in UI (возможно, после перезапуска сессия требует входа; причина не доказана), а не отсутствие URL `/c/...`. Мы не вводили credentials и не сбрасывали auth/cookies.

Чтобы продолжить живую проверку, требуется вручную войти через AnyDesk в Chromium-профиль `/home/user/.config/chromium`, затем закрыть его окно, чтобы Bridge мог занять тот же каталог без конкурирующего процесса. После этого остаются проверить «Алиса, открой чат» и автоматическую маршрутизацию активной Voice-сессии. Физический микрофон Ubuntu сейчас unmuted; Bridge running; ровно один `alice_station_mic` и один `alice_station_speaker`.

Переносимый UI/profile patch: [bridge-active-profile-voice-controls.patch](../patches/alisa-voice/bridge-active-profile-voice-controls.patch).
