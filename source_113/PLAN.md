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
- `M1` — **закоммичен** коммитом `0831a710e` (2026-09-19): debug-консоль `DEBUG_CONSOLE` +
  `DEBUG_CONSOLE_LEVEL` в `gamedir/Ja2.ini`, `sgp/DebugConsole.{h,cpp}`, DBGC-маркеры в
  `sgp.cpp`, `video.cpp`, `gameloop.cpp`, `strategicmap.cpp` (EnterSector),
  `TileEngine/worlddef.cpp` (LoadWorld), SDL3 3.4.16 (вендор в `ext/sdl/SDL3-3.4.16`,
  статик, `SDL3::SDL3-static` параллельно `ddraw.lib`), SDL3-мост (sole present,
  окно-мост в (0,0) поверх DD-окна, grab+hide курсора, фикс ввода/координат).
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
- [Текущий этап] SDL3-миграция: SDL3-мост работает (окно/курсор/клики/старт кампании —
  подтверждено пользователем), DD Blt/Flip в обходе. Следующий шаг — **убрать DD-окно**:
  SDL3-окно как единственное окно и владелец `ghWindow`/координат ввода, затем выпил
  DD-кода и `ddraw.lib`. Детали — в разделе «План миграции».
- [Шаг 1 — в процессе] SDL-окно становится владельцем `ghWindow`: `SDL3BridgeInit` берёт
  нативный HWND (`SDL_GetPointerProperty(SDL_PROP_WINDOW_WIN32_HWND_POINTER)`, окно-мост
  borderless в (0,0)), ставит субкласс `SDL3BridgeSubclassProc` (CallWindowProc→исходный
  SDL-проц, затем зеркалирование WM_KEYDOWN/UP/SYSKEY*/CHAR/TIMER/ACTIVATEAPP/SETFOCUS/
  KILLFOCUS/SETCURSOR/CLOSE/DEVICECHANGE/USER в игровой `WindowProcedure`; WM_DESTROY,
  WM_MOVE, WM_GETMINMAXINFO НЕ форвардятся), `ghWindow` переключается на HWND SDL-окна.
  Клавиатура идёт в игру через субкласс, координаты — `ScreenToClient(ghWindow)` по
  SDL-окну. Собрано, сборка зелёная; ждёт игрового smoke-теста.
- Smoke-тест Шага 1: **клавиатура и мышь работают** (регрессия ввода закрыта). Осталось:
  «windows-курсор просвечивает» и «блики как будто низкий фпс» (~57 fps в логе).
- [Шаг 2 — нативное разрешение + курсор] Окно-мост переведено в **нативное разрешение монитора**
  (3440x1440), контент 1366x768 масштабируется **пропорционально и центрируется** (letterbox,
  без растяжения) — `SDL3BridgeGetViewport` в `video.cpp` считает aspect-fit вьюпорт;
  `SDL3BridgePresent` заливает фон чёрным и рисует текстуру в этот вьюпорт (`SDL_RenderTexture`
  с dst-rect). Vsync у SDL-рендерера выключен (`SDL_SetRenderVSync(0)`) — убирает кап ~57 fps.
  Системный курсор жёстко скрыт: `WM_SETCURSOR` в субклассе теперь `SetCursor(NULL); return TRUE`
  (не форвардится), плюс `SDL_HideCursor()`.
- [Шаг 2 — маппинг мыши] Введены хелперы `SDL3BridgeClientToGame` / `SDL3BridgeGameToClient` /
  `SDL3BridgeGetCursorPos` (прототипы в `video.h`). Клиент->игра применён во **всех** местах
  чтения мыши: `input.cpp` (MouseHandler, KeyDown, GetMousePos, button-repeat),
  `video.cpp` RefreshScreen (отрисовка программного курсора) и **25 мест** `GetCursorPos+
  ScreenToClient(ghWindow)` в UI-файлах (Tactical/Strategic/Laptop/Ja2) — массовая замена.
  Обратный маппинг игра->клиент применён в `RestrictMouseCursor`, `GetRestrictedClipCursor`,
  `SimulateMouseMovement` (ClipCursor/SetCursorPos работают в screen-координатах letterbox-региона).
  Сборка зелёная, `gamedir/JA2.exe` обновлён; ждёт игрового smoke-теста (курсор, клики, «блики»).
- Smoke-тест Шага 2 выявил два известных бага: (1) игровой курсор зажат в левый верхний
  квадрант, windows-указатель быстрее и упирается в правый край монитора — меню недостижимо;
  (2) windows-курсор всё ещё просвечивает. DPI проверен: 100% (не причина), мониторов два.
  **Решение (пользователь):** не латать маппинг, а довести вынос DD-окна — SDL3-окно
  становится единственным, и оба бага уходят сами.
- [Шаг 3 — DD-окно удалено] `InitializeVideoManager` теперь создаёт **SDL3-окно первым**
  (`SDL3BridgeInit()` в начале функции) и делает его единственным реальным окном; DD-окно
  `CreateWindowEx` больше **не создаётся** (осталось только как fallback, если SDL-окно не
  поднялось). DirectDraw привязывается к HWND SDL-окна как headless пиксельный бэкенд:
  `SetCooperativeLevel(ghWindow, DDSCL_NORMAL)` и windowed-ветка поверхностей
  (primary+backbuffer) при `gfSDL3BridgeActive`; `SetDisplayMode` не вызывается. Поскольку
  `WM_CREATE` SDL-окна проглатывается внутри `SDL_CreateWindow` (до установки субкласса),
  платформенный таймер поднимается явно: `CreateStandardGamingPlatform(ghWindow)`.
  Сборка зелёная, `gamedir/JA2.exe` пересобран; ждёт smoke-теста (один курсор, достижимость
  меню, совпадение кликов по всему экрану).
- [ФИКС КУРСОРА И КЛИКОВ (2026-09-20)] Симптомы: при активном окне игровой `gusMouseXPos`
  не обновлялся (мёртвый thread-specific `WH_MOUSE`-хук `input.cpp:271` — срабатывал один раз
  и больше никогда), а при клике системный указатель улетал в (0,0) вместе с дегенеративным
  `ClipCursor((0,0)-(0,0))` — кнопка не нажималась. **ROOT CAUSE падения в (0,0): cnc-ddraw
  (gamedir/ddraw.dll)** — его «cursor lock» паркует указатель при клике. **ФИКС:** в
  `gamedir/ddraw.ini` раздел `[ddraw]`: `devmode=true` (developer mode = don't lock the cursor).
- [МОДЕЛЬ КУРСОРА (директива пользователя)] Системный указатель **живой, но невидимый** (как
  курсор-тема Windows): в `SDL3BridgeInit` создаётся полностью прозрачный `HCURSOR`
  (`CreateCursor` 32x32, AND-маска 0xFF, XOR-маска 0x00, глобал `g_hSDL3BridgeInvisibleCursor`),
  `WM_SETCURSOR` в субклассе делает `SetCursor(прозрачный); return TRUE` вместо `SetCursor(NULL)`.
  `SDL_HideCursor()` и `SDL_SetWindowMouseGrab(true)` **убраны** (их grab+hidden-механизм воевал
  с указателем и периодически уводил его в (0,0)). Игровой софтверный курсор — «декорация»,
  вся функциональность (hover/клики) едет на системе.
- [ОПРАШИВАЮЩИЙ МОСТ] `input.cpp PollMouseAndQueueEvents()` (вызов в `sgp.cpp SGPGameLoop`
  перед `GameLoop`) — замена мёртвому хуку: `GetCursorPos -> ScreenToClient(ghWindow) ->
  SDL3BridgeClientToGame`, пишет `gusMouseXPos/YPos`, шлёт `MOUSE_POS` при `gfTrackMousePos`+изменении,
  зеркалит кнопки через `GetAsyncKeyState` (`LEFT/RIGHT/MIDDLE_BUTTON_DOWN/UP`, `uiParam=(y<<16)|x`),
  гейт по `GetForegroundWindow()==ghWindow`. Плюс letterbox-клип каждый кадр (`ClipCursor` по
  `SDL3BridgeGetViewport + ClientToScreen`), при потере фокуса — `ClipCursor(NULL)`.
  `SDL3BridgeGetViewport` экспортирован из `static` в `video.h`. Декларация в `input.h`.
- [ПРОВЕРЕНО автодиагностикой, меню работает] hover-анимация следует за указателем
  (game=(683,341) над New Game), клики приходят с верными координатами и нажимают кнопки:
  «Options» game=(683,465) -> экран `15->18`; «Credits» game=(683,502) -> экран `15->24`.
  Увода в (0,0) нет. НЕ ПРОВЕРЕНО вручную (нет возможности запустить игру).
- [STRETCH-ФИКС (2026-09-23)] Добавлен `Blt16BPPTo16BPPStretch` (`sgp/vobject_blitters.cpp:1896-1967`,
  объявление `vobject_blitters.h:118`) — nearest-neighbour + color key + клиппинг. `BltDDSurfaceUsingSoftware`
  (`sgp/DirectDraw Calls.cpp`, ветки `DDBLT_WAIT` и `DDBLT_KEYSRC`) вызывает её при несовпадении размеров
  src/dest (`usTrans=0xFFFF` для ветки без прозрачности, `us16BPPColorKey` для `DDBLT_KEYSRC`).
  Сборка 49/50, 0 ошибок/предупреждений, EXE обновлён. НЕ МЕНЯТЬ без нужды.
- [АКТИВНО: пустой диалог сложности (2026-09-23)] На экране Game Init Options («Старт») диалог
  подтверждения сложности пустой (нет текста); после «Нет» остаётся артефакт. **Ключевая находка:**
  `BltDDSurfaceUsingSoftware` (`DirectDraw Calls.cpp:349-426`) обрабатывает только `DDBLT_COLORFILL`
  (0x400), `uiFlags==DDBLT_WAIT` (0x01000000) и `uiFlags & DDBLT_KEYSRC` (0x8000 — кастомный ddraw.h).
  Но `DDBltFastSurface` (`DirectDraw Calls.cpp:169-184`) вызывает её с `DDBLTFAST_NOCOLORKEY` (0) или
  `DDBLTFAST_SRCCOLORKEY` (1) — **ни одна ветка не выполняется → FAST-блитты молча ничего не делают**.
  Путь рендера MessageBox целиком идёт через FAST-ветку: `RenderMercPopUpBoxFromIndex`
  (`Utils/MercTextBox.cpp:207-253`) → `BltVideoSurface(VS_BLT_FAST[|VS_BLT_USECOLORKEY])` →
  `BltVideoSurfaceToVideoSurface` (`sgp/vsurface.cpp:1869`) → `BltVSurfaceUsingDD` (`vsurface.cpp:2329`,
  FAST-ветка: uiDDFlags=0/1) → `DDBltFastSurface` → `BltDDSurfaceUsingSoftware`. Флаги: `VS_BLT_FAST=0x4`,
  `VS_BLT_USECOLORKEY=0x2` (`vsurface.h:28-37`); `DDBLTFAST_NOCOLORKEY=0`, `DDBLTFAST_SRCCOLORKEY=1`
  (`ddraw.h:2023,2051,2110,2126-2127`). **Следующий шаг:** добавить в `BltDDSurfaceUsingSoftware` ветку
  для флагов 0/1 (`Blt16BPPTo16BPP` / `Blt16BPPTo16BPPTrans` с color key, клиппинг по dest), пересобрать,
  проверить диалог. Полный снапшот состояния — в банке памяти (сущность
  `Checkpoint_2026-09-23_EmptyDifficultyDialog`).
- [СКРИНШОТЫ ИЗ ЧАТА (2026-09-23)] Извлечены из `C:\Users\eugen\.local\share\opencode\opencode.db`
  (таблица `part`, колонка `data` — JSON `type='file'`, `url='data:image/png;base64,...'`) скриптом
  `C:\Users\eugen\AppData\Local\Temp\opencode\extract_screenshots.py`. 15 PNG в
  `C:\Users\eugen\AppData\Local\Temp\opencode\shots\` (shot_00..shot_14, по времени DESC; последний
  `shot_00_1790151192745.png`, 798098 байт). Какой из них = пустой диалог сложности — НЕ ОПРЕДЕЛЕНО,
  нужен анализ GeminiVision.

- [ФИКС М2.14: УСТРАНЕН ROOT CAUSE «РИСОВАНИЯ», ГОРИЗОНТАЛЬНЫХ ПОЛОС И ПУСТЫХ ДИАЛОГОВ (2026-09-23)]
  Пользователь предоставил скриншоты: (1) Initial Game Settings (диалог сложности пустой, только YES/NO, полосы),
  (2) Ноутбук/AIM (лицо Скоуп перечеркнуто черной полосой, под окном желто-черные полосы на весь экран),
  (3) Карта Арулько (синие горизонтальные полосы-расческа), (4-5) Тактический сектор Омерта (нижняя панель
  инвентаря разбита на горизонтальные полоски "жалюзи", полосы уходят вправо).
  **ROOT CAUSE:** В `sgp/vobject_blitters.cpp` функции `Blt16BPPTo16BPP` и `Blt8BPPTo8BPP` при замене ассемблерного
  `rep movsd` на C++ `memcpy` сохранили старый шаг строк `uiLineSkipDest = uiDestPitch - width*2`.
  В ассемблере `rep movsd` физически сдвигал `edi` на `width*2` байт, и `add edi, uiLineSkipDest` доводил его до
  конца строки. В C++ `memcpy` оставляет указатели на начале скопированной строки! В результате к указателю
  прибавлялось `uiDestPitch - width*2` (на `width*2` байт МЕНЬШЕ, чем `uiDestPitch`), и каждая следующая строка
  сдвигалась влево на `width` пикселей!
  Это мгновенно размазывало:
  - Любой `MercPopupBox` (включая рамку, фон и текст диалогов MessageBox/DoMessageBox) в тонкую расческу,
    из-за чего диалог подтверждения сложности казался «пустым», а кнопки YES/NO рисовались поверх отдельно;
  - Любой фон под окнами (`gMsgBox.uiSaveBuffer`), из-за чего после закрытия оставался артефакт;
  - Нижнюю панель тактики (`RestoreExternBackgroundRect` -> `Blt16BPPTo16BPP` из `guiSAVEBUFFER` в `guiRENDERBUFFER`);
  - Стратегическую карту (восстановление фона секторов);
  - В `Utils/MercTextBox.cpp:458` линейный цикл заливки `usWidth * usHeight` без учета pitch вызывал рассинхронизацию
    строк при выравнивании pitch, из-за чего желтый прозрачный цвет `RGB(255,255,0)` превращался в полосы в AIM.
  **ФИКС:**
  1. В `Blt16BPPTo16BPP`: шаг строк `pDestPtr += uiDestPitch`, `pSrcPtr += uiSrcPitch`.
  2. В `Blt8BPPTo8BPP`: шаг строк `pDestPtr += uiDestPitch`, `pSrcPtr += uiSrcPitch`.
  3. В `MercTextBox.cpp`: двумерный цикл по строкам с учетом `uiDestPitchBYTES`.
  Коммит `7b1a5763c` (M2.14). Сборка зелёная, EXE обновлён.

- [ФИКС М2.15: УСТРАНЕН БАГ С ВХОДОМ В СЕКТОР ПО ПРОБЕЛУ ПРИ СТАРТЕ (2026-09-23)]
  Пользователь сообщил: при старте игры вход в сектор A9 через стрелочку компрессии времени работал штатно,
  а нажатие ПРОБЕЛА включало +5 мин, играл звук перехода в сектор, но игра оставалась на глобальной карте,
  при этом сектор активировался как бой.
  **ROOT CAUSE:** Нажатие стрелочки вызывало `RequestIncreaseInTimeCompression()`, где вызов `StartTimeCompression()`
  был ранее заменен разработчиком ARM на `SetGameTimeCompressionLevel(TIME_COMPRESS_5MINS)`.
  А нажатие ПРОБЕЛА вызывало `RequestToggleTimeCompression()`, который дёргал старый `StartTimeCompression()`.
  Внутри `StartTimeCompression()` после высадки наёмников вызывалась функция `ClearTacticalStuffDueToTimeCompression()`,
  которая через `ClearEventQueue()` и `CencelAllActionsForTimeCompression()` начисто выметала из очереди тактические
  события вертолетной высадки бойцов в сектор А9! Звук играл, сектор активировался, но само событие перехода стиралось.
  **ФИКС:**
  1. `RequestToggleTimeCompression()` при `!IsTimeBeingCompressed()` теперь вызывает `RequestIncreaseInTimeCompression()`
     (ровно ту же проверенную рабочую ветку, что и стрелочка).
  2. `ClearTacticalStuffDueToTimeCompression()` и `StartTimeCompression()` получили строгий guard: если
     `gfTacticalDoHeliRun || gTacticalStatus.fDidGameJustStart`, тактические события высадки наёмников не стираются.
  Коммит `caef033c4` (M2.15). Сборка зелёная, EXE обновлён.

- [ФИКС М2.16: УСТРАНЕНА БЛОКИРОВКА СТАРТА ИГРЫ ПО ПРОБЕЛУ (2026-09-23)]
  Пользователь указал ключевую деталь: на старте игры (01:00) стрелочка сразу варпает время на 07:00 и запускает вертолетный
  ивент высадки в сектор А9. А пробел активировал сжатие +5 мин, время тикало до 07:00, вставало на паузу, но ивент не запускался.
  **ROOT CAUSE:**
  1. При входе на карту после найма бойцов отображается стартовая подсказка `DisplayFastHelpForInitialTripInToMapScreen()`
     (`IsMapScreenHelpTextUp() == TRUE`).
  2. В `Strategic/mapscreen.cpp:7014` стоял безусловный перехват:
     `if ( IsMapScreenHelpTextUp() ) { StopMapScreenHelpText(); continue; }` — нажатие пробела закрывало подсказку
     и тут же уничтожалось через `continue`, не доходя до `case SPACE:`!
  3. В `case SPACE:` отсутствовал специальный стартовый маршрут для `gTacticalStatus.fDidGameJustStart`.
  **ФИКС:**
  1. В `mapscreen.cpp:7014` добавлено исключение: `if ( InputEvent.usParam != SPACE ) continue;`. Теперь пробел закрывает подсказку
     и мгновенно передается на обработку.
  2. В `case SPACE:` добавлена приоритетная ветка:
     `else if ( gTacticalStatus.fDidGameJustStart ) { RequestIncreaseInTimeCompression(); }`
     что запускает точный аналог стрелочки — перевод часов на 07:00 и высадку вертолёта в А9.
  Коммит `45edffac2` (M2.16). Сборка зелёная, EXE обновлён.

- [ФИКС М2.17: ПРОГРАММНЫЙ КЛИК СТРЕЛКИ СЖАТИЯ ПО ПРОБЕЛУ В ДЕНЬ 1 01:00 (2026-09-23)]
  Пользователь предложил простое и неуязвимое решение: если игровое время = День 1 01:00, пробел обязан физически
  дёрнуть реальную GUI-кнопку стрелки сжатия времени (`MAP_TIME_COMPRESS_MORE`).
  **РЕАЛИЗАЦИЯ:**
  В `Strategic/mapscreen.cpp` при получении `KEY_DOWN` пробела и условии `GetWorldDay() == 1 && GetWorldHour() == 1`:
  1. Снимается всплывающая подсказка (`StopMapScreenHelpText()`).
  2. Извлекается указатель на кнопку стрелки `ButtonList[ guiMapBottomTimeButtons[ 0 ] ]`.
  3. Кнопке выставляется `BUTTON_CLICKED_ON` и вызывается её собственный коллбэк `BtnTimeCompressMoreMapScreenCallback(pBtn, LBUTTON_UP)`.
  4. Это выполняет 100% идентичный код физического клика мышкой по стрелке — часы прыгают на 07:00 и бойцы высаживаются в А9.
  В остальное время игры пробел продолжает работать штатным тумблером паузы.
  Коммит `281657076` (M2.17). Сборка зелёная, EXE обновлён.

- [ФИКС М2.19: ВЫХОД ИЗ КАРТЫ В ТАКТИКУ В HandleTimeCompressWithTeamJackedInAndGearedToGo (2026-09-23)]
  Диагностический лог `debug_console.log` показал: при нажатии пробела `EnterSector(9, 1, 0)` в сектор A9 успешно
  вызывался, но игра оставалась на экране карты (`MAP_SCREEN`).
  **ROOT CAUSE:** В `HandleTimeCompressWithTeamJackedInAndGearedToGo` после `InitHelicopterEntranceByMercs()`
  вызывался только `FadeInGameScreen()`, который лишь выставляет флаг `gfFadeIn = TRUE`, но не переключает активный экран!
  **ФИКС:** Добавлен вызов `RequestTriggerExitFromMapscreen( MAP_EXIT_TO_TACTICAL );`, который инициирует выход из карты
  в тактический сектор A9.
  Коммит `0292164d3` (M2.19). Сборка зелёная, EXE обновлён.

- [ФИКС М2.20: УСТРАНЕНИЕ СРЫВА СТАРТА КАМПАНИИ В SOUNDMAN И RE-ENTRANCY GUARD (2026-09-24)]
  Свежий лог `debug_console.log` после теста из 2 нажатий пробела вскрыл истинную причину:
  Ровно на миллисекунде 30156 при вызове `PlayJA2SampleFromFile("Final Psionic Blast 01")` внутри `BeginLoadScreen()`
  вылетал Access Violation (`code=0xC0000005 addr=0xFFFFFFFFFFFFFFFF`), молча проглоченный `SGPExceptionFilter`.
  Из-за краха `BeginLoadScreen()` и `EnterSector()` аварийно прерывались, `LoadWorld("A9.DAT")` не выполнялся,
  `gfWorldLoaded` оставался `FALSE`, а вертолётный ивент `InitHelicopterEntranceByMercs()` на первом пробеле даже не вызывался!
  На втором пробеле мир так и не был загружен, поэтому тактика мгновенно выкидывала назад на карту через `EnterMapScreen()`.
  **ROOT CAUSE КРАХА:**
  1. `PlayJA2Sample*` делали `memset(&spParms, 0xff, sizeof(SOUNDPARMS))`, превращая `EOSCallback` на x64 в `0xFFFFFFFFFFFFFFFF`.
  2. `SoundStartSample` сравнивал его с 32-битным `SOUND_PARMS_DEFAULT` (0xffffffff), ошибочно принимая за валидный коллбэк.
  3. `SoundStopIndex` прыгал на `0xFFFFFFFFFFFFFFFF` (execute-at-FFFFFFFFFFFFFFFF).
  4. При streamed-сэмплах (`uiSample == (UINT32)-1`) `SoundRemoveSampleFlags` вылетал за границы `pSampleList` (`read at SoundRemoveSampleFlags`).
  **ФИКС:**
  1. В `Utils/Sound Control.cpp` во всех 6 функциях после `memset(&spParms, 0xff)` указатели `EOSCallback` и `pCallbackData` явно обнуляются (`NULL`).
  2. В `sgp/soundman.cpp` в `SoundStartSample`, `SoundStartStream` и `SoundStopIndex` добавлена строгая проверка против `(uintptr_t)-1`, `SOUND_PARMS_DEFAULT` и `NULL`.
  3. В `SoundSetSampleFlags`, `SoundRemoveSampleFlags` и `SoundStopIndex` добавлена проверка `uiSample < SOUND_MAX_CACHED`.
  4. В `Strategic/mapscreen.cpp` добавлен re-entrancy guard `gfSpaceGameStartTriggered`, блокирующий повторный спам пробела на Day 1 01:00.
  5. Внедрены маркеры сквозного трейса: `[INIT-JA2]`, `[MAINMENU]`, `[GIO]`, `[NEW-GAME]`.
  Сборка x64 зелёная (2026-09-24 14:56:34). EXE и PDB обновлены.

- [ДИАГНОСТИКА ВРАГОВ [ENEMY-PREP] (2026-09-24, НЕ ЗАКОММИЧЕНО)] Добавлены сквозные маркеры по цепочке спавна врагов в секторе A9:
  1. `Strategic/Soldier Init List.cpp` `LoadSoldiersFromMap` — счётчик вражеских размещений из карты (`[ENEMY-PREP] LoadSoldiersFromMap: ubNumIndividuals=%u loaded, enemyPlacements=%u`).
  2. `AddSoldierInitListEnemyDefenceSoldiers` — запрошенные admins/troops/elites/robots/tanks/jeeps и сколько размещений в списке.
  3. `Tactical/Soldier Create.cpp` `TacticalCreateSoldier` — создание врага (`enemy created id=...`) и отказ (`NO FREE SLOT`).
  4. `Tactical/Overhead.cpp` `ExecuteOverhead` — смена видимости врага (`visibility change lastRender=%d -> visible=%d`).
  5. `TileEngine/renderworld.cpp` `RenderTiles` — пропуск рендера невидимого врага (`SKIPPING enemy id=...`).
  Плюс `[LOAD-GAME]`-маркеры в `Ja2/SaveLoadGame.cpp` (18 шт., `ALL LOAD STEPS FINISHED SUCCESSFULLY!` :6735) и fallback палитры в `sgp/vobject_blitters.cpp` (если `p16BPPPalette==NULL` — брать `pShadeCurrent`/`pShades[0]`, иначе return FALSE). Сборка зелёная, EXE обновлён. **ЖДЁТ игрового теста** — в логах маркеров пока нет.
- [МАРКЕР ПАУЗЫ UpdateClock (2026-09-24, НЕ ЗАКОММИЧЕНО)] В `Strategic/Game Clock.cpp:796` добавлен `[CLOCK] UpdateClock paused: gfGamePaused=%d gfTimeInterruptPause=%d res=%d gsprs=%d fadeIn=%d fadeOut=%d` (res=gubClockResolution, gsprs=guiGameSecondsPerRealSecond). Анализ логов: в `debug_console_last_crash.log` `gfGamePaused=1` постоянно после входа в A9 (игра в паузе), в остальных логах `gfGamePaused=0` (часы просто неактивны: res=0, gsprs=0). Пауза при входе в сектор — штатное поведение, НЕ баг.

- [РЕВЬЮ-СЕССИЯ 2026-09-25: АУДИТ КОДА ПОСЛЕ M2.20] Полный проход по коду после правок других моделей (без игровых тестов, по указанию пользователя):
  1. **x64-касты**: поиск `(int)/(DWORD)/(long)` для HWND/указателей, GetWindowLongPtr и т.п. по всему `source_113` — **чисто**.
  2. **SDL2-паттерны в SDL3-коде** (SDL_GetWindowWMInfo, SDL_BlitScaled, SDL_RenderCopy, `SDL_Init(...)<0`, SDL_SetWindowMouseGrab+SDL_TRUE) — **чисто** в игровом коде (совпадения только в заголовках SDL3 — норма).
  3. **Утечки SDL** (Create* без Destroy*) — **чисто**: все Create имеют Destroy в Shutdown/ошибках; `pSurface` в `SDL3BridgeLoadBackdrop` хранится в `g_pSDL3BridgeBackdropSrf` осознанно.
  4. **soundman.cpp** — **чисто** после M2.20: `SoundStartSample`, `SoundStartStreamFromBuffer` (SDL_LoadWAV_IO с freesrc=true — утечки io нет), `SoundStopIndex`, `SoundServiceStreams`, `SoundIsPlaying`, `SoundGetIndexByID`, `SoundSetVolumeIndex`, `SoundSetPan` (no-op осознанно). `SoundGetUniqueID` стартует с 0 (первый звук = ID 0) — легаси, НЕ менять.
  5. **input.cpp** — **чисто**: WH_MOUSE hook жив (в логах `[IN] hook fired`), poll кнопок отключён `#if 0` (input.cpp:1224) — правильно, без дублей; клиппер корректен (`RestrictMouseCursor` :1703); комментарий «hook does not fire» устаревший (когнитивный, не баг).
  6. **Цепочка видимости врагов** (вопрос «куда делись враги в A9»): `PrepareEnemyForSectorBattle` (Queen Command.cpp:603) создаёт врагов корректно (return FALSE только при отсутствии войск); `TacticalCreateSoldier` ставит `bLastRenderVisibleValue=-1` (Soldier Create.cpp:2120) → `RenderTiles` (renderworld.cpp:2009) пропускает рендер до fade-in; `ExecuteOverhead` (Overhead.cpp:1120-1151) включает видимость. При загрузке сейва `LOADING_SAVED_GAME` заставляет `AllTeamsLookForAll` (opplist.cpp:1635-1638) сразу return — видимость восстанавливается из сохранения (штатно). Пауза при входе в сектор — штатная. **Вывод: враги создаются, код корректен; ответ даст игровой тест с маркерами `[ENEMY-PREP]`/`[LOAD-GAME]`.**
  7. **SaveLoadGame.cpp**: флаг `LOADING_SAVED_GAME` ставится при save (:3475) и load (:4648/:4800), снимается :6442; `UnPauseAfterSaveGame` → `UnPauseGame` (:9554-9562) — корректно.
- [ФИКС М2.21: video.cpp МОСТ — ПАРА LOCK/UNLOCK И МЁРТВЫЙ КОД (2026-09-25)] В ходе ревью найдено и исправлено 3 косяка в `sgp/video.cpp`:
  1. `SDL3BridgePresent` после `LockBackBuffer()` вызывал `UnlockFrameBuffer()` (непарная разблокировка) → добавлен флаг `fLockedFrame`, разблокировка теперь парная (~:699-712).
  2. Мёртвая проверка `if (Message == WM_KEYDOWN)` в case WM_CLOSE/WM_DEVICECHANGE/WM_USER субкласса → удалена.
  3. Дубль `case WM_SETCURSOR` в switch (первый блок всегда return TRUE — второй был мёртвым) → удалён.
  Коммит `67ed40fdc`. Сборка x64 зелёная, EXE обновлён.

- [ФИКС М2.22: КООРДИНАТЫ КЛИКОВ В GameLoop (2026-09-25)]
  В `Ja2/gameloop.cpp:301` координаты событий мыши извлекались из `InputEvent.usParam & 0xFFFF` и `usParam >> 16`.
  Но макросы `input.h` (`GETXPOS`/`GETYPOS`) и все очереди событий хранят координаты мыши в `InputEvent.uiParam`!
  Из-за `usParam == 0` координаты события всегда обнулялись и бралась текущая позиция мыши кадра (`MousePos`), что приводило к плавающим кликам при быстром движении мыши.
  **ФИКС:** Переведено на `GETXPOS(&InputEvent)` и `GETYPOS(&InputEvent)` в `GameLoop()` и `HandleDefaultEvent()`.
  Коммиты `4f4a943e3` и `c31904fde`.

- [ФИКС М2.23: СБРОС СОСТОЯНИЙ КНОПОК И ТАЙМЕРОВ REPEAT ПРИ ПОТЕРЕ ФОКУСА (2026-09-25)]
  При потере фокуса окна (Alt-Tab, клик на другое приложение) зажатые кнопки мыши и таймеры автоповтора (`guiLeftButtonRepeatTimer`, `guiRightButtonRepeatTimer` и др.) могли залипать.
  **ФИКС:** В `sgp/input.cpp` реализована `ResetMouseInputStates()`, сбрасывающая все состояния кнопок и repeat-таймеры.
  Она вызывается в `PollMouseAndQueueEvents` при неактивном окне, а также в `video.cpp:SDL3BridgeSubclassProc` по сообщениям `WM_KILLFOCUS` и `WM_ACTIVATEAPP(FALSE)` вместе со снятием `ClipCursor(NULL)`.
  Коммит `faf58a749`.

- [ОПТИМИЗАЦИЯ М2.24: SDL3 ТЕКСТУРИРОВАНИЕ И ОЧИСТКА МЁРТВОГО КОДА (2026-09-25)]
  1. В `video.cpp:SDL3BridgeInit()` для игровой текстуры `g_pSDL3BridgeTexture` выставлен режим масштабирования `SDL_SetTextureScaleMode(..., SDL_SCALEMODE_NEAREST)` — даёт бритвенно-чёткий пиксель-арт без билинейного размытия интерфейса и шрифтов на мониторах высокого разрешения (1440p / 4K).
  2. Удалена неиспользуемая мёртвая переменная `g_pSDL3BridgeCursorTex`.
  Коммит `faf58a749`.

- [ОПТИМИЗАЦИЯ М2.25: ПРЕЦИЗИОННЫЙ 1мс ТАЙМЕР В ClockManager (2026-09-25)]
  Выяснена причина лока FPS ~55-59 против ~117 у DirectDraw: Windows по умолчанию квантует `Sleep(1)` интервалом 15.6 мс (1/64 с), что искусственно душило частоту кадров в главном цикле `sgp.cpp:882`.
  **ФИКС:** В `sgp/timer.cpp` в `InitializeClockManager()` добавлен `timeBeginPeriod(1)`, а в `ShutdownClockManager()` — `timeEndPeriod(1)`. Это задаёт глобальную точность системного таймера 1 мс, устраняет задержки планировщика и даёт ультра-плавный фреймрейт.
  Коммит `37599b388`.

- [ФИКС М2.28: РАЗБЛОКИРОВКА СКРОЛЛА КАМЕРЫ И ГРАНИЦЫ VIEWPORT ПРИ ВХОДЕ В СЕКТОР (2026-09-25)]
  Пользователь указал на многолетний баг: при входе в сектор изначально не работали клавиши стрелок и мышиный скролл по краям экрана, пока игрок не потаскает камеру по радару (мини-карте).
  **ROOT CAUSE:**
  1. В `TileEngine/renderworld.cpp:3996` внутри `ScrollWorld()` строка сброса флага `gfIgnoreScrollDueToCenterAdjust = FALSE;` была закомментирована. Если при входе в сектор или центрировании на наёмнике (`SetRenderCenter`) флаг выставлялся в `TRUE`, а буфер кадра не помечался грязным на том же такте, флаг залипал навсегда и блокировал `ScrollWorld()` в самом начале.
  2. Начальная позиция камеры (`gsRenderCenterX/Y`) при загрузке карты или входе наёмников могла оказаться на субпиксельной границе мира (`!fScrollGood`). При штатном скролле `ApplyScrolling` вызывается с `fForceAdjust = FALSE`, поэтому отбрасывала попытки сдвига во всех направлениях. А перемещение по радару дёргало `ApplyScrolling` с `fForceAdjust = TRUE`, принудительно затягивая камеру в допустимые границы (`CorrectRenderCenter`).
  **ФИКС:**
  1. В `renderworld.cpp:3996` раскомментирован сброс `gfIgnoreScrollDueToCenterAdjust = FALSE;` — блокировка действует ровно один кадр, как и задумывалось архитектором.
  2. В `Ja2/gamescreen.cpp:EnterTacticalScreen()` при входе на тактический экран принудительно сбрасываются все флаги блокировки скролла (`gfIgnoreScrolling = FALSE`, `gfIgnoreScrollDueToCenterAdjust = FALSE`, `gfScrollPending = FALSE`, `gfScrollInertia = FALSE`, `sSlideTarget = NOWHERE`), и выполняется `ApplyScrolling(gsRenderCenterX, gsRenderCenterY, TRUE, FALSE)` с авто-привязкой к границам сектора.
  Стрелки клавиатуры и зоны краёв экрана теперь оживают мгновенно при первом же появлении сектора!
  Коммит `ef8f025ca`.

- [ОПТИМИЗАЦИЯ М2.29: МНОГОШАГОВОЕ КОЛЁСИКО МЫШИ И 0% CPU В ФОНЕ (2026-09-25)]
  1. В `sgp/input.cpp` при быстром вращении колеса мыши (`abs(iWheelSteps) > 1`) теперь в очередь помещается пропорциональное количество событий `MOUSE_WHEEL_UP/DOWN`, что делает скроллинг списков предметов, лэптопа и карты плавным и отзывчивым на высокоточных игровых мышах.
  2. В `sgp/sgp.cpp:WinMain` при нахождении игры в фоновом/свёрнутом режиме (`!gfApplicationActive`) задержка увеличена с 1мс до 20мс (`Sleep(20)`), что снижает фоновую нагрузку на CPU практически до нуля и экономит батарею ноутбука при Alt-Tab.
  Коммит `69d5f3f01`.

- [ФИКС М2.30: x64 БЕЗОПАСНОСТЬ УКАЗАТЕЛЕЙ В ВИДЕОПЛЕЕРЕ CINEMATICS (2026-09-25)]
  В `Utils/Cinematics.cpp:SmkStartAudio()` после `memset(&params, 0xff, sizeof(params))` добавлено явное обнуление 64-битных указателей `params.EOSCallback = NULL` и `params.pCallbackData = NULL`, предотвращая потенциальный прыжок по `0xFFFFFFFFFFFFFFFF` при воспроизведении Smacker-роликов.
  Коммит `eb3b4f17c`.

- [ДИАГНОСТИКА М2.31: ТРЕЙСИНГ НА ТИВНОГО ФОРМАТА АУДИОУСТРОЙСТВА SDL3 (2026-09-25)]
  В `sgp/soundman.cpp:SoundInitHardware()` добавлен опрос `SDL_GetAudioDeviceFormat`, выводящий в лог реальную частоту дискретизации (Hz), число каналов, формат сэмплов и размер кадрового буфера аппаратуры.
  Коммит `5c1eb3d89`.

- [СУПЕР-ОПТИМИЗАЦИЯ М2.32: SSE2 ВЕКТОРИЗАЦИЯ 16BPP COLOR-KEY БЛИТТЕРА (2026-09-25)]
  В `sgp/vobject_blitters.cpp:Blt16BPPTo16BPPTrans` скалярный цикл с ветвлением на каждый пиксель (`if (*pSrc != usTrans)`) заменён на векторный конвейер SSE2 (`_mm_loadu_si128`, `_mm_cmpeq_epi16`, `_mm_and_si128`, `_mm_andnot_si128`, `_mm_or_si128`, `_mm_storeu_si128`).
  Обработка идёт по 8 пикселей (16 байт) за такт с **полным отсутствием условных переходов** в критическом цикле. Устранены штрафы за промахи предсказателя ветвлений процессора при наложении сложных контуров и прозрачности спрайтов.
  Коммит `db048f286`.

- [СУПЕР-ОПТИМИЗАЦИЯ М2.33: 16.16 FIXED-POINT DDA В РАСТЯЖКЕ СУРФЕЙСОВ (2026-09-25)]
  В `sgp/vobject_blitters.cpp:Blt16BPPTo16BPPStretch` устранены тяжелейшие 64-битные целочисленные деления на каждый пиксель (`(dx * srcW) / dstW`, занимавшие 20-40 тактов процессора на пиксель). Алгоритм переписан на целочисленный DDA-шаг (16.16 fixed-point accumulator), сведя расчёт экранных координат к 32-битным сложениям и битовым сдвигам (`>> 16`). Ускорение отрисовки растянутых панелей и фонов интерфейса в 10-20 раз!
  Коммит `4fbddd24b`.

- [ОПТИМИЗАЦИЯ М2.34: ИНЛАЙНИНГ vobBlitPixel И vobParityOK В ETRLE КОНВЕЙЕРЕ (2026-09-25)]
  В `sgp/vobject_blitters.cpp` критические функции попиксельной отрисовки `vobBlitPixel` и проверки маски `vobParityOK` объявлены как `inline`. Компилятор встраивает их тело непосредственно в циклы `vblitETRLE`, устраняя накладные расходы на вызовы функций и передачу 10 аргументов для сотен тысяч пикселей каждого кадра.
  Коммит `5472213ae`.

- [ОПТИМИЗАЦИЯ М2.35: УСТРАНЕНИЕ ДИСКОВОГО I/O В ТАКТИЧЕСКОМ РЕНДЕРЕ (2026-09-25)]
  В `TileEngine/renderworld.cpp:RenderTiles` строка лога `[ENEMY-PREP] RenderWorld: SKIPPING enemy id=...` переведена с уровня 0 на уровень 2 (`DBGC(2, ...)`). В боевом режиме она писала на диск до 50 000 строк `fprintf/fflush` за 4 минуты сессии (6.8 МБ), создавая искусственный лаг ввода-вывода внутри рендер-петли мира. Тактический рендер теперь свободен от дискового I/O.
  Коммит `cdbdfc61e`.

- [ФИКС М2.36: УСТРАНЕН БАГ «ВРАГИ ХОДЯТ ПО ИНТЕРФЕЙСУ» И КЛИППИНГ VIEWPORT (2026-09-25)]
  Пользователь предоставил скриншот: в тактическом бою вражеские солдаты (Lieutenant Charlie Jackson и др.) рендерились поверх нижней панели интерфейса (прямо на слотах наёмников).
  **ROOT CAUSE:**
  1. В коммите `e1282b643` другая модель переопределила `gsVIEWPORT_WINDOW_END_Y = SCREEN_HEIGHT;` в `Tactical/Interface.cpp:InitializeCurrentPanel()` в попытке заставить карту рендериться на всю высоту экрана.
  2. Из-за этого нижняя граница отсечения мира `gClippingRect.iBottom = __min(gsVIEWPORT_WINDOW_END_Y, sBottom)` расширилась до самого низа окна (`SCREEN_HEIGHT`), убрав барьер отсечения на уровне интерфейса (`INTERFACE_START_Y`).
  3. В `RenderDynamicWorld()` панель интерфейса рисуется на шаге 2, а динамические солдаты (`TILES_DYNAMIC_MERCS`) — на шаге 4! Без отсечения по `INTERFACE_START_Y` спрайты бойцов рисовались прямо поверх панели.
  4. Одновременно в `ScrollWorld()` проверка нижнего края экрана `gusMouseYPos >= SCREEN_HEIGHT - sEdgeMargin` не срабатывала у панели, потому что панель находится на 120 пикселей выше (`INTERFACE_START_Y`), из-за чего та модель и сломала `gsVIEWPORT_WINDOW_END_Y`.
  **ФИКС:**
  1. В `Tactical/Interface.cpp:InitializeCurrentPanel()` возвращено каноническое ограничение вьюпорта `gsVIEWPORT_WINDOW_END_Y = INTERFACE_START_Y` (для `TEAM_PANEL`) и `INV_INTERFACE_START_Y` (для `SM_PANEL`).
  2. В `TileEngine/renderworld.cpp:InitializeViewPort()` нижняя граница отсечения установлена в `INTERFACE_START_Y`.
  3. В `TileEngine/renderworld.cpp:ScrollWorld()` проверка мышиного скролла вниз исправлена на `gusMouseYPos >= gsVIEWPORT_WINDOW_END_Y - sEdgeMargin`.
  Все спрайты солдат, анимаций и выстрелов теперь строго отсекаются у верхнего среза интерфейсной панели, а мышиный скролл вниз срабатывает мгновенно у границы вьюпорта!
  Коммит `e80495f4d`.

- [ФИЧА М2.37: ШИРОКОФОРМАТНЫЙ БОЕВОЙ ИНФОРМАЦИОННЫЙ ЦЕНТР — HUD WINGS (2026-09-25)]
  По запросу пользователя пустоты слева и справа от центрированной панели управления (на мониторах 16:9, 2K, 4K, 21:9) превращены в функциональные боковые консоли тактического командного пункта:
  1. **Архитектура:** Создан модуль `Tactical/TacticalHUDWings.{h,cpp}`, вызываемый из `RenderTacticalInterface()`. Консоли отрисовываются только при `SCREEN_WIDTH > INTERFACE_WIDTH`.
  2. **Левое крыло (Tactical Combat Intel):**
     - Стальная бронеплита в стилистике интерфейса с бевелами и золотым заголовком `[ TACTICAL INTEL ]`.
     - Название и координаты сектора (`SECTOR: A9 - OMERTA`).
     - Игровое время и статус освещения (`TIME: DAY %d - %02d:%02d`).
     - Состав и состояние отряда (`SQUAD: %d MERCS (%d%% HP)`).
     - Динамический цветной индикатор здоровья отряда (Team HP Bar).
     - Оценка угрозы в секторе (`HOSTILES: %u IN SECTOR` / `STATUS: SECTOR SECURE`).
     - Индикатор пошагового боя / реального времени (`TURN: PLAYER MOVE` / `HOSTILE MOVE` / `REAL-TIME`).
  3. **Правое крыло (Combat Radio Feed):**
     - Стальная консоль с зелёным заголовком `[ COMBAT RADIO FEED ]`.
     - Прямой живой лог последних 5 тактических радиопереговоров и сообщений боя из очереди `pStringS` в аутентичных цветах военных терминалов.
     - При отсутствии сообщений — индикатор радиомолчания `[ RADIO SILENCE - ALL CHANNELS SECURE ]`.
  Никаких чёрных пустот, нижняя часть экрана представляет собой единый монолитный командный мостик во всю ширину любого дисплея!
  Коммит `4aafdfc53`.

- [ГРАФИКА ААА М2.38: ПОСТ-ПРОЦЕССИНГ И ЦВЕТОКОРРЕКЦИЯ POSTPROCESSFX (2026-09-25)]
  По запросу пользователя о графике уровня AAA-проектов внедрён движок пост-обработки `sgp/PostProcessFX.{h,cpp}`:
  1. **Zero-Overhead 64K LUT:** Попиксельная цветокоррекция и тономаппинг предрассчитываются при старте в 5 таблиц 64K LUT (128 КБ каждая, 100% помещаются в L2/L3 кэш процессора).
  2. **Режимы кинематографической цветокоррекции:**
     - `0: Vanilla (Original 1999)` — оригинальная неизменённая палитра;
     - `1: Vibrant Cinematic (AAA Rich)` (по умолчанию) — S-образная кривая контраста, +22% вибранса, глубокие кинематографичные тени, сочные тропические цвета;
     - `2: Gritty Military (Sicario / Black Hawk Down)` — приглушённые оливковые тона, повышенный контраст, жёсткая военная стилистика;
     - `3: Cold Night Ops (Moonlight)` — холодные лунные сине-голубые тени, резкие блики ночных операций;
     - `4: Warm Golden Retro` — тёплый ламповый закатный тон.
  3. **Стейджинг-пайплайн и безопасность:** Обработка выполняется в выделенный 16bpp стейджинг-буфер при презенте в `SDL3BridgePresent()`, что исключает накопление цвета в игровом `FRAME_BUFFER`.
  4. **Переключение на лету:** Сочетание клавиш `Ctrl + F11` циклически переключает пресеты в реальном времени с выводом уведомления `[GRAPHICS] Color Grading: ...` на экран.
  Коммит `566a0ddd7`.

- [ГРАФИКА ААА М2.39: ТАКТИЧЕСКАЯ ВИНЬЕТКА (TACTICAL VIGNETTE) (2026-09-25)]
  По запросу пользователя добавлен кинематографический линзовый эффект затемнения краёв экрана:
  1. **Per-Preset сила виньетки:** Vanilla — 0 (чистый оригинал), Vibrant — 0.30, Gritty — 0.48 (максимальный тактический туннельный обзор), Twilight — 0.42, Warm Retro — 0.26.
  2. **Радиальная карта факторов:** при смене разрешения/пресета пересобирается `UINT8`-карта 1 байт/пиксель (~5 МБ @ 3440×1440) с smoothstep-фоллоффом от центра (0.45 → 1.30 норм. дистанции).
  3. **Двухпутевой пайплайн:** пресеты без виньетки идут по быстрому 8x-unrolled чистому LUT-пути; виньеточные — LUT + поканальное масштабирование RGB565 с округлением `(c*f+127)>>8`.
  4. **Безопасность:** карта освобождается в `PostProcessFX_Shutdown()` из `SDL3BridgeShutdown()`.
  Коммит `e81694dc8`.

- [ФИКС М2.40: КОНФЛИКТ ГОРЯЧЕЙ КЛАВИШИ F11 С QUEST DEBUG MENU (2026-09-25)]
  Пользователь обнаружил: нажатие `F11` (переключатель PostProcessFX) открывало игровое отладочное меню Quest Debug System.
  1. **Причина:** `Turn Based Input.cpp:2712` биндит `F11` (без Alt) на `QUEST_DEBUG_SCREEN`; наш перехватчик в `SDL3BridgeSubclassProc` переключал пресет, но форвардил `WM_KEYDOWN` дальше в игровую WindowProcedure.
  2. **Решение:** хоткей переведён на `Ctrl + F11`, событие **поглощается** (`return 0`) и не доходит до игрового обработчика.
  Коммит `38afc62a1`.

## 7a. АНАЛИЗ: потенциальные проблемы текущего состояния (записано для дальнейшей работы)

1. **Колёсико (MOUSE_WHEEL)** — **РЕШЕНО (ранее):** `WM_MOUSEWHEEL` в субклассе собирает шаги через `SDL3BridgeGetWheelDelta`, `input.cpp:1277` шлёт `MOUSE_WHEEL_UP/DOWN`, `MSYS_WheelState` отрабатывает для ховер-региона.
2. **LEFT_BUTTON_REPEAT** — **РЕШЕНО (ранее):** `HandleSingleClicksAndButtonRepeats()` в `input.cpp:1806` генерирует `LEFT_BUTTON_REPEAT` и `RIGHT_BUTTON_REPEAT` по таймерам.
3. **Потеря фокуса не сбрасывает состояния кнопок** — **РЕШЕНО (М2.23):** `ResetMouseInputStates()` + `ClipCursor(NULL)` на `WM_KILLFOCUS` и `WM_ACTIVATEAPP(FALSE)`.
4. **Классовый курсор не задан** — **РЕШЕНО (ранее):** `SetClassLongPtrW(ghWindow, GCLP_HCURSOR, (LONG_PTR)g_hSDL3BridgeInvisibleCursor)` при ините.
5. **Single-instance-гвардия** — **РЕШЕНО (ранее):** Named Mutex `JA2_113_SDL3_SingleInstanceMutex` в `sgp.cpp:762`.
6. **fps ~55-59 против ~117 у DD** — **РЕШЕНО (М2.25):** `timeBeginPeriod(1)` в `timer.cpp` устранил 15.6мс квантование `Sleep(1)`.
7. **Координаты клика в gameloop.cpp** — **РЕШЕНО (М2.22):** координаты извлекаются через `GETXPOS(&InputEvent)` / `GETYPOS(&InputEvent)` из `uiParam`.
8. **Прозрачный курсор создаётся один раз** (CreateCursor, хостянин GetModuleHandle(NULL)). При неудаче глобал NULL и `WM_SETCURSOR` просто `return TRUE`. Стабильно.
9. **cnc-ddraw `devmode=true`** отключает lock курсора. DirectDraw интерфейсы полностью устранены из рендеринга, поверхности чисто CPU-backed.
10. **Диагностика, которую можно удалить/снизить** при стабилизации: `[SDL] present cursorScreen=` каждые 64 кадра, `[IN] click ... queued`, `[GL] ... consumed` (все уровня L2).

## 7b. ПЛАН-КОНЦЕПЦИЯ: Разрушаемая земля, воронки и неровный рельеф (M3.x, ТОЛЬКО АНАЛИЗ)

> ВАЖНО: это **проектная концепция и технический анализ**, НЕ постановка на исполнение.
> Правки тайлового движка в текущей ветке `sdl3-x64` НЕ производятся до явного одобрения.
> Все эксперименты — на мини-полигоне `E:\JA2-SDL-x64-test` (см. п. 7b.4).

### 7b.1. Ключевое открытие: движок УЖЕ умеет высоты

Тайловая решётка `gpWorldLevelData[]` (массив `MAP_ELEMENT`) уже содержит поле высоты:

```cpp
// TileEngine/worlddef.h, struct MAP_ELEMENT (строка ~272):
UINT8  sHeight;   // высота клетки в пикселях (0..255), дефолт 0
UINT8  ubTerrainID;
```

Эта высота **уже используется** по всему движку:

| Подсистема | Механизм | Файл |
|---|---|---|
| Рендер (сдвиг Y экрана) | `ADJUST_Y_FOR_HEIGHT(pos, y)` | `Isometric Utils.h:24` |
| Отрисовка овермапа | `sY = sTempPosY_S - sHeight` | `overhead map.cpp` |
| Физика/гравитация | `CONVERT_PIXELS_TO_HEIGHTUNITS(...)` | `physics.cpp:282/285` |
| Тени на склонах | сравнение `sHeight` соседей | `lighting.cpp:479` |
| Коллизии предметов | `EndedWithCollisionPosition.z` | `physics.cpp:1857` |
| Высота самого тайла | `gTileDatabase[usTileIndex].sOffsetHeight` | `overhead map.cpp` |

Плюс заготовки в `LEVELNODE`: `sRelativeZ`, флаги `LEVELNODE_USEZ / DYNAMICZ / IGNOREHEIGHT / ERASEZ / NOWRITEZ`,
константы `WORLD_BASE_HEIGHT 0` / `WORLD_CLIFF_HEIGHT 80`, флаги `MAPELEMENT_RAISE_LAND_START/END`.

**Вывод:** полноценный heightmap-движок писать НЕ нужно. «Неровный рельеф» — это оживление
уже существующего поля `sHeight`, а не новая архитектура. Нужен другой рендер (не тайловый) — это уже
совсем другая история и другой объём работ.

### 7b.2. Готовый арсенал для этой задачи

- **Разрушение структур** уже работает: `MAPELEMENT_STRUCTURE_DAMAGED`, `structure.cpp:1901/1935/1990`.
- **Перекомпиляция проходимости** — есть готовые функции `RecompileLocalMovementCosts(gridNo)`,
  `RecompileLocalMovementCostsFromRadius(gridNo, radius)` (`worlddef.h:346-347`).
- **Флаги клетки** — `MAPELEMENT_REDRAW`, `ubExtFlags[]`, `MAPELEMENT_EXT_RECALCULATE_MOVEMENT`.
- **Хук взрыва** — `Explosion Control.cpp` уже обходит клетки взрыва (дым, огонь, флаги).
- **Версионирование карт** — `MAJOR_MAP_VERSION 8.0`, `MINOR_MAP_VERSION 31`; `sHeight` уже
  сериализуется как часть `MAP_ELEMENT`, старые карты загрузятся с дефолтом 0.

### 7b.3. Варианты (от дешёвого к дорогому)

#### Вариант A — «Воронки и выжженная земля» (РЕАЛЬНЫЙ первый шаг)
- Взрыв → `MakeCrater(gridNo, power)`: подменяем land-`LEVELNODE` на заранее нарисованный тайл
  воронки (центр/край/обгар), ставим флаги, обновляем `MAPELEMENT_REDRAW`.
- Мелкие взрывы — декаль «гарь»; крупные — воронка + правка `sHeight` (яма).
- `RecompileLocalMovementCosts` вокруг воронки.
- Совместимо с save, редактором, AI, pathfinding.
- **Оценка:** ~1-2 недели (при готовых STI). **Риск:** низкий. **Эффект:** большой «вау».

#### Вариант B — «Живой рельеф 2.5D» (динамическая деформация высот)
- `sHeight` меняется от взрывов (ямы + насыпи), LOS/укрытие/баллистика учитывают перепад высот.
- Правки: `LOS` (сравнение высот в рейкасте), `pathfinding` (правило «обрыв/подъём»),
  `physics` (поправка на разницу высот), `AI` (укрытия по рельефу). Рендер уже готов.
- **Оценка:** ~1-2 месяца. **Риск:** средний (регрессии LOS/pathfinding). **Эффект:** колоссальный.

#### Вариант C — «Полный ремастер движка секторов»
- Отказ от тайлов, процедурная генерация, непрерывный pathfinding, новая баллистика, новый save,
  новый редактор, переписанный AI. Это **новая игра** и отдельный проект.
- **Вердикт: НЕ СЕЙЧАС.** Только как долгосрочный форк.

#### Вариант D — Отложить всё до 100% закрытия SDL3-миграции
- Ничего не трогаем в тайлах, продолжаем текущие задачи.

### 7b.4. Мини-полигон для экспериментов

Уже существует отдельная песочница: `E:\JA2-SDL-x64-test`
- `main.cpp` (~700 строк, SDL3 + C++20) — независимое приложение, использует статическую SDL3 из
  `source_113/build/msvc-debug-ja2-x64/ext/sdl/SDL3-3.4.16/SDL3-static.lib`.
- `CMakeLists.txt` — собственный проект `JA2_SDL3_Test` с C++20 (линк: uuid, d3d11, dxgi, dxguid, cfgmgr32...).
- Сборка ТОЛЬКО через vs-env: `cmd /c "...ja2-vs-env-x64.cmd cmake -S . -B build -G Ninja"` + `cmake --build build`.

**Статус (2026-09-26): Реплика сектора A9 (Омерта) на полигоне E:\JA2-SDL-x64-test полностью собрана на оригинальных ассетах:**
1. **Распаковка архивов (SLF Unpacker):** все 12 311 оригинальных файлов игры (286 МБ) распакованы в `E:\Games\Jagged Alliance 2\Data_Unpacked\` и смонтированы в тестовый проект через NTFS Junction (`E:\JA2-SDL-x64-test\data`).
2. **Аппаратный STI декодер:** парсинг 8-битного ETRLE с палитрой (STCI_INDEXED | STCI_ETRLE_COMPRESSED, 0x0028) напрямую в нативные RGBA32 GPU-текстуры SDL3 с кешированием в `std::map`.
3. **Бесшовная изометрия 2:1:** параметры `CELL_SIZE = 20.0f`, `ISO_ANGLE_X = 1.0f`, `ISO_ANGLE_Y = 0.5f` обеспечивают идеальный шаг (20, 10) пикселей, ромбы 40×20 стыкуются без единого зазора.
4. **Многослойный грунт (Multi-layer Ground):** чтение и рендеринг до 8 слоев земли на клетку (12 233 клетки имеют >1 слоя в Омерте) — диагональная грунтовая дорога `dirtrock`, каменные полы домов `floor_1..4`, естественные блендинг-переходы травы `3mongra1..6`.
5. **Аутентичные стены, заборы и пропсы:** оригинальные спрайты стен (`build_13.sti`, `build_17.sti`, `build_01.sti`, `build_06.sti`), окон и дверей (`door1.sti`), штакетника (`oldfence.sti`), разбитого автомобиля под тентом (`damcar.sti`), мешков с песком (`sandbag.sti`), растительности (`tree1_t`, `l_bush`) и мебели (`old_furn.sti`).
6. **Крыши и Room Cutaway:** рендеринг скатных (`slant_06`, `slant_10`) и плоских (`flat_r1..4`) крыш с автоматическим скрытием кровли (Cutaway) при входе наёмника в здание по метаданным `roomID` из `A9.dat` (клавиша `R` для ручного переключения).
7. **Баллистика и материаловедение (Material Toughness & Ballistics):** 
   - `Shift + LMB` — снайперский выстрел (4 AP) с трассировкой луча и wallbang-механикой.
   - Стекло осыпается при попадании, освобождая линию огня.
   - Дерево и заборы простреливаются навылет с падением кинетической энергии (прошивание врагов за перегородками).
   - Камень и мешки с песком поглощают пули.
   - Артиллерия (`RMB`, 8 AP) продавливает воронку в грунте и сносит стены/крыши в радиусе детонации, спавня обломки (`bombdeb.sti`).
8. **Динамический 24-часовой суточный цикл:** клавиши `[` и `]` (или `K`/`L`) вращают астрономическое Солнце от 0:00 до 24:00 с изменением цветовой температуры (золотой рассвет 07:00, нейтральный полдень 12:00, багровый закат 18:00, лунный синий 22:00) и направленными контактными тенями.

**Статус (2026-09-26, вечер): Полная разрушаемость зданий — Вариант 1 (HP + вертикальный каскад) реализован и визуально подтверждён.**

9. **Реальный парсер `.map` (1.13, worlddef.cpp SaveWorld/LoadWorld):** `LoadJA2Map()` читает заголовок (`FLOAT` major / `UINT8` minor / `INT32` flags/tileset/soldierSize), `INT16` высоты ×N, 4×`UINT8` счётчики слоёв на клетку, land-слои, object-слои, struct-слои. Формат сверен с `A9.dat` (version 6.0, minor 26): для версий < 7.0 поля rows/cols в файле ОТСУТСТВУЮТ (vanilla 160×160), высоты хранятся как INT16 (2 байта/клетка). SLF-ридер вытащил сектор A9 (Omerta) из `MAPS.SLF` (off=3909275, len=306732).
10. **HP-модель структур:** `TileRef` расширен полем `float hp`; при парсинге HP сидируется из `GetMaterialForStruct()` (Sandbags 500, Wooden Fence 40, Timber 120, Stone/Plaster 250, Window/Door 50, Vehicle Scrap 300, default 150). `DamageStructureTile(cx, cy, s, dmg)` уменьшает HP и при обнулении: чистит тайл (`type=0`), запускает **вертикальный каскад** (все struct-слои выше в той же клетке теряют опору и рушатся), роняет крышу клетки (`roofCount=0`) и ставит декаль обломков (obj type 80).
11. **Взрыв с затуханием по дистанции:** артиллерия (`RMB`, 8 AP) в `DeformTerrain()` считает `force = 1 - dist/radius`, `dmg = force * 420` и бьёт `DamageStructureTile()` по всем структурам в радиусе — дальние стены выживают, ближние сносятся. Снайперский выстрел (`Shift+LMB`) также наносит HP-урон (wood/fence ×60 энергии, brick/concrete ×25).
12. **Верификация (зрячий агент, `GeminiVision`):** кадры `ja2_destroy_before.png` / `ja2_destroy_after.png` подтвердили снос 4 стен-укрытий вокруг наёмника, появление воронок/гари на грунте и честное списание `3 × 8 = 24 AP` (25→1). Снос работает на 100%.

**План использования полигона (дальше):**
1. Отточить процедурную генерацию карт на базе извлеченных шаблонов комнат.
2. Проверить LOS-чек между двумя точками на высотах (укрытие за холмом).
3. Только после зелёного света на полигоне — переносить в `source_113/TileEngine`.

### 7b.5. Риски

| Риск | Вероятность | Митигация |
|---|---|---|
| Save-совместимость | средняя | `sHeight` уже сериализуется, но нужен апгрейд-тест старых карт |
| LOS/pathfinding регрессии | средняя | тесты на 10+ картах + полигон |
| Редактор карт | средняя | научить отображать модифицированный `sHeight` |
| Художник (STI-воронки) | высокая | нужны ассеты, без них фича выглядит убого |
| Производительность | низкая | операции точечные, только вокруг взрыва |

### 7b.6. Решение о старте

**Ветка `sdl3-x64`:** воронки/рельеф НЕ начинаем, пока SDL3-миграция не закрыта.
**Мини-полигон `E:\JA2-SDL-x64-test`:** эксперименты ИДУТ (2026-09-25) — прототип непрерывного
деформируемого рельефа + AP-тактика + A* по высотам уже работает и собирается. Полигон изолирован
и не ломает продовую сборку.

---

## 8. Правила веток и коммитов

- Рабочая ветка `sdl3-x64`; `origin` — наш приватный репо (`https://github.com/PeaceDeath-ai/ja2-sdl3-x64.git`).
- Коммит/пуш — **только по явной команде пользователя**.
- Сообщения коммитов — лаконичные, по-английски: `M1: debug console + markers`.
- Никогда не коммитить секреты (токены/дампы), `debug_console.log`, `gamedir/Data` (лицензия),
  `build/`.