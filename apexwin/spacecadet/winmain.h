#pragma once
// ApexOS version of winmain: there is no main loop here. The ApexOS window
// (apexwin/pinball.c) drives the game through the Scp* functions at the end.
#include "gdrv.h"

enum class GameBindings;

class winmain
{
public:
	static constexpr const char* Version = "2.1.1 Apex99";
	static bool single_step;
	static SDL_Window* MainWindow;
	static SDL_Renderer* Renderer;
	static bool LaunchBallEnabled;
	static bool HighScoresEnabled;
	static bool DemoActive;
	static int MainMenuHeight;

	static void end_pause();
	static void new_game();
	static void pause(bool toggle = true);
	static void Restart();
	static void UpdateFrameRate();
	static void HandleGameBinding(GameBindings binding, bool shortcut);

	static bool no_time_loss, has_focus, restart, quit;
	static double TargetFrameTime;      /* ms per update */
};

extern "C" {
	/* called by pinball.c, on the desktop thread (the game uses the FPU) */
	int  ScpStart(const char* dataFolder);          /* 0 = running; else the game files weren't found */
	void ScpStop(void);
	void ScpUpdate(void);                            /* runs the updates due since the last call */
	void ScpRender(unsigned int* bits, int stride, int width, int height);
	void ScpKey(int sdlKey, int down);
	void ScpFocus(int has);
	void ScpCommand(int command);
	int  ScpState(int what);
	void ScpHighScoreName(const char* name);        /* the answer to ApexPort_AskName (NULL = cancelled) */
	int  ScpWantsRestart(void);
	int  ScpWantsQuit(void);
	/* implemented by pinball.c */
	void ApexPort_AskName(const char* prompt, const char* initial);
	void ApexPort_ShowText(const char* title, const char* text, int error);
	void ApexPort_Changed(void);                     /* the menu's ticks may have changed */
}

/* ScpCommand / ScpState */
enum {
	SCP_NEW_GAME = 1, SCP_LAUNCH_BALL, SCP_PAUSE, SCP_HIGH_SCORES, SCP_DEMO, SCP_EXIT,
	SCP_PLAYERS_1, SCP_PLAYERS_2, SCP_PLAYERS_3, SCP_PLAYERS_4,
	SCP_SOUNDS, SCP_MUSIC, SCP_STEREO,
	/* states only */
	SCP_PLAYERS = 100, SCP_PAUSED, SCP_LAUNCH_OK, SCP_SCORES_OK
};
