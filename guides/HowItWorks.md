# How the mod works

The public v0.1.0 release reads sound files from the PC archives of Rayman Legends (2013) and decodes the enabled sounds into memory. When Retold requests an event with a matching rule, the plugin picks a recording for the character, surface or level and plays it through Windows audio. Otherwise Retold handles playback. Stereo recordings keep their left and right channels.

The release uses a separate mixer and follows Retold's volume settings for the effects it replaces. Position, volume, timing and loops can differ from either game. A local test build is investigating playback through Wwise itself. [Sound index and test status](../sound-library/README.md).

## Settings reference

The plugin looks for the original PC game beside Retold, in Steam libraries and in Windows installation records for Ubisoft Connect. If detection fails, set the path to the folder containing `persistentLoading_PC.ipk` and `Bundle_PC.ipk`.

```ini
[Paths]
OriginalGamePath=D:\Games\Rayman Legends
```

| Group | Default | Scope |
| --- | --- | --- |
| `Player` | On | Player actions and movement |
| `Enemies` | On | Enemy sound effects |
| `World` | On | Objects and interactions |
| `Interface` | On | Menu and results-screen effects |
| `Ambience` | Off | Selected ambient sounds |
| `Cinematics` | Off | Selected cutscene effects and voices |
| `LevelEndJingle` | Off | Selected short cues at the level exit |

### Individual sounds

An entry in `[EventOverrides]` takes precedence over the group setting. Find the event ID in the [event list](../sound-library/ModSoundList.tsv) or in `RLR_SFX_Restore.events.tsv` beside the installed `.ini`. This example leaves Retold's sprint attack sound enabled.

```ini
[EventOverrides]
168261574=0
```

Close and restart Retold after editing the configuration. To update the mod, close the game and replace the `.asi` and event list. Keep your edited `.ini`.

## Build and update the sound tables

Install Visual Studio 2022 Build Tools with the MSVC x64 compiler and Windows SDK. On Windows, run `build.bat`. The output is `build/RLR_SFX_Restore.asi`. The included mapping table is enough to build the plugin.

`tools/build_mapping.py` generates the rules and event list. It requires local archive indexes and the Retold event model listed in the script. For a lookup of the inspected sounds, see the [sound index](../sound-library/README.md).
