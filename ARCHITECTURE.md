# JA2 1.13 SDL3-x64: Полная архитектурная структура проекта («Что, Откуда и Куда»)

> Документ создан как исчерпывающий технический справочник по всей архитектуре проекта Jagged Alliance 2 v1.13, мигрированного на SDL3 (3.4.x) под Windows x64 и стандарт C++20.
> Описывает жизненный цикл от `WinMain` до `GameLoop`, граф экранов, конвейер кадра, подсистему ввода, звуковой слой, стратегический/тактический движки и полную систему дебаг-маркеров (`DBGC`).

---

## Содержание
1. [Стек технологий и сборочная цепочка](#1-стек-технологий-и-сборочная-цепочка)
2. [Топография каталогов и модулей](#2-топография-каталогов-и-модулей)
3. [Граф зависимостей подсистем (Layer Architecture)](#3-граф-зависимостей-подсистем-layer-architecture)
4. [Жизненный цикл игры: от WinMain до игрового цикла](#4-жизненный-цикл-игры-от-winmain-до-игрового-цикла)
5. [Граф экранов (Screens Lifecycle) и таблица диспетчеризации](#5-граф-экранов-screens-lifecycle-и-таблица-диспетчеризации)
6. [Архитектура видеомоста (Win32 & SDL3 Bridge) и конвейер кадра](#6-архитектура-видеомоста-win32--sdl3-bridge-и-конвейер-кадра)
7. [Подсистема ввода (Input Pipeline)](#7-подсистема-ввода-input-pipeline)
8. [Звуковой движок (SDL3 Audio Streams & Cache)](#8-звуковой-движок-sdl3-audio-streams--cache)
9. [Игровые часы, таймеры и сжатие времени (Game Clock)](#9-игровые-часы-таймеры-и-сжатие-времени-game-clock)
10. [Сквозной трейс: «Старт кампании -> Высадка в Омерте (A9)»](#10-сквозной-трейс-старт-кампании---высадка-в-омерте-a9)
11. [Справочник диагностических маркеров (DBGC Markers Reference)](#11-справочник-диагностических-маркеров-dbgc-markers-reference)
12. [Критические инварианты и архитектурные грабли](#12-критические-инварианты-и-архитектурные-грабли)

---

## 1. Стек технологий и сборочная цепочка

- **Стандарт языка:** C++20 (ISO/IEC 14882:2020), режим компилятора `/std:c++20`.
- **Платформа и архитектура:** Win32 API x86-64 (AMD64 / Windows 10/11 x64).
- **Сборочная система:** CMake (версия 3.25+) с генератором `Ninja`.
- **Компилятор:** MSVC x64 (Visual Studio 2022 Build Tools).
- **Сборочный скрипт:**
  ```bat
  cmd /c "C:\Users\eugen\AppData\Local\Temp\opencode\ja2-vs-env-x64.cmd cmake --build build\msvc-debug-ja2-x64 --target JA2 -- -k 0"
  ```
  Исполняемый файл всегда ложится в `source_113/gamedir/JA2.exe`.
  Отладочные символы — `source_113/gamedir/JA2.pdb`.

### Внешние библиотеки (`source_113/ext/`):
| Библиотека | Расположение | Назначение |
|---|---|---|
| **SDL3 (3.4.16)** | `ext/sdl/SDL3-3.4.16` | Оконная подсистема, GPU-акселерированный рендерер, аудиоустройства и потоки |
| **VFS** | `ext/VFS` | Виртуальная файловая система: монтирование директорий, приоритеты модов, чтение `.slf`-архивов |
| **expat** | `ext/expat` | Потоковый XML-парсер игровых таблиц (оружие, броня, предметы, настройки) |
| **lua (5.1.5)** | `ext/lua-5.1.5` | Скриптование диалогов, событий и квестов |

---

## 2. Топография каталогов и модулей

```
source_113/
├── sgp/                 # Standard Gaming Platform (Слой абстракции ОС и железа)
│   ├── video.cpp/.h     # Окно, мост SDL3, буферы DirectDraw (legacy fallback), блиттеры
│   ├── soundman.cpp/.h  # Аудиосистема: замена FMOD/DirectSound на SDL3 audio device/streams
│   ├── input.cpp/.h     # Обработка мыши/клавиатуры, очереди событий SGP, оконный субклассинг
│   ├── sgp.cpp          # WinMain, SEH Exception Filter, главный цикл Windows, аллокации памяти
│   ├── DebugConsole.cpp # Дебаг-консоль (AllocConsole + запись в debug_console.log)
│   ├── crash_report.cpp # Стек-трейс и дампы падений (crash_report_NNN.txt)
│   ├── FileMan.cpp      # Файловые операции SGP поверх VFS
│   └── Font.cpp         # Рендер растровых шрифтов 1.13
│
├── Ja2/                 # Игровое ядро и диспетчер экранов
│   ├── Init.cpp         # InitializeJA2(): загрузка XML-баз, звуков, анимаций, движков
│   ├── gameloop.cpp     # GameLoop(): вызовы экранов, апдейт часов, инпута и кадра
│   ├── Screens.cpp      # Таблица GameScreens[MAX_SCREENS] (Init/Handle/Shutdown)
│   ├── gamescreen.cpp   # Тактический экран (GAME_SCREEN): вертолёт, анимации, бойцы
│   ├── MainMenuScreen.cpp # Главное меню (Start New Game, Load, Options, Exit)
│   ├── GameInitOptionsScreen.cpp # Выбор сложности, Sci-Fi/Realistic, системы навыков
│   └── screenids.h      # Идентификаторы экранов (GAME=5, MAP=9, LAPTOP=10 и т.д.)
│
├── Strategic/           # Стратегический уровень (Глобальная карта Арулько)
│   ├── strategicmap.cpp # Переход между секторами, зум карты (BeginLoadScreen), EnterSector
│   ├── mapscreen.cpp    # Обработка ввода на карте, клавиатурные шорткаты, сжатие времени
│   ├── Map Screen Interface.cpp # Логика UI карты, сжатие времени (HandleTimeCompress...)
│   ├── Map Screen Interface Bottom.cpp # Нижняя панель карты, стрелки сжатия времени
│   ├── Map Screen Helicopter.cpp # Логика вертолёта (InitHelicopterEntranceByMercs, маршруты)
│   ├── Game Clock.cpp   # Часы игры: X0, X1, 5MIN, 15MIN, 60MIN, варп времени
│   ├── Game Init.cpp    # InitNewGame(): стартовые финансы, письма Энрико, лэптоп
│   ├── Campaign Init.cpp# Инициализация шахт, городов, гарнизонов ПВО
│   └── Strategic AI.cpp # Логика перемещения патрулей Дейдранны по секторам
│
├── Tactical/            # Тактический уровень (Изометрический пошаговый симулятор)
│   ├── Overhead.cpp     # Тактический диспетчер (ExecuteOverhead, фазы ходов, AI, бой)
│   ├── Soldier Control.cpp # Наёмники (SOLDIERTYPE), статы, инвентарь, AP, ранения
│   ├── Interface.cpp    # Тактический UI (портреты, выбор режима огня, стойки)
│   ├── Handle UI.cpp    # Обработка кликов мыши на поле боя
│   ├── Animation Control.cpp # Скелетные/спрайтовые анимации перемещений и выстрелов
│   └── Weapons.cpp      # Баллистика, расчёт урона, типы патронов, пробитие брони
│
├── TileEngine/          # Изометрический тайловый движок
│   ├── renderworld.cpp  # Отрисовка мира, ландшафта, стен, крыш, декалей (ShowDecal)
│   ├── isometric utils.cpp # Координатные преобразования: GridNo (мир) <-> (X, Y) экран
│   ├── Render Dirty.cpp # Dirty-rect очередь перерисовки, BlitBufferToBuffer
│   ├── worlddat.cpp     # Загрузка карты сектора (LoadWorld -> бинарники .DAT)
│   └── lighting.cpp     # Динамическое и статическое освещение (день/ночь, фонари)
│
├── Laptop/              # Ноутбук наёмников
│   ├── laptop.cpp       # Окно лэптопа (LAPTOP_SCREEN=10), окна программ, почта
│   ├── AIM.cpp          # Сайт вербовки A.I.M. (досье, контракты, экипировка)
│   ├── MERC.cpp         # Сайт вербовки M.E.R.C. (Спек)
│   ├── Finances.cpp     # Банковский баланс и история транзакций
│   └── BobbyR.cpp       # Интернет-магазин оружия Bobby Ray's
│
├── Utils/               # Служебные компоненты
│   ├── Sound Control.cpp# Высокоуровневый плеер звуков (PlayJA2SampleFromFile)
│   ├── Music Control.cpp# Фоновая музыка и поллинг аудиопотоков (MusicPoll)
│   ├── Timer Control.cpp# Таймеры (GetJA2Clock, такты реального времени)
│   └── Message.cpp      # Лог сообщений внизу экрана (Message, ScreenMsg)
│
└── gamedir/             # Рабочий каталог для исполнения
    ├── JA2.exe          # Запускаемый файл
    ├── Ja2.ini          # Конфигурация окна, разрешения, консоли
    ├── debug_console.log# Главный лог с таймстампами
    └── Data-1.13/       # Ресурсы игры, звуки, спрайты, XML-файлы
```

---

## 3. Граф зависимостей подсистем (Layer Architecture)

```
                     ┌─────────────────────────────┐
                     │   WinMain / OS Entry Point  │
                     └──────────────┬──────────────┘
                                    │
                                    ▼
       ┌────────────────────────────────────────────────────────┐
       │             SGP (Standard Gaming Platform)             │
       │   - SDL3 Window & Renderer (video.cpp)                 │
       │   - SDL3 Audio Streams (soundman.cpp)                  │
       │   - Input Subclassing & Queue (input.cpp)              │
       │   - Virtual File System (VFS)                          │
       │   - Memory, Fonts, Math, Debug Console                 │
       └────────────────────────────┬───────────────────────────┘
                                    │
                                    ▼
       ┌────────────────────────────────────────────────────────┐
       │             Ja2 Core & Screen Dispatcher               │
       │   - Screens Table: GameScreens[MAX_SCREENS]            │
       │   - Main Game Loop: GameLoop() in gameloop.cpp         │
       │   - InitializeJA2() in Init.cpp                        │
       └──────┬─────────────────────┬────────────────────┬──────┘
              │                     │                    │
              ▼                     ▼                    ▼
   ┌────────────────────┐ ┌───────────────────┐ ┌───────────────────┐
   │  Strategic Layer   │ │  Tactical Layer   │ │   Laptop Layer    │
   │ - mapscreen.cpp    │ │ - Overhead.cpp    │ │ - laptop.cpp      │
   │ - Game Clock       │ │ - Soldier Control │ │ - AIM / MERC      │
   │ - Helicopter / A9  │ │ - Combat / APs    │ │ - Finances / Mail │
   │ - Sector Movement  │ │ - Bullet Physics  │ │ - Bobby Ray's     │
   └──────────┬─────────┘ └─────────┬─────────┘ └─────────┬─────────┘
              │                     │                     │
              └─────────────────────┼─────────────────────┘
                                    │
                                    ▼
       ┌────────────────────────────────────────────────────────┐
       │           TileEngine & Isometric World Render          │
       │   - worlddat.cpp (LoadWorld 'A9.DAT')                  │
       │   - renderworld.cpp (Isometric terrain & structures)   │
       │   - Render Dirty.cpp (Dirty rectangles blitting)       │
       │   - lighting.cpp (Day/Night cycle light maps)          │
       └────────────────────────────┬───────────────────────────┘
                                    │
                                    ▼
       ┌────────────────────────────────────────────────────────┐
       │                 FRAME_BUFFER (RGB 565)                 │
       │                            │                           │
       │             SDL3BridgePresent() [video.cpp]            │
       │                            │                           │
       │       SDL_UpdateTexture -> SDL_RenderPresent           │
       └────────────────────────────┬───────────────────────────┘
                                    │
                                    ▼
                     ┌─────────────────────────────┐
                     │  Physical Monitor (4K/UHD)  │
                     └─────────────────────────────┘
```

---

## 4. Жизненный цикл игры: от WinMain до игрового цикла

### ЭТАП I: Старт процесса (`sgp/sgp.cpp: WinMain`)
1. **`DebugConsole_Init()`**: считывает `DEBUG_CONSOLE = TRUE` из `Ja2.ini`, аллоцирует Win32-консоль (`AllocConsole`) и открывает `debug_console.log`.
2. **Single-Instance Guard**: проверяет именованный мьютекс `JA2_113_SDL3_SingleInstanceMutex`. Если игра уже запущена — переводит существующее окно на передний план и завершает дубликат.
3. **`InitializeRandom()`**: инициализирует генератор случайных чисел.
4. **`ProcessJa2CommandLineBeforeInitialization()`**: разбор параметров командной строки.
5. **`DisableProcessWindowsGhosting()`**: защищает окно от зависания Windows «(Не отвечает)» при долгой загрузке или Alt-Tab.
6. **`InitializeStandardGamingPlatform()`**:
   - `InitializeMemoryManager()`
   - `InitializeFileManager()`
   - `InitializeInputManager()`: инициализирует структуры очередей клавиатуры и мыши.
   - `InitializeVideoManager()` -> `InitSDL3Bridge()`:
     - `SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)`.
     - `SDL_CreateWindow()`: создание целевого окна.
     - `SDL_GetPointerProperty(..., SDL_PROP_WINDOW_WIN32_HWND_POINTER)`: извлечение нативного `HWND` в `ghWindow`.
     - `SetWindowLongPtrW`: установка перехватчика сообщений `SDL3BridgeSubclassProc`.
     - `SDL_CreateRenderer()`: создание видеорендерера (VSync = off).
     - `SDL_CreateTexture()`: стриминговая текстура в формате `RGB565` под размер `FRAME_BUFFER`.
     - Загрузка фоновой текстуры Backdrop (для Ultra-Wide экранов).
     - `CreateCursor`: генерация прозрачной маски курсора 32x32.
     - `InitializePrimaryVideoSurfaces()`: выделение памяти под `FRAME_BUFFER`, `guiRENDERBUFFER`, `guiSAVEBUFFER`.
   - `vfs_init::initVirtualFileSystem()`: монтирование виртуальной файловой системы из `vfs_config.JA2113.ini`.
   - `InitJA2SplashScreen()`: подготовка сплэш-скрина.
   - `InitializeClockManager()`: запуск базового таймера миллисекунд (`GetJA2Clock`).
   - `InitializeSoundManager()`: открытие аудиоустройства через `SDL_OpenAudioDevice` и выделение таблиц `pSampleList` и `pSoundList`.

### ЭТАП II: Загрузка игровых данных (`Ja2/jascreens.cpp` & `Ja2/Init.cpp`)
1. Главный цикл переходит в `CallGameLoop(false)` -> `SGPGameLoop()`.
2. Активным экраном выставляется **`INIT_SCREEN` (4)** (`InitScreenHandle` в `jascreens.cpp`).
3. Шаг 1 `InitScreenHandle`: вызов **`InitializeJA2()`** (`Ja2/Init.cpp`):
   - `LoadExternalGameplayData()`: парсинг сотен XML-таблиц (Items.xml, Weapons.xml, Ammo.xml и т.д.).
   - `LoadAllExternalText()`: загрузка строк локализации и `.edt`-файлов.
   - `InitJA2Sound()`: инициализация таблицы звуковых индексов.
   - `InitializeSystemVideoObjects()`: загрузка системных спрайтов интерфейса.
   - `InitAnimationSystem()`: инициализация дерева анимаций наёмников.
   - `InitLightingSystem()`: расчёт световых таблиц палитры.
   - `InitalizeDialogueControl()`: очереди диалогов и субтитров.
   - `InitStrategicEngine()` & `InitStrategicMovementCosts()`: карта секторов Арулько.
   - `InitTacticalEngine()`: структуры солдат и тактического поля боя.
   - `InitializeWorld()`: обнуление тайлового мира.
4. Шаг 2 `InitScreenHandle`: вызов `InitMainMenu()`.
5. Переключение активного экрана на **`MAINMENU_SCREEN` (15)**.

### ЭТАП III: Главный цикл кадра (`GameLoop()` в `Ja2/gameloop.cpp`)
Каждая итерация цикла выполняет строго упорядоченный конвейер:
```
1. DequeueEvent(&InputEvent)           # Извлечение кликов и кнопок из очереди SGP
2. if (guiPendingScreen != NO_SCREEN)   # Проверка отложенной смены экрана
     HandleNewScreenChange(...)
3. uiOldScreen = (*GameScreens[guiCurrentScreen].HandleScreen)() # ВЫПОЛНЕНИЕ ЛОГИКИ ЭКРАНА
4. if (uiOldScreen != guiCurrentScreen) # Если экран запросил переключение
     HandleNewScreenChange(uiOldScreen, guiCurrentScreen)
     guiCurrentScreen = uiOldScreen
5. UpdateClock()                       # Шаг игрового времени (в зависимости от компрессии)
6. RefreshScreen(NULL)                 # Рендер буфера и вывод через SDL3BridgePresent()
```

---

## 5. Граф экранов (Screens Lifecycle) и таблица диспетчеризации

Все экраны зарегистрированы в таблице `Screens GameScreens[MAX_SCREENS]` (`Ja2/Screens.cpp`):

| ID | Имя экрана | Функция Handler | Назначение |
|---|---|---|---|
| **0** | `EDIT_SCREEN` | `EditScreenHandle` | Встроенный редактор карт секторов |
| **1** | `SAVING_SCREEN` | `SavingScreenHandle` | Индикатор сохранения игры |
| **2** | `LOADING_SCREEN` | `LoadingScreenHandle` | Индикатор загрузки карты |
| **3** | `ERROR_SCREEN` | `ErrorScreenHandle` | Экран критической ошибки |
| **4** | `INIT_SCREEN` | `InitScreenHandle` | Инициализатор данных (`InitializeJA2`) |
| **5** | `GAME_SCREEN` | `MainGameScreenHandle` | **Тактический экран боя и высадки** |
| **9** | `MAP_SCREEN` | `MapScreenHandle` | **Стратегическая карта Арулько** |
| **10** | `LAPTOP_SCREEN` | `LaptopScreenHandle` | **Ноутбук (AIM, почта, финансы)** |
| **13** | `FADE_SCREEN` | `FadeScreenHandle` | Плавное затемнение между экранами |
| **14** | `MSG_BOX_SCREEN` | `MessageBoxScreenHandle` | Модальные диалоговые окна |
| **15** | `MAINMENU_SCREEN`| `MainMenuScreenHandle` | Главное меню игры |
| **17** | `SAVE_LOAD_SCREEN`| `SaveLoadScreenHandle`| Список слотов сохранения/загрузки |
| **18** | `OPTIONS_SCREEN` | `OptionsScreenHandle` | Меню настроек (звук, графика) |
| **21** | `GAME_INIT_OPTIONS_SCREEN` | `GameInitOptionsScreenHandle` | Выбор сложности новой игры |
| **23** | `INTRO_SCREEN` | `IntroScreenHandle` | Проигрывание Smacker-видеороликов |

---

## 6. Архитектура видеомоста (Win32 & SDL3 Bridge) и конвейер кадра

### 1. Отсутствие окна DirectDraw
Исторический `ddraw.dll` / `DirectDrawCreate` полностью отсоединён от отображения. Единственное видимое окно на рабочем столе создаётся SDL3:
```cpp
SDL_Window* g_pSDL3BridgeWindow = SDL_CreateWindow(
    "Jagged Alliance 2 - 1.13 (SDL3 x64)",
    windowWidth, windowHeight,
    SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY
);
```

### 2. Концепция многослойного рендера («Пирог»)
Для поддержки ультра-широких мониторов (21:9, 32:9) и 4K без искажения пропорций интерфейса:
- **Слой 1 (Backdrop):** Текстура `BACKDROP.bmp`, отмасштабированная на всё физическое окно монитора.
- **Слой 2 (Game Canvas):** Логический буфер игры (например, 1366x768 или 1920x1080), отцентрированный по экрану с сохранением оригинального соотношения сторон.
- **Слой 3 (Tactical Fullscreen):** В тактическом режиме (`GAME_SCREEN`) сектор отрисовывается на всю доступную ширину.

### 3. Цикл кадра (`RefreshScreen` -> `SDL3BridgePresent`):
1. Игра рисует тайлы, спрайты и UI в буфер `FRAME_BUFFER` (память хоста, 16 бит RGB565).
2. Вызывается `SDL3BridgePresent()`:
   - Обновляет стриминговую текстуру SDL3:
     `SDL_UpdateTexture(g_pSDL3Texture, NULL, pFrameBufferPixels, pitch)`. Текстура настроена на `SDL_SCALEMODE_NEAREST` для идеальной резкости пиксель-арта на 4K/1440p.
   - Очищает рендерер: `SDL_RenderClear(g_pSDL3Renderer)`.
   - Рендерит Backdrop: `SDL_RenderTexture(renderer, g_pSDL3BackdropTexture, NULL, NULL)`.
   - Рендерит игровой холст: `SDL_RenderTexture(renderer, g_pSDL3Texture, NULL, &dstFRect)`.
   - Отрисовывает системную плашку и завершает кадр: `SDL_RenderPresent(renderer)`.

### 4. Векторные и DDA блиттеры (SIMD Architecture):
- **SSE2 Color-Key Blitter (`Blt16BPPTo16BPPTrans`):** Полностью векторизован на инструкциях SSE2 (`_mm_loadu_si128`, `_mm_cmpeq_epi16`, `_mm_and_si128`, `_mm_andnot_si128`, `_mm_or_si128`, `_mm_storeu_si128`). Обрабатывает 8 пикселей (16 байт) за одну итерацию без условных переходов, исключая промахи предсказателя ветвлений.
- **Fixed-Point DDA Stretcher (`Blt16BPPTo16BPPStretch`):** Растяжение поверхностей переведено на целочисленный 16.16 DDA-аккумулятор. Внутренний цикл полностью избавлен от 64-битных делений (`/`), что даёт прирост скорости масштабирования до 10-20 раз.

### 5. Клиппинг вьюпорта и изоляция тактического интерфейса:
- Нижняя граница мира `gsVIEWPORT_WINDOW_END_Y` строго зафиксирована на `INTERFACE_START_Y` (`SCREEN_HEIGHT - INTERFACE_HEIGHT`) для панели отряда и `INV_INTERFACE_START_Y` для инвентаря.
- `gClippingRect.iBottom = gsVIEWPORT_WINDOW_END_Y` отсекает любые спрайты бойцов, взрывов и анимаций у верхнего среза панели, исключая наложение мира на панель управления.
- Мышиный скролл вниз триггерится по `gusMouseYPos >= gsVIEWPORT_WINDOW_END_Y - sEdgeMargin`.

### 6. Консоли расширения широкоформатного интерфейса (Combat Intel Wings):
- При `SCREEN_WIDTH > INTERFACE_WIDTH` пространство по бокам от центрированной панели заполняется модулем `Tactical/TacticalHUDWings`:
  - **Левое крыло:** тактическая сводка сектора (название, координаты, время суток), статус отряда, динамическая цветная шкала здоровья команды (Team HP bar), счётчик угрозы в секторе и индикатор фазы хода/режима боя.
  - **Правое крыло:** живой военный радио-терминал с последними боевыми донесениями и репликами наёмников из очереди `pStringS`.
  - Монолитная стальная окантовка объединяет нижнюю треть экрана в единую бесшовную приборную панель без чёрных пустот.

### 7. Кинематографическая постобработка и цветокоррекция (PostProcessFX):
- Внедрён модуль `sgp/PostProcessFX` с аппаратной предрасчитанной 64K LUT таблицей:
  - 5 кинематографических режимов: `Vanilla 1999`, `Vibrant Cinematic` (по умолчанию: глубокий S-контраст и вибранс), `Gritty Military` (приглушённые оливковые тона Sicario), `Cold Night Ops` (лунный синий спектр для ночных операций), `Warm Golden Retro`.
  - Переключение на лету в реальном времени по сочетанию клавиш `Ctrl + F11` с тактическим экранным уведомлением. Событие поглощается в `SDL3BridgeSubclassProc` (`return 0`), чтобы не конфликтовать с игровым биндом `F11` на Quest Debug Menu (`Turn Based Input.cpp:2712`).
  - Высокоскоростной проход (< 0.3 мс на 1080p) через выделенный стейджинг-буфер в `SDL3BridgePresent()`.
- **Тактическая виньетка (M2.39):** per-preset линзовое затемнение краёв экрана (Vanilla 0 / Vibrant 0.30 / Gritty 0.48 / Twilight 0.42 / Warm 0.26). Радиальная `UINT8`-карта факторов (1 байт/пиксель) пересобирается при смене разрешения/пресета; пресеты без виньетки идут по быстрому 8x-unrolled LUT-пути, виньеточные — LUT + поканальное масштабирование RGB565 с округлением. Карта освобождается в `PostProcessFX_Shutdown()`.

---

## 7. Подсистема ввода (Input Pipeline)

1. **Субклассинг:** Оконная процедура SDL3 перехватывается функцией `SDL3BridgeSubclassProc`.
2. **Перехват мыши:**
   - Сообщения `WM_MOUSEMOVE`, `WM_LBUTTONDOWN`, `WM_LBUTTONUP`, `WM_RBUTTONDOWN`, `WM_RBUTTONUP`, `WM_MOUSEWHEEL`.
   - Конвертация координат:
     `SDL3BridgeClientToGame(&MousePos)` пересчитывает физические пиксели окна (например, на мониторе 3440x1440) в логические координаты игры (например, 1366x768).
   - События складываются в очередь SGP: `QueueEvent(LEFT_BUTTON_DOWN, 0, uiParam)`. Координаты извлекаются через макросы `GETXPOS` и `GETYPOS` из `uiParam`.
   - Потеря фокуса: при `WM_KILLFOCUS` или `WM_ACTIVATEAPP(FALSE)` вызывается `ResetMouseInputStates()` и `ClipCursor(NULL)`, предотвращая залипание кнопок и таймеров автоповтора.
3. **Клавиатура:**
   - Сообщения `WM_KEYDOWN`, `WM_KEYUP`, `WM_CHAR`.
   - Трансляция виртуальных клавиш через `gsKeyTranslationTable` -> вызов `KeyDown(wParam, lParam)`.
4. **Обработка в кадре:**
   - В начале `GameLoop()` вызывается `DequeueEvent()`, который передаёт события активному экрану и регионам мыши (`MSYS`).
5. **Управление камерой (ScrollWorld):**
   - Стрелки клавиатуры (`UPARROW`/`DNARROW`/`LEFTARROW`/`RIGHTARROW`) и мышиные зоны у краёв экрана (`sEdgeMargin = 16`) опрашиваются в `ScrollWorld()`.
   - При входе в сектор (`EnterTacticalScreen`) вызывается `ApplyScrolling(gsRenderCenterX, gsRenderCenterY, TRUE, FALSE)` для автоматической калибровки начальной позиции камеры относительно границ сектора, а также сбрасываются все флаги блокировки (`gfIgnoreScrolling`, `gfIgnoreScrollDueToCenterAdjust`, `sSlideTarget`).

---

## 8. Звуковой движок (SDL3 Audio Streams & Cache)

Легаси-библиотеки FMOD и DirectSound удалены. Звуковой слой полностью переписан на чистый **SDL3 Audio Streams API**:

1. **Аудиоустройство:**
   - Открывается при старте: `g_SDL3AudioDevice = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, NULL)`.
2. **Таблица каналов (`pSoundList[128]`):**
   - 128 независимых аппаратных аудиоканалов.
   - Каждый активный канал содержит `SDL_AudioStream* hStream`.
3. **Проигрывание сэмпла (`SoundStartSample`):**
   - WAV загружается из памяти/файла через `SDL_LoadWAV_IO`.
   - Создаётся аудиопоток: `SDL_CreateAudioStream(&wavSpec, NULL)`.
   - Поток привязывается к устройству: `SDL_BindAudioStream(g_SDL3AudioDevice, hStream)`.
   - Данные пушатся в поток: `SDL_PutAudioStreamData(hStream, wavBuf, wavLen)`.
   - Громкость регулируется через `SDL_SetAudioStreamGain`.
4. **Остановка и завершение:**
   - Когда сэмпл отыграл, `SoundStopIndex()` уничтожает поток `SDL_DestroyAudioStream(hStream)` и обнуляет структуру канала.

---

## 9. Игровые часы, таймеры и сжатие времени (Game Clock)

- **Базовый таймер реального времени:** `GetJA2Clock()` возвращает миллисекунды от старта игры (источник — `TimeMS()` на базе `std::chrono`).
- **Прецизионный таймер Windows:** `timeBeginPeriod(1)` в `InitializeClockManager()` задаёт системное квантование 1 мс, исключая статтеры и лаги планировщика ОС (`Sleep(1)` спит ровно 1мс вместо 15.6мс).
- **Игровые часы (`guiGameClock`):** текущее виртуальное время в секундах от начала кампании.
- **Уровни сжатия времени (`giTimeCompressMode`):**
  - `TIME_COMPRESS_X0` (0) — пауза.
  - `TIME_COMPRESS_X1` (1) — нормальное тактическое время (1 сек реального времени = 1 сек игры).
  - `TIME_COMPRESS_5MINS` (2) — стратегическое сжатие (5 минут за такт).
  - `TIME_COMPRESS_15MINS` (3) — 15 минут за такт.
  - `TIME_COMPRESS_30MINS` (4) — 30 минут за такт.
  - `TIME_COMPRESS_60MINS` (5) — 60 минут за такт.
- **Варп времени (`WarpGameTime`):** мгновенный перевод стрелок часов (используется при старте кампании для прыжка с 01:00 на 07:00).

---

## 10. Сквозной трейс: «Старт кампании -> Высадка в Омерте (A9)»

Полный жизненный путь игрока от клика в меню до вертолёта:

```
[1. MAINMENU_SCREEN (15)]
   Клик "Start New Game" -> HandleMainMenuInput() -> NEW_GAME
   Вызов: SetMainMenuExitScreen(GAME_INIT_OPTIONS_SCREEN)
       │
       ▼
[2. GAME_INIT_OPTIONS_SCREEN (21)]
   Игрок настраивает сложность, Sci-Fi, систему навыков.
   Клик "Done" -> gubGIOExitScreen = INIT_SCREEN; ExitGIOScreen()
       │
       ▼
[3. INIT_SCREEN (4)]
   В InitScreenHandle() срабатывает шаг ubCurrentScreen == 4:
   Вызов: InitNewGame(FALSE) (Strategic/Game Init.cpp)
     ├── Инициализация профилей наёмников, стартовых денег ($35,000)
     ├── Стартовые письма от Энрико в почтовом ящике
     ├── SetLaptopExitScreen(INIT_SCREEN)
     └── SetPendingNewScreen(LAPTOP_SCREEN)
       │
       ▼
[4. LAPTOP_SCREEN (10)]
   Открывается рабочий стол лэптопа. Игрок заходит на A.I.M., нанимает наёмников.
   Игрок жмёт кнопку выключения лэптопа (Power Off):
     ExitLaptopDone() -> SetLaptopExitScreen(MAP_SCREEN)
       │
       ▼
[5. MAP_SCREEN (9)] — День 1, 01:00
   Игрок попадает на глобальную карту Арулько.
   Флаги: gTacticalStatus.fDidGameJustStart = TRUE, висит всплывающая подсказка.
   Игрок нажимает ПРОБЕЛ или кликает стрелку сжатия времени:
     ├── mapscreen.cpp: перехват SPACE при Day 1 01:00
     ├── BtnTimeCompressMoreMapScreenCallback(pBtn, LBUTTON_UP)
     ├── RequestIncreaseInTimeCompression()
     ├── SetGameTimeCompressionLevel(TIME_COMPRESS_5MINS)
     └── SetClockResolutionToCompressMode() вызывает:
         HandleTimeCompressWithTeamJackedInAndGearedToGo()
             │
             ├── Шаг 1: SetCurrentWorldSector(9, 1, 0)
             │     └── EnterSector(9, 1, 0)
             │           ├── gfWorldLoaded = FALSE
             │           ├── BeginLoadScreen() (анимация зума карты)
             │           └── LoadWorld("A9.DAT") -> gfWorldLoaded = TRUE (КАРТА В ПАМЯТИ!)
             │
             ├── Шаг 2: InitHelicopterEntranceByMercs()
             │     ├── WarpGameTime(21600): часы прыгают с 01:00 на 07:00 утра
             │     └── gfTacticalDoHeliRun = TRUE (вертолёт взведён!)
             │
             └── Шаг 3: RequestTriggerExitFromMapscreen(MAP_EXIT_TO_TACTICAL)
                   Смена экрана: MAP_SCREEN (9) -> GAME_SCREEN (5)
       │
       ▼
[6. GAME_SCREEN (5) — ТАКТИЧЕСКИЙ РЕЖИМ ОМЕРТЫ]
   Управление передаётся в MainGameScreenHandle() (Ja2/gamescreen.cpp):
     ├── Проверка: gfWorldLoaded == TRUE? (ДА, сектор А9 загружен!)
     ├── Проверка: if (gfTacticalDoHeliRun)
     │     └── StartHelicopterRun()
     │           Звучит рокот винтов, вертолёт Скайрайдера влетает в сектор,
     │           зависает над полянкой и наёмники спускаются по канатам!
     └── Старт тактического боя!
```

---

## 11. Справочник диагностических маркеров (DBGC Markers Reference)

Все маркеры выводятся в консоль и дублируются в `source_113/gamedir/debug_console.log`:

| Префикс | Модуль | Описание события |
|---|---|---|
| `[BOOT]` | `sgp/sgp.cpp` | Старт `WinMain`, параметры командной строки, завершение процесса |
| `[SGP]` | `sgp/sgp.cpp` | Инициализация подсистем платформы SGP (память, видео, VFS) |
| `[INIT-SGP]` | `sgp/sgp.cpp` | Пошаговые чекпоинты инициализации SGP (1: VFS ... 9: Game OK) |
| `[INIT-JA2]` | `Ja2/Init.cpp` | Загрузка игровых XML-баз, текстов, анимаций, стратегического и тактического ядер |
| `[MAINMENU]` | `Ja2/MainMenuScreen.cpp` | Вход в главное меню, нажатие кнопок «Новая игра», «Загрузка» |
| `[GIO]` | `Ja2/GameInitOptionsScreen.cpp` | Экран настроек сложности новой игры, подтверждение старта |
| `[NEW-GAME]` | `Strategic/Game Init.cpp` | `InitNewGame`: создание кампании, стартовые финансы, переход в лэптоп |
| `[MAP-SPACE]` | `Strategic/mapscreen.cpp` | Перехват клавиши ПРОБЕЛ на глобальной карте, проверка условий Дня 1 01:00 |
| `[BTN-MORE]` | `Strategic/Map Screen Interface Bottom.cpp` | Срабатывание коллбэка стрелки сжатия времени |
| `[REQ-INCREASE]`| `Strategic/Map Screen Interface.cpp` | Запрос увеличения скорости компрессии времени |
| `[COMPRESS]` | `Strategic/Game Clock.cpp` | Переключение уровня сжатия часов (X0..60MIN), вызов `HandleTimeCompress...` |
| `[TEAM-JACKED]` | `Strategic/Map Screen Interface.cpp` | Старт высадки первого отряда (`HandleTimeCompressWithTeamJackedIn...`) |
| `[SET-WORLD]` | `Strategic/strategicmap.cpp` | Вызов `SetCurrentWorldSector`, подготовка сектора |
| `[SECTOR]` | `Strategic/strategicmap.cpp` | `EnterSector`: очистка структур, пауза, запуск `BeginLoadScreen` |
| `[LOAD-SCREEN]` | `Strategic/strategicmap.cpp` | Анимация зума сектора (`BeginLoadScreen`), прогресс и завершение |
| `[HELI]` | `Tactical/gamescreen.cpp` | Инициализация вертолёта (`InitHelicopterEntranceByMercs`), варп времени на 07:00 |
| `[EXIT-MAP]` | `Strategic/strategicmap.cpp` | Запрос выхода из карты в тактику (`RequestTriggerExitFromMapscreen`) |
| `[SCR]` | `Ja2/gameloop.cpp` | Переключение активного экрана игры (`HandleNewScreenChange Old -> New`) |
| `[VID]` | `sgp/video.cpp` | Инициализация видеоменеджера, создание буферов кадра, первый Present |
| `[SDL]` | `sgp/video.cpp` | Инициализация моста SDL3, загрузка Backdrop, создание текстуры, Present кадра |
| `[SND]` | `sgp/soundman.cpp` | Открытие аудиоустройства SDL3, выделение каналов, старт стримов |
| `[EXC]` | `sgp/sgp.cpp` | Перехват SEH и C++ исключений с кодом ошибки и адресом упавшей инструкции |

---

## 12. Критические инварианты и архитектурные грабли

1. **Флаг `gfWorldLoaded`:**
   - Если `EnterSector` или `BeginLoadScreen` падают или выходят досрочно, `LoadWorld("A9.DAT")` не выполняется, и `gfWorldLoaded` остаётся `FALSE`.
   - В этом случае тактический экран `MainGameScreenHandle` **мгновенно катапультирует игрока обратно на стратегическую карту (`MAP_SCREEN`)** через `gfEnteringMapScreen = TRUE -> EnterMapScreen()`.
2. **64-битные указатели и легаси `memset(0xff)`:**
   - В 32-битном коде `SOUND_PARMS_DEFAULT` был равен `0xFFFFFFFF`.
   - При `memset(&spParms, 0xff, sizeof(SOUNDPARMS))` на x64 указатель `EOSCallback` заполняется байтами `0xFFFFFFFFFFFFFFFF`.
   - Сравнение `(uintptr_t)pParms->EOSCallback != SOUND_PARMS_DEFAULT` на x64 даёт `TRUE`, из-за чего в канал сохраняется мусорный адрес `0xFFFFFFFFFFFFFFFF`.
   - При остановке звука происходит прыжок на `0xFFFFFFFFFFFFFFFF` (крах `C0000005: execute at FFFFFFFFFFFFFFFF`). Все указатели коллбэков на x64 должны проверяться на валидность строго против `(uintptr_t)-1` и `NULL`.
3. **Re-entrancy Guard на старте:**
   - Пока выполняется процедура `HandleTimeCompressWithTeamJackedInAndGearedToGo` и зум карты в `BeginLoadScreen`, повторные нажатия `SPACE` должны блокироваться, чтобы не создавать параллельных запросов на вход в сектор.
