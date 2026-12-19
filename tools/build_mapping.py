"""Build the Retold-event -> Rayman Legends (2013) audio mapping.

Two tiers:
  A. "exact": match each substituted branch to named 2013 media, preserving
     the character or material condition when the runtime supports it.
  B. "semantic": hand-curated rules for conditioned character events
     (attacks, foley, movement) where the event/media names identify the
     original 2013 counterpart.

No audio is copied: the output is event IDs, condition IDs and 2013 virtual
paths (resolved at runtime from the user's own 2013 IPK archives).
"""
import collections
import csv
import json
import os
import pickle
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WORK = os.path.join(ROOT, "work")

MODEL = pickle.load(open(os.path.join(WORK, "map", "events_model.pkl"), "rb"))
EVENTS = MODEL["events"]
MEDIA = MODEL["media"]
BY_NAME = {e["name"]: e for e in EVENTS.values()}

SWITCH = MODEL["switch_groups"]
CHAR_GROUP = next(k for k, v in SWITCH.items() if v["name"] == "SWG_Char_Type")
GMAT_GROUP = next(k for k, v in SWITCH.items() if v["name"] == "SWG_Gmat")
STATES = MODEL["state_groups"]
LEVEL_GROUP = next(k for k, v in STATES.items() if v["name"] == "STG_Level")
CHAR_IDS = {v.replace("SW_Char_Type_", ""): k for k, v in SWITCH[CHAR_GROUP]["values"].items()}
GMAT_IDS = {v.replace("Sw_Gmat_", ""): k for k, v in SWITCH[GMAT_GROUP]["values"].items()}

# ---------------------------------------------------------------------------
# 2013 index
# ---------------------------------------------------------------------------
ROWS = []
for line in open(os.path.join(WORK, "ckd_index.tsv"), encoding="utf-8"):
    src, fn, key, size = line.rstrip("\n").split("\t")
    ROWS.append({"src": src, "fn": fn, "key": key, "size": int(size),
                 "base": key.split("/")[-1].lower()})

BY_BASE = collections.defaultdict(list)
for r in ROWS:
    BY_BASE[r["base"]].append(r)

# Archive index: virtual key -> (data offset, stored size).
PERSIST = pickle.load(open(os.path.join(WORK, "legends_persist_index.pkl"), "rb"))
BUNDLE = pickle.load(open(os.path.join(WORK, "legends_ipk_index.pkl"), "rb"))
ARCH = {"P": {}, "B": {}}
for name, dirname, off, size, *rest in PERSIST:
    if "/sound/" in dirname and name.endswith(".wav.ckd"):
        ARCH["P"][dirname.split("/sound/", 1)[1] + name[:-8]] = (off, size)
for dirname, name, off, size, *rest in BUNDLE:
    if "/sound/" in dirname and name.endswith(".wav.ckd"):
        ARCH["B"][dirname.split("/sound/", 1)[1] + name[:-8]] = (off, size)


def gameplay_scope(key):
    return key.startswith(("200_characters/", "500_gpe/", "600_sfx/", "900_temp/explodingfly/"))


def ui_scope(key):
    return key.startswith(("400_ui/410_menu/", "400_ui/420_hud/", "400_ui/460_jingle/")) or (
        key.startswith("400_ui/470_scorerecap/sfx_")
    )


def allowed_source(key):
    return gameplay_scope(key) or ui_scope(key) or key.startswith(("100_ambiances/", "400_ui/430_drc/"))


# ---------------------------------------------------------------------------
# Event-level scope filter
# ---------------------------------------------------------------------------
EXCLUDE_PREFIXES = (
    "Amb_", "Mus_", "Music_", "MUS_", "UI_", "Play_ui", "Cine_", "CIN", "Cin_",
    "IGS", "FLYCAM", "OMX", "STG_", "TODO", "Master", "Switch", "Stop", "Seq",
    "LifeE", "FLM", "LE_", "Old", "LividDead", "TNT", "CUT", "Play_AI", "Play_VO",
    "Vo_", "Play_sfx_adversarial", "Play_Noire",
)
EXCLUDE_RE = re.compile(r"^(L1\d)", re.I)
# Cutscene intro/outro voice lines and real cinematic cues. Deliberately does
# NOT match Char_Mc_Sfx_IntroLevel_Whoosh_Play (a gameplay level-start cue).
EXCLUDE_RE_CINE = re.compile(r"(?:_Vo|_Laugh)_(?:Intro|Outro)_", re.I)
EXCLUDE_SUBSTR = ("_ui_", "_UI_", "_menu", "_Menu", "_cine", "_Cine", "_HUD_", "Hud", "_Jingle")


def event_allowed(name):
    if name.startswith(EXCLUDE_PREFIXES) or EXCLUDE_RE.match(name):
        return False
    if EXCLUDE_RE_CINE.search(name):
        return False
    if any(x in name for x in EXCLUDE_SUBSTR):
        return False
    return True


def bn(mid):
    return MEDIA[mid]["short"].replace("\\", "/").split("/")[-1].replace(".wav", "").lower()


# ---------------------------------------------------------------------------
# Tier A: exact basename matches
# ---------------------------------------------------------------------------
exact_rules = {}
exact_events = []
excluded_names = []
for e in sorted(EVENTS.values(), key=lambda x: x["name"]):
    name = e["name"]
    # All leaves must be unconditional.
    if any(l["conds"] for l in e["leaves"]):
        continue
    media = list(dict.fromkeys(mid for l in e["leaves"] for mid in l["media"]))
    if not media:
        continue
    chosen = []
    for mid in media:
        name_in_bank = MEDIA[mid]["short"].replace("\\", "/").lower().removesuffix(".wav")
        candidates = [r for r in BY_BASE[bn(mid)] if gameplay_scope(r["key"])]
        if len(candidates) > 1:
            candidates = [r for r in candidates if r["key"] == name_in_bank]
        if len(candidates) != 1:
            break
        chosen.append(candidates[0])
    else:
        uniq = list({r["key"]: r for r in chosen}.values())
        # A Play event that contains a one-shot attack and a sustained layer
        # cannot be represented by our random-variant mixer.
        loops = {any(part in r["base"] for part in ("_lp", "loop", "helico")) for r in uniq}
        if e["type"] == "Infinite" and len(loops) > 1:
            continue
        if not event_allowed(name):
            excluded_names.append(name)
            continue
        exact_rules[e["id"]] = {
            "event": name, "print": "exact", "rules": [
                {"char": None, "gmat": None, "keys": [r["key"] for r in uniq]}
            ],
        }
        exact_events.append(name)


# ---------------------------------------------------------------------------
# Tier B: curated semantic rules
# ---------------------------------------------------------------------------
semantic = {}   # event id -> {event, print, rules: [{char, gmat, keys}]}


def lookup_key(name, prefer_char=None):
    """Resolve a 2013 basename to one in-scope full virtual key."""
    cands = [r for r in BY_BASE.get(name.lower(), []) if allowed_source(r["key"])]
    if not cands:
        raise KeyError("target key not found in gameplay scope: " + name)
    if len(cands) > 1 and prefer_char:
        pref = [r for r in cands if prefer_char in r["key"]]
        if pref:
            cands = pref
    return cands[0]["key"]


def keys_for(names, prefer_char=None):
    out = []
    for n in names:
        k = lookup_key(n, prefer_char)
        if k not in out:
            out.append(k)
    return out


def add_rule(event_name, char, gmat, key_names, print_name, basis, overlay=None):
    if event_name not in BY_NAME:
        raise KeyError("unknown Retold event: " + event_name)
    e = BY_NAME[event_name]
    if char == "*":
        char = None
    # Verify the rule makes sense against the model: event must exist and,
    # for conditioned rules, the character/gmat condition must be referenced.
    if char is not None and char not in CHAR_IDS:
        raise KeyError("unknown Char_Type: " + char)
    if gmat is not None and gmat != "*" and gmat not in GMAT_IDS:
        raise KeyError("unknown Gmat: " + gmat)
    # A gmat rule with char="*" is an event-wide material rule (0, gmat);
    # gmat="*" (or None) is the wildcard/fallback for that character.
    if char is None and gmat is None:
        rule_char, rule_gmat = None, None
    elif char is None:
        rule_char, rule_gmat = None, GMAT_IDS[gmat]
    elif gmat == "*" or gmat is None:
        rule_char, rule_gmat = CHAR_IDS[char], None
    else:
        rule_char, rule_gmat = CHAR_IDS[char], GMAT_IDS[gmat]
    if not key_names:
        raise ValueError("empty target list for " + event_name)
    prefer = {"Ray": "220_rayman", "Globox": "230_globox", "TeensieGM": "240_teensy",
              "Barb": "250_barbara"}.get(char)
    keys = keys_for(key_names, prefer)
    ent = semantic.setdefault(e["id"], {
        "event": event_name, "print": print_name, "basis": basis, "rules": []
    })
    entry = {
        "char": rule_char,
        "gmat": rule_gmat,
        "keys": keys,
        "basis": basis,
        "overlay": overlay,
    }
    # Later curated rule for the same (char, gmat) overrides an earlier one.
    for i, old in enumerate(ent["rules"]):
        if old["char"] == rule_char and old["gmat"] == rule_gmat:
            ent["rules"][i] = entry
            break
    else:
        ent["rules"].append(entry)


# --- Attacks ---------------------------------------------------------------
# Names follow the 2013 event/animation naming. Target sets are the complete
# 2013 variant sets for the same character + attack; no cross-character reuse
# except where Retold itself stores the shared recording.
ATTACK = {
    "Char_Mc_Atk_Punch_Weak_Play": {
        "Ray": ["ray_punch_weak_01", "ray_punch_weak_02"],
        "Barb": ["sfx_bar_atck_weak_01", "sfx_bar_atck_weak_02"],
        "Globox": ["glo_punch_weak_01", "glo_punch_weak_02", "glo_punch_weak_03"],
        "TeensieGM": ["tee_punch_weak_01", "tee_punch_weak_02", "tee_punch_weak_03", "tee_punch_weak_04"],
    },
    "Char_Mc_Atk_Punch_Strong_Play": {
        "Ray": ["ray_punch_strong_01", "ray_punch_strong_02"],
        "Barb": ["sfx_bar_atck_strong_02", "sfx_bar_atck_strong_03"],
        "Globox": ["glo_punch_strong_01", "glo_punch_strong_02", "glo_punch_strong_03"],
        "TeensieGM": ["tee_punch_strong_01", "tee_punch_strong_02"],
    },
    "Char_Mc_Atk_KickStrong_Play": {
        "Ray": ["ray_kick_01", "ray_kick_02", "ray_kick_03"],
        "Barb": ["ray_kick_01", "ray_kick_02"],
        "Globox": ["glo_kick_01", "glo_kick_02"],
        "TeensieGM": ["tee_punch_strong_01", "tee_punch_strong_02"],
    },
    "Char_Mc_Atk_Kick_Crouch_Play": {
        "Ray": ["ray_kick_01", "ray_kick_02", "ray_kick_03"],
        "Barb": ["ray_kick_01", "ray_kick_02"],
        "Globox": ["glo_kick_01", "glo_kick_02"],
        "TeensieGM": ["tee_punch_strong_01", "tee_punch_strong_02"],
    },
    "Char_Mc_Atk_Mc_Kick_Play": {
        "Ray": ["ray_kick_01", "ray_kick_02", "ray_kick_03"],
        "Barb": ["ray_kick_01", "ray_kick_02"],
        "Globox": ["glo_kick_01", "glo_kick_02"],
        "TeensieGM": ["tee_punch_weak_01", "tee_punch_weak_02", "tee_punch_weak_03", "tee_punch_weak_04"],
    },
    # Charged attack startup (magic/charge). The 2013 counterparts are the
    # "antic"/load sets per character.
    "Char_Mc_Atk_PunchCharged_Start_Magic_Play": {
        "Barb": ["sfx_bar_atck_antic_02", "sfx_bar_atck_antic_03", "sfx_bar_atck_antic_antic"],
        "Globox": ["glo_punch_antic_load", "glo_punch_antic_10", "glo_punch_antic_11", "glo_punch_antic_12"],
        "Ray": ["ray_punch_antic_01", "ray_punch_antic_02", "ray_punch_load"],
        "TeensieGM": ["tee_punch_antic"],
    },
    "Char_Mc_Atk_Ray_PunchCharged_Start_Play": {
        "Barb": ["sfx_bar_atck_antic_02", "sfx_bar_atck_antic_03", "sfx_bar_atck_antic_antic"],
        "Globox": ["glo_punch_antic_start"],
        "Ray": ["ray_punch_antic_01", "ray_punch_antic_02", "ray_punch_load"],
        "TeensieGM": ["tee_punch_antic"],
    },
    "Char_Mc_Atk_Glo_PunchCharged_Start_Play": {
        None: ["glo_punch_antic_start"],
    },
    "Char_Mc_Atk_PunchCharged_Spin_Start_Play": {
        "Globox": ["ray_punch_roll"],
        "Ray": ["ray_punch_roll"],
    },
    "Char_Mc_Atk_PunchCharged_Spin_Play": {
        "Barb": ["sfx_bar_atck_spin"],
        "Globox": ["ray_punch_roll"],
        "Ray": ["ray_punch_roll"],
        "TeensieGM": ["tee_punch_antic_lp"],
    },
    "Char_Mc_Atk_PunchCharged_Throw_Play": {
        "Barb": ["sfx_bar_atck_mega_01"],
        "Globox": ["glo_punch_mega"],
        "Ray": ["ray_punch_mega_01", "ray_punch_mega_down"],
        "TeensieGM": ["tee_punch_mega"],
    },
    # Original character templates distinguish the land tornado and underwater spin.
    "Char_Mc_Atk_Ray_Punch_RunSpin_Play": {
        "Ray": ["ray_punch_run_01", "ray_punch_run_02"],
        "Barb": ["sfx_bar_atck_spin"],
        "TeensieGM": ["tee_ono_punch_tornado_01", "tee_ono_punch_tornado_02", "tee_ono_punch_tornado_03"],
    },
    # Unconditioned events whose leaves already are character "mini dash".
    "Char_Mc_Atk_Ray_MiniDash_Play": {None: ["ray_minidash_01", "ray_minidash_02", "ray_minidash_03", "ray_minidash_04"]},
    "Char_Mc_Atk_Glo_MiniDash_Play": {None: ["ray_minidash_01", "ray_minidash_02", "ray_minidash_03", "ray_minidash_04"]},
    "Char_Mc_Atk_Barb_MiniDash_Play": {None: ["ray_minidash_01", "ray_minidash_02", "ray_minidash_03", "ray_minidash_04"]},
    "Char_Mc_Barb_Atk_PunchHead_Play": {None: ["sfx_bar_atck_head"]},
    "Char_Mc_Atk_Teen_MiniDash_Play": {None: ["ray_minidash_01", "ray_minidash_02", "ray_minidash_03", "ray_minidash_04"]},
}
for ev, by_char in ATTACK.items():
    for char, keys in by_char.items():
        add_rule(ev, char, None, keys, "semantic", "attack: 2013 character attack set")

# --- World objects with renamed Retold media ---------------------------------
for ev in ("Gpe_Bumper_Champi_LandOfTheDead_Play", "Gpe_Bumper_Champi_Melhassani_Play",
           "Gpe_Bumper_Champi_Platform_Play"):
    add_rule(ev, None, None, ["gpe_champbump_bump_01"], "semantic", "2013 Champibumper actor templates")
add_rule("Gpe_FlowerBumper_Play", None, None, ["gpe_flowerbumper_bump_01"],
         "semantic", "2013 flower bumper actor templates")
add_rule("Gpe_Turnip_PullOut_Play", None, None, ["gpe_turnip_pull_out_01"],
         "semantic", "2013 turnip pull-out")
for ev in ("Gpe_Turnip_Landing_Play", "Gpe_TurnipHearth_Landing_Play"):
    add_rule(ev, None, None, ["gpe_turnip_dropped_01", "gpe_turnip_dropped_02",
                             "gpe_turnip_dropped_03", "gpe_turnip_dropped_04"],
             "semantic", "2013 turnip landing")
for ev in ("Play_gpe_enemy_turnipheart_set_turnip_squashed_desc_mrk_squashed",
           "Play_gpe_turnip_set_turnip_squashed_mrk_squashed"):
    add_rule(ev, None, None, ["gpe_turnip_squashed_01", "gpe_turnip_squashed_02"],
             "semantic", "2013 turnip squash")

# Original world props use fewer variants than the Retold banks.
add_rule("GPE_MazeBumper_Big_Play", None, None,
         ["gpe_mazebumper_bounce_big_01", "gpe_mazebumper_bounce_big_02"],
         "semantic", "2013 large maze bumper")
add_rule("GPE_MazeBumper_Small_Play", None, None, ["gpe_mazebumper_bounce_small_02"],
         "semantic", "2013 small maze bumper")

# --- Menu, score effects and explicit end-of-level cue ------------------------
for ev, key in {
    "UI_Button_Back_Play": "ui_menu_back",
    "UI_Button_Cancel_Play": "ui_menu_back",
    "UI_Button_Cancel_FairyBlessing_Play": "ui_menu_back",
    "UI_Button_Hover_Play": "ui_menu_move",
    "UI_Button_Select_Play": "ui_menu_validate",
    "UI_Button_Select_FairyBlessing_Validation_Play": "ui_menu_validate",
    "UI_CostumeSwap_Play": "sfx_changecostume",
    "UI_LumsBoard_Appear_Bronze_Play": "sfx_scorerecap_med_bronze_appear_fast",
    "UI_LumsBoard_Appear_Silver_Play": "sfx_scorerecap_med_silver_appear_fast",
    "UI_LumsBoard_Appear_Gold_Play": "sfx_scorerecap_med_gold_appear_fast",
    "UI_LumsBoard_Gauge_Disappear_Play": "sfx_scorerecap_reward_disappear_fast",
}.items():
    add_rule(ev, None, None, [key], "semantic", "2013 interface effect")

add_rule("SFX_Rewards_EndingLevel_Crowd_Play", None, None, ["jng_mapending_cheers"],
         "semantic", "2013 end-of-level cue from the original archive")

# In the 2013 enemy templates Francky and the Oger use the same tickle takes.
FRANCKY_TICKLE_LOOPS = set()
for actor in ("Francky", "FranckyToad"):
    for stage, takes in (("Light", 4), ("Medium", 2)):
        ev = f"Char_NPC_{actor}_Ono_VO_Laugh_{stage}_Play"
        variants = [f"vox_franky_laugh_{stage.lower()}_{i:02d}" for i in range(1, takes + 1)]
        add_rule(ev, None, None, variants, "semantic", "2013 enemy tickle voice")
        FRANCKY_TICKLE_LOOPS.add(ev)
add_rule("Char_NPC_Francky_Ono_VO_Laugh_Strong_Play", None, None, ["vox_franky_laugh_strong_lp"],
         "semantic", "2013 enemy sustained tickle loop")

# The Retold bank posts a sustained slide loop and a separate one-shot pop.
add_rule("Gpe_GeyserWater_Slide_Lp_Play", None, None,
         ["gpe_jun_geyser_slide_01_lp", "gpe_jun_geyser_slide_02_lp"],
         "semantic", "two simultaneous Play actions in Retold BNK_Bootstrap",
         overlay="500_gpe/510_common/gpe_jun_geyser_pop")

# --- Helicopter ------------------------------------------------------------
add_rule("Char_Mc_Sfx_Helico_Play", "Ray", None, ["ray_helico_lp"], "semantic", "helicopter loop")
add_rule("Char_Mc_Sfx_Helico_Play", "Barb", None,
         ["fol_bar_helico_flap_01", "fol_bar_helico_flap_02"], "semantic", "helicopter loop")
add_rule("Char_Mc_Sfx_Helico_Play", "Globox", None, ["glo_helico_lp"], "semantic", "helicopter loop")
add_rule("Char_Mc_Sfx_Helico_Play", "TeensieGM", None, ["tee_helico_lp"], "semantic", "helicopter loop")

# --- Utility / water -------------------------------------------------------
add_rule("Char_Mc_Fol_Barb_Arm_Up_Play", None, None, ["fol_bar_crouch_up_01"], "semantic", "arm raise/crouch")
for ev in ["Char_Mc_Fol_Barb_UAF_Foley_Water_Dive_In_Play",
           "Char_Mc_Fol_Glo_UAF_Water_Dive_In_Play",
           "Char_Mc_Fol_Ray_UAF_Water_Dive_In_Play",
           "Char_Mc_Fol_Teen_UAF_Water_Dive_In_Play"]:
    add_rule(ev, None, None, ["dive_01", "dive_02"], "semantic", "water dive in")

# --- Foley: Run / Walk -----------------------------------------------------
# 2013 has per-character default footstep sets; only Ray additionally has
# material-specific sets (wood, metal, vegetables), and its fallback is
# ray_fs_default. We deliberately do NOT map other characters onto 2013 shared
# material footsteps (fs_bamboo etc.): the 2013 event graph is not available
# and assigning those to Globox/Barbara/Teensie would be a guess.
CHAR_STEP = {
    "Ray": ["ray_fs_default_01", "ray_fs_default_02", "ray_fs_default_03", "ray_fs_default_04"],
    "Globox": ["glo_fs_default_01", "glo_fs_default_02", "glo_fs_default_03", "glo_fs_default_04"],
    "Barb": ["fol_bar_mat_fs_01", "fol_bar_mat_fs_02", "fol_bar_mat_fs_03"],
    "TeensieGM": ["tee_foot"],
    "RayDuck": ["sfx_duck_walk_01", "sfx_duck_walk_02"],
    "GloDuck": ["sfx_duck_walk_01", "sfx_duck_walk_02"],
    "BarDuck": ["sfx_duck_walk_01", "sfx_duck_walk_02"],
    "TeenDuck": ["sfx_duck_walk_01", "sfx_duck_walk_02"],
}
RAY_STEP = {
    "Wood": ["ray_fs_wood_01", "ray_fs_wood_02", "ray_fs_wood_03"],
    "Metal": ["ray_fs_metal_01", "ray_fs_metal_02", "ray_fs_metal_03"],
    "Vegetables": ["ray_fs_vegetables_01", "ray_fs_vegetables_02", "ray_fs_vegetables_03",
                   "ray_fs_vegetables_04", "ray_fs_vegetables_05"],
}
for ev in ["Char_Mc_Fol_Ft_Run_Play", "Char_Mc_Fol_Ft_Walk_Play"]:
    for char, keys in CHAR_STEP.items():
        add_rule(ev, char, "*", keys, "semantic", "character default footsteps")
    for mat, keys in RAY_STEP.items():
        add_rule(ev, "Ray", mat, keys, "semantic", "Ray material footsteps")

# --- Foley: Land / BodyFall ------------------------------------------------
# Same conservative rule: character default landing plus Ray's three named
# material sets. No shared fs/land material guesses for other characters.
CHAR_LAND = {
    "Ray": ["ray_land_grass_01", "ray_land_grass_02"],
    "Barb": ["fol_bar_mat_land_01", "fol_bar_mat_land_02", "sfx_bar_land_01", "sfx_bar_land_02"],
    "Globox": ["ray_land_grass_01", "ray_land_grass_02"],
    "RayDuck": ["sfx_duck_land_01", "sfx_duck_land_02", "sfx_duck_land_03"],
    "GloDuck": ["sfx_duck_land_01", "sfx_duck_land_02", "sfx_duck_land_03"],
    "BarDuck": ["sfx_duck_land_01", "sfx_duck_land_02", "sfx_duck_land_03"],
    "TeenDuck": ["sfx_duck_land_01", "sfx_duck_land_02", "sfx_duck_land_03"],
}
RAY_LAND = {
    "Wood": ["ray_land_wood_01", "ray_land_wood_02", "ray_land_wood_03"],
    "Metal": ["ray_land_metal"],
    "Grass": ["ray_land_grass_01", "ray_land_grass_02"],
}
# 2013 has no distinct per-character BodyFall recordings (searched the 2013
# index), so BodyFall is deliberately left untouched rather than guessed.
for char, keys in CHAR_LAND.items():
    add_rule("Char_Mc_Fol_Ft_Land_Play", char, "*", keys, "semantic", "character default landing")
for mat, keys in RAY_LAND.items():
    add_rule("Char_Mc_Fol_Ft_Land_Play", "Ray", mat, keys, "semantic", "Ray material landing")

# --- Foley: Jump -----------------------------------------------------------
CHAR_JUMP = {
    "Ray": ["ray_jump_01", "ray_jump_02", "ray_jump_03", "ray_jump_04"],
    "Globox": ["glo_jump"],
    "Barb": ["sfx_bar_jump_01", "sfx_bar_jump_02", "sfx_bar_jump_03"],
    "TeensieGM": ["tee_jump"],
}
for char, keys in CHAR_JUMP.items():
    add_rule("Char_Mc_Fol_Ft_Jump_Play", char, "*", keys, "semantic", "character jump")

# --- Foley: Scuff ----------------------------------------------------------
add_rule("Char_Mc_Fol_Ft_Scuff_Play", "Ray", "Wood", ["ray_scuff_wood"], "semantic", "Ray scuff")
add_rule("Char_Mc_Fol_Ft_Scuff_Play", "Ray", "*", ["ray_scuff02"], "semantic", "Ray scuff")
add_rule("Char_Mc_Fol_Ft_Scuff_Play", "Barb", "*", ["fol_bar_mat_scuff", "fol_bar_scuff_run"], "semantic", "Barbara scuff")

# ---------------------------------------------------------------------------
# Merge + validation
# ---------------------------------------------------------------------------
def resolve_rule(ent, char_id, gmat_id):
    """Mirror runtime lookup order: specific -> char -> gmat -> wildcard."""
    rules = ent["rules"]
    for want_char, want_gmat in ((char_id, gmat_id), (char_id, 0), (0, gmat_id), (0, 0)):
        for r in rules:
            if (r["char"] or 0) == want_char and (r["gmat"] or 0) == want_gmat:
                return r
    return None


all_entries = {}
for eid, ent in exact_rules.items():
    all_entries[eid] = ent
for eid, ent in semantic.items():
    if eid in all_entries:
        raise SystemExit("Tier A/B collision: %s (%d)" % (ent["event"], eid))
    all_entries[eid] = ent

def compact_name(name):
    return re.sub(r"[^a-z0-9]", "", name.lower())


by_compact = collections.defaultdict(list)
for row in ROWS:
    by_compact[compact_name(row["base"])].append(row)


def expanded_match(mid):
    relative = MEDIA[mid]["short"].replace("\\", "/").lower().removesuffix(".wav")
    base = relative.rsplit("/", 1)[-1]
    matches = [r for r in BY_BASE[base] if allowed_source(r["key"])]
    if not matches:
        # Some Retold media kept a legacy marker or changed only separators.
        stripped = base.removesuffix("_old")
        matches = [r for r in by_compact[compact_name(stripped)] if allowed_source(r["key"])]
    if len(matches) > 1:
        matches = [r for r in matches if r["key"] == relative]
    return matches[0] if len(matches) == 1 else None


# A switch branch can be overridden only if every clip in it is identified
# and fits the random-variant mixer. Branches without a match stay in Wwise.
for eid, event in EVENTS.items():
    if eid in all_entries:
        continue
    name = event["name"].lower()
    if name.startswith(("mus_", "music_", "old_", "todo", "master", "stop", "switch", "stg_")):
        continue
    leaves = event["leaves"]
    if not leaves or (len(leaves) > 1 and any(not leaf["conds"] for leaf in leaves)):
        continue  # a direct layer can play alongside switch branches
    rules = []
    for leaf in leaves:
        conds = dict(leaf["conds"])
        if any(group not in (CHAR_GROUP, GMAT_GROUP, LEVEL_GROUP) or not value for group, value in leaf["conds"]):
            continue
        if not leaf["media"]:
            continue
        matched = [expanded_match(mid) for mid in leaf["media"]]
        if any(row is None for row in matched):
            continue
        paths = list(dict.fromkeys(row["key"] for row in matched))
        if any(re.search(r"(?:^|/|_)(?:mus_|music_)", path) for path in paths):
            continue
        # A family of numbered recordings is a plausible variant set;
        # unrelated names can be a sequence or simultaneous layers.
        families = {re.sub(r"_?\d+(?:_old)?$", "", path) for path in paths}
        if len(families) > 1:
            continue
        rules.append({"char": conds.get(CHAR_GROUP), "gmat": conds.get(GMAT_GROUP),
                      "level": conds.get(LEVEL_GROUP), "keys": paths,
                      "basis": "matched 2013 media and supported switch or state branch"})
    if rules:
        all_entries[eid] = {"event": event["name"], "print": "exact", "rules": rules}


# Validate every target key against the 2013 index and archive index.
errors = []
used_keys = set()
for eid, ent in all_entries.items():
    e = EVENTS.get(eid)
    if e is None or e["name"] != ent["event"]:
        errors.append("bad event id %d for %s" % (eid, ent["event"]))
    for r in ent["rules"]:
        if not r["keys"]:
            errors.append("empty keys for " + ent["event"])
        overlay = r.get("overlay")
        for k in r["keys"] + ([overlay] if overlay else []):
            row = next((x for x in ROWS if x["key"] == k), None)
            if row is None:
                errors.append("key not in ckd index: " + k)
                continue
            if not allowed_source(k):
                errors.append("target out of scope: " + k)
            if k not in ARCH[row["src"]]:
                errors.append("key not in IPK index: " + k)
            used_keys.add(k)

if errors:
    print("VALIDATION ERRORS:")
    for x in errors[:50]:
        print("  ", x)
    raise SystemExit(1)

# Check that semantic rules cover only existing condition values and screenshot
# the actual coverage.
key_meta = {}
for k in sorted(used_keys):
    row = next(x for x in ROWS if x["key"] == k)
    off, size = ARCH[row["src"]][k]
    if size != row["size"]:
        raise SystemExit("size mismatch for %s: index=%d archive=%d" % (k, row["size"], size))
    key_meta[k] = {"key": k, "src": row["src"], "base": row["base"], "offset": off,
                   "size": size, "fn": row["fn"]}

# Write mapping.tsv
os.makedirs(os.path.join(ROOT, "sound-library"), exist_ok=True)
with open(os.path.join(ROOT, "work", "mapping.tsv"), "w", encoding="utf-8", newline="\n") as f:
    f.write("event_id\tevent\tbasis\tchar\tgmat\ttarget_keys\n")
    for eid, ent in sorted(all_entries.items(), key=lambda kv: kv[1]["event"]):
        for r in ent["rules"]:
            char = next((n for n, i in CHAR_IDS.items() if i == r["char"]), "") if r["char"] else "*"
            gmat = next((n for n, i in GMAT_IDS.items() if i == r["gmat"]), "") if r["gmat"] else "*"
            tg = ", ".join(k.split("/")[-1] for k in r["keys"])
            f.write("%d\t%s\t%s\t%s\t%s\t%s\n" % (eid, ent["event"], ent["print"], char, gmat, tg))

json.dump({"entries": all_entries, "keys": key_meta},
          open(os.path.join(ROOT, "work", "mapping.json"), "w", encoding="utf-8"),
          indent=1, sort_keys=True)

# ---------------------------------------------------------------------------
# Loop behaviour, stop-event targets and compact C++ tables
# ---------------------------------------------------------------------------
KEY_LIST = sorted(used_keys)
KEY_ID = {k: i for i, k in enumerate(KEY_LIST)}
ARCHIVE_BASE = {"P": 255466, "B": 3705816}


def key_loop_flag(k):
    base = k.split("/")[-1].lower()
    return ("_lp" in base) or ("helico" in base) or ("loop" in base)


# Loop policies (resolved per rule at runtime):
#   0 = never loop, 1 = loop when the selected 2013 key is loopable and the
#   Retold event is Infinite, 2 = always loop while the event is active.
# Only Retold "Infinite" events may sustain; one-shot Retold events never loop.
# PunchCharged_Spin_Play sustains while held. The Teensie uses its original
# charge voice loop; some of the other characters have no dedicated loop.
FORCE_LOOP_EVENTS = {"Char_Mc_Atk_PunchCharged_Spin_Play"} | FRANCKY_TICKLE_LOOPS


def loop_mode_for(eid, keys):
    e = EVENTS[eid]
    if e["type"] != "Infinite":
        return 0
    name = e["name"]
    if name in FORCE_LOOP_EVENTS:
        return 2
    if any(key_loop_flag(k) for k in keys):
        return 1
    # Loop-named Wwise events (e.g. "..._Laugh_lp_Play") mapped to non-_lp
    # 2013 recordings still have to sustain while the event is active.
    if "_lp_" in name.lower() or name.lower().endswith("_lp_play"):
        return 2
    return 1


# Stop events (zero-media "..._Stop" events) are Wwise Stop actions on the
# matching "..._Play" event. Our synthetic voices must honour them.
EVENT_NAMES = {e["name"]: e for e in EVENTS.values()}
stop_pairs = []
stop_all_events = []
for e in sorted(EVENTS.values(), key=lambda x: x["name"]):
    if not (e["name"].endswith("_Stop") or "Stop_All" in e["name"] or "StopAll" in e["name"]):
        continue
    has_media = any(l.get("media") for l in (e.get("leaves") or []))
    if has_media:
        continue
    if e["name"].endswith("_Stop"):
        base = e["name"][:-5]
        target = None
        for suf in ("_Play", "_Lp_Play", "_Start_Play", "_Play_Lp"):
            if base + suf in EVENT_NAMES:
                target = EVENT_NAMES[base + suf]
                break
        if target is not None:
            stop_pairs.append((e["id"], target["id"]))
    if "Stop_All" in e["name"] or "StopAll" in e["name"]:
        stop_all_events.append(e["id"])

def sound_group(name, keys):
    name = name.lower()
    if name.startswith("amb_2kl10_life_applause") and all("jng_musicalmap_ending" in key for key in keys):
        return "LevelEndJingle"
    if all(key.startswith("100_ambiances/") for key in keys):
        return "Ambience"
    if (name.startswith(("cine", "play_sfx_cine", "play_vo_", "vo_")) or
        "_cine_" in name or "_cines_" in name or EXCLUDE_RE_CINE.search(name)):
        return "Cinematics"
    if name.startswith("amb_") and all(key.startswith("600_sfx/") and key_loop_flag(key) for key in keys):
        return "Ambience"
    if name == "sfx_rewards_endinglevel_crowd_play":
        return "LevelEndJingle"
    if name.startswith(("ui_", "play_ui_")) or all(ui_scope(key) for key in keys):
        return "Interface"
    if name.startswith(("char_mc_", "play_mc_", "play_char_mc_")):
        return "Player"
    if name.startswith(("char_npc_", "play_npc_", "play_gpe_1_generic_set_enemy_")) and not any(
        tag in name for tag in ("leaf_turnip", "leafscrew", "murfy", "murphy", "friendly")
    ):
        return "Enemies"
    return "World"


rule_rows = []
rule_keys = []
for eid, ent in sorted(all_entries.items()):
    tier = 0 if ent["print"] == "exact" else 1
    for r in ent["rules"]:
        start = len(rule_keys)
        for k in r["keys"]:
            rule_keys.append(KEY_ID[k])
        lm = loop_mode_for(eid, r["keys"])
        overlay = KEY_ID[r["overlay"]] if r.get("overlay") else 65535
        rule_rows.append((eid, r["char"] or 0, r["gmat"] or 0, start, len(r["keys"]),
                          tier, lm, sound_group(ent["event"], r["keys"]), r.get("level") or 0, overlay))
        assert len(r["keys"]) <= 255
assert len(KEY_LIST) < 65536 and len(rule_keys) < 65536
assert len(stop_pairs) < 65536 and len(stop_all_events) < 65536

os.makedirs(os.path.join(ROOT, "source"), exist_ok=True)
tbl_path = os.path.join(ROOT, "source", "mapping_tables.h")
with open(tbl_path, "w", encoding="utf-8", newline="\n") as f:
    f.write("// Generated by tools/build_mapping.py - do not edit by hand.\n")
    f.write("// Contains event/switch IDs and virtual IPK paths. Audio is read from the local game.\n")
    f.write("#pragma once\n#include <cstdint>\n\n")
    f.write("namespace rlrsfx {\n\n")
    f.write("struct KeyDef {\n    const char* path;  // sound path without the .wav.ckd suffix\n")
    f.write("    uint8_t pack;      // preferred IPK when the path exists in both archives\n")
    f.write("    uint8_t flags;     // bit 0 = loopable 2013 recording (_lp / helico / loop)\n};\n\n")
    f.write("enum class SoundGroup : uint8_t { Player, Enemies, World, Interface, LevelEndJingle, Ambience, Cinematics };\n\n")
    f.write("struct RuleDef {\n    uint32_t eventId;\n    uint32_t charId;   // 0 = any\n    uint32_t gmatId;   // 0 = any\n")
    f.write("    uint16_t keyStart; // index into kRuleKeys\n    uint8_t keyCount;\n    uint8_t tier;      // 0 = exact basename match, 1 = semantic\n")
    f.write("    uint8_t loopMode;  // 0 = never, 1 = loop if Infinites key is loopable, 2 = always loop\n")
    f.write("    SoundGroup group;\n    uint16_t overlayKey;  // 65535 = no parallel one-shot\n")
    f.write("    uint32_t levelId;    // 0 = any\n};\n\n")
    f.write("struct StopPair {\n    uint32_t stopEventId;   // PostEvent of this zero-media Stop event\n    uint32_t targetEventId; // stops synthetic voices started by target event\n};\n\n")
    f.write("static constexpr uint32_t kLevelGroup = %du;\n" % LEVEL_GROUP)
    f.write("static constexpr uint32_t kCharGroup = 3994048816u;\n")
    f.write("static constexpr uint32_t kGmatGroup = 2969232766u;\n\n")
    f.write("static const KeyDef kKeys[%d] = {\n" % len(KEY_LIST))
    for k in KEY_LIST:
        meta = key_meta[k]
        flags = 1 if key_loop_flag(k) else 0
        f.write("    {%s, %dU, %dU},\n" % (json.dumps(k), 0 if meta["src"] == "P" else 1, flags))
    f.write("};\n\n")
    f.write("static const RuleDef kRules[%d] = {\n" % len(rule_rows))
    for row in rule_rows:
        f.write("    {%dU, %dU, %dU, %dU, %dU, %dU, %dU, SoundGroup::%s, %dU, %dU},\n" %
                (*row[:8], row[9], row[8]))
    f.write("};\n\n")
    level_events = sorted({row[0] for row in rule_rows if row[8]})
    f.write("static constexpr uint32_t kLevelAwareEvents[] = {%s};\n\n" %
            ", ".join("%dU" % eid for eid in level_events))
    f.write("static const uint16_t kRuleKeys[%d] = {\n" % len(rule_keys))
    for i in range(0, len(rule_keys), 16):
        f.write("    " + ", ".join("%dU" % x for x in rule_keys[i:i + 16]) + ",\n")
    f.write("};\n\n")
    f.write("static const StopPair kStopPairs[%d] = {\n" % max(1, len(stop_pairs)))
    if stop_pairs:
        for sid, tid in stop_pairs:
            f.write("    {%dU, %dU},\n" % (sid, tid))
    else:
        f.write("    {0U, 0U},\n")
    f.write("};\n\n")
    f.write("static const uint32_t kStopAllEvents[%d] = {\n" % max(1, len(stop_all_events)))
    if stop_all_events:
        for sid in stop_all_events:
            f.write("    %dU,\n" % sid)
    else:
        f.write("    0U,\n")
    f.write("};\n\n")
    f.write("static constexpr uint32_t kKeyCount = %dU;\n" % len(KEY_LIST))
    f.write("static constexpr uint32_t kRuleCount = %dU;\n" % len(rule_rows))
    f.write("static constexpr uint32_t kEventCount = %dU;\n" % len(all_entries))
    f.write("static constexpr uint32_t kStopPairCount = %dU;\n" % len(stop_pairs))
    f.write("static constexpr uint32_t kStopAllEventCount = %dU;\n" % len(stop_all_events))
    f.write("} // namespace rlrsfx\n")
print("Wrote", tbl_path, "keys:", len(KEY_LIST), "rules:", len(rule_rows), "rule key refs:", len(rule_keys),
      "stop pairs:", len(stop_pairs), "stop-all events:", len(stop_all_events))
print("loop modes:", collections.Counter(r[6] for r in rule_rows), "stop pairs targeting mapped:",
      sum(1 for s, t in stop_pairs if t in all_entries))

with open(os.path.join(ROOT, "sound-library", "ModSoundList.tsv"), "w", encoding="utf-8", newline="") as f:
    catalog = csv.writer(f, delimiter="\t", lineterminator="\n")
    catalog.writerow(["Event ID", "Retold event", "Group", "Character switch", "Material switch",
                      "Level coverage", "2013 samples", "Parallel one-shot"])
    for eid, event in sorted(all_entries.items(), key=lambda item: (item[1]["event"].lower(), item[0])):
        variants = {}
        for rule in event["rules"]:
            char = SWITCH[CHAR_GROUP]["values"].get(rule["char"], "")
            material = SWITCH[GMAT_GROUP]["values"].get(rule["gmat"], "")
            key = (sound_group(event["event"], rule["keys"]), char, material,
                   ", ".join(rule["keys"]), rule.get("overlay") or "")
            variants.setdefault(key, set()).add(rule.get("level") or 0)
        for (group, char, material, samples, overlay), levels in variants.items():
            coverage = "" if 0 in levels else ("1 matched level" if len(levels) == 1
                                                else f"{len(levels)} matched levels")
            catalog.writerow([eid, event["event"], group, char, material, coverage, samples, overlay])


# ---------------------------------------------------------------------------
# Report
# ---------------------------------------------------------------------------
n_exact = sum(e["print"] == "exact" for e in all_entries.values())
n_sem_events = len(semantic)
n_sem_rules = sum(len(x["rules"]) for x in semantic.values())
print("Tier A exact events:", n_exact, "| Tier B semantic events:", n_sem_events,
      "rules:", n_sem_rules)
print("Total mapped events:", len(all_entries), "| unique 2013 keys:", len(used_keys))
print("Key archive split:", collections.Counter(v["src"] for v in key_meta.values()))
print("Tier B events:")
for n in sorted(x["event"] for x in semantic.values()):
    print("  ", n)
