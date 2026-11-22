#include "pch.h"
#include "translations.h"


Lang translations::CurrentLanguage = Lang::English;
const LanguageInfo translations::Languages[static_cast<int>(Lang::Max)] =
{
	{Lang::Arabic, "ar", "Arabic"},
	{Lang::Czech, "cs", "Czech"},
	{Lang::Danish, "da", "Danish"},
	{Lang::German, "de", "German"},
	{Lang::Greek, "el", "Greek"},
	{Lang::English, "en", "English"},
	{Lang::Spanish, "es", "Spanish"},
	{Lang::Finnish, "fi", "Finnish"},
	{Lang::French, "fr", "French"},
	{Lang::Hebrew, "he", "Hebrew"},
	{Lang::Hungarian, "hu", "Hungarian"},
	{Lang::Italian, "it", "Italian"},
	{Lang::Japanese, "ja", "Japanese"},
	{Lang::Korean, "ko", "Korean"},
	{Lang::Norwegian, "nb", "Norwegian"},
	{Lang::Dutch, "nl", "Dutch"},
	{Lang::Polish, "pl", "Polish"},
	{Lang::BrazilianPortuguese, "pt_BR", "Brazilian Portuguese"},
	{Lang::Portuguese, "pt_PT", "Portuguese"},
	{Lang::Russian, "ru", "Russian"},
	{Lang::Swedish, "sv", "Swedish"},
	{Lang::Turkish, "tr", "Turkish"},
	{Lang::SimplifiedChinese, "zh_CN", "Simplified Chinese"},
	{Lang::TraditionalChinese, "zh_TW", "Traditional Chinese"},
};

void translations::SetCurrentLanguage(const char* short_name)
{
	for (const auto& langInfo : Languages)
	{
		if (!strcmp(short_name, langInfo.ShortName))
		{
			CurrentLanguage = langInfo.Language;
			return;
		}
	}

	assertm(false, "Unknown language");
}

const LanguageInfo* translations::GetCurrentLanguage()
{
	for (const auto& langInfo : Languages)
	{
		if (langInfo.Language == CurrentLanguage)
		{
			return &langInfo;
		}
	}

	return nullptr;
}

const char* translations::GetTranslation(Msg id)
{
	if (!TextArray::contains(id))
		return "!Missing MsgId!";

	// Current language assumed in bounds at this point
	auto text = Translations.Get(id, CurrentLanguage);

	// Fallback to English if available
	if (text == nullptr) 
	{
		text = Translations.Get(id, Lang::English);
		if (text == nullptr)
			text = "!Missing English text!";
	}

	return text;
}

void translations::GetGlyphRange(ImVector<ImWchar>* ranges)
{
#ifndef APEXOS
	ImFontGlyphRangesBuilder builder;

	for (int i = 0; i < (int)Msg::Max; i++)
	{
		const char* translation = GetTranslation((Msg)i);
		if (translation)
		{
			builder.AddText(translation);
		}
	}

	builder.AddRanges(ImGui::GetIO().Fonts->GetGlyphRangesDefault());
	builder.BuildRanges(ranges);
#endif
}

// ApexOS: only the English texts are kept (the game draws them with its own bitmap
// font, which has no other alphabets); the full table is in the upstream source.
const TextArray translations::Translations =
{
	{
		Msg::STRING101,
		{
			{ Lang::English, "Replay Awarded" },
		},
	},
	{
		Msg::STRING102,
		{
			{ Lang::English, "Ball Locked" },
		},
	},
	{
		Msg::STRING103,
		{
			{ Lang::English, "Center Post\n%ld" },
		},
	},
	{
		Msg::STRING104,
		{
			{ Lang::English, "Bonus Awarded\n%ld" },
		},
	},
	{
		Msg::STRING105,
		{
			{ Lang::English, "Bonus Activated" },
		},
	},
	{
		Msg::STRING106,
		{
			{ Lang::English, "Weapons Upgraded" },
		},
	},
	{
		Msg::STRING107,
		{
			{ Lang::English, "Engine Upgraded" },
		},
	},
	{
		Msg::STRING108,
		{
			{ Lang::English, "Bonus up 1 Million" },
		},
	},
	{
		Msg::STRING109,
		{
			{ Lang::English, "Extra Ball Available\n%ld" },
		},
	},
	{
		Msg::STRING110,
		{
			{ Lang::English, "Extra Ball" },
		},
	},
	{
		Msg::STRING111,
		{
			{ Lang::English, "Reflex Shot Award\n%ld" },
		},
	},
	{
		Msg::STRING112,
		{
			{ Lang::English, "Final Battle Won" },
		},
	},
	{
		Msg::STRING113,
		{
			{ Lang::English, "Hyperspace Bonus\n%ld" },
		},
	},
	{
		Msg::STRING114,
		{
			{ Lang::English, "Hyperspace Bonus Available" },
		},
	},
	{
		Msg::STRING115,
		{
			{ Lang::English, "Jackpot Awarded\n%ld" },
		},
	},
	{
		Msg::STRING116,
		{
			{ Lang::English, "Jackpot Activated" },
		},
	},
	{
		Msg::STRING117,
		{
			{ Lang::English, "Multiball" },
		},
	},
	{
		Msg::STRING118,
		{
			{ Lang::English, "Ramp Bonus Awarded" },
		},
	},
	{
		Msg::STRING119,
		{
			{ Lang::English, "Light Added" },
		},
	},
	{
		Msg::STRING120,
		{
			{ Lang::English, "Ramp Bonus On" },
		},
	},
	{
		Msg::STRING121,
		{
			{ Lang::English, "Light Reset Off" },
		},
	},
	{
		Msg::STRING122,
		{
			{ Lang::English, "Skill Shot\n%ld" },
		},
	},
	{
		Msg::STRING123,
		{
			{ Lang::English, "Game Paused\nF3 to Resume" },
		},
	},
	{
		Msg::STRING124,
		{
			{ Lang::English, "Continue Play" },
		},
	},
	{
		Msg::STRING125,
		{
			{ Lang::English, "F2 Starts New Game" },
		},
	},
	{
		Msg::STRING126,
		{
			{ Lang::English, "Careful..." },
		},
	},
	{
		Msg::STRING127,
		{
			{ Lang::English, "Player 1" },
		},
	},
	{
		Msg::STRING128,
		{
			{ Lang::English, "Player 2" },
		},
	},
	{
		Msg::STRING129,
		{
			{ Lang::English, "Player 3" },
		},
	},
	{
		Msg::STRING130,
		{
			{ Lang::English, "Player 4" },
		},
	},
	{
		Msg::STRING131,
		{
			{ Lang::English, "Demo\nPlayer 1" },
		},
	},
	{
		Msg::STRING132,
		{
			{ Lang::English, "Demo\nPlayer 2" },
		},
	},
	{
		Msg::STRING133,
		{
			{ Lang::English, "Demo\nPlayer 3" },
		},
	},
	{
		Msg::STRING134,
		{
			{ Lang::English, "Demo\nPlayer 4" },
		},
	},
	{
		Msg::STRING135,
		{
			{ Lang::English, "Game Over" },
		},
	},
	{
		Msg::STRING136,
		{
			{ Lang::English, "TILT!" },
		},
	},
	{
		Msg::STRING139,
		{
			{ Lang::English, "3D Pinball for Windows - Space Cadet" },
		},
	},
	{
		Msg::STRING141,
		{
			{ Lang::English, "Clear High Scores?" },
		},
	},
	{
		Msg::STRING142,
		{
			{ Lang::English, "Confirm" },
		},
	},
	{
		Msg::STRING144,
		{
			{ Lang::English, "Warning:" },
		},
	},
	{
		Msg::STRING145,
		{
			{ Lang::English, "Ship Re-Fueled" },
		},
	},
	{
		Msg::STRING146,
		{
			{ Lang::English, "Gravity Well" },
		},
	},
	{
		Msg::STRING147,
		{
			{ Lang::English, "Time Warp Forward" },
		},
	},
	{
		Msg::STRING148,
		{
			{ Lang::English, "Time Warp Backward" },
		},
	},
	{
		Msg::STRING149,
		{
			{ Lang::English, "Maelstrom!" },
		},
	},
	{
		Msg::STRING150,
		{
			{ Lang::English, "Wormhole" },
		},
	},
	{
		Msg::STRING151,
		{
			{ Lang::English, "Awaiting Deployment" },
		},
	},
	{
		Msg::STRING152,
		{
			{ Lang::English, "Flags Upgraded" },
		},
	},
	{
		Msg::STRING153,
		{
			{ Lang::English, "Bonus Hold" },
		},
	},
	{
		Msg::STRING154,
		{
			{ Lang::English, "Level One Commendation" },
		},
	},
	{
		Msg::STRING155,
		{
			{ Lang::English, "Level Two Commendation" },
		},
	},
	{
		Msg::STRING156,
		{
			{ Lang::English, "Level Three Commendation" },
		},
	},
	{
		Msg::STRING157,
		{
			{ Lang::English, "Field Multiplier 2x" },
		},
	},
	{
		Msg::STRING158,
		{
			{ Lang::English, "Field Multiplier 3x" },
		},
	},
	{
		Msg::STRING159,
		{
			{ Lang::English, "Field Multiplier 5x" },
		},
	},
	{
		Msg::STRING160,
		{
			{ Lang::English, "Field Multiplier 10x" },
		},
	},
	{
		Msg::STRING161,
		{
			{ Lang::English, "Target Practice" },
		},
	},
	{
		Msg::STRING162,
		{
			{ Lang::English, "Launch Training" },
		},
	},
	{
		Msg::STRING163,
		{
			{ Lang::English, "Re-Entry Training" },
		},
	},
	{
		Msg::STRING164,
		{
			{ Lang::English, "Science" },
		},
	},
	{
		Msg::STRING165,
		{
			{ Lang::English, "Stray Comet" },
		},
	},
	{
		Msg::STRING166,
		{
			{ Lang::English, "Black Hole" },
		},
	},
	{
		Msg::STRING167,
		{
			{ Lang::English, "Space Radiation" },
		},
	},
	{
		Msg::STRING168,
		{
			{ Lang::English, "Bug Hunt" },
		},
	},
	{
		Msg::STRING169,
		{
			{ Lang::English, "Alien Menace" },
		},
	},
	{
		Msg::STRING170,
		{
			{ Lang::English, "Rescue" },
		},
	},
	{
		Msg::STRING171,
		{
			{ Lang::English, "Satellite Retrieval" },
		},
	},
	{
		Msg::STRING172,
		{
			{ Lang::English, "Recon" },
		},
	},
	{
		Msg::STRING173,
		{
			{ Lang::English, "Doomsday Machine" },
		},
	},
	{
		Msg::STRING174,
		{
			{ Lang::English, "Cosmic Plague" },
		},
	},
	{
		Msg::STRING175,
		{
			{ Lang::English, "Secret" },
		},
	},
	{
		Msg::STRING176,
		{
			{ Lang::English, "Time Warp" },
		},
	},
	{
		Msg::STRING177,
		{
			{ Lang::English, "Maelstrom" },
		},
	},
	{
		Msg::STRING178,
		{
			{ Lang::English, "Mission Accepted\n%ld" },
		},
	},
	{
		Msg::STRING179,
		{
			{ Lang::English, "Mission Completed\n%ld" },
		},
	},
	{
		Msg::STRING180,
		{
			{ Lang::English, "%s Mission Selected" },
		},
	},
	{
		Msg::STRING181,
		{
			{ Lang::English, "Black Hole\n%ld" },
		},
	},
	{
		Msg::STRING182,
		{
			{ Lang::English, "Gravity Normalized\n%ld" },
		},
	},
	{
		Msg::STRING183,
		{
			{ Lang::English, "Gravity Well\n%ld" },
		},
	},
	{
		Msg::STRING184,
		{
			{ Lang::English, "Promotion to %s" },
		},
	},
	{
		Msg::STRING185,
		{
			{ Lang::English, "Cadet" },
		},
	},
	{
		Msg::STRING186,
		{
			{ Lang::English, "Ensign" },
		},
	},
	{
		Msg::STRING187,
		{
			{ Lang::English, "Lieutenant" },
		},
	},
	{
		Msg::STRING188,
		{
			{ Lang::English, "Captain" },
		},
	},
	{
		Msg::STRING189,
		{
			{ Lang::English, "Lt Commander" },
		},
	},
	{
		Msg::STRING190,
		{
			{ Lang::English, "Commander" },
		},
	},
	{
		Msg::STRING191,
		{
			{ Lang::English, "Commodore" },
		},
	},
	{
		Msg::STRING192,
		{
			{ Lang::English, "Admiral" },
		},
	},
	{
		Msg::STRING193,
		{
			{ Lang::English, "Fleet Admiral" },
		},
	},
	{
		Msg::STRING194,
		{
			{ Lang::English, "Wormhole Opened" },
		},
	},
	{
		Msg::STRING195,
		{
			{ Lang::English, "Crash Bonus\n%ld" },
		},
	},
	{
		Msg::STRING196,
		{
			{ Lang::English, "Replay Ball" },
		},
	},
	{
		Msg::STRING197,
		{
			{ Lang::English, "Re-Deploy" },
		},
	},
	{
		Msg::STRING198,
		{
			{ Lang::English, "Player 1 Shoot Again" },
		},
	},
	{
		Msg::STRING199,
		{
			{ Lang::English, "Player 2 Shoot Again" },
		},
	},
	{
		Msg::STRING200,
		{
			{ Lang::English, "Player 3 Shoot Again" },
		},
	},
	{
		Msg::STRING201,
		{
			{ Lang::English, "Player 4 Shoot Again" },
		},
	},
	{
		Msg::STRING204,
		{
			{ Lang::English, "About 3D Pinball" },
		},
	},
	{
		Msg::STRING205,
		{
			{ Lang::English, "Hit Mission Targets To Select Mission" },
		},
	},
	{
		Msg::STRING206,
		{
			{ Lang::English, "Re-Fuel Ship" },
		},
	},
	{
		Msg::STRING207,
		{
			{ Lang::English, "Launch Ramp To Accept %s Mission" },
		},
	},
	{
		Msg::STRING208,
		{
			{ Lang::English, "Attack Bumpers Hits\nLeft: %d" },
		},
	},
	{
		Msg::STRING209,
		{
			{ Lang::English, "Target Training Passed" },
		},
	},
	{
		Msg::STRING210,
		{
			{ Lang::English, "Mission Aborted" },
		},
	},
	{
		Msg::STRING211,
		{
			{ Lang::English, "Launches Left: %d" },
		},
	},
	{
		Msg::STRING212,
		{
			{ Lang::English, "Launch Training Passed" },
		},
	},
	{
		Msg::STRING213,
		{
			{ Lang::English, "Re-Entries Left: %d" },
		},
	},
	{
		Msg::STRING214,
		{
			{ Lang::English, "Re-Entry Training Passed" },
		},
	},
	{
		Msg::STRING215,
		{
			{ Lang::English, "Drop Targets\nLeft: %d" },
		},
	},
	{
		Msg::STRING216,
		{
			{ Lang::English, "Science Mission Completed" },
		},
	},
	{
		Msg::STRING217,
		{
			{ Lang::English, "Warning -- Low Fuel" },
		},
	},
	{
		Msg::STRING218,
		{
			{ Lang::English, "Fill Right Hazard Banks" },
		},
	},
	{
		Msg::STRING219,
		{
			{ Lang::English, "Hyperspace Launch" },
		},
	},
	{
		Msg::STRING220,
		{
			{ Lang::English, "Comet Destroyed" },
		},
	},
	{
		Msg::STRING221,
		{
			{ Lang::English, "Enter Wormhole" },
		},
	},
	{
		Msg::STRING222,
		{
			{ Lang::English, "Radiation Eliminated" },
		},
	},
	{
		Msg::STRING223,
		{
			{ Lang::English, "Upgrade Launch Bumpers" },
		},
	},
	{
		Msg::STRING224,
		{
			{ Lang::English, "Enter Black Hole" },
		},
	},
	{
		Msg::STRING225,
		{
			{ Lang::English, "Black Hole Eliminated" },
		},
	},
	{
		Msg::STRING226,
		{
			{ Lang::English, "Targets\nLeft: %d" },
		},
	},
	{
		Msg::STRING227,
		{
			{ Lang::English, "Xenomorphs Destroyed" },
		},
	},
	{
		Msg::STRING228,
		{
			{ Lang::English, "Upgrade Flags" },
		},
	},
	{
		Msg::STRING229,
		{
			{ Lang::English, "Hyperspace Launch" },
		},
	},
	{
		Msg::STRING230,
		{
			{ Lang::English, "Survivors Rescued" },
		},
	},
	{
		Msg::STRING231,
		{
			{ Lang::English, "Aliens Repelled" },
		},
	},
	{
		Msg::STRING232,
		{
			{ Lang::English, "Hit Fuel Targets" },
		},
	},
	{
		Msg::STRING233,
		{
			{ Lang::English, "Remote Attack Bumper Hits\nLeft: %d" },
		},
	},
	{
		Msg::STRING234,
		{
			{ Lang::English, "Satellite Repaired" },
		},
	},
	{
		Msg::STRING235,
		{
			{ Lang::English, "Lane Passes\nLeft: %d" },
		},
	},
	{
		Msg::STRING236,
		{
			{ Lang::English, "Shoot Ball Up Fuel Chute" },
		},
	},
	{
		Msg::STRING237,
		{
			{ Lang::English, "Survey Complete" },
		},
	},
	{
		Msg::STRING238,
		{
			{ Lang::English, "Out Lane Passes\nLeft: %d" },
		},
	},
	{
		Msg::STRING239,
		{
			{ Lang::English, "Doomsday Machine Destroyed" },
		},
	},
	{
		Msg::STRING240,
		{
			{ Lang::English, "Roll Flags: %d" },
		},
	},
	{
		Msg::STRING241,
		{
			{ Lang::English, "Hit Space Warp Rollover" },
		},
	},
	{
		Msg::STRING242,
		{
			{ Lang::English, "Plague Eliminated" },
		},
	},
	{
		Msg::STRING243,
		{
			{ Lang::English, "Hit Yellow Wormhole" },
		},
	},
	{
		Msg::STRING244,
		{
			{ Lang::English, "Hit Red Wormhole" },
		},
	},
	{
		Msg::STRING245,
		{
			{ Lang::English, "Hit Green Wormhole" },
		},
	},
	{
		Msg::STRING246,
		{
			{ Lang::English, "Plans Recovered" },
		},
	},
	{
		Msg::STRING247,
		{
			{ Lang::English, "Rebound Hits\nLeft: %d" },
		},
	},
	{
		Msg::STRING248,
		{
			{ Lang::English, "Hit Hyperspace Chute or Launch Ramp" },
		},
	},
	{
		Msg::STRING249,
		{
			{ Lang::English, "Drop Target Hits\nLeft: %d" },
		},
	},
	{
		Msg::STRING250,
		{
			{ Lang::English, "Spot Target Hits\nLeft: %d" },
		},
	},
	{
		Msg::STRING251,
		{
			{ Lang::English, "Lanes Passes\nLeft: %d" },
		},
	},
	{
		Msg::STRING252,
		{
			{ Lang::English, "Shoot Ball Up Fuel Chute" },
		},
	},
	{
		Msg::STRING253,
		{
			{ Lang::English, "Hit Launch Ramp" },
		},
	},
	{
		Msg::STRING254,
		{
			{ Lang::English, "Hit Flags" },
		},
	},
	{
		Msg::STRING255,
		{
			{ Lang::English, "Hit Worm Hole" },
		},
	},
	{
		Msg::STRING256,
		{
			{ Lang::English, "Hyperspace Chute to end Maelstrom" },
		},
	},
	{
		Msg::TextBoxUseBitmapFont,
		{
			{ Lang::English, "1 UseBitmapFont" },
		},
	},
	{
		Msg::STRING270,
		{
			{ Lang::English, "Error:" },
		},
	},
	{
		Msg::STRING271,
		{
			{ Lang::English, "Unable to find other tables." },
		},
	},
	{
		Msg::STRING272,
		{
			{ Lang::English, "3D Pinball\nSpace Cadet" },
		},
	},
	{
		Msg::STRING273,
		{
			{ Lang::English, "Promotion to %s" },
		},
	},
	{
		Msg::STRING274,
		{
			{ Lang::English, "Demotion to %s" },
		},
	},
	{
		Msg::STRING275,
		{
			{ Lang::English, "Upgrade Attack Bumpers" },
		},
	},
	{
		Msg::STRING276,
		{
			{ Lang::English, "Fill Left Hazard Banks" },
		},
	},
	{
		Msg::STRING277,
		{
			{ Lang::English, "HIGH SCORE" },
		},
	},
	{
		Msg::STRING279,
		{
			{ Lang::English, "Not enough memory to run 3D Pinball." },
		},
	},
	{
		Msg::STRING280,
		{
			{ Lang::English, "Player 1's Score\n%ld" },
		},
	},
	{
		Msg::STRING281,
		{
			{ Lang::English, "Player 2's Score\n%ld" },
		},
	},
	{
		Msg::STRING282,
		{
			{ Lang::English, "Player 3's Score\n%ld" },
		},
	},
	{
		Msg::STRING283,
		{
			{ Lang::English, "Player 4's Score\n%ld" },
		},
	},
	{
		Msg::STRING284,
		{
			{ Lang::English, "High Score 1\n%ld" },
		},
	},
	{
		Msg::STRING285,
		{
			{ Lang::English, "High Score 2\n%ld" },
		},
	},
	{
		Msg::STRING286,
		{
			{ Lang::English, "High Score 3\n%ld" },
		},
	},
	{
		Msg::STRING287,
		{
			{ Lang::English, "High Score 4\n%ld" },
		},
	},
	{
		Msg::STRING288,
		{
			{ Lang::English, "High Score 5\n%ld" },
		},
	},
	{
		Msg::ControlJackpotDoubled,
		{
			{ Lang::English, "Jackpot Doubled" },
		},
	},
	{
		Msg::TextBoxColor,
		{
			{ Lang::English, "255 255 255   (R G B default font color)" },
		},
	},
	{
		Msg::HIGHSCORES_Caption,
		{
			{ Lang::English, "High Scores" },
		},
	},
	{
		Msg::GenericOk,
		{
			{ Lang::English, "OK" },
		},
	},
	{
		Msg::GenericCancel,
		{
			{ Lang::English, "Cancel" },
		},
	},
	{
		Msg::HIGHSCORES_Clear,
		{
			{ Lang::English, "Clear" },
		},
	},
	{
		Msg::HIGHSCORES_Name,
		{
			{ Lang::English, "Name" },
		},
	},
	{
		Msg::HIGHSCORES_Score,
		{
			{ Lang::English, "Score" },
		},
	},
	{
		Msg::HIGHSCORES_Rank,
		{
			{ Lang::English, "Rank" },
		},
	},
	{
		Msg::KEYMAPPER_Caption,
		{
			{ Lang::English, "3D Pinball: Player Controls" },
		},
	},
	{
		Msg::KEYMAPPER_FlipperL,
		{
			{ Lang::English, "Left Flipper" },
		},
	},
	{
		Msg::KEYMAPPER_FlipperR,
		{
			{ Lang::English, "Right Flipper" },
		},
	},
	{
		Msg::KEYMAPPER_Plunger,
		{
			{ Lang::English, "Plunger" },
		},
	},
	{
		Msg::KEYMAPPER_BumpLeft,
		{
			{ Lang::English, "Left Table Bump" },
		},
	},
	{
		Msg::KEYMAPPER_BumpRight,
		{
			{ Lang::English, "Right Table Bump" },
		},
	},
	{
		Msg::KEYMAPPER_BumpBottom,
		{
			{ Lang::English, "Bottom Table Bump" },
		},
	},
	{
		Msg::KEYMAPPER_Default,
		{
			{ Lang::English, "Default" },
		},
	},
	{
		Msg::KEYMAPPER_Help1,
		{
			{ Lang::English, "To change game controls, choose the control options you want, click the Arrow buttons to change specific keys, and then choose OK." },
		},
	},
	{
		Msg::KEYMAPPER_Help2,
		{
			{ Lang::English, "To restore 3D Pinball to its original settings, choose Default, and then choose OK. To use the Arrow keys on the numeric keypad, make sure NUMLOCK is off." },
		},
	},
	{
		Msg::KEYMAPPER_Groupbox1,
		{
			{ Lang::English, "Control Options" },
		},
	},
	{
		Msg::KEYMAPPER_Groupbox2,
		{
			{ Lang::English, "Instructions" },
		},
	},
	{
		Msg::Menu1_New_Game,
		{
			{ Lang::English, "New Game" },
		},
	},
	{
		Msg::Menu1_About_Pinball,
		{
			{ Lang::English, "About Pinball" },
		},
	},
	{
		Msg::Menu1_High_Scores,
		{
			{ Lang::English, "High Scores..." },
		},
	},
	{
		Msg::Menu1_Exit,
		{
			{ Lang::English, "Exit" },
		},
	},
	{
		Msg::Menu1_Sounds,
		{
			{ Lang::English, "Sounds" },
		},
	},
	{
		Msg::Menu1_Music,
		{
			{ Lang::English, "Music" },
		},
	},
	{
		Msg::Menu1_Help_Topics,
		{
			{ Lang::English, "Help Topics" },
		},
	},
	{
		Msg::Menu1_Launch_Ball,
		{
			{ Lang::English, "Launch Ball" },
		},
	},
	{
		Msg::Menu1_Pause_Resume_Game,
		{
			{ Lang::English, "Pause/Resume Game" },
		},
	},
	{
		Msg::Menu1_Full_Screen,
		{
			{ Lang::English, "Full Screen" },
		},
	},
	{
		Msg::Menu1_Demo,
		{
			{ Lang::English, "Demo" },
		},
	},
	{
		Msg::Menu1_Select_Table,
		{
			{ Lang::English, "Select Table" },
		},
	},
	{
		Msg::Menu1_Player_Controls,
		{
			{ Lang::English, "Player Controls..." },
		},
	},
	{
		Msg::Menu1_1Player,
		{
			{ Lang::English, "1 Player" },
		},
	},
	{
		Msg::Menu1_2Players,
		{
			{ Lang::English, "2 Players" },
		},
	},
	{
		Msg::Menu1_3Players,
		{
			{ Lang::English, "3 Players" },
		},
	},
	{
		Msg::Menu1_4Players,
		{
			{ Lang::English, "4 Players" },
		},
	},
	{
		Msg::Menu1_WindowUniformScale,
		{
			{ Lang::English, "Uniform Scaling" },
		},
	},
	{
		Msg::Menu1_Game,
		{
			{ Lang::English, "Game" },
		},
	},
	{
		Msg::Menu1_Options,
		{
			{ Lang::English, "Options" },
		},
	},
	{
		Msg::Menu1_Select_Players,
		{
			{ Lang::English, "Select Players" },
		},
	},
	{
		Msg::Menu1_Table_Resolution,
		{
			{ Lang::English, "Table Resolution" },
		},
	},
	{
		Msg::Menu1_Help,
		{
			{ Lang::English, "Help" },
		},
	},
	{
		Msg::Menu1_UseMaxResolution_640x480,
		{
			{ Lang::English, "Use Maximum Resolution (640 x 480)" },
		},
	},
	{
		Msg::Menu1_UseMaxResolution_800x600,
		{
			{ Lang::English, "Use Maximum Resolution (800 x 600)" },
		},
	},
	{
		Msg::Menu1_UseMaxResolution_1024x768,
		{
			{ Lang::English, "Use Maximum Resolution (1024 x 768)" },
		},
	},
	{
		Msg::Menu1_ToggleShowMenu,
		{
			{ Lang::English, "Show Menu"},
		}
	}
};
