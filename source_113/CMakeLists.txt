cmake_minimum_required(VERSION 3.20)

# /Z7 embedded debug info so objects are self-contained and sccache-able.
# CMP0141 is a 3.25 policy; our floor is 3.20, so opt in explicitly where known.
if(POLICY CMP0141)
  cmake_policy(SET CMP0141 NEW)
endif()

project(ja2)

option(USE_SCCACHE "Cache compiled objects with sccache if installed" ON)
if(USE_SCCACHE)
  find_program(SCCACHE_PROGRAM sccache)
  if(SCCACHE_PROGRAM)
    message(STATUS "Using sccache: ${SCCACHE_PROGRAM}")
    set(CMAKE_C_COMPILER_LAUNCHER   "${SCCACHE_PROGRAM}")
    set(CMAKE_CXX_COMPILER_LAUNCHER "${SCCACHE_PROGRAM}")
  endif()
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(LTO_OPTION "Enable link-time optimization if supported by compiler" OFF)

include(CheckIPOSupported)
check_ipo_supported(RESULT LinkTimeOptimization OUTPUT IpoError LANGUAGES C CXX)
if(LinkTimeOptimization AND LTO_OPTION)
  message(STATUS "Configuring WITH link-time optimization")
  set(CMAKE_INTERPROCEDURAL_OPTIMIZATION TRUE)
else()
  message(STATUS "Configuring WITHOUT link-time optimization ${IpoError}")
endif()

# declares the ADDRESS_SANITIZER option and the _asan genexpr used below
include(cmake/AddressSanitizer.cmake)

# keep frame pointers in both MSVC and clang-cl
add_compile_options(/Oy-)

if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  add_compile_options(-fno-delete-null-pointer-checks)
endif()

# Whether we are using MSBuild as a generator
set(usingMsBuild $<STREQUAL:${CMAKE_VS_PLATFORM_NAME},Win32>)

# RakNetLibStatic.lib carries /DEFAULTLIB:LIBCMT and /DEFAULTLIB:libcpmt, so the
# static runtime is forced on us until RakNet too is built from source. Debug
# keeps its /MTd only when asan is off: asan needs the release CRT (see below).
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<AND:$<CONFIG:Debug>,$<NOT:${_asan}>>:Debug>")
# make Debug builds /Z7 instead of /Zi so they can be sccache'd
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT
  "$<$<CONFIG:Debug,RelWithDebInfo>:Embedded>")

# SDL3 — единственный видео/аудио/ввода-бэкенд после полного удаления DirectDraw-фасада
# (DDStub.cpp/h, DirectDraw Calls.cpp/h, ddraw.h, DirectX Common.cpp/h выпилены из sgp/).
# ОБЯЗАТЕЛЬНО добавлять ДО add_compile_definitions(CINTERFACE ...) ниже:
# CINTERFACE переключает COM-заголовки Windows в C-режим и ломает сборку SDL3
# (GameInput/DirectSound интерфейсы в C++-файлах). Сборка из исходников даёт
# статик-либу, не зависящую от системной SDL3.dll. SDL3 сам раскрывает системные
# зависимости (dxgi, d3d11/12, winmm, dsound, xinput и т.д.).
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory("ext/sdl/SDL3-3.4.16")

add_compile_definitions(CINTERFACE XML_STATIC VFS_STATIC VFS_WITH_SLF VFS_WITH_7ZIP)
if(MSVC)
  add_compile_options(/Zc:strictStrings- /Zc:rewrittenExpressions-)
endif()
include_directories(
  "${CMAKE_SOURCE_DIR}/Ja2"
  "${CMAKE_SOURCE_DIR}/ext/VFS/include"
  "${CMAKE_SOURCE_DIR}/ext/libsmacker"
  "${CMAKE_SOURCE_DIR}/ext/lua-5.1.5/src"
  "${CMAKE_SOURCE_DIR}/Utils"
  "${CMAKE_SOURCE_DIR}/TileEngine"
  "${CMAKE_SOURCE_DIR}/TacticalAI"
  "${CMAKE_SOURCE_DIR}/ModularizedTacticalAI/include"
  "${CMAKE_SOURCE_DIR}/Tactical"
  "${CMAKE_SOURCE_DIR}/Strategic"
  "${CMAKE_SOURCE_DIR}/sgp"
  "${CMAKE_SOURCE_DIR}/Ja2/Res"
  "${CMAKE_SOURCE_DIR}/lua"
  "${CMAKE_SOURCE_DIR}/Laptop"
  "${CMAKE_SOURCE_DIR}/Multiplayer"
  "${CMAKE_SOURCE_DIR}/Editor"
  "${CMAKE_SOURCE_DIR}/i18n/include"
  "${CMAKE_SOURCE_DIR}/ext/jolt"
)

# external libraries
add_subdirectory("ext/libpng")
add_subdirectory("ext/libsmacker")
add_subdirectory("ext/lua-5.1.5")
add_subdirectory("ext/zlib")

# Expat built from source so it links into x64 (the checked-in libexpatMT.lib is
# an x86 1.95.7 binary). Same API surface the engine already uses.
set(EXPAT_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(EXPAT_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(EXPAT_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(EXPAT_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(EXPAT_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(EXPAT_MSVC_STATIC_CRT ON CACHE BOOL "" FORCE)
set(EXPAT_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory("ext/expat")

add_subdirectory("ext/VFS")
target_link_libraries(bfVFS PRIVATE 7z)

add_subdirectory("ext/jolt")

# turn on asan for everything defined below; 3rd party libs above keep defaults
ja2_asan_instrument_first_party()

# from here on down our own code only: vendored code above keeps default flags
include(cmake/Warnings.cmake)

# Compile-time switches for our own code. These belong to the build system, not
# to a header: a #define buried in the source tree is invisible to anyone reading
# the build files, and cannot be varied per configuration. Nothing below should
# ever be reintroduced as a bare #define.
add_compile_definitions(
  # Laptop briefing room (Jazz). Also needs BRIEFING_ROOM in ja2_options.ini and
  # a briefing-room mod, otherwise the room comes up blank.
  ENABLE_BRIEFINGROOM
  ROBOT_ALWAYS_READY
  # keep Assert() live in configurations that would otherwise compile it out
  FORCE_ASSERTS_ON
  # sgp/random.h: the 32-bit PRNG. Turning this off returns the old generator,
  # which only ever yields 2^15 distinct values -- it breaks big maps and
  # invalidates saves.
  BMP_RANDOM
  # Utils/Timer Control.h
  CALLBACKTIMER

  # Multiplayer (WANNE), formerly Multiplayer/connect.h.
  # Interrupts stay off in COOP: AI interrupts computed on a pure client are
  # still wrong. This also drops the server-side ALT+E "override turn" dialog,
  # which should no longer be needed.
  DISABLE_MP_INTERRUPTS_IN_COOP
  # r5623 workaround for the enemy AI deadlocking on a pure-client interrupt
  INTERRUPT_MP_DEADLOCK_FIX
  ENABLE_MP_FRIENDLY_PLAYERS_SHARE_SAME_FOV
)

# ja2export utility
add_subdirectory("export/src")

# developer tools, built alongside the game
add_subdirectory(tools)

# static libraries whose translation units don't rely on Application preprocessor definitions.
add_subdirectory(lua)
add_subdirectory(Multiplayer)
add_subdirectory(wine)

# Bink is stubbed into the exe in every configuration: the retail binkw32.dll is a
# 2002 32-bit binary and there is no x64 build of it. __RADINEXE__ (cmake/
# AddressSanitizer.cmake) makes bink.h declare the Bink functions as in-exe calls
# instead of dllimports, and sgp/binkw32_stub.c supplies the no-op bodies
# (ja2_asan_link_binkw32_stub links them into every app). No binkw32 import library
# is built or linked, so the game never depends on binkw32.dll.

set(Ja2_Libraries
"winmm.lib"
"ws2_32.lib"
"winhttp.lib"
bfVFS
expat
Lua
Multiplayer
smacker
wine
Jolt
)

# static libraries whose translation units rely on Application preprocessor definitions.
set(Ja2_Libs
  Editor
  Ja2
  Laptop
  ModularizedTacticalAI
  sgp
  Strategic
  Tactical
  TacticalAI
  TileEngine
  Utils
)
foreach(lib IN LISTS Ja2_Libs)
  add_subdirectory(${lib})
endforeach()

# language library relies on Application preprocessor definition; compiled once per app
# with all 8 languages built in and selected at runtime (docs/plans/language-design.md).
add_subdirectory(i18n)

# simple function to validate the Application choice
include(cmake/ValidateOptions.cmake)

set(ValidApplications JA2 JA2MAPEDITOR JA2UB JA2UBMAPEDITOR)
ValidateOptions("${ValidApplications}" "Applications" "${Applications}" "ApplicationTargets")


# preprocessor definitions for Debug build, per the legacy MSBuild
# WINDOWED_MODE was keyed off _DEBUG in Ja2/local.h, which an asan Debug build
# does not get: it links the release CRT (see CMAKE_MSVC_RUNTIME_LIBRARY above).
set(debugFlags $<IF:$<CONFIG:Debug>,JA2BETAVERSION;JA2TESTVERSION;DEBUG_ATTACKBUSY;WINDOWED_MODE,>)

foreach(app IN LISTS ApplicationTargets)
  set(isEditor $<STREQUAL:${app},JA2MAPEDITOR>)
  set(isUb $<STREQUAL:${app},JA2UB>)
  set(isUbEditor $<STREQUAL:${app},JA2UBMAPEDITOR>)
  set(compilationFlags
    $<IF:${isEditor},JA2EDITOR;JA2BETAVERSION,>
    $<IF:${isUb},JA2UB;JA2UBMAPS,>
    $<IF:${isUbEditor},JA2UB;JA2UBMAPS;JA2EDITOR;JA2BETAVERSION,>
  )

  foreach(lib IN LISTS Ja2_Libs)
    # library for an application, e.g. JA2UB_sgp
    set(game_library ${app}_${lib})
    add_library(${game_library})
    target_sources(${game_library} PRIVATE ${${lib}Src})
    target_compile_definitions(${game_library} PRIVATE ${compilationFlags} ${debugFlags})
  endforeach()

  # executable for the application, e.g. JA2.exe
  set(exe ${app})
  add_executable(${exe} WIN32
    sgp/sgp.cpp
    Ja2/Res/ja2.rc
  )
  # RakNetLibStatic.lib was built against an older CRT and still calls
  # _vsnprintf, which the UCRT only exports through this compatibility library.
  target_link_libraries(${exe} PRIVATE ${Ja2_Libraries} legacy_stdio_definitions.lib)
  target_compile_definitions(${exe} PRIVATE ${compilationFlags} ${debugFlags})

  ja2_asan_link_binkw32_stub(${exe})

  # language library for the application, e.g. JA2MAPEDITOR_i18n — one per app, all 8
  # languages compiled in, selected at runtime by BindLanguageStrings
  set(language_library ${exe}_i18n)
  add_library(${language_library})
  target_sources(${language_library} PRIVATE ${i18nSrc})
  target_compile_definitions(${language_library} PRIVATE ${compilationFlags} ${debugFlags})
  target_compile_options(${language_library} PRIVATE /w14062)
  target_link_libraries(${exe} PRIVATE ${language_library})

  # go through all game libraries again and link them to the app executable
  foreach(lib IN LISTS Ja2_Libs)
    target_link_libraries(${exe} PRIVATE ${app}_${lib})
  endforeach()

  # for Utils only
  target_link_libraries(${app}_Utils PRIVATE smacker)

  # For SGP only
  # ddraw.lib is gone: the DirectDraw facade (DDStub.cpp, DirectDraw Calls.cpp,
  # ddraw.h, DirectX Common.cpp) was fully removed — the engine no longer links
  # the platform ddraw.dll at all.
  # fmodvc.lib is gone too: the retail fmod.dll is 32-bit only, so sgp/fmod_stub.cpp
  # supplies the FSOUND_* surface and the sound manager runs hardware-less.
  target_link_libraries(${app}_sgp PRIVATE SDL3::SDL3-static)
  target_link_libraries(${app}_sgp PRIVATE libpng)
  target_link_libraries(${app}_sgp PRIVATE dbghelp)
  target_compile_definitions(${app}_sgp PRIVATE ${compilationFlags} ${debugFlags} NO_ZLIB_COMPRESSION)
  target_link_options(${app} PRIVATE "/MAP:${PROJECT_SOURCE_DIR}/gamedir/${app}.map")
endforeach()
