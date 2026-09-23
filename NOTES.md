# JA2 — заметки проекта

## Источники исходников (JA2 v1.13)

- Официальный репозиторий: `https://github.com/1dot13/source`
  (разработка со 2022 г. на GitHub, ранее — SVN)
- Актуальный `master`: коммит `ddb691318` от 2026-08-22 (7638 коммитов)

## Локальный чек-аут (`source_113/`)

- Форк: `PeaceDeath-ai/ja2-sdl3-x64`, ветка `sdl3-x64`
- Состояние: upstream `ddb691318` + 2 локальные правки сборки:
  - `cmake/Warnings.cmake` (+1 строка)
  - `tools/CMakeLists.txt` (17 строк изменений)
- Remotes:
  - `origin` = `https://github.com/PeaceDeath-ai/ja2-sdl3-x64.git`
  - `upstream` = `https://github.com/1dot13/source.git`

## Связанные репозитории 1dot13

- `1dot13/gamedata` — игровые данные (нужны для запуска)
- `1dot13/documentation` — стартовая документация
- `1dot13/ci-setup` — CI и сборка all-in-one релизов

## Релизы и сообщество

- Страница Releases: `https://github.com/1dot13/source/releases`
- Форум Bear's Pit: `https://thepit.ja-galaxy-forum.com` (сборки, багрепорты)
- Discord Bear's Pit: `https://discord.gg/GqrVZUM`

## Обновление чек-аута

В `source_113/`:

```
git fetch upstream
git merge upstream/master
```