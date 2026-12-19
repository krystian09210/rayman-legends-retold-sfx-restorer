# Sound library

Looking for a specific sound? Start with [Rayman and Teensie moves](RaymanAndTeensieMoves.md) for attacks, footsteps and jumps, or search the tables below by name or ID. The files are tab-separated text and can be opened in a spreadsheet.

The index covers the Windows version of Rayman Legends (2013) and Steam Retold, Title Update 2. File names and IDs tell us where to look. Some matches still need to be checked by playing both games. This index contains no audio.

| Table | What it records |
| --- | --- |
| [Retold events](RetoldSoundEvents.tsv) | Wwise event IDs, names, authoring banks and playback types. An event with zero resolved branches may still play audio or perform a control action. |
| [Retold sound variations](RetoldSoundVariants.tsv) | Resolved links from events to media IDs, including character, surface and level conditions where available. A media ID may be shared by multiple events. Branch numbers refer to the order in this export. |
| [Retold filenames](RetoldSoundFiles.tsv) | Wwise media IDs and the source filenames reported by the bank metadata. |
| [Legends 2013 samples](ClassicLegendsSoundFiles.tsv) | Sound sample paths found in the two original PC IPK indexes, with their archive and stored size. A filename establishes that the sample exists. Which action uses it still requires evidence from game data or playback. |
| [Sounds the mod swaps](ModSoundList.tsv) | The replacements configured in the experimental release. Presence in this table does not mean that a replacement was verified in game. |
| [Player action lookup](RaymanAndTeensieMoves.md) | Suggested event and sample lookup for Rayman and Teensie, with a charged-punch test checklist. |
| [Playback test status](PlaybackTestStatus.tsv) | The two local pilot targets and their validation status. The pilot is separate from the public v0.1.0 download. |

To investigate a sound heard in Retold, start with its event ID from the log, find the branch for the character and surface, then look up its media IDs. Compare these with the 2013 sample paths and use an in-game comparison to confirm the action, the selected variation and any start, stop or loop behavior. Retold playback metadata alone cannot establish what the 2013 game used.

[The export script](../tools/export_sound_index.py) converts the local Retold event model and the indexed 2013 sample paths to these tables. The local intermediate files come from inspecting the two installed games and are omitted from this repository.

```powershell
python tools/export_sound_index.py work/map/events_model.pkl work/ipk2013_wavs.tsv sound-library
```
