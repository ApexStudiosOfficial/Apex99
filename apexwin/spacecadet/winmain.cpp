// ApexOS port of winmain.cpp: the SDL main loop is replaced by calls from the
// ApexOS window (apexwin/pinball.c), which runs on the desktop thread.
#include "pch.h"
#include "winmain.h"

#include "control.h"
#include "fullscrn.h"
#include "high_score.h"
#include "midi.h"
#include "options.h"
#include "pb.h"
#include "render.h"
#include "Sound.h"
#include "translations.h"

SDL_Window* winmain::MainWindow = nullptr;
SDL_Renderer* winmain::Renderer = nullptr;
bool winmain::single_step = false;
bool winmain::LaunchBallEnabled = true;
bool winmain::HighScoresEnabled = true;
bool winmain::DemoActive = false;
int winmain::MainMenuHeight = 0;
bool winmain::no_time_loss = false;
bool winmain::has_focus = true;
bool winmain::restart = false;
bool winmain::quit = false;
double winmain::TargetFrameTime = 1000.0 / 120;

static optionsStruct& Options = options::Options;
static bool Running;
static Uint64 LastTick;
static double Pending;

SDL_Renderer* ApexPort_CreateRenderer();
void ApexPort_SetTarget(SDL_Renderer* r, unsigned int* bits, int stride, int width, int height);
void ApexPort_FillTarget(SDL_Renderer* r, unsigned int color);
extern std::string ApexPort_DataFolder;
extern "C" void ApexPort_Tick(void);

void winmain::end_pause()
{
	if (single_step)
	{
		pb::pause_continue();
		no_time_loss = true;
	}
}

void winmain::new_game()
{
	end_pause();
	pb::replay_level(false);
}

void winmain::pause(bool toggle)
{
	if (toggle || !single_step)
	{
		pb::pause_continue();
		no_time_loss = true;
	}
	ApexPort_Changed();
}

void winmain::Restart()
{
	restart = true;
}

void winmain::UpdateFrameRate()
{
	TargetFrameTime = 1000.0 / Options.UpdatesPerSecond.V;
}

void winmain::HandleGameBinding(GameBindings binding, bool shortcut)
{
	switch (binding)
	{
	case GameBindings::TogglePause:
		pause();
		break;
	case GameBindings::NewGame:
		new_game();
		break;
	case GameBindings::ToggleSounds:
		options::toggle(Menu1::Sounds);
		ApexPort_Changed();
		break;
	case GameBindings::ToggleMusic:
		options::toggle(Menu1::Music);
		ApexPort_Changed();
		break;
	case GameBindings::Exit:
		quit = true;
		break;
	default:
		break;
	}
}

extern "C" int ScpStart(const char* dataFolder)
{
	ApexPort_DataFolder = dataFolder;
	winmain::restart = winmain::quit = false;
	winmain::single_step = false;
	if (!winmain::Renderer)
		winmain::Renderer = ApexPort_CreateRenderer();

	options::InitPrimary();
	std::vector<const char*> searchPaths{ ApexPort_DataFolder.c_str() };
	pb::SelectDatFile(searchPaths);
	options::InitSecondary();

	Sound::Init(true, Options.SoundChannels, Options.Sounds, Options.SoundVolume);
	if (!midi::music_init(true, Options.MusicVolume))
		Options.Music = false;

	if (pb::init())
	{
		options::uninit();
		midi::music_shutdown();
		Sound::Close();
		return 1;
	}
	fullscrn::init();
	pb::reset_table();
	pb::firsttime_setup();
	pb::replay_level(false);
	Running = true;
	winmain::has_focus = true;
	LastTick = SDL_GetPerformanceCounter();
	Pending = 0;
	return 0;
}

extern "C" void ScpStop(void)
{
	if (!Running)
		return;
	Running = false;
	options::uninit();
	midi::music_shutdown();
	Sound::Close();
	pb::uninit();
}

extern "C" void ScpUpdate(void)
{
	if (!Running)
		return;
	auto now = SDL_GetPerformanceCounter();
	double elapsed = (double)(now - LastTick) * 1000.0 / (double)SDL_GetPerformanceFrequency();
	LastTick = now;
	if (!winmain::has_focus || winmain::single_step || winmain::no_time_loss)
	{
		winmain::no_time_loss = false;
		Pending = 0;
		return;
	}
	// the game steps in fixed updates; never more than a few per call so a slow machine just runs slower
	Pending = std::min(Pending + elapsed, winmain::TargetFrameTime * 8);
	while (Pending >= winmain::TargetFrameTime)
	{
		pb::frame(static_cast<float>(winmain::TargetFrameTime));
		Pending -= winmain::TargetFrameTime;
	}
	high_score::RenderHighScoreDialog();
	ApexPort_Tick();
}

extern "C" void ScpRender(unsigned int* bits, int stride, int width, int height)
{
	if (!Running || width <= 0 || height <= 0)
		return;
	static int lastW, lastH;
	ApexPort_SetTarget(winmain::Renderer, bits, stride, width, height);
	if (width != lastW || height != lastH)
	{
		lastW = width;
		lastH = height;
		fullscrn::window_size_changed();
	}
	ApexPort_FillTarget(winmain::Renderer, 0xFF000000);
	render::PresentVScreen();
}

extern "C" void ScpKey(int sdlKey, int down)
{
	if (!Running)
		return;
	if (down)
		pb::InputDown({InputTypes::Keyboard, sdlKey});
	else
		pb::InputUp({InputTypes::Keyboard, sdlKey});
}

extern "C" void ScpFocus(int has)
{
	if (!Running || winmain::has_focus == (has != 0))
		return;
	winmain::has_focus = has != 0;
	if (has)
	{
		Sound::Activate();
		if (Options.Music && !winmain::single_step)
			midi::music_play();
		winmain::no_time_loss = true;
	}
	else
	{
		Sound::Deactivate();
		midi::music_stop();
		pb::loose_focus();
	}
}

extern "C" void ScpCommand(int command)
{
	if (!Running)
		return;
	switch (command)
	{
	case SCP_NEW_GAME: winmain::new_game(); break;
	case SCP_LAUNCH_BALL: winmain::end_pause(); pb::launch_ball(); break;
	case SCP_PAUSE: winmain::pause(); break;
	case SCP_HIGH_SCORES: winmain::pause(false); pb::high_scores(); break;
	case SCP_DEMO: winmain::end_pause(); pb::toggle_demo(); break;
	case SCP_EXIT: winmain::quit = true; break;
	case SCP_PLAYERS_1: case SCP_PLAYERS_2: case SCP_PLAYERS_3: case SCP_PLAYERS_4:
		options::toggle(static_cast<Menu1>(static_cast<int>(Menu1::OnePlayer) + command - SCP_PLAYERS_1));
		winmain::new_game();
		break;
	case SCP_SOUNDS: options::toggle(Menu1::Sounds); break;
	case SCP_MUSIC: options::toggle(Menu1::Music); break;
	case SCP_STEREO: options::toggle(Menu1::SoundStereo); break;
	default: break;
	}
	ApexPort_Changed();
}

extern "C" int ScpState(int what)
{
	switch (what)
	{
	case SCP_PLAYERS: return Options.Players;
	case SCP_PAUSED: return winmain::single_step;
	case SCP_LAUNCH_OK: return winmain::LaunchBallEnabled;
	case SCP_SCORES_OK: return winmain::HighScoresEnabled;
	case SCP_DEMO: return winmain::DemoActive;
	case SCP_SOUNDS: return Options.Sounds;
	case SCP_MUSIC: return Options.Music;
	case SCP_STEREO: return Options.SoundStereo;
	default: return 0;
	}
}

extern "C" int ScpWantsRestart(void) { return winmain::restart; }
extern "C" int ScpWantsQuit(void) { return winmain::quit; }
