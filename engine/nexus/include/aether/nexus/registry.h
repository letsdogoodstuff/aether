#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"
#include "aether/core/id.h"
#include "aether/core/typed.h"
#include "aether/nexus/shape.h"

namespace aether::nexus {

enum class CommandKind : std::uint8_t { query, mutation, job };

struct Call;  // what a handler sees; internal to nexus

struct Reply {
    Json result = Json::make_object();
    std::vector<EntityId> affected{};
    Json::Array warnings{};
    std::vector<TypedResult> typed{};  // for a script only (Call::script): arrays that it gets as typed arrays
    // Set by queries whose work goes on elsewhere, such as rendering: starts it, and calls back once, from any
    // thread, with the result and further warnings. Nothing may touch the engine then.
    std::function<void(std::function<void(Result<Reply>)>)> later{};
};

struct CommandSpec {
    std::string name;
    // A shipped game registers these and no others: what its scripts may call, and what its player needs.
    bool game = false;
    int version = 1;
    std::string doc;
    CommandKind kind = CommandKind::query;
    Shape args = shape::object({});
    Shape result = shape::object({});
    std::string permission{};  // scope needed; empty: any session
    bool undoable = false;
    bool dry_run = false;
    bool dev_only = false;
    bool in_txn = false;       // may carry a "txn" in the envelope
    Result<Reply> (*handler)(Call&) = nullptr;
};

class Registry {
public:
    void add(CommandSpec spec);
    void keep_game_commands();  // drops those not marked `game`
    const CommandSpec* find(std::string_view name) const;
    const std::vector<CommandSpec>& all() const { return specs_; }

private:
    std::vector<CommandSpec> specs_;
};

// Every command this build has. CLI help, MCP schemas and validation all come from here.
const Registry& builtin_registry();

// One scene.apply operation; the entity.* commands take the same arguments.
struct OpSpec {
    std::string name;
    std::string doc;
    Shape args;
};
const std::vector<OpSpec>& scene_ops();

Json describe_command(const CommandSpec& spec);
std::string command_help(const CommandSpec& spec);

}  // namespace aether::nexus
