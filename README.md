# Rayman Legends Retold: Classic SFX Restorer

**Highly experimental and still in development.** Some sounds may be too loud, missing, or out of sync. Others may stutter, overlap, or keep looping after you let go of a button.

I made this for fun, out of boredom, to see how much of the original sound I could bring back. The mod uses sound effects from your installed copy of **Rayman Legends (2013)** in **Rayman Legends Retold**. You can choose which groups of sounds to swap. The download contains no audio from either game.

[**Download the mod**](https://github.com/krystian09210/rayman-legends-retold-sfx-restorer/releases/tag/v0.1.0)

## Install

You need both games installed. The current download is for **Windows, Steam Retold, Title Update 2**.

1. Install [ZArkadia's Mod Loader](https://www.nexusmods.com/raymanlegendsretold/mods/1) in your Retold folder. Use the folder that contains `RaymanLegendsRetold_steam.exe`.
2. Download the mod ZIP from [the release page](https://github.com/krystian09210/rayman-legends-retold-sfx-restorer/releases/tag/v0.1.0) and extract it into that same folder. The ZIP puts the mod files in `mods`.
3. Start Retold through Steam.

If the mod can't find the original game, open `mods/RLR_SFX_Restore.ini` in Notepad. Under `[Paths]`, set `OriginalGamePath` to your Rayman Legends (2013) folder. It can be on a different drive.

## Choose which sounds to swap

In `mods/RLR_SFX_Restore.ini`, find `[SoundGroups]`. Set a group to `1` for the classic sounds or `0` for Retold. For example, `Enemies=0` keeps Retold's enemy sounds. Restart the game after saving.

Player, enemy, world and interface effects start enabled. Ambience, cutscene effects and the short level-end cue are optional. [Settings and individual sound overrides](https://github.com/krystian09210/rayman-legends-retold-sfx-restorer/blob/main/guides/HowItWorks.md#settings-reference).

To uninstall, close the game and remove the three `RLR_SFX_Restore` files from the `mods` folder. For updates, keep a copy of your edited `.ini`.

## Report a sound problem

Please open a [sound issue](https://github.com/krystian09210/rayman-legends-retold-sfx-restorer/issues/new/choose). Tell me **which level and character**, **what you did**, and **what sounded wrong**. For example, “Rayman’s charged attack keeps looping after I let go.” A short clip can help if you have one.

## What's in this repository?

- [Guides](https://github.com/krystian09210/rayman-legends-retold-sfx-restorer/tree/main/guides) explains how the mod works and covers the extra settings.
- [Sound library](https://github.com/krystian09210/rayman-legends-retold-sfx-restorer/tree/main/sound-library) lists sounds in both games and which ones the mod tries to swap.
- [Source](https://github.com/krystian09210/rayman-legends-retold-sfx-restorer/tree/main/source) contains the code for the mod.
- [Tools](https://github.com/krystian09210/rayman-legends-retold-sfx-restorer/tree/main/tools) contains scripts for rebuilding the sound lists.

## Credits

- **ZArkadia** made the mod loader. [Mod Loader on Nexus Mods](https://www.nexusmods.com/raymanlegendsretold/mods/1)
- **DeepSeek 4.1 Flash (1214)** in **OpenCode** made the first working prototype. **Nemotron 3.5 Lightning** in OpenCode introduced a playback regression. **GPT Sol 6.2 Medium** restored playback and continues development.
- This is an unofficial fan project. Rayman and the game assets belong to Ubisoft and their respective rights holders. Use your own legitimate copies of both games. [Ubisoft's EULA](https://www.ubisoft.com/legal/documents/eula/en-GB)
