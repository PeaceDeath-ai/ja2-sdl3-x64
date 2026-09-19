# JA2 1.13 → SDL3 — ГЛАВНЫЙ ПЛАН РЕВОРКА

> Этот документ — **единый источник правды для всех моделей (LLM), работающих с этим репо**.
> Цель: мигрировать рендер с DirectDraw (DD) на SDL3, перейти на x64/C++20 и не сломать игру.
> Это **третья попытка**. Предыдущие две собрались, но картинка не выводилась, потому что
> не было диагностики. **Поэтому правило №1: снабжать каждый шаг маркерами и логами.**

---

## 0. Что мы делаем и почему уже дважды не получалось

### Цель
- Заменить весь DirectDraw-бэкенд (ddraw.lib, `sgp/video.cpp`, `vsurface.cpp`, блендеры в
  `vobject_blitters.cpp`) на **SDL3** (stable на 2H2026 — 3.4.x).
- Получить **x64 + C++20** (текущее дерево: **WIN32/x86 + C++17**).
- Игра должна **работать идентично**: палитра (8/16/32 bpp), colorkey, colormod,
  dirty-rect/полный рефреш, V-sync, windowed/fullscreen, мышь, шрифты, Blink/Smacker-ролики.

### Почему предыдущие две попытки упали
Оба раза СиР собирался (компиляция+линк проходили), но окно показывало **пустую/чёрную
картинку или вообще ничего**. Без debug-консоли и трассировки кадров невозможно было понять,
где теряется рендер: в `InitVideoManager`, при первом blit, при flip, или игра вообще не
доходила до первого кадра. **Решением стал сквозной лог с первого же такта процесса.**

### Третья попытка — тактика
1. **Сначала диагностика существующего DD-рендера** (этот этап) — консоль показывает всё:
   `WinMain → инициализация SGP → video init → surfaces → первый кадр → сектора A9`.
   Мы понимаем полный lifecycle кадра до того, как трогаем рендер.
2. **Потом миграция по шагам** — каждая подсистема получает маркеры и проверяется отдельно.
3. **Затем x64/C++20** — перевод формата сборки.

---

## 1. Как использовать этот документ

- Что бы ты ни делал — **сначала прочти `PLAN.md` целиком** и `ARCHITECTURE.md` (если появится).
- Следуй разделу «Сборка» ниже (иначе соберёшь не то).
- Добавляй/меняй код **только с маркерами** (см. раздел «Маркеры»). Комментируй по-русски или
  по-английски — всё равно, но маркеры и комментарии обязательны.
- Не откатывай диагностику: она переключается `DEBUG_CONSOLE` в ini и на релиз влияет только
  параметром из настроек.

---

## 2. Сборка (важно!)

Ядро — **MSVC (x86 сейчас, x64 позже)**. Предсеты живут в `CMakeUserPresets.json` (gitignored):

| Пресет | BinaryDir | Примечание |
|---|---|---|
| `msvc-debug-ja2` | `build/msvc-debug-ja2` | Debug x86 — **основной для отладки** |
| `msvc-relwithdebinfo-ja2` | `build/msvc-relwithdebinfo-ja2` | релиз x86 |

Никогда не вызывай `cmake`/`ninja` напрямую: окружение VS нужно из скрипта-обёртки:

```bat
:: вся сборка через обёртку (vcvarsall x86)
cmd /c "C:\Users\eugen\AppData\Local\Temp\opencode\ja2-vs-env.cmd cmake --build build/msvc-debug-ja2 --target JA2"
```

Пример полной пересборки после правки кода:

```bat
cmd /c "C:\Users\eugen\AppData\Local\Temp\opencode\ja2-vs-env.cmd cmake --build build/msvc-debug-ja2 --target JA2"
```

Исполняемый файл собирается в `gamedir/JA2.exe` (не в build/!). Рабочая директория при запуске
— корень `gamedir`, там же `Ja2.ini` и `vfs_config.JA2113.ini`.

---

## 3. Диагностика (этап 1, текущий)

### Переключатель DEBUG_CONSOLE

Добавлен ключ в `gamedir/Ja2.ini`, секция `[Ja2 Settings]`:

```ini
; Показать debug-консоль (AllocConsole) с маркерами lifecycle-рендера. Для отладки TRUE, для релиза FALSE.
DEBUG_CONSOLE = TRUE
```

Механика:
- `sgp/DebugConsole.{h,cpp}`: `AllocConsole`, перенаправление `stdout/stderr` в `CONOUT$`,
  затем все `DBGC(...)`-макросы пишут **и в консоль, и в файл** `gamedir/debug_console.log`.
- Читается в **`sgp.cpp WinMain` первой строкой** — до `InitializeStandardGamingPlatform`.
- Требование: дебаг должен легко выключаться. **Не хардкодь `AllocConsole` в WinMain** —
  только под флагом из ini.

### КРИТИЧНО: логи живут без DD (это и есть цель инструментирования)

Файл `debug_console.log` — **основной** и единственный обязательный сток. Окно
`AllocConsole` — лишь живое зеркало. Правило работает на будущее: когда мы выдернем
DirectDraw и передадим рендер SDL3, окно может вовсе не создаться (или создаться, но
картинки не будет) — **файл всё равно обязан писать с первой строки**. Проверка:
в `DebugConsole.cpp` разделены `g_Enabled` (мастер-флаг, управляет файлом) и
`g_ConsoleOn` (успех AllocConsole, управляет только окном). Ломать эту инвариантность нельзя.

### Макросы-маркеры (обязательно к использованию)

Заголовок `sgp/DebugConsole.h`:

```cpp
DBGC(уровень, "текст", args...);            // консоль + debug_console.log
DBGC_SNAPSHOT("rev=NNN");                    // метка версии/позиции, искать по ней в логе
```

Форматы строк — обычный `printf`-стиль. Уровни:
- `0` — ключевые этапы (WinMain, все Init-*, первый кадр, смена экрана, EnterSector).
- `1` — подшаги (surface create, flip, blit, colormod).
- `2` — детальный кадровый трейс (не спамить чаще, чем раз в кадр).

### Что обязательно маркируется (чек-лист)

| Событие | Файл / функция | Пример маркера |
|---|---|---|
| Старт процесса | `sgp/sgp.cpp WinMain` | `DBGC(0,"[BOOT] WinMain enter")` |
| Все «Initializing ... Manager» | `sgp/sgp.cpp InitializeStandardGamingPlatform` | `[SGP] Video Manager init` |
| Window class + CreateWindow | `sgp/video.cpp InitializeVideoManager` | `[VID] window created hwnd=%p` |
| DirectDrawCreate / coop level / SetDisplayMode | там же | `[VID] coop=%d mode=%dx%d` |
| Primary surface / backbuffer / framebuffer | там же | `[VID] primary=%p back=%p frame=%p` |
| LockFrameBuffer / unlock | там же | `[VID] framebuffer locked pitch=%d` |
| Первый кадр / презент | `sgp/video.cpp RefreshScreen` (блt/flip) | `[VID] present frame=%u blit/ flip` |
| Смена экрана | `Ja2/gameloop.cpp SetCurrentScreen/HandleNewScreenChange` | `[SCR] -> %d (%S)` |
| Загрузка сектора | `Strategic/strategicmap.cpp EnterSector`, `TileEngine/worlddef.cpp LoadWorld` | `[SECTOR] A9 enter` / `[SECTOR] map=%s loaded` |

Именно эти маркеры позволяют по одному файлу `debug_console.log` ответить: **игра дошла до
первого кадра или нет, и если нет — на каком шаге умерла или молчит.**

---

## 4. Анатомия текущего DD-рендера (что заменяем)

Ключевые объекты (все в `sgp/video.cpp`, статики файла):
- `gpDirectDrawObject` — `IDirectDraw2` (через QueryInterface).
- `gpPrimarySurface` — `IDirectDrawSurface2` (окно в windowed, flip-chain в fullscreen).
- `gpBackBuffer` — вторичный буфер.
- `gpFrameBuffer` — оффскрин «3D», то, что в оригинале было surface для геометрии;
  рендер рисует в него, потом копирует в backbuffer и в primary.

Поток кадра (примерный, по коду):
1. `GameLoop()` в `Ja2/gameloop.cpp` рисует в `gpFrameBuffer` (blitters в `vobject_blitters.cpp`,
   тексты — `Font.cpp`, спрайты — `vsurface.cpp`).
2. `vsurface.cpp` переносит frame → backbuffer (три dirty-region регионов и full-screen refresh).
3. `video.cpp RefreshScreen`:
   - windowed: `IDirectDrawSurface_Blt(primary ← backbuffer, rcWindow)` (+clipper), V-sync = WAIT.
   - fullscreen: `IDirectDrawSurface_Flip(primary)`, затем при scroll копирует primary → backbuffer.
4. Mouse: рисуется на backbuffer/primary в `RefreshScreen` (сохранение/восстановление фона курсора).

Все колоризационные приёмы (colormod, правильный палитровый blit, 15/16/24/32 bpp конвертации)
живут в `vobject_blitters.cpp` (`Blt8to8`, `Blt8to16`, `Blt16to8`, ...). Это самый сложный файл —
потребуется перенос на SDL3 texture/palette или CPU-блендеры поверх `SDL_Surface`.

---

## 5. План миграции на SDL3 (этап 2)

Делается **после** закрытия этапа 1 (полный трейс до A9 на DD).

1. **Подключить SDL3 в CMake** (как stracciatella: `find_package(SDL3 REQUIRED CONFIG)`,
   link `SDL3::SDL3-shared`). Сначала оставить DD параллельно, за флагом `USE_SDL3_RENDER`.
2. **Замена `InitializeVideoManager`**: SDL3 создаёт окно (`SDL_CreateWindow`) и рендерер
   (`SDL_CreateRenderer`, акселерируемый) **вместо** DD-части, **не трогая** остальной lifecycle.
   Маркеры `[VID]` продолжают работать — сравниваем.
3. **Строим мост «frame buffer → SDL texture»**: раз в кадр `SDL_UpdateTexture`/`SDL_LockTexture`
   из `gpFrameBuffer` (мы сохраняем software-рендер в память, а выводим через SDL). Это даёт
   картинку даже при самых грубых ошибках — синхронно с маркерами.
4. **Переезд blitters**: сначала использовать `SDL_ConvertPixels` для palette→RGB, потом собрать
   свои `Blt*` поверх `SDL_Surface` или уйти на 32-bit внутренний буфер. Обязательно бенч.
5. **Мышь/окно/шрифты/V-sync** — нативные SDL3-функции, заменяя Win32-вызовы.
6. **Сборка x64 + C++20**: переписать `CMakeUserPresets.json` и cmake-флаги (см. следующий раздел).

### Что НЕ делать
- **Не копировать код ja2-stracciatella**: там ванильный JA2 + свой рендер, и он уже на SDL3
  (PR #2386/#2387, merged 31 авг 2026) — но это другой код, мы работаем от 1.13-кода.
- Не переписывать сценарий на отдельный поток кадров — JA2 рисует в главном потоке.
- Не выбрасывать software-палитру из памяти до конца миграции — без неё сломаются лица в
  интерфейсе и full-color-переходы.

---

## 6. Переход на x64 / C++20 (этап 3)

- C++17 → C++20: поменять в корневом `CMakeLists.txt`:
  `set(CMAKE_CXX_STANDARD 20)` (сейчас строка 21: `set(CMAKE_CXX_STANDARD 17)`).
- x64: `vcvarsall x64`, пресеты с архитектурой x64. Учесть:
  - RakNetLibStatic.lib статический, собран под CRB — при x64 нужна своя сборка RakNets;
  - `fmodvc.lib` (sgp) и `libexpatMT.lib` — проверить наличие x64-вариантов;
  - asan/`AddressSanitizer.cmake` и `cmake/Warnings.cmake` — см. комментарии в самих файлах.
- Прогнать `--target JA2` локально и полный трейс до A9 (маркеры должны совпадать, кроме
  `[BOOT]` — проверить, что консоль ставится и в x64).

---

## 7. Что уже сделано (журнал работ)

- `M0` baseline — коммит `119b070c5` (исправления Warnings.cmake/tools), запушен в
  `origin/sdl3-x64`.
- Игровой smoke-тест на DD: доходя до A9 (IMP «Testo», 2 сейва), чистый Alt+X.
- Исследование вариантов: выбран SDL3 (прецедент ja2-stracciatella; SDL2 — maintenance-режим,
  GLFW/Raylib/Sokol — нет палитры/colorkey first-class; native Vk разжевывать рано).
- `M1` (не коммичен): debug-консоль `DEBUG_CONSOLE` + `DEBUG_CONSOLE_LEVEL` в `gamedir/Ja2.ini`,
  `sgp/DebugConsole.{h,cpp}`, DBGC-маркеры в `sgp.cpp`, `video.cpp`, `gameloop.cpp`,
  `strategicmap.cpp` (EnterSector), `TileEngine/worlddef.cpp` (LoadWorld).
- Smoke-тест `M1` (20 с, DEBUGCONSOLE=TRUE): `[BOOT] WinMain enter` → `[VID] window created`
  → `[VID] InitializeVideoManager OK` (16 bpp) → **`[VID] FIRST PRESENT`** → `[SCR]` 4→23→4→15.
  **DD-пайплайн подтверждён до первого презента.**
- SDL3 3.4.16 подключён: исходники в `ext/sdl/SDL3-3.4.16`, статик-сборка SDL3-static
  под x86/MSVC прошла (270 объектов, `build/sdl3-test/SDL3-static.lib`). Рендереры:
  d3d/d3d11/d3d12/gpu/ogl/ogl_es2/vulkan доступны. Следующий шаг — add_subdirectory
  в главный CMakeLists и замена ddraw.lib на SDL3-static.
- Полный трейс `M1` до A9 (248 строк, ~140 c, Testo, сейвы из прежнего прогона + событие «сдача в плен»):
  - `EnterSector(x=9,y=1,z=0) -> map A9` на +52218 мс (frame~2500); `LoadWorld('A9.DAT')` +53921 мс.
  - Тактика: 64 кадра ≈ 547 мс → ~117 fps steady, стагов нет; паузы >1.2 с только на загрузках/интро.
  - Плен: `5→14(MSG_BOX)→5` на +117.5..+128 c — переключения чистые.
  - Выход Alt+X: `[BOOT] message loop ended` → `ShutdownVideoManager`. Чистый, без краша.
  - **Вердикт: DD-цепочка init→surface→present→screen→sector не рвётся ни разу.**
  Это эталон, с которым сверяем SDL3: на нём лог обязан показать все звенья, а если
  картинка пропадёт — звено порыва видно сразу.
- SDL3 3.4.16 подключён в главный CMakeLists: `add_subdirectory("ext/sdl/SDL3-3.4.16")` идёт
  **до** `add_compile_definitions(CINTERFACE ...)` (иначе падает сборка GameInput/DirectSound COM);
  опции `SDL_SHARED=OFF, SDL_STATIC=ON`; `SDL3::SDL3-static` линкуется в `JA2_sgp` параллельно
  `ddraw.lib` (обнулится после миграции video-слоя). Полная пересборка 302/302, smoke 12 с —
  DD-цепочка не порвана: `[VID] window created` → `INIT OK (16bpp)` → `FIRST PRESENT` → present-кадры.
- [Текущий этап] SDL3-миграция: замена слоя рендера в `sgp/video.cpp` + `vsurface/vobject`
  при сохранении маркерной цепочки. Детали — в разделе «План миграции».

## 8. Правила веток и коммитов

- Рабочая ветка `sdl3-x64`; `origin` — наш приватный репо (`https://github.com/PeaceDeath-ai/ja2-sdl3-x64.git`).
- Коммит/пуш — **только по явной команде пользователя**.
- Сообщения коммитов — лаконичные, по-английски: `M1: debug console + markers`.
- Никогда не коммитить секреты (токены/дампы), `debug_console.log`, `gamedir/Data` (лицензия),
  `build/`.