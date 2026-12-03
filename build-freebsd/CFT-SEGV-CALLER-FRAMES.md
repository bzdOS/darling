# CFT-SEGV-CALLER-FRAMES — замер цепи кадров на прыжке rip=0x400000000

Статус: замер выполнен, прыжок не воспроизведён под инструментом; цепь
вызывающего кода прыжка не снимается существующим инструментарием — ниже
доказательство замером, что именно видно и почему остальное не видно.

Контекст: базовый прогон `chrome-wl-slf-1.log` (сценарий CFT-DLOPEN-FWSTAGE,
live-sway) умер `FATAL signal 11 (code=1) at addr=0x400000000`,
`rip=0x0000000400000000` (лог :25526–:25542). Задача — снять цепь кадров,
ВЫЗВАВШУЮ этот прыжок. Диагнозом и правками не занимались.

## PROVENANCE

```
$ grep -n 'PROVENANCE git_head' $DARLING_BUILD_DIR/chrome-wl-scf-1.log
2:PROVENANCE git_head=aaffa6f72a8175cb9a1b9b93b615361d961dffa5 overlay_appkitextras=ad4575190daa9cfafc09fbde340b5f37
$ grep -n 'PROVENANCE git_head' $DARLING_BUILD_DIR/chrome-wl-scf-2.log
2:PROVENANCE git_head=aaffa6f72a8175cb9a1b9b93b615361d961dffa5 overlay_appkitextras=ad4575190daa9cfafc09fbde340b5f37
```

Оба инструментированных прогона — на том же git_head, что и базовый slf-прогон
(aaffa6f72, вершина локального транка на дату замера).

## Метод

Тот же сценарий, что в CFT-DLOPEN-FWSTAGE / CFT-SWAY-LIVE-FRONT (live-sway по
PLAN §8.5), с одной добавкой: `DYLD_PRINT_SEGMENTS=1`. Причина: в базовом
slf-логе `grep -c 'dyld: Mapping'` = **0** — таблицы отображений нет, и
`decode-crash.py` резолвить адреса нечем. Прогоны:

```sh
export PATH=/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin
export DARLING_SRC_DIR DARLING_OVERLAY DARLING_BUILD_DIR   # деревья сборки
export CHROME_APP='<Google Chrome for Testing.app>'
export XDG_RUNTIME_DIR=/tmp/wayland-test WAYLAND_DISPLAY=wayland-1
export DARLING_GUEST_EXPOSE=/tmp/wayland-test
export CHROME_LOG_PREFIX=chrome-wl-scf DYLD_PRINT_SEGMENTS=1
sh $DARLING_SRC_DIR/build-freebsd/chrome-wl-run.sh 1 600   # прогон 1
sh $DARLING_SRC_DIR/build-freebsd/chrome-wl-run.sh 2 600   # прогон 2
```

sway headless (PLAN §8.5): `WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1
WLR_RENDERER=pixman XDG_RUNTIME_DIR=/tmp/wayland-test sway --unsupported-gpu`
(sway 1.12). Резолв цепей: `decode-crash.py ЛОГ $DARLING_OVERLAY
$DARLING_SRC_DIR/tests` + локальный `nm` (mldr non-PIE — адрес процесса равен
линк-тайм vaddr; host libthr база выведена из in-log бэктрейса
`_pthread_sigmask+0x50a at 0x82318945a`).

## Прогон 1: chrome-wl-scf-1.log — смерть сместилась в SIGBUS

Маршрут до смерти тот же, что в slf: staging → dyld → `wl_display_connect`
(:26974) → `roundtrip1 returned 57` (:27044) → `WAYLAND-EVENTS installed`
(:27054). Смерть на t=66s — ДРУГАЯ:

```
[darling-mldr] CRASH-HANDLER-ENTER signal=010
[darling-mldr] FATAL signal 10 (code=3) at addr=0x1bd0396bc0b3
  rip=0x00001bd0396bc0b3  rax=0x0fff8548e5894855  rbx=0x00000108000d48c0
  rcx=0x0fff8548e5894856  rsi=0x0fff8548e5894855
  rdi=0x0000010c00c04000  rbp=0x00007fffffdfdf50  rsp=0x00007fffffdfdf50
```

rip = `libsystem_platform.dylib+0x70b3` (`__platform_memmove+0xd3`), в rsi —
мусорный указатель, байты LE которого (`55 48 89 e5 48 85 ff 0f`) — x86-код.
FP-chain не оборвался (26 кадров), все адреса легли в таблицу vmmap
(273 dyld-отображения в этом логе). Резолв цепи (decode-crash.py + локальный nm):

```
rip  libsystem_platform.dylib+0x70b3    __platform_memmove+0xd3
     libsystem_c.dylib+0xaf56e          ___memcpy_chk+0x4e
     Onyx2D+0x2e5a3                     _load_png_image+0x323
     Onyx2D+0x2e740                     _stbi_png_load_from_memory+0x50
     Onyx2D+0x2e9db                     -[O2ImageSource_PNG createImageAtIndex:options:]+0x7b
     ImageIO+0x9dd                      _CGImageSourceCreateImageAtIndex+0x2d
     AppKit+0x113d48                    +[NSBitmapImageRep imageRepsWithData:]+0x88
     AppKit+0x1009f0                    -[NSImage initWithData:]+0x70
     //Frameworks/Google+0x1e3a121 …    (кадры Chrome Framework, символов нет)
```

То есть смерть №2: путь `NSImage initWithData:` → `NSBitmapImageRep` →
`CGImageSource` → PNG-декодер Onyx2D → `memcpy` читает мусорный src.
Шесть кадров crashpad-трейса гостя — цепь ДОСТАВКИ crash-handler'а, не
вызывающая цепь (см. раздел о 6-кадровом трейсе ниже).

## Прогон 2: chrome-wl-scf-2.log — смерть третья, SIGILL

Тот же маршрут (`roundtrip1 returned 2` :26791, `WAYLAND-EVENTS installed`
:26801), смерть на t=43s:

```
[darling-mldr] CRASH-HANDLER-ENTER signal=004
[darling-mldr] FATAL signal 4 (code=5) at addr=0x20b6a1b20698
  rip=0x000020b6a1b20698  rbp=0x00007fffffdfdae0  rsp=0x00007fffffdfdad0
```

rip и верх цепи — в Chrome Framework (vmmap: 20b698550000-20b6a76f3000);
FP-chain (25 кадров) полностью резолвится vmmap-строками того же лога.
Считывая снаружи внутрь (смещения гостевых образов совпадают с прогоном 1):

```
     //Frameworks/Google+…               (внешние кадры Chrome)
     AppKit+0x1009f0                     -[NSImage initWithData:]+0x70        (совпадает с прогоном 1)
     AppKit+0x113d48                     +[NSBitmapImageRep imageRepsWithData:]+0x88 (совпадает)
     ImageIO+0x9dd                       _CGImageSourceCreateImageAtIndex+0x2d (совпадает)
     Onyx2D+0x2e740                      _stbi_png_load_from_memory+0x50     (совпадает)
     Onyx2D+0x2e9db                      -[O2ImageSource_PNG createImageAtIndex:options:]+0x7b (совпадает)
     Onyx2D+0x2e409                      (кадр в той же зоне PNG-декодера, вызвал malloc)
     libsystem_malloc+0x330af/0x2f426/0x30151  (внутренности malloc)
     //Frameworks/Google+0x2cd0698 … +0x2cd0870  (malloc-zone код Chrome)
rip  Chrome Framework+0x2cd0698          ← SIGILL: исполнение невалидной инструкции
```

То есть смерть №3: ТОТ ЖЕ путь загрузки изображения (AppKit → ImageIO →
Onyx2D PNG → malloc), сбой проявился внутри malloc-zone-кода Chrome (SIGILL,
code=5). Crashpad-трейса гостя в этом логе нет (grep «Received signal» = 0):
гость не дошёл до печати трейса.

## N=3: смерть на этом фронте недетерминирована

| прогон | инструмент | смерть | t | цепь |
| --- | --- | --- | --- | --- |
| chrome-wl-slf-1 | без DYLD_PRINT_SEGMENTS | SEGV, rip=0x400000000, code=1 | ~78s | не снимается (ниже) |
| chrome-wl-scf-1 | +DYLD_PRINT_SEGMENTS=1 | SIGBUS, __platform_memmove+0xd3 | 66s | снята, 26 кадров: AppKit/PNG-путь |
| chrome-wl-scf-2 | +DYLD_PRINT_SEGMENTS=1 | SIGILL, Chrome+0x2cd0698 | 43s | снята, 25 кадров: тот же AppKit/PNG-путь |

Прыжок 0x400000000 в двух инструментированных прогонах НЕ воспроизвёлся.
Гипотеза (не доказана): все три смерти — проявления одного и того же
повреждения в районе AppKit/загрузки изображений, разный симптом зависит от
гонки с доставкой сигналов (в slf и scf-1 активен mig/signal-65 цикл,
`SIGDELIVERY-PRE signo=65 handler=<kernel trampoline> ent_valid=1`).

## Прыжок 0x400000000 (базовый slf-лог): что видно и почему цепь НЕ снята

Регистры в момент прыжка (slf :25529–:25536): `rip=0x400000000`,
`rsp=0x348f91884920`, `rbp=0x348f91884d70`, `rcx=0x22d2d7` (код mldr),
`rdi=3`, остальные почти нулевые.

1. rip не отображён: `vmmap: 0x400000000 not found in 1268 entries`;
   `SEGV-SITE-PROBE: rip=0x400000000 … ins=0000000000000000` — по адресу
   нет образа и нет инструкций.
2. FP-chain сломался сразу: второй кадр `0x348f91868000` — это СТЕК
   (`vmmap: …covers 348f91867000-348f91888000 rw-p anon`), не код.
3. 80-словное окно дампа `[rsp, rsp+632)` кончается ДО rbp
   (rsp+632 = 0x348f91884b98 < rbp): окно покрывает только кадры доставки
   сигнала, кадры вызывающего гостевого кода (выше rbp) в него не попадают.
   Резолв того, что в окне (локальный nm):
   - host libthr (базу вывел из in-log бэктрейса): `pthread_sigmask+0x55f`
     (gstack+72), `pthread_signals_unblock_np+0x5bb` (+152), `+0x480` (+272),
     два внутренних адреса libthr без имён в `-D`-таблице (+112, +128);
   - mldr (non-PIE): `sigill_handler+0x0` (+160); в регистре rcx —
     `dispatch_linux_syscall_host_errno+0x26a7`;
   - ровно ОДНО слово гостевого кода: `0x348f9259d3e5` (+464) =
     `libsystem_kernel.dylib+0x2d3e5` = `_linux_syscall+0x9` (якорь — второй
     краш-проб того же лога, :25865).
4. Шестикадровый crashpad-трейс гостя — цепь ДОСТАВКИ crash-handler'а, не
   вызывающая цепь прыжка; это видно по составу (резолв по тем же якорям):

```
 [0x348f97579d97]  Chrome Framework (crashpad handler)
 [0x348f9cb08ba3]  Chrome Framework (crashpad handler)
 [0x348f9259a562]  libsystem_kernel+0x2a562  _handler_linux_to_bsd+0x392
 [0x348f9259ccca]  libsystem_kernel+0x2ccca  _sigexc_handler+0x1da
 [0x00000022497a]  mldr_sw_entry+0x4a
 [0x000000224908]  mldr_call_guest_handler+0x128
```

   `mldr_call_guest_handler` (mldr) через `mldr_run_on_stack` переключает rsp
   на гостевой стек и зовёт `mldr_sw_entry` → `c->fn(c->arg)` = гостевой
   trampoline (libsystem_kernel). Хостовый бэктрейс в slf —
   `crash_debug_handler+0xa41` ← `_pthread_sigmask+0x50a` ←
   `pthread_signals_unblock_np+0x5bb`: сам дампер печатает изнутри
   host-доставки сигнала. В slf это доставка сигнала 65 (SIGDELIVERY-PRE
   signo=65, handler=валидный trampoline): прыжок случился на ГОСТЕВОМ стеке
   (mldr переключил rsp туда для доставки) в контексте доставки.
5. В slf-логе нет `dyld: Mapping` (grep = 0): даже попадись в окне гостевые
   рет-адреса, резолвить их нечем — единственный якорь libsystem_kernel.

### Чего не хватило, чтобы снять цепь прыжка (замером, не мнением)

- в базовом прогоне не был включён `DYLD_PRINT_SEGMENTS=1` — таблицы
  отображений нет;
- окно дампа (80 слов от rsp, `MLDR_STACK_DUMP_WORDS`) не дотягивает до
  кадров вызывающего кода над rbp;
- FP-chain обрывается на границе «доставка сигнала ↔ гостевой код»;
- два инструментированных повтора не воспроизвели эту смерть (см. таблицу
  N=3) — статистика для недетерминированной смерти требует большего N.

## Воспроизведение и проверка

Логи прогонов лежат в `$DARLING_BUILD_DIR/chrome-wl-scf-1.log` (28941 строка,
WRAPPER_RC=124, WRAPPER_DURATION=611s) и `chrome-wl-scf-2.log`. Базовый —
`chrome-wl-slf-1.log` (26089 строк). Команды проверки:

```sh
grep -n -m 5 'PROVENANCE git_head' $DARLING_BUILD_DIR/chrome-wl-scf-1.log
grep -n -m 3 'FATAL signal' $DARLING_BUILD_DIR/chrome-wl-scf-1.log
python3 $DARLING_SRC_DIR/build-freebsd/decode-crash.py \
    $DARLING_BUILD_DIR/chrome-wl-scf-1.log $DARLING_OVERLAY $DARLING_SRC_DIR/tests
```

Ожидание: `PROVENANCE git_head=aaffa6f72…`; `FATAL signal 10 (code=3)`; в
выводе decode-crash.py — цепь из раздела «Прогон 1» (`__platform_memmove+0xd3`
вверху, далее `___memcpy_chk`, `_load_png_image`, `-[NSImage initWithData:]`,
AppKit/Onyx2D/ImageIO).
