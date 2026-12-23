#pragma once

// The stdio MCP server: translates tool calls into engine commands over the local socket.
// Speaks MCP 2026-07-28 (stateless, per-request _meta) and the initialize-handshake revisions
// up to 2025-11-25.

#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

#include "aether/core/json_value.h"

namespace aether::mcp {

inline constexpr const char* kProtocolVersion = "2026-07-28";

struct BridgeOptions {
    std::filesystem::path socket;      // empty: the per-user default
    std::filesystem::path project = ".";
    std::filesystem::path executable;  // `aether`, to start an engine; empty: never start one
    bool empty = false;                // an engine started here opens no default scene
    std::string session;               // empty: derived from the client's name
    std::vector<std::string> scopes;   // empty: everything
    std::chrono::milliseconds call_timeout{120'000};
    std::chrono::milliseconds start_timeout{15'000};
};

// The tools/list array, generated from the command registry.
Json tool_list();

// Serves until `input` reaches end of file. Returns a process exit code.
int run_bridge(BridgeOptions options, int input, int output);

}  // namespace aether::mcp
