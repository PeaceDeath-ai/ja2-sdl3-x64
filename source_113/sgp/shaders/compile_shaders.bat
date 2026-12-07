@echo off
rem ============================================================================
rem  compile_shaders.bat - regenerate embedded DXIL for the JA2 SDL_GPU shaders
rem
rem  WHY THIS EXISTS
rem    source_113/sgp/gpu_shaders.h holds the two Phase-1 quad shaders
rem    (kQuadVS_DXIL / kQuadPS_DXIL) that are already proven on D3D12. The .hlsl
rem    sources that produced it were never committed, so shader work was
rem    unreproducible. These sources + this script fix that.
rem
rem  IMPORTANT - gpu_shaders.h IS DELIBERATELY NOT TOUCHED
rem    Re-running this script never overwrites it. The committed quad DXIL was
rem    produced with a different dxc invocation that embedded PSV runtime info,
rem    so a "clean" regeneration yields a different container hash for identical
rem    behaviour. Swapping a proven-working container for a cosmetically
rem    different one buys nothing and risks a Phase-1 regression nobody is
rem    around to test. The world shaders therefore go to their own header.
rem
rem  OUTPUT
rem    source_113/sgp/gpu_shaders_world.h  ->  kWorldVS_DXIL / kWorldPS_DXIL
rem    source_113/sgp/shaders/*.hlsl       ->  the sources themselves (committed)
rem
rem  USAGE
rem    compile_shaders.bat                (uses the pinned dxc, then PATH)
rem    set DXC=C:\path\to\dxc.exe         (override)
rem ============================================================================

setlocal enabledelayedexpansion

if "%DXC%"=="" set DXC=C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\dxc.exe
if not exist "%DXC%" set DXC=dxc

set SHADER_DIR=%~dp0
set OUT_HEADER=%SHADER_DIR%..\gpu_shaders_world.h

echo Building with %DXC%
echo Output      %OUT_HEADER%

rem --- compile world_vs.hlsl -> world_vs.h (entry name is forced to vs_main) ---
"%DXC%" -E vs_main -T vs_6_0 -Fh "%SHADER_DIR%world_vs.h"  "%SHADER_DIR%world_vs.hlsl"  || goto :fail
rem --- compile world_ps.hlsl -> world_ps.h -------------------------------------
"%DXC%" -E ps_main -T ps_6_0 -Fh "%SHADER_DIR%world_ps.h"  "%SHADER_DIR%world_ps.hlsl"  || goto :fail
rem --- compile world_direct_ps.hlsl -> world_direct_ps.h -----------------------
rem Separate pixel stage for the 16bpp direct pool. Same entry name as world_ps
rem (ps_main) so it can reuse the world vertex stage unchanged.
"%DXC%" -E ps_main -T ps_6_0 -Fh "%SHADER_DIR%world_direct_ps.h"  "%SHADER_DIR%world_direct_ps.hlsl"  || goto :fail

rem --- compile effect_vs.hlsl / effect_ps.hlsl (Phase 8/9 procedural effects) ---
"%DXC%" -E vs_main -T vs_6_0 -Fh "%SHADER_DIR%effect_vs.h"  "%SHADER_DIR%effect_vs.hlsl"  || goto :fail
"%DXC%" -E ps_main -T ps_6_0 -Fh "%SHADER_DIR%effect_ps.h"  "%SHADER_DIR%effect_ps.hlsl"  || goto :fail

rem --- compile bloom_ps.hlsl / tonemap_ps.hlsl / ui_overlay_ps.hlsl / ui_glass (post & UI composite) ---
"%DXC%" -E ps_main -T ps_6_0 -Fh "%SHADER_DIR%bloom_ps.h"      "%SHADER_DIR%bloom_ps.hlsl"      || goto :fail
"%DXC%" -E ps_main -T ps_6_0 -Fh "%SHADER_DIR%tonemap_ps.h"    "%SHADER_DIR%tonemap_ps.hlsl"    || goto :fail
"%DXC%" -E ps_main -T ps_6_0 -Fh "%SHADER_DIR%ui_overlay_ps.h" "%SHADER_DIR%ui_overlay_ps.hlsl" || goto :fail
"%DXC%" -E vs_main -T vs_6_0 -Fh "%SHADER_DIR%ui_glass_vs.h"   "%SHADER_DIR%ui_glass_vs.hlsl"   || goto :fail
"%DXC%" -E ps_main -T ps_6_0 -Fh "%SHADER_DIR%ui_glass_ps.h"   "%SHADER_DIR%ui_glass_ps.hlsl"   || goto :fail
"%DXC%" -E ps_main -T ps_6_0 -Fh "%SHADER_DIR%base_fade_ps.h"  "%SHADER_DIR%base_fade_ps.hlsl"  || goto :fail
"%DXC%" -E vs_main -T vs_6_0 -Fh "%SHADER_DIR%mesh3d_vs.h"     "%SHADER_DIR%mesh3d_vs.hlsl"     || goto :fail
"%DXC%" -E ps_main -T ps_6_0 -Fh "%SHADER_DIR%mesh3d_ps.h"     "%SHADER_DIR%mesh3d_ps.hlsl"     || goto :fail
"%DXC%" -E ps_main -T ps_6_0 -Fh "%SHADER_DIR%terrain_ps.h"    "%SHADER_DIR%terrain_ps.hlsl"    || goto :fail
"%DXC%" -E vs_main -T vs_6_0 -Fh "%SHADER_DIR%grass_vs.h"      "%SHADER_DIR%grass_vs.hlsl"      || goto :fail
"%DXC%" -E ps_main -T ps_6_0 -Fh "%SHADER_DIR%grass_ps.h"      "%SHADER_DIR%grass_ps.hlsl"      || goto :fail
"%DXC%" -E vs_main -T vs_6_0 -Fh "%SHADER_DIR%wall3d_vs.h"     "%SHADER_DIR%wall3d_vs.hlsl"     || goto :fail
"%DXC%" -E ps_main -T ps_6_0 -Fh "%SHADER_DIR%wall3d_ps.h"     "%SHADER_DIR%wall3d_ps.hlsl"     || goto :fail

rem --- assemble the final header -------------------------------------------------
rem dxc names the array after the entry point (g_vs_main / g_ps_main). Rename to the
rem kWorld*_DXIL / kEffect*_DXIL symbols and stitch all fragments into one #pragma once header.
powershell -NoProfile -Command ^
  "$ErrorActionPreference='Stop';" ^
  "$vs=Get-Content '%SHADER_DIR%world_vs.h' -Raw;" ^
  "$ps=Get-Content '%SHADER_DIR%world_ps.h' -Raw;" ^
  "$dps=Get-Content '%SHADER_DIR%world_direct_ps.h' -Raw;" ^
  "$evs=Get-Content '%SHADER_DIR%effect_vs.h' -Raw;" ^
  "$eps=Get-Content '%SHADER_DIR%effect_ps.h' -Raw;" ^
  "$bps=Get-Content '%SHADER_DIR%bloom_ps.h' -Raw;" ^
  "$tps=Get-Content '%SHADER_DIR%tonemap_ps.h' -Raw;" ^
  "$ups=Get-Content '%SHADER_DIR%ui_overlay_ps.h' -Raw;" ^
  "$ugvs=Get-Content '%SHADER_DIR%ui_glass_vs.h' -Raw;" ^
  "$ugps=Get-Content '%SHADER_DIR%ui_glass_ps.h' -Raw;" ^
  "$bfps=Get-Content '%SHADER_DIR%base_fade_ps.h' -Raw;" ^
  "$m3vs=Get-Content '%SHADER_DIR%mesh3d_vs.h' -Raw;" ^
  "$m3ps=Get-Content '%SHADER_DIR%mesh3d_ps.h' -Raw;" ^
  "$terps=Get-Content '%SHADER_DIR%terrain_ps.h' -Raw;" ^
  "$gvs=Get-Content '%SHADER_DIR%grass_vs.h' -Raw;" ^
  "$gps=Get-Content '%SHADER_DIR%grass_ps.h' -Raw;" ^
  "$w3vs=Get-Content '%SHADER_DIR%wall3d_vs.h' -Raw;" ^
  "$w3ps=Get-Content '%SHADER_DIR%wall3d_ps.h' -Raw;" ^
  "$vs=$vs -replace 'g_vs_main','kWorldVS_DXIL';" ^
  "$ps=$ps -replace 'g_ps_main','kWorldPS_DXIL';" ^
  "$dps=$dps -replace 'g_ps_main','kWorldDirectPS_DXIL';" ^
  "$evs=$evs -replace 'g_vs_main','kEffectVS_DXIL';" ^
  "$eps=$eps -replace 'g_ps_main','kEffectPS_DXIL';" ^
  "$bps=$bps -replace 'g_ps_main','kBloomPS_DXIL';" ^
  "$tps=$tps -replace 'g_ps_main','kTonemapPS_DXIL';" ^
  "$ups=$ups -replace 'g_ps_main','kUIOverlayPS_DXIL';" ^
  "$ugvs=$ugvs -replace 'g_vs_main','kUIGlassVS_DXIL';" ^
  "$ugps=$ugps -replace 'g_ps_main','kUIGlassPS_DXIL';" ^
  "$bfps=$bfps -replace 'g_ps_main','kBaseFadePS_DXIL';" ^
  "$terps=$terps -replace 'g_ps_main','kTerrainPS_DXIL';" ^
  "$gvs=$gvs -replace 'g_vs_main','kGrassVS_DXIL';" ^
  "$gps=$gps -replace 'g_ps_main','kGrassPS_DXIL';" ^
  "$w3vs=$w3vs -replace 'g_vs_main','kWall3DVS_DXIL';" ^
  "$w3ps=$w3ps -replace 'g_ps_main','kWall3DPS_DXIL';" ^
  "$m3vs=$m3vs -replace 'g_vs_main','kMesh3DVS_DXIL';" ^
  "$m3ps=$m3ps -replace 'g_ps_main','kMesh3DPS_DXIL';" ^
  "$hdr='#pragma once' + [char]13 + [char]10 + '// AUTO-GENERATED by compile_shaders.bat. Do NOT edit manually.' + [char]13 + [char]10 + '// Sources: world_vs/ps/direct_ps, effect_vs/ps, bloom_ps, tonemap_ps, ui_overlay_ps, ui_glass_vs/ps, base_fade_ps, mesh3d_vs/ps (SM6.0 DXIL).' + [char]13 + [char]10 + [char]13 + [char]10 + $vs + [char]13 + [char]10 + $ps + [char]13 + [char]10 + $dps + [char]13 + [char]10 + $evs + [char]13 + [char]10 + $eps + [char]13 + [char]10 + $bps + [char]13 + [char]10 + $tps + [char]13 + [char]10 + $ups + [char]13 + [char]10 + $ugvs + [char]13 + [char]10 + $ugps + [char]13 + [char]10 + $bfps + [char]13 + [char]10 + $m3vs + [char]13 + [char]10 + $m3ps + [char]13 + [char]10 + $terps + [char]13 + [char]10 + $gvs + [char]13 + [char]10 + $gps + [char]13 + [char]10 + $w3vs + [char]13 + [char]10 + $w3ps;" ^
  "Set-Content -LiteralPath '%OUT_HEADER%' -Value $hdr -Encoding UTF8;" ^
  "Write-Host 'wrote gpu_shaders_world.h';" || goto :fail

del "%SHADER_DIR%world_vs.h" "%SHADER_DIR%world_ps.h" "%SHADER_DIR%world_direct_ps.h" "%SHADER_DIR%effect_vs.h" "%SHADER_DIR%effect_ps.h" "%SHADER_DIR%bloom_ps.h" "%SHADER_DIR%tonemap_ps.h" "%SHADER_DIR%ui_overlay_ps.h" "%SHADER_DIR%ui_glass_vs.h" "%SHADER_DIR%ui_glass_ps.h" "%SHADER_DIR%base_fade_ps.h" "%SHADER_DIR%mesh3d_vs.h" "%SHADER_DIR%mesh3d_ps.h" "%SHADER_DIR%terrain_ps.h" "%SHADER_DIR%grass_vs.h" "%SHADER_DIR%grass_ps.h" "%SHADER_DIR%wall3d_vs.h" "%SHADER_DIR%wall3d_ps.h" 2>nul
echo Done.
exit /b 0

:fail
echo.
echo [compile_shaders] FAILED
del "%SHADER_DIR%world_vs.h" "%SHADER_DIR%world_ps.h" "%SHADER_DIR%world_direct_ps.h" "%SHADER_DIR%effect_vs.h" "%SHADER_DIR%effect_ps.h" "%SHADER_DIR%bloom_ps.h" "%SHADER_DIR%tonemap_ps.h" "%SHADER_DIR%ui_overlay_ps.h" "%SHADER_DIR%ui_glass_vs.h" "%SHADER_DIR%ui_glass_ps.h" "%SHADER_DIR%base_fade_ps.h" "%SHADER_DIR%mesh3d_vs.h" "%SHADER_DIR%mesh3d_ps.h" "%SHADER_DIR%terrain_ps.h" "%SHADER_DIR%grass_vs.h" "%SHADER_DIR%grass_ps.h" "%SHADER_DIR%wall3d_vs.h" "%SHADER_DIR%wall3d_ps.h" 2>nul
exit /b 1
