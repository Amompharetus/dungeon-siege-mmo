#pragma once

// Server-side in-game chat logger (public, lobby, and private/whisper messages).
// Captures UIGameConsole::RSChat / RSChatPlayer and UIMultiplayer::RSChat / RSChatPlayer
// on the server and posts them asynchronously to SiegePortal POST /api/shard/chat.
// Completely dormant on clients.
void ChatLog_Init();
