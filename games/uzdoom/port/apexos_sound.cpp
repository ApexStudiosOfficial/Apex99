/*
** apexos_sound.cpp - UZDoom on ApexOS: sound effects and music, mixed here and
** played through one ApexOS sound stream.
**
** Sounds are decoded once (by ZMusic's decoders) into 16-bit samples. A mixing
** thread resamples every playing sound to the sound card's rate, pans it by where it
** is around the listener and attenuates it by distance (the game's own rolloff
** rules), adds the music streams, and keeps the ApexOS stream about 60 ms ahead.
**
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <math.h>
#include <pthread.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <vector>

#include "c_cvars.h"
#include "i_sound.h"
#include "i_soundinternal.h"
#include "s_soundinternal.h"
#include "printf.h"
#include "zmusic.h"
#include "apexos_port.h"

namespace
{
	struct Sample
	{
		std::vector<int16_t> data;      // interleaved
		int channels = 1;
		int rate = 11025;
		uint32_t frames = 0;
		uint32_t loopStart = 0, loopEnd = 0;
	};

	struct Voice
	{
		bool used = false, playing = false, ended = false;
		Sample *sfx = nullptr;
		double pos = 0, step = 1;
		float vol = 1, pitch = 1;
		float left = 1, right = 1;      // the 3D part: distance and pan
		bool loop = false, pausable = true, is3d = false;
		FISoundChannel *chan = nullptr;
	};

	const int MAX_VOICES = 64;
	const int MIX_FRAMES = 512;
}

class ApexSoundRenderer;

class ApexSoundStream : public SoundStream
{
public:
	ApexSoundRenderer *Owner;
	SoundStreamCallback Callback;
	void *UserData;
	int BufBytes, Channels, Rate;
	SampleType Type;
	std::vector<uint8_t> Buf;
	std::vector<float> Pending;         // stereo frames at the stream's own rate
	size_t PendingPos = 0;
	double Frac = 0;
	float Volume = 1;
	std::atomic<bool> Playing{false}, Paused{false}, Ended{false};
	uint64_t Played = 0;

	ApexSoundStream(ApexSoundRenderer *owner, SoundStreamCallback cb, int buffbytes, SampleType type, ChannelConfig chans, int rate, void *ud)
		: Owner(owner), Callback(cb), UserData(ud), BufBytes(buffbytes), Channels(chans == ChannelConfig_Stereo ? 2 : 1), Rate(rate), Type(type)
	{
		Buf.resize(buffbytes);
	}
	~ApexSoundStream() override;

	bool Play(bool looping, float volume) override { Volume = volume; Ended = false; Playing = true; return true; }
	void Stop() override { Playing = false; }
	void SetVolume(float volume) override { Volume = volume; }
	bool SetPaused(bool paused) override { Paused = paused; return true; }
	bool IsEnded() override { return Ended; }
	Position GetPlayPosition() override { return { Played, std::chrono::nanoseconds(60000000) }; }

	// fetches more from the music player, as stereo floats
	bool Refill()
	{
		if (!Callback(this, Buf.data(), BufBytes, UserData)) return false;
		int ss = Type == SampleType_UInt8 ? 1 : Type == SampleType_Int16 ? 2 : 4;
		int frames = BufBytes / (ss * Channels);
		Pending.erase(Pending.begin(), Pending.begin() + PendingPos * 2);
		PendingPos = 0;
		size_t base = Pending.size();
		Pending.resize(base + frames * 2);
		for (int i = 0; i < frames; i++)
		{
			float s[2];
			for (int c = 0; c < Channels; c++)
			{
				int k = i * Channels + c;
				if (Type == SampleType_UInt8) s[c] = (Buf[k] - 128) / 128.f;
				else if (Type == SampleType_Int16) s[c] = ((int16_t *)Buf.data())[k] / 32768.f;
				else s[c] = ((float *)Buf.data())[k];
			}
			if (Channels == 1) s[1] = s[0];
			Pending[base + i * 2] = s[0];
			Pending[base + i * 2 + 1] = s[1];
		}
		return true;
	}

	// mixes count frames at outRate into mix (stereo floats)
	void Mix(float *mix, int count, int outRate, float musicVolume)
	{
		if (!Playing || Paused || Ended) return;
		double step = (double)Rate / outRate;
		float v = Volume * musicVolume;
		for (int i = 0; i < count; i++)
		{
			while (PendingPos + 1 >= Pending.size() / 2)
			{
				if (!Refill()) { Ended = true; return; }
			}
			const float *a = &Pending[PendingPos * 2];
			float f = (float)Frac;
			mix[i * 2] += (a[0] + (a[2] - a[0]) * f) * v;
			mix[i * 2 + 1] += (a[1] + (a[3] - a[1]) * f) * v;
			Frac += step;
			int adv = (int)Frac;
			Frac -= adv;
			PendingPos += adv;
			Played += adv;
		}
	}
};

class ApexSoundRenderer : public SoundRenderer
{
public:
	long Stream = -1;
	int OutRate = 44100;
	float SfxVolume = 1, MusicVolume = 1;
	int SfxPaused = 0;
	bool Inactive = false, Synced = false;
	Voice Voices[MAX_VOICES];
	std::vector<ApexSoundStream *> Streams;
	std::recursive_mutex Lock;
	pthread_t Thread;
	std::atomic<bool> Quit{false};
	SoundListener Listener = {};

	ApexSoundRenderer()
	{
		unsigned rate = AudStreamOutputRate();
		if (!rate) return;
		OutRate = rate;
		Stream = AudStreamOpen(rate, 2);
		if (Stream < 0) return;
		pthread_create(&Thread, nullptr, [](void *p) -> void * { ((ApexSoundRenderer *)p)->MixLoop(); return nullptr; }, this);
		Printf("ApexOS sound: %d Hz\n", OutRate);
	}

	~ApexSoundRenderer() override
	{
		if (Stream >= 0)
		{
			Quit = true;
			pthread_join(Thread, nullptr);
			AudStreamClose(Stream);
		}
	}

	void MixLoop()
	{
		std::vector<float> mix(MIX_FRAMES * 2);
		std::vector<int16_t> out(MIX_FRAMES * 2);
		const unsigned ahead = OutRate * 60 / 1000;
		int stuck = 0;
		unsigned lastQueued = 0;
		while (!Quit)
		{
			unsigned queued = AudStreamQueued(Stream);
			if (queued >= ahead)
			{
				// a card that stopped taking sound mustn't hold the game up
				stuck = queued == lastQueued ? stuck + 1 : 0;
				lastQueued = queued;
				usleep(stuck > 100 ? 20000 : 4000);
				continue;
			}
			std::fill(mix.begin(), mix.end(), 0.f);
			{
				std::lock_guard<std::recursive_mutex> g(Lock);
				for (auto &v : Voices) MixVoice(v, mix.data(), MIX_FRAMES);
				for (auto s : Streams) s->Mix(mix.data(), MIX_FRAMES, OutRate, Inactive ? 0.f : MusicVolume);
			}
			for (int i = 0; i < MIX_FRAMES * 2; i++)
			{
				float f = mix[i] * 32767.f;
				out[i] = (int16_t)(f > 32767.f ? 32767 : f < -32768.f ? -32768 : (int)f);
			}
			AudStreamWrite(Stream, out.data(), MIX_FRAMES, 2, 1);
		}
	}

	void MixVoice(Voice &v, float *mix, int count)
	{
		if (!v.used || !v.playing || v.ended || !v.sfx) return;
		if (Synced || (v.pausable && SfxPaused) || Inactive) return;
		const Sample &s = *v.sfx;
		if (!s.frames) { v.ended = true; return; }
		float gl = v.vol * SfxVolume * v.left, gr = v.vol * SfxVolume * v.right;
		uint32_t end = v.loop && s.loopEnd > s.loopStart ? s.loopEnd : s.frames;
		for (int i = 0; i < count; i++)
		{
			uint32_t p = (uint32_t)v.pos;
			if (p >= end)
			{
				if (v.loop) { v.pos = s.loopStart + (v.pos - end); p = (uint32_t)v.pos; if (p >= end) { v.pos = s.loopStart; p = s.loopStart; } }
				else { v.ended = true; return; }
			}
			float a, b;
			if (s.channels == 2) { a = s.data[p * 2] / 32768.f; b = s.data[p * 2 + 1] / 32768.f; }
			else a = b = s.data[p] / 32768.f;
			mix[i * 2] += a * gl;
			mix[i * 2 + 1] += b * gr;
			v.pos += v.step;
		}
	}

	bool IsValid() override { return Stream >= 0; }
	void SetSfxVolume(float volume) override { SfxVolume = volume; }
	void SetMusicVolume(float volume) override { MusicVolume = volume; }
	void UpdateMusicParams() override {}
	float GetOutputRate() override { return (float)OutRate; }

	SoundHandle Store(Sample *s)
	{
		SoundHandle h;
		h.data = s;
		return h;
	}

	SoundHandle LoadSound(uint8_t *sfxdata, int length, int def_loop_start, int def_loop_end) override
	{
		SoundHandle retval = { nullptr };
		uint32_t loop_start = 0, loop_end = ~0u;
		zmusic_bool startass = false, endass = false;
		if (def_loop_start < 0) FindLoopTags(sfxdata, length, &loop_start, &startass, &loop_end, &endass);
		else { loop_start = def_loop_start; loop_end = def_loop_end; startass = endass = true; }

		auto decoder = CreateDecoder(sfxdata, length, true);
		if (!decoder) return retval;
		ChannelConfig chans;
		SampleType type;
		int srate;
		SoundDecoder_GetInfo(decoder, &srate, &chans, &type);
		std::vector<uint8_t> raw;
		size_t total = 0, got;
		raw.resize(32768);
		while ((got = SoundDecoder_Read(decoder, raw.data() + total, raw.size() - total)) > 0)
		{
			total += got;
			if (total == raw.size()) raw.resize(raw.size() * 2);
		}
		SoundDecoder_Close(decoder);
		if (!total) return retval;

		auto s = new Sample;
		s->channels = chans == ChannelConfig_Stereo ? 2 : 1;
		s->rate = srate;
		int ss = type == SampleType_UInt8 ? 1 : type == SampleType_Int16 ? 2 : 4;
		size_t n = total / ss;
		s->data.resize(n);
		for (size_t i = 0; i < n; i++)
		{
			if (type == SampleType_UInt8) s->data[i] = (int16_t)((raw[i] - 128) << 8);
			else if (type == SampleType_Int16) s->data[i] = ((int16_t *)raw.data())[i];
			else { float f = ((float *)raw.data())[i] * 32767.f; s->data[i] = (int16_t)(f > 32767 ? 32767 : f < -32768 ? -32768 : f); }
		}
		s->frames = (uint32_t)(n / s->channels);
		if (!startass) loop_start = (uint32_t)((uint64_t)loop_start * srate / 1000);
		if (!endass && loop_end != ~0u) loop_end = (uint32_t)((uint64_t)loop_end * srate / 1000);
		if (loop_start > s->frames) loop_start = 0;
		if (loop_end > s->frames) loop_end = s->frames;
		s->loopStart = loop_start;
		s->loopEnd = loop_end;
		return Store(s);
	}

	SoundHandle LoadSoundRaw(uint8_t *sfxdata, int length, int frequency, int channels, int bits, int loopstart, int loopend) override
	{
		if (length <= 0 || channels <= 0 || (bits != 8 && bits != 16 && bits != -8 && bits != -16)) return { nullptr };
		auto s = new Sample;
		s->channels = channels > 1 ? 2 : 1;
		s->rate = frequency;
		int bytes = abs(bits) / 8;
		size_t n = length / bytes;
		n -= n % channels;
		std::vector<int16_t> d(n);
		for (size_t i = 0; i < n; i++)
		{
			if (bits == 8) d[i] = (int16_t)((sfxdata[i] - 128) << 8);
			else if (bits == -8) d[i] = (int16_t)(((int8_t)sfxdata[i]) << 8);
			else d[i] = (int16_t)(sfxdata[i * 2] | (sfxdata[i * 2 + 1] << 8));
		}
		if (channels > 2)
		{
			// only the first two channels are kept
			std::vector<int16_t> st(n / channels * 2);
			for (size_t f = 0; f < n / channels; f++) { st[f * 2] = d[f * channels]; st[f * 2 + 1] = d[f * channels + 1]; }
			d.swap(st);
		}
		s->data.swap(d);
		s->frames = (uint32_t)(s->data.size() / s->channels);
		if (loopstart < 0) loopstart = 0;
		if (loopend < 0 || (uint32_t)loopend > s->frames) loopend = s->frames;
		s->loopStart = loopstart;
		s->loopEnd = loopend;
		return Store(s);
	}

	void UnloadSound(SoundHandle sfx) override
	{
		if (!sfx.data) return;
		Sample *s = (Sample *)sfx.data;
		// stop whatever is still playing it
		FSoundChan *schan = soundEngine->GetChannels();
		while (schan)
		{
			FSoundChan *next = schan->NextChan;
			Voice *v = (Voice *)schan->SysChannel;
			if (v && v->sfx == s) StopChannel(schan);
			schan = next;
		}
		std::lock_guard<std::recursive_mutex> g(Lock);
		for (auto &v : Voices) if (v.used && v.sfx == s) { v.used = false; v.sfx = nullptr; }
		delete s;
	}

	unsigned int GetMSLength(SoundHandle sfx) override
	{
		Sample *s = (Sample *)sfx.data;
		return s && s->rate ? (unsigned)((uint64_t)s->frames * 1000 / s->rate) : 0;
	}
	unsigned int GetSampleLength(SoundHandle sfx) override
	{
		Sample *s = (Sample *)sfx.data;
		return s ? s->frames : 0;
	}

	SoundStream *CreateStream(SoundStreamCallback callback, int buffbytes, SampleType stype, ChannelConfig chans, int samplerate, void *userdata) override
	{
		auto s = new ApexSoundStream(this, callback, buffbytes, stype, chans, samplerate, userdata);
		std::lock_guard<std::recursive_mutex> g(Lock);
		Streams.push_back(s);
		return s;
	}

	void RemoveStream(ApexSoundStream *s)
	{
		std::lock_guard<std::recursive_mutex> g(Lock);
		Streams.erase(std::remove(Streams.begin(), Streams.end(), s), Streams.end());
	}

	Voice *FreeVoice(int priority, float dist_sqr)
	{
		for (auto &v : Voices) if (!v.used) return &v;
		// all busy: the quietest, farthest 3D sound goes
		FSoundChan *lowest = nullptr;
		for (FSoundChan *c = soundEngine->GetChannels(); c; c = c->NextChan)
		{
			if (!c->SysChannel) continue;
			if (!lowest || c->Priority < lowest->Priority || (c->Priority == lowest->Priority && c->DistanceSqr > lowest->DistanceSqr))
				lowest = c;
		}
		if (lowest && (lowest->Priority < priority || (lowest->Priority == priority && lowest->DistanceSqr > dist_sqr)))
		{
			StopChannel(lowest);
			for (auto &v : Voices) if (!v.used) return &v;
		}
		return nullptr;
	}

	void StartVoice(Voice *v, Sample *s, float vol, float pitch, int chanflags, FISoundChannel *reuse_chan, float startTime)
	{
		v->sfx = s;
		v->vol = vol;
		v->pitch = pitch > 0.0001f ? pitch : 0.0001f;
		v->step = (double)s->rate * v->pitch / OutRate;
		v->loop = (chanflags & SNDF_LOOP) != 0;
		v->pausable = !(chanflags & SNDF_NOPAUSE);
		v->pos = 0;
		v->ended = false;
		if (!reuse_chan || reuse_chan->StartTime == 0)
		{
			double len = (double)s->frames / s->rate;
			double st = v->loop ? (len > 0 ? fmod(startTime, len) : 0) : std::min<double>(std::max<double>(startTime, 0), len);
			v->pos = st * s->rate;
		}
		else if (chanflags & SNDF_ABSTIME) v->pos = (double)reuse_chan->StartTime;
		v->playing = true;
		v->used = true;
	}

	FISoundChannel *StartSound(SoundHandle sfx, float vol, float pitch, int chanflags, FISoundChannel *reuse_chan, float startTime) override
	{
		if (!sfx.data) return nullptr;
		std::lock_guard<std::recursive_mutex> g(Lock);
		Voice *v = FreeVoice(0x7fffffff, 0);
		if (!v) return nullptr;
		v->left = v->right = 1;
		v->is3d = false;
		StartVoice(v, (Sample *)sfx.data, vol, pitch, chanflags, reuse_chan, startTime);
		FISoundChannel *chan = reuse_chan;
		if (!chan) chan = soundEngine->GetChannel(v);
		else chan->SysChannel = v;
		chan->Rolloff.RolloffType = ROLLOFF_Log;
		chan->Rolloff.RolloffFactor = 0;
		chan->Rolloff.MinDistance = 1;
		chan->DistanceSqr = 0;
		chan->ManualRolloff = false;
		v->chan = chan;
		return chan;
	}

	// distance attenuation and left/right from where the sound is
	void Position(Voice *v, FISoundChannel *chan, const FVector3 &pos, bool areasound)
	{
		FVector3 d = pos - Listener.position;
		float dist_sqr = d.LengthSquared();
		chan->DistanceSqr = dist_sqr;
		float gain = soundEngine->GetRolloff(&chan->Rolloff, sqrtf(dist_sqr) * chan->DistanceScale);
		float pan = 0;
		if (dist_sqr > 1.f && !areasound)
		{
			float dist = sqrtf(d.X * d.X + d.Z * d.Z);
			if (dist > 0.001f)
			{
				// the listener's right, in the map plane (X, Z here)
				float rx = sinf(Listener.angle), rz = -cosf(Listener.angle);
				pan = (d.X * rx + d.Z * rz) / dist;
				pan *= std::min(1.f, dist / 64.f);
			}
		}
		v->left = gain * std::min(1.f, 1.f - pan) * (pan > 0 ? 1.f - pan * 0.4f : 1.f);
		v->right = gain * std::min(1.f, 1.f + pan) * (pan < 0 ? 1.f + pan * 0.4f : 1.f);
		v->left = std::min(v->left, gain);
		v->right = std::min(v->right, gain);
	}

	FISoundChannel *StartSound3D(SoundHandle sfx, SoundListener *listener, float vol, FRolloffInfo *rolloff, float distscale, float pitch,
		int priority, const FVector3 &pos, const FVector3 &vel, int channum, int chanflags, FISoundChannel *reuse_chan, float startTime) override
	{
		if (!sfx.data) return nullptr;
		std::lock_guard<std::recursive_mutex> g(Lock);
		if (listener) Listener = *listener;
		float dist_sqr = (pos - Listener.position).LengthSquared();
		Voice *v = FreeVoice(priority, dist_sqr);
		if (!v) return nullptr;
		FISoundChannel *chan = reuse_chan;
		if (!chan) chan = soundEngine->GetChannel(v);
		else chan->SysChannel = v;
		chan->Rolloff = *rolloff;
		chan->DistanceScale = distscale;
		chan->ManualRolloff = true;
		v->is3d = true;
		Position(v, chan, pos, (chanflags & SNDF_AREA) != 0);
		StartVoice(v, (Sample *)sfx.data, vol, pitch, chanflags, reuse_chan, startTime);
		v->chan = chan;
		return chan;
	}

	void StopChannel(FISoundChannel *chan) override
	{
		if (!chan || !chan->SysChannel) return;
		Voice *v = (Voice *)chan->SysChannel;
		soundEngine->ChannelEnded(chan);
		{
			std::lock_guard<std::recursive_mutex> g(Lock);
			v->used = v->playing = false;
			v->sfx = nullptr;
			v->chan = nullptr;
		}
		if (!(chan->ChanFlags & CHANF_EVICTED))
			soundEngine->SoundDone(chan);
	}

	void ChannelVolume(FISoundChannel *chan, float volume) override
	{
		if (chan && chan->SysChannel) ((Voice *)chan->SysChannel)->vol = volume;
	}

	void ChannelPitch(FISoundChannel *chan, float pitch) override
	{
		if (!chan || !chan->SysChannel) return;
		Voice *v = (Voice *)chan->SysChannel;
		std::lock_guard<std::recursive_mutex> g(Lock);
		v->pitch = pitch > 0.0001f ? pitch : 0.0001f;
		if (v->sfx) v->step = (double)v->sfx->rate * v->pitch / OutRate;
	}

	void MarkStartTime(FISoundChannel *chan, float startTime) override
	{
		using namespace std::chrono;
		auto diff = steady_clock::now().time_since_epoch() - duration_cast<nanoseconds>(duration<double>(startTime));
		chan->StartTime = static_cast<uint64_t>(duration_cast<nanoseconds>(diff).count());
	}

	unsigned int GetPosition(FISoundChannel *chan) override
	{
		if (!chan || !chan->SysChannel) return 0;
		return (unsigned)((Voice *)chan->SysChannel)->pos;
	}

	float GetAudibility(FISoundChannel *chan) override
	{
		if (!chan || !chan->SysChannel) return 0;
		Voice *v = (Voice *)chan->SysChannel;
		return v->vol * SfxVolume * std::max(v->left, v->right);
	}

	void Sync(bool sync) override { Synced = sync; }
	void SetSfxPaused(bool paused, int slot) override
	{
		if (paused) SfxPaused |= 1 << slot;
		else SfxPaused &= ~(1 << slot);
	}
	void SetInactive(EInactiveState inactive) override { Inactive = inactive != INACTIVE_Active; }

	void UpdateSoundParams3D(SoundListener *listener, FISoundChannel *chan, bool areasound, const FVector3 &pos, const FVector3 &vel) override
	{
		if (!chan || !chan->SysChannel) return;
		std::lock_guard<std::recursive_mutex> g(Lock);
		if (listener) Listener = *listener;
		Position((Voice *)chan->SysChannel, chan, pos, areasound);
	}

	void UpdateListener(SoundListener *listener) override
	{
		if (listener && listener->valid)
		{
			std::lock_guard<std::recursive_mutex> g(Lock);
			Listener = *listener;
		}
	}

	// sounds that finished are handed back to the sound engine
	void UpdateSounds() override
	{
		FSoundChan *schan = soundEngine->GetChannels();
		while (schan)
		{
			FSoundChan *next = schan->NextChan;
			Voice *v = (Voice *)schan->SysChannel;
			if (v && v->ended) StopChannel(schan);
			schan = next;
		}
	}

	void PrintStatus() override { Printf("Output: ApexOS sound stream, %d Hz\n", OutRate); }
	void PrintDriversList() override { Printf("ApexOS\n"); }
	FString GatherStats() override
	{
		int n = 0;
		for (auto &v : Voices) n += v.used;
		FString out;
		out.Format("%d sounds playing, %d music streams", n, (int)Streams.size());
		return out;
	}
};

ApexSoundStream::~ApexSoundStream()
{
	Owner->RemoveStream(this);
}

SoundRenderer *I_CreateApexSound()
{
	return new ApexSoundRenderer;
}
