/*
 * SDL_mixer.h - the slice of SDL_mixer the game uses: sound effects play on
 * the ApexOS mixer (\Device\Wave0); music is MIDI, played by apexmidi.cpp.
 */
#pragma once
#include "SDL.h"

#define SDL_MIXER_MAJOR_VERSION 2
#define SDL_MIXER_MINOR_VERSION 0
#define SDL_MIXER_PATCHLEVEL 4
#define SDL_MIXER_VERSION_ATLEAST(X, Y, Z) 1
#define MIX_MAX_VOLUME 128
#define MIX_INIT_MID 0x20
#define MIX_DEFAULT_FREQUENCY 22050
#define MIX_DEFAULT_FORMAT 0x8010

typedef struct Mix_Chunk Mix_Chunk;
typedef struct Mix_Music Mix_Music;

int  Mix_Init(int flags);
void Mix_Quit(void);
int  Mix_OpenAudio(int frequency, Uint16 format, int channels, int chunksize);
void Mix_CloseAudio(void);
int  Mix_AllocateChannels(int numchans);
int  Mix_Volume(int channel, int volume);
Mix_Chunk *Mix_LoadWAV(const char *file);
void Mix_FreeChunk(Mix_Chunk *chunk);
int  Mix_PlayChannel(int channel, Mix_Chunk *chunk, int loops);
int  Mix_HaltChannel(int channel);
int  Mix_Playing(int channel);
void Mix_Pause(int channel);
void Mix_Resume(int channel);
int  Mix_SetPosition(int channel, Sint16 angle, Uint8 distance);

Mix_Music *Mix_LoadMUS_RW(SDL_RWops *src, int freesrc);
void Mix_FreeMusic(Mix_Music *music);
int  Mix_PlayMusic(Mix_Music *music, int loops);
int  Mix_HaltMusic(void);
int  Mix_VolumeMusic(int volume);
