// sharedstash.cpp - Account-wide Shared Stash for Dungeon Siege MMO
#include "sharedstash.h"
#include "characterabilities.h"
#include "areagroups.h"
#include "siegehost.h"
#include "engine.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {

const uint32_t kStashMagic    = 0x53545348; // 'STSH'
const uint32_t kPkt_ReqOpen   = 1;
const uint32_t kPkt_StashInfo = 2;
const uint32_t kPkt_ReqClose  = 3;

#pragma pack(push, 1)
struct StashPacket {
    uint32_t magic;      // kStashMagic
    uint32_t type;       // kPkt_*
    uint32_t heroGoid;
    uint32_t stashGoid;
};
#pragma pack(pop)

struct QueuedStashPacket {
    bool        isServer;
    DWORD       senderDpnid;
    StashPacket pkt;
};

// Engine function pointers
typedef bool (__cdecl* IsServerLocalFn)();
static const auto s_isServerLocal = (IsServerLocalFn)0x00450B04;

typedef float (__thiscall* GetSkillLevelFn)(void*, const char*);
static const auto s_getSkillLevel = (GetSkillLevelFn)0x0047FC6E;

typedef void (__thiscall* PlayVoiceFn)(void*, const char*, bool);
static const auto s_playVoice = (PlayVoiceFn)0x00539D77;

typedef void* (__thiscall* FindPartyMemberFn)(void* uiPartyMgr, uint32_t goid, int* outSlotIdx);
static const auto s_findPartyMember = (FindPartyMemberFn)0x004A4FC5;

typedef void (__thiscall* OpenCharInventoryFn)(void* uiPartyMgr, int slotIdx, char deselectOthers, int unk);
static const auto s_openCharInventory = (OpenCharInventoryFn)0x0049BB63;

typedef void (__thiscall* ShowCharInventoryGridFn)(void* uiPartyMgr, char open, int unk);
static const auto s_showCharInventoryGrid = (ShowCharInventoryGridFn)0x0049C5AC;

typedef int (__thiscall* ToggleSpellbookFn)(void* uiPartyMgr, int open);
static const auto s_toggleSpellbook = (ToggleSpellbookFn)0x0049CB29;

typedef void (__thiscall* CloseSpellbookFn)(void* uiPartyMgr);
static const auto s_closeSpellbook = (CloseSpellbookFn)0x0049D061;

typedef void (__thiscall* ToggleBackpackFn)(void* uiPartyMgr, int open, char unk);
static const auto s_toggleBackpack = (ToggleBackpackFn)0x0049D0F6;

typedef void (__thiscall* SetTextFn)(void*, const eng::gpstring*, bool);
static const auto s_setText = (SetTextFn)0x0047B4C4;

typedef void* (__thiscall* FindGoFn)(void* godb, DWORD goid);
static const auto s_findGo = (FindGoFn)0x00550A6B;

typedef const char* (__thiscall* TemplateNameFn)(void* go);
static const auto s_templateName = (TemplateNameFn)0x005390A3;

typedef void (__thiscall* SMarkGoAndChildrenForDeletionFn)(void* godb, void* go);
static const auto s_sMarkGoAndChildrenForDeletion = (SMarkGoAndChildrenForDeletionFn)0x004715F8;

typedef void (__thiscall* SSetGoldValueFn)(void*, int, char);
static const auto s_setGoldValue = (SSetGoldValueFn)0x00533F7F;

typedef void (__thiscall* CloseConsoleFn)(void*);
static const auto s_closeConsole = (CloseConsoleFn)0x004EF100;

typedef const void* (__thiscall* GetPositionFn)(void* placement);
static const auto s_getPosition = (GetPositionFn)0x00540DFE;

typedef void* (__cdecl* MakeCloneReqFn)();
static const auto s_makeCloneReq = (MakeCloneReqFn)0x005459B2;

typedef void (__thiscall* SetStartingPosFn)(void* req, const void* pos);
static const auto s_setStartingPos = (SetStartingPosFn)0x00544F77;

typedef void (__thiscall* SetForceClientAllowedFn)(void* req, bool allowed);
static const auto s_setForceClientAllowed = (SetForceClientAllowedFn)0x0047BCD1;

typedef uint32_t (__thiscall* SCloneGoFn)(void* godb, const void* req, const char* templateOrPContent);
static const auto s_sCloneGo = (SCloneGoFn)0x0054A356;

typedef void* (__thiscall* RSAddFn)(void* inv, void* go, int loc, int origin, bool autoPlace);
static const auto s_rsAdd = (RSAddFn)0x0057545B;

typedef void (__thiscall* MapFindFn)(void* mapThis, void** outNode, void** keyPtr);
static const auto s_mapFind = (MapFindFn)0x0057F023;

CRITICAL_SECTION g_stashPktCs;
bool g_stashPktCsInit = false;
QueuedStashPacket g_stashPktQueue[32] = {};
int g_stashPktHead = 0;
int g_stashPktTail = 0;
void* g_dp8Client = nullptr;
void* g_dp8Server = nullptr;

bool g_sharedStashActive = false;
bool g_wasInventoryOpen = false;
bool g_pendingOpenStash = false;
volatile bool g_pendingUiTriggerOpen = false;
bool g_eatNextReturnChar = false;
bool g_suppressBackpackSfx = false;
uint32_t g_localStashGoid = 0;
int g_lastTitleMode = 0; // 0 = unset, 1 = Shared Stash, 2 = Backpack
DWORD g_lastTitleUpdate = 0;

struct StashItemRecord {
    std::string template_name;
    std::string variation_name;
    int gold_value{0};
    std::string modifier_prefix_name;
    std::string modifier_suffix_name;
    std::vector<std::pair<std::string, int>> spells;
};

struct AccountStash {
    std::string account;
    uint32_t heroGoid{0};
    uint32_t stashGoid{0};
    void* stashGo{nullptr};
    uint32_t lastHash{0};
    int lastItemCount{-1};
    DWORD lastSavedMs{0};
    std::vector<StashItemRecord> unspawnedItems;
};

std::map<std::string, AccountStash> g_serverStashes; // account -> AccountStash
std::map<DWORD, std::string> g_machToAccount;        // mach/dpnid -> account

inline bool Readable(const void* p, size_t n) {
    if (!p) return false;
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(p, &mbi, sizeof mbi)) return false;
    if (mbi.State != MEM_COMMIT) return false;
    const DWORD ok = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                     PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!(mbi.Protect & ok)) return false;
    if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    return (const char*)p + n <= (const char*)mbi.BaseAddress + mbi.RegionSize;
}

inline std::string GetSafeModifierString(void* container, int offset) {
    if (!container || !Readable(container, offset + 4)) return "";
    void* ptr = *(void**)((char*)container + offset);
    if (!ptr) return "";

    auto isAsciiStr = [](const char* s) -> bool {
        if (!s || !Readable(s, 1)) return false;
        int len = 0;
        while (len < 64) {
            if (!Readable(s + len, 1)) return false;
            char c = s[len];
            if (c == '\0') return len > 0;
            if ((unsigned char)c < 32 || (unsigned char)c > 126) return false;
            len++;
        }
        return false;
    };

    // Format A: direct char* (where ptr itself is char*)
    if (isAsciiStr((char*)ptr)) {
        return std::string((char*)ptr);
    }

    // Format B: gpstring* (where *ptr is char* m_pData)
    if (Readable(ptr, 4)) {
        char* inner = *(char**)ptr;
        if (inner && isAsciiStr(inner)) {
            return std::string(inner);
        }
    }

    return "";
}

inline void* ResolveGo(uint32_t goid) {
    if (!goid || goid == *(uint32_t*)0x007ADC88) return nullptr;
    void* godb = *(void**)0x007ACF4C;
    return (godb && Readable(godb, 0x340)) ? s_findGo(godb, goid) : nullptr;
}

inline void* GetLocalScreenHero() {
    // 1. Try Server::GetScreenHero
    void* srv = *(void**)0x007ACF70;
    if (srv && Readable(srv, 0x20)) {
        typedef void* (__thiscall* GetScreenHeroFn)(void*);
        void* hero = ((GetScreenHeroFn)0x00570565)(srv);
        if (hero && Readable(hero, 0x80)) return hero;
    }
    // 2. Fallback to UIPartyManager selected party member
    void* uiPartyMgr = *(void**)0x007ACF90;
    if (uiPartyMgr && Readable(uiPartyMgr, 0x60)) {
        int idx = *(int*)((char*)uiPartyMgr + 0x50);
        if (idx >= 0 && idx < 8) {
            void* member = *(void**)((char*)uiPartyMgr + idx * 4);
            if (member && Readable(member, 0x90)) {
                uint32_t heroGoid = *(uint32_t*)((char*)member + 0x80);
                void* hero = ResolveGo(heroGoid);
                if (hero && Readable(hero, 0x80)) return hero;
            }
        }
    }
    return nullptr;
}

int GetInventoryDbLocation(void* inv, void* itemGo) {
    if (!inv || !itemGo || !Readable(inv, 0x80)) return 0x11;
    void* head = *(void**)((char*)inv + 0x68);
    if (!head || !Readable(head, 0x14)) return 0x11;
    void* node = head;
    s_mapFind((char*)inv + 0x64, &node, &itemGo);
    if (node && node != head && Readable(node, 0x14) && *(void**)((char*)node + 0x0C) == itemGo) {
        return *(int*)((char*)node + 0x10);
    }
    return 0x11;
}

void SetInventoryDbLocation(void* inv, void* itemGo, int loc) {
    if (!inv || !itemGo || !Readable(inv, 0x80)) return;
    void* head = *(void**)((char*)inv + 0x68);
    if (!head || !Readable(head, 0x14)) return;
    void* node = head;
    s_mapFind((char*)inv + 0x64, &node, &itemGo);
    if (node && node != head && Readable(node, 0x14) && *(void**)((char*)node + 0x0C) == itemGo) {
        *(int*)((char*)node + 0x10) = loc;
    }
}

void ZeroStashGoFootprint(void* heroInv, void* stashGo) {
    if (!stashGo || !Readable(stashGo, 0x80)) return;
    void* gui = *(void**)((char*)stashGo + 0x28);
    if (gui && Readable(gui, 0x30)) {
        *(int*)((char*)gui + 0x18) = 0; // m_InventoryWidth = 0
        *(int*)((char*)gui + 0x1C) = 0; // m_InventoryHeight = 0
    }
    if (heroInv && Readable(heroInv, 0x90)) {
        // Count how many actual visible backpacks the hero owns (excluding stashGo and any il_invalid/deleting backpacks)
        int realBackpacks = 0;
        void* ownerGo = *(void**)((char*)heroInv + 0x04);
        if (ownerGo && Readable(ownerGo, 0x90)) {
            void** b = *(void***)((char*)ownerGo + 0x88);
            void** e = *(void***)((char*)ownerGo + 0x8C);
            if (b && e && e >= b && (size_t)(e - b) <= 4096) {
                for (void** it = b; it != e; ++it) {
                    void* child = *it;
                    if (!child || child == stashGo || !Readable(child, 0x98)) continue;
                    if ((*((unsigned char*)child + 0x96) & 8) != 0) continue; // marked for deletion
                    void* childInv = *(void**)((char*)child + 0x2C);
                    if (childInv && Readable(childInv, 0x90) && *((unsigned char*)childInv + 0x86) != 0) {
                        int loc = GetInventoryDbLocation(heroInv, child);
                        if (loc == 0x11 /*il_invalid*/) {
                            void* cgui = *(void**)((char*)child + 0x28);
                            if (cgui && Readable(cgui, 0x30)) {
                                *(int*)((char*)cgui + 0x18) = 0;
                                *(int*)((char*)cgui + 0x1C) = 0;
                            }
                            continue;
                        }
                        realBackpacks++;
                    }
                }
            }
        }
        *(int*)((char*)heroInv + 0x88) = realBackpacks;
    }
}

void* FindHeroStashGo(void* inv) {
    if (!inv || !Readable(inv, 0x80)) return nullptr;
    void* heroGo = *(void**)((char*)inv + 0x04);
    if (!heroGo || !Readable(heroGo, 0x90)) return nullptr;
    uint32_t heroGoid = *(uint32_t*)((char*)heroGo + 0x4C);

    // 1. Check server stashes
    for (const auto& kv : g_serverStashes) {
        if (kv.second.heroGoid == heroGoid) {
            void* stashGo = ResolveGo(kv.second.stashGoid);
            if (stashGo && Readable(stashGo, 0x80)) return stashGo;
        }
    }

    // 2. Check client stash
    if (g_localStashGoid != 0) {
        void* stashGo = ResolveGo(g_localStashGoid);
        if (stashGo && Readable(stashGo, 0x80)) {
            void** b = *(void***)((char*)heroGo + 0x88);
            void** e = *(void***)((char*)heroGo + 0x8C);
            if (b && e && e > b && (size_t)(e - b) <= 4096) {
                for (void** it = b; it != e; ++it) {
                    if (*it == stashGo) return stashGo;
                }
            }
        }
    }

    // 3. Search hero's children for dsx_backpack_empty at il_invalid
    void** b = *(void***)((char*)heroGo + 0x88);
    void** e = *(void***)((char*)heroGo + 0x8C);
    if (b && e && e > b && (size_t)(e - b) <= 4096) {
        for (void** it = b; it != e; ++it) {
            void* child = *it;
            if (!child || !Readable(child, 0x98)) continue;
            if ((*((unsigned char*)child + 0x96) & 8) != 0) continue;
            const char* tmpl = s_templateName(child);
            if (tmpl && _stricmp(tmpl, "dsx_backpack_empty") == 0) {
                void* gui = *(void**)((char*)child + 0x28);
                int invW = (gui && Readable(gui, 0x30)) ? *(int*)((char*)gui + 0x18) : -1;
                int loc = GetInventoryDbLocation(inv, child);
                if (loc == 0x11 /*il_invalid*/ || invW == 0) {
                    return child;
                }
            }
        }
    }
    return nullptr;
}

float GetHeroUberLevel(void* hero) {
    if (!hero || !Readable(hero, 0x80)) return 0.0f;

    float uber = 0.0f;

    // Check GoActor skills belonging strictly to this specific hero (never shared across characters)
    void* actor = *(void**)((char*)hero + 0x00);
    if (actor && Readable(actor, 0x40)) {
        float m  = s_getSkillLevel(actor, "melee");
        float r  = s_getSkillLevel(actor, "ranged");
        float nm = s_getSkillLevel(actor, "nature magic");
        float cm = s_getSkillLevel(actor, "combat magic");
        float maxCombat = (std::max)({m, r, nm, cm});
        if (maxCombat > uber) uber = maxCombat;

        float u1 = s_getSkillLevel(actor, "uber");
        if (u1 > uber) uber = u1;
        float u2 = s_getSkillLevel(actor, "Uber");
        if (u2 > uber) uber = u2;

        char* sb = *(char**)((char*)actor + 0x18);
        char* se = *(char**)((char*)actor + 0x1C);
        if (sb && se && se >= sb && (size_t)(se - sb) <= 0x1000) {
            for (char* s = sb; s + 0x34 <= se; s += 0x48) {
                if (!Readable(s, 0x38)) break;
                const char* nm_str = *(char**)s;
                if (nm_str && Readable(nm_str, 4)) {
                    float lvl = *(float*)(s + 0x30);
                    if (lvl > uber && lvl < 1000.0f) {
                        if (_stricmp(nm_str, "Uber") == 0 || _stricmp(nm_str, "melee") == 0 ||
                            _stricmp(nm_str, "ranged") == 0 || _stricmp(nm_str, "nature magic") == 0 ||
                            _stricmp(nm_str, "combat magic") == 0) {
                            uber = lvl;
                        }
                    }
                }
            }
        }
    }

    return uber;
}

bool IsHeroInTown(void* hero, unsigned* outLoc = nullptr, unsigned* outGroup = nullptr) {
    if (outLoc) *outLoc = 0;
    if (outGroup) *outGroup = 0;

    // Town area groups 1..8 apply to Utraean Peninsula (multiplayer_world)
    if (void* wm = eng::WorldMap_Singleton()) {
        if (Readable(wm, 0x10)) {
            const char* mapName = eng::GpC(wm, 4);
            if (mapName && *mapName && _stricmp(mapName, "multiplayer_world") != 0) {
                return false;
            }
        }
    }

    void* pl = nullptr;
    void* cur = hero;
    for (int depth = 0; depth < 4 && cur && Readable(cur, 0x80); ++depth) {
        void* candidate = *(void**)((char*)cur + 0x78);
        if (candidate && Readable(candidate, 0x100) && eng::Player_IsValid(candidate)) {
            pl = candidate;
            break;
        }
        void* next = *(void**)((char*)cur + 0x6C);
        if (!next || next == cur) break;
        cur = next;
    }

    if (!pl && Cfg().role != Role::Server) {
        void* srv = *(void**)0x007ACF70;
        if (srv && Readable(srv, 0x20)) {
            void* localPl = eng::Server_GetLocalHumanPlayer(srv);
            if (localPl && Readable(localPl, 0x100) && eng::Player_IsValid(localPl)) {
                pl = localPl;
            }
        }
    }

    if (!pl) return false;

    unsigned loc = *(unsigned*)((char*)pl + 0xF4);
    unsigned grp = areagroups::ForLocation(loc);
    if (outLoc) *outLoc = loc;
    if (outGroup) *outGroup = grp;
    return areagroups::IsTownLocation(loc);
}

void PrintGameChat(const char* text) {
    if (!text || !*text) return;
    if (!ChatFix_AllowGameMessage(text)) return;
    void* uiMp = *(void**)0x007ACF94;
    if (!uiMp || !Readable(uiMp, 0x20)) return;

    eng::GpStr narrow(text);
    struct GpWStr {
        wchar_t* p{nullptr};
        char alloc{0};
        ~GpWStr() {
            if (p) {
                typedef void(__thiscall* DtorFn)(void*);
                ((DtorFn)0x00402FD9)(this);
            }
        }
    } wide;

    typedef void*(__cdecl* NarrowToWideFn)(void* out, const void* in, int codePage);
    ((NarrowToWideFn)0x0041257B)(&wide, &narrow.s, 0);

    typedef void(__thiscall* ChatFn)(void* thisPtr, const void* str);
    ((ChatFn)0x0048D2AA)(uiMp, &wide);
}

static const wchar_t* GetEditBoxWide(void* box, int& outLen) {
    outLen = 0;
    if (!box) return L"";
    const wchar_t* p = *(const wchar_t**)((const char*)box + 0x1A8);
    if (!p) return L"";
    int len = *(const int*)((const char*)p - 10);
    if (len < 0) len = 0;
    outLen = len;
    return p;
}

std::string SanitizeFilename(const std::string& s) {
    std::string out;
    for (char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
            out.push_back((char)tolower(c));
        }
    }
    return out.empty() ? "default" : out;
}

inline bool IsFrenchLocale() {
    typedef uint16_t (__cdecl* GetLangFn)();
    return (((GetLangFn)0x0042219F)() & 0x3FF) == 0x0C; // LANG_FRENCH (0x040C)
}

inline const char* StashTitleText() {
    return IsFrenchLocale() ? "Coffre partag\xE9" : "Shared Stash";
}

inline const char* BackpackTitleText() {
    return IsFrenchLocale() ? "Sac \xE0 dos" : "Backpack";
}

void SetStashUIText(const char* text) {
    void* w = eng::FindWindow("text_backpack", "DSX_backpack_ui");
    if (w && Readable(w, 0x1C0)) {
        eng::GpStr g(text);
        s_setText(w, &g.s, false);
    }
}

bool IsInventoryOpen() {
    void* uiPartyMgr = *(void**)0x007ACF90;
    if (!uiPartyMgr || !Readable(uiPartyMgr, 0x60)) return false;
    bool charVis = eng::InterfaceVisible("character");
    bool gridOpen = (*((char*)uiPartyMgr + 0x5F) != 0);
    return charVis && gridOpen;
}

void PlaySpellBookSfx() {
    if (Cfg().role == Role::Server) return;
    static DWORD s_lastPlayed = 0;
    DWORD now = GetTickCount();
    if (now - s_lastPlayed < 80) return;
    s_lastPlayed = now;

    void* soundMgr = *(void**)0x007ACFD8;
    if (!soundMgr || !Readable(soundMgr, 0x180)) return;
    eng::GpStr soundName("s_e_gui_spell_book");
    typedef int (__thiscall* PlaySampleFn)(void* mgr, const eng::gpstring* name, int p1, int p2, int p3);
    ((PlaySampleFn)0x0063AD8B)(soundMgr, &soundName.s, 0, 1, 0);
}

void OpenClientInventoryForStash(void* hero) {
    if (!hero || !Readable(hero, 0x80)) return;
    void* uiPartyMgr = *(void**)0x007ACF90;
    if (!uiPartyMgr || !Readable(uiPartyMgr, 0x1E8)) return;

    uint32_t heroGoid = *(uint32_t*)((char*)hero + 0x4C);
    int slotIdx = 0;
    void* partySlot = s_findPartyMember(uiPartyMgr, heroGoid, &slotIdx);
    if (!partySlot || !Readable(partySlot, 0x90)) {
        slotIdx = *(int*)((char*)uiPartyMgr + 0x50);
        if (slotIdx < 0 || slotIdx >= 8) slotIdx = 0;
        partySlot = *(void**)((char*)uiPartyMgr + slotIdx * 4);
    }

    // 1. Open character + inventory panel if not already open.
    //    Only zero partySlot+1 (spellbook) / partySlot+2 (backpack) BEFORE s_openCharInventory
    //    when "character" is closed so s_openCharInventory doesn't auto-reopen an old window.
    //    Never zero partySlot+1 while "spell" is open, because CloseSpellbook (0x0049D061) and
    //    ToggleSpellbook(0) (0x0049CCF1) check partySlot+1 != 0 before hiding "spell"!
    if (!eng::InterfaceVisible("character")) {
        if (partySlot && Readable(partySlot, 0x90)) {
            *((char*)partySlot + 0) = 1; // inventory grid open
            *((char*)partySlot + 3) = 1; // character paperdoll open
            if (!eng::InterfaceVisible("spell")) {
                *((char*)partySlot + 1) = 0; // spellbook closed
            }
            if (!g_sharedStashActive && !eng::InterfaceVisible("DSX_backpack_ui")) {
                *((char*)partySlot + 2) = 0; // regular backpack closed
            }
        }
        s_openCharInventory(uiPartyMgr, slotIdx, 1, 0);
    } else {
        if (partySlot && Readable(partySlot, 0x90)) {
            *((char*)partySlot + 0) = 1; // inventory grid open
            *((char*)partySlot + 3) = 1; // character paperdoll open
        }
        // Ensure the inventory gridbox is expanded if only the paperdoll was open
        if (*((char*)uiPartyMgr + 0x5F) == 0) {
            s_showCharInventoryGrid(uiPartyMgr, 1, 0);
        }
    }

    // 2. Replace spellbook if open (matching ToggleBackpack(1, 0) at 0x0049D179 -> CloseSpellbook 0x0049D061)
    if (eng::InterfaceVisible("spell") || (partySlot && Readable(partySlot, 0x10) && *((char*)partySlot + 1) != 0)) {
        void* heroInv = *(void**)((char*)hero + 0x2C);
        bool hadOpenSpellbookGo = (heroInv && Readable(heroInv, 0xB0) && *(void**)((char*)heroInv + 0xA0) != nullptr);
        if (partySlot && Readable(partySlot, 0x10)) {
            *((char*)partySlot + 1) = 1; // ensure ToggleSpellbook(0) runs its full close path (0x0049CCF1)
        }
        s_closeSpellbook(uiPartyMgr);
        if (eng::InterfaceVisible("spell") || (partySlot && Readable(partySlot, 0x10) && *((char*)partySlot + 1) != 0)) {
            if (partySlot && Readable(partySlot, 0x10)) {
                *((char*)partySlot + 1) = 1;
            }
            s_toggleSpellbook(uiPartyMgr, 0);
        }
        if (eng::InterfaceVisible("spell")) {
            eng::HideInterface("spell");
        }
        if (partySlot && Readable(partySlot, 0x10)) {
            *((char*)partySlot + 1) = 0;
        }
        *(uint32_t*)((char*)uiPartyMgr + 0x1DC) = *(uint32_t*)0x007ADC88;
        if (heroInv && Readable(heroInv, 0xB0)) {
            *(void**)((char*)heroInv + 0xA0) = nullptr;
        }
        if (hadOpenSpellbookGo) {
            g_suppressBackpackSfx = true;
        }
    }

    // 3. Replace regular backpack if open
    if (!g_sharedStashActive && eng::InterfaceVisible("DSX_backpack_ui")) {
        bool prev = g_suppressBackpackSfx;
        g_suppressBackpackSfx = true;
        s_toggleBackpack(uiPartyMgr, 0, 1);
        g_suppressBackpackSfx = prev;
    }
}

void SendStashPacketToServer(uint32_t heroGoid, uint32_t type);

void OpenClientStashUI(void* hero, void* stashGo) {
    if (!hero || !stashGo || !Readable(hero, 0x80) || !Readable(stashGo, 0x80)) return;
    if (GetHeroUberLevel(hero) <= 30.0f) return;
    if (!IsHeroInTown(hero)) return;
    void* heroInv = *(void**)((char*)hero + 0x2C);
    void* uiPartyMgr = *(void**)0x007ACF90;
    if (!heroInv || !uiPartyMgr || !Readable(heroInv, 0xB0) || !Readable(uiPartyMgr, 0x1E8)) return;

    OpenClientInventoryForStash(hero);

    ZeroStashGoFootprint(heroInv, stashGo);
    SetInventoryDbLocation(heroInv, stashGo, 0x15 /*il_main*/);

    void* stashInv = *(void**)((char*)stashGo + 0x2C);
    if (stashInv && Readable(stashInv, 0x90)) {
        *((char*)stashInv + 0x86) = 1;
    }
    *(void**)((char*)heroInv + 0xA4) = stashGo;
    g_sharedStashActive = true;
    s_toggleBackpack(uiPartyMgr, 1, 0);
    g_suppressBackpackSfx = false;
    SetStashUIText(StashTitleText());

    g_wasInventoryOpen = true;
    g_pendingOpenStash = false;
    g_pendingUiTriggerOpen = false;
    g_lastTitleMode = 1;
    g_lastTitleUpdate = GetTickCount();
    Log("SharedStash: opened stash UI on client (stashGoid=0x%08lX)", *(uint32_t*)((char*)stashGo + 0x4C));
}

void CleanupClientStashUI() {
    void* hero = GetLocalScreenHero();
    void* stashGo = ResolveGo(g_localStashGoid);
    void* uiPartyMgr = *(void**)0x007ACF90;

    if (g_sharedStashActive && hero && Readable(hero, 0x80)) {
        uint32_t heroGoid = *(uint32_t*)((char*)hero + 0x4C);
        SendStashPacketToServer(heroGoid, kPkt_ReqClose);
    }

    if (hero && Readable(hero, 0x80)) {
        void* heroInv = *(void**)((char*)hero + 0x2C);
        if (heroInv && Readable(heroInv, 0xB0)) {
            if (stashGo) {
                SetInventoryDbLocation(heroInv, stashGo, 0x11 /*il_invalid*/);
                ZeroStashGoFootprint(heroInv, stashGo);
                void* stashInv = *(void**)((char*)stashGo + 0x2C);
                if (stashInv && Readable(stashInv, 0x90)) {
                    *((char*)stashInv + 0x86) = 0;
                }
            }
            if (*(void**)((char*)heroInv + 0xA4) == stashGo) {
                *(void**)((char*)heroInv + 0xA4) = nullptr;
                if (uiPartyMgr && Readable(uiPartyMgr, 0x60)) {
                    int idx = *(int*)((char*)uiPartyMgr + 0x50);
                    if (idx >= 0 && idx < 8) {
                        void* partySlot = *(void**)((char*)uiPartyMgr + idx * 4);
                        if (partySlot && Readable(partySlot, 0x10)) {
                            *((char*)partySlot + 2) = 0;
                        }
                    }
                }
            }
        }
    }

    SetStashUIText(BackpackTitleText());
    g_lastTitleMode = 2;
    g_sharedStashActive = false;
    g_wasInventoryOpen = false;
}

void SendStashPacketToServer(uint32_t heroGoid, uint32_t type) {
    void* dpClient = g_dp8Client;
    if (!dpClient || !Readable(dpClient, 4)) {
        Log("SharedStash: SendStashPacketToServer failed (g_dp8Client is null)");
        return;
    }
    void** vtbl = *(void***)dpClient;
    if (!vtbl || !Readable(vtbl, 9 * sizeof(void*))) return;

    StashPacket pkt{};
    pkt.magic     = kStashMagic;
    pkt.type      = type;
    pkt.heroGoid  = heroGoid;
    pkt.stashGoid = g_localStashGoid;

    struct DpnBufferDesc {
        DWORD size;
        BYTE* data;
    } desc = { sizeof(pkt), (BYTE*)&pkt };

    DWORD asyncHandle = 0;
    typedef HRESULT(WINAPI* SendFn)(void*, const DpnBufferDesc*, DWORD, DWORD, void*, DWORD*, DWORD);
    HRESULT hr = ((SendFn)vtbl[8])(dpClient, &desc, 1, 0, nullptr, &asyncHandle, 0x08 /*DPNSEND_GUARANTEED*/);
    Log("SharedStash: SendStashPacketToServer hero=0x%08lX type=%u -> hr=0x%08lX", heroGoid, type, hr);
}

void SendStashPacketToClient(DWORD senderDpnid, uint32_t heroGoid, uint32_t stashGoid) {
    void* dpServer = g_dp8Server;
    if (!dpServer || !Readable(dpServer, 4)) {
        Log("SharedStash: SendStashPacketToClient failed (g_dp8Server is null)");
        return;
    }
    void** vtbl = *(void***)dpServer;
    if (!vtbl || !Readable(vtbl, 15 * sizeof(void*))) return;

    StashPacket pkt{};
    pkt.magic     = kStashMagic;
    pkt.type      = kPkt_StashInfo;
    pkt.heroGoid  = heroGoid;
    pkt.stashGoid = stashGoid;

    struct DpnBufferDesc {
        DWORD size;
        BYTE* data;
    } desc = { sizeof(pkt), (BYTE*)&pkt };

    DWORD asyncHandle = 0;
    typedef HRESULT(WINAPI* SendToFn)(void*, DWORD, const DpnBufferDesc*, DWORD, DWORD, void*, DWORD*, DWORD);
    HRESULT hr = ((SendToFn)vtbl[14])(dpServer, senderDpnid, &desc, 1, 0, nullptr, &asyncHandle, 0x08 /*DPNSEND_GUARANTEED*/);
    Log("SharedStash: SendStashPacketToClient dpnid=0x%08lX hero=0x%08lX stash=0x%08lX -> hr=0x%08lX",
        senderDpnid, heroGoid, stashGoid, hr);
}

void* CloneAndAddItemOnServer(void* ownerGo, void* inv, const char* tmplOrPContent, int loc, bool autoPlace) {
    if (!ownerGo || !inv || !tmplOrPContent || !*tmplOrPContent) return nullptr;
    void* godb = *(void**)0x007ACF4C;
    void* placement = *(void**)((char*)ownerGo + 0x40);
    if (!godb || !placement || !Readable(placement, 0x30)) return nullptr;

    const void* pos = s_getPosition(placement);
    if (!pos) return nullptr;

    void* req = s_makeCloneReq();
    if (!req) return nullptr;
    s_setStartingPos(req, pos);
    s_setForceClientAllowed(req, true);

    unsigned char ownerAllClients = (*((unsigned char*)ownerGo + 0x94) >> 1) & 1;
    unsigned char& reqByte30 = *((unsigned char*)req + 0x30);
    reqByte30 = (unsigned char)((reqByte30 & 0xEF) | (ownerAllClients << 4));

    uint32_t invalidGoid = *(uint32_t*)0x007ADC88;
    uint32_t newGoid = s_sCloneGo(godb, req, tmplOrPContent);
    if ((!newGoid || newGoid == invalidGoid) && tmplOrPContent[0] == '#') {
        Log("SharedStash: SCloneGo failed for pcontent '%s', falling back to base template", tmplOrPContent);
        std::string pureTmpl = tmplOrPContent + 1;
        size_t delim = pureTmpl.find_first_of(":/");
        if (delim != std::string::npos) {
            pureTmpl = pureTmpl.substr(0, delim);
        }
        newGoid = s_sCloneGo(godb, req, pureTmpl.c_str());
    }
    if (!newGoid || newGoid == invalidGoid) {
        Log("SharedStash: clone failed for '%s'", tmplOrPContent);
        return nullptr;
    }

    void* newGo = ResolveGo(newGoid);
    if (!newGo) {
        Log("SharedStash: failed to resolve goid 0x%08lX for '%s'", newGoid, tmplOrPContent);
        return nullptr;
    }

    s_rsAdd(inv, newGo, loc, 2 /*AO_COMMANDS*/, autoPlace);
    return newGo;
}

std::string GetStashFilePath(const std::string& account) {
    CreateDirectoryA("stash", nullptr);
    return "stash/" + SanitizeFilename(account) + ".gas";
}

// -------------------------------------------------------------------------------------------------
// Cross-server Stash Sync via Central Portal
// -------------------------------------------------------------------------------------------------
enum class SyncTaskType {
    Download,
    Upload
};

struct SyncTask {
    SyncTaskType type;
    std::string account;
    std::string data;
};

static CRITICAL_SECTION g_syncCs;
static bool g_syncCsInit = false;
static HANDLE g_syncEvent = NULL;
static HANDLE g_syncThread = NULL;
static volatile bool g_syncStop = false;
static std::vector<SyncTask> g_syncQueue;
static std::string g_activeSyncAccount;
static std::set<std::string> g_syncedAccounts;

static bool ParseUrl(const std::string& url, std::string& host, std::string& port) {
    if (url.empty()) return false;
    std::string s = url;
    if (s.rfind("http://", 0) == 0) {
        s = s.substr(7);
    }
    size_t slash = s.find('/');
    if (slash != std::string::npos) {
        s = s.substr(0, slash);
    }
    size_t colon = s.find(':');
    if (colon != std::string::npos) {
        host = s.substr(0, colon);
        port = s.substr(colon + 1);
    } else {
        host = s;
        port = "80";
    }
    return !host.empty();
}

static bool PortalHttpRequest(const char* method, const std::string& pathAndQuery, const std::string& body, std::string& outBody, int& outStatus) {
    outStatus = 0;
    outBody.clear();
    if (Cfg().portalHubUrl.empty() || Cfg().portalShardId.empty() || Cfg().portalShardKey.empty()) {
        return false;
    }
    std::string host, port;
    if (!ParseUrl(Cfg().portalHubUrl, host, port)) {
        return false;
    }

    struct addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) {
        Log("SharedStash: getaddrinfo failed for %s:%s", host.c_str(), port.c_str());
        return false;
    }

    SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == INVALID_SOCKET) {
        freeaddrinfo(res);
        return false;
    }

    DWORD timeoutMs = 5000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeoutMs, sizeof(timeoutMs));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeoutMs, sizeof(timeoutMs));

    if (connect(s, res->ai_addr, (int)res->ai_addrlen) != 0) {
        Log("SharedStash: connect failed to %s:%s", host.c_str(), port.c_str());
        closesocket(s);
        freeaddrinfo(res);
        return false;
    }
    freeaddrinfo(res);

    std::string req = std::string(method) + " " + pathAndQuery + " HTTP/1.1\r\n"
                    + "Host: " + host + ":" + port + "\r\n"
                    + "X-Shard-Id: " + Cfg().portalShardId + "\r\n"
                    + "X-Shard-Key: " + Cfg().portalShardKey + "\r\n"
                    + "Connection: close\r\n";
    if (!body.empty() || strcmp(method, "PUT") == 0) {
        req += "Content-Type: text/plain; charset=utf-8\r\n";
        req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    }
    req += "\r\n";
    if (!body.empty()) {
        req += body;
    }

    int sent = send(s, req.data(), (int)req.size(), 0);
    if (sent <= 0) {
        closesocket(s);
        return false;
    }

    std::string resp;
    char buf[4096];
    int n = 0;
    while ((n = recv(s, buf, sizeof(buf), 0)) > 0) {
        resp.append(buf, n);
    }
    closesocket(s);

    if (resp.size() < 12) return false;
    size_t space = resp.find(' ');
    if (space == std::string::npos || space + 3 >= resp.size()) return false;
    outStatus = atoi(resp.c_str() + space + 1);

    size_t headerEnd = resp.find("\r\n\r\n");
    if (headerEnd != std::string::npos) {
        outBody = resp.substr(headerEnd + 4);
    }
    return true;
}

static bool SyncStashFromCentral(const std::string& account) {
    if (Cfg().role != Role::Server) return false;
    if (Cfg().portalHubUrl.empty()) return false;

    std::string pathAndQuery = "/api/shard/stash?account=" + SanitizeFilename(account);
    std::string outBody;
    int status = 0;
    bool ok = PortalHttpRequest("GET", pathAndQuery, "", outBody, status);
    if (!ok) {
        Log("SharedStash: failed to reach central portal to fetch stash for account '%s'", account.c_str());
        return false;
    }
    if (status == 200) {
        std::string filePath = GetStashFilePath(account);
        FILE* f = fopen(filePath.c_str(), "wb");
        if (f) {
            fwrite(outBody.data(), 1, outBody.size(), f);
            fclose(f);
            Log("SharedStash: downloaded latest stash for account '%s' (%zu bytes) from central portal",
                account.c_str(), outBody.size());
            return true;
        }
    } else if (status == 404) {
        Log("SharedStash: no stash on central portal for account '%s' (new/empty stash)", account.c_str());
        return true;
    } else {
        Log("SharedStash: central portal returned HTTP %d for account '%s'", status, account.c_str());
    }
    return false;
}

static bool UploadStashToCentral(const std::string& account, const std::string& data) {
    if (Cfg().role != Role::Server) return false;
    if (Cfg().portalHubUrl.empty()) return false;

    std::string pathAndQuery = "/api/shard/stash?account=" + SanitizeFilename(account);
    std::string outBody;
    int status = 0;
    bool ok = PortalHttpRequest("PUT", pathAndQuery, data, outBody, status);
    if (ok && status == 200) {
        Log("SharedStash: uploaded stash for account '%s' (%zu bytes) to central portal", account.c_str(), data.size());
        return true;
    } else {
        Log("SharedStash: failed to upload stash for account '%s' to central portal (status=%d, ok=%d)",
            account.c_str(), status, (int)ok);
        return false;
    }
}

static DWORD WINAPI StashSyncWorkerThread(LPVOID) {
    while (!g_syncStop) {
        WaitForSingleObject(g_syncEvent, 1000);
        if (g_syncStop) break;

        SyncTask task{};
        bool hasTask = false;

        EnterCriticalSection(&g_syncCs);
        if (!g_syncQueue.empty()) {
            task = g_syncQueue.front();
            g_syncQueue.erase(g_syncQueue.begin());
            g_activeSyncAccount = task.account;
            hasTask = true;
        }
        LeaveCriticalSection(&g_syncCs);

        if (hasTask) {
            if (task.type == SyncTaskType::Download) {
                SyncStashFromCentral(task.account);
                EnterCriticalSection(&g_syncCs);
                g_syncedAccounts.insert(task.account);
                LeaveCriticalSection(&g_syncCs);
            } else if (task.type == SyncTaskType::Upload) {
                UploadStashToCentral(task.account, task.data);
            }

            EnterCriticalSection(&g_syncCs);
            g_activeSyncAccount.clear();
            LeaveCriticalSection(&g_syncCs);
        }
    }
    return 0;
}

static void QueueStashDownload(const std::string& account) {
    if (Cfg().role != Role::Server || Cfg().portalHubUrl.empty()) return;
    EnterCriticalSection(&g_syncCs);
    bool exists = false;
    for (const auto& item : g_syncQueue) {
        if (item.account == account) {
            exists = true;
            break;
        }
    }
    if (!exists) {
        g_syncQueue.push_back({ SyncTaskType::Download, account, "" });
    }
    LeaveCriticalSection(&g_syncCs);
    SetEvent(g_syncEvent);
}

static void QueueStashUpload(const std::string& account, const std::string& content) {
    if (Cfg().role != Role::Server || Cfg().portalHubUrl.empty()) return;
    EnterCriticalSection(&g_syncCs);
    bool replaced = false;
    for (auto& item : g_syncQueue) {
        if (item.type == SyncTaskType::Upload && item.account == account) {
            item.data = content;
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        g_syncQueue.push_back({ SyncTaskType::Upload, account, content });
    }
    LeaveCriticalSection(&g_syncCs);
    SetEvent(g_syncEvent);
}

static void FlushAccountUpload(const std::string& account, DWORD maxWaitMs) {
    if (Cfg().role != Role::Server || Cfg().portalHubUrl.empty()) return;
    SetEvent(g_syncEvent);
    DWORD start = GetTickCount();
    while (GetTickCount() - start < maxWaitMs) {
        bool pending = false;
        EnterCriticalSection(&g_syncCs);
        for (const auto& item : g_syncQueue) {
            if (item.type == SyncTaskType::Upload && item.account == account) {
                pending = true;
                break;
            }
        }
        if (g_activeSyncAccount == account) pending = true;
        LeaveCriticalSection(&g_syncCs);

        if (!pending) break;
        Sleep(20);
    }
}

uint32_t ComputeStashHash(void* stashGo) {
    if (!stashGo || !Readable(stashGo, 0x90)) return 0;
    void** b = *(void***)((char*)stashGo + 0x88);
    void** e = *(void***)((char*)stashGo + 0x8C);
    if (!b || !e || e < b || (size_t)(e - b) > 4096) return 0;

    uint32_t h = 0x811C9DC5;
    for (void** it = b; it != e; ++it) {
        void* item = *it;
        if (!item || !Readable(item, 0x90)) continue;
        uint32_t goid = *(uint32_t*)((char*)item + 0x4C);
        h = (h ^ goid) * 0x01000193;
        void* aspect = *(void**)((char*)item + 0x04);
        if (aspect && Readable(aspect, 0x60)) {
            uint32_t gv = (uint32_t)*(int*)((char*)aspect + 0x4C);
            h = (h ^ gv) * 0x01000193;
        }
        void** cb = *(void***)((char*)item + 0x88);
        void** ce = *(void***)((char*)item + 0x8C);
        if (cb && ce && ce > cb && (size_t)(ce - cb) <= 256) {
            for (void** cit = cb; cit != ce; ++cit) {
                void* child = *cit;
                if (!child || !Readable(child, 0x80)) continue;
                uint32_t cgoid = *(uint32_t*)((char*)child + 0x4C);
                h = (h ^ cgoid) * 0x01000193;
            }
        }
    }
    return h;
}

bool IsValidHeroStashPair(void* hero, void* stashGo) {
    if (!hero || !stashGo || hero == stashGo) return false;
    if (!Readable(hero, 0x98) || !Readable(stashGo, 0x98)) return false;
    if ((*((unsigned char*)hero + 0x96) & 8) != 0) return false; // hero marked for deletion
    if ((*((unsigned char*)stashGo + 0x96) & 8) != 0) return false; // stashGo marked for deletion
    if (*(void**)hero == nullptr) return false; // hero must have GoActor
    if (*(void**)((char*)stashGo + 0x6C) != hero) return false; // stashGo->m_Parent must equal hero
    const char* tmpl = s_templateName(stashGo);
    if (!tmpl || _stricmp(tmpl, "dsx_backpack_empty") != 0) return false;
    void* heroInv = *(void**)((char*)hero + 0x2C);
    if (!heroInv || !Readable(heroInv, 0x90)) return false;
    int loc = GetInventoryDbLocation(heroInv, stashGo);
    if (loc != 0x11 && loc != 0x15) return false;
    return true;
}

void SaveStashToFile(const std::string& account, void* stashGo) {
    if (account.empty() || !stashGo || !Readable(stashGo, 0x98)) return;
    void* parentHero = *(void**)((char*)stashGo + 0x6C);
    if (!IsValidHeroStashPair(parentHero, stashGo)) {
        const char* tmpl = s_templateName(stashGo);
        Log("SharedStash: REFUSED SaveStashToFile for account '%s' - stashGo %p (goid=0x%08lX tmpl='%s' parent=%p) failed hero/stash validation",
            account.c_str(), stashGo, *(uint32_t*)((char*)stashGo + 0x4C), tmpl ? tmpl : "?", parentHero);
        return;
    }
    std::string path = GetStashFilePath(account);
    FILE* f = fopen(path.c_str(), "w");
    if (!f) {
        Log("SharedStash: failed to open %s for write", path.c_str());
        return;
    }

    fprintf(f, "[stash]\n{\n\taccount = \"%s\";\n\t[items]\n\t{\n", account.c_str());

    void** b = *(void***)((char*)stashGo + 0x88);
    void** e = *(void***)((char*)stashGo + 0x8C);
    int idx = 0;
    if (b && e && e > b && (size_t)(e - b) <= 4096) {
        for (void** it = b; it != e; ++it) {
            void* item = *it;
            if (!item || !Readable(item, 0x98)) continue;
            if ((*((unsigned char*)item + 0x96) & 8) != 0) continue;
            const char* tmpl = s_templateName(item);
            if (!tmpl || !*tmpl) continue;

            // Do not store gold (Go::m_pGold is at +0x24) or backpacks
            bool isGold = (*(void**)((char*)item + 0x24) != nullptr) || (_stricmp(tmpl, "gold") == 0);
            if (isGold) continue;
            void* bpInv = *(void**)((char*)item + 0x2C);
            if (bpInv && Readable(bpInv, 0x90) && *((unsigned char*)bpInv + 0x86) != 0) continue;

            void* gui = *(void**)((char*)item + 0x28);
            std::string varName = GetSafeModifierString(gui, 0x2C);

            int gv = 0;
            void* aspect = *(void**)((char*)item + 0x04);
            if (aspect && Readable(aspect, 0x60)) {
                gv = *(int*)((char*)aspect + 0x4C);
            }

            std::string pfx;
            std::string sfx;
            void* magic = *(void**)((char*)item + 0x30);
            if (magic && Readable(magic, 0x40)) {
                pfx = GetSafeModifierString(magic, 0x24);
                sfx = GetSafeModifierString(magic, 0x28);
            }

            fprintf(f, "\t\t[%d]\n\t\t{\n", idx++);
            fprintf(f, "\t\t\ttemplate_name = \"%s\";\n", tmpl);
            if (!varName.empty()) fprintf(f, "\t\t\tvariation_name = \"%s\";\n", varName.c_str());
            if (gv > 0) fprintf(f, "\t\t\tgold_value = %d;\n", gv);
            if (!pfx.empty()) fprintf(f, "\t\t\tmodifier_prefix_name = \"%s\";\n", pfx.c_str());
            if (!sfx.empty()) fprintf(f, "\t\t\tmodifier_suffix_name = \"%s\";\n", sfx.c_str());

            if (!pfx.empty() || !sfx.empty()) {
                Log("SharedStash: saved enchanted item '%s' pfx='%s' sfx='%s' var='%s'",
                    tmpl, pfx.c_str(), sfx.c_str(), varName.c_str());
            }

            // Persist any child spells if this item is a spellbook
            void** cb = *(void***)((char*)item + 0x88);
            void** ce = *(void***)((char*)item + 0x8C);
            void* itemInv = *(void**)((char*)item + 0x2C);
            if (cb && ce && ce > cb && (size_t)(ce - cb) <= 64 && itemInv && Readable(itemInv, 0x80)) {
                int sIdx = 0;
                for (void** cit = cb; cit != ce; ++cit) {
                    void* childSpell = *cit;
                    if (!childSpell || !Readable(childSpell, 0x80)) continue;
                    const char* sTmpl = s_templateName(childSpell);
                    if (!sTmpl || !*sTmpl) continue;
                    int sLoc = GetInventoryDbLocation(itemInv, childSpell);
                    fprintf(f, "\t\t\tspell_%d = \"%s:%d\";\n", sIdx++, sTmpl, sLoc);
                }
            }

            fprintf(f, "\t\t}\n");
        }
    }

    auto stIt = g_serverStashes.find(account);
    if (stIt != g_serverStashes.end()) {
        for (const auto& itemRec : stIt->second.unspawnedItems) {
            fprintf(f, "\t\t[%d]\n\t\t{\n", idx++);
            fprintf(f, "\t\t\ttemplate_name = \"%s\";\n", itemRec.template_name.c_str());
            if (!itemRec.variation_name.empty()) fprintf(f, "\t\t\tvariation_name = \"%s\";\n", itemRec.variation_name.c_str());
            if (itemRec.gold_value > 0) fprintf(f, "\t\t\tgold_value = %d;\n", itemRec.gold_value);
            if (!itemRec.modifier_prefix_name.empty()) fprintf(f, "\t\t\tmodifier_prefix_name = \"%s\";\n", itemRec.modifier_prefix_name.c_str());
            if (!itemRec.modifier_suffix_name.empty()) fprintf(f, "\t\t\tmodifier_suffix_name = \"%s\";\n", itemRec.modifier_suffix_name.c_str());
            int spIdx = 0;
            for (const auto& sp : itemRec.spells) {
                if (sp.second > 0) {
                    fprintf(f, "\t\t\tspell_%d = \"%s:%d\";\n", spIdx++, sp.first.c_str(), sp.second);
                } else {
                    fprintf(f, "\t\t\tspell_%d = \"%s\";\n", spIdx++, sp.first.c_str());
                }
            }
            fprintf(f, "\t\t}\n");
        }
    }

    fprintf(f, "\t}\n}\n");
    fclose(f);
    Log("SharedStash: saved %d item(s) to %s", idx, path.c_str());

    // Read back saved content and queue upload to central portal
    if (Cfg().role == Role::Server && !Cfg().portalHubUrl.empty()) {
        std::string content;
        FILE* rf = fopen(path.c_str(), "rb");
        if (rf) {
            fseek(rf, 0, SEEK_END);
            long sz = ftell(rf);
            fseek(rf, 0, SEEK_SET);
            if (sz > 0 && sz < 10 * 1024 * 1024) {
                content.resize(sz);
                fread(&content[0], 1, sz, rf);
            }
            fclose(rf);
        }
        if (!content.empty()) {
            QueueStashUpload(account, content);
        }
    }
}

void LoadStashFromFile(const std::string& account, void* hero, void* stashGo) {
    if (account.empty() || !hero || !stashGo || !Readable(stashGo, 0x90)) return;

    if (Cfg().role == Role::Server && !Cfg().portalHubUrl.empty()) {
        bool needWait = false;
        EnterCriticalSection(&g_syncCs);
        for (const auto& item : g_syncQueue) {
            if (item.type == SyncTaskType::Download && item.account == account) {
                needWait = true;
                break;
            }
        }
        if (!needWait && g_activeSyncAccount == account) needWait = true;
        LeaveCriticalSection(&g_syncCs);

        if (needWait) {
            DWORD start = GetTickCount();
            while (GetTickCount() - start < 1000) {
                Sleep(20);
                bool done = true;
                EnterCriticalSection(&g_syncCs);
                for (const auto& item : g_syncQueue) {
                    if (item.type == SyncTaskType::Download && item.account == account) {
                        done = false;
                        break;
                    }
                }
                if (g_activeSyncAccount == account) done = false;
                LeaveCriticalSection(&g_syncCs);
                if (done) break;
            }
        } else {
            bool synced = false;
            EnterCriticalSection(&g_syncCs);
            synced = (g_syncedAccounts.find(account) != g_syncedAccounts.end());
            LeaveCriticalSection(&g_syncCs);
            if (!synced) {
                SyncStashFromCentral(account);
                EnterCriticalSection(&g_syncCs);
                g_syncedAccounts.insert(account);
                LeaveCriticalSection(&g_syncCs);
            }
        }
    }

    std::string path = GetStashFilePath(account);
    FILE* f = fopen(path.c_str(), "r");
    if (!f) {
        Log("SharedStash: no existing stash file at %s (starting empty)", path.c_str());
        return;
    }

    void* stashInv = *(void**)((char*)stashGo + 0x2C);
    if (!stashInv || !Readable(stashInv, 0xA0)) {
        fclose(f);
        return;
    }

    g_serverStashes[account].unspawnedItems.clear();

    char line[256];
    std::string currentTmpl, varName, pfx, sfx;
    std::vector<std::pair<std::string, int>> spells;
    int gv = 0;
    int loaded = 0;

    while (fgets(line, sizeof(line), f)) {
        char* p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "template_name", 13) == 0) {
            char* q = strchr(p, '"');
            if (q) { char* r = strchr(q + 1, '"'); if (r) { *r = '\0'; currentTmpl = q + 1; } }
        } else if (strncmp(p, "variation_name", 14) == 0) {
            char* q = strchr(p, '"');
            if (q) { char* r = strchr(q + 1, '"'); if (r) { *r = '\0'; varName = q + 1; } }
        } else if (strncmp(p, "gold_value", 10) == 0) {
            char* eq = strchr(p, '=');
            if (eq) gv = atoi(eq + 1);
        } else if (strncmp(p, "modifier_prefix_name", 20) == 0) {
            char* q = strchr(p, '"');
            if (q) { char* r = strchr(q + 1, '"'); if (r) { *r = '\0'; pfx = q + 1; } }
        } else if (strncmp(p, "modifier_suffix_name", 20) == 0) {
            char* q = strchr(p, '"');
            if (q) { char* r = strchr(q + 1, '"'); if (r) { *r = '\0'; sfx = q + 1; } }
        } else if (strncmp(p, "spell_", 6) == 0) {
            char* q = strchr(p, '"');
            if (q) {
                char* r = strchr(q + 1, '"');
                if (r) {
                    *r = '\0';
                    char* colon = strchr(q + 1, ':');
                    if (colon) {
                        *colon = '\0';
                        spells.push_back({ std::string(q + 1), atoi(colon + 1) });
                    } else {
                        spells.push_back({ std::string(q + 1), 0 });
                    }
                }
            }
        } else if (*p == '}' && !currentTmpl.empty()) {
            if (_stricmp(currentTmpl.c_str(), "gold") != 0) {
                std::string cloneStr;
                if (!varName.empty() || !pfx.empty() || !sfx.empty()) {
                    cloneStr = "#" + currentTmpl;
                    if (!varName.empty()) cloneStr += ":" + varName;
                    if (!pfx.empty()) cloneStr += "/+" + pfx;
                    if (!sfx.empty()) cloneStr += "/+" + sfx;
                    if (pfx.empty() && sfx.empty()) cloneStr += "/-no_mod";
                } else {
                    cloneStr = currentTmpl;
                }

                if (!pfx.empty() || !sfx.empty() || !varName.empty()) {
                    Log("SharedStash: loading item '%s'", cloneStr.c_str());
                }

                void* newItem = CloneAndAddItemOnServer(hero, stashInv, cloneStr.c_str(), 0x15 /*il_main*/, true /*autoPlace*/);
                if (newItem && Readable(newItem, 0x80)) {
                    if (gv > 0) {
                        void* aspect = *(void**)((char*)newItem + 0x04);
                        if (aspect && Readable(aspect, 0x60)) {
                            s_setGoldValue(aspect, gv, 1);
                        }
                    }
                    if (!spells.empty()) {
                        void* itemInv = *(void**)((char*)newItem + 0x2C);
                        if (itemInv && Readable(itemInv, 0x80)) {
                            for (const auto& sp : spells) {
                                int loc = (sp.second >= 0 && sp.second < 12) ? sp.second : 0;
                                CloneAndAddItemOnServer(hero, itemInv, sp.first.c_str(), loc, false);
                            }
                        }
                    }
                    loaded++;
                } else {
                    Log("SharedStash: failed to spawn item '%s', preserving in unspawnedItems list", cloneStr.c_str());
                    auto& st = g_serverStashes[account];
                    st.unspawnedItems.push_back({ currentTmpl, varName, gv, pfx, sfx, spells });
                }
            }
            currentTmpl.clear();
            varName.clear();
            pfx.clear();
            sfx.clear();
            spells.clear();
            gv = 0;
        }
    }
    fclose(f);
    Log("SharedStash: loaded %d item(s) from %s", loaded, path.c_str());
}

void* GetOrCreateServerStash(const std::string& account, void* hero) {
    if (account.empty() || !hero || !Readable(hero, 0x80)) return nullptr;
    float uberLevel = GetHeroUberLevel(hero);
    if (uberLevel <= 30.0f) {
        Log("SharedStash: GetOrCreateServerStash denied for account '%s' hero 0x%08lX (uberLevel=%.1f <= 30.0)",
            account.c_str(), *(uint32_t*)((char*)hero + 0x4C), uberLevel);
        return nullptr;
    }
    uint32_t currentHeroGoid = *(uint32_t*)((char*)hero + 0x4C);
    void* godb = *(void**)0x007ACF4C;

    auto it = g_serverStashes.find(account);
    if (it != g_serverStashes.end()) {
        void* resolvedStash = ResolveGo(it->second.stashGoid);
        void* oldHero = ResolveGo(it->second.heroGoid);
        if (it->second.heroGoid == currentHeroGoid && IsValidHeroStashPair(hero, resolvedStash)) {
            it->second.stashGo = resolvedStash;
            return resolvedStash;
        }
        // Different hero or invalid stashGo - persist only if still a valid hero/stash pair
        if (IsValidHeroStashPair(oldHero, resolvedStash)) {
            SaveStashToFile(account, resolvedStash);
            if (godb && Readable(godb, 0x340)) {
                s_sMarkGoAndChildrenForDeletion(godb, resolvedStash);
            }
        }
        g_serverStashes.erase(it);
    }

    void* heroInv = *(void**)((char*)hero + 0x2C);
    if (!heroInv || !Readable(heroInv, 0x90)) return nullptr;

    // Clean up any leftover il_invalid (0x11) dsx_backpack_empty imported from an old .dsparty save
    if (godb && Readable(godb, 0x340) && Readable(hero, 0x90)) {
        void** hb = *(void***)((char*)hero + 0x88);
        void** he = *(void***)((char*)hero + 0x8C);
        if (hb && he && he > hb && (size_t)(he - hb) <= 4096) {
            std::vector<void*> toDelete;
            for (void** hit = hb; hit != he; ++hit) {
                void* child = *hit;
                if (!child || !Readable(child, 0x98)) continue;
                if ((*((unsigned char*)child + 0x96) & 8) != 0) continue;
                const char* tmpl = s_templateName(child);
                if (tmpl && _stricmp(tmpl, "dsx_backpack_empty") == 0) {
                    int loc = GetInventoryDbLocation(heroInv, child);
                    if (loc == 0x11 /*il_invalid*/) {
                        toDelete.push_back(child);
                    }
                }
            }
            for (void* oldGhost : toDelete) {
                uint32_t oldGoid = *(uint32_t*)((char*)oldGhost + 0x4C);
                s_sMarkGoAndChildrenForDeletion(godb, oldGhost);
                Log("SharedStash: removed leftover il_invalid backpack 0x%08lX from hero 0x%08lX", oldGoid, currentHeroGoid);
            }
        }
    }

    // Clone and attach stashGo to heroInv at 0x11 (il_invalid) with autoPlace=false
    void* stashGo = CloneAndAddItemOnServer(hero, heroInv, "dsx_backpack_empty", 0x11 /*il_invalid*/, false /*autoPlace*/);
    if (!stashGo) {
        Log("SharedStash: failed to create stashGo for account '%s'", account.c_str());
        return nullptr;
    }

    ZeroStashGoFootprint(heroInv, stashGo);
    SetInventoryDbLocation(heroInv, stashGo, 0x11 /*il_invalid*/);

    uint32_t stashGoid = *(uint32_t*)((char*)stashGo + 0x4C);

    AccountStash st{};
    st.account     = account;
    st.heroGoid    = currentHeroGoid;
    st.stashGoid   = stashGoid;
    st.stashGo     = stashGo;
    st.lastSavedMs = GetTickCount();

    // Populate with saved items
    LoadStashFromFile(account, hero, stashGo);
    ZeroStashGoFootprint(heroInv, stashGo);

    // Ensure stashInv has a valid gridbox on local host / singleplayer
    if (hero == GetLocalScreenHero()) {
        void* stashInv = *(void**)((char*)stashGo + 0x2C);
        if (stashInv && Readable(stashInv, 0xA0)) {
            if (*(void**)((char*)stashInv + 0x98) == nullptr) {
                typedef void(__thiscall* CreateGridboxFn)(void*);
                ((CreateGridboxFn)0x00579B0A)(stashInv);
            }
        }
    }

    // Initial item count & hash
    void** ib = *(void***)((char*)stashGo + 0x88);
    void** ie = *(void***)((char*)stashGo + 0x8C);
    st.lastItemCount = (ib && ie && ie >= ib) ? (int)(ie - ib) : 0;
    st.lastHash      = ComputeStashHash(stashGo);

    g_serverStashes[account] = st;
    Log("SharedStash: initialized server stash (goid 0x%08lX) for account '%s' (hero 0x%08lX)",
        stashGoid, account.c_str(), currentHeroGoid);

    return stashGo;
}

} // namespace

bool SharedStash_IsStashGo(void* itemGo) {
    if (!itemGo || !Readable(itemGo, 0x80)) return false;
    uint32_t goid = *(uint32_t*)((char*)itemGo + 0x4C);
    if (g_localStashGoid != 0 && goid == g_localStashGoid) return true;
    for (const auto& kv : g_serverStashes) {
        if (kv.second.stashGoid == goid || kv.second.stashGo == itemGo) {
            return true;
        }
    }
    const char* tmpl = s_templateName(itemGo);
    if (tmpl && _stricmp(tmpl, "dsx_backpack_empty") == 0) {
        void* gui = *(void**)((char*)itemGo + 0x28);
        int invW = (gui && Readable(gui, 0x30)) ? *(int*)((char*)gui + 0x18) : -1;
        if (invW == 0) {
            return true;
        }
    }
    return false;
}

// -------------------------------------------------------------------------------------------------
// Prevent stashGo (or any il_invalid/zero-footprint dsx_backpack_empty) from being saved to .dsparty
// -------------------------------------------------------------------------------------------------
extern "C" char __fastcall Orig_GoInventory_XferEntry(void* inv, void* unused_edx, void* persist, void* node);
__asm__(
    ".text\n"
    ".globl _Orig_GoInventory_XferEntry\n"
    ".globl @Orig_GoInventory_XferEntry@16\n"
    "_Orig_GoInventory_XferEntry:\n"
    "@Orig_GoInventory_XferEntry@16:\n"
    "  pushl %ebp\n"
    "  movl %esp, %ebp\n"
    "  subl $0x60, %esp\n"
    "  movl $0x0057A778, %eax\n"
    "  jmp *%eax\n"
);

extern "C" char __fastcall Hook_GoInventory_XferEntry(void* inv, void* unused_edx, void* persist, void* node) {
    if (node && Readable(node, 0x14)) {
        void* itemGo = *(void**)((char*)node + 0x0C);
        int loc = *(int*)((char*)node + 0x10);
        if (itemGo && Readable(itemGo, 0x80)) {
            uint32_t goid = *(uint32_t*)((char*)itemGo + 0x4C);
            if (g_localStashGoid != 0 && goid == g_localStashGoid) {
                return 1;
            }
            for (const auto& kv : g_serverStashes) {
                if (kv.second.stashGoid == goid) {
                    return 1;
                }
            }
            const char* tmpl = s_templateName(itemGo);
            if (tmpl && _stricmp(tmpl, "dsx_backpack_empty") == 0) {
                void* gui = *(void**)((char*)itemGo + 0x28);
                int invW = (gui && Readable(gui, 0x30)) ? *(int*)((char*)gui + 0x18) : -1;
                if (loc == 0x11 /*il_invalid*/ || invW == 0) {
                    return 1;
                }
            }
        }
    }
    return Orig_GoInventory_XferEntry(inv, unused_edx, persist, node);
}

// -------------------------------------------------------------------------------------------------
// Spellbook SFX for Opening/Closing Backpack and Shared Stash (only while inventory is already open)
// -------------------------------------------------------------------------------------------------
extern "C" void __fastcall Orig_UIPartyManager_ToggleBackpack(void* uiPartyMgr, void* unused_edx, int open, char unk);
__asm__(
    ".text\n"
    ".globl _Orig_UIPartyManager_ToggleBackpack\n"
    ".globl @Orig_UIPartyManager_ToggleBackpack@16\n"
    "_Orig_UIPartyManager_ToggleBackpack:\n"
    "@Orig_UIPartyManager_ToggleBackpack@16:\n"
    "  pushl %ebp\n"
    "  movl %esp, %ebp\n"
    "  subl $0x20, %esp\n"
    "  movl $0x0049D0FC, %eax\n"
    "  jmp *%eax\n"
);

extern "C" void __fastcall Hook_UIPartyManager_ToggleBackpack(void* uiPartyMgr, void* unused_edx, int open, char unk) {
    void* retAddr = __builtin_return_address(0);

    bool wasInvOpen = IsInventoryOpen();
    bool wasStashOpen = g_sharedStashActive && eng::InterfaceVisible("DSX_backpack_ui");

    if (g_sharedStashActive) {
        void* hero = GetLocalScreenHero();
        void* stashGo = ResolveGo(g_localStashGoid);
        void* heroInv = (hero && Readable(hero, 0x80)) ? *(void**)((char*)hero + 0x2C) : nullptr;
        void* selectedBpGo = (heroInv && Readable(heroInv, 0xB0)) ? *(void**)((char*)heroInv + 0xA4) : nullptr;

        if (open != 0) {
            if (stashGo && heroInv && selectedBpGo == stashGo) {
                // Ensure stash container state is ready before reopening DSX_backpack_ui (e.g. alongside Character Inventory at 0x0049C1FC)
                ZeroStashGoFootprint(heroInv, stashGo);
                SetInventoryDbLocation(heroInv, stashGo, 0x15 /*il_main*/);
                void* stashInv = *(void**)((char*)stashGo + 0x2C);
                if (stashInv && Readable(stashInv, 0x90)) {
                    *((char*)stashInv + 0x86) = 1;
                }
                if (!wasStashOpen && !s_isServerLocal()) {
                    SendStashPacketToServer(*(uint32_t*)((char*)hero + 0x4C), kPkt_ReqOpen);
                }
            } else if (selectedBpGo != stashGo) {
                // Player opened a regular backpack instead of Shared Stash
                CleanupClientStashUI();
            }
        }
    }

    bool suppress = g_suppressBackpackSfx || 
                    (open == 0 && unk == 0) || 
                    (retAddr == (void*)0x0049CC17) ||
                    (retAddr == (void*)0x0049C1FC);

    Orig_UIPartyManager_ToggleBackpack(uiPartyMgr, unused_edx, open, unk);

    if (g_sharedStashActive) {
        if (open != 0) {
            SetStashUIText(StashTitleText());
            g_lastTitleMode = 1;
            g_lastTitleUpdate = GetTickCount();
        } else if (unk != 0) {
            // Explicitly closed Shared Stash window (e.g. 'X' button on DSX_backpack_ui, or replaced by Spell Book / Backpack)
            if (!suppress && wasStashOpen) {
                PlaySpellBookSfx();
            }
            CleanupClientStashUI();
            return;
        } else {
            // Closed alongside Character Inventory (open == 0 && unk == 0):
            // Hide stashGo at 0x11 and notify server it is closed so 'Z' loot ignores closed stash,
            // while keeping selectedBpGo/partySlot set so reopening Character Inventory reopens Shared Stash.
            void* hero = GetLocalScreenHero();
            void* stashGo = ResolveGo(g_localStashGoid);
            if (hero && stashGo && Readable(hero, 0x80)) {
                void* heroInv = *(void**)((char*)hero + 0x2C);
                if (heroInv && Readable(heroInv, 0xB0)) {
                    SetInventoryDbLocation(heroInv, stashGo, 0x11 /*il_invalid*/);
                    ZeroStashGoFootprint(heroInv, stashGo);
                    *(void**)((char*)heroInv + 0xA4) = stashGo;
                }
                void* stashInv = *(void**)((char*)stashGo + 0x2C);
                if (stashInv && Readable(stashInv, 0x90)) {
                    *((char*)stashInv + 0x86) = 0;
                }
                if (wasStashOpen && !s_isServerLocal()) {
                    SendStashPacketToServer(*(uint32_t*)((char*)hero + 0x4C), kPkt_ReqClose);
                }
            }
            if (uiPartyMgr && Readable(uiPartyMgr, 0x60)) {
                int slotIdx = *(int*)((char*)uiPartyMgr + 0x50);
                if (slotIdx >= 0 && slotIdx < 8) {
                    void* partySlot = *(void**)((char*)uiPartyMgr + slotIdx * 4);
                    if (partySlot && Readable(partySlot, 0x10)) {
                        *((char*)partySlot + 2) = 1;
                    }
                }
            }
        }
    }

    if (!suppress && ((wasInvOpen && IsInventoryOpen()) || (wasStashOpen && open == 0))) {
        PlaySpellBookSfx();
    }
}

// -------------------------------------------------------------------------------------------------
// Unique & Rare Item Color Fix (preserve gold/yellow text for pcontent_special_type)
// -------------------------------------------------------------------------------------------------
extern "C" const eng::gpstring* __fastcall Orig_GoGui_GetToolTipColorName(void* goGui);
__asm__(
    ".text\n"
    ".globl _Orig_GoGui_GetToolTipColorName\n"
    ".globl @Orig_GoGui_GetToolTipColorName@4\n"
    "_Orig_GoGui_GetToolTipColorName:\n"
    "@Orig_GoGui_GetToolTipColorName@4:\n"
    "  testb $1, 0x007AF400\n"
    "  pushl $0x00541E5F\n"
    "  ret\n"
);

extern "C" const eng::gpstring* __fastcall Hook_GoGui_GetToolTipColorName(void* goGui, void* unused_edx) {
    const eng::gpstring* res = Orig_GoGui_GetToolTipColorName(goGui);
    if (res && res->p && *res->p) {
        return res;
    }
    if (goGui && Readable(goGui, 8)) {
        void* go = *(void**)((char*)goGui + 4);
        if (go && Readable(go, 0x80)) {
            typedef const eng::gpstring* (__thiscall* GetComponentStringFn)(void* go, const char* comp, const char* prop);
            static const auto s_getCompStr = (GetComponentStringFn)0x0047C0F9;
            const eng::gpstring* special = s_getCompStr(go, "common", "pcontent_special_type");
            if (special && special->p && *special->p) {
                return special;
            }
        }
    }
    return res;
}

// -------------------------------------------------------------------------------------------------
// Backpack in Shared Stash rejection message fix ("inside Shared Stash" instead of "inside another backpack")
// -------------------------------------------------------------------------------------------------
static const char* kMsgBpInBp           = "$MSG$You may not place a backpack inside another backpack.\n";
static const char* kMsgBpInStash        = "$MSG$You may not place a backpack inside Shared Stash.\n";
static const char* kMsgOneOrMoreInBp    = "$MSG$One or more items were placed in a backpack.\n";
static const char* kMsgOneOrMoreInStash = "$MSG$One or more items were placed in Shared Stash.\n";
static const char* kMsgItemInBp         = "$MSG$The item was placed in a backpack.";
static const char* kMsgItemInStash      = "$MSG$The item was placed in Shared Stash.";
static const char* kMsgWontFitBp        = "$MSG$This item will not fit in this backpack.\n";
static const char* kMsgWontFitStash     = "$MSG$This item will not fit in Shared Stash.\n";

static const char* kMsgBpInBp_Fr           = "$MSG$Vous ne pouvez pas placer un sac \xE0 dos dans un autre sac \xE0 dos.\n";
static const char* kMsgBpInStash_Fr        = "$MSG$Vous ne pouvez pas placer un sac \xE0 dos dans le coffre partag\xE9.\n";
static const char* kMsgOneOrMoreInBp_Fr    = "$MSG$Un ou plusieurs objets ont \xE9t\xE9 plac\xE9s dans un sac \xE0 dos.\n";
static const char* kMsgOneOrMoreInStash_Fr = "$MSG$Un ou plusieurs objets ont \xE9t\xE9 plac\xE9s dans le coffre partag\xE9.\n";
static const char* kMsgItemInBp_Fr         = "$MSG$L'objet a \xE9t\xE9 plac\xE9 dans un sac \xE0 dos.";
static const char* kMsgItemInStash_Fr      = "$MSG$L'objet a \xE9t\xE9 plac\xE9 dans le coffre partag\xE9.";
static const char* kMsgWontFitBp_Fr        = "$MSG$Cet objet ne rentre pas dans ce sac \xE0 dos.\n";
static const char* kMsgWontFitStash_Fr     = "$MSG$Cet objet ne rentre pas dans le coffre partag\xE9.\n";

static bool IsSharedStashDisplayed() {
    if (!g_sharedStashActive || g_localStashGoid == 0) return false;
    if (!eng::InterfaceVisible("DSX_backpack_ui")) return false;
    void* uiPartyMgr = *(void**)0x007ACF90;
    if (uiPartyMgr && Readable(uiPartyMgr, 0x1E8)) {
        uint32_t activeBpGoid = *(uint32_t*)((char*)uiPartyMgr + 0x1E0);
        if (activeBpGoid == g_localStashGoid) return true;
    }
    void* hero = GetLocalScreenHero();
    if (hero && Readable(hero, 0x80)) {
        void* heroInv = *(void**)((char*)hero + 0x2C);
        void* stashGo = ResolveGo(g_localStashGoid);
        if (heroInv && stashGo && Readable(heroInv, 0xB0) && *(void**)((char*)heroInv + 0xA4) == stashGo) {
            return true;
        }
    }
    return false;
}

extern "C" const char* __cdecl DetermineBackpackMsg_OneOrMore() {
    bool fr = IsFrenchLocale();
    return IsSharedStashDisplayed() ? (fr ? kMsgOneOrMoreInStash_Fr : kMsgOneOrMoreInStash)
                                    : (fr ? kMsgOneOrMoreInBp_Fr    : kMsgOneOrMoreInBp);
}

extern "C" const char* __cdecl DetermineBackpackMsg_ItemPlaced() {
    bool fr = IsFrenchLocale();
    return IsSharedStashDisplayed() ? (fr ? kMsgItemInStash_Fr : kMsgItemInStash)
                                    : (fr ? kMsgItemInBp_Fr    : kMsgItemInBp);
}

extern "C" const char* __cdecl DetermineBackpackMsg_WontFit() {
    bool fr = IsFrenchLocale();
    return IsSharedStashDisplayed() ? (fr ? kMsgWontFitStash_Fr : kMsgWontFitStash)
                                    : (fr ? kMsgWontFitBp_Fr    : kMsgWontFitBp);
}

extern "C" const char* __cdecl DetermineBackpackMsg_Drop(void* param2, void* param3) {
    bool fr = IsFrenchLocale();
    if (g_sharedStashActive && g_localStashGoid != 0) {
        if (param2 && Readable(param2, 0x50)) {
            uint32_t goid2 = *(uint32_t*)((char*)param2 + 0x4C);
            if (goid2 == g_localStashGoid) return fr ? kMsgBpInStash_Fr : kMsgBpInStash;
        }
        if (param3 && Readable(param3, 0x50)) {
            uint32_t goid3 = *(uint32_t*)((char*)param3 + 0x4C);
            if (goid3 == g_localStashGoid) return fr ? kMsgBpInStash_Fr : kMsgBpInStash;
        }
        void* uiPartyMgr = *(void**)0x007ACF90;
        if (uiPartyMgr && Readable(uiPartyMgr, 0x1E8)) {
            uint32_t activeBpGoid = *(uint32_t*)((char*)uiPartyMgr + 0x1E0);
            if (activeBpGoid == g_localStashGoid) return fr ? kMsgBpInStash_Fr : kMsgBpInStash;
        }
    }
    return fr ? kMsgBpInBp_Fr : kMsgBpInBp;
}

extern "C" const char* __cdecl DetermineBackpackMsg_Hover() {
    bool fr = IsFrenchLocale();
    if (g_sharedStashActive && g_localStashGoid != 0) {
        void* uiPartyMgr = *(void**)0x007ACF90;
        if (uiPartyMgr && Readable(uiPartyMgr, 0x1E8)) {
            uint32_t activeBpGoid = *(uint32_t*)((char*)uiPartyMgr + 0x1E0);
            if (activeBpGoid == g_localStashGoid) return fr ? kMsgBpInStash_Fr : kMsgBpInStash;
        }
    }
    return fr ? kMsgBpInBp_Fr : kMsgBpInBp;
}

extern "C" void Hook_PushBackpackMsg_Drop();
__asm__(
    ".text\n"
    ".globl _Hook_PushBackpackMsg_Drop\n"
    "_Hook_PushBackpackMsg_Drop:\n"
    "  pushl 12(%ebp)\n"
    "  pushl 8(%ebp)\n"
    "  call _DetermineBackpackMsg_Drop\n"
    "  addl $8, %esp\n"
    "  pushl %eax\n"
    "  movl $0x00500900, %edx\n"
    "  jmp *%edx\n"
);

extern "C" void Hook_PushBackpackMsg_Hover();
__asm__(
    ".text\n"
    ".globl _Hook_PushBackpackMsg_Hover\n"
    "_Hook_PushBackpackMsg_Hover:\n"
    "  call _DetermineBackpackMsg_Hover\n"
    "  pushl %eax\n"
    "  movl $0x004FF318, %edx\n"
    "  jmp *%edx\n"
);

extern "C" void Hook_PushBackpackMsg_OneOrMore();
__asm__(
    ".text\n"
    ".globl _Hook_PushBackpackMsg_OneOrMore\n"
    "_Hook_PushBackpackMsg_OneOrMore:\n"
    "  call _DetermineBackpackMsg_OneOrMore\n"
    "  pushl %eax\n"
    "  movl $0x005F4AD2, %edx\n"
    "  jmp *%edx\n"
);

extern "C" void Hook_PushBackpackMsg_ItemPlaced();
__asm__(
    ".text\n"
    ".globl _Hook_PushBackpackMsg_ItemPlaced\n"
    "_Hook_PushBackpackMsg_ItemPlaced:\n"
    "  call _DetermineBackpackMsg_ItemPlaced\n"
    "  pushl %eax\n"
    "  movl $0x00575991, %edx\n"
    "  jmp *%edx\n"
);

extern "C" void Hook_PushBackpackMsg_WontFit1();
__asm__(
    ".text\n"
    ".globl _Hook_PushBackpackMsg_WontFit1\n"
    "_Hook_PushBackpackMsg_WontFit1:\n"
    "  call _DetermineBackpackMsg_WontFit\n"
    "  pushl %eax\n"
    "  movl $0x004FF07C, %edx\n"
    "  jmp *%edx\n"
);

extern "C" void Hook_PushBackpackMsg_WontFit2();
__asm__(
    ".text\n"
    ".globl _Hook_PushBackpackMsg_WontFit2\n"
    "_Hook_PushBackpackMsg_WontFit2:\n"
    "  call _DetermineBackpackMsg_WontFit\n"
    "  pushl %eax\n"
    "  movl $0x005009CD, %edx\n"
    "  jmp *%edx\n"
);

// -------------------------------------------------------------------------------------------------
// Fix Ctrl+Click Drop & Drop From Shared Stash
// -------------------------------------------------------------------------------------------------
extern "C" bool __fastcall Orig_GoInventory_ContainsIncludeBackpacks(void* inv, void* unused_edx, void* itemGo);
__asm__(
    ".text\n"
    ".globl _Orig_GoInventory_ContainsIncludeBackpacks\n"
    ".globl @Orig_GoInventory_ContainsIncludeBackpacks@12\n"
    "_Orig_GoInventory_ContainsIncludeBackpacks:\n"
    "@Orig_GoInventory_ContainsIncludeBackpacks@12:\n"
    "  pushl %ebp\n"
    "  movl %esp, %ebp\n"
    "  pushl %ecx\n"
    "  pushl %ecx\n"
    "  pushl %ebx\n"
    "  movl $0x00573762, %eax\n"
    "  jmp *%eax\n"
);

extern "C" bool __fastcall Hook_GoInventory_ContainsIncludeBackpacks(void* inv, void* unused_edx, void* itemGo) {
    if (Orig_GoInventory_ContainsIncludeBackpacks(inv, unused_edx, itemGo)) {
        return true;
    }
    void* stashGo = FindHeroStashGo(inv);
    if (stashGo) {
        void* stashInv = *(void**)((char*)stashGo + 0x2C);
        if (stashInv && Readable(stashInv, 0x80)) {
            typedef bool (__thiscall* ContainsFn)(void*, void*);
            static const auto s_contains = (ContainsFn)0x00573731;
            if (s_contains(stashInv, itemGo)) {
                return true;
            }
        }
    }
    return false;
}

extern "C" bool __fastcall Orig_GoInventory_RemoveFromDbAndPlaceInWorld(void* inv, void* unused_edx, void* itemGo, void* p2, void* p3, void* p4);
__asm__(
    ".text\n"
    ".globl _Orig_GoInventory_RemoveFromDbAndPlaceInWorld\n"
    ".globl @Orig_GoInventory_RemoveFromDbAndPlaceInWorld@24\n"
    "_Orig_GoInventory_RemoveFromDbAndPlaceInWorld:\n"
    "@Orig_GoInventory_RemoveFromDbAndPlaceInWorld@24:\n"
    "  pushl %ebp\n"
    "  movl %esp, %ebp\n"
    "  subl $0x3C, %esp\n"
    "  movl $0x005764F2, %eax\n"
    "  jmp *%eax\n"
);

extern "C" bool __fastcall Hook_GoInventory_RemoveFromDbAndPlaceInWorld(void* inv, void* unused_edx, void* itemGo, void* p2, void* p3, void* p4) {
    if (Orig_GoInventory_RemoveFromDbAndPlaceInWorld(inv, unused_edx, itemGo, p2, p3, p4)) {
        return true;
    }
    void* stashGo = FindHeroStashGo(inv);
    if (stashGo) {
        void* stashInv = *(void**)((char*)stashGo + 0x2C);
        if (stashInv && Readable(stashInv, 0x80)) {
            bool ok = Orig_GoInventory_RemoveFromDbAndPlaceInWorld(stashInv, unused_edx, itemGo, p2, p3, p4);
            if (ok) {
                void* heroGo = *(void**)((char*)inv + 0x04);
                if (heroGo && Readable(heroGo, 0x80)) {
                    uint32_t heroGoid = *(uint32_t*)((char*)heroGo + 0x4C);
                    for (auto& kv : g_serverStashes) {
                        if (kv.second.heroGoid == heroGoid) {
                            kv.second.lastHash = ComputeStashHash(stashGo);
                            void** b = *(void***)((char*)stashGo + 0x88);
                            void** e = *(void***)((char*)stashGo + 0x8C);
                            kv.second.lastItemCount = (b && e && e >= b) ? (int)(e - b) : 0;
                            SaveStashToFile(kv.second.account, stashGo);
                            kv.second.lastSavedMs = GetTickCount();
                            break;
                        }
                    }
                }
                return true;
            }
        }
    }
    return false;
}

// -------------------------------------------------------------------------------------------------
// Prevent Shared Stash backpack from being dropped on player death (0x0057810C in DropItemsFor)
// -------------------------------------------------------------------------------------------------
extern "C" void __fastcall Hook_DropItemsFor_RSRemove(void* heroInv, void* unused_edx, void* itemGo, bool bDelete, int unk) {
    if (SharedStash_IsStashGo(itemGo)) {
        Log("DropItemsFor: intercepted death drop of shared stash %p (goid 0x%08lX) - prevented drop.",
            itemGo, itemGo ? *(uint32_t*)((char*)itemGo + 0x4C) : 0);
        return;
    }
    typedef void(__thiscall* RSRemoveFn)(void*, void*, bool, int);
    ((RSRemoveFn)0x00575F38)(heroInv, itemGo, bDelete, unk);
}

// -------------------------------------------------------------------------------------------------
// Ground Loot Collection ('Z' & Ground Pickup) Stash Exclusion Hooks
// Excludes stashGo from SerializeGridboxesToBitPacker (0x0057B4AF), RSCollectLootMp (0x005F34DB),
// CollectLoot (0x005F386D), SAutoGive (0x00578DDA), and GoInventory::Add backpack overflow (0x005756C2)
// so client/server backpack BitPacker streams never desync and ground loot goes only to inventory/real backpack.
// -------------------------------------------------------------------------------------------------
namespace {
struct HiddenStashEntry {
    void* heroInv;
    void* stashGo;
    void* stashInv;
    int   prevLoc;
    char  prevIsBp;
    int   wasActive;   // heroInv+0xA4 (active backpack) pointed at the stash
};
static int s_hideStashDepth = 0;
static HiddenStashEntry s_hiddenStashes[40] = {};
static int s_hiddenStashCount = 0;

static bool IsStashOpenForHero(void* heroInv, void* stashGo) {
    if (!heroInv || !stashGo || !Readable(heroInv, 0xB0) || !Readable(stashGo, 0x98)) return false;
    if ((*((unsigned char*)stashGo + 0x96) & 8) != 0) return false;
    void* ownerGo = *(void**)((char*)heroInv + 0x04);
    if (!ownerGo || ownerGo == stashGo || !Readable(ownerGo, 0x80)) return false;
    if (GetInventoryDbLocation(heroInv, stashGo) != 0x15 /*il_main*/) return false;
    if (*(void**)((char*)heroInv + 0xA4) != stashGo) return false;
    void* stashInv = *(void**)((char*)stashGo + 0x2C);
    if (!stashInv || !Readable(stashInv, 0xA0) || *((char*)stashInv + 0x86) == 0) return false;
    if (Cfg().role != Role::Server && ownerGo == GetLocalScreenHero()) {
        if (!g_sharedStashActive || !eng::InterfaceVisible("DSX_backpack_ui")) return false;
        if (g_localStashGoid == 0 || stashGo != ResolveGo(g_localStashGoid)) return false;
        if (*(void**)((char*)stashInv + 0x98) == nullptr) {
            void* gb = eng::FindWindow("gridbox_backpack", "DSX_backpack_ui");
            if (gb) {
                *(void**)((char*)stashInv + 0x98) = gb;
            } else {
                return false;
            }
        }
    }
    return true;
}

static void HideSingleStashForLoot(void* heroInv, void* stashGo, bool keepLoc = false) {
    if (!heroInv || !stashGo || s_hiddenStashCount >= 40) return;
    if (!Readable(heroInv, 0xA0) || !Readable(stashGo, 0x98)) return;
    if ((*((unsigned char*)stashGo + 0x96) & 8) != 0) return; // marked for deletion
    void* ownerGo = *(void**)((char*)heroInv + 0x04);
    if (!ownerGo || ownerGo == stashGo || !Readable(ownerGo, 0x80)) return;
    if (*(void**)((char*)ownerGo + 0x2C) != heroInv) return;

    for (int i = 0; i < s_hiddenStashCount; ++i) {
        if (s_hiddenStashes[i].heroInv == heroInv && s_hiddenStashes[i].stashGo == stashGo) {
            return;
        }
    }

    int prevLoc = keepLoc ? 0x11 : GetInventoryDbLocation(heroInv, stashGo);
    void* stashInv = *(void**)((char*)stashGo + 0x2C);
    char prevIsBp = (stashInv && Readable(stashInv, 0x90)) ? *((char*)stashInv + 0x86) : 0;
    int wasActive = (!keepLoc && *(void**)((char*)heroInv + 0xA4) == stashGo) ? 1 : 0;
    if (prevLoc == 0x11 /*il_invalid*/ && prevIsBp == 0 && !wasActive) return;

    s_hiddenStashes[s_hiddenStashCount++] = { heroInv, stashGo, stashInv, prevLoc, prevIsBp, wasActive };
    if (wasActive) {
        *(void**)((char*)heroInv + 0xA4) = nullptr;
    }
    if (!keepLoc && prevLoc != 0x11) {
        SetInventoryDbLocation(heroInv, stashGo, 0x11 /*il_invalid*/);
    }
    if (prevIsBp != 0 && stashInv && Readable(stashInv, 0x90)) {
        *((char*)stashInv + 0x86) = 0;
    }
}

static void HandleHeroStashForLoot(void* heroInv, void* stashGo, bool hideEvenIfOpen) {
    if (!heroInv || !stashGo || !Readable(heroInv, 0xB0) || !Readable(stashGo, 0x98)) return;
    if (!hideEvenIfOpen && IsStashOpenForHero(heroInv, stashGo)) {
        // Shared Stash is currently OPEN for this hero: keep stashGo active at 0x15 (+0x86 = 1),
        // and temporarily mask any OTHER backpack in heroInv (+0x86 = 0) so client and server
        // serialize/unpack the exact same single 8x12 pack (stashGo) and overflow goes into stashGo.
        ZeroStashGoFootprint(heroInv, stashGo);
        void* ownerGo = *(void**)((char*)heroInv + 0x04);
        if (ownerGo && Readable(ownerGo, 0x90)) {
            void** b = *(void***)((char*)ownerGo + 0x88);
            void** e = *(void***)((char*)ownerGo + 0x8C);
            if (b && e && e > b && (size_t)(e - b) <= 4096) {
                for (void** it = b; it != e; ++it) {
                    void* child = *it;
                    if (!child || child == stashGo || !Readable(child, 0x98)) continue;
                    if ((*((unsigned char*)child + 0x96) & 8) != 0) continue;
                    void* childInv = *(void**)((char*)child + 0x2C);
                    if (childInv && Readable(childInv, 0x90) && *((char*)childInv + 0x86) != 0) {
                        HideSingleStashForLoot(heroInv, child, true /*keepLoc*/);
                    }
                }
            }
        }
    } else {
        HideSingleStashForLoot(heroInv, stashGo, false);
    }
}

struct ScopedHideStashesForLoot {
    bool enabled;
    explicit ScopedHideStashesForLoot(void* extraInv = nullptr, bool enable = true, bool hideEvenIfOpen = false) : enabled(enable) {
        if (!enabled) return;
        if (s_hideStashDepth++ == 0) {
            s_hiddenStashCount = 0;

            if (g_localStashGoid != 0) {
                void* stashGo = ResolveGo(g_localStashGoid);
                if (stashGo && Readable(stashGo, 0x80)) {
                    void* hero = GetLocalScreenHero();
                    if (hero && Readable(hero, 0x80)) {
                        HandleHeroStashForLoot(*(void**)((char*)hero + 0x2C), stashGo, hideEvenIfOpen);
                    }
                    void* parentGo = *(void**)((char*)stashGo + 0x6C);
                    if (parentGo && parentGo != stashGo && Readable(parentGo, 0x80)) {
                        HandleHeroStashForLoot(*(void**)((char*)parentGo + 0x2C), stashGo, hideEvenIfOpen);
                    }
                }
            }

            for (const auto& kv : g_serverStashes) {
                void* stashGo = ResolveGo(kv.second.stashGoid);
                if (stashGo && Readable(stashGo, 0x80)) {
                    void* hero = ResolveGo(kv.second.heroGoid);
                    if (hero && Readable(hero, 0x80)) {
                        HandleHeroStashForLoot(*(void**)((char*)hero + 0x2C), stashGo, hideEvenIfOpen);
                    }
                    void* parentGo = *(void**)((char*)stashGo + 0x6C);
                    if (parentGo && parentGo != stashGo && Readable(parentGo, 0x80)) {
                        HandleHeroStashForLoot(*(void**)((char*)parentGo + 0x2C), stashGo, hideEvenIfOpen);
                    }
                }
            }

            if (extraInv && Readable(extraInv, 0xA0)) {
                void* extraStash = FindHeroStashGo(extraInv);
                if (extraStash) {
                    HandleHeroStashForLoot(extraInv, extraStash, hideEvenIfOpen);
                }
            }
        }
    }

    ~ScopedHideStashesForLoot() {
        if (!enabled) return;
        if (--s_hideStashDepth == 0) {
            for (int i = s_hiddenStashCount - 1; i >= 0; --i) {
                const HiddenStashEntry& e = s_hiddenStashes[i];
                if (e.heroInv && e.stashGo && Readable(e.heroInv, 0xA0) && Readable(e.stashGo, 0x98) &&
                    (*((unsigned char*)e.stashGo + 0x96) & 8) == 0) {
                    if (e.prevLoc != 0x11) {
                        SetInventoryDbLocation(e.heroInv, e.stashGo, e.prevLoc);
                    }
                    if (e.prevIsBp != 0 && e.stashInv && Readable(e.stashInv, 0x90)) {
                        *((char*)e.stashInv + 0x86) = e.prevIsBp;
                    }
                    if (e.wasActive && *(void**)((char*)e.heroInv + 0xA4) == nullptr) {
                        *(void**)((char*)e.heroInv + 0xA4) = e.stashGo;
                    }
                }
            }
            s_hiddenStashCount = 0;
        }
    }
};
} // namespace

extern "C" void __fastcall Orig_GoInventory_SerializeGridboxes(void* inv, void* unused_edx, void* packer);
__asm__(
    ".text\n"
    ".globl _Orig_GoInventory_SerializeGridboxes\n"
    ".globl @Orig_GoInventory_SerializeGridboxes@12\n"
    "_Orig_GoInventory_SerializeGridboxes:\n"
    "@Orig_GoInventory_SerializeGridboxes@12:\n"
    "  pushl %ebp\n"
    "  movl %esp, %ebp\n"
    "  pushl %ecx\n"
    "  pushl %ecx\n"
    "  pushl %esi\n"
    "  movl $0x0057B4B5, %eax\n"
    "  jmp *%eax\n"
);

extern "C" void __fastcall Hook_GoInventory_SerializeGridboxes(void* inv, void* unused_edx, void* packer) {
    if (!inv || !packer || !Readable(inv, 0xA0)) return;
    typedef void* (__thiscall* GetGridboxFn)(void*);
    if (((GetGridboxFn)0x00579717)(inv) == nullptr) return;
    ScopedHideStashesForLoot guard(inv, true, false);
    // Safety: 0x0057B502 calls UIGridbox::XferBitPacker(childInv->GetGridbox(), packer) without null-checking ecx.
    // Ensure any child at 0x15 with +0x86 != 0 whose UIGridbox* (+0x98) is null is masked for this call.
    void* ownerGo = *(void**)((char*)inv + 0x04);
    if (ownerGo && Readable(ownerGo, 0x90)) {
        void** b = *(void***)((char*)ownerGo + 0x88);
        void** e = *(void***)((char*)ownerGo + 0x8C);
        if (b && e && e > b && (size_t)(e - b) <= 4096) {
            for (void** it = b; it != e; ++it) {
                void* child = *it;
                if (!child || !Readable(child, 0x98)) continue;
                void* childInv = *(void**)((char*)child + 0x2C);
                if (childInv && Readable(childInv, 0xA0) && *((char*)childInv + 0x86) != 0) {
                    if (*(void**)((char*)childInv + 0x98) == nullptr) {
                        HideSingleStashForLoot(inv, child, true /*keepLoc*/);
                    }
                }
            }
        }
    }
    Orig_GoInventory_SerializeGridboxes(inv, unused_edx, packer);
}

extern "C" void Entry_AIAction_RSCollectLootMp();
extern "C" uint32_t __fastcall Orig_AIAction_RSCollectLootMp(void* aiAction, void* unused_edx, uint32_t goid, const void* data, uint32_t len);
__asm__(
    ".text\n"
    ".globl _Entry_AIAction_RSCollectLootMp\n"
    "_Entry_AIAction_RSCollectLootMp:\n"
    "  popl %ebp\n"
    "  jmp  @Hook_AIAction_RSCollectLootMp@20\n"
    ".globl _Orig_AIAction_RSCollectLootMp\n"
    ".globl @Orig_AIAction_RSCollectLootMp@20\n"
    "_Orig_AIAction_RSCollectLootMp:\n"
    "@Orig_AIAction_RSCollectLootMp@20:\n"
    "  pushl %ebp\n"
    "  movl %esp, %ebp\n"
    "  subl $0x64, %esp\n"
    "  pushl %esi\n"
    "  movl %ecx, -0x60(%ebp)\n"
    "  movl $0x005F34F4, %eax\n"
    "  jmp *%eax\n"
);

extern "C" uint32_t __fastcall Hook_AIAction_RSCollectLootMp(void* aiAction, void* unused_edx, uint32_t goid, const void* data, uint32_t len) {
    void* hero = ResolveGo(goid);
    if (IsActorDrinkingPotion(hero)) {
        return 0;
    }
    bool isLocalSrv = s_isServerLocal();
    void* heroInv = (isLocalSrv && hero && Readable(hero, 0x80)) ? *(void**)((char*)hero + 0x2C) : nullptr;
    ScopedHideStashesForLoot guard(heroInv, isLocalSrv, false);
    uint32_t res = Orig_AIAction_RSCollectLootMp(aiAction, unused_edx, goid, data, len);
    // Clean up temporary server-side backpack/stash gridboxes created by RSCollectLootMp (0x005F36FD)
    // for remote players, matching how 0x005F37D4..0x005F37EC cleans up heroInv's temp gridbox.
    if (isLocalSrv && hero && hero != GetLocalScreenHero() && Readable(hero, 0x90)) {
        void** b = *(void***)((char*)hero + 0x88);
        void** e = *(void***)((char*)hero + 0x8C);
        if (b && e && e > b && (size_t)(e - b) <= 4096) {
            typedef void(__thiscall* ResetGridboxFn)(void*);
            for (void** it = b; it != e; ++it) {
                void* child = *it;
                if (!child || !Readable(child, 0x98)) continue;
                void* childInv = *(void**)((char*)child + 0x2C);
                if (childInv && Readable(childInv, 0xA0)) {
                    void* gb = *(void**)((char*)childInv + 0x98);
                    if (gb && Readable(gb, 0x100)) {
                        ((ResetGridboxFn)0x0070EBAE)(gb);
                        *(void**)((char*)childInv + 0x98) = nullptr;
                    }
                }
            }
        }
    }
    return res;
}

extern "C" uint32_t __fastcall Orig_AIAction_CollectLoot(void* aiAction, void* unused_edx, void* goidColl);
__asm__(
    ".text\n"
    ".globl _Orig_AIAction_CollectLoot\n"
    ".globl @Orig_AIAction_CollectLoot@12\n"
    "_Orig_AIAction_CollectLoot:\n"
    "@Orig_AIAction_CollectLoot@12:\n"
    "  pushl %ebp\n"
    "  movl %esp, %ebp\n"
    "  subl $0x168, %esp\n"
    "  movl $0x005F3876, %eax\n"
    "  jmp *%eax\n"
);

extern "C" uint32_t __fastcall Hook_AIAction_CollectLoot(void* aiAction, void* unused_edx, void* goidColl) {
    if (IsActorDrinkingPotion(GetLocalScreenHero())) {
        return 0;
    }
    if (goidColl && Readable(goidColl, 8)) {
        uint32_t* b = *(uint32_t**)goidColl;
        uint32_t* e = *((uint32_t**)goidColl + 1);
        if (b && e && e >= b && (e - b) <= 64 && Readable(b, (size_t)(e - b) * sizeof(uint32_t))) {
            for (uint32_t* p = b; p < e; ++p) {
                if (IsActorDrinkingPotion(ResolveGo(*p))) {
                    return 0;
                }
            }
        }
    }
    ScopedHideStashesForLoot guard(nullptr, true, false);
    return Orig_AIAction_CollectLoot(aiAction, unused_edx, goidColl);
}

extern "C" char __fastcall Orig_GoInventory_SAutoGive(void* inv, void* unused_edx, uint32_t actorGoid, uint32_t itemGoid, int autoPlace);
__asm__(
    ".text\n"
    ".globl _Orig_GoInventory_SAutoGive\n"
    ".globl @Orig_GoInventory_SAutoGive@20\n"
    "_Orig_GoInventory_SAutoGive:\n"
    "@Orig_GoInventory_SAutoGive@20:\n"
    "  pushl %ebp\n"
    "  movl %esp, %ebp\n"
    "  subl $0x2C, %esp\n"
    "  movl $0x00578DE0, %eax\n"
    "  jmp *%eax\n"
);

extern "C" char __fastcall Hook_GoInventory_SAutoGive(void* inv, void* unused_edx, uint32_t actorGoid, uint32_t itemGoid, int autoPlace) {
    ScopedHideStashesForLoot guard(inv, true, false);
    return Orig_GoInventory_SAutoGive(inv, unused_edx, actorGoid, itemGoid, autoPlace);
}

extern "C" char __fastcall Orig_GoInventory_Add(void* inv, void* unused_edx, void* itemGo, int loc, int origin, int autoPlace, int tryBackpacks, int unk);
__asm__(
    ".text\n"
    ".globl _Orig_GoInventory_Add\n"
    ".globl @Orig_GoInventory_Add@32\n"
    "_Orig_GoInventory_Add:\n"
    "@Orig_GoInventory_Add@32:\n"
    "  pushl %ebp\n"
    "  movl %esp, %ebp\n"
    "  subl $0x48, %esp\n"
    "  movl $0x005756C8, %eax\n"
    "  jmp *%eax\n"
);

extern "C" char __fastcall Hook_GoInventory_Add(void* inv, void* unused_edx, void* itemGo, int loc, int origin, int autoPlace, int tryBackpacks, int unk) {
    void* ownerGo = (inv && Readable(inv, 0x10)) ? *(void**)((char*)inv + 0x04) : nullptr;
    bool isOwnerStash = SharedStash_IsStashGo(ownerGo);
    if (isOwnerStash && itemGo && Readable(itemGo, 0x80)) {
        // Never allow gold or backpacks inside Shared Stash
        if (*(void**)((char*)itemGo + 0x24) != nullptr || SharedStash_IsStashGo(itemGo)) {
            return 0;
        }
        void* itemInv = *(void**)((char*)itemGo + 0x2C);
        if (itemInv && Readable(itemInv, 0x90) && *((unsigned char*)itemInv + 0x86) != 0) {
            return 0;
        }
    }
    bool hideStash = (tryBackpacks != 0) && !isOwnerStash && !SharedStash_IsStashGo(itemGo);
    ScopedHideStashesForLoot guard(inv, hideStash, true /*hideEvenIfOpen*/);
    char ok = Orig_GoInventory_Add(inv, unused_edx, itemGo, loc, origin, autoPlace, tryBackpacks, unk);
    if (ok && isOwnerStash && Cfg().role == Role::Server && ownerGo && Readable(ownerGo, 0x90)) {
        uint32_t stashGoid = *(uint32_t*)((char*)ownerGo + 0x4C);
        for (auto& kv : g_serverStashes) {
            if (kv.second.stashGoid == stashGoid) {
                void* hero = ResolveGo(kv.second.heroGoid);
                if (IsValidHeroStashPair(hero, ownerGo)) {
                    kv.second.lastHash = ComputeStashHash(ownerGo);
                    void** b = *(void***)((char*)ownerGo + 0x88);
                    void** e = *(void***)((char*)ownerGo + 0x8C);
                    kv.second.lastItemCount = (b && e && e >= b) ? (int)(e - b) : 0;
                    SaveStashToFile(kv.second.account, ownerGo);
                    kv.second.lastSavedMs = GetTickCount();
                }
                break;
            }
        }
    }
    return ok;
}

// -------------------------------------------------------------------------------------------------
// Go::PlayVoiceSound Hook (0x00539D77)
// Deduplicates double "put_down" SFX when placing items in Backpack, Shared Stash, or Inventory:
// UIGridbox::SetItem (0x004FE734) plays "put_down" immediately on click and sends RSTransfer;
// GoInventory::RCTransfer (0x00576C43) plays "put_down" a second time for the exact same item Go.
// -------------------------------------------------------------------------------------------------
extern "C" uint32_t __fastcall Orig_Go_PlayVoiceSound(void* thisGo, void* unused_edx, const char* eventName, uint32_t distanced);
__asm__(
    ".text\n"
    ".globl _Orig_Go_PlayVoiceSound\n"
    ".globl @Orig_Go_PlayVoiceSound@16\n"
    "_Orig_Go_PlayVoiceSound:\n"
    "@Orig_Go_PlayVoiceSound@16:\n"
    "  pushl %ebp\n"
    "  movl %esp, %ebp\n"
    "  subl $0x10, %esp\n"
    "  movl $0x00539D7D, %eax\n"
    "  jmp *%eax\n"
);

namespace {
struct RecentPutDownEntry {
    uint32_t goid;
    DWORD    tick;
};
static RecentPutDownEntry s_recentPutDown[8] = {};
static int s_recentPutDownIdx = 0;

static void SetHoverWindowVisible(int slot, bool vis) {
    CharacterAbilities_SetHover(slot, vis);
}
} // namespace

extern "C" uint32_t __fastcall Hook_Go_PlayVoiceSound(void* thisGo, void* unused_edx, const char* eventName, uint32_t distanced) {
    if (thisGo && eventName && Readable(thisGo, 0x50) && Readable(eventName, 1)) {
        uint32_t goid = *(uint32_t*)((char*)thisGo + 0x4C);
        if (goid != 0) {
            if (strcmp(eventName, "pick_up") == 0) {
                for (int i = 0; i < 8; ++i) {
                    if (s_recentPutDown[i].goid == goid) {
                        s_recentPutDown[i].goid = 0;
                        s_recentPutDown[i].tick = 0;
                    }
                }
            } else if (strcmp(eventName, "put_down") == 0) {
                DWORD now = GetTickCount();
                for (int i = 0; i < 8; ++i) {
                    if (s_recentPutDown[i].goid == goid && (DWORD)(now - s_recentPutDown[i].tick) < 2000) {
                        return 0;
                    }
                }
                s_recentPutDown[s_recentPutDownIdx] = { goid, now };
                s_recentPutDownIdx = (s_recentPutDownIdx + 1) & 7;
            }
        }
    }
    return Orig_Go_PlayVoiceSound(thisGo, unused_edx, eventName, distanced);
}

// -------------------------------------------------------------------------------------------------
// Native UI Button Notify Hook (Messenger::Notify @ 0x0070640C)
// Handles notify(open_shared_stash), notify(use_ability_0..3), and ability rollover highlights
// -------------------------------------------------------------------------------------------------
extern "C" void __fastcall Orig_Messenger_Notify(void* messenger, void* unused_edx, const eng::gpstring* msgName, void* uiWindow);
__asm__(
    ".text\n"
    ".globl _Orig_Messenger_Notify\n"
    ".globl @Orig_Messenger_Notify@16\n"
    "_Orig_Messenger_Notify:\n"
    "@Orig_Messenger_Notify@16:\n"
    "  pushl %esi\n"
    "  movl %ecx, %esi\n"
    "  incl 0x14(%esi)\n"
    "  movl $0x00706412, %eax\n"
    "  jmp *%eax\n"
);

extern "C" void __fastcall Hook_Messenger_Notify(void* messenger, void* unused_edx, const eng::gpstring* msgName, void* uiWindow) {
    if (msgName && Readable(msgName, 4) && msgName->p && Readable(msgName->p, 1)) {
        const char* s = msgName->p;
        if (strcmp(s, "open_shared_stash") == 0) {
            static DWORD s_lastUiStashClick = 0;
            DWORD now = GetTickCount();
            if ((DWORD)(now - s_lastUiStashClick) >= 150) {
                s_lastUiStashClick = now;
                Log("SharedStash: UI button pressed -> notify(open_shared_stash)");
                g_pendingUiTriggerOpen = true;
            }
        } else if (strncmp(s, "use_ability_", 12) == 0 && s[12] >= '0' && s[12] <= '3' && s[13] == '\0') {
            CharacterAbilities_QueueTrigger(s[12] - '0');
        } else if (strncmp(s, "ability_rollover_", 17) == 0 && s[17] >= '0' && s[17] <= '3' && s[18] == '\0') {
            CharacterAbilities_SetHover(s[17] - '0', true);
        } else if (strncmp(s, "ability_rolloff_", 16) == 0 && s[16] >= '0' && s[16] <= '3' && s[17] == '\0') {
            CharacterAbilities_SetHover(s[16] - '0', false);
        } else if (strcmp(s, "stash_rollover") == 0) {
            CharacterAbilities_SetStashHover(true);
        } else if (strcmp(s, "stash_rolloff") == 0) {
            CharacterAbilities_SetStashHover(false);
        }
    }
    Orig_Messenger_Notify(messenger, unused_edx, msgName, uiWindow);
}

void SharedStash_SetDirectPlay(void* dpClient, void* dpServer) {
    if (dpClient) g_dp8Client = dpClient;
    if (dpServer) g_dp8Server = dpServer;
}

void SharedStash_Init() {
    // Initialize Winsock
    WSADATA wsaData;
    WSAStartup(MAKEWORD(2, 2), &wsaData);

    // Initialize sync worker
    if (!g_syncCsInit) {
        InitializeCriticalSection(&g_syncCs);
        g_syncCsInit = true;
    }
    if (!g_syncEvent) {
        g_syncEvent = CreateEventA(NULL, FALSE, FALSE, NULL);
    }
    if (!g_syncThread && Cfg().role == Role::Server) {
        g_syncStop = false;
        g_syncThread = CreateThread(NULL, 0, StashSyncWorkerThread, NULL, 0, NULL);
    }

    if (!g_stashPktCsInit) {
        InitializeCriticalSection(&g_stashPktCs);
        g_stashPktCsInit = true;
    }
    g_sharedStashActive = false;
    g_wasInventoryOpen = false;
    g_pendingOpenStash = false;
    g_eatNextReturnChar = false;
    g_suppressBackpackSfx = false;
    g_localStashGoid = 0;
    g_lastTitleMode = 0;
    g_lastTitleUpdate = 0;

    // Hook GoInventory::XferInventoryDbEntry at 0x0057A772 (6 bytes: 55 8B EC 83 EC 60)
    const BYTE kXferExpect[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x60 };
    BYTE* pXfer = (BYTE*)0x0057A772;
    if (Readable(pXfer, 6) && memcmp(pXfer, kXferExpect, 6) == 0) {
        DWORD oldProt = 0;
        if (VirtualProtect(pXfer, 6, PAGE_EXECUTE_READWRITE, &oldProt)) {
            pXfer[0] = 0xE9;
            *(int32_t*)(pXfer + 1) = (int32_t)((DWORD)(void*)&Hook_GoInventory_XferEntry - (0x0057A772 + 5));
            pXfer[5] = 0x90;
            VirtualProtect(pXfer, 6, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), pXfer, 6);
            Log("SharedStash: hooked GoInventory::XferEntry at 0x0057A772 (excluding stashGo from .dsparty saves)");
        }
    }

    // Hook UIPartyManager::ToggleBackpack at 0x0049D0F6 (6 bytes: 55 8B EC 83 EC 20)
    const BYTE kToggleBpExpect[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x20 };
    BYTE* pToggleBp = (BYTE*)0x0049D0F6;
    if (Readable(pToggleBp, 6) && memcmp(pToggleBp, kToggleBpExpect, 6) == 0) {
        DWORD oldProt = 0;
        if (VirtualProtect(pToggleBp, 6, PAGE_EXECUTE_READWRITE, &oldProt)) {
            pToggleBp[0] = 0xE9;
            *(int32_t*)(pToggleBp + 1) = (int32_t)((DWORD)(void*)&Hook_UIPartyManager_ToggleBackpack - (0x0049D0F6 + 5));
            pToggleBp[5] = 0x90;
            VirtualProtect(pToggleBp, 6, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), pToggleBp, 6);
            Log("SharedStash: hooked UIPartyManager::ToggleBackpack at 0x0049D0F6 (spellbook SFX for backpack/stash)");
        }
    }

    // Hook GoGui::GetToolTipColorName at 0x00541E58 (7 bytes: F6 05 00 F4 7A 00 01)
    const BYTE kColorNameExpect[7] = { 0xF6, 0x05, 0x00, 0xF4, 0x7A, 0x00, 0x01 };
    BYTE* pColorName = (BYTE*)0x00541E58;
    if (Readable(pColorName, 7) && memcmp(pColorName, kColorNameExpect, 7) == 0) {
        DWORD oldProt = 0;
        if (VirtualProtect(pColorName, 7, PAGE_EXECUTE_READWRITE, &oldProt)) {
            pColorName[0] = 0xE9;
            *(int32_t*)(pColorName + 1) = (int32_t)((DWORD)(void*)&Hook_GoGui_GetToolTipColorName - (0x00541E58 + 5));
            pColorName[5] = 0x90;
            pColorName[6] = 0x90;
            VirtualProtect(pColorName, 7, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), pColorName, 7);
            Log("SharedStash: hooked GoGui::GetToolTipColorName at 0x00541E58 (unique/rare item color fix)");
        }
    }

    // Hook backpack rejection message (hover) at 0x004FF313 (5 bytes: 68 B0 B7 78 00)
    const BYTE kPushMsgExpect[5] = { 0x68, 0xB0, 0xB7, 0x78, 0x00 };
    BYTE* pMsg1 = (BYTE*)0x004FF313;
    if (Readable(pMsg1, 5) && memcmp(pMsg1, kPushMsgExpect, 5) == 0) {
        DWORD oldProt = 0;
        if (VirtualProtect(pMsg1, 5, PAGE_EXECUTE_READWRITE, &oldProt)) {
            pMsg1[0] = 0xE9;
            *(int32_t*)(pMsg1 + 1) = (int32_t)((DWORD)(void*)&Hook_PushBackpackMsg_Hover - (0x004FF313 + 5));
            VirtualProtect(pMsg1, 5, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), pMsg1, 5);
            Log("SharedStash: hooked backpack rejection message (hover) at 0x004FF313");
        }
    }

    // Hook backpack rejection message (drop) at 0x005008FB (5 bytes: 68 B0 B7 78 00)
    BYTE* pMsg2 = (BYTE*)0x005008FB;
    if (Readable(pMsg2, 5) && memcmp(pMsg2, kPushMsgExpect, 5) == 0) {
        DWORD oldProt = 0;
        if (VirtualProtect(pMsg2, 5, PAGE_EXECUTE_READWRITE, &oldProt)) {
            pMsg2[0] = 0xE9;
            *(int32_t*)(pMsg2 + 1) = (int32_t)((DWORD)(void*)&Hook_PushBackpackMsg_Drop - (0x005008FB + 5));
            VirtualProtect(pMsg2, 5, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), pMsg2, 5);
            Log("SharedStash: hooked backpack rejection message (drop) at 0x005008FB");
        }
    }

    // Hook GoInventory::ContainsIncludeBackpacks at 0x0057375C (6 bytes: 55 8B EC 51 51 53)
    const BYTE kContainsExpect[6] = { 0x55, 0x8B, 0xEC, 0x51, 0x51, 0x53 };
    BYTE* pContains = (BYTE*)0x0057375C;
    if (Readable(pContains, 6) && memcmp(pContains, kContainsExpect, 6) == 0) {
        DWORD oldProt = 0;
        if (VirtualProtect(pContains, 6, PAGE_EXECUTE_READWRITE, &oldProt)) {
            pContains[0] = 0xE9;
            *(int32_t*)(pContains + 1) = (int32_t)((DWORD)(void*)&Hook_GoInventory_ContainsIncludeBackpacks - (0x0057375C + 5));
            pContains[5] = 0x90;
            VirtualProtect(pContains, 6, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), pContains, 6);
            Log("SharedStash: hooked GoInventory::ContainsIncludeBackpacks at 0x0057375C (drop fix)");
        }
    }

    // Hook GoInventory::RemoveFromDbAndPlaceInWorld at 0x005764EC (6 bytes: 55 8B EC 83 EC 3C)
    const BYTE kRemoveExpect[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x3C };
    BYTE* pRemove = (BYTE*)0x005764EC;
    if (Readable(pRemove, 6) && memcmp(pRemove, kRemoveExpect, 6) == 0) {
        DWORD oldProt = 0;
        if (VirtualProtect(pRemove, 6, PAGE_EXECUTE_READWRITE, &oldProt)) {
            pRemove[0] = 0xE9;
            *(int32_t*)(pRemove + 1) = (int32_t)((DWORD)(void*)&Hook_GoInventory_RemoveFromDbAndPlaceInWorld - (0x005764EC + 5));
            pRemove[5] = 0x90;
            VirtualProtect(pRemove, 6, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), pRemove, 6);
            Log("SharedStash: hooked GoInventory::RemoveFromDbAndPlaceInWorld at 0x005764EC (drop fix)");
        }
    }

    // Hook Messenger::Notify at 0x0070640C (6 bytes: 56 8B F1 FF 46 14)
    const BYTE kNotifyExpect[6] = { 0x56, 0x8B, 0xF1, 0xFF, 0x46, 0x14 };
    BYTE* pNotify = (BYTE*)0x0070640C;
    if (Readable(pNotify, 6) && memcmp(pNotify, kNotifyExpect, 6) == 0) {
        DWORD oldProt = 0;
        if (VirtualProtect(pNotify, 6, PAGE_EXECUTE_READWRITE, &oldProt)) {
            pNotify[0] = 0xE9;
            *(int32_t*)(pNotify + 1) = (int32_t)((DWORD)(void*)&Hook_Messenger_Notify - (0x0070640C + 5));
            pNotify[5] = 0x90;
            VirtualProtect(pNotify, 6, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), pNotify, 6);
            Log("SharedStash: hooked Messenger::Notify at 0x0070640C (HUD Shared Stash & Ability buttons)");
        }
    }

    // Hook Go::PlayVoiceSound at 0x00539D77 (6 bytes: 55 8B EC 83 EC 10) on client to prevent double put_down SFX
    if (Cfg().role != Role::Server) {
        const BYTE kPlayVoiceExpect[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10 };
        BYTE* pPlayVoice = (BYTE*)0x00539D77;
        if (Readable(pPlayVoice, 6) && memcmp(pPlayVoice, kPlayVoiceExpect, 6) == 0) {
            DWORD oldProt = 0;
            if (VirtualProtect(pPlayVoice, 6, PAGE_EXECUTE_READWRITE, &oldProt)) {
                pPlayVoice[0] = 0xE9;
                *(int32_t*)(pPlayVoice + 1) = (int32_t)((DWORD)(void*)&Hook_Go_PlayVoiceSound - (0x00539D77 + 5));
                pPlayVoice[5] = 0x90;
                VirtualProtect(pPlayVoice, 6, oldProt, &oldProt);
                FlushInstructionCache(GetCurrentProcess(), pPlayVoice, 6);
                Log("SharedStash: hooked Go::PlayVoiceSound at 0x00539D77 (deduplicating put_down SFX)");
            }
        }
    }

    // Prevent Shared Stash backpack from dropping on player death (0x0057810C in GoInventory::DropItemsFor)
    const uintptr_t kDropItemsForSite = 0x0057810C;
    const uintptr_t kRSRemoveCallee = 0x00575F38;
    BYTE* pDropItemsFor = (BYTE*)kDropItemsForSite;
    if (pDropItemsFor[0] == 0xE8 && (kDropItemsForSite + 5 + *(int32_t*)(pDropItemsFor + 1) == kRSRemoveCallee)) {
        DWORD oldProt = 0;
        if (VirtualProtect(pDropItemsFor, 5, PAGE_EXECUTE_READWRITE, &oldProt)) {
            *(int32_t*)(pDropItemsFor + 1) = (int32_t)((DWORD)(void*)&Hook_DropItemsFor_RSRemove - (kDropItemsForSite + 5));
            VirtualProtect(pDropItemsFor, 5, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), pDropItemsFor, 5);
            Log("SharedStash: hooked GoInventory::DropItemsFor at 0x0057810C (prevent stashGo drop on death)");
        }
    } else {
        Log("SharedStash: VERIFY FAILED at 0x0057810C for DropItemsFor RSRemove call");
    }

    // Hook ground loot collection & backpack overflow paths so Shared Stash never breaks 'Z' pickup
    auto installJmpHook = [](uintptr_t addr, const BYTE* expect, size_t len, void* target, const char* label) {
        BYTE* p = (BYTE*)addr;
        if (Readable(p, len) && memcmp(p, expect, len) == 0) {
            DWORD oldProt = 0;
            if (VirtualProtect(p, len, PAGE_EXECUTE_READWRITE, &oldProt)) {
                p[0] = 0xE9;
                *(int32_t*)(p + 1) = (int32_t)((DWORD)target - (DWORD)(addr + 5));
                for (size_t i = 5; i < len; ++i) p[i] = 0x90;
                VirtualProtect(p, len, oldProt, &oldProt);
                FlushInstructionCache(GetCurrentProcess(), p, len);
                Log("SharedStash: hooked %s at 0x%08lX", label, (DWORD)addr);
            }
        } else {
            Log("SharedStash: VERIFY FAILED at 0x%08lX for %s", (DWORD)addr, label);
        }
    };

    const BYTE kSerializeExpect[6]   = { 0x55, 0x8B, 0xEC, 0x51, 0x51, 0x56 };
    const BYTE kRSCollectMpHead[3]   = { 0x55, 0x8B, 0xEC };
    const BYTE kRSCollectMpExpect[7] = { 0x83, 0xEC, 0x64, 0x56, 0x89, 0x4D, 0xA0 };
    const BYTE kCollectLootExpect[9] = { 0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x68, 0x01, 0x00, 0x00 };
    const BYTE kSAutoGiveExpect[6]   = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x2C };
    const BYTE kAddExpect[6]         = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x48 };
    const BYTE kPushOneOrMoreExpect[5] = { 0x68, 0xC0, 0xBA, 0x79, 0x00 };
    const BYTE kPushItemInBpExpect[5]  = { 0x68, 0x9C, 0x1B, 0x79, 0x00 };
    const BYTE kPushWontFitExpect[5]   = { 0x68, 0x4C, 0xB8, 0x78, 0x00 };

    installJmpHook(0x005F4ACD, kPushOneOrMoreExpect, 5, (void*)&Hook_PushBackpackMsg_OneOrMore,  "RCDisplayLootMessages OneOrMoreInStash");
    installJmpHook(0x0057598C, kPushItemInBpExpect,  5, (void*)&Hook_PushBackpackMsg_ItemPlaced, "GoInventory::Add ItemPlacedInStash");
    installJmpHook(0x004FF077, kPushWontFitExpect,   5, (void*)&Hook_PushBackpackMsg_WontFit1,   "UIGridbox WontFitInStash(1)");
    installJmpHook(0x005009C8, kPushWontFitExpect,   5, (void*)&Hook_PushBackpackMsg_WontFit2,   "UIGridbox WontFitInStash(2)");

    installJmpHook(0x0057B4AF, kSerializeExpect,   6, (void*)&Hook_GoInventory_SerializeGridboxes, "GoInventory::SerializeGridboxesToBitPacker");
    // Hook at +3 (0x005F34DE) so byte +0 of PE export 0x005F34DB stays 0x55 (!= 0xE9);
    // otherwise FuBi::SysExports::ImportBindings (0x004522F9) unthunks 0xE9 into Mss32.dll
    // and breaks FUBI_RPC_CALL's address-based FunctionSpec lookup at 0x005F3534.
    if (Readable((void*)0x005F34DB, 3) && memcmp((void*)0x005F34DB, kRSCollectMpHead, 3) == 0) {
        installJmpHook(0x005F34DE, kRSCollectMpExpect, 7, (void*)&Entry_AIAction_RSCollectLootMp, "AIAction::RSCollectLootMp(+3)");
    } else {
        Log("SharedStash: VERIFY FAILED at 0x005F34DB for AIAction::RSCollectLootMp prologue");
    }
    installJmpHook(0x005F386D, kCollectLootExpect, 9, (void*)&Hook_AIAction_CollectLoot,           "AIAction::CollectLoot");
    installJmpHook(0x00578DDA, kSAutoGiveExpect,   6, (void*)&Hook_GoInventory_SAutoGive,          "GoInventory::SAutoGive");
    installJmpHook(0x005756C2, kAddExpect,         6, (void*)&Hook_GoInventory_Add,                "GoInventory::Add");

    Log("SharedStash: module initialized.");
}

void SharedStash_OnPlayerJoin(DWORD mach, const char* account) {
    if (account && *account) {
        g_machToAccount[mach] = account;
        Log("SharedStash: mapped mach 0x%08lX to account '%s'", mach, account);
        QueueStashDownload(account);
    }
}

void SharedStash_OnPlayerLeave(DWORD mach) {
    auto it = g_machToAccount.find(mach);
    if (it != g_machToAccount.end()) {
        std::string account = it->second;
        g_machToAccount.erase(it);
        auto stIt = g_serverStashes.find(account);
        if (stIt != g_serverStashes.end()) {
            void* stashGo = ResolveGo(stIt->second.stashGoid);
            void* hero = ResolveGo(stIt->second.heroGoid);
            if (IsValidHeroStashPair(hero, stashGo)) {
                SaveStashToFile(account, stashGo);
                void* heroInv = *(void**)((char*)hero + 0x2C);
                if (heroInv && Readable(heroInv, 0xB0)) {
                    if (*(void**)((char*)heroInv + 0xA4) == stashGo) {
                        *(void**)((char*)heroInv + 0xA4) = nullptr;
                    }
                }
            }
            g_serverStashes.erase(stIt);
            Log("SharedStash: saved and cleaned up stash for account '%s'", account.c_str());
        }
        FlushAccountUpload(account, 1000);
    }

    // Also sweep any orphaned stashes whose hero/stash is no longer valid
    for (auto stIt = g_serverStashes.begin(); stIt != g_serverStashes.end(); ) {
        void* stashGo = ResolveGo(stIt->second.stashGoid);
        void* hero = ResolveGo(stIt->second.heroGoid);
        if (!IsValidHeroStashPair(hero, stashGo)) {
            Log("SharedStash: cleaned up orphaned server stash for account '%s' on player leave",
                stIt->second.account.c_str());
            stIt = g_serverStashes.erase(stIt);
        } else {
            ++stIt;
        }
    }
}

bool SharedStash_OnReceivePacket(bool isServer, DWORD senderDpnid, const BYTE* data, DWORD size) {
    if (!data || size < sizeof(StashPacket)) return false;
    const auto* pkt = (const StashPacket*)data;
    if (pkt->magic != kStashMagic) return false;

    if (g_stashPktCsInit) {
        EnterCriticalSection(&g_stashPktCs);
        int nextTail = (g_stashPktTail + 1) % 32;
        if (nextTail != g_stashPktHead) {
            g_stashPktQueue[g_stashPktTail] = { isServer, senderDpnid, *pkt };
            g_stashPktTail = nextTail;
        }
        LeaveCriticalSection(&g_stashPktCs);
    }
    return true;
}

void SharedStash_Tick() {
    DWORD now = GetTickCount();

    // 1. Process queued DirectPlay packets on the main game thread
    if (g_stashPktCsInit) {
        QueuedStashPacket localPkts[16];
        int pktCount = 0;
        EnterCriticalSection(&g_stashPktCs);
        while (g_stashPktHead != g_stashPktTail && pktCount < 16) {
            localPkts[pktCount++] = g_stashPktQueue[g_stashPktHead];
            g_stashPktHead = (g_stashPktHead + 1) % 32;
        }
        LeaveCriticalSection(&g_stashPktCs);

        for (int i = 0; i < pktCount; ++i) {
            const QueuedStashPacket& q = localPkts[i];
            if (q.isServer) {
                if (q.pkt.type == kPkt_ReqOpen) {
                    std::string account;
                    auto it = g_machToAccount.find(q.senderDpnid);
                    if (it != g_machToAccount.end()) {
                        account = it->second;
                    } else {
                        account = JG_GetAccountForDpnid(q.senderDpnid);
                        if (account.empty()) account = "player";
                        g_machToAccount[q.senderDpnid] = account;
                    }

                    Log("SharedStash: server processing ReqOpen from dpnid 0x%08lX account '%s' hero 0x%08lX",
                        q.senderDpnid, account.c_str(), q.pkt.heroGoid);

                    void* hero = ResolveGo(q.pkt.heroGoid);
                    if (hero) {
                        float uberLevel = GetHeroUberLevel(hero);
                        if (uberLevel <= 30.0f) {
                            Log("SharedStash: server REJECTED ReqOpen from dpnid 0x%08lX account '%s' hero 0x%08lX (uberLevel=%.1f <= 30.0)",
                                q.senderDpnid, account.c_str(), q.pkt.heroGoid, uberLevel);
                            continue;
                        }
                        unsigned srvLoc = 0, srvGrp = 0;
                        if (!IsHeroInTown(hero, &srvLoc, &srvGrp)) {
                            Log("SharedStash: server REJECTED ReqOpen from dpnid 0x%08lX account '%s' hero 0x%08lX (outside town: loc=%u group=%u)",
                                q.senderDpnid, account.c_str(), q.pkt.heroGoid, srvLoc, srvGrp);
                            continue;
                        }
                        void* stashGo = GetOrCreateServerStash(account, hero);
                        if (stashGo) {
                            void* heroInv = *(void**)((char*)hero + 0x2C);
                            if (heroInv && Readable(heroInv, 0x90)) {
                                ZeroStashGoFootprint(heroInv, stashGo);
                                SetInventoryDbLocation(heroInv, stashGo, 0x15 /*il_main*/);
                                *(void**)((char*)heroInv + 0xA4) = stashGo;
                            }
                            void* stashInv = *(void**)((char*)stashGo + 0x2C);
                            if (stashInv && Readable(stashInv, 0x90)) {
                                *((char*)stashInv + 0x86) = 1;
                                if (hero == GetLocalScreenHero() && *(void**)((char*)stashInv + 0x98) == nullptr) {
                                    typedef void(__thiscall* CreateGridboxFn)(void*);
                                    ((CreateGridboxFn)0x00579B0A)(stashInv);
                                }
                            }
                            uint32_t stashGoid = *(uint32_t*)((char*)stashGo + 0x4C);
                            SendStashPacketToClient(q.senderDpnid, q.pkt.heroGoid, stashGoid);
                            Log("SharedStash: server opened stash 0x%08lX at 0x15 for hero 0x%08lX", stashGoid, q.pkt.heroGoid);
                        }
                    } else {
                        Log("SharedStash: server could not resolve hero 0x%08lX", q.pkt.heroGoid);
                    }
                } else if (q.pkt.type == kPkt_ReqClose) {
                    void* hero = ResolveGo(q.pkt.heroGoid);
                    if (hero && Readable(hero, 0x80)) {
                        void* heroInv = *(void**)((char*)hero + 0x2C);
                        void* stashGo = FindHeroStashGo(heroInv);
                        if (stashGo && heroInv && Readable(heroInv, 0x90)) {
                            SetInventoryDbLocation(heroInv, stashGo, 0x11 /*il_invalid*/);
                            ZeroStashGoFootprint(heroInv, stashGo);
                            if (*(void**)((char*)heroInv + 0xA4) == stashGo) {
                                *(void**)((char*)heroInv + 0xA4) = nullptr;
                            }
                            void* stashInv = *(void**)((char*)stashGo + 0x2C);
                            if (stashInv && Readable(stashInv, 0x90)) {
                                *((char*)stashInv + 0x86) = 0;
                            }
                            Log("SharedStash: server closed stash for hero 0x%08lX", q.pkt.heroGoid);
                        }
                    }
                }
            } else {
                if (q.pkt.type == kPkt_StashInfo) {
                    g_localStashGoid = q.pkt.stashGoid;
                    Log("SharedStash: client received stashGoid 0x%08lX from server", g_localStashGoid);

                    void* hero = GetLocalScreenHero();
                    if (hero) {
                        float uber = GetHeroUberLevel(hero);
                        if (uber <= 30.0f) {
                            Log("SharedStash: client rejected StashInfo (hero uberLevel=%.1f <= 30.0)", uber);
                            g_localStashGoid = 0;
                            g_pendingOpenStash = false;
                            continue;
                        }
                        unsigned cliLoc = 0, cliGrp = 0;
                        if (!IsHeroInTown(hero, &cliLoc, &cliGrp)) {
                            Log("SharedStash: client rejected StashInfo outside town (loc=%u group=%u)", cliLoc, cliGrp);
                            g_pendingOpenStash = false;
                            continue;
                        }
                    }
                    if (g_pendingOpenStash) {
                        void* stashGo = ResolveGo(g_localStashGoid);
                        if (hero && stashGo) {
                            OpenClientStashUI(hero, stashGo);
                        } else {
                            Log("SharedStash: stashGo 0x%08lX not resolved yet on client, pending open", g_localStashGoid);
                            g_pendingOpenStash = true;
                        }
                    }
                }
            }
        }
    }

    // 2. Client tick: complete pending open and manage stash / backpack UI state
    if (Cfg().role != Role::Server) {
        if (g_pendingUiTriggerOpen) {
            g_pendingUiTriggerOpen = false;
            SharedStash_TriggerOpen();
        }
        void* curHero = GetLocalScreenHero();
        if (curHero && Readable(curHero, 0x50)) {
            uint32_t curHeroGoid = *(uint32_t*)((char*)curHero + 0x4C);
            static uint32_t s_lastClientHeroGoid = 0;
            if (s_lastClientHeroGoid != 0 && curHeroGoid != s_lastClientHeroGoid) {
                // Character switched! Invalidate all client stash state
                CleanupClientStashUI();
                g_localStashGoid = 0;
                g_pendingOpenStash = false;
            }
            s_lastClientHeroGoid = curHeroGoid;
        }

        if (g_pendingOpenStash && g_localStashGoid != 0) {
            void* hero = GetLocalScreenHero();
            void* stashGo = ResolveGo(g_localStashGoid);
            if (hero && !IsHeroInTown(hero)) {
                g_pendingOpenStash = false;
            } else if (hero && stashGo) {
                float uber = GetHeroUberLevel(hero);
                if (uber > 30.0f) {
                    OpenClientStashUI(hero, stashGo);
                } else {
                    g_pendingOpenStash = false;
                    g_localStashGoid = 0;
                }
            }
        }

        void* uiPartyMgr = *(void**)0x007ACF90;
        uint32_t invalidGoid = *(uint32_t*)0x007ADC88;
        uint32_t activeBpGoid = (uiPartyMgr && Readable(uiPartyMgr, 0x1E8))
            ? *(uint32_t*)((char*)uiPartyMgr + 0x1E0)
            : invalidGoid;

        bool bpVis = eng::InterfaceVisible("DSX_backpack_ui");
        bool spellVis = eng::InterfaceVisible("spell");

        // Automatically close Shared Stash instantly upon leaving a town area
        if (g_pendingOpenStash || g_sharedStashActive) {
            void* townHero = GetLocalScreenHero();
            unsigned curLoc = 0, curGrp = 0;
            if (!townHero || !IsHeroInTown(townHero, &curLoc, &curGrp)) {
                if (g_pendingOpenStash) {
                    g_pendingOpenStash = false;
                    Log("SharedStash: cancelled pending open outside town (loc=%u group=%u)", curLoc, curGrp);
                }
                if (g_sharedStashActive) {
                    bool stashWindowDisplayed = bpVis && (activeBpGoid == g_localStashGoid || activeBpGoid == 0 || activeBpGoid == invalidGoid);
                    if (stashWindowDisplayed && uiPartyMgr && Readable(uiPartyMgr, 0x1E8)) {
                        g_suppressBackpackSfx = true;
                        s_toggleBackpack(uiPartyMgr, 0, 0);
                        g_suppressBackpackSfx = false;
                        bpVis = false;
                        activeBpGoid = invalidGoid;
                        PlaySpellBookSfx();
                    }
                    CleanupClientStashUI();
                    Log("SharedStash: auto-closed stash upon leaving town (loc=%u group=%u)", curLoc, curGrp);
                }
            }
        }

        if (g_sharedStashActive) {
            void* hero = GetLocalScreenHero();
            void* stashGo = ResolveGo(g_localStashGoid);
            if (!hero || !stashGo || !uiPartyMgr || !Readable(hero, 0x80) || !Readable(uiPartyMgr, 0x1E8)) {
                CleanupClientStashUI();
            } else {
                void* heroInv = *(void**)((char*)hero + 0x2C);
                void* selectedBpGo = (heroInv && Readable(heroInv, 0xB0)) ? *(void**)((char*)heroInv + 0xA4) : nullptr;
                int slotIdx = *(int*)((char*)uiPartyMgr + 0x50);
                void* partySlot = (slotIdx >= 0 && slotIdx < 8) ? *(void**)((char*)uiPartyMgr + slotIdx * 4) : nullptr;
                char spellbookFlag = (partySlot && Readable(partySlot, 0x10)) ? *((char*)partySlot + 1) : 0;
                char bpOpenFlag = (partySlot && Readable(partySlot, 0x10)) ? *((char*)partySlot + 2) : 0;
                bool charVis = eng::InterfaceVisible("character");
                bool storeVis = eng::InterfaceVisible("store");

                // Did the player replace the Shared Stash with the Spell Book or a regular Backpack, or explicitly close it?
                bool replaced = (selectedBpGo != stashGo) ||
                                (bpOpenFlag == 0) ||
                                spellVis ||
                                (spellbookFlag != 0) ||
                                (bpVis && activeBpGoid != 0 && activeBpGoid != invalidGoid && activeBpGoid != g_localStashGoid);

                if (replaced || (charVis && !bpVis && !storeVis)) {
                    if (!replaced && !bpVis) {
                        PlaySpellBookSfx();
                    }
                    CleanupClientStashUI();
                } else {
                    // Maintain stash connection: only expose stashGo at 0x15 (+0x86 = 1) while DSX_backpack_ui is actually visible
                    if (heroInv && Readable(heroInv, 0xB0)) {
                        ZeroStashGoFootprint(heroInv, stashGo);
                        SetInventoryDbLocation(heroInv, stashGo, bpVis ? 0x15 /*il_main*/ : 0x11 /*il_invalid*/);
                        *(void**)((char*)heroInv + 0xA4) = stashGo;
                    }
                    void* stashInv = *(void**)((char*)stashGo + 0x2C);
                    if (stashInv && Readable(stashInv, 0x90)) {
                        *((char*)stashInv + 0x86) = bpVis ? 1 : 0;
                    }
                    if (partySlot && Readable(partySlot, 0x10)) {
                        *((char*)partySlot + 2) = 1;
                    }
                    if (bpVis && eng::InterfaceVisible("compass_hotpoints")) {
                        void* uiCompass = *(void**)0x007ACF80;
                        if (uiCompass && Readable(uiCompass, 0x48)) {
                            void* sub = *(void**)((char*)uiCompass + 0x40);
                            if (sub && Readable(sub, 0x50)) {
                                *((char*)sub + 0x4C) = 0;
                            }
                        }
                        eng::HideInterface("compass_hotpoints");
                    }
                }
            }
        }

        // Always keep the DSX_backpack_ui header text matched to whichever container is displayed
        if (bpVis) {
            bool isStashWindow = (g_sharedStashActive && g_localStashGoid != 0 && activeBpGoid == g_localStashGoid);
            int targetMode = isStashWindow ? 1 : 2;
            if (g_lastTitleMode != targetMode || (now - g_lastTitleUpdate >= 100)) {
                g_lastTitleMode = targetMode;
                g_lastTitleUpdate = now;
                SetStashUIText(isStashWindow ? StashTitleText() : BackpackTitleText());
            }
        }
    }

    // 3. Server tick: check for inventory modifications in active stashes every second
    static DWORD s_lastServerCheck = 0;
    if (now - s_lastServerCheck >= 1000) {
        s_lastServerCheck = now;
        for (auto it = g_serverStashes.begin(); it != g_serverStashes.end(); ) {
            AccountStash& st = it->second;
            void* stashGo = ResolveGo(st.stashGoid);
            void* hero = ResolveGo(st.heroGoid);
            if (!IsValidHeroStashPair(hero, stashGo)) {
                Log("SharedStash: removing stale/disconnected server stash entry for account '%s' (hero=0x%08lX stash=0x%08lX)",
                    st.account.c_str(), st.heroGoid, st.stashGoid);
                it = g_serverStashes.erase(it);
                continue;
            }
            st.stashGo = stashGo;

            unsigned srvLoc = 0, srvGrp = 0;
            void* aspect = *(void**)((char*)hero + 0x04);
            bool isDead = (aspect && Readable(aspect, 0xC0) && *(float*)((char*)aspect + 0xB0) <= 0.0f);
            if (!IsHeroInTown(hero, &srvLoc, &srvGrp) || isDead) {
                void* heroInv = *(void**)((char*)hero + 0x2C);
                if (heroInv && Readable(heroInv, 0x90)) {
                    int loc = GetInventoryDbLocation(heroInv, stashGo);
                    if (loc == 0x15) {
                        SetInventoryDbLocation(heroInv, stashGo, 0x11 /*il_invalid*/);
                        ZeroStashGoFootprint(heroInv, stashGo);
                        if (*(void**)((char*)heroInv + 0xA4) == stashGo) {
                            *(void**)((char*)heroInv + 0xA4) = nullptr;
                        }
                        void* stashInv = *(void**)((char*)stashGo + 0x2C);
                        if (stashInv && Readable(stashInv, 0x90)) {
                            *((char*)stashInv + 0x86) = 0;
                        }
                        Log("SharedStash: server auto-closed stash for hero 0x%08lX (%s)",
                            st.heroGoid, isDead ? "hero died" : "outside town");
                    }
                }
            }

            void** b = *(void***)((char*)stashGo + 0x88);
            void** e = *(void***)((char*)stashGo + 0x8C);
            int count = (b && e && e >= b) ? (int)(e - b) : 0;
            uint32_t h = ComputeStashHash(stashGo);

            if (count != st.lastItemCount || h != st.lastHash) {
                st.lastItemCount = count;
                st.lastHash      = h;
                SaveStashToFile(st.account, stashGo);
                st.lastSavedMs = now;
            }
            ++it;
        }
    }
}

// -------------------------------------------------------------------------------------------------
// Chat command filter: ONLY /stash and /sharedstash
// -------------------------------------------------------------------------------------------------
bool SharedStash_FilterKey(LPMSG msg) {
    if (!msg) return false;

    // Handle ground loot collection via 'Z' key while Shared Stash is open
    static bool s_eatNextZChar = false;
    if (g_sharedStashActive) {
        if (msg->message == WM_CHAR && s_eatNextZChar) {
            if (msg->wParam == 'z' || msg->wParam == 'Z') {
                s_eatNextZChar = false;
                msg->message = WM_NULL;
                msg->wParam = 0;
                msg->lParam = 0;
                return true;
            }
        }

        if (msg->message == WM_KEYUP && (msg->wParam == 'Z' || msg->wParam == 'z' || msg->wParam == 0x5A)) {
            if (!IsChatActive()) {
                msg->message = WM_NULL;
                msg->wParam = 0;
                msg->lParam = 0;
                return true;
            }
        }

        if (msg->message == WM_KEYDOWN && (msg->wParam == 'Z' || msg->wParam == 'z' || msg->wParam == 0x5A)) {
            if (!IsChatActive() && !(GetKeyState(VK_MENU) & 0x8000) && !(GetKeyState(VK_CONTROL) & 0x8000)) {
                static DWORD s_lastCollectMs = 0;
                DWORD now = GetTickCount();
                if ((msg->lParam & 0x40000000) == 0 || (now - s_lastCollectMs >= 250)) {
                    s_lastCollectMs = now;
                    void* uiPartyMgr = *(void**)0x007ACF90;
                    if (uiPartyMgr && Readable(uiPartyMgr, 0x1E8)) {
                        bool hasSelectedPartyMember = false;
                        void* godb = *(void**)0x007ACF4C;
                        if (godb && Readable(godb, 0x10)) {
                            void** selBegin = *(void***)godb;
                            void** selEnd   = *((void***)godb + 1);
                            if (selBegin && selEnd && selEnd > selBegin && (size_t)(selEnd - selBegin) <= 64 &&
                                Readable(selBegin, (size_t)(selEnd - selBegin) * sizeof(void*))) {
                                typedef bool(__thiscall* IsScreenPartyFn)(void*);
                                for (void** it = selBegin; it != selEnd; ++it) {
                                    if (*it && Readable(*it, 0x80) && ((IsScreenPartyFn)0x00539711)(*it)) {
                                        hasSelectedPartyMember = true;
                                        break;
                                    }
                                }
                            }
                        }

                        if (hasSelectedPartyMember) {
                            typedef char(__thiscall* CollectLootFn)(void*);
                            ((CollectLootFn)0x004A8D71)(uiPartyMgr);
                        } else {
                            void* hero = GetLocalScreenHero();
                            void* ws = *(void**)0x007ACF44;
                            void* aiAction = *(void**)0x007ACF3C;
                            if (hero && Readable(hero, 0x80) && aiAction && Readable(aiAction, 0x10) &&
                                (!ws || !Readable(ws, 0x24) || *(int*)((char*)ws + 0x20) != 0x29)) {
                                uint32_t heroGoid = *(uint32_t*)((char*)hero + 0x4C);
                                if (heroGoid != 0) {
                                    ((void(__cdecl*)())0x004A8D2D)();
                                    struct GoidSpan {
                                        uint32_t* begin;
                                        uint32_t* end;
                                    } coll = { &heroGoid, &heroGoid + 1 };
                                    ((void(__thiscall*)(void*, void*))0x005F3348)(aiAction, &coll);
                                }
                            }
                        }
                        Log("SharedStash: triggered CollectLoot via 'Z' while stash is active");
                    }
                }
                s_eatNextZChar = true;
                msg->message = WM_NULL;
                msg->wParam = 0;
                msg->lParam = 0;
                return true;
            }
        }
    } else {
        s_eatNextZChar = false;
    }

    if (msg->message == WM_CHAR && g_eatNextReturnChar) {
        if (msg->wParam == VK_RETURN || msg->wParam == 0x0A || msg->wParam == 0x0D) {
            g_eatNextReturnChar = false;
            msg->message = WM_NULL;
            msg->wParam = 0;
            msg->lParam = 0;
            return true;
        }
    }

    if (msg->message == WM_KEYDOWN && msg->wParam == VK_RETURN) {
        if (eng::InterfaceVisible("game_console_mp") || eng::WindowVisible("console_edit", "game_console_mp")) {
            void* box = eng::FindWindow("console_edit", "game_console_mp");
            if (box && Readable(box, 0x1B0)) {
                int len = 0;
                const wchar_t* p = GetEditBoxWide(box, len);
                if (len > 0) {
                    std::wstring ws(p, len);
                    size_t first = ws.find_first_not_of(L" \t\r\n");
                    size_t last = ws.find_last_not_of(L" \t\r\n");
                    if (first != std::wstring::npos && last != std::wstring::npos) {
                        std::wstring cmd = ws.substr(first, last - first + 1);
                        if (_wcsicmp(cmd.c_str(), L"/stash") == 0 || _wcsicmp(cmd.c_str(), L"/sharedstash") == 0) {
                            // Eat Enter key
                            g_eatNextReturnChar = true;
                            msg->message = WM_NULL;
                            msg->wParam = 0;
                            msg->lParam = 0;

                            // Clear edit box
                            eng::GpStr emptyStr("");
                            eng::UIEditBox_SetText(box, &emptyStr.s);
                            eng::UIEditBox_SetPromptIndex(box, 0);
                            eng::UIEditBox_SetTextPosition(box, 0, 0);

                            // Cleanly close console via engine function
                            void* game = *(void**)0x007ACF8C;
                            if (game && Readable(game, 0x100)) {
                                s_closeConsole(game);
                            } else {
                                eng::HideInterface("game_console_mp");
                            }

                            // Clear UI input lock on WorldOptions
                            void* wo = *(void**)0x007ACFD4;
                            if (wo && Readable(wo, 0x50)) {
                                *((unsigned char*)wo + 0x46) = 0;
                            }

                            // Process stash command
                            SharedStash_TriggerOpen();
                            return true;
                        }
                    }
                }
            }
        }
    }
    return false;
}

bool SharedStash_TriggerOpen() {
    void* hero = GetLocalScreenHero();
    if (!hero || !Readable(hero, 0x80)) {
        Log("SharedStash: could not find local hero");
        return false;
    }

    void* uiPartyMgr = *(void**)0x007ACF90;
    bool bpVis = eng::InterfaceVisible("DSX_backpack_ui");
    if (g_sharedStashActive && bpVis) {
        // Toggle close if already open
        if (uiPartyMgr && Readable(uiPartyMgr, 0x1E8)) {
            g_suppressBackpackSfx = false;
            PlaySpellBookSfx();
            s_toggleBackpack(uiPartyMgr, 0, 0);
        }
        CleanupClientStashUI();
        return true;
    }

    // Cannot open Shared Stash while unconscious, dead, or a ghost
    void* aspect = *(void**)((char*)hero + 0x04);
    if (!aspect || !Readable(aspect, 0xC0) || *(int*)((char*)aspect + 0xA0) != 1 || *(float*)((char*)aspect + 0xB0) <= 0.0f) {
        return false;
    }

    // Uber level requirement: must be > 30.0f
    float uberLevel = GetHeroUberLevel(hero);
    uint32_t heroGoid = *(uint32_t*)((char*)hero + 0x4C);
    Log("SharedStash: command triggered, hero 0x%08lX uberLevel=%.1f", heroGoid, uberLevel);

    if (uberLevel <= 30.0f) {
        g_pendingOpenStash = false;
        g_localStashGoid = 0;
        s_playVoice(hero, "order_out_of_mana", false);
        char buf[128];
        if (IsFrenchLocale()) {
            snprintf(buf, sizeof(buf), "Le coffre partag\xE9 requiert le niveau Uber 30 (Actuel : %.1f).", uberLevel);
        } else {
            snprintf(buf, sizeof(buf), "Shared Stash requires Uber level 30 (Current: %.1f).", uberLevel);
        }
        PrintGameChat(buf);
        return true;
    }

    unsigned curLoc = 0, curGrp = 0;
    if (!IsHeroInTown(hero, &curLoc, &curGrp)) {
        g_pendingOpenStash = false;
        s_playVoice(hero, "order_out_of_mana", false);
        PrintGameChat(IsFrenchLocale()
            ? "Le coffre partag\xE9 ne peut \xEAtre ouvert qu'en ville."
            : "Shared Stash can only be opened in a town.");
        Log("SharedStash: blocked open outside town (hero 0x%08lX loc=%u group=%u)", heroGoid, curLoc, curGrp);
        return true;
    }

    // Suppress spellbook SFX if inventory was not already opened before /stash
    bool wasInvOpen = IsInventoryOpen();
    if (!wasInvOpen) {
        g_suppressBackpackSfx = true;
    }

    // Immediately open the character inventory and replace spellbook/backpack if open
    OpenClientInventoryForStash(hero);

    // Try to open stash immediately if already known and resolved on client
    if (g_localStashGoid != 0) {
        void* stashGo = ResolveGo(g_localStashGoid);
        if (stashGo) {
            if (!s_isServerLocal()) {
                SendStashPacketToServer(heroGoid, kPkt_ReqOpen);
            }
            OpenClientStashUI(hero, stashGo);
            return true;
        } else {
            g_localStashGoid = 0;
        }
    }

    // If local host / singleplayer, create directly
    if (s_isServerLocal()) {
        void* stashGo = GetOrCreateServerStash("local", hero);
        if (stashGo) {
            g_localStashGoid = *(uint32_t*)((char*)stashGo + 0x4C);
            OpenClientStashUI(hero, stashGo);
            return true;
        }
    }

    // Request from server over DirectPlay
    g_pendingOpenStash = true;
    SendStashPacketToServer(heroGoid, kPkt_ReqOpen);
    return true;
}

bool SharedStash_FilterMouse(LPMSG msg) {
    (void)msg;
    return false;
}
