/*
 * MP3 decoding bridge for the JA2 sound engine.
 *
 * The original engine (and its SDL3 rewrite) feeds every sample through
 * SDL_LoadWAV_IO, which understands only RIFF/WAVE. JA2 1.13 ships some
 * speech and music as MP3, so those buffers have to be decoded to PCM first.
 *
 * dr_mp3 (public domain / MIT-0) is compiled here as C to keep the C++
 * translation unit clean; the header is included without implementation
 * from soundman.cpp.
 */

#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#include "dr_mp3.h"

#include <stdlib.h>

/* Decodes an MP3 buffer into a malloc'ed interleaved PCM16 buffer.
 * Returns NULL on failure. Caller owns the returned buffer (free()). */
short* Ja2Mp3DecodeMemory(const void* pMem, unsigned int uiSize, int* piChannels, int* piRate, unsigned int* puiFrames)
{
	drmp3 mp3;
	if (pMem == NULL || uiSize == 0)
		return NULL;

	if (!drmp3_init_memory(&mp3, pMem, (size_t)uiSize, NULL))
		return NULL;

	const drmp3_uint64 frames = drmp3_get_pcm_frame_count(&mp3);
	if (frames == 0 || mp3.channels == 0 || mp3.sampleRate == 0 || mp3.channels > 2)
	{
		drmp3_uninit(&mp3);
		return NULL;
	}

	short* pcm = (short*)malloc((size_t)frames * (size_t)mp3.channels * sizeof(short));
	if (pcm == NULL)
	{
		drmp3_uninit(&mp3);
		return NULL;
	}

	const drmp3_uint64 read = drmp3_read_pcm_frames_s16(&mp3, frames, pcm);
	drmp3_uninit(&mp3);

	if (read == 0)
	{
		free(pcm);
		return NULL;
	}

	if (piChannels != NULL) *piChannels = (int)mp3.channels;
	if (piRate != NULL) *piRate = (int)mp3.sampleRate;
	if (puiFrames != NULL) *puiFrames = (unsigned int)read;
	return pcm;
}
