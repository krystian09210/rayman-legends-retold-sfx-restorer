# Rayman Legends Retold: Classic SFX Restorer

**Highly experimental and still in development.** Some sounds play at the wrong time or in the wrong place. Others may be missing, stutter, cut out, or loop incorrectly. Other playback glitches are possible.

I started making this out of boredom, for fun, and to see what I could get working.

A Windows mod that restores selected sound effects from **Rayman Legends (2013)** in **Rayman Legends Retold**. It reads the sounds from your own local copy of the original game. You need both games installed.

This release maps 797 Retold events to 855 original samples. It covers player actions, enemies, world objects, and some menu and results-screen effects. Optional groups cover ambience, selected cutscene effects, and the short level-end cue.

## Install

1. Install [Rayman Legends Retold Mod Loader](https://www.nexusmods.com/raymanlegendsretold/mods/1) by **ZArkadia**. Follow its instructions for the folder containing `RaymanLegendsRetold_steam.exe`.
2. Download the mod ZIP from [Releases](https://github.com/krystian09210/rayman-legends-retold-sfx-restorer/releases). Extract it into the Retold installation folder. The ZIP puts `RLR_SFX_Restore.asi`, `RLR_SFX_Restore.ini`, and the event catalog in `mods`.
3. Launch Retold through Steam. The build was tested on the Windows Steam version of Retold, Title Update 2, with Mod Loader 1.1.

To update an existing installation, close Retold and replace the `.asi` and event catalog. Keep your edited `.ini`. To uninstall this mod, remove those three `RLR_SFX_Restore` files from `mods`.

## Configure

The plugin looks for the original game beside Retold, in Steam libraries, and in Windows installation records for Ubisoft Connect. If detection fails, set the path to the folder containing `persistentLoading_PC.ipk` and `Bundle_PC.ipk`. Different disks and folder names are supported. Compatibility with other editions requires compatible Windows IPK files.

```ini
[Paths]
OriginalGamePath=D:\Games\Rayman Legends
```

Set any group in `[SoundGroups]` to `1` for the classic sounds or `0` for Retold. The defaults are listed below.

| Group | Default | Scope |
| --- | --- | --- |
| `Player` | On | Attacks, footsteps, jumps, and other player sounds |
| `Enemies` | On | Enemy sound effects |
| `World` | On | World objects and interactions, including turnips, Champibumpers, and geysers |
| `Interface` | On | Selected menu and results-screen effects |
| `Ambience` | Off | Selected ambient sounds |
| `Cinematics` | Off | Selected cutscene effects and vocal reactions |
| `LevelEndJingle` | Off | Selected short cues at the level exit |

An entry in `[EventOverrides]` takes precedence over that event’s group. Use an ID from the [event catalog](docs/SoundEvents.tsv), included beside the installed `.ini` as `RLR_SFX_Restore.events.tsv`. This example leaves the running attack event on Retold audio.

```ini
[EventOverrides]
168261574=0
```

Restart the game after editing the configuration.

## How it works

The plugin indexes the original game’s IPK archives and decodes the enabled samples into PCM in memory at startup. When Retold posts a mapped Wwise event, the plugin selects the original recording for the applicable character, surface, or level and plays it through Windows audio. Stereo recordings retain their left and right channels. Unmapped events and unavailable samples fall back to Retold audio.

The plugin uses a separate output stream and reads Retold’s volume settings for the effects it replaces. Some audio behavior can differ from Retold’s native mixer, including spatial placement. Level soundtracks and score-recap music stay on Retold’s music system. A future game update may require revised hook targets.

## Report a problem

Please open an [issue](https://github.com/krystian09210/rayman-legends-retold-sfx-restorer/issues/new/choose). Include the mod and game versions, the level and character, the action you performed, and what you expected to hear. If you have it, add the event ID and the relevant lines from `mods\modloader.log`. Remove private paths or account information before sharing logs.

## Build from source

On Windows, install Visual Studio 2022 Build Tools with the MSVC x64 compiler and Windows SDK. Run `build.bat`. The output is `build\RLR_SFX_Restore.asi`. The checked-in mapping table is sufficient for a normal build.

The [sound index](docs/sound-index/README.md) lists Retold events and media, and sample paths from the original PC game.

The mapping generator is `tools/build_mapping.py`. Regenerating the table and catalog requires the local archive indexes and Retold event model listed in that script. The published files contain the generated mapping and virtual paths, with no extracted game data.

## Credits and rights

- **ZArkadia** created the [Rayman Legends Retold Mod Loader](https://www.nexusmods.com/raymanlegendsretold/mods/1), which the plugin uses. Download the loader separately.
- **DeepSeek 4.1 Flash (1214)** in **OpenCode** produced the first working prototype. A later pass by **Nemotron 3.5 Lightning** in OpenCode introduced a regression that silenced the replacements. **GPT Sol 6.2 Medium** repaired playback and continues development.
- The Rayman names and game assets, including recordings and music, belong to Ubisoft and their respective rights holders. This is an unofficial fan project with no Ubisoft affiliation. The source and release contain no game audio, game archives, or game executables. Use your own legitimate copies and follow the terms applicable to your games. [Ubisoft’s EULA](https://www.ubisoft.com/legal/documents/eula/en-GB)

