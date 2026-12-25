// chatlog.cpp - Server-side chat capture (public, lobby, and private/whisper messages).
//
// Hooks all four server-side FuBi chat RPCs in DSLOA.exe (v1.50):
//   - 0x0050DED2  UIGameConsole::RSChat(const gpwstring&)              -> channel "public"
//   - 0x0050E0AE  UIGameConsole::RSChatPlayer(const gpwstring&, Player*) -> channel "whisper"
//   - 0x0048CEE7  UIMultiplayer::RSChat(const gpwstring&)              -> channel "lobby"
//   - 0x0048CFD8  UIMultiplayer::RSChatPlayer(const gpwstring&, Player*) -> channel "lobby_whisper"
//
// Pushes captured messages asynchronously on a background worker thread to
// SiegePortal POST /api/shard/chat (authenticated with X-Shard-Id and X-Shard-Key).
// Completely dormant on clients (Role::Client / Role::None).

#include "chatlog.h"
#include "levelannounce_logic.h"
#include "siegehost.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>

namespace {

struct gpwstring {
    const wchar_t* p;
};

struct ChatEvent {
    std::string channel;  // "public", "whisper", "lobby", "lobby_whisper"
    std::string sender;   // parsed from "Name: text" if present
    std::string target;   // target player name for whisper/lobby_whisper
    std::string message;  // message text (after "Name: " if split, else full)
    std::string raw;      // full raw UTF-8 string
};

constexpr uintptr_t kGameRSChat        = 0x0050DED2;
constexpr uintptr_t kGameRSChatPlayer  = 0x0050E0AE;
constexpr uintptr_t kMpRSChat          = 0x0048CEE7;
constexpr uintptr_t kMpRSChatPlayer    = 0x0048CFD8;

// All 4 FuBi RPC prologues are identical: 55 8B EC 83 EC 18 (push ebp; mov ebp,esp; sub esp,18h)
const BYTE kExpectedPrologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x18 };

typedef void (__thiscall* RSChatFn)(void* self, const gpwstring* msg);
typedef void (__thiscall* RSChatPlayerFn)(void* self, const gpwstring* msg, void* targetPlayer);

RSChatFn       g_origGameRSChat       = nullptr;
RSChatPlayerFn g_origGameRSChatPlayer = nullptr;
RSChatFn       g_origMpRSChat         = nullptr;
RSChatPlayerFn g_origMpRSChatPlayer   = nullptr;

CRITICAL_SECTION      g_cs;
bool                  g_csInit  = false;
HANDLE                g_event   = nullptr;
HANDLE                g_thread  = nullptr;
bool                  g_enabled = false;
std::deque<ChatEvent> g_queue;

bool MemReadable(const void* p, size_t n) {
    if (!p || (uintptr_t)p < 0x10000) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(p, &mbi, sizeof mbi)) return false;
    if (mbi.State != MEM_COMMIT) return false;
    const DWORD ok = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                     PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!(mbi.Protect & ok)) return false;
    if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    return (const char*)p + n <= (const char*)mbi.BaseAddress + mbi.RegionSize;
}

std::string WideToUtf8(const wchar_t* w) {
    if (!w || !MemReadable(w, sizeof(wchar_t)) || !*w) return "";
    // Measure safely up to 1024 wchars
    size_t wlen = 0;
    while (wlen < 1024 && MemReadable(w + wlen, sizeof(wchar_t)) && w[wlen] != 0) {
        ++wlen;
    }
    if (wlen == 0) return "";
    int needed = WideCharToMultiByte(CP_UTF8, 0, w, (int)wlen, nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return "";
    std::string out((size_t)needed, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, (int)wlen, &out[0], needed, nullptr, nullptr);
    return out;
}

std::string ReadTargetName(void* targetPlayer) {
    if (!targetPlayer || !MemReadable((const char*)targetPlayer + 0x58, sizeof(void*))) return "";
    const wchar_t* w = *(const wchar_t* const*)((const char*)targetPlayer + 0x58);
    return WideToUtf8(w);
}

std::string JsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
                    out += buf;
                } else {
                    out.push_back((char)c);
                }
                break;
        }
    }
    return out;
}

std::string BuildChatJson(const ChatEvent& ev) {
    return "{\"channel\":\"" + JsonEscape(ev.channel) +
           "\",\"sender\":\"" + JsonEscape(ev.sender) +
           "\",\"target\":\"" + JsonEscape(ev.target) +
           "\",\"message\":\"" + JsonEscape(ev.message) +
           "\",\"raw\":\"" + JsonEscape(ev.raw) + "\"}";
}

void RecordChat(const char* channel, const gpwstring* msg, void* targetPlayer) {
    if (!g_enabled || !g_csInit || !msg || !MemReadable(msg, sizeof(gpwstring))) return;
    std::string raw = WideToUtf8(msg->p);
    if (raw.empty()) return;

    ChatEvent ev;
    ev.channel = channel ? channel : "public";
    ev.raw     = raw;
    ev.message = raw;
    if (targetPlayer) {
        ev.target = ReadTargetName(targetPlayer);
    }

    // Standard Dungeon Siege chat format is "<PlayerName>: <message>" or "<Name> -> <Target>: <message>"
    size_t colon = raw.find(": ");
    if (colon != std::string::npos && colon > 0 && colon <= 64) {
        ev.sender  = raw.substr(0, colon);
        ev.message = raw.substr(colon + 2);
        // Strip leading '<' / trailing '>' if formatted like "<Name>: msg"
        if (ev.sender.size() >= 2 && ev.sender.front() == '<' && ev.sender.back() == '>') {
            ev.sender = ev.sender.substr(1, ev.sender.size() - 2);
        }
    }

    EnterCriticalSection(&g_cs);
    if (g_queue.size() < 256) {
        g_queue.push_back(std::move(ev));
        if (g_event) SetEvent(g_event);
    }
    LeaveCriticalSection(&g_cs);
}

bool PostChatHttp(const ChatEvent& ev, int& outStatus) {
    outStatus = 0;
    const Config& cfg = Cfg();
    if (cfg.portalHubUrl.empty() || cfg.portalShardId.empty() || cfg.portalShardKey.empty()) {
        return false;
    }
    std::string host, port;
    if (!levelannounce::ParsePortalUrl(cfg.portalHubUrl, host, port)) {
        return false;
    }

    struct addrinfo hints{}, *res = nullptr;
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) {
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
        closesocket(s);
        freeaddrinfo(res);
        return false;
    }
    freeaddrinfo(res);

    std::string body = BuildChatJson(ev);
    std::string req  = "POST /api/shard/chat HTTP/1.1\r\n"
                       "Host: " + host + ":" + port + "\r\n"
                       "X-Shard-Id: " + cfg.portalShardId + "\r\n"
                       "X-Shard-Key: " + cfg.portalShardKey + "\r\n"
                       "Content-Type: application/json\r\n"
                       "Content-Length: " + std::to_string(body.size()) + "\r\n"
                       "Connection: close\r\n\r\n" + body;

    size_t totalSent = 0;
    while (totalSent < req.size()) {
        int n = send(s, req.data() + totalSent, (int)(req.size() - totalSent), 0);
        if (n <= 0) {
            closesocket(s);
            return false;
        }
        totalSent += (size_t)n;
    }

    std::string resp;
    char buf[512];
    int n = 0;
    while ((n = recv(s, buf, sizeof(buf), 0)) > 0) {
        resp.append(buf, (size_t)n);
        if (resp.size() >= 2048) break;
    }
    closesocket(s);

    if (resp.size() < 12) return false;
    size_t sp = resp.find(' ');
    if (sp == std::string::npos || sp + 3 >= resp.size()) return false;
    outStatus = atoi(resp.c_str() + sp + 1);
    return true;
}

DWORD WINAPI ChatWorkerThread(LPVOID) {
    for (;;) {
        WaitForSingleObject(g_event, 2000);
        for (;;) {
            ChatEvent ev;
            bool hasItem = false;
            EnterCriticalSection(&g_cs);
            if (!g_queue.empty()) {
                ev = std::move(g_queue.front());
                g_queue.pop_front();
                hasItem = true;
            }
            LeaveCriticalSection(&g_cs);
            if (!hasItem) break;

            int status = 0;
            bool ok = PostChatHttp(ev, status);
            if (!ok || status >= 400) {
                Log("ChatLog: failed posting [%s] message (http %d)", ev.channel.c_str(), status);
            }
        }
    }
    return 0;
}

void __fastcall HookGameRSChat(void* self, void*, const gpwstring* msg) {
    RecordChat("public", msg, nullptr);
    if (g_origGameRSChat) g_origGameRSChat(self, msg);
}

void __fastcall HookGameRSChatPlayer(void* self, void*, const gpwstring* msg, void* targetPlayer) {
    RecordChat("whisper", msg, targetPlayer);
    if (g_origGameRSChatPlayer) g_origGameRSChatPlayer(self, msg, targetPlayer);
}

void __fastcall HookMpRSChat(void* self, void*, const gpwstring* msg) {
    RecordChat("lobby", msg, nullptr);
    if (g_origMpRSChat) g_origMpRSChat(self, msg);
}

void __fastcall HookMpRSChatPlayer(void* self, void*, const gpwstring* msg, void* targetPlayer) {
    RecordChat("lobby_whisper", msg, targetPlayer);
    if (g_origMpRSChatPlayer) g_origMpRSChatPlayer(self, msg, targetPlayer);
}

bool InstallDetour6(uintptr_t targetAddr, void* hookFn, void** outTramp, const char* name) {
    BYTE* src = (BYTE*)targetAddr;
    if (memcmp(src, kExpectedPrologue, 6) != 0) {
        Log("ChatLog: %s @ 0x%08lX unexpected prologue (%02X %02X %02X %02X %02X %02X), skipping.",
            name, (unsigned long)targetAddr, src[0], src[1], src[2], src[3], src[4], src[5]);
        return false;
    }

    BYTE* tramp = (BYTE*)VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return false;
    memcpy(tramp, src, 6);
    tramp[6] = 0xE9;
    *(int32_t*)(tramp + 7) = (int32_t)((src + 6) - (tramp + 11));
    FlushInstructionCache(GetCurrentProcess(), tramp, 16);

    DWORD oldProt = 0;
    if (!VirtualProtect(src, 6, PAGE_EXECUTE_READWRITE, &oldProt)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        return false;
    }
    src[0] = 0xE9;
    *(int32_t*)(src + 1) = (int32_t)((BYTE*)hookFn - (src + 5));
    src[5] = 0x90;
    VirtualProtect(src, 6, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), src, 6);

    *outTramp = tramp;
    return true;
}

}  // namespace

void ChatLog_Init() {
    if (Cfg().role != Role::Server) return;
    if (Cfg().portalHubUrl.empty() || Cfg().portalShardId.empty() || Cfg().portalShardKey.empty()) {
        Log("ChatLog: disabled (Portal HubUrl/ShardId/ShardKey not configured).");
        return;
    }
    std::string host, port;
    if (!levelannounce::ParsePortalUrl(Cfg().portalHubUrl, host, port)) {
        Log("ChatLog: disabled (unsupported Portal HubUrl '%s').", Cfg().portalHubUrl.c_str());
        return;
    }

    if (!g_csInit) {
        InitializeCriticalSection(&g_cs);
        g_csInit = true;
    }
    if (!g_event) {
        g_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    }
    if (!g_thread) {
        g_thread = CreateThread(nullptr, 0, ChatWorkerThread, nullptr, 0, nullptr);
    }

    int hooked = 0;
    if (InstallDetour6(kGameRSChat,       (void*)HookGameRSChat,       (void**)&g_origGameRSChat,       "UIGameConsole::RSChat"))       ++hooked;
    if (InstallDetour6(kGameRSChatPlayer, (void*)HookGameRSChatPlayer, (void**)&g_origGameRSChatPlayer, "UIGameConsole::RSChatPlayer")) ++hooked;
    if (InstallDetour6(kMpRSChat,         (void*)HookMpRSChat,         (void**)&g_origMpRSChat,         "UIMultiplayer::RSChat"))       ++hooked;
    if (InstallDetour6(kMpRSChatPlayer,   (void*)HookMpRSChatPlayer,   (void**)&g_origMpRSChatPlayer,   "UIMultiplayer::RSChatPlayer")) ++hooked;

    g_enabled = (hooked > 0);
    Log("ChatLog: %s (%d/4 chat RPCs hooked, posting to %s:%s as shard '%s').",
        g_enabled ? "enabled" : "FAILED", hooked, host.c_str(), port.c_str(), Cfg().portalShardId.c_str());
}
