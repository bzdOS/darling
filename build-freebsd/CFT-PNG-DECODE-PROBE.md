# CFT-PNG-DECODE-PROBE: смерть B (SIGBUS memcpy) — минимальный повтор и побайтовое доказательство причины

Контекст: `CFT-SEGV-JUMP-CHAIN.md` (смерть B, 2/9 в Chrome-сценарии), наряд —
смаппить `_load_png_image+0x323` на исходник, снять минимальный повтор на
харнесе `probes/imageio-run.sh` (N=5), задокументировать гипотезу. Починка —
не этот шаг.

## Статус

- Ветка `task/png-decode-probe`; инструментальная часть — коммит `dce283eda`
  (генератор сценарных PNG + расширение probe), док — коммит поверх.
- **B воспроизводится в минимальном харнесе вне Chrome: 6/6 прогонов +
  контроль 1/1.** Гость умирает на t=6–12 c, до первой строки вывода probe.
- Причина установлена до уровня байтов (§Причинная цепь): нативные враперы
  `usr/lib/native/libpng.dylib` возвращают вызывающему **адрес нативной
  функции вместо результата её вызова**. PNG-данные до libpng вообще не
  доходят: «row_bytes» и «row_pointers» — это адреса `png_get_rowbytes` /
  `png_get_rows` из хостовой `libpng16.so`.

## Сайт смерти: маппинг на исходник

Установленный Onyx2D (`$DARLING_OVERLAY/System/Library/PrivateFrameworks/Onyx2D.framework/Versions/A/Onyx2D`,
md5 `07e3996f40e916840c7c0b24197ba527`), `_load_png_image` на `0x2e280`
(`nm -n`). Крэш-кадр `Onyx2D+0x2e5a3` = `_load_png_image+0x323` — возврат
после `call 0x5c8e8` (стаб → lazy ptr `0x763f0` → `___memcpy_chk`,
подтверждено `llvm-otool -Iv`).

Цепь кадров (лог прогона, `imageio-probe-1203-181942.log:174-180`):

```
libsystem_platform.dylib+0x70b3     __platform_memmove+0xd3
libsystem_c.dylib+0xaf56e           ___memcpy_chk+0x4e
Onyx2D+0x2e5a3                      _load_png_image+0x323
Onyx2D+0x2e740                      _stbi_png_load_from_memory+0x50
Onyx2D+0x2e9db                      -[O2ImageSource_PNG createImageAtIndex:options:]+0x7b
ImageIO+0x9dd                        _CGImageSourceCreateImageAtIndex+0x2d
```

Дизасм ветки (адрес ↔ строка `src/external/cocotron/Onyx2D/O2ImageSource_PNG.m`):

| адрес | вызов | строка |
|-------|-------|--------|
| 0x2e2ba | `png_create_read_struct` | :99 |
| 0x2e2d7 | `png_create_info_struct` | :107 |
| 0x2e31d | `png_set_read_fn` | :120 |
| 0x2e32b | `png_set_sig_bytes` | :124 |
| 0x2e343 | `png_read_png` (transforms `0x2055` = STRIP_16\|SHIFT\|PACKING\|EXPAND\|GRAY_TO_RGB) | :126 |
| 0x2e352/0x2e373/0x2e391 | `png_get_channels` / `png_get_image_width` / `png_get_image_height` | :128-130 |
| 0x2e3af | `png_get_rowbytes`, `movl %eax,-0x74(%rbp)` — усечение до `unsigned int` | :133 |
| 0x2e3f9-0x2e404 | `imull` + `malloc` | :137 |
| 0x2e46a | `png_get_rows` | :144 |
| 0x2e49c | `cmpl $0x3,nb_comp; jne 0x2e56d` | :147 |
| 0x2e4a6-0x2e566 | пиксельный цикл (nb_comp==3) | :149-156 |
| **0x2e56d-0x2e5a3** | **memcpy-ветка (nb_comp!=3)** | **:157-159** |

Крэш-сайт — `O2ImageSource_PNG.m:159`:

```objc
memcpy(*outData + (row_bytes * i), row_pointers[i], row_bytes);
```

Дизасм (ветка целиком, стек-слоты: `-0x30`=*outData, `-0x68`=nb_comp,
`-0x6c`=width, `-0x70`=height, `-0x74`=row_bytes, `-0x80`=row_pointers,
`-0x84`=i):

```
000000000002e56d  movq  -0x30(%rbp), %rax
000000000002e571  movq  (%rax), %rdi           ; rdi = *outData
000000000002e574  movl  -0x74(%rbp), %eax      ; row_bytes
000000000002e577  imull -0x84(%rbp), %eax      ; * i
000000000002e57e  movl  %eax, %eax             ; 32-битное усечение
000000000002e580  addq  %rax, %rdi             ; dst
000000000002e583  movq  -0x80(%rbp), %rax
000000000002e587  movslq -0x84(%rbp), %rcx
000000000002e58e  movq  (%rax,%rcx,8), %rsi    ; rsi = row_pointers[i]
000000000002e592  movl  -0x74(%rbp), %eax
000000000002e595  movl  %eax, %edx             ; rdx = row_bytes (len)
000000000002e597  movq  $-0x1, %rcx            ; chklen
000000000002e59e  callq 0x5c8e8                # ___memcpy_chk
000000000002e5a3  jmp   0x2e5a5                # +0x323 — сайт смерти
```

`rdx` — это именно len memcpy: `___memcpy_chk+0x4e` (`libsystem_c.dylib:0xaf56e`)
перезагружает len в `rdx` перед `call _memcpy`; краш — на первой итерации
байтового цикла `__platform_memmove` (`movb (%rax),%cl` на `0x70b3`),
до кобблера `rdx`.

## Минимальный повтор: N=6 + контроль

Харнес `probes/imageio-run.sh` (живой гость, staging Onyx2D/ImageIO/AppKit),
probe декодирует: сценарную иконку Chrome (32×32 8-bit RGBA, 2018 байт,
sha256 `ae841ee4…`) и сгенерированный 1024×1024 RGBA через
`CGImageSourceCreateImageAtIndex` и `-[NSImage initWithData:]`, затем
встроенный 4×3 PNG. `imageio-png-gen.sh` генерит хедер в build-директорию.

Все прогоны — одна и та же смерть (сигнатура `FATAL signal 10 (code=3)`,
fault addr == rip):

| # | лог | rsi (=rax) | rdx | t, c |
|---|-----|-----------|-----|------|
| 1 | imageio-probe-1203-181042.log | `0x0fff8548e5894855` | `0x29f36300` | 12 |
| 2 | imageio-probe-1203-181310.log | `0x0fff8548e5894855` | `0x28cac300` | ~10 |
| 3 | imageio-probe-1203-181321.log | `0x0fff8548e5894855` | `0x2b116300` | ~10 |
| 4 | imageio-probe-1203-181331.log | `0x0fff8548e5894855` | `0x25d1d300` | ~10 |
| 5 | imageio-probe-1203-181341.log | `0x0fff8548e5894855` | `0x29711300` | ~10 |
| 6 | imageio-probe-1203-181942.log (git_head=`dce283eda`) | `0x0fff8548e5894855` | `0x28f05300` | 6 |
| ctrl | imageio-probe-1203-181645.log | `0x0fff8548e5894855` | `0x2964f300` | ~10 |

Контроль — прогон 181645: хедер сценариев убран (guard `[ -d ]` в
imageio-run.sh), компилируется ровно старый probe с одним встроенным 4×3
PNG. Тот же сайт, тот же мусор.

Крэш-смерти Chrome-сценария (из `CFT-SEGV-JUMP-CHAIN.md`, N=9):

| лог | rsi | rdx |
|-----|-----|-----|
| chrome-wl-scf-1.log:27993-28009 | `0x0fff8548e5894855` | `0x2b04d300` |
| chrome-wl-sjc-1.log:27265-27280 | `0x0fff8548e5894855` | `0x2a97e300` |

Три инварианта по всем 8 наблюдениям (6 харнес + контроль + 2 Chrome,
разные ASLR, разные процессы, разные бинарники):

1. `rsi = rax = 0x0fff8548e5894855` — **байт-в-байт во всех 8**.
2. `rdx` меняется от прогона к прогону, но всегда в 0x25d1d300–0x2b116300
   и **всегда ≡ 0x300 (mod 0x1000)**.
3. `rcx = rsi+1`, `rdi` (dst) — валидная выровненная аллокация.

Смерть — на ПЕРВОМ декоде (иконка, через CGImageSourceCreateImageAtIndex):
строк SCEN-R в логах нет вообще. И 4×3 (контроль), и 32×32, и 1024×1024
падают одинаково — **триггер не в содержимом PNG**.

## Причинная цепь (доказано по байтам)

Гипотеза «мусор приходит из png_info» неверна — мусор приходит из самого
механизма нативных враперов.

**1. Врапер возвращает адрес функции.** `usr/lib/native/libpng.dylib`
генерируется `build-native-wrappers.sh` из `src/libelfloader/wrapgen/wrapgen.cpp:269-275`:

```c
void* sym() {
    __asm__(".symbol_resolver _sym");
    return _elfcalls->dlsym_fatal(lib_handle, "sym");
}
```

Дизасм подтверждает: `_png_get_rowbytes` на `0x1730` — это
`mov _elfcalls,%rax; mov 0x48(%rax),%rax` (слот `0x48` = `dlsym_fatal`,
`elfcalls.h:39`), `mov _lib_handle,%rdi; leaq "png_get_rowbytes",%rsi;
callq *%rax; ret`. Аргументы вызова (png_ptr, info_ptr) затираются;
результат — адрес нативной `png_get_rowbytes`. Расчёт на то, что
`.symbol_resolver` заставит dyld один раз вызвать резолвер и
перебиндить вызовы напрямую на нативную функцию.

**2. Dyld не «прокручивает» резолвер.** libpng.dylib собран с
`LC_DYLD_INFO_ONLY` (export trie) — грузится через
`ImageLoaderMachOCompressed`. Trie экспортирует:

```
$ llvm-objdump --macho --exports-trie libpng.dylib
0x00001730  _png_get_rowbytes
0x00001760  _png_get_rows
```

— **обычные экспорты без флага `EXPORT_SYMBOL_FLAGS_STUB_AND_RESOLVER`**
(комментарий в `ImageLoaderMachOCompressed.cpp:547-561`: с этим флагом dyld
вызывает резолвер и биндит на его результат). `N_SYMBOL_RESOLVER`, который
cctools `as` ставит в `n_desc` (`cctools/as/read.c:3027`), в trie не
попадает; в dyld обработка `N_SYMBOL_RESOLVER` отсутствует целиком —
`ImageLoaderMachOClassic::exportedSymbolAddress` (dyld `:921`) возвращает
`sym->n_value`, флаг `runResolver` игнорирует. Ссылка из Onyx2D биндится на
тело резолвера, каждый вызов исполняет его — и возвращает адрес.

**3. Побайтовое совпадение.** Хостовая `libpng16.so` (FreeBSD-порт,
`libpng16.so.16.57.0`):

```
png_get_rowbytes  vaddr=0x17300  байты: 55 48 89 e5 48 85 ff 0f 94 c0 ...
png_get_rows      vaddr=0x17320  байты: 55 48 89 e5 48 85 ff 0f 94 c0 ...
```

- Первые 8 байт обеих функций (push rbp; mov rbp,rsp; test rdi,rdi; …) как
  LE-u64 = **`0x0fff8548e5894855`** — тот самый «детерминированный мусор»
  rsi из всех 8 смертей. `row_pointers = &native_png_get_rows`;
  `row_pointers[0]` (i=0) — чтение первого кворта кода как указателя.
- `png_get_rowbytes` лежит на смещении `0x17300` в .so → младшие 12 бит
  адреса всегда `0x300`; база .so скользит по ASLR нативной стороны →
  `rdx = (unsigned)&png_get_rowbytes` = 0x25d1d300…0x2b116300. Нативные
  либы читаются в адресном пространстве гостя напрямую (elfcalls-мост),
  поэтому чтение `row_pointers[0]` не падает — падает последующий memcpy
  из получившегося псевдо-указателя.

**4. Всё сходится в :159.** `memcpy(*outData + row_bytes*i, row_pointers[i],
row_bytes)` = `memcpy(валидный dst, 0x0fff8548e5894855, ~700 МБ)` → SIGBUS
на первом чтении src в `__platform_memmove+0xd3`. Поскольку врапер
возвращает адрес для КАЖДОГО png_*-вызова, реальная libpng не исполняется
вообще — декод не доходит ни до одной строки PNG (включая
`png_create_read_struct`: «png_ptr» — тоже адрес функции).

## Что НЕ причина (проверено/исключено)

- stride/interlace/16-bit/переполнение `imull row_bytes*height` —
  арифметика цикла самосогласована; фолт — ЧТЕНИЕ мусорного src, не запись
  за dst. 32-битное усечение row_bytes — только маска, под которой виден
  адрес функции.
- содержимое PNG — контроль на 4×3 падает так же;
- нативная libpng (сломанный zlib, порча png_info) — она не вызывается;
- сама шим-библиотека как код — тело резолвера работает как написано;
  дефект — в контракте между wrapgen и dyld (trie без resolver-флага).

## История вопроса

- `PLAN.md:69` (раздел про libwayland): «каждая функция вызывает
  `__elfcalls.dlsym_fatal` … но не вызывает резолвнутую функцию — просто
  возвращает указатель на неё как результат» — тот же механизм, известен
  для wayland-враперов.
- `a18a3c739` (17.11): «The real ImageIO crashes with SIGBUS in the PNG
  decoder» — реальный ImageIO тогда выведен из дефолта (стаб-генератор),
  gate `STAGE_GATE_IMAGEIO_RUN` выключен. Записей о когда-либо прошедшем
  `IMAGEIO-DECODE pass` в дереве нет.
- Текущий overlay несёт **реальный** ImageIO (21288 байт, 16 символов,
  `CGImageSourceCreateImageAtIndex` на `+0x9b0`, собран 2.12) — с ним
  крэш активен для любого потребителя: probe и Chrome-сценарий падают
  на одном сайте (см. таблицы). Смерть B Chrome-серии = этот же дефект.
- Замечание для головы: тот же wrapgen строит ВСЕ нативные шимы
  (`build-native-wrappers.sh`) — любой гость, линкующий их напрямую,
  получает адреса вместо результатов. Дефект не специфичен для PNG.

## PROVENANCE

Строки 1–3 каждого лога прогона (grep'аются по содержанию):

```
PROVENANCE git_head=dce283eda34e6d1903700ff4fe7446c8d5262f55 onyx2d_overlay=07e3996f40e916840c7c0b24197ba527
PROVENANCE PNG-GEN icon=product_logo_32 icon_n=2018 icon_sha256=ae841ee4a539c13ac00e29c6e0f85369f2e280b22659a876093bd61cd34be172
PROVENANCE PNG-GEN big_n=44709 big_sha256=52fb6cd63e3e7eed17bdde908d79b9055303554ea330ea9247ade4342df8323b
```

Прогоны 1–5 сделаны с незафиксированной инструментальной частью при
`git_head=9e80ad4dc` (в таблице указан только rdx/rsi — сигнатура от
исходников probe не зависит); прогон 6 — с закоммиченным `dce283eda`.
Логи — в `$DARLING_BUILD_DIR/`. Host libpng: `libpng16.so.16.57.0`
(порты, не коммитится).

## Repro

```sh
export PATH=/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin
export DARLING_SRC_DIR=<src> DARLING_OVERLAY=<overlay> DARLING_BUILD_DIR=<build>
sh build-freebsd/build-bundle-principal-class-test.sh   # один раз: sdk-flat
sh build-freebsd/probes/imageio-run.sh 90               # ~10 c, поднимает гостя сам
grep -a 'FATAL signal\|Onyx2D+0x2e5a3\|PROVENANCE' "$DARLING_BUILD_DIR"/imageio-probe-*.log
```

Ожидание: `FATAL signal 10 (code=3)` + кадр `Onyx2D+0x2e5a3`,
`rsi=0x0fff8548e5894855`, `rdx=0x2??????300`. Воспроизводимость 6/6.
