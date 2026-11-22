/*
 * Audio_ApexOS.c - ClassiCube's audio backend for ApexOS: every audio context is
 * an ApexOS sound stream (AudStreamOpen), which the system mixes with everything
 * else. Queued chunks are copied into the stream; a chunk counts as "in use"
 * until the stream has played past its end.
 */
#include "Core.h"
#if CC_AUD_BACKEND == CC_AUD_BACKEND_APEXOS
#include <stdint.h>
#include "apexpx.h"
#include "Audio.h"

struct AudioContext {
	long stream;
	int count, channels, sampleRate, volume;
	cc_uint64 written;                      /* frames written to the stream */
	cc_uint64 ends[AUDIO_MAX_BUFFERS];      /* where each queued chunk ends */
	int queued;
};
#define AUDIO_OVERRIDE_SOUNDS
#include "_AudioBase.h"

void AudioBackend_LoadSounds(void) { Sounds_LoadDefault(); }

cc_bool AudioBackend_Init(void) { return AudStreamOutputRate() != 0; }
void    AudioBackend_Tick(void) { }
void    AudioBackend_Free(void) { }

cc_result Audio_Init(struct AudioContext* ctx, int buffers) {
	ctx->stream = -1;
	ctx->count  = buffers;
	ctx->volume = 100;
	ctx->channels = ctx->sampleRate = 0;
	ctx->written = 0;
	ctx->queued  = 0;
	return 0;
}

void Audio_Close(struct AudioContext* ctx) {
	if (ctx->stream >= 0) AudStreamClose(ctx->stream);
	ctx->stream = -1;
	ctx->count = ctx->channels = ctx->sampleRate = 0;
	ctx->queued = 0;
}

static cc_result Audio_SetFormat(struct AudioContext* ctx, int channels, int sampleRate, int playbackRate) {
	sampleRate = Audio_AdjustSampleRate(sampleRate, playbackRate);
	if (ctx->stream >= 0 && ctx->channels == channels && ctx->sampleRate == sampleRate) return 0;
	if (ctx->stream >= 0) AudStreamClose(ctx->stream);
	ctx->stream = AudStreamOpen(sampleRate, channels);
	if (ctx->stream < 0) return ERR_NO_AUDIO_OUTPUT;
	ctx->channels   = channels;
	ctx->sampleRate = sampleRate;
	ctx->written = 0;
	ctx->queued  = 0;
	AudStreamSetVolume(ctx->stream, ctx->volume * 256 / 100);
	return 0;
}

void Audio_SetVolume(struct AudioContext* ctx, int volume) {
	ctx->volume = volume;
	if (ctx->stream >= 0) AudStreamSetVolume(ctx->stream, volume * 256 / 100);
}

static cc_result Audio_Poll(struct AudioContext* ctx, int* inUse) {
	cc_uint64 played;
	int i, n = 0;
	if (ctx->stream < 0) { *inUse = 0; return 0; }
	played = ctx->written - AudStreamQueued(ctx->stream);
	for (i = 0; i < ctx->queued; i++) {
		if (ctx->ends[i] > played) ctx->ends[n++] = ctx->ends[i];
	}
	ctx->queued = n;
	*inUse = n;
	return 0;
}

/* Wait: the music thread hands over a second of music at a time; it waits for room rather than
   lose the end of the chunk (that was the music skipping). Sound effects never wait. */
static cc_result QueueChunk(struct AudioContext* ctx, struct AudioChunk* chunk, int wait) {
	unsigned long frames;
	int inUse;
	if (ctx->stream < 0) return ERR_INVALID_ARGUMENT;
	Audio_Poll(ctx, &inUse);
	if (ctx->queued >= AUDIO_MAX_BUFFERS) return ERR_INVALID_ARGUMENT;
	frames = chunk->size / (2 * ctx->channels);
	frames = AudStreamWrite(ctx->stream, (const short*)chunk->data, frames, ctx->channels, wait ? 0 : 1);
	ctx->written += frames;
	ctx->ends[ctx->queued++] = ctx->written;
	return 0;
}

static cc_result Audio_QueueChunk(struct AudioContext* ctx, struct AudioChunk* chunk) { return QueueChunk(ctx, chunk, 0); }

static cc_result Audio_Play(struct AudioContext* ctx) { return 0; }

cc_result StreamContext_SetFormat(struct AudioContext* ctx, int channels, int sampleRate, int playbackRate) {
	return Audio_SetFormat(ctx, channels, sampleRate, playbackRate);
}
cc_result StreamContext_Enqueue(struct AudioContext* ctx, struct AudioChunk* chunk) { return QueueChunk(ctx, chunk, 1); }
cc_result StreamContext_Play(struct AudioContext* ctx)  { return 0; }
cc_result StreamContext_Pause(struct AudioContext* ctx) { return ERR_NOT_SUPPORTED; }
cc_result StreamContext_Update(struct AudioContext* ctx, int* inUse) { return Audio_Poll(ctx, inUse); }

cc_bool SoundContext_FastPlay(struct AudioContext* ctx, struct AudioData* data) {
	int channels   = data->channels;
	int sampleRate = Audio_AdjustSampleRate(data->sampleRate, data->rate);
	return !ctx->channels || (ctx->channels == channels && ctx->sampleRate == sampleRate);
}

cc_result SoundContext_PlayData(struct AudioContext* ctx, struct AudioData* data) {
	cc_result res;
	if ((res = Audio_SetFormat(ctx, data->channels, data->sampleRate, data->rate))) return res;
	return QueueChunk(ctx, &data->chunk, 0);
}

cc_result SoundContext_PollBusy(struct AudioContext* ctx, cc_bool* isBusy) {
	int inUse = 1;
	Audio_Poll(ctx, &inUse);
	*isBusy = inUse > 0;
	return 0;
}

cc_bool Audio_DescribeError(cc_result res, cc_string* dst) { return false; }
#endif
