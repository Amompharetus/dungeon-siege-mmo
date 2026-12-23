// tooltipfix.cpp — Fix vanilla LoA spell tooltip "0 to 0" damage inside spellbooks stored in backpacks.
//
// In vanilla DSLOA.exe v1.50 (GoGui tooltip builder at 0x005422AA..0x005422D3):
//   Go* parent = item->GetParent();
//   if (parent != NULL) {
//       if (parent->IsSpellBook() || parent->IsBackpack()) {  // 0x00539796 / 0x005397AD
//           parent = parent->GetParent();                     // BUG: 'if' instead of 'while'
//       }
//   }
//
// When a spell is inside a spellbook that is inside a backpack (spell -> spellbook -> backpack -> hero),
// that single 'if' unwraps only spellbook -> backpack and stops. Because the backpack has no GoActor
// (*(void**)parent == NULL at 0x005422FA, 0x0054295E, 0x005433B2), the tooltip builder skips skill-level
// lookup and formula evaluation, displaying "Damage: 0 to 0" (as well as 0 DPS / un-evaluated mana/reqs).
//
// Fix (client / standalone only):
//   Replace the 35-byte block at 0x005422B0..0x005422D2 with a call to UnwrapTooltipOwner(esi), which
//   loops while cur is a spellbook or backpack (up to 8 hops), returning the owning hero Go* into esi
//   and [ebp-0x2c]. No external jump targets land inside 0x005422B0..0x005422D2.

#include "siegehost.h"
#include "tooltipfix.h"
#include <cstdint>
#include <cstring>

namespace {

static constexpr DWORD kPatchVa  = 0x005422B0;
static constexpr size_t kPatchLen = 35;  // 0x005422B0 .. 0x005422D2 (falls through to 0x005422D3)
static constexpr size_t kGoParentOffset = 0x6C;

using GoBoolFn = BYTE (__thiscall*)(void* go);
static const auto Go_IsSpellBook = (GoBoolFn)0x00539796;
static const auto Go_IsBackpack  = (GoBoolFn)0x005397AD;

static bool Readable(const void* ptr, size_t len) {
    if (!ptr || (uintptr_t)ptr < 0x10000) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(ptr, &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT) return false;
    DWORD prot = mbi.Protect & 0xFF;
    if (prot == PAGE_NOACCESS || prot == PAGE_EXECUTE) return false;
    return (uintptr_t)ptr + len <= (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
}

static void* __fastcall UnwrapTooltipOwner(void* parent) {
    return tooltipfix::UnwrapContainerOwner(
        parent,
        [](void* go) -> bool {
            if (!Readable(go, kGoParentOffset + sizeof(void*))) return false;
            return Go_IsSpellBook(go) != 0 || Go_IsBackpack(go) != 0;
        },
        [](void* go) -> void* {
            return *(void**)((const char*)go + kGoParentOffset);
        });
}

extern "C" void* __cdecl TooltipFix_UnwrapFormulaOwner(void* cur) {
    for (int hop = 0; hop < 8 && cur != nullptr; ++hop) {
        if (!Readable(cur, kGoParentOffset + sizeof(void*))) break;
        if (*(void* const*)cur != nullptr) break;  // already has GoActor
        cur = *(void* const*)((const char*)cur + kGoParentOffset);
    }
    return cur;
}

extern "C" void TooltipFix_UnwrapFormulaEsi();
__asm__(
    ".globl _TooltipFix_UnwrapFormulaEsi\n"
    "_TooltipFix_UnwrapFormulaEsi:\n"
    "  push %eax\n"
    "  push %ecx\n"
    "  push %edx\n"
    "  push %esi\n"
    "  call _TooltipFix_UnwrapFormulaOwner\n"
    "  add $4, %esp\n"
    "  mov %eax, %esi\n"
    "  pop %edx\n"
    "  pop %ecx\n"
    "  pop %eax\n"
    "  ret\n"
);

}  // namespace

void TooltipFixInstall() {
    if (Cfg().role == Role::Server) return;

    // Exact 35 bytes from DSLOA.exe v1.50 (0x005422B0..0x005422D2)
    static const BYTE kExpect[kPatchLen] = {
        0x85, 0xF6,                         // test esi, esi
        0x89, 0x75, 0xD4,                   // mov  [ebp-0x2c], esi
        0x74, 0x1F,                         // je   0x005422D6
        0x8B, 0xCE,                         // mov  ecx, esi
        0xE8, 0xD8, 0x74, 0xFF, 0xFF,       // call 0x00539796 (Go::IsSpellBook)
        0x84, 0xC0,                         // test al, al
        0x75, 0x0B,                         // jne  0x005422CD
        0x8B, 0xCE,                         // mov  ecx, esi
        0xE8, 0xE4, 0x74, 0xFF, 0xFF,       // call 0x005397AD (Go::IsBackpack)
        0x84, 0xC0,                         // test al, al
        0x74, 0x06,                         // je   0x005422D3
        0x8B, 0x76, 0x6C,                   // mov  esi, [esi+0x6c]
        0x89, 0x75, 0xD4                    // mov  [ebp-0x2c], esi
    };

    BYTE* dst = (BYTE*)kPatchVa;
    if (!Readable(dst, kPatchLen) || memcmp(dst, kExpect, kPatchLen) != 0) {
        Log("TooltipFix: byte verify failed at 0x%08lX; skipping patch.", kPatchVa);
        return;
    }

    BYTE patch[kPatchLen];
    memset(patch, 0x90, sizeof(patch));
    patch[0] = 0x8B; patch[1] = 0xCE;                                           // mov ecx, esi
    patch[2] = 0xE8;                                                            // call UnwrapTooltipOwner
    *(int32_t*)(patch + 3) = (int32_t)((DWORD)(void*)&UnwrapTooltipOwner - (kPatchVa + 7));
    patch[7] = 0x8B; patch[8] = 0xF0;                                           // mov esi, eax
    patch[9] = 0x89; patch[10] = 0x75; patch[11] = 0xD4;                        // mov [ebp-0x2c], esi

    DWORD oldProt = 0;
    if (!VirtualProtect(dst, kPatchLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
        Log("TooltipFix: VirtualProtect failed at 0x%08lX (%lu).", kPatchVa, GetLastError());
        return;
    }
    memcpy(dst, patch, kPatchLen);
    VirtualProtect(dst, kPatchLen, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), dst, kPatchLen);

    Log("TooltipFix: installed at 0x%08lX (spellbooks inside backpacks now resolve hero owner for spell tooltips).", kPatchVa);

    // FormulaHelper::EvaluateFormula (0x0061B68E) resolves #magic / #cmagic / #nmagic from
    // spell->GetParent(), unwrapping only ONCE when GoActor is NULL (stopping on the backpack
    // and evaluating #magic = 0, e.g. Incinerate showing "2-3"). Patch all 3 sites to walk the
    // full container chain up to the hero Go*.
    static const DWORD kFormulaSites[3] = { 0x0061BC61, 0x0061BCB5, 0x0061BD07 };
    static const BYTE kFormulaExpect[7] = { 0x39, 0x1E, 0x75, 0x03, 0x8B, 0x76, 0x6C };
    int formulaPatched = 0;
    for (DWORD va : kFormulaSites) {
        BYTE* p = (BYTE*)va;
        if (!Readable(p, sizeof(kFormulaExpect)) || memcmp(p, kFormulaExpect, sizeof(kFormulaExpect)) != 0) {
            Log("TooltipFix: FormulaHelper byte verify failed at 0x%08lX; skipping.", va);
            continue;
        }
        BYTE fp[7] = { 0xE8, 0, 0, 0, 0, 0x90, 0x90 };
        int32_t rel = (int32_t)((DWORD)(void*)&TooltipFix_UnwrapFormulaEsi - (va + 5));
        memcpy(fp + 1, &rel, 4);
        DWORD oldP = 0;
        if (VirtualProtect(p, sizeof(fp), PAGE_EXECUTE_READWRITE, &oldP)) {
            memcpy(p, fp, sizeof(fp));
            VirtualProtect(p, sizeof(fp), oldP, &oldP);
            FlushInstructionCache(GetCurrentProcess(), p, sizeof(fp));
            ++formulaPatched;
        }
    }
    Log("TooltipFix: patched %d/3 FormulaHelper #magic unwrap sites (backpack spellbook damage now scales with hero magic).", formulaPatched);
}
