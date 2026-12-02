# Сценарии (playbooks) WinRepair

Сценарии — текстовые файлы `*.wrp` (UTF-8). Программа читает их при запуске из папки **`Playbooks\` рядом с exe** и из **`Data\Playbooks\`**
(второй каталог — для ваших сценариев; сценарий с тем же `id` заменяет поставляемый). Перекомпиляция не нужна: кнопка «Перезагрузить список» в окне «Сценарии ремонта».
Проверка файлов на ошибки: `./run_tests.sh` (или смотрите «ОШИБКИ РАЗБОРА» в окне сценариев и в журнале).

## Два вида сценариев
* **`kind = repair`** — пошаговая процедура ремонта (окно «Сценарии ремонта»). Каждый шаг, изменяющий систему, подтверждается отдельно.
* **`kind = triage`** — свой **симптом** для мастера «Что случилось?»: набор проверок только на чтение; результаты — ранжированные находки с действиями.

## Формат
```
# комментарий (строка целиком; также ; в начале строки)
[playbook]
id = repair-example            ; буквы, цифры, - и _
title = Название в списке
kind = repair                  ; repair | triage
risk = changing                ; safe | changing | danger (общий уровень)
needs = offline                ; target | offline | online | winpe | any
description = Первая строка
  продолжение строки (отступ в начале) добавляется к значению

[step]
type = message
text = Любой текст. {VOL} и другие токены подставляются.
```
Значения пишутся как есть (кавычки и обратные слэши не обрабатываются). Продолжение значения — строка с отступом.

## Типы шагов
Общие ключи любого шага: `title` — подпись в журнале и в плане; `risk = safe | changing | danger` (по умолчанию `changing` у `cmd`, `catalog`, `fix`, `update`, у остальных — `safe`); шаг с риском выше `safe` подтверждается перед выполнением (`confirm = no` — не спрашивать: так делают шаги, которые спрашивают сами); `when = ok | failed` — выполнять, только если предыдущий шаг удался / не удался; `onfail = stop | continue` — что делать при сбое шага (по умолчанию `stop`).

| type | Ключи | Что делает |
|---|---|---|
| `message` | `text` | Пишет текст в журнал (каждая строка отдельно). |
| `confirm` | `text`, `risk` | Спрашивает «да/нет»; «нет» — сценарий останавливается. |
| `ask` | `var`, `prompt`, `default` | Спрашивает значение; дальше доступно как `{VAR}`. |
| `set` | `var`, `value` | Задаёт переменную `{VAR}`. |
| `cmd` | `run`, `ok_codes` (по умолчанию `0`), `timeout`, `input` | Запускает программу; код возврата — в `{LAST}`. |
| `cmdcheck` | `run`, `contains`, `timeout` | Запускает программу и ищет текст в выводе (в `kind = triage` — ещё `finding_if = found / missing`, `severity`, `detail`, `action`, `action_label`). |
| `catalog` | `no`, `vol`, `win`, `src`, `host`, `efi`, `bcd` | Команда каталога с номером `no`. |
| `fix` | `ids` | Исправления мастера по номерам (например `16` — отменить отложенные операции). |
| `module` | `name` | Модуль диагностики: `system`, `memory`, `boot`, `disk`, `drivers`, `events`, `integrity`, `bsod`, `dump`, `network`. |
| `probe` | `name` | Проверка мастера «Что случилось?» (только чтение): `target`, `bitlocker`, `disks`, `nodriver`, `devices`, `boot`, `hives`, `pending`, `cbs`, `space`, `winre`, `dumps`, `events`, `persistence`, `policies`, `svcnet`, `svcupd`, `network`, `profiles`, `updates`. |
| `window` | `name` | Открывает окно: `storage`, `bcd`, `autoruns`, `apps`, `explorer`, `registry`, `winre`, `fixes`, `password`, `profiles`, `updates`, `accounts`, `sysinfo`, `partition`, `triage`, `rescueguide`, `playbooks`, `catalog`. |
| `update` | `action`, `days` | Обновления Windows: `remove-latest` — найти последнее удаляемое обновление (накопительное, KB, .NET), показать KB и дату и после подтверждения удалить (DISM /Remove-Package); `revert-pending` — если есть pending.xml / RebootPending / PackagesPending, после подтверждения отменить их (исправление 16); `pause` — пауза обновлений на `days` дней (1…35, по умолчанию 7). Если удалять или отменять нечего, шаг считается успешным. |
| `check` | `check` и ключи проверки | Только в `kind = triage`: `file_exists` (`path`, `if = exists / missing`), `reg_value` (`hive`, `key`, `value`, `if`, `data`), `bugcheck` (`code`), `event` (`log`, `provider`, `id`, `days`, `min`, `levels`), `service_disabled` (`names`), `space_below` (`gb`); общие — `severity`, `detail`, `action`, `action_label`, `okmsg`. |

Переменные: `{TARGET}` (корень целевой ОС), `{VOL}` (буква тома, `C:`), `{WIN}` (папка Windows), `{SYS32}`, `{DATA}`, `{REPORT}` (папка отчёта), `{SCRATCH}` (временная папка для DISM), `{STAMP}` (дата и время), `{LAST}` (код возврата последней команды) и всё, что задано шагами `ask` / `set`.

В `kind = triage` разрешены только `probe`, `check`, `cmdcheck` и `message`.

## Встроенные сценарии
Встроены в exe (RCDATA 100+) и заменяются файлом с тем же `id` в `Playbooks\` или `Data\Playbooks\`.

| id | Что делает |
|---|---|
| `repair-after-update` | **Не загружается после обновления** — пять шагов: BitLocker и где взять ключ → удалить последнее обновление → отменить отложенные операции → проверить BCD и раздел EFI → пауза обновлений на 7 дней. Запускается кнопкой «Не загружается после обновления…» в мастере «Что случилось?» и в справочнике кодов BSOD (0xc0430001, UNMOUNTABLE_BOOT_VOLUME). |
| `repair-pending-loop` | Цикл «Отмена изменений»: отменить отложенные операции обновления. |
| `repair-boot-uefi` | Пересоздать загрузчик UEFI (bcdboot) для офлайн-Windows. |
| `repair-vmd-0x7b` | Диск не виден или 0x7B: загрузить драйвер хранилища (Intel VMD/RST) и добавить его в Windows. |
| `repair-black-screen-login` | Чёрный экран или нет рабочего стола после входа: сбросить подмены оболочки и политик. |
| `repair-network-online` | Нет сети в работающей Windows: сбросить Winsock, TCP/IP и DNS. |
| `symptom-slow-boot` | Симптом мастера «Что случилось?»: долго грузится после входа в систему. |
