# CFT-SEGV-JUMP-CHAIN: попытка снять цепь прыжка rip=0x400000000 расширенным окном дампа

Контекст: `CFT-SEGV-CALLER-FRAMES.md` (предыдущий шаг — окно 80 слов, rbp−rsp=0x450,
кадры выше rbp терялись), `CFT-DLOPEN-FWSTAGE.md` / PLAN §8.5 (live-sway сценарий).
Задача этого шага — только снять цепь, не чинить.

## Статус

- Ветка `task/segv-jump-chain`; инструментация — коммит `7fed8f39`, док — коммит
  в этой же ветке (см. `git log`).
- Серия instrumented-прогонов: 6 из 6 завершены, sway жив после каждого.
- **Прыжок не воспроизводится под расширенным окном: 0 из 6 прогонов.**
  Полная таблица смертей N=9 — ниже (§Результат).

## Метод

### Инструментация (коммит 7fed8f39)

- `src/startup/mldr/crash_dump.h`: `MLDR_STACK_DUMP_WORDS` 80 → 256
  (rbp−rsp=0x450 ≈ 137 слов — старое окно не доставало до rbp).
- Второе окно от rbp: `MLDR_CALLER_DUMP_WORDS` = 128, строка заголовка
  `guest caller stack dump at rbp`
  (`src/startup/mldr/freebsd_syscall_trap.c`, crash-handler) — покрывает кадры
  вызывателей независимо от глубины текущего кадра.
- `build-freebsd/decode-crash.py`: лимит показа слов окна 40 → 160.
- Пересборка mldr (`build-freebsd/build-mldr-only.sh`) + sync установленной копии:
  md5 `b36cf521d35c23329ba220e1424763c9`;
  самотест `build-freebsd/crash-dump-selftest.sh` → PASS.

### Сценарий и серия

Тот же live-sway сценарий (`chrome-wl-run.sh`, CFT-DLOPEN-FWSTAGE): sway сессия,
Chrome For Testing (mac-x64), 600 c таймаут прогона, `DYLD_PRINT_SEGMENTS=1`.

Серия — `$DARLING_BUILD_DIR/segv-jump-chain-series.sh`: до 6 прогонов, ранний стоп
по `FATAL signal 11.*addr=0x400000000`, между прогонами health-check sway
(`swaymsg get_version`) с рестартом при смерти. Прогонам предшествовал коммит
инструментации, чтобы PROVENANCE каждого лога указывал на него
(`grep 'PROVENANCE git_head'` по содержанию, не по обещанию).

Хронометраж: смерть гостя наступает на t=38..105 c, но обёртка каждого прогона
дотягивает до таймаута (~615–632 c, `WRAPPER_RC=124`): crashpad-хелперы гостя
переживают его и доживают до timeout-репера. Серия — 6 × ~10.3 c мин ≈ 62 c мин,
фоном.

## Инструментация проверена на реальных смертях

Заголовки окон в `chrome-wl-sjc-1.log` (каскад из 4 вызовов crash-handler,
1536 строк `gstack+`):

```
27355:  guest stack dump at rsp=0x00007fffffdfdf50:
27614:  guest caller stack dump at rbp=0x00007fffffdfdf50:
27836:  guest stack dump at rsp=0x00007fffffdfdf50:
28093:  guest caller stack dump at rbp=0x00007fffffdfdf50:
28351:  guest stack dump at rsp=0x000028f2feea72a8:
28608:  guest caller stack dump at rbp=0x000028f2feea72f0:
28753:  guest stack dump at rsp=0x000028f1ac940d70:
29013:  guest caller stack dump at rbp=0x000028f1ac941fd0:
```

Покрытие по сравнению со старым циклом (та же смерть B, см. ниже): decode
разложил 160 слов (cap) против 40 у scf-1; кадры выше старого окна, которые
даёт именно rbp-окно — например (sjc-1, decode):

```
  stack ...  /System/Library/Frameworks/CoreFoundation.framework/.../CoreFoundation+0x1b4f2b ___NSBasicHashIPrimes+0x2bdb
  stack ...  /usr/lib/libxpc.dylib+0x241be                       GCC_except_table36+0xcc6
  stack ...  //Frameworks/Google+0x1e3a121                        ?
  stack ...  //Frameworks/Google+0x1ed2675                        ?
```

Кейс глубокой рамки: в каскаде sjc-1 есть вызов с rbp−rsp = 0xf60
(≈492 слова > 256 слов = 0x800): rsp-окно rbp НЕ достаёт, rbp-окно (заголовок
:29013) покрывает цепочку вызовов от rbp. Это ровно та избыточность, ради
которой второе окно вводилось: для прыжка rbp−rsp=0x450 оба окна перекрываются,
для глубоких кадров — rbp-окно остаётся единственным источником кадров вызывателя.

## Результат

### Прыжок

Прыжок (`FATAL signal 11 (code=1) at addr=0x400000000`, rip=0x400000000) —
единственный раз в 9 прогонах живого сценария суммарно: самый первый прогон
предыдущей серии (slf-1, ДО инструментации). В 6 инструментированных прогонах
этой серии — ноль повторов, включая 3 смерти без дампа-каскада (sjc-3, sjc-6).
Ранний стоп не сработал ни разу: серия прошла все 6 прогонов до конца.

**прыжок не воспроизводится под расширенным окном (0 из 6).**

### Таблица смертей, N=9

| # | лог | git_head | mldr | смерть | t, c | цитата |
|---|-----|----------|------|--------|------|--------|
| 1 | chrome-wl-slf-1.log | 7416fb18 | 8894896f | **A: ПРЫЖОК** SEGV rip=0x400000000 | 78 | `:25527 FATAL signal 11 (code=1) at addr=0x400000000` |
| 2 | chrome-wl-scf-1.log | aaffa6f7 | 8894896f | B: SIGBUS memcpy | 66 | `:27994 FATAL signal 10 (code=3) at addr=0x1bd0396bc0b3` |
| 3 | chrome-wl-scf-2.log | aaffa6f7 | 8894896f | C: SIGILL Chrome | 43 | `:27635 FATAL signal 4 (code=5) at addr=0x20b6a1b20698` |
| 4 | chrome-wl-sjc-1.log | 7fed8f39 | b36cf521 | B: SIGBUS memcpy | 53 | `:27266 FATAL signal 10 (code=3) at addr=0x28f1abcbc0b3` |
| 5 | chrome-wl-sjc-2.log | 7fed8f39 | b36cf521 | C: SIGILL Chrome | 52 | `:27480 FATAL signal 4 (code=5) at addr=0xbdd2c920698` |
| 6 | chrome-wl-sjc-3.log | 7fed8f39 | b36cf521 | D: SIGABRT | 105 | `:27066 FATAL signal 6 (code=65537) at addr=0x0` |
| 7 | chrome-wl-sjc-4.log | 7fed8f39 | b36cf521 | C: SIGILL Chrome | 41 | `:27635 FATAL signal 4 (code=5) at addr=0x25629f320698` |
| 8 | chrome-wl-sjc-5.log | 7fed8f39 | b36cf521 | C: SIGILL Chrome | 56 | `:27412 FATAL signal 4 (code=5) at addr=0x2ec963520698` |
| 9 | chrome-wl-sjc-6.log | 7fed8f39 | b36cf521 | E: MIG-таймауты, exit | 38 | `:27852 GUEST-EXIT pid=51833 status=0x5 t=38s` (без FATAL) |

Логи — в `$DARLING_BUILD_DIR/`; `WRAPPER_RC=124`, `WRAPPER_DURATION` 610–632 c
у всех. git_head/mldr в таблице сокращены; полные значения — в самих логах
(`PROVENANCE git_head=...`, `PROVENANCE mldr_build=...`, строки 2 и 4).

### Семейства

- **A. ПРЫЖОК (1/9)** — только slf-1, до инструментации. Цепь кадров не снята:
  повторов нет, снимать не с чего. Косвенных улик связи с B/C — см. ниже.
- **B. SIGBUS memcpy (2/9)** — scf-1, sjc-1: одна и та же смерть
  `__platform_memmove+0xd3` (SIGBUS, code=3, fault addr == rip), цепь вызова
  (decode, sjc-1):

  ```
  rip   __platform_memmove+0xd3
        ___memcpy_chk+0x4e
        _load_png_image+0x323                      (Onyx2D)
        _stbi_png_load_from_memory+0x50             (Onyx2D)
        -[O2ImageSource_PNG createImageAtIndex:options:]
        _CGImageSourceCreateImageAtIndex            (ImageIO)
        +[NSBitmapImageRep imageRepsWithData:]      (AppKit)
        -[NSImage initWithData:]                    (AppKit)
  ```

- **C. SIGILL (4/9)** — scf-2, sjc-2, sjc-4, sjc-5: один и тот же сайт кода.
  Доказательство одинакового сайта (scf-2 vs sjc-2): rip-смещение от базы
  сегмента __TEXT совпадает — `Chrome Framework __TEXT+0x95d0698` в обоих
  (регистры совпадают слово в слово с точностью до базы образа: rax, rdx, rdi,
  rbp, rsp, r8=0x4000, r10=0x4000 идентичны; rbx/rcx/rsi/r11 различаются
  только базой; слова стека — …698/…6a9/…6c6/…870). Смещения, названные в
  предыдущем доке против vmmap-базы, отличаются из-за другой опорной базы —
  сайт кода тот же. Символов в Chrome Framework нет (nm не даёт имён на этом
  участке — `?`).
- **D. SIGABRT (1/9)** — sjc-3: гость вызвал abort сам (decode:
  `___simple_abort → _sys_kill`, стек в mach_msg-обмене), t=105 c.
- **E. MIG-таймауты (1/9)** — sjc-6: 369 × `[migprobe] recv-fail
  mr=0x10004005`, гость завершился сам (`GUEST-EXIT status=0x5`, t=38 c),
  crash-handler не вызывался — дампа нет. Единственная смерть без дампа.

### Наблюдения (не починка)

- Доминирующие смерти — B и C (6 из 9): обе на одном сценарном пути — декод
  PNG-иконки в AppKit (B: прямая цепь PNG→memcpy; C: SIGILL в malloc-zone коде
  Chrome с тем же низкоуровневым контекстом). Прыжок A мог быть третьей
  проекцией той же гонки (порча памяти в том же пути), но 6 повторов под
  инструментацией его не дали — либо реже 1/6, либо зависит от состояния,
  которого нет в этой серии.
- Прыжок — событие ~1/9 по имеющейся выборке; для его поимки с окном 256+128
  слов нужны либо десятки прогонов, либо триггер-условие. Это решение за
  следующим шагом (голова), не за этим.
- Расширенное окно никак не влияет на поведение гостя (меняет только запись
  дампа), так что «не воспроизводится» — свойство события, не окно-артефакт.

## PROVENANCE

В каждом логе серии (строки 2 и 4):

```
PROVENANCE git_head=7fed8f39a741c1400172394c538f240e1d742183 overlay_appkitextras=ad457519...
PROVENANCE mldr_build=b36cf521d35c23329ba220e1424763c9 darlingserver_build=b6b6b8cde...
```

mldr `b36cf521` собран из `7fed8f39` на этой машине; установленная копия
синхронизирована (md5 совпадает). Старые логи (slf-1, scf-1, scf-2) —
предыдущей серии, их PROVENANCE в таблице.

## Repro

```sh
export PATH=/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin
export DARLING_SRC_DIR=<путь к исходникам>
export DARLING_OVERLAY=<путь к overlay>
export DARLING_BUILD_DIR=<путь к build>
cd "$DARLING_SRC_DIR" && sh build-freebsd/build-mldr-only.sh        # b36cf521
sh "$DARLING_SRC_DIR/build-freebsd/crash-dump-selftest.sh"           # PASS
sh "$DARLING_BUILD_DIR/segv-jump-chain-series.sh"                    # серия 6×600 c
python3 "$DARLING_SRC_DIR/build-freebsd/decode-crash.py" \
  "$DARLING_BUILD_DIR/chrome-wl-sjc-1.log" "$DARLING_OVERLAY" \
  "$DARLING_SRC_DIR/tests"                                           # разбор смерти
```

Серия пишет `$DARLING_BUILD_DIR/segv-jump-chain-series.log` (RUN N start/end,
sway health, SERIES-EXIT) и per-run логи `chrome-wl-sjc-N.log`.
