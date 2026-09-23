/* No-op FMOD 3.75 backend.
 *
 * Retail fmod.dll is a 32-bit binary and there is no x64 build of it, so the
 * prebuilt fmodvc.lib cannot be linked into the x64 engine. This translation
 * unit supplies the small FSOUND_* surface that soundman.cpp uses. Every call
 * fails (FSOUND_Init returns 0), which leaves fSoundSystemInit == FALSE, so the
 * whole sound manager runs in its already-supported "no hardware" mode and no
 * audio is produced.
 *
 * Replace this with an SDL3 audio backend when sound is ported.
 */

#include "types.h"
#include "fmod.h"

extern "C" {

signed char F_API FSOUND_SetOutput(int outputtype) { (void)outputtype; return 0; }
signed char F_API FSOUND_SetBufferSize(int len_ms) { (void)len_ms; return 0; }
signed char F_API FSOUND_Init(int mixrate, int maxsoftwarechannels, unsigned int flags)
{
	(void)mixrate; (void)maxsoftwarechannels; (void)flags;
	return 0;
}
void F_API FSOUND_Close() {}
int F_API FSOUND_GetError() { return FMOD_ERR_UNINITIALIZED; }
int F_API FSOUND_GetDriver() { return -1; }
const STR8 F_API FSOUND_GetDriverName(int id) { (void)id; return (STR8)"FMOD stub (disabled)"; }
signed char F_API FSOUND_GetDriverCaps(int id, unsigned int *caps)
{
	(void)id;
	if (caps != NULL) *caps = 0;
	return 0;
}
int F_API FSOUND_GetOutputRate() { return 0; }
void * F_API FSOUND_GetOutputHandle() { return NULL; }
signed char F_API FSOUND_IsPlaying(int channel) { (void)channel; return 0; }
signed char F_API FSOUND_SetVolume(int channel, int vol) { (void)channel; (void)vol; return 0; }
int F_API FSOUND_GetVolume(int channel) { (void)channel; return 0; }
signed char F_API FSOUND_SetPan(int channel, int pan) { (void)channel; (void)pan; return 0; }
signed char F_API FSOUND_SetPaused(int channel, signed char paused) { (void)channel; (void)paused; return 0; }

void F_API FSOUND_File_SetCallbacks(FSOUND_OPENCALLBACK useropen,
	FSOUND_CLOSECALLBACK userclose,
	FSOUND_READCALLBACK userread,
	FSOUND_SEEKCALLBACK userseek,
	FSOUND_TELLCALLBACK usertell)
{
	(void)useropen; (void)userclose; (void)userread; (void)userseek; (void)usertell;
}

FSOUND_STREAM * F_API FSOUND_Stream_Open(const STR8 name_or_data, unsigned int mode, int offset, int length)
{
	(void)name_or_data; (void)mode; (void)offset; (void)length;
	return NULL;
}
signed char F_API FSOUND_Stream_Close(FSOUND_STREAM *stream) { (void)stream; return 0; }
int F_API FSOUND_Stream_PlayEx(int channel, FSOUND_STREAM *stream, FSOUND_DSPUNIT *dsp, signed char startpaused)
{
	(void)channel; (void)stream; (void)dsp; (void)startpaused;
	return -1;
}
signed char F_API FSOUND_Stream_Stop(FSOUND_STREAM *stream) { (void)stream; return 0; }
signed char F_API FSOUND_Stream_SetBufferSize(int ms) { (void)ms; return 0; }
signed char F_API FSOUND_Stream_SetLoopCount(FSOUND_STREAM *stream, int count) { (void)stream; (void)count; return 0; }

}
