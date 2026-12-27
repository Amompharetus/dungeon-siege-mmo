"""Build French Language.dsres for Dungeon Siege 1 MMO.

Starts from authentic French base Language.dsres, merges Expansion.dsres LoA
global_settings.gas colors (set_item, set_item_complete, imbued, grid_*),
appends French translations for Character Abilities, Shared Stash, BuffUI,
and LoA tooltips/UI, and drops stale config/dir.lqd20 & language/dir.lqd20
caches so the engine parses the updated .gas files cleanly.
"""

from __future__ import annotations

import hashlib
import os
import sys

ROOT = os.environ.get("DS1_ROOT", os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..")))
sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "loa-expansion")))
from tank_io import LazyTank, build_tank_with_priority

SRC_LANG = os.environ.get("DS1_FR_LANG_DSRES", os.path.join(ROOT, "Resources", "Language.dsres"))
SRC_EXP = os.environ.get("DS1_EXPANSION_DSRES", os.path.join(ROOT, "DSLOA", "Expansion.dsres"))
OUT_DSRES = os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "Language.dsres"
)


def make_global_settings(exp_raw: bytes) -> bytes:
    txt = exp_raw.decode("utf-8")
    txt = txt.replace("eula_name\t\t\t\t= eula.rtf;", "eula_name\t\t\t\t= cluf.rtf;")
    txt = txt.replace(
        "name_prefix_first\t\t= true;",
        "name_prefix_first\t\t= false;",
    )
    assert "cluf.rtf" in txt, "Failed to patch eula_name"
    assert "name_prefix_first\t\t= false;" in txt, "Failed to patch name_prefix_first"
    assert "set_item = 0xff00e8e8;" in txt, "Missing LoA set_item color"
    assert "imbued = 0xffC080FF;" in txt, "Missing LoA imbued color"
    assert "grid_set_item" in txt and "grid_imbued" in txt, "Missing LoA grid highlights"
    return txt.encode("utf-8")


# (from_english, to_french, include_escaped_n_variant)
EXTRA_TEXT_ENTRIES: list[tuple[str, str, bool]] = [
    # Character Abilities & Shared Stash & BuffUI tooltips (multiline)
    (
        "[Q] Whirling Cleave\r\nPress Q to use Whirling Cleave",
        "[Q] Entaille tourbillonnante\r\nAppuyez sur Q pour utiliser Entaille tourbillonnante",
        True,
    ),
    (
        "[W] Shrapnel Blast\r\nPress W to use Shrapnel Blast",
        "[W] Salve d'éclats\r\nAppuyez sur W pour utiliser Salve d'éclats",
        True,
    ),
    (
        "[E] Aegis of Renewal\r\nPress E to use Aegis of Renewal",
        "[E] Égide de renouveau\r\nAppuyez sur E pour utiliser Égide de renouveau",
        True,
    ),
    (
        "[R] Flame Nova\r\nPress R to use Flame Nova",
        "[R] Nova de flammes\r\nAppuyez sur R pour utiliser Nova de flammes",
        True,
    ),
    (
        "Shared Stash\r\nClick or type /stash to open Shared Stash",
        "Coffre partagé\r\nCliquez ou tapez /stash pour ouvrir le coffre partagé",
        True,
    ),
    (
        "Click to show/hide active buffs panel (Hotkey: Shift+;)\r\nRight-click to toggle graphical/text view",
        "Cliquez pour afficher/masquer les effets actifs (raccourci : Maj+;)\r\nClic droit pour basculer entre la vue icônes et texte",
        True,
    ),
    # Missing LoA / Expansion user_education_tooltips entries
    ("Right-click to open", "Clic droit pour ouvrir", False),
    (
        "Can not pick up items while transformed",
        "Impossible de ramasser des objets sous forme transformée",
        False,
    ),
    (
        "Can not talk while transformed",
        "Impossible de parler sous forme transformée",
        False,
    ),
    ("Close Backpack", "Fermer le sac à dos", False),
    ("Buy a pack animal", "Acheter une bête de somme", False),
    (
        "Unsummon creatures for all selected party members (Hotkey: <unsummon_critter>).",
        "Renvoyer les créatures invoquées des membres sélectionnés (raccourci : <unsummon_critter>).",
        False,
    ),
    (
        "Untransform selected party members (Hotkey: <untransform_actor>).",
        "Annuler la transformation des membres sélectionnés (raccourci : <untransform_actor>).",
        False,
    ),
    (
        "Redistribute health and mana potions amongst the party (Hotkey: <redistribute_potions>).",
        "Redistribuer les potions de santé et de mana dans le groupe (raccourci : <redistribute_potions>).",
        False,
    ),
    (
        "Open World Map (Hotkey: <toggle_world_map>)",
        "Ouvrir la carte du monde (raccourci : <toggle_world_map>)",
        False,
    ),
    ("Close World Map", "Fermer la carte du monde", False),
    (
        "Click to automatically sell items from the inventory.",
        "Cliquez pour vendre automatiquement les objets de l'inventaire.",
        False,
    ),
    (
        "Click and hold to choose from a list of auto sell options.",
        "Maintenez le clic pour choisir les options de vente automatique.",
        False,
    ),
    # UberUI / Shared Stash / Backpack general text
    ("Skill Level: ", "Niveau de compétence : ", False),
    ("Backpack", "Sac à dos", False),
    ("Shared Stash", "Coffre partagé", False),
    # Engine $MSG$ in-game chat announcements (DSLOA.exe -> LocMgr::TranslateA)
    ("%S does not have enough mana.\n", "%S n'a pas assez de mana.\n", False),
    ("%S can only control one creature at a time.\n", "%S ne peut contrôler qu'une seule créature à la fois.\n", False),
    ("%S can only create %d glyphs at a time.\n", "%S ne peut créer que %d glyphes à la fois.\n", False),
    ("%S has entered %S.", "%S est entré dans %S.", False),
    ("%s has entered the game.", "%s a rejoint la partie.", False),
    ("%s has left the game.", "%s a quitté la partie.", False),
    ("Player %S has left the game with all their worldly possessions.\n", "Le joueur %S a quitté la partie avec tous ses biens.\n", False),
    ("Player %S has left the game with all his worldly possessions.\n", "Le joueur %S a quitté la partie avec tous ses biens.\n", False),
    ("Player %S has left the game with all her worldly possessions.\n", "Le joueur %S a quitté la partie avec tous ses biens.\n", False),
    ("Server has left the game. Terminating session.\n", "Le serveur a quitté la partie. Fin de la session.\n", False),
    ("%s has advanced to level %d in %S skill by casting %S spells!", "%s a atteint le niveau %d en %S en lançant des sorts de %S !", False),
    ("%s has advanced to level %d in %S skill by fighting with %S weapons!", "%s a atteint le niveau %d en %S en combattant avec des armes de %S !", False),
    ("%s has just increased in Strength!", "La force de %s vient d'augmenter !", False),
    ("%s has just increased in Dexterity!", "La dextérité de %s vient d'augmenter !", False),
    ("%s has just increased in Intelligence!", "L'intelligence de %s vient d'augmenter !", False),
    ("%s tells you: %s", "%s vous dit : %s", False),
    ("You tell %s: %s", "Vous dites à %s : %s", False),
    ("%s tells your team: %s", "%s dit à votre équipe : %s", False),
    ("You tell your team: %s", "Vous dites à votre équipe : %s", False),
    ("No more items will fit into your inventory.\n", "Plus aucun objet ne rentre dans votre inventaire.\n", False),
    ("One item will not fit into inventory.\n", "Un objet ne rentre pas dans l'inventaire.\n", False),
    ("Some items will not fit into your inventory.\n", "Certains objets ne rentrent pas dans votre inventaire.\n", False),
    ("No selected character can retrieve this item.\n", "Aucun personnage sélectionné ne peut récupérer cet objet.\n", False),
    ("Party cannot carry any more gold.", "Le groupe ne peut pas porter plus d'or.", False),
    ("The trade has been completed", "L'échange est terminé.", False),
    ("The trade has been cancelled", "L'échange a été annulé.", False),
    ("Cannot initiate trade with distant players.", "Impossible d'échanger avec des joueurs trop éloignés.", False),
    ("There was not enough room in inventory for all items to be traded.", "Pas assez de place dans l'inventaire pour tous les objets de l'échange.", False),
    ("This Spell Book is full. You must remove a spell to learn another spell or use another Spell Book.\n", "Ce grimoire est plein. Retirez un sort pour en apprendre un autre ou utilisez un autre grimoire.\n", False),
    ("This spell is already inscribed in this Spell Book.\n", "Ce sort est déjà inscrit dans ce grimoire.\n", False),
    ("You do not have a spell selected.\n", "Aucun sort n'est sélectionné.\n", False),
    ("Each character may only carry one backpack.", "Chaque personnage ne peut porter qu'un seul sac à dos.", False),
    ("Pack animals may not carry backpacks.", "Les bêtes de somme ne peuvent pas porter de sacs à dos.", False),
    ("%S may not receive any more potions.\n", "%S ne peut plus recevoir de potions.\n", False),
    ("PVP ENABLED", "JcJ ACTIVÉ", False),
    ("PVP DISABLED", "JcJ DÉSACTIVÉ", False),
]


def assert_latin1_safe(s: str) -> None:
    for ch in s:
        if ord(ch) > 0xFF:
            raise ValueError(f"Non-Latin-1 character {ch!r} (U+{ord(ch):04X}) in {s!r}")


def patch_dscore_text(raw: bytes) -> bytes:
    txt = raw.decode("utf-8")
    idx = txt.rfind("}")
    assert idx != -1, "Closing brace not found in dscore-text.gas"

    blocks: list[str] = []
    n = 1
    for en, fr, add_esc in EXTRA_TEXT_ENTRIES:
        assert_latin1_safe(en)
        assert_latin1_safe(fr)
        blocks.append(
            f'\t[mmo_{n:03d}]\r\n\t{{\r\n\t\tfrom = "{en}";\r\n\t\tto = "{fr}";\r\n\t}}\r\n'
        )
        n += 1
        if add_esc and "\r\n" in en:
            en_esc = en.replace("\r\n", r"\n")
            blocks.append(
                f'\t[mmo_{n:03d}]\r\n\t{{\r\n\t\tfrom = "{en_esc}";\r\n\t\tto = "{fr}";\r\n\t}}\r\n'
            )
            n += 1

    patched = txt[:idx] + "".join(blocks) + txt[idx:]
    return patched.encode("utf-8")


EXTRA_UI_BLOCKS = """\t[DSX_backpack_ui]\r
\t{\r
\t\t[text_backpack]\r
\t\t{\r
\t\t\ttext = "Sac à dos";\r
\t\t}\r
\t}\r
\t[BuffUI]\r
\t{\r
\t\t[i_title]\r
\t\t{\r
\t\t\ttext = "Effets actifs";\r
\t\t}\r
\t\t[t_title]\r
\t\t{\r
\t\t\ttext = "Effets actifs";\r
\t\t}\r
\t}\r
"""


def patch_dscore_ui(raw: bytes) -> bytes:
    assert_latin1_safe(EXTRA_UI_BLOCKS)
    txt = raw.decode("utf-8")
    idx = txt.rfind("}")
    assert idx != -1, "Closing brace not found in dscore-ui.gas"
    patched = txt[:idx] + EXTRA_UI_BLOCKS + txt[idx:]
    return patched.encode("utf-8")


def main() -> None:
    t_lang = LazyTank(SRC_LANG)
    t_exp = LazyTank(SRC_EXP)

    files: dict[str, bytes] = {}
    skipped = []
    for k in sorted(t_lang.keys()):
        if k in ("config/dir.lqd20", "language/dir.lqd20"):
            skipped.append(k)
            continue
        if k == "config/global_settings.gas":
            files[k] = make_global_settings(t_exp["config/global_settings.gas"])
        elif k == "language/dscore-text.gas":
            files[k] = patch_dscore_text(t_lang[k])
        elif k == "language/dscore-ui.gas":
            files[k] = patch_dscore_ui(t_lang[k])
        else:
            files[k] = t_lang[k]

    t_lang.close()
    t_exp.close()

    nfiles, nbytes = build_tank_with_priority(
        files,
        OUT_DSRES,
        title="French Language Pack (DS1 MMO)",
        author="Dungeon Siege MMO",
        description="French localization with DS1 MMO Character Abilities, Shared Stash, BuffUI, and LoA tooltips",
        priority=0x1000,
    )

    # Verify round-trip readback
    t_out = LazyTank(OUT_DSRES)
    assert t_out.priority == 0x1000, f"Unexpected priority: {hex(t_out.priority)}"
    assert "config/dir.lqd20" not in t_out
    assert "language/dir.lqd20" not in t_out
    out_txt = t_out["language/dscore-text.gas"].decode("utf-8")
    out_ui = t_out["language/dscore-ui.gas"].decode("utf-8")
    out_gs = t_out["config/global_settings.gas"].decode("utf-8")
    assert "Entaille tourbillonnante" in out_txt
    assert "Coffre partagé" in out_txt
    assert "Égide de renouveau" in out_txt
    assert "[DSX_backpack_ui]" in out_ui
    assert "[BuffUI]" in out_ui
    assert "set_item = 0xff00e8e8;" in out_gs
    assert "name_prefix_first\t\t= false;" in out_gs
    t_out.close()

    h = hashlib.sha256(open(OUT_DSRES, "rb").read()).hexdigest()
    sz = os.path.getsize(OUT_DSRES)
    print(f"Built {OUT_DSRES}")
    print(f"  files={nfiles} (skipped {skipped}), priority=0x1000, size={sz} bytes, sha256={h}")


if __name__ == "__main__":
    main()
