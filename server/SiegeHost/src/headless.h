#pragma once
#include <string>

// Server-only headless 3D render suppression & high-resolution frame pacer (1.5.60).
// Completely dormant when Role != Role::Server.
void Headless_Init();
void Headless_OnFrameBoundary();
std::string Headless_HeartbeatLines();
