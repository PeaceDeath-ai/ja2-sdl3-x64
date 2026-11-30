# OpenCode Handoff — Текущий статус и контекст проекта

## 1. Ссылка на репозиторий и ветка
* **Репозиторий:** https://github.com/PeaceDeath-ai/ja2-sdl3-x64
* **Основная ветка на GitHub:** main (запушена, содержит полный коммит-лог вплоть до 54095a922)
* **Локальная рабочая ветка:** maps-base-616d8e4dd (указатель совпадает с main)

## 2. Что было сделано в текущей сессии
1. **Фикс краша Heap Corruption (0xC0000374):**
   - Устранён буферный оверфлоу в FillRect16BPP (перевод на полуоткрытые интервалы [x1, x2) × [y1, y2)).
   - Добавлен клиппинг в VideoSurface.cpp (ClampRectToSurface).
   - Устранён выход за пределы миникарты 88x44 в Radar Screen.cpp.
   - Вся временная диагностика вычищена, проверена сборка.
2. **Баланс и логика создания IMP-персонажа:**
   - На сложности Insane выдаются +3 Major очка черт.
   - Сбалансирован стартовый пул оружия, введены ограничения против 'Рэмбо'-билдов.
3. **Репозиторий и ветка main:**
   - Репозиторий сделан публичным.
   - Оформлен и обновлён README.md с полной дорожной картой и описанием архитектуры.
   - Ветка main на GitHub обновлена со всеми 7800+ коммитами (54095a922).
4. **Графика, шейдеры и UI:**
   - В коммит вошли шейдеры ui_glass_ps.hlsl, ui_glass_vs.hlsl, обновлённые шейдеры world_ps, world_direct_ps.
   - Добавлены HD-бэкдропы (BACKDROPS_HD), анимированные темы курсоров (CURSORS_HD_THEMES), интерфейсные ресурсы Interface/*.STI.

## 3. Сборка и деплой
\\\powershell
# Сборка:
cmake --build "E:\JA2-SDL-x64\build_msvc" --config Debug --target JA2

# Деплой бинарника:
Copy-Item "E:\JA2-SDL-x64\build_msvc\Debug\JA2.exe","E:\JA2-SDL-x64\build_msvc\Debug\JA2.pdb" "E:\JA2-SDL-x64\source_113\gamedir\" -Force
\\\

## 4. Архитектурная документация
- [ARCHITECTURE.md](file:///E:/JA2-SDL-x64/ARCHITECTURE.md) — общая архитектура подсистем
- [PLAN_GPU.md](file:///E:/JA2-SDL-x64/PLAN_GPU.md) — план миграции на собственный GPU-рендер
- [X64_SDL3_AUDIT.md](file:///E:/JA2-SDL-x64/X64_SDL3_AUDIT.md) — аудит структур данных и x64 инвариантов
- [README.md](file:///E:/JA2-SDL-x64/README.md) — главное описание репозитория
