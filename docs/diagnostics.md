# Диагностика, RTC-контекст и восстановление Lumadrive

Реализация ТЗ от 8 декабря 2026 года. Исходные commits: firmware `f0157e3`,
proto `09ed4df`, приложение `3fbf33e`. Причина исходного отказа передних нод
по-прежнему не установлена. Наличие heartbeat и готовность playback проверяются
отдельно; перезапуск master не считается восстановлением зависшего slave.

## Состав изменений

| Репозиторий | Основные файлы и назначение |
| --- | --- |
| firmware | `src/diagnostics/core.*`, `hooks.hpp`: ограниченные счётчики, состояния задач, журнал и метрики peer |
| firmware | `src/diagnostics/retained.hpp`, `diagnostics.cpp`: supervisor, RTC, отдельный NVS, транспорт, UART |
| firmware | `src/main.cpp`, `standby_reboot/*`, `node_power/*`: инициализация и подтверждение физического standby |
| firmware | `mesh_interop/*`, `master_clock_manager/*`: RX/TX, heartbeat, причины отказа синхронизации, сессии |
| firmware | `matrix_runtime/matrix_service.cpp`, `lighting_driver/impl/ws2812*`: завершённый прогресс, transfer/ACK, RMT |
| firmware | `ota_update/*`, `ble_interop/*`: резервирование операций, прикладная причина OTA reset, защищённый GATT |
| firmware | `sdkconfig.esp32dev`, `platformio.ini`: TWDT panic и сборка длительного soak без maintenance |
| proto | `mesh.proto`, `mesh.options`: отдельные ограниченные сообщения диагностики |
| lumadrive_control | `diagnostics_client.dart`, `diagnostics_controller.dart`, `diagnostics_panel.dart`: транспорт, кэш, детали и JSON |
| lumadrive_control | `database.dart`, сгенерированный `database.g.dart`: миграция 2 → 3 и ограниченная история |
| lumadrive_control | `device_home_page.dart`, `ble_repository.dart`, сгенерированные protobuf bindings: существующий список и BLE |

Изменения аудита, уже присутствовавшие в baseline, сохранены: модульные sequence,
discovery без утечки timers, повторный wake burst, проверяемые timestamp/offset,
64-битный elapsed legacy-анимаций, неблокирующий RMT enqueue и ограниченный wait.

## RAM и время

Все диагностические timestamps — локальный `uint64` в миллисекундах текущей
загрузки. `boot_id` — новый ненулевой случайный 64-битный идентификатор; во flash
он не записывается при обычной загрузке. Firmware/build берутся из app descriptor.
Снимки разных boot/session нельзя сравнивать как единую абсолютную шкалу времени.

Счётчики и снимки защищает собственная короткая `portMUX` critical section с
`portENTER_CRITICAL_SAFE` / `portEXIT_CRITICAL_SAFE`. Supervisor не захватывает
mutex matrix, mesh, clock, драйвера или NVS. Под spinlock нет protobuf encode,
flash I/O или обхода heap. Небольшие числовые публикации не выделяют память.
Allocation failure hook сохраняет счётчик, размер/caps и числовое событие, без
логирования, рекурсивных heap API и flash. Он устанавливается при старте диагностики,
после первоначальной очистки выходов и чтения конфигурации устройства.

Metric IDs находятся в `hooks.hpp`; отсутствие ID означает отсутствие измерения,
а не нулевое значение. Heap free/min относятся ко всему heap; largest/min-observed
largest — к `MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT`. Минимум largest является
минимумом наблюдений. Метрика 51 передаёт возраст замера heap на момент снимка.
FULL обновляет heap непосредственно перед формированием ответа. Stack watermark
передаётся только после фактического измерения, в байтах ESP-IDF, как optional.
Heap/stack также измеряются при значимых переходах в diagnostic_io; supervisor
не вызывает heap API. Дополнительные измерения для FULL/переходов не засчитываются
в три периодических подтверждения критического heap; нормальный замер снимает
накопленное подозрение.
RSSI (ID 50) передаётся как биты знакового int64 в uint64 metric value;
приложение отображает signed dBm и экспортирует отдельный `decoded_metrics`.
Метрика 53 — вычисляемые health flags: 1 safe outputs, 2 recovery/deadline,
4 low heap, 8 radio error, `0x80000000` — недостаточно данных при инициализации.

Matrix публикует завершение после `publish()`, mesh_rx — после обработки пакета,
RMT — после completion либо успешного восстановления. Перед возможной блокировкой
фиксируются stage/deadline. Для mesh_rx без пакетов задаётся WAITING без deadline.
Текущий matrix stage: 1 — обработка входа, 2 — transfer, 3 — playback, 4 — завершено.
Идентификатор/status master публикуется до чтения конфигурации matrix, чтобы
диагностический BLE API оставался адресуемым при зависании её инициализации.
Последовательности GPIO/command и максимальное время итерации доступны отдельно.
High-water метрики очередей являются наблюдаемыми максимумами глубины, не точной
реконструкцией всех межпоточных пиков.

Журнал содержит 128 записей по 24 байта, включая sequence. При заполнении
перезаписывается старейшая запись и растёт dropped count. Допустимые ёмкости —
64, 128, 256: степень двойки обеспечивает корректную адресацию при wrap uint32.
Восемь отдельных агрегатов сохраняют первое/последнее время и количество повторов,
не изменяя аргументы исходной ошибки. Повторы одинаковых ошибок с интервалом менее
60 секунд не заполняют кольцо. Страницы содержат до 8 событий; cursor — ограниченный
индекс в текущем кольце, sequence 0 допустим. Приложение замечает разрыв sequence
или смену boot во время чтения и показывает частичный результат.

## Supervisor и reset

Supervisor — отдельная задача priority 3, stack 4096 B. Проверки раз в секунду
active и раз в минуту standby; минутный период заменяет прежнюю задачу standby
reboot. Частота heartbeat и окна радио не изменены диагностикой. Heap/stack и
summary собираются раз в 60 секунд active через существующий цикл matrix, без
периодической отправки в standby. Значимые переходы дают RTC checkpoint в рамках
уже выполняющейся работы, без отдельного таймера пробуждения.

Wake/переход из standby уведомляет supervisor через task notification: после
пробуждения он сразу возвращается к секундному периоду, не дожидаясь остатка
минутного ожидания. Периодического дополнительного wake это не создаёт.

Matrix deadline — 30 s, mesh_rx обработки — 10 s, RMT — 1 s. После нарушения
фиксируется TASK_STALLED, выставляется recovery request и даётся ещё 5 s.
Возобновившийся владелец, завершивший работу, снимает запрос и даёт событие recovery.
Если прогресса нет, supervisor делает reset без ожидания контролируемого mutex.
В standby обнаружение/эскалация ограничены минутным периодом, а не секундой.
Отсутствие master само по себе никогда не вызывает аварийный reset.

RMT локально останавливает и повторно включает собственный канал; незавершённый
буфер не освобождается. Если `rmt_disable()` внутри ESP-IDF зависнет, escalation
обеспечивает supervisor, а не второй поток, разрушающий активный драйвер.
`started` считает успешно поставленные передачи, `completed` — подтверждённое
завершение. `errors` включает ошибки enqueue/wait, а `timeouts` — только
`ESP_ERR_TIMEOUT`; неудачное локальное recovery имеет собственный счётчик.
Повторяющийся UART warning RMT ограничен одной записью в минуту на драйвер.
Настройки radio sleep/wake повторяются штатным владельцем; три последовательных
ошибки повторной настройки вызывают `radio_recovery_failed`. Полное разрушение
Wi-Fi/ESP-NOW одновременно с другими отправителями не выполняется: после
неудачных штатных повторов выбрана эскалация целого slave с сохранением контекста.

Исправлен ранний выход при ошибке первого API `esp_now_set_wake_window()`: теперь
ошибки обоих API учитываются, а RADIO_STATE отражает подтверждённый результат.
Неудачный вход в radio standby повторяется в существующем цикле slave, даже когда
новых heartbeat нет; после трёх ошибок supervisor уведомляется немедленно.

Критический heap подтверждается тремя периодическими наблюдениями free <4096 B.
Недостаточный largest при достаточном total виден отдельно и сам по себе не
объявляется доказательством отказа. Три аварийных reset с uptime менее 10 минут
переводят следующую загрузку в safe outputs: playback подавлен, диагностика и OTA
доступны. После 10 минут стабильной работы разрешается новая попытка playback.
Обычная OTA не получает новый rollback-механизм; существующий выбор boot partition
сохранён. Зависший владелец не получает фиктивных отметок прогресса от heartbeat.

Используется TWDT user самого supervisor; reset выполняется только после его
собственной завершённой проверки. User снимается на длительное штатное ожидание
standby и регистрируется перед следующим исполнением. Idle TWDT и interrupt WDT
сохранены; включён `CONFIG_ESP_TASK_WDT_PANIC=y`, timeout остаётся 5 секунд.
Реальное взаимодействие TWDT, flash и light sleep требует аппаратной проверки.

Профилактика применяется только к slave. Значения по умолчанию:

| Параметр сборки | Значение |
| --- | --- |
| `LUMADRIVE_DIAGNOSTIC_EVENTS` | 128 |
| `LUMADRIVE_MAINTENANCE_ENABLED` | 1 |
| `LUMADRIVE_MAINTENANCE_UPTIME_MS` | 86400000 (24 h) |
| `LUMADRIVE_MAINTENANCE_STANDBY_MS` | 36000000 (10 h) |
| Случайный разброс | 60000…300000 ms, новый на boot |

Reset допускается после **обоих** порогов плюс разброс. Требуются подтверждённый
локальный standby, успешная остановка выходов, отсутствие OTA/discovery и других
зарезервированных операций. Логическое намерение standby до очистки драйверов
не является подтверждением. Wake сбрасывает непрерывный интервал. OTA резервирует
операцию до enqueue, а решение о maintenance использует тот же короткий gate;
новая OTA после окончательного резервирования reset отклоняется. OTA timeout
освобождает резервирование и для COMPLETE/SELECTED после разрыва/бездействия.
Перед reset пишется best-effort RTC, ожидания NVS нет.

`memory_test`, `capacity_test`, `standby_test`, `soak_test` отключают maintenance. `soak_test` сохраняет
обычный playback без синтетической нагрузки. Никакой из этих образов не прошивался.

## RTC

Два `RTC_NOINIT_ATTR` слота по 768 B: суммарно 1536 B. Envelope содержит magic,
version, length, generation и CRC заголовка/данных; magic фиксируется последним.
Выбор поколения модульный, в том числе через UINT32_MAX → 0. Повреждённая или
незавершённая запись не используется. При POWERON/EXT/BROWNOUT старые magic
инвалидируются, чтобы следующий software reset не воскресил старое поколение.
Фактическая сохранность RTC на EN, watchdog и brownout не обещается.

В RAM предыдущий контекст отделён от текущего checkpoint. В нём boot_id/uptime,
версия/build, прикладная причина, RTC boot count/streak, power, heap, возраст
прогресса и последние 8 событий. Это меньше ориентира 16–32 по бюджету RTC.
Checkpoint обычно раз в минуту active, на значимых переходах и перед reset.
Его uptime — время последнего снимка, а не доказанное время аварии; в долгом
standby последняя запись может быть значительно старше минуты.

Запрошенная причина действует только для предыдущего boot и software reset,
поглощается при следующем checkpoint. Аппаратная причина передаётся отдельно.
Для panic/WDT без валидного RTC нельзя выдумывать идентификатор/состояние
предыдущего boot. Отложенный инцидент имеет отдельный incident_id и компактный
снимок: следующие software reset не подменяют его heap/uptime данными новых boot.
Для подходящего отложенного инцидента реальная аппаратная причина panic/TWDT/
interrupt WDT/generic WDT заменяет предварительно записанный software reset.
В protobuf previous состояния power/matrix/radio типизированы, validity masks
отличают отсутствующие измерения heap/progress от нулевых.

## Отдельный NVS

Текущая 2 MiB таблица разделов **не изменена**. Свободного места для `diag_nvs`
нет; на таких устройствах persistent status = 1 (absent), RAM/RTC/сеть работают.
Fallback в основной NVS отсутствует. Реальные устройства и NVS не стирались.

Backend использует только data/nvs с label `diag_nvs`, namespace `incidents`.
При старте — read-only open и сканирование `incident_00`…`incident_15`; namespace
не создаётся ради обычной загрузки. У записей стабильный little-endian envelope
версии 2, длина, CRC, sequence, incident_id, аппаратная причина и ограниченный
protobuf context. Сырой ABI C++ не сохраняется. Newest определяется модульно,
отдельного flash-индекса и постоянного boot counter нет.

Кандидаты: подтверждённые matrix/mesh_rx/RMT/radio/heap faults, panic/WDT после
стабильного старта. Кандидат хранится в RTC до безопасной записи. Обычные boot,
manual/maintenance/configuration reset, успешная OTA, сон, wake, отсутствие master
и успешное recovery **не вызывают диагностических set/commit**.

Не более одной попытки за час и восьми до следующего полного дня стабильного
uptime. Считаются попытки, включая ошибочные set/commit. Состояние лимитера и один
pending incident сохраняются в RTC до I/O; software reset не выдаёт новый бюджет.
При потере RTC — не раньше 10 минут uptime. Кулдаун после reset консервативно
начинается заново. При произвольных power cycles абсолютный лимит за календарные
сутки без постоянного времени/состояния не гарантируется.

Запись производится diagnostic_io после 10 минут стабильного uptime, вне OTA и
при free heap >=16384 B. Gate не позволяет начать OTA одновременно с записью.
Одна запись — один blob и один commit. Ошибка init/set/commit отключает запись
до следующего boot; NO_FREE_PAGES/повреждение не вызывает erase. Очистка — только
отдельная encrypted BLE команда с подтверждением UI, только namespace диагностики.

Целевой раздел после согласованной миграции — 24–32 KiB. 16 blobs с envelope
и контекстом имеют верхнюю границу 594 B каждый, но ёмкость/износ нельзя оценивать
только по этой сумме: нужны NVS entries, index, запас GC и реальные erase cycles.
Поведение реального полного раздела и питание во время GC на стенде не проверены.
Обычная OTA не меняет partition table. Перед отдельной USB-миграцией нужны проверка
реального flash chip, backup конфигурации и hardwarecfg, сохранение OTA/NVS offsets,
проверка bootloader и утверждение новой таблицы. Миграция этим изменением не запущена.

## ESP-NOW, BLE, UART и приложение

Heartbeat/pairing/OTA frames остаются прежними. Диагностика использует префикс
`LDI`, wire version 1 и отдельный packet-router handler. Типы: QUERY=1, REPLY=2,
SUMMARY=3. Ответы содержат до 192 B данных; максимальный protobuf response 230 B
плюс 5 B header укладывается в ESP-NOW 250 B. FULL buffer 3072 B; compile-time
проверяется max Nanopb snapshot (3065 B); max previous — 566 B. Никакой большой объект не выделяется на каждый
маленький запрос. Summary — отдельный компактный snapshot active раз в минуту;
контекст предыдущего reset передаётся в компактном виде уже с summary.

GATT `294b8b33-57d2-bf85-dc41-5c612c9d1539` — request WRITE_ENC,
`294b8b34-57d2-bf85-dc41-5c612c9d1539` — response READ_ENC.
Request ID ограничен 1…16383, MAC — 6 B; запрос укладывается в MTU 23.
Operations: SUMMARY=0, FULL=1, EVENTS=2, HISTORY=3, CLEAR_HISTORY=4, CHUNK=5,
PEERS=6, PREVIOUS_SUMMARY=7. Последняя операция читает только RAM-кэш master,
без запроса к slave; при отсутствии снимка возвращается UNSUPPORTED.
PEERS — страницы метрик master по peer: heartbeat, ACK, playback,
transfer kind/phase/error, recovery, известные boot/session. Неизмеренные поля optional.
Transfer state: kind в битах 16…23, phase в младших битах (0 begin, 1 chunks, 2 finish).

Очереди транспорта ограничены; callback только проверяет/копирует пакет, без
авторизации через блокирующий mesh mutex. Проверка настроенного MAC — в worker.
Master cache — максимум 16 известных MAC, RAM; перезапуск master его теряет.
Память кэша не выделяется при старте. Diagnostic IO создаёт его при первом
обращении и только по числу paired nodes; при увеличении числа paired nodes
расширяет с сохранением старых записей, до 16. На время расширения требуется
свободная память на новый массив плюс резерв 16 KiB. При нехватке памяти старый
кэш остаётся доступен, новые данные могут возвращаться без кэширования.
Summary и последний запрошенный FULL сохраняют собственный возраст; offline
не обнуляет ранее полученные данные. При смене boot_id одновременно инвалидируются
summary/FULL, последний summary предыдущего boot сохраняется отдельно до следующей
замены и доступен приложению с возрастом по часам master. Full cache выделяется
только по запросу и при наличии free heap минимум 3072 + 32768 B;
ошибка выделения не мешает вернуть свежий ответ. Смешанный парк поддерживается:
без GATT приложение показывает unsupported, старый peer даёт bounded timeout,
старое приложение игнорирует новые characteristics. Во время OTA запросы получают
BUSY, периодическая диагностическая отправка пропускается.

Remote fetch: до двух попыток на fragment по 350 ms, общий deadline 8 s.
BLE client: один запрос одновременно, общий timeout 10 s, проверка request ID,
offset/total/complete, максимум 3072 B; disconnect инвалидирует generation.
Полные журналы/история запрашиваются при открытии деталей/Refresh; общий бюджет
пагинации 20 s плюс один уже начатый bounded запрос. Summary polling — 60 s,
без полной выгрузки всех журналов при открытии списка.

UART0: символ `d` печатает текущие numeric metrics и последние 16 событий без
master/BLE. RX блокируется на UART driver, polling wakeups не добавляются.
На спящем устройстве доставка первого UART-символа требует стендовой проверки;
отдельное пробуждение ради UART не включалось.

В существующем списке нод добавлена кнопка Diagnostics, сохранены rename/identify.
Radio online и playback state показаны отдельно. Детали включают текущий boot,
RTC, память, прогресс, RMT, peer metrics, события и обе истории. Неподдерживаемые
поля явно отличаются от нулевых. Возраст FULL не освежается получением summary.
Для свежести используются монотонный Stopwatch и консервативный максимум с wall
clock, чтобы перевод часов назад не омолаживал данные, а сон телефона не скрывал
длительный перерыв. Для снимков одного boot учитывается также разница uptime MCU.
Disconnect сразу помечает сохранённые значения stale. При обнаружении нового boot
приложение архивирует доступный previous summary из RAM master. Для аварийного
boot автоматически запрашивается FULL с previous reset context, максимум две
попытки на MAC/boot; EVENTS/HISTORY автоматически при этом не выгружаются.
JSON содержит schema/export time, identity, current/summary/previous, отдельные
ages, events/incidents, peer metrics, missing fields и локальную историю.

Drift schema 3: до 100 записей на controller/node, дедупликация по boot/reset/
incident ID; обычный heartbeat в БД не пишется. Сортировка разрешает одинаковые
времена записей через rowid. Очистка local history не очищает ноду; remote clear
не удаляет локальную историю. Облачной отправки нет; история ограничена тем,
что приложение действительно успело наблюдать.

## Проверки и аппаратные ограничения

Host suites: `test_animation_trigger_table`, `test_shift_register_driver`,
`test_hardware_config`, `test_matrix_runtime`, `test_mesh_interop`, `test_mesh_ota`,
`test_standby_reboot`, новая `test_diagnostics`. Проверяются 7/25/50/365/1000 дней,
пороги/jitter/gates, ожидание без трафика, matrix stall при живом heartbeat,
mesh_rx stall, saturation/sequence wrap, CRC/torn RTC, power-reset discard,
однократная причина, сохранение pending context через несколько boot, NVS absent/
init/set/commit errors, дедупликация, лимитер и отсутствие обычных flash writes.
Проверены конкурентные 64-битные счётчики и per-peer validity.

ASan/UBSan использовались для diagnostics и matrix runtime. LeakSanitizer отключён
(`ASAN_OPTIONS=detect_leaks=0`); отсутствие утечек по LSan не заявляется.
`test_shift_register_driver` проверяет enqueue/completion failures, восстановление,
удержание буферов и provisioning registry. Источник Nanopb для host tests — версия
из `.pio/libdeps/esp32dev/Nanopb`; protocol bindings регенерированы штатным скриптом.

Flutter: отдельные tests фрагментов MTU 23, timeout/offset/disconnect, 1000-day
timestamp, freshness/export, history limit/dedup и узкой панели. В полном прогоне
179 тестов прошли (включая 9 новых), есть один существующий сбой
`widget_test.dart: offline editing keeps the draft
and displays the disconnected state`; он воспроизведён в чистом checkout
`3fbf33e`. Новые тесты проходят. Статический анализ и окончательные размеры
образов приведены ниже.

## Фактический бюджет сборки

Сборки `pio run -e esp32dev -e soak_test` успешны. Один и тот же образ поддерживает
master/slave: роль определяется provisioned hardware configuration, отдельного
compile-time master binary в проекте нет. Измерения относятся к release `-Os`,
ESP-IDF 6.0.1, Espressif32 7.0.1, Xtensa GCC 15.2.0. В существующем кеше release
Nanopb 0.4.91, в новом soak environment разрешилась 0.4.93; размеры образов совпали.

| Измерение, байты | Baseline `f0157e3` | Новая `esp32dev` | Новая `soak_test` |
| --- | ---: | ---: | ---: |
| Static RAM, PlatformIO | 46652 | 59684 | 59668 |
| Flash used, PlatformIO | 930707 | 964103 | 964103 |
| Размер `firmware.bin` | не сохранён | 964528 | 964528 |
| OTA app slot, без изменения | 983040 | 983040 | 983040 |
| Остаток по фактическому `.bin` | не измерен | 18512 | 18512 |

Прирост release: static RAM **13032 B**, flash used **33396 B**. Образ занимает
около 98,1% app slot, запас небольшой. Baseline — замер до реализации, а не
повторная сборка старого дерева с новыми generated bindings.

Дополнительное разбиение по ELF/вызовам выделения ESP32:

| Компонент | Бюджет |
| --- | ---: |
| RAM `live`, включая ring 128 × 24 B | 5808 B |
| RAM previous + pending context | 2 × 408 = 816 B |
| Оперативное состояние + оба context | 6624 B, входит в static RAM |
| Статические transport body / Nanopb snapshot / events / BLE reply | 3072 / 2504 / 288 / 250 B, входят в static RAM |
| RTC `.rtc_noinit`, два слота | 1536 B |
| Прочие SDK RTC sections | `.rtc.force_slow` 40 B, reserved slow 24 B |
| Стек supervisor / IO / UART | 4096 / 8192 / 3072 B, из heap при создании |
| Данные двух transport queues, без объектов FreeRTOS | (4 + 2) × 268 = 1608 B, из heap |
| Master cache без FULL | до 16 × 544 = 8704 B; лениво, по числу paired nodes |
| Master FULL cache | до 16 × 3072 = 49152 B, постепенно и только по запросам |

Нельзя вычитать только static RAM из полного RAM и считать остаток доступным
приложению: task stacks, queues, BLE/Wi-Fi, staging и cache расходуют heap.
Фактические free/min/largest и stack watermarks на устройстве не измерены.
IO stack выбран с учётом статически наблюдаемой цепочки worker/local_body/codec;
это не заменяет watermark на hardware. Optional cache при нехватке heap не
создаётся; устаревшие записи удалённых из pairing MAC вытесняются.

Итог `flutter analyze`: 8 существующих lint infos (`matrix_editor_controller`,
`ota_client`, `firmware_update_dialog`), новых diagnostics замечаний нет.
Генерация protobuf выполнена штатным `../proto/generate.sh`, Drift — build_runner.
Host fault injection подтвердил ноль диагностических set/commit для обычных
boot/maintenance/OTA success/sleep/wake; это проверка политики на fake backend,
а не измерение физического износа flash. Тест кэша дополнительно проверяет смену
boot_id через FULL, одновременную инвалидацию старых summary/FULL и выдачу
предыдущего summary с исходным возрастом. App test проверяет его архивирование.

## Проверка запуска master на плате и исправление пика heap

8 декабря 2026 года воспроизведён отдельный startup regression на подключённом
ESP32 rev 3.1, hardware config `.configs/master.hpp`: две WS2812 по 60 pixels,
один TPIC6B595 с двумя RGB, четыре входа, в pairing сохранено четыре отсутствующих
slave. Firmware останавливалась в `nimble_port_init()` с `hci inits failed` и
`ESP_ERROR_CHECK`, затем повторно загружалась. Это отдельный дефект запуска;
он не устанавливает причину прежнего недельного отказа slave.

Причина: до NimBLE создавались очереди и стеки диагностики, полный кэш на 16 MAC
и matrix task; последний на втором ядре одновременно восстанавливал runtime.
Фиксированные пулы NimBLE не помещались в оставшийся heap. Одна лишь перестановка
BLE перед matrix прекращала abort, но оставляла гонку с выделением стеков
диагностики: проверка на плате также обнаружила отказ allocation player 5256 B.
Проверять только появление BLE advertising было недостаточно.

Исправлена последовательность: RAM/RTC/supervisor → Wi-Fi/ESP-NOW → NimBLE →
matrix task и завершение его первоначального restore → diagnostic IO/UART.
Завершение restore публикуется отдельным atomic flag. Main ожидает с task delay;
независимый supervisor уже контролирует startup deadline matrix. Ошибки restore
завершают фазу и оставляют транспорт доступным для диагностики. UART `d` обновляет
heap перед печатью, вместо показа только первоначального pre-radio sample.

Также задан bounded профиль памяти для ESP-NOW и одного BLE peripheral connection:

| Настройка | Было | Стало |
| --- | ---: | ---: |
| `CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM` | 10 | 4 |
| `CONFIG_BT_NIMBLE_MSYS_2_BLOCK_COUNT` | 24 | 8 |
| `CONFIG_BT_NIMBLE_TRANSPORT_ACL_FROM_LL_COUNT` | 24 | 8 |

Настройки MTU, частота heartbeat, число поддерживаемых peers и предел одной BLE-связи
сохранены. Эти параметры уменьшают одновременно удерживаемые buffer pools;
пиковую пропускную способность с несколькими реальными slave ещё нужно проверить.
Dynamic Wi-Fi RX/TX buffer limits этим исправлением не менялись.

Прошивка собрана и загружена на указанный master через `/dev/ttyUSB0` с разрешения
пользователя. Обычный upload не переписывал hardwarecfg/NVS: сохранённые четыре
peer и существующий BLE bond остались доступны. Partition CSV не изменялась.
После исправления лог зафиксировал:

```text
matrix: Free heap: 30708 largest: 29696
main: Startup complete; free heap: 14808, largest internal block: 14336
```

Диагностический IO/UART запущен, предупреждения об отключении транспорта нет.
UART на uptime 29,636 s и 91,297 s показал тот же boot_id, allocation failures = 0,
heap minimum = 11960 B; на втором снимке free = 16196 B, largest internal = 14336 B,
matrix iterations = 9059, stage = playback. В логах есть активная BLE-связь и
успешное чтение mesh state. Advertising `Lumadrive 80-3b-96` независимо обнаружен
локальным Bluetooth-адаптером, без создания нового bond. Повторных panic/abort
в этом окне не было. Отсутствующие slave дают ошибки enqueue heartbeat
`ESP_ERR_ESPNOW_NO_MEM` в recovery bursts; наличие радиоочереди не следует
смешивать с причиной прежнего отказа инициализации BLE.

Сборка после исправления startup до доработки GATT cache: static RAM 59780 B,
flash used 966615 B, `firmware.bin` 967040 B, запас app slot 16000 B. Таблица выше фиксирует исходный
срез реализации диагностики до последующих изменений hardware config и startup.
Host suites diagnostics, matrix runtime/clock, standby reboot и mesh interop
прошли; добавлены проверки раздельного core/transport init, ленивого роста кэша
1 → 4 без потери previous summary и отказа роста при недостаточном резерве heap.

После первого успешного BLE-подключения приложение сообщило `Not supported by
firmware`. Эта формулировка возникает до отправки diagnostic query, если в
результате service discovery отсутствуют нужные UUID. На master фактическая
регистрация подтверждена `ble_gatts_find_chr`: diagnostic request handle 30,
response handle 32. Добавлена инвалидация кэша bonded peer через стандартный
Service Changed при изменении фактической схемы сервиса: хэш UUID, properties и
зарегистрированных handles. Маркер `ble_storage/gatt_hash` меняется только при
изменении схемы, не при каждом boot/build. Это редкая запись метаданных BLE в его
существующем namespace, не телеметрия и не fallback diagnostic history в main NVS.
Сохранённые pairing/адреса не удаляются. NimBLE отмечает subscribed bonded peers
для индикации при следующем подключении. Старому клиенту может потребоваться
повторный reconnect после обработки Service Changed.

Прошивка с этой доработкой загружена на ту же плату; boot завершился без abort,
лог подтвердил handles 30/32 и `GATT schema changed; invalidating bonded peer caches`.
Static RAM 59780 B, flash used 967627 B, image 968048 B (запас slot 14992 B).
UART на uptime 91,537 s: allocation failures = 0, free = 16992 B,
minimum = 11972 B, largest internal = 14336 B, matrix iterations = 9091.
Пользователь подтвердил: после переподключения диагностика на телефоне открылась.
Инвалидация GATT-кэша решила сообщение `Not supported by firmware` без удаления pairing.

## Проверка замены работающей матрицы

Следующий тест выявил, что успешный startup сам по себе не подтверждает наличие
запаса для Apply. В работающем приложении через его Flutter VM/MCPToolkit
воспроизведено переключение существующего режима Test. На master с четырьмя
доступными slave и BLE-связью получены:

```text
matrix: Unable to allocate replacement local player
matrix: Free heap: 14880 largest: 10240; ... player: 5256 ...
matrix: Unable to prepare replacement runtime
```

Замер сделан после выхода из неудачной подготовки и освобождения временных
объектов, поэтому не равен доступной памяти в точке отказа. Конфигурация при этом
не предельная: два эффекта, две строки, 12 layout mappings, два пользовательских
режима. Причина — фиксированные массивы 32 runtime layers и 64 полных protobuf
команд в каждом player. При replacement одновременно существуют старые и новые
ledger/local players, конфигурации и временные encoding/persistence buffers.
Проверять только steady heap или static RAM было недостаточно.

В `matrix_core` player хранит layers по фактическому count через проверяемый
`malloc`/RAII array. Очередь содержит компактные команды без повторения session/
revision, общих для player; начинается с восьми мест и растёт проверяемыми
аллокациями до прежнего предела 64. Все sequence/timestamps сохраняют исходную
ширину; protobuf snapshot восстанавливает полные команды. Рост очереди и restore
при отказе памяти не теряют прежние команды. Новые layers/effects готовятся до
замены старых. Пределы 32 layers / 64 pending не уменьшены.

На ESP32 `sizeof(player)` уменьшился **5256 → 1176 B**. Это размер базового
объекта; фактические layers, эффекты, очередь и encoded definitions учитываются
отдельно. Host compile-time budget требует `sizeof(player) < 2048`; fault injection
проверяет отказ роста очереди, сохранность старого player при неудачном prepare,
отказ restore без потери очереди и последующее успешное восстановление.
Matrix/clock suites с ASan/UBSan, diagnostics, standby, shift-register/registry
и animation-trigger suites прошли. LSan не использовался.

Исправленная прошивка загружена на тот же master. В той же Flutter-сессии
выполнены **пять последовательных replacement, revisions 27 → 32**:
Test, Apply с временным изменением имени строки, Apply с восстановлением имени,
Testmode и возврат в исходный Default. Приложение подтвердило `Matrix saved to
controller`, error = null, dirty = false. Исходная конфигурация считана перед
тестом; итоговый JSON конфигурации полностью совпал с исходным, mode = 0.
Изменился только revision; пользовательские правила, эффекты и layout сохранены.

| Измерение на master | Результат |
| --- | ---: |
| Free heap при подготовленных replacement players, revision 28 | 18968 B |
| Free heap при подготовленных replacement players, revision 29 | 19592 B |
| Free heap после активации revision 32 | 28128 B |
| Largest block после revision 32 | 16384 B |
| Minimum heap за startup и последовательные тесты | 11492 B |
| Allocation failures после новой загрузки | 0 |
| Минимальный наблюдённый запас стека matrix | 1384 B |

Статический RAM остался 59780 B; flash used 968075 B, image 968496 B,
запас slot 14544 B. Во время теста четыре slave отвечали и участвовали в deployment;
их прошивки в этой проверке не перепрошивались. Эти измерения подтверждают данную
конфигурацию, не любой набор максимальных 32 effects / 16 KiB configuration.
Расширение оборудования требует отдельного бюджета heap и largest block на
каждом узле; стоимость RGB/GRB и временного resize описана в `lighting_drivers.md`.

## Дополнительное уменьшение RAM и масштабирование

После compact-player исправления устранены ещё две причины расхода памяти:
предварительное создание 16 peer с 32 `std::deque` на каждой ноде и второй
GRB-буфер каждой WS2812-ленты. Peer теперь создаются по необходимости, сетевые
очереди пустыми не выделяют память, RGB/GRB преобразуется при выдаче в RMT.
`sizeof(service)` на ESP32 уменьшился 15576 → 3224 B; память реально созданных
peer и очередей учитывается отдельно. Буферы лент уменьшились с 6 до 3 байт
на пиксель плюс один байт на ленту. Лимиты нод и команд сохранены.

На том же master с приложением и четырьмя slave измерены около 54 KB free heap
и около 46 KB при реальном replacement. Отдельная аппаратная проверка успешно
подготовила конфигурацию на 4500 глобальных / 800 локальных пикселей при живой
старой матрице: 40928 B free после подготовки, minimum heap теста 28272 B.
Через реальные RMT master выведены 20 кадров за 577828 µs. Это проверка
master и его памяти; физический вывод 4500 пикселей всеми slave не выполнялся.
Подробности, воспроизведение и ограничения: [memory_capacity.md](memory_capacity.md).

## Оставшаяся аппаратная приёмка и решения

Кроме описанной проверки master, ток active/standby, airtime, wake latency, динамический free/min/
largest heap при OTA, реальные stack watermarks, reset GPIO/отсутствие вспышек,
сохранность RTC при EN/brownout/WDT, NVS GC/power loss и 7–14-дневный soak
**не выполнены**. Для приёмки нужны минимум два slave с разными драйверами,
повторные master restart и sleep/wake; хотя бы одна нода с `soak_test` без
профилактики. Без этих измерений аппаратная приёмка и причина исходного отказа
не объявляются подтверждёнными.

Отдельного согласования потребует миграция разделов для включения `diag_nvs`;
сейчас она не требуется для использования RAM/RTC/транспорта. Не подтверждены
изменение потребления и безопасность импульсов при reset для всех ревизий плат —
это пункты стендовой приёмки. Новых обязательных аппаратных зависимостей нет;
смешанные версии используют optional diagnostics API и bounded unsupported/timeout.
При исходной реализации устройства не прошивались. Позднее по отдельному
разрешению выполнена описанная выше проверка master; erase NVS и миграция
partition table не выполнялись.
