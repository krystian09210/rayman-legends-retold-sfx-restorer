# Player action lookup

Use these action labels to find the relevant rows in [RetoldSoundEvents.tsv](RetoldSoundEvents.tsv). To resolve character and surface variations, use [RetoldSoundVariants.tsv](RetoldSoundVariants.tsv) and then [RetoldSoundFiles.tsv](RetoldSoundFiles.tsv).

The 2013 names below are search terms for [ClassicLegendsSoundFiles.tsv](ClassicLegendsSoundFiles.tsv). They are candidates for an in-game comparison. Retold can combine several events in a single move.

| Action | Retold Wwise event ID | Rayman 2013 candidates | Teensie 2013 candidates |
| --- | --- | --- | --- |
| Walk | 2090708754 | `ray_fs_*`, depending on surface | `tee_foot` |
| Run | 3844907850 | `ray_fs_*`, depending on surface | `tee_foot` |
| Jump | 1560179423 | `ray_jump_01` to `04` | `tee_jump` |
| Land | 649074850 | `ray_land_*`, depending on surface | No dedicated replacement established |
| Weak punch | 521965722 | `ray_punch_weak_01`, `02` | `tee_punch_weak_01` to `04` |
| Strong punch | 798980409 | `ray_punch_strong_01`, `02` | `tee_punch_strong_01`, `02` |
| Punch while sprinting | 168261574 | `ray_punch_run_01`, `02` | `tee_punch_tornado` for the effect, `tee_ono_punch_tornado_*` for voice |
| Begin charging | 1332808753, 3475683968 | `ray_punch_antic_01`, `02`, `ray_punch_load` | `tee_punch_antic` |
| Enter charged spin | 1347476297 | `ray_punch_roll` | No dedicated start replacement established |
| Hold charged spin | 3358150514 | `ray_punch_roll` | `tee_punch_antic_lp` |
| Stop charged spin | 774843884 | Retold control event without audio media | Retold control event without audio media |
| Release charged punch | 3980440436 | `ray_punch_mega_01`, `ray_punch_mega_down` | `tee_punch_mega` |

## Evidence from Legends (2013)

The original playable Rayman template references `ray_punch_antic_01`, `ray_punch_antic_02`, `ray_punch_load`, `ray_punch_mega_01`, `ray_punch_mega_down` and `ray_punch_roll`. The playable Teensie template references both `tee_punch_tornado` and the separate `tee_ono_punch_tornado_*` voice recordings. Template references confirm character ownership. They do not establish which recording or combination is triggered in every animation and surface condition.

## Test order

For Rayman's charged punch, compare charge onset, the held loop, early release and full release. Note any audible Retold layer, missing effect, loop seam or level difference. Then check weak and strong punches, sprint punch, jump and landing, and movement on grass and wood. Use the same audio settings for the original game and each Retold run.
