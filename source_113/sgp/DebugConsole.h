#ifndef SGP_DEBUGCONSOLE_H
#define SGP_DEBUGCONSOLE_H

// ============================================================================
// DebugConsole  (SDL3 migration diagnostics)
// ----------------------------------------------------------------------------
// This module exists ONLY for the render rework: it opens a real OS console
// (AllocConsole) and mirrors every DBGC() marker to it AND to a file
// `debug_console.log` written next to the executable (CWD at launch).
//
// Toggle:  gamedir/Ja2.ini  [Ja2 Settings]
//   DEBUG_CONSOLE       = TRUE | FALSE   (master switch, default FALSE)
//   DEBUG_CONSOLE_LEVEL = 0 | 1 | 2       (verbosity, default 2)
//
// IMPORTANT: the FILE (debug_console.log next to the exe = gamedir) is the
// primary sink and works whether or not AllocConsole manages to open a window.
// This is deliberate: after we pull DirectDraw out and hand rendering to SDL3,
// the console window must not be a dependency for diagnosing a missing picture.
// The window is only a live mirror; the file is the truth.
//
// Level semantics (see PLAN.md, section "Маркеры"):
//   0 - key lifecycle steps (WinMain, all Init*, first frame, EnterSector)
//   1 - subsystem sub-steps (surface create, flip/present, blit) + level 0
//   2 - everything, incl. per-frame present breadcrumbs (only every N frames)
//
// Do NOT gate the calls with #ifdefs at call sites: the functions themselves
// are no-ops when the flag is off, so the markers stay in the code permanently
// and are controlled from the ini alone.
// ============================================================================

#ifdef __cplusplus
extern "C" {
#endif

// Call as the very first line of WinMain, before ANY other game code runs.
void DebugConsole_Init(void);

// Optional explicit shutdown (called from DbgShutdown / SGPExit path if needed).
void DebugConsole_Shutdown(void);

// TRUE once an OS console is attached and both console + file are writable.
int DebugConsole_Enabled(void);

// Current verbosity as read from the ini.
int DebugConsole_Level(void);

// Core logging: printf-style, no trailing newline needed (added internally).
void DebugConsole_Log(int level, const char* fmt, ...);

#ifdef __cplusplus
}
#endif

// Minimal overhead wrapper: checks the flag/level before formatting.
#define DBGC(level, ...)                                             \
	do {                                                              \
		if (DebugConsole_Enabled() && (level) <= DebugConsole_Level()) \
			DebugConsole_Log((level), __VA_ARGS__);                   \
	} while (0)

#endif // SGP_DEBUGCONSOLE_H