"""Build Z_DualSummonOrb.dsres (priority 0x5700) for Dungeon Siege 1 MMO.

Implements the community poll winner ("Yes, both summons and orbs") with vanilla
non-replacement rules per magic school:
  - Nature Magic summons use caster_state_name = "Controlling_Nature" (1 slot)
  - Combat Magic summons use caster_state_name = "Controlling_Combat" (1 slot)
  - Nature Magic orbs use caster_state_name = "Orb_spell_nature" (1 slot)
  - Combat Magic orbs use caster_state_name = "Orb_spell_combat" (1 slot)
  - While a summon of a magic school is active, casting any summon of the SAME
    magic school is blocked (must wait for it to die/expire or dismiss with
    Unsummon); casting from the OTHER magic school succeeds cleanly.
  - While an orb of a magic school is active, recasting the EXACT SAME orb
    stacks/extends its remaining duration (vanilla LoA behavior), while casting
    a DIFFERENT orb of the same magic school is blocked until it expires.
  - Preserves 100% of Buffed Spells, Z_LoA_Expansion (Bonecrusher fix), and
    Clone Item Duping Fix (RecordCloneInventory$ / DeleteCloneInventory$).
"""

from __future__ import annotations

import hashlib
import os
import re
import sys

ROOT = os.environ.get("DS1_ROOT", os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..")))
sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "loa-expansion")))
from tank_io import LazyTank, build_tank_with_priority

CLIENT_DSLOA = os.environ.get("DS1_DSLOA_DIR", os.path.join(ROOT, "DSLOA"))
SRC_EXPANSION = os.path.join(CLIENT_DSLOA, "Expansion.dsres")
SRC_BUFFED = os.path.join(CLIENT_DSLOA, "Buffed Spells.dsres")
SRC_CLONE_FIX = os.path.join(CLIENT_DSLOA, "Clone Item Duping Fix.dsres")
SRC_LOA_MMO = os.path.join(CLIENT_DSLOA, "Z_LoA_Expansion.dsres")

OUT_DIR = os.path.dirname(os.path.abspath(__file__))
OUT_DSRES = os.path.join(OUT_DIR, "Z_DualSummonOrb.dsres")


def patch_spell_templates(raw: bytes, filename: str) -> tuple[bytes, dict]:
    txt = raw.decode("latin1")
    parts = re.split(r"(?=\[t:template,)", txt)
    counts = {
        "summon_nature": [],
        "summon_combat": [],
        "orb_nature": [],
        "orb_combat": [],
    }
    out_parts = []
    for block in parts:
        m_name = re.search(r"\[t:template,n:([^\]]+)\]", block)
        if not m_name:
            out_parts.append(block)
            continue
        name = m_name.group(1)
        m_spec = re.search(r"specializes\s*=\s*([^;\r\n]+)", block)
        spec = m_spec.group(1).strip().lower() if m_spec else ""

        # 1. Player Summon Spells (including scroll_summon_helper and spell_summon_clone)
        is_player_summon = (
            spec in ("base_summon_good", "base_summon_dark", "base_scroll_good")
            and re.search(r"\[spell_summon(?:_clone)?\]", block, re.I) is not None
            and re.search(r'caster_state_name\s*=\s*"Controlling"\s*;', block, re.I) is not None
        )
        if is_player_summon:
            if spec in ("base_summon_good", "base_scroll_good"):
                new_state = "Controlling_Nature"
                counts["summon_nature"].append(name)
            else:
                new_state = "Controlling_Combat"
                counts["summon_combat"].append(name)

            # Replace caster_state_name only; keep vanilla require_state_check (true by default)
            # so active same-school summons cannot be overwritten until they die, expire, or are unsummoned.
            block = re.sub(
                r'caster_state_name\s*=\s*"Controlling"\s*;',
                f'caster_state_name = "{new_state}";',
                block,
                count=1,
                flags=re.I,
            )

        # 2. Player Orb Spells
        is_player_orb = (
            spec in ("base_spell_orb_good", "base_spell_orb_dark")
            and re.search(r'caster_state_name\s*=\s*"Orb_spell_orbiting"\s*;', block, re.I) is not None
        )
        if is_player_orb:
            if spec == "base_spell_orb_good":
                new_state = "Orb_spell_nature"
                counts["orb_nature"].append(name)
            else:
                new_state = "Orb_spell_combat"
                counts["orb_combat"].append(name)
            block = re.sub(
                r'caster_state_name\s*=\s*"Orb_spell_orbiting"\s*;',
                f'caster_state_name = "{new_state}";',
                block,
                count=1,
                flags=re.I,
            )

        out_parts.append(block)

    result = "".join(out_parts)
    # Sanity: ensure zero leftover Orb_spell_orbiting or player summon "Controlling"
    assert '"Orb_spell_orbiting"' not in result, f"Leftover Orb_spell_orbiting in {filename}"
    return result.encode("latin1"), counts


def patch_spell_summon_skrit(raw: bytes) -> bytes:
    txt = raw.decode("latin1")

    # 1. Verify vanilla CastBegin$ abort check is intact (NEVER replaces active same-school summon)
    vanilla_abort = (
        "\t\t\tif( caster$.Go.Actor.HasGenericState( owner.Go.Magic.CasterStateName ) )\r\n"
        "\t\t\t{\r\n"
        "\t\t\t\tSetState Abort$;\r\n"
        "\t\t\t\treturn;\r\n"
        "\t\t\t}"
    )
    assert vanilla_abort in txt, "CastBegin$ HasGenericState abort block not found in spell_summon.skrit"

    # 2. Immediately transfer caster state ownership to new_spell$ in SummonGo$ so Unsummon works even mid-handoff
    old_post_act = (
        "\t\t\t// send Omni version an Activate to get it started.\r\n"
        "\t\t\tPostWorldMessage( WE_REQ_ACTIVATE, caster$, new_spell$, MakeInt( summoned_goid$ ), 0 );"
    )
    new_post_act = (
        "\t\t\t// Transfer caster state ownership to new_spell$ immediately so Unsummon deactivates it cleanly\r\n"
        "\t\t\tif( caster$.IsValid )\r\n"
        "\t\t\t{\r\n"
        "\t\t\t\tcaster$.Go.Actor.SRemoveGenericState( owner.Go.Magic.CasterStateName );\r\n"
        "\t\t\t\tcaster$.Go.Actor.SAddGenericState( owner.Go.Magic.CasterStateName, caster_description$, summon_duration$ + 2.0, caster$, new_spell$, owner.go.magic.GetMagicLevel( caster$.go ) );\r\n"
        "\t\t\t}\r\n"
        "\t\t\t// send Omni version an Activate to get it started.\r\n"
        "\t\t\tPostWorldMessage( WE_REQ_ACTIVATE, caster$, new_spell$, MakeInt( summoned_goid$ ), 0 );"
    )
    assert old_post_act in txt, "SummonGo$ PostWorldMessage not found in spell_summon.skrit"
    txt = txt.replace(old_post_act, new_post_act, 1)

    # 3. Ownership check in CleanUp$ so a stale spell never removes another summon's state
    old_cleanup = (
        "\t\tif( caster$.IsValid )\r\n"
        "\t\t{\r\n"
        "\t\t\tcaster$.Go.Actor.SRemoveGenericState( owner.Go.Magic.CasterStateName );\t\r\n"
        "\t\t}"
    )
    new_cleanup = (
        "\t\tif( caster$.IsValid )\r\n"
        "\t\t{\r\n"
        "\t\t\tif( caster$.Go.Actor.HasGenericState( owner.Go.Magic.CasterStateName ) && ( caster$.Go.Actor.GetGenericStateSpellGoid( owner.Go.Magic.CasterStateName ) == owner.goid ) )\r\n"
        "\t\t\t{\r\n"
        "\t\t\t\tcaster$.Go.Actor.SRemoveGenericState( owner.Go.Magic.CasterStateName );\r\n"
        "\t\t\t}\r\n"
        "\t\t}"
    )
    assert old_cleanup in txt, "CleanUp$ SRemoveGenericState block not found in spell_summon.skrit"
    txt = txt.replace(old_cleanup, new_cleanup, 1)

    return txt.encode("latin1")


def patch_spell_summon_clone_skrit(raw: bytes) -> bytes:
    txt = raw.decode("latin1")
    assert "DeleteCloneInventory$" in txt and "RecordCloneInventory$" in txt, "Missing Clone Item Duping Fix!"

    # 1. Verify vanilla CastBegin$ abort check is intact (NEVER replaces active same-school summon)
    vanilla_abort = (
        "\t\t\tif( caster$.Go.Actor.HasGenericState( owner.Go.Magic.CasterStateName ) )\r\n"
        "\t\t\t{\r\n"
        "\t\t\t\tSetState Abort$;\r\n"
        "\t\t\t\treturn;\r\n"
        "\t\t\t}"
    )
    assert vanilla_abort in txt, "CastBegin$ HasGenericState abort block not found in spell_summon_clone.skrit"

    # 2. Immediate state ownership handoff to new_spell$ in SummonGo$
    old_post_act = (
        "\t\t\t// send Omni version an Activate to get it started.\r\n"
        "\t\t\t// CHANGED - the delay timer is now 0.1 instead of 1. We need that omni asap to record the items\r\n"
        "\t\t\tPostWorldMessage( WE_REQ_ACTIVATE, caster$, new_spell$, MakeInt( summoned_goid$ ), 0.1);"
    )
    new_post_act = (
        "\t\t\t// Transfer caster state ownership to new_spell$ immediately so Unsummon deactivates it cleanly\r\n"
        "\t\t\tif( caster$.IsValid )\r\n"
        "\t\t\t{\r\n"
        "\t\t\t\tcaster$.Go.Actor.SRemoveGenericState( owner.Go.Magic.CasterStateName );\r\n"
        "\t\t\t\tcaster$.Go.Actor.SAddGenericState( owner.Go.Magic.CasterStateName, caster_description$, summon_duration$ + 2.0, caster$, new_spell$, owner.go.magic.GetMagicLevel( caster$.go ) );\r\n"
        "\t\t\t}\r\n"
        "\t\t\t// send Omni version an Activate to get it started.\r\n"
        "\t\t\t// CHANGED - the delay timer is now 0.1 instead of 1. We need that omni asap to record the items\r\n"
        "\t\t\tPostWorldMessage( WE_REQ_ACTIVATE, caster$, new_spell$, MakeInt( summoned_goid$ ), 0.1);"
    )
    assert old_post_act in txt, "SummonGo$ PostWorldMessage not found in spell_summon_clone.skrit"
    txt = txt.replace(old_post_act, new_post_act, 1)

    # 3. Ownership check in CleanUp$ — only call DeleteCloneInventory$() immediately when the clone
    # is already dead/unconscious/invalid (anti-dupe); for a live unsummoned/expired clone,
    # SMarkGoAndChildrenForDeletion deletes the clone and equipped children atomically without
    # tripping Enchantment::Update (#itemsequipped=%d at 0x005B04D0) mid-fade.
    old_cleanup = (
        "\t\tif( caster$.IsValid )\r\n"
        "\t\t{\r\n"
        "\t\t\tcaster$.Go.Actor.SRemoveGenericState( owner.Go.Magic.CasterStateName );\t\r\n"
        "\t\t\t\r\n"
        "\t\t\t// ADDED - Claning inventory, this is a backup option\r\n"
        "\t\t\tDeleteCloneInventory$( );\r\n"
        "\t\t}"
    )
    new_cleanup = (
        "\t\tif( caster$.IsValid )\r\n"
        "\t\t{\r\n"
        "\t\t\tif( caster$.Go.Actor.HasGenericState( owner.Go.Magic.CasterStateName ) && ( caster$.Go.Actor.GetGenericStateSpellGoid( owner.Go.Magic.CasterStateName ) == owner.goid ) )\r\n"
        "\t\t\t{\r\n"
        "\t\t\t\tcaster$.Go.Actor.SRemoveGenericState( owner.Go.Magic.CasterStateName );\r\n"
        "\t\t\t}\r\n"
        "\t\t\t\r\n"
        "\t\t\t// Only force-delete cloned items immediately if the clone died/is gone (anti-dupe);\r\n"
        "\t\t\t// live unsummons use SMarkGoAndChildrenForDeletion below so set-item enchantments don't dangle mid-fade.\r\n"
        "\t\t\tif( !summoned_goid$.IsValid || ( summoned_goid$.Go.Aspect.LifeState != LS_ALIVE_CONSCIOUS ) )\r\n"
        "\t\t\t{\r\n"
        "\t\t\t\tDeleteCloneInventory$( );\r\n"
        "\t\t\t}\r\n"
        "\t\t}"
    )
    assert old_cleanup in txt, "CleanUp$ block not found in spell_summon_clone.skrit"
    txt = txt.replace(old_cleanup, new_cleanup, 1)

    return txt.encode("latin1")


def patch_spell_orb_skrit(raw: bytes) -> bytes:
    txt = raw.decode("latin1")

    # Enforce strict 1 orb per magic school (no replacing or overwriting an active orb of the same school).
    # Client UI hooks at 0x00510A7F & 0x00510C5B block and print the localized warning before sending a cast;
    # this server-side Abort$ guarantees mana is refunded and the active orb is never replaced if anything bypasses UI.
    old_block = (
        "\t\t\tif(m_Caster$.Go.Actor.HasGenericState(owner.Go.Magic.CasterStateName))\r\n"
        "\t\t\t{\r\n"
        "\t\t\t\t//report.Generic(\"Orb::Initial: Caster already has orb spell.\\n\");\r\n"
        "\t\t\t\t// Get the goid for the original spell\r\n"
        "\t\t\t\tGoid existingSpell$ = m_Caster$.Go.Actor.GetGenericStateSpellGoid(owner.Go.Magic.CasterStateName);\r\n"
        "\r\n"
        "\r\n"
        "\t\t\t\tif(!StringTool.SameNoCase(casterDescription$, existingSpell$.Go.GetComponentString(\"spell_orb\", \"casterDescription\")))\r\n"
        "\t\t\t\t{\r\n"
        "\t\t\t\t\t////Changed code for changing the orb rather than aborting/////\r\n"
        "\t\t\t\t\t// Now we will end the old spell\r\n"
        "\t\t\t\t\tPostWorldMessage( WE_REQ_DEACTIVATE, owner.goid, existingSpell$, 0 );\r\n"
        "\t\t\t\t\t//report.Generic(\"Orb::Initial: Caster has wrong orb spell. Deleting old spell.\\n\");\r\n"
        "\t\t\t\t\t\r\n"
        "\t\t\t\t\t//Clone the new spell.\r\n"
        "\t\t\t\t\tGoCloneReq cloneReq$ = MakeGoCloneReq( Owner.go.Parent.Goid, owner.goid );\r\n"
        "\t\t\t\t\tcloneReq$.Omni = true;\r\n"
        "\t\t\t\t\tGoid new_spell$ = GoDb.SCloneGo( cloneReq$ );\r\n"
        "\r\n"
        "\t\t\t\t\t// send Omni version an Activate to get it started.\r\n"
        "\t\t\t\t\tPostWorldMessage( WE_REQ_ACTIVATE, m_Caster$, new_spell$, MakeInt( m_orbPoint$ ), 0 );\r\n"
        "\r\n"
        "\t\t\t\t\tSetState Finished$;\r\n"
        "\t\t\t\t\treturn;\r\n"
        "\t\t\t\t}\r\n"
        "\r\n"
        "\t\t\t\t//report.Generic(\"Orb::Initial: Sending message to existing spell.\\n\");\r\n"
        "\r\n"
        "\t\t\t\t// Pack the duration from this spell\r\n"
        "\t\t\t\tint packedDuration$ = Math.Round(owner.Go.Magic.EvaluateEffectDuration(m_Caster$.Go, m_Caster$.Go) * 1000);\r\n"
        "\t\t\t\t// Send the world message to the existing spell with the time it needs to extend itself.\r\n"
        "\t\t\t\tPostWorldMessage( WE_SPELL_SYNC_MID, owner.goid, existingSpell$, packedDuration$, 0 );\r\n"
        "\r\n"
        "\t\t\t\tSetState Finished$;\r\n"
        "\t\t\t}"
    )
    new_block = (
        "\t\t\tif(m_Caster$.Go.Actor.HasGenericState(owner.Go.Magic.CasterStateName))\r\n"
        "\t\t\t{\r\n"
        "\t\t\t\tGoid existingSpell$ = m_Caster$.Go.Actor.GetGenericStateSpellGoid(owner.Go.Magic.CasterStateName);\r\n"
        "\t\t\t\tif(!existingSpell$.IsValid())\r\n"
        "\t\t\t\t{\r\n"
        "\t\t\t\t\tSetState Abort$;\r\n"
        "\t\t\t\t\treturn;\r\n"
        "\t\t\t\t}\r\n"
        "\t\t\t\tif(!StringTool.SameNoCase(casterDescription$, existingSpell$.Go.GetComponentString(\"spell_orb\", \"casterDescription\")))\r\n"
        "\t\t\t\t{\r\n"
        "\t\t\t\t\t// DS1 MMO: strict 1 active orb per magic school (different orb of same school aborts & refunds mana).\r\n"
        "\t\t\t\t\tSetState Abort$;\r\n"
        "\t\t\t\t\treturn;\r\n"
        "\t\t\t\t}\r\n"
        "\r\n"
        "\t\t\t\t// Vanilla LoA behavior: recasting the same orb stacks/extends its remaining duration.\r\n"
        "\t\t\t\tint packedDuration$ = Math.Round(owner.Go.Magic.EvaluateEffectDuration(m_Caster$.Go, m_Caster$.Go) * 1000);\r\n"
        "\t\t\t\tPostWorldMessage( WE_SPELL_SYNC_MID, owner.goid, existingSpell$, packedDuration$, 0 );\r\n"
        "\r\n"
        "\t\t\t\tSetState Finished$;\r\n"
        "\t\t\t\treturn;\r\n"
        "\t\t\t}"
    )
    assert old_block in txt, "HasGenericState block not found in spell_orb.skrit"
    txt = txt.replace(old_block, new_block, 1)

    # Guard CreateOrbiter$ against rapid same-orb recast WE_SPELL_SYNC_MID arriving before SiegeFX orbiter sync
    old_create_sync = (
        "\t\tif(e$ == WE_SPELL_SYNC_MID)\r\n"
        "\t\t{\r\n"
        "\t\t\t//Get the ID of the orbiter.\r\n"
        "\t\t\tm_orbID$ = msg$.GetData1();\r\n"
        "\t\t\t\t\t\t\t\t\t\t\t\t\r\n"
        "\t\t\t//Make a point to be used when tracking the location of the\r\n"
        "\t\t\t//orbiter.\r\n"
        "\t\t\tGoCloneReq cloneReq$ = MakeGoCloneReq(\"point\");\r\n"
        "\t\t\t// MRC 6/9/2003 - BUG 1032 - Forcing the point to not be a server-only Go.  \r\n"
        "\t\t\t// We want it to be allowed on the clients in multiplayer games.\r\n"
        "\t\t\tcloneReq$.SetForceServerOnly(false);\r\n"
        "\t\t\tcloneReq$.SetForceClientAllowed(true);\r\n"
        "\t\t\tcloneReq$.StartingPos = owner.go.GetPlacement().GetPosition();\r\n"
        "\t\t\tm_orbPoint$ = GoDb.SCloneGo( cloneReq$ );\r\n"
        "\r\n"
        "\t\t\tSetState Orbiting$;\r\n"
        "\t\t}"
    )
    new_create_sync = (
        "\t\tif(e$ == WE_SPELL_SYNC_MID)\r\n"
        "\t\t{\r\n"
        "\t\t\tif(msg$.GetSendFrom() != owner.Goid)\r\n"
        "\t\t\t{\r\n"
        "\t\t\t\t// Rapid same-orb recast before orbiter sync: accumulate duration and refresh state.\r\n"
        "\t\t\t\tfloat earlyExt$ = msg$.GetData1() / 1000;\r\n"
        "\t\t\t\tm_orbDuration$ = m_orbDuration$ + earlyExt$;\r\n"
        "\t\t\t\tif(m_Caster$.IsValid())\r\n"
        "\t\t\t\t{\r\n"
        "\t\t\t\t\tm_Caster$.Go.Actor.SRemoveGenericState( owner.Go.Magic.CasterStateName );\r\n"
        "\t\t\t\t\tm_Caster$.Go.Actor.SAddGenericState( owner.Go.Magic.CasterStateName, casterDescription$, m_orbDuration$, m_Caster$, owner.goid, owner.go.magic.GetMagicLevel( m_Caster$.go ) );\r\n"
        "\t\t\t\t}\r\n"
        "\t\t\t}\r\n"
        "\t\t\telse\r\n"
        "\t\t\t{\r\n"
        "\t\t\t\t//Get the ID of the orbiter.\r\n"
        "\t\t\t\tm_orbID$ = msg$.GetData1();\r\n"
        "\t\t\t\t\t\t\t\t\t\t\t\t\r\n"
        "\t\t\t\t//Make a point to be used when tracking the location of the\r\n"
        "\t\t\t\t//orbiter.\r\n"
        "\t\t\t\tGoCloneReq cloneReq$ = MakeGoCloneReq(\"point\");\r\n"
        "\t\t\t\t// MRC 6/9/2003 - BUG 1032 - Forcing the point to not be a server-only Go.  \r\n"
        "\t\t\t\t// We want it to be allowed on the clients in multiplayer games.\r\n"
        "\t\t\t\tcloneReq$.SetForceServerOnly(false);\r\n"
        "\t\t\t\tcloneReq$.SetForceClientAllowed(true);\r\n"
        "\t\t\t\tcloneReq$.StartingPos = owner.go.GetPlacement().GetPosition();\r\n"
        "\t\t\t\tm_orbPoint$ = GoDb.SCloneGo( cloneReq$ );\r\n"
        "\r\n"
        "\t\t\t\tSetState Orbiting$;\r\n"
        "\t\t\t}\r\n"
        "\t\t}"
    )
    assert old_create_sync in txt, "CreateOrbiter$ WE_SPELL_SYNC_MID block not found in spell_orb.skrit"
    txt = txt.replace(old_create_sync, new_create_sync, 1)

    # Guard Orbiting$ WE_SPELL_SYNC_MID so only recast duration extensions (from another spell Goid) add time
    old_orb_sync = (
        "\t\tif(e$ == WE_SPELL_SYNC_MID)\r\n"
        "\t\t{\r\n"
        "\t\t\t//report.Generic(\"Orb::Orbiting: Received message to extend duration.\\n\");\r\n"
        "\r\n"
        "\t\t\t// Extract the time to extend the orbiter duration.\r\n"
        "\t\t\tfloat durationExtension$ = msg$.GetData1() / 1000;\r\n"
        "\r\n"
        "\t\t\tfloat remainingTime$ = this.AddTimerSeconds(timerDur$, durationExtension$);\r\n"
        "\r\n"
        "\t\t\t//report.Genericf(\"Orb::Orbiting: Extension time: %f Extended time: %f\\n\", durationExtension$, remainingTime$);\r\n"
        "\r\n"
        "\t\t\t// Remove the exisiting generic state.\r\n"
        "\t\t\tm_Caster$.Go.Actor.SRemoveGenericState( owner.Go.Magic.CasterStateName );\t\r\n"
        "\r\n"
        "\t\t\t// Add another one with the remaining time and the duration extension.\r\n"
        "\t\t\tm_Caster$.Go.Actor.SAddGenericState( owner.Go.Magic.CasterStateName, casterDescription$, remainingTime$, m_Caster$, owner.goid, owner.go.magic.GetMagicLevel( m_Caster$.go ) );\r\n"
        "\r\n"
        "\t\t}"
    )
    new_orb_sync = (
        "\t\tif(e$ == WE_SPELL_SYNC_MID)\r\n"
        "\t\t{\r\n"
        "\t\t\tif(msg$.GetSendFrom() != owner.Goid)\r\n"
        "\t\t\t{\r\n"
        "\t\t\t\t// Extract the time to extend the orbiter duration.\r\n"
        "\t\t\t\tfloat durationExtension$ = msg$.GetData1() / 1000;\r\n"
        "\r\n"
        "\t\t\t\tfloat remainingTime$ = this.AddTimerSeconds(timerDur$, durationExtension$);\r\n"
        "\r\n"
        "\t\t\t\t// Remove the existing generic state.\r\n"
        "\t\t\t\tm_Caster$.Go.Actor.SRemoveGenericState( owner.Go.Magic.CasterStateName );\t\r\n"
        "\r\n"
        "\t\t\t\t// Add another one with the remaining time and the duration extension.\r\n"
        "\t\t\t\tm_Caster$.Go.Actor.SAddGenericState( owner.Go.Magic.CasterStateName, casterDescription$, remainingTime$, m_Caster$, owner.goid, owner.go.magic.GetMagicLevel( m_Caster$.go ) );\r\n"
        "\t\t\t}\r\n"
        "\t\t}"
    )
    assert old_orb_sync in txt, "Orbiting$ WE_SPELL_SYNC_MID block not found in spell_orb.skrit"
    txt = txt.replace(old_orb_sync, new_orb_sync, 1)

    return txt.encode("latin1")


def check_balanced_braces(label: str, data: bytes) -> None:
    txt = data.decode("latin1")
    in_str = False
    depth = 0
    i = 0
    n = len(txt)
    while i < n:
        ch = txt[i]
        # skip // line comments and /* */ block comments outside strings
        if not in_str:
            if ch == "/" and i + 1 < n and txt[i + 1] == "/":
                nl = txt.find("\n", i)
                i = n if nl == -1 else nl + 1
                continue
            if ch == "/" and i + 1 < n and txt[i + 1] == "*":
                end = txt.find("*/", i + 2)
                assert end != -1, f"Unclosed block comment in {label}"
                i = end + 2
                continue
        if in_str:
            if ch == "\\" and i + 1 < n:
                i += 2
                continue
            if ch == '"':
                in_str = False
        else:
            if ch == '"':
                in_str = True
            elif ch == "{":
                depth += 1
            elif ch == "}":
                depth -= 1
                assert depth >= 0, f"Negative brace depth in {label} at offset {i}"
        i += 1
    assert not in_str, f"Unclosed quote in {label}"
    assert depth == 0, f"Unbalanced braces ({depth}) in {label}"


def main() -> None:
    t_exp = LazyTank(SRC_EXPANSION)
    t_buf = LazyTank(SRC_BUFFED)
    t_cln = LazyTank(SRC_CLONE_FIX)
    t_loa = LazyTank(SRC_LOA_MMO)

    spl_spell, c1 = patch_spell_templates(
        t_buf["world/contentdb/templates/regular/interactive/spl_spell.gas"],
        "spl_spell.gas",
    )
    dsx_spell, c2 = patch_spell_templates(
        t_loa["world/contentdb/templates/regular/interactive/dsx_spl_spell.gas"],
        "dsx_spl_spell.gas",
    )
    summon_skrit = patch_spell_summon_skrit(
        t_exp["world/contentdb/components/spells/spell_summon.skrit"]
    )
    clone_skrit = patch_spell_summon_clone_skrit(
        t_cln["world/contentdb/components/spells/spell_summon_clone.skrit"]
    )
    orb_skrit = patch_spell_orb_skrit(
        t_buf["world/contentdb/components/spells/spell_orb.skrit"]
    )

    t_exp.close()
    t_buf.close()
    t_cln.close()
    t_loa.close()

    files = {
        "world/contentdb/templates/regular/interactive/spl_spell.gas": spl_spell,
        "world/contentdb/templates/regular/interactive/dsx_spl_spell.gas": dsx_spell,
        "world/contentdb/components/spells/spell_summon.skrit": summon_skrit,
        "world/contentdb/components/spells/spell_summon_clone.skrit": clone_skrit,
        "world/contentdb/components/spells/spell_orb.skrit": orb_skrit,
    }

    for k, v in files.items():
        check_balanced_braces(k, v)
        print(f"  OK {k} ({len(v)} bytes)")

    print(f"  spl_spell.gas:     Nature summons={len(c1['summon_nature'])}, Combat summons={len(c1['summon_combat'])}")
    print(f"  dsx_spl_spell.gas: Nature summons={len(c2['summon_nature'])}, Combat summons={len(c2['summon_combat'])}, Nature orbs={len(c2['orb_nature'])}, Combat orbs={len(c2['orb_combat'])}")
    assert len(c1["summon_nature"]) + len(c2["summon_nature"]) == 22, "Unexpected Nature summon count"
    assert len(c1["summon_combat"]) + len(c2["summon_combat"]) == 28, "Unexpected Combat summon count"
    assert len(c2["orb_nature"]) == 4, "Unexpected Nature orb count"
    assert len(c2["orb_combat"]) == 3, "Unexpected Combat orb count"
    print("  Nature summons:", c1["summon_nature"] + c2["summon_nature"])
    print("  Combat summons:", c1["summon_combat"] + c2["summon_combat"])
    print("  Nature orbs:   ", c2["orb_nature"])
    print("  Combat orbs:   ", c2["orb_combat"])

    nfiles, nbytes = build_tank_with_priority(
        files,
        OUT_DSRES,
        title="Dual Summon & Orb Slots (DS1 MMO)",
        author="Dungeon Siege MMO",
        description="Separate Nature and Combat Magic slots for Summons and Orbs (1 Nature + 1 Combat active simultaneously)",
        priority=0x5700,
    )

    # Verify round-trip readback
    t_out = LazyTank(OUT_DSRES)
    assert t_out.priority == 0x5700
    assert len(t_out) == 5
    # Verify Bonecrusher fix preserved in dsx_spl_spell.gas
    assert b"MMO fix: Bonecrusher" in t_out["world/contentdb/templates/regular/interactive/dsx_spl_spell.gas"]
    # Verify Clone Item Duping Fix preserved in spell_summon_clone.skrit
    assert b"DeleteCloneInventory$" in t_out["world/contentdb/components/spells/spell_summon_clone.skrit"]
    t_out.close()

    h = hashlib.sha256(open(OUT_DSRES, "rb").read()).hexdigest()
    sz = os.path.getsize(OUT_DSRES)
    print(f"\nBuilt {OUT_DSRES}")
    print(f"  files={nfiles}, priority=0x5700, size={sz} bytes, sha256={h}")


if __name__ == "__main__":
    main()
