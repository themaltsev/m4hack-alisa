# Alisa Voice 0.3.11: готовность Мини 2 к нативной установке

Дата проверки: 2026-12-03. Проверялась Яндекс Станция Мини 2 (YNDX-00020) с действующей прошивкой .377. Все операции на станции были read-only; SSH, ADB, системные файлы и конфигурация не изменялись. Перезагрузки не было.

## Краткий вывод

**Экспериментальный dry-run готов, но запуск на станции пока не рекомендую.** Native doctor и `native install --dry-run` теперь проходят через существующий Google Chrome с временным `PATH`-alias; планируется 35 файлов (~6,8 MB), место достаточно. `firmware_status` остаётся `unverified`: хеши `maind`/VQE не совпадают с проверенной Mini 2 .369. ALSA-конфигурация и живой многоканальный capture на .377 структурно совпадают с описанием .369, однако ABI VQE и аппаратное поведение mute на .377 не доказаны. Issues #27/#28 показывают отдельный дефект фразовой активации в 0.3.11; подтверждённого исправления нет.

Ничего не установлено. Проверка не доказывает, что .377 несовместима; она доказывает, что эта сборка не верифицирована проектом и основной сценарий голосовой активации имеет известный нерешённый риск.

## Сеть и доступ

- Станция получила DHCP `10.77.0.97` и была ассоциирована с изолированной точкой доступа `m4speech-ap`; на момент проверки RSSI около −35 dBm.
- TCP/2222 доступен внутри namespace. RSA-ключом, уже настроенным на Ubuntu, выполнен SSH-вход root; проверено `uid=0`. Fingerprint ED25519 host key, прочитанный через ADB, совпал с ключом SSH-сервера. Сначала успешная проверка не получилась из host namespace, поскольку он не имеет маршрута в сегмент AP; это не отказ SSH на станции.
- ADB fallback проверен из `m4speech-ap`: `10.77.0.97:5555` в состоянии `device`, `adb shell id` вернул root. Использован временный ADB server на отдельном порту; он остановлен после проверки. Существующий ADB server на порту 5041 не трогался.
- Учетные данные, ключи и session cookies в этот документ не включались.

## Версия и контрольные суммы

Станция сообщает `0.377.1.17.4889504775.20261125.307`, BUILD_ID `4889504775`, Buildroot 2020.02.1, Linux 4.9.68, aarch64, device tree `yandex,station-mini2`.

| Файл на станции | SHA-256 сейчас | SHA-256 проверенной upstream Mini 2 |
| --- | --- | --- |
| `/system/vendor/quasar/maind` | `b203a471a50dd52994cbb52a098d28686d4b3202747d56b7cdfc005791f66be6` | `7ff114e08d46d48394f9d794f89dc941f3b217bdcd3ff1ef46f1cd80fada6ec1` |
| `/system/vendor/quasar/libs/libyandex_evil.so` (VQE) | `930b85e6351f59b2db995a79d6dc54e0475db93cf3ba784f84463426ed2af954` | `fa7ad1544fe9ddfccedcf15acc031768345b0b8c7333bc1c0b47bc476dd4152f` |

Обе суммы отличаются от пары для .369.1.46.4793643989.20261020.299 в [профиле Mini 2 upstream](https://github.com/rison1337/Alisa-ChatGPT-voice-assistant/blob/v0.3.11/docs/mini2.md). Native doctor подтвердил чтение файлов и модель, но `firmware_abi_supported=false`, `firmware_status=unverified`, с предупреждением о негарантированной работе микрофона/звука/фраз. Это важнее совпадения общего Buildroot/aarch64 ABI.

## Релиз и состав установщика

Скачан официальный GitHub asset релиза [v0.3.11](https://github.com/rison1337/Alisa-ChatGPT-voice-assistant/releases/tag/v0.3.11) на Ubuntu во временный каталог. SHA-256 архива `alisa-voice-linux.tar.gz` совпал с опубликованным GitHub digest:

```text
01a0b1e747043145c585ee452b46bc8c205193cd4a7e740c7c83fc6defaf5467
```

Целостность содержимого дополнительно проверена по package manifest: 452 файла, несовпадений 0; native manifest: 29 файлов, несовпадений 0. Архивные пути проверены на абсолютные пути и `..`. Bootstrap проверяет asset digest, package manifest и хеш каждого файла до вызова release installer. Скрипты установки изучены статически, не запускались.

Нативный пакет размещает клиент и библиотеки под `/data/opt/alisa-standalone` и управляющие инструменты под `/data/opt/alisa-cli`. При установке он формирует копии профилей Quasar из `/system/vendor/quasar/launch.json` и `quasar.cfg`; исходные системные бинарники `maind`/VQE не заменяются. Запуск профиля останавливает и поднимает Quasar с отдельным профилем/`LD_PRELOAD`; остановка/guard возвращает штатный Quasar. Опциональный автозапуск — отдельное изменение `/etc/init.d/S99zz-alisa-voice` (с временным remount `/` rw и возвратом ro); его можно не включать. Данные входа в установочный пакет не входят.

## Doctor и dry-run

Первоначально doctor остановил сценарий на отсутствующей команде `chromium`. Проверка исходника показала, что Alisa Voice 0.3.11:

- не имеет настройки пути к браузеру и не подключается к внешнему CDP;
- проверяет `shutil.which('chromium')`, а при login непосредственно запускает этот executable;
- перед запуском задаёт отдельный `--user-data-dir` внутри профиля Alisa Voice. Обнаружение/закрытие браузера также ограничено этим profile lock.

Ubuntu уже использует Google Chrome 157.0.8103.50 для OpenClaw (`chrome-live`, CDP `127.0.0.1:9222`, профиль `google-chrome-debug`). Активная сессия не менялась. Временно проверен узкий PATH-alias `chromium -> /usr/bin/google-chrome`, не устанавливая постоянную системную ссылку и не запуская login-окно. Такой alias удовлетворил doctor и dry-run; по коду Alisa затем запускает отдельный Chrome-процесс с собственным profile directory, не присоединяясь к CDP OpenClaw.

По просьбе владельца новый snap `chromium` удалён после проверки; пакет больше не установлен. Snap сохранил малый (142 KiB) снимок собственных данных; связанный runtime snap-набор отдельно не удалялся. Временный alias после проверок удалён. Реальный вход ChatGPT/запуск второго окна браузера не выполнялся.

Повторные native doctor и dry-run выполнены по SSH `root@10.77.0.97:2222` с существующим RSA-ключом, временным профилем состояния и host-key pin:

- `ssh=true`, `root=true`, `plum=true`, `mode_supported=true`, `architecture=aarch64`;
- `firmware_abi_supported=false`, `firmware_status=unverified` и предупреждение о негарантированном звуке/микрофоне;
- свободно в `/data`: около 79 320 KiB; обязательные инструменты на станции и локальные login dependencies найдены;
- `login_saved=false`; doctor завершился `ok=true`, что означает прохождение preflight, а не сертификацию .377.

Повторный `native install --dry-run` завершился успешно: `verified_files=35`, payload 6 786 778 bytes, свободно 81 219 584 bytes, требование с резервом 15 261 696 bytes, итог `enough=true`. До любой записи, remount, запуска Quasar или изменения настроек dry-run вернул план. Станция не менялась.

## ALSA, VQE и аппаратная кнопка микрофона

Текущий `/etc/asound.conf` на .377 совпадает по схеме с профилем Mini 2 upstream: playback через `softvol`/`dmix` на `hw:0,0`; capture собирает 8 mic channels с `hw:0,1` и 2 reference channels с `hw:0,0`. Текущие живые параметры подтверждают `S16_LE`, 48 kHz: capture `hw:0,1` — 8 каналов, capture `hw:0,0` — 2 канала. Оба capture PCM заняты (`subdevices_avail=0`), а их hw params/status показывают активный поток, когда штатные Quasar/maind работают; отдельный `arecord` в параллель не запускался. Playback endpoint `hw:0,0` доступен, но аудиосигнал для теста не воспроизводился, чтобы не перебивать Алису.

VQE `.377` имеет SHA-256 `930b85e6…d6af954`, ELF32 little-endian ARM и глобально экспортирует `YandexVqeC_GetOutputChannelData` (symbol size 172); зависимости включают `libtflite.so`, `libiconv.so` и ARMhf loader. В upstream .369 note приведён другой, известный VQE hash и тот же аудиоконтракт, но исходного .369 binary в доступных материалах для сравнения ELF/symbol ABI нет. Наличие того же имени символа и ABI архитектуры — хороший признак, но не подтверждение сигнатуры/семантики.

`native install --dry-run` успешно преобразовал .377 `launch.json`/`quasar.cfg`: в launch найдены штатные platformd/mediad задачи, в speech pipeline — ожидаемые `appsrc`/sink placeholders. Это подтверждает структурную совместимость, не акустическую.

Физический mute в момент снимка показывал `gpio-414` (GPIOZ_3) = `hi`; в Mini 2 профиле `lo` означает mute. Штатный VQE capture активен при этом состоянии. Кнопку не нажимали, дополнительный захват и playback не запускали; тест на этой .377 не проводился. Upstream .369 предполагает, что `maind` заглушает обработанный поток до VQE, а `vqe_tap.so` экспортирует только выход VQE `kind=6,index=0`; сам tap не проверяет GPIO. Поэтому сохранение физического mute на .377 пока не доказано и остаётся обязательным стоп-условием перед передачей любого audio frame GPT.

## Голосовые функции, Plus, голоса и подсветка

- Проект заявляет использование браузерной сессии ChatGPT, не API-ключа; в документации описан вход с ChatGPT Plus. На станции `login_saved=false`, поэтому аккаунт/Plus и сохранённая сессия не проверялись. Сессия хранится локально в `/data/opt/alisa-standalone/state/web-session.json`; исходники пишут её как private file, но шифрование на станции не обнаружено. Не публиковать, не включать в Git и резервировать только в закрытом локальном хранилище с ограниченными правами.
- Команда «Алиса, открой чат», голосовой диалог, закрытие/возврат к штатной Алисе поддерживаются задумкой нативного режима, однако для этой прошивки не проверены и подпадают под риск issues #27/#28.
- Поддерживаются настройки голоса; в релизном CLI есть варианты `breeze`, `cove`, `ember`, `fathom`, `glimmer`, `juniper`, `maple`, `orbit`, `vale`.
- Для Mini 2 upstream указывает отображение трёх логических зон на 6 сегментов кольца; LED-часы должны оставаться штатными. Реальная подсветка на этой колонке не проверялась.

## Issues #27 и #28 — микрофон при активации фразой

На 2026-12-03 оба issue открыты в статусе Backlog: [#27](https://github.com/rison1337/Alisa-ChatGPT-voice-assistant/issues/27), [#28](https://github.com/rison1337/Alisa-ChatGPT-voice-assistant/issues/28). Оба сообщают о Mini 2 на .369, включая Alisa Voice 0.3.11: после фразы сессия становится active, но `microphone_frames=0` и нет ответа. Запуск `close → open → check` вручную с ПК даёт ненулевые microphone frames и ответ. В #27 автор указывает, что `microphone.sock` и `vqe_tap.so` присутствуют, но клиент не держит fd на сокете в проблемном пути. Для .3.11 в исходнике нет диагностики `status capture`.

**Точная первопричина пока не локализована; улики указывают на voice-open/session startup и bind/read microphone socket, а не на ALSA topology.** В комментарии maintainer к #27 от 3 декабря сказано, что 0.3.12 добавляет сравнивающий отчёт с полями `open_source`, `microphone_bound`, `microphone_frames`, `microphone_read_errors`, и предложено сравнить фразовый запуск с ручным `open` на той же колонке ([комментарий](https://github.com/rison1337/Alisa-ChatGPT-voice-assistant/issues/27#issuecomment-7382873923)). Это диагностическая инструментация, не исправление. 500 ms из [PR #24](https://github.com/rison1337/Alisa-ChatGPT-voice-assistant/pull/24) относится к другой гипотезе раннего аудио после уже bound microphone; Mini 2 issues описывают нулевые frames/неподключённый поток. Его нельзя считать решением для #27/#28.

Из-за этого создание .377 ALSA-адаптера не обосновано: ALSA contract совпадает с профилем .369; пост-VQE tap может быть подхвачен через `LD_PRELOAD` без замены штатных ELF, но не исправляет client-side socket binding. Хеш VQE иной, а runtime ABI/mute не подтверждены. Спекулятивный модуль не создавался; сначала нужны диагностические признаки привязки и аппаратная проверка mute.

## Отдельный VPN через M4PROXY

Alisa Voice 0.3.11 поддерживает нативный отдельный VLESS VPN-туннель для GPT через `sing-box` (включая TCP/WS/gRPC/HTTPUpgrade/TLS/Reality) и Xray для XHTTP; проект заявляет fail-closed для GPT при обязательном VPN. Исходный M4PROXY предоставляет обычную HTTPS Xray/VLESS subscription и отдельную Happ split-JSON subscription. Alisa умеет импортировать VLESS subscriptions и имеет формат клиента Happ; по коду M4PROXY split endpoint выдаёт JSON Xray-профилей, а Alisa умеет преобразование Xray JSON-конфигураций. Поэтому **интеграция вероятно возможна**, но live fetch и парсер-проверка конкретного ответа/формата M4PROXY не выполнялись; сам токен подписки не запрашивали и не сохраняли.

Важно: подключение нативного VPN от Alisa Voice является отдельной VPN-сессией/маршрутом GPT, но это не доказательство, что весь трафик физически проходит именно через приложение M4PROXY или совпадает с его Happ split routing. Перед настройкой следует проверить выделенную VLESS-ссылку/подписку без публикации токена и отдельно проверить голосовой UDP/STUN и поведение fail-closed.

## Безопасный план следующего этапа

1. До runtime эксперимента требуется безопасный mute/capture тест. Сейчас GPIO `hi`, а PCM захватываются штатным `maind`; самостоятельный захват не запускать. Нужен отдельный согласованный интервал с физическим mute и instrumented клиентом, который считает только bound/frames/errors и не сохраняет PCM.
2. Для Alisa CLI использовать временный или user-owned PATH alias `chromium -> /usr/bin/google-chrome`; не подключать CDP 9222 и не использовать профиль `google-chrome-debug`. Chrome login запускается с отдельным профилем Alisa. Не запускать GUI Chrome от root с ослабленным sandbox.
3. До установки сделать закрытую локальную копию клиентских данных/конфигов, проверить `autostart=false`. Устанавливать без автозапуска: `alisa native install --yes --no-start`, затем вручную `alisa native start` в тестовое окно. Не включать boot service.
4. При сбое вызвать `alisa native stop`: release runtime возвращает stock Quasar profile. Если запуск завис до готовности, guard `profile.sh` автоматически вернёт stock через 180 секунд; не ждать guard, если SSH и CLI доступны. После `stop` проверить `quasar_launcher2` на штатном `/system/vendor/quasar/launch.json`, затем при отказе от эксперимента `alisa native uninstall` удаляет только файлы клиента после создания локального backup. SSH `/data/opt/etc/dropbear`, maind/VQE и firmware не входят в область rollback.
5. Проверить сначала startup/stop/Алиса, затем mic frames при физическом mute, только после этого unmuted короткий voice test, voice phrase, Plus login, LED и VPN. Не считать сборку готовой для постоянной эксплуатации, пока voice phrase path и аппаратный mute не пройдут на .377.

## Изменения в ходе аудита

Станция и M4PROXY не менялись. Alisa install/start, VPN configure, ChatGPT login и звукозахват не выполнялись. Chromium snap установлен для выявления механизма и затем удалён по просьбе владельца; существующий OpenClaw Chrome не менялся. Временные архив, распаковка, PATH alias, профили doctor и host-key pin на Ubuntu удалены; постоянные ключи, ChatGPT session и VPN tokens не копировались. В репозитории сохраняется только этот отчёт.
