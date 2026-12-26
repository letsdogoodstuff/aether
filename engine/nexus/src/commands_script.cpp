// Scripts in the simulation, and the commands that check and describe them.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <format>
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <set>
#include <tuple>

#include "aether/assets/database.h"
#include "aether/assets/texture.h"
#include "aether/platform/files.h"
#include "aether/platform/process.h"
#include "aether/scene/schema.h"
#include "aether/script/runtime.h"
#include "aether/script/toolchain.h"
#include "aether/ui/ui.h"
#include "input_system.h"
#include "internal.h"
#include "net_system.h"

namespace aether::nexus {
namespace {

namespace fs = std::filesystem;

// Half the width and height, each texel the mean of four.
void halve(assets::Mip& mip) {
    const std::uint32_t width = std::max(1u, mip.width / 2), height = std::max(1u, mip.height / 2);
    assets::LargeVector<std::uint8_t> out(std::size_t{width} * height * 4);
    for (std::uint32_t y = 0; y < height; ++y)
        for (std::uint32_t x = 0; x < width; ++x)
            for (std::uint32_t c = 0; c < 4; ++c) {
                const auto at = [&](std::uint32_t dx, std::uint32_t dy) {
                    return unsigned{mip.bytes[(std::size_t{std::min(mip.height - 1, y * 2 + dy)} * mip.width + std::min(mip.width - 1, x * 2 + dx)) * 4 + c]};
                };
                out[(std::size_t{y} * width + x) * 4 + c] = static_cast<std::uint8_t>((at(0, 0) + at(1, 0) + at(0, 1) + at(1, 1) + 2) / 4);
            }
    mip = {width, height, std::move(out)};
}
using script::Compiled, script::Diagnostic;

// What a script may do through aether.call: ask about the scene, change the running one, and ask and tell the
// simulation. Nothing that reaches files (but the game's own documents, by name), the project, pictures or the window.
constexpr std::string_view kAllowed[]{"scene.query", "scene.apply", "entity.create", "entity.set", "entity.patch", "entity.remove", "entity.destroy",
                                      "entity.reparent", "entity.duplicate", "sim.raycast", "sim.contacts", "sim.impulse", "sim.move",
                                      "sim.motion", "sim.velocity", "sim.place", "sim.animation", "sim.sees", "game.restart", "game.quit", "game.read",
                                      "nav.go", "nav.stop", "nav.state", "nav.path",
                                      "animator.play", "game.save", "game.load", "game.pause", "game.saves", "game.load_level", "game.carried",
                                      "audio.play", "audio.stop", "audio.volume",
                                      "terrain.add", "terrain.remove", "terrain.query", "terrain.status",
                                      "net.host", "net.join", "net.leave", "net.send", "net.peers", "net.code", "net.addresses", "net.drop", "net.new_code",
                                      "assets.instantiate", "game.call", "game.cursor", "ui.drag", "ui.focus", "ui.scroll", "ui.type", "game.pick", "game.picked", "game.assets", "game.forget", "author.load", "author.file", "author.unload", "author.send", "author.area", "author.status", "mesh.set", "mesh.remove", "mesh.list", "document.list", "document.read", "document.remove", "document.write"};

std::vector<const CommandSpec*> allowed_commands() {
    std::vector<const CommandSpec*> out;
    for (const std::string_view name : kAllowed)
        if (const CommandSpec* spec = builtin_registry().find(name)) out.push_back(spec);
    return out;
}

// ---- aether.d.ts, from the schemas that validate components and commands

std::string literal(std::string_view s) { return write_json(Json(s)); }
std::string comment(std::string_view doc, std::string_view indent) {
    if (doc.empty()) return "";
    std::string text(doc);
    for (std::size_t at = 0; (at = text.find("*/", at)) != std::string::npos;) text.replace(at, 2, "* /");
    for (char& c : text)
        if (c == '\n') c = ' ';
    return std::format("{}/** {} */\n", indent, text);
}

// `input`: in the forms commands take, which are more than those they give.
std::string field_type(const scene::FieldSchema& f, bool input) {
    using scene::FieldType;
    switch (f.type) {
        case FieldType::boolean: return "boolean";
        case FieldType::number: return input && f.unit == "rad" ? "Angle" : "number";
        case FieldType::string:
        case FieldType::asset: return "string";
        case FieldType::enumeration: {
            std::string out;
            for (const std::string_view v : f.enum_values) out += (out.empty() ? "" : " | ") + literal(v);
            return out;
        }
        case FieldType::vec3: return "Vec3";
        case FieldType::color: return input ? "Color" : "Vec3";
        case FieldType::rotation: return input ? "Rotation" : "Quat";
        case FieldType::json: return "Record<string, number | boolean | string | Vec3>";
        case FieldType::list:  // the two of the Animator
            return f.name == "events" ? "{ clip: string; time: number; name: string }[]"
                                      : "{ clip?: string; from?: string; weight?: number; speed?: number; loop?: boolean; time?: number; blend_in?: number; blend_out?: number; "
                                        "restart?: number; additive?: boolean; reference?: { clip: string; time?: number } }[]";
    }
    return "unknown";
}

// `given`: a result, whose fields are there unless said otherwise. In arguments only the required ones must be.
std::string shape_type(const Shape& s, bool given = false) {
    switch (s.kind) {
        case ShapeKind::any: return "any";
        case ShapeKind::boolean: return "boolean";
        case ShapeKind::integer:
        case ShapeKind::number: return "number";
        case ShapeKind::string: {
            if (s.values.empty()) return "string";
            std::string out;
            for (const std::string& v : s.values) out += (out.empty() ? "" : " | ") + literal(v);
            return out;
        }
        case ShapeKind::array: {
            if (s.items.empty()) return "any[]";
            const std::string item = shape_type(s.items.front(), given);
            if (s.min == 3 && s.max == 3 && item == "number") return "Vec3";
            return item.find(' ') != std::string::npos ? "(" + item + ")[]" : item + "[]";
        }
        case ShapeKind::object: {
            std::string out = "{";
            for (const Field& f : s.fields) out += std::format(" {}{}: {};", f.name, f.required || given ? "" : "?", shape_type(f.shape, given));
            return out + " }";
        }
        case ShapeKind::map: return "Record<string, any>";
        case ShapeKind::components: return "ComponentsInput";
        case ShapeKind::component_name: return "ComponentName";
    }
    return "any";
}

std::string make_types(const input::Map& map) {
    std::string out =
        "// Generated from the engine's schemas by script.types. Do not edit.\n\n"
        "type Vec3 = [number, number, number];\n"
        "type Quat = [number, number, number, number];\n"
        "type EntityId = string;\n"
        "type Angle = number | { deg: number } | { rad: number };\n"
        "type Rotation = Quat | { deg: Vec3 } | { rad: Vec3 };\n"
        "type Color = Vec3 | { srgb: string };\n\n"
        "// A run repeats: Math.random has a seed of the run, Date tells the time of the simulation, there is no performance.\n"
        "// Entities with one file share its variables; those outside state begin anew when the file is saved.\n\n";
    for (const bool input : {false, true}) {
        out += input ? "/** Components as commands take them. */\ninterface ComponentsInput {\n" : "/** Components as read and written through an entity. Lengths in metres, angles in radians. */\ninterface Components {\n";
        for (const scene::ComponentSchema& c : scene::component_schemas()) {
            out += comment(c.doc, "  ");
            out += std::format("  {}{}: {{\n", c.name, input ? "?" : "");
            for (const scene::FieldSchema& f : c.fields) {
                std::string doc(f.doc);
                if (!f.unit.empty()) doc += std::format(" ({})", f.unit);
                if (f.min && f.max) doc += std::format(" [{} to {}]", *f.min, *f.max);
                out += comment(doc, "    ");
                out += std::format("    {}{}: {};\n", f.name, input ? "?" : "", field_type(f, input));
            }
            out += "  };\n";
        }
        out += "}\n";
    }
    out += "type ComponentName = keyof Components;\n\n";

    out += "/** One operation of scene.apply. */\ntype Operation =";
    for (const OpSpec& op : scene_ops()) {
        Shape args = op.args;
        out += std::format("\n  | ({{ op: {} }} & {})", literal(op.name), shape_type(args));
    }
    out += ";\n\ninterface Commands {\n";
    for (const CommandSpec* spec : allowed_commands()) {
        std::string args = shape_type(spec->args);
        if (spec->name == "scene.apply") {
            Shape rest = spec->args;
            std::erase_if(rest.fields, [](const Field& f) { return f.name == "ops"; });
            args = "{ ops: Operation[] } & " + shape_type(rest);
        }
        // A script may give these as typed arrays too.
        if (spec->name == "mesh.set")
            for (std::size_t at = 0; (at = args.find("number[]", at)) != std::string::npos;) args.replace(at, 8, "NumberList");
        if (spec->name == "terrain.query")
            for (std::size_t at = 0; (at = args.find("number[]", at)) != std::string::npos;) args.replace(at, 8, "NumberList");
        if (spec->name == "terrain.add")
            for (std::size_t at = 0; (at = args.find("any[]", at)) != std::string::npos;) args.replace(at, 5, "TerrainStroke[]");
        out += comment(spec->doc, "  ");
        Shape answer = spec->result;
        // In a script it changes the running scene, which has no journal.
        if (spec->name == "animator.play") std::erase_if(answer.fields, [](const Field& f) { return f.name == "entry"; });
        std::string result = answer.fields.empty() ? "Record<string, any>" : shape_type(answer, true);
        if (spec->name == "terrain.query")
            result = "{ count: number; heights?: Float32Array; solid?: Uint8Array; materials?: Int32Array; counts?: Int32Array; distances?: Float32Array; normals?: Float32Array }";
        // A ray that hits nothing has only `hit`, a clear way only `sees`.
        if (spec->name == "sim.raycast" || spec->name == "sim.sees")
            for (std::size_t at = result.find(": "); (at = result.find(": ", at + 2)) != std::string::npos;)
                if (result[at - 1] != '?') result.insert(at++, "?");
        out += std::format("  {}: {{ args: {}; result: {} }};\n", literal(spec->name), args, result);
    }
    out += "}\n\n// The actions of input.json.\n";
    std::string all, axes;
    for (const auto& [name, action] : map.actions) {
        all += (all.empty() ? "" : " | ") + literal(name);
        if (action.kind != input::Kind::button) axes += (axes.empty() ? "" : " | ") + literal(name);
    }
    out += std::format("type ActionName = {};\ntype AxisName = {};\n", all, axes.empty() ? "never" : axes);
    out += R"ts(interface Input {
  /** [x right, y forward], no longer than 1. */
  readonly move: [number, number];
  /** [right, up]: how far to turn in this tick, in degrees. */
  readonly look: [number, number];
  axis(name: AxisName): [number, number];
  held(name: ActionName): boolean;
  /** True in the one tick in which it went down. */
  pressed(name: ActionName): boolean;
  released(name: ActionName): boolean;
  /** The mouse, for a game that is played by pointing: null unless game.cursor has freed it (sim.input gives it without a window). */
  readonly pointer: Pointer | null;
}

type PointerButton = "left" | "right" | "middle";

interface Pointer {
  /** In the picture: 0,0 its top left corner, 1,1 its bottom right one. */
  readonly x: number;
  readonly y: number;
  /** Width over height of the picture. */
  readonly aspect: number;
  /** Pixels of the display from the picture's top to its bottom: a drag of 4 pixels is 4 / height. */
  readonly height: number;
  /** Notches of the wheel in this tick; positive away from the user. */
  readonly wheel: number;
  /** A screen of ui() has it: it is over something to press, or a menu is open, or a button went down there. A script
      without `always` sees no such button, and no wheel over a screen. */
  readonly over_ui: boolean;
  held(button?: PointerButton): boolean;
  pressed(button?: PointerButton): boolean;
  released(button?: PointerButton): boolean;
  /** From the camera through the pointer, for sim.raycast: aether.call("sim.raycast", { ...pointer.ray!, max_distance: 100 }).
      Null if the scene has no camera. As the camera was when the script asks. */
  readonly ray: { readonly origin: [number, number, number]; readonly direction: [number, number, number] } | null;
}

/** An entity of the running scene. Reading and writing a component's field through it acts on the scene at once. */
declare class Entity {
  private constructor();
  readonly id: EntityId;
  readonly path: string;
  /** False once it has been destroyed. */
  readonly exists: boolean;
  has(name: ComponentName): boolean;
  get<K extends ComponentName>(name: K): Components[K] | undefined;
  /** Relative to the parent. */
  readonly transform: Components["Transform"];
  /** For an entity with an Animator: plays the clip from its start, going over from what is shown. */
  readonly animator: { play(clip: string, options?: { blend?: number; loop?: boolean; speed?: number; time?: number; layer?: number; from?: string; weight?: number;
    additive?: boolean; reference?: { clip: string; time?: number }; blend_out?: number }): void };
  /** A sound at this entity, from the next tick; no AudioSource needed. With variants, one of clip and them is taken by
      the script's random numbers. Returns the voice, for audio.stop. */
  play(clip: string, options?: { volume?: number; pitch?: number; loop?: boolean; while_paused?: boolean; variants?: string[]; min_distance?: number; max_distance?: number }): number;
  /** The clips it is in, the last being the one its Animator names. */
  /** Without a layer: the Animator's own clips. */
  animation(layer?: number): Commands["sim.animation"]["result"]["playing"];
  /** A message for on_message of this entity's script, delivered in this tick after all updates. False if it is gone. */
  send(name: string, data?: Data): boolean;
}

/** What a message carries: a copy of it, as JSON, up to 4 KB. An entity in it arrives as its ID, which find() takes. */
type Data = null | boolean | number | string | Entity | readonly Data[] | { readonly [key: string]: Data | undefined };

declare const game: {
  /** Goes on in another scene of the project when this tick is over: its scripts start anew. `carried` (JSON, up to 64 KB)
      is read there as game.carried. */
  load_level(path: string, carried?: unknown): void;
  /** What load_level brought to this scene; null in the first. */
  readonly carried: any;
  /** A function that the project's C++ (game/) registered with game.fn: what it returns. */
  call(name: string, args?: unknown): any;
  /** What the C++ shows to menus (game.view); null if nothing. */
  read(): any;
};

/** What happened at the network table. A host: hosting, join, back, message, leave, failed. A player: joined (peer:
    one's own number, name: the host's), message, lost, failed. The host is peer 1. "error": this script's on_net or
    on_message failed on what player `peer` sent; reason says how.

    Who a player is: at a host, "join" and "back" bring `who`, 32 characters that stand for the player's key at this
    table. It is the same every evening and cannot be claimed by anybody without that key: keep seats, roles and private
    notes under `who`. `name` is what they call themselves and PROVES NOTHING: never give anything to a name. A player's
    second computer, or one set up anew, has another `who`: let the host say "this is Ann" and keep both. "back": the same
    key came again while its old connection was still held; the newer one has the seat, under the same `peer`, and there
    is no "leave" or "join". */
interface NetEvent {
  type: "hosting" | "joined" | "join" | "back" | "leave" | "message" | "lost" | "failed" | "error";
  /** Of join and back, at the host: see above. */
  who?: string;
  /** Of hosting: the table's id. Keep it with the campaign (in state that is saved) and give it to host() next time. */
  table?: string;
  peer?: number;
  name?: string;
  /** Of a message: its text, or its bytes. */
  data?: string | ArrayBuffer;
  reason?: string;
}

/** Network play: one host, its players, who talk to the host alone. network.json: {"enabled": true}. A message arrives
    whole and in order, or the connection ends. A name proves nothing about who sent it.
    For the home network, not for the internet yet.
    A host hears each player at a measured pace: about ten short messages a tick, fewer when they are long or what the
    script does with them is slow. What waits is heard later. */
declare const net: {
  /** max_message_kb: most of one message of a player, default 64; a longer one puts the player out. */
  /** `table`: the id that an earlier "hosting" event brought; without it every player is somebody new. */
  host(options?: { name?: string; players?: number; max_message_kb?: number; table?: string }): void;
  /** `code`: what the host's player passes on. */
  join(address: string, options: { code: string; name?: string }): void;
  /** The room code of the table this run hosts, to show: only in ui(), so that it gets into no save and no record. */
  code(): string;
  /** Where guests on the same network reach the table this run hosts ("address:port"), to show; empty: this machine
      alone. A table is open to others only with "lan": true in network.json, under aether run only with --lan. */
  addresses(): string[];
  leave(): void;
  /** The host puts a player out, who is told the reason. To keep them out: newCode(). */
  drop(player: number, reason?: string): boolean;
  /** A new room code for the host's table; the old one ends, and who is at the table stays. */
  newCode(): void;
  /** To the host, or from the host to one player or all. False when there is nobody by that number. */
  send(data: string | ArrayBuffer | ArrayBufferView, to?: number): boolean;
  peers(): { role: "" | "host" | "player"; me: number; peers: { id: number; name: string }[] };
};

/** What a script by somebody else than the game's makers sent with game.send(name, data). It is that person's word: check
    `name` and all of `data` before you do anything by it. `author` is who, as you gave it to authors.load. */
interface AuthorMessage { readonly author: string; readonly name: string; readonly from: Entity; readonly data: any }
/** Scripts by others: a player's, or what an AI writes while people play. JavaScript, never TypeScript. You say who an
    author is: one heap of 8 MB, one budget a tick after the game's own scripts. Such a script sees and moves its
    entity and what is below it, and can send to on_author here; it has no aether, net, scene or input. They run on the
    host only. Switching one off is the host's: author.off, from the game's C++ or a tool. Only for people who know each
    other and an AI that the host started: before strangers can share scripts, these need a process of their own (the engine's
    docs/scripting/authors.md, "What this does not protect from"). */
declare const authors: {
  /** Onto an entity; another one replaces it. Throws with the reason if it cannot run; what was there then goes on.
      `author`, here and below: who it is. Of a player that is `who` of on_net, never the name they give, which proves
      nothing; of an AI any word of your own. `name` is what is shown for them, behind the beginning of `author`. */
  load(author: string, entity: Entity | string, javascript: string, name?: string): void;
  /** A file that this author's scripts may import as "./name.js", for those loaded after it. */
  file(author: string, name: string, javascript: string): void;
  /** The script with its state and its screen; without an entity all of this author's, the files too. */
  unload(author: string, entity?: Entity | string): void;
  /** To on_message(name, data) of an author's script. */
  send(author: string, entity: Entity | string, name: string, data?: Data): void;
  /** Where its ui() may show, [x, y, width, height] of the picture, each 0 to 1; the author's name is above it. None: nowhere. */
  area(author: string, area?: [number, number, number, number]): void;
  /** `ms` (a tick) and `memory_mb` are there in ui() only: they differ from computer to computer. */
  status(author: string): { author: string; off: boolean; why?: string; errors: number; ms?: number; memory_mb?: number; scripts: { entity: EntityId; entity_path?: string; running: boolean; error?: string; resting?: string }[] };
};

declare const scene: {
  /** A message for every script that has on_message, the sender's too. */
  send(name: string, data?: Data): void;
};

interface EntityRef { readonly __entity: string }
interface Range { readonly __range: Vec3 }
/** A parameter that names an entity, by path or ID. */
declare function entityRef(path: string): EntityRef;
/** A number parameter with limits. */
declare function range(value: number, min: number, max: number): Range;
/** The entity at a path ("/house/door") or with an ID. Throws if there is none. */
declare function find(path: string): Entity;
declare function tryFind(path: string): Entity | undefined;

type NumberList = number[] | Float32Array | Float64Array | Uint32Array | Uint16Array | Uint8Array | Int32Array | Int16Array | Int8Array;
type TerrainMaterial = { name: string; color: Vec3; color2?: Vec3; roughness?: number; emissive?: Vec3 };
type TerrainShape =
  | { kind: "ground"; from: [number, number]; to: [number, number]; height: number; relief?: number; scale?: number }
  | { kind: "box"; min: Vec3; max: Vec3; round?: number }
  | { kind: "sphere"; center: Vec3; radius: number }
  | { kind: "path"; points: Vec3[]; radius: number | number[]; flat?: boolean }
  | { kind: "hill"; center: Vec3; radius: number; height: number; plateau?: number }
  | { kind: "prism"; points: [number, number][]; bottom: number; top: number; batter?: number; round?: number; wobble?: number }
  | { kind: "trench"; points: Vec3[]; width: number; flare?: number; height?: number };
type TerrainStroke = { op: "add" | "subtract" | "smooth" | "paint" | "flatten" | "erase"; shape: TerrainShape; material?: string; blend?: number; rough?: number; seed?: number; strength?: number; tag?: string };
type ParamValue<T> = T extends EntityRef ? Entity : T extends Range ? number : T extends boolean ? boolean : T extends number ? number : T extends string ? string : T extends number[] ? Vec3 : never;

interface ScriptSelf<P, S> {
  /** The entity the script is on. */
  readonly entity: Entity;
  /** What the player does in this tick. */
  readonly input: Input;
  readonly params: { readonly [K in keyof P]: ParamValue<P[K]> };
  state: S;
}
interface ScriptDefinition<P, S> {
  /** What a scene can set per entity: a default each, as number, range(), boolean, string, [x, y, z] or entityRef(). */
  params?: P;
  /** Kept when the file is changed while the game runs. */
  state?: S;
  /** Once, before the first update. */
  start?(): void;
  /** Every tick, 60 times a second; dt is in seconds. */
  update?(dt: number): void;
  /** Text and menus, after the updates of every tick. It only reads: the game is closed to it, and it is not to change this.state. */
  ui?(): UIElement | null | undefined | false;
  /** Goes on while the game is paused (game.pause): a menu, and whatever else must. */
  always?: boolean;
  /** MB of memory for this file, 16 if not said, at most 256; the files that ask for more than 16 share 768. What the
      top level of a file makes is under 16 whatever is asked for: make large things in start(). */
  memory_mb?: number;
  /** What the player did with a button, slider or toggle of this script's ui(), by keyboard, gamepad or mouse, or "back" (Escape, b).
      After the updates of the tick. A button is called by its name, or else by its words; the others need a name. */
  on_ui?(event: UIEvent): void;
  /** Something that can move came within 2 cm of this entity's collider, or into its sensor. */
  on_enter?(other: Entity): void;
  on_leave?(other: Entity): void;
  /** What entity.send or scene.send sent, after the updates of the tick, in the order of sending. What is sent from here
      is delivered next, in the same tick, at most 8 times over. data is a copy, typed as whatever the sender meant. */
  on_message?(name: string, data: any, from: Entity): void;
  /** What happened at the network table, before update. Also runs while the game is paused, whatever `always` says:
      what it changes in the world then, it changes. What it posts to scripts that stand meanwhile is dropped.
      While a table is open, host or guest, a call that fails (here, in update, ui or anywhere else) is skipped and the
      script stays on; one that fails over and over rests for a second at a time. this.state may then be half changed:
      check what was received first, then change. */
  on_net?(event: NetEvent): void;
  /** What a script by somebody else sent (see authors), after the updates of the tick. */
  on_author?(message: AuthorMessage): void;
  /** What nav.go sent on its way has arrived, at this point on the ground. */
  on_arrive?(at: Vec3): void;
  /** It cannot get there: the nearest it got, and what is in the way. */
  on_no_path?(why: { reason: "blocked" | "gap" | "no_ground_at_from" | "no_ground_at_to" | "stuck" | "target_gone"; nearest: Vec3; blocked_by: Entity[] }): void;
}
/** A script file is `export default script({...})`. */
declare function script<P extends object = {}, S extends object = {}, M extends object = { [name: string]: any }>(definition: ScriptDefinition<P, S> & M & ThisType<ScriptSelf<P, S> & M>): ScriptDefinition<P, S>;

/** Lengths in units of 1/1080 of the picture's height, or "N%". */
type UILength = number | `${number}%`;
/** "#rrggbb", "#rrggbbaa", "rgb(255, 0, 0)" or "rgba(0, 0, 0, 0.55)"; no names such as "red". */
type UIColor = `#${string}` | `rgb(${string})` | `rgba(${string})` | (string & {});
type UIAlign = "stretch" | "flex-start" | "center" | "flex-end" | "baseline";
type UIJustify = "flex-start" | "center" | "flex-end" | "space-between" | "space-around" | "space-evenly";
/** A part of CSS flexbox; `flexDirection` is "row" unless said. */
interface UIStyle {
  flexDirection?: "row" | "column" | "row-reverse" | "column-reverse"; flexWrap?: "nowrap" | "wrap" | "wrap-reverse";
  justifyContent?: UIJustify; alignItems?: UIAlign; alignSelf?: UIAlign | "auto"; alignContent?: UIJustify | "stretch";
  position?: "relative" | "absolute"; display?: "flex" | "none"; overflow?: "visible" | "hidden" | "scroll"; textAlign?: "left" | "center" | "right"; pointerEvents?: "auto" | "none";
  flex?: number; flexGrow?: number; flexShrink?: number; flexBasis?: UILength;
  width?: UILength; height?: UILength; minWidth?: UILength; minHeight?: UILength; maxWidth?: UILength; maxHeight?: UILength;
  margin?: UILength; marginTop?: UILength; marginRight?: UILength; marginBottom?: UILength; marginLeft?: UILength;
  padding?: UILength; paddingTop?: UILength; paddingRight?: UILength; paddingBottom?: UILength; paddingLeft?: UILength;
  top?: UILength; right?: UILength; bottom?: UILength; left?: UILength;
  gap?: UILength; rowGap?: UILength; columnGap?: UILength;
  borderWidth?: number; borderRadius?: number; opacity?: number; fontSize?: number;
  color?: UIColor; backgroundColor?: UIColor; borderColor?: UIColor;
  /** A font file of the project; Noto Sans without it. */
  font?: string;
}
/** How an element looks while it has the focus, the pointer is over it, or is down on it; over its style. */
type UIState = Pick<UIStyle, "color" | "backgroundColor" | "borderColor" | "borderWidth" | "borderRadius" | "opacity">;
/** A screen with something to press is a menu: the mouse is free for it, and scripts without `always` get no input.
    `modal: false` at the root keeps the game going; `modal: true` on a box holds focus and pointer inside it. */
interface UIProps { name?: string; drag?: boolean; drop?: boolean; hovers?: boolean; /** Of an element with overflow "scroll" (it needs a name): stays at the newest while it is there. Every child is laid out, seen or not: give it the last 200 at most. */ stick?: "end"; style?: UIStyle; disabled?: boolean; autofocus?: boolean; modal?: boolean; hover?: UIState; active?: UIState; focus?: UIState }
interface UIElement { readonly kind: "box" | "text" | "button" | "image" | "slider" | "toggle" | "list" | "field" }
/** "change" and "submit" of a field have its text as value. */
/** "drag" of an element with drag: true, once the pointer has gone more than 6 units (less is a "click"): x and y where
    it is, dx and dy since the last one, over the name of what has drop: true under it, over_ui whether anything of a
    screen is; cancelled if the element went or the window lost the input. Move things yourself, from this.state.
    input.pointer.ray is there while it is dragged. "hover" of one with hovers: true, as the pointer comes to rest on it. */
type UIDrag = { kind: "drag"; name: string; phase: "start" | "move" | "end"; x: number; y: number; dx: number; dy: number; over?: string; over_ui: boolean; cancelled?: boolean };
type UIEvent = UIDrag | { kind: "hover"; name: string; phase: "start" | "end" } | { kind: "click"; name: string } | { kind: "change"; name: string; value: any } | { kind: "submit"; name: string; value: string } | { kind: "back" };
type UIChild = UIElement | readonly UIChild[] | false | null | undefined;
declare const ui: {
  box(props?: UIProps, ...children: UIChild[]): UIElement;
  list(props?: UIProps, ...children: UIChild[]): UIElement;
  text(text: string | number, props?: UIProps): UIElement;
  /** A PNG or JPEG of the project, "textures/logo.png"; without a size in the style it has its own. */
  image(src: string, props?: UIProps & { fit?: "contain" | "cover" | "stretch" }): UIElement;
  /** At least 240 wide unless the style has a width or minWidth, with 16 of padding unless it has one. */
  button(label: string, props?: UIProps): UIElement;
  slider(props: UIProps & { value: number; min?: number; max?: number }): UIElement;
  toggle(props: UIProps & { value: boolean }): UIElement;
  /** A line to type into, or lines with multiline (Shift+Enter a new one, Enter submits). The text is value: keep it in
      this.state from "change", and set "" to clear. secret: dots on the screen; the
      engine keeps the text (value is not looked at, give "") until a submit or until the field goes, and it is not in ui.tree,
      recordings or saved games. Use e.value when you hear it, and do not keep it in this.state, which saved games hold.
      While it has the keyboard (clicked, Tab, autofocus in a menu, ui.focus) the game gets no actions; Escape or a click
      elsewhere takes it back. max_length is in characters, 1000 if not said. At least 320 wide unless the style has a
      width or minWidth, with 8 of padding unless it has one. */
  field(props: UIProps & { name: string; value: string; placeholder?: string; max_length?: number; multiline?: boolean; secret?: boolean }): UIElement;
};
declare const aether: {
  /** A command of the engine, on the running scene. Fails by throwing. */
  call<K extends keyof Commands>(command: K, ...args: {} extends Commands[K]["args"] ? [args?: Commands[K]["args"]] : [args: Commands[K]["args"]]): Commands[K]["result"];
};
declare const console: { log(...values: unknown[]): void; warn(...values: unknown[]): void; error(...values: unknown[]): void };
)ts";
    return out;
}

std::string types(Engine::Impl& engine) { return make_types(engine.input->map()); }

std::string place(const Diagnostic& d) { return d.line > 0 ? std::format("{}:{}:{}: {}", d.file, d.line, d.column, d.message) : std::format("{}: {}", d.file, d.message); }

}  // namespace

class ScriptSystem final : public SimSystem, private script::Host {
public:
    explicit ScriptSystem(Engine::Impl& engine) : engine_(engine) { session_.session = "script"; }

    std::string_view name() const override { return "script"; }

    // The screens that ui() of the scripts makes, in picture units of 1/1080 of its height.
    Json screens(const World& world, float width, float height) {
        Json list = Json::make_array(), problems = Json::make_array();
        for (const auto& [id, screen] : screens_) {
            Json one(Json::Object{{"entity", to_string(whose(id))}, {"version", screen.version}});
            if (auto path = world.path(whose(id))) one.set("entity_path", *path);
            if (!screen.author.empty()) one.set("author", screen.author);
            if (!screen.root) {
                one.set("error", screen.error);
                list.push(std::move(one));
                continue;
            }
            fonts_for(*screen.root, problems);
            const std::vector<ui::Target> targets = pressables(width);
            Json elements = Json::make_array();
            for (const ui::Placed& p : ui::layout(*screen.root, fonts_, width, height, &focus_.scrolls(), id.value)) {
                const ui::Node& n = *p.node;
                Json e(Json::Object{{"kind", std::string(ui::to_string(n.kind))}, {"parent", std::uint64_t{p.parent}},
                                    {"box", Json(Json::Array{p.x, p.y, p.width, p.height})}});
                if (!n.name.empty()) e.set("name", n.name);
                if (!n.src.empty()) e.set("src", n.src);
                if (!n.text.empty() && n.kind != ui::Kind::field) e.set("text", n.text);
                if (!p.text.lines.empty()) e.set("lines", std::uint64_t{p.text.lines.size()});
                if (n.kind == ui::Kind::slider || n.kind == ui::Kind::toggle) e.set("value", n.value);
                if (n.disabled) e.set("disabled", true);
                if (n.drag) e.set("drag", true);
                if (n.drop) e.set("drop", true);
                if (n.hovers) e.set("hovers", true);
                if (p.scrolls) e.set("scroll", p.offset).set("content", p.height + p.most);
                if (n.kind == ui::Kind::field) {
                    if (n.secret) e.set("secret", true);
                    else e.set("value", n.text);
                    if (!n.placeholder.empty()) e.set("placeholder", n.placeholder);
                    if (focus_.typing() && focus_.key() == id.value && focus_.name() == ui::called(n)) {
                        const auto characters = [&](std::size_t bytes) { return std::uint64_t{ui::length_of(std::string_view(n.text).substr(0, bytes))}; };
                        e.set("typing", true).set("cursor", characters(focus_.caret().cursor));
                        const ui::Caret at = focus_.caret();
                        const auto [from, to] = std::minmax(at.cursor, at.anchor);
                        if (from != to) e.set("selection", Json(Json::Array{characters(from), characters(to)}));
                    }
                }
                if (std::ranges::any_of(targets, [&](const ui::Target& t) { return t.node == p.node; })) {
                    e.set("pressable", std::string(ui::called(n)));  // what ui.press calls it
                    if (focus_.key() == id.value && focus_.name() == ui::called(n)) e.set("focused", true);
                }
                elements.push(std::move(e));
            }
            one.set("elements", std::move(elements));
            list.push(std::move(one));
        }
        std::map<std::string_view, std::size_t> named;
        for (const ui::Target& t : pressables(width)) ++named[ui::called(*t.node)];
        for (const auto& [name, times] : named)
            if (times > 1) problems.push(std::format("{} things that can be pressed are called \"{}\": give each a name, or ui.press cannot tell which", times, name));
        return Json(Json::Object{{"screens", std::move(list)}, {"problems", std::move(problems)}});
    }

    // What the player could press now.
    std::vector<ui::Target> pressables(float width) {
        const std::shared_ptr<const ui::Picture> shown = picture();
        return shown ? ui::targets_of(*shown, width) : std::vector<ui::Target>();
    }

    bool typing() const { return focus_.typing(); }

    // Of the key of a screen, the entity: an author's script has a screen of its own beside the entity's.
    static EntityId whose(EntityId key) { return EntityId{key.value & ~kAuthorScreen}; }
    static bool belongs(std::uint64_t key, EntityId entity) { return whose(EntityId{key}) == entity; }
    static bool strange(std::uint64_t key) { return (key & kAuthorScreen) != 0; }
    // Where an entity is not named, only the game's own screens are meant: a player's script may call its buttons the same.
    template <class On>
    static Result<void> own_first(std::vector<On>& fit, bool named, std::string_view name) {
        if (fit.empty() || (named && std::ranges::all_of(fit, [](const On& t) { return strange(t.key); }))) return {};
        std::erase_if(fit, [](const On& t) { return strange(t.key); });
        if (!fit.empty()) return {};
        return fail(ErrorCode::not_found, std::format("\"{}\" is only on the screen of a script by a player or an AI: give `entity`", name), "entity");
    }
    // The key that an event names, as to_string() has it; or the entity that it names in another way.
    std::optional<EntityId> named_screen(const std::string& text) const {
        for (const auto& [id, screen] : screens_)
            if (to_string(id) == text) return id;
        const auto found = running().resolve(text);
        return found ? std::optional(*found) : std::nullopt;
    }

    struct Scroller {
        std::uint64_t key = 0;
        std::string name;
        float offset = 0, most = 0;
        bool sticks = false;
    };
    std::vector<Scroller> scrollers(float width) {
        std::vector<Scroller> out;
        for (const auto& [id, screen] : screens_) {
            if (!screen.root) continue;
            for (const ui::Placed& p : ui::layout(*screen.root, fonts_, width, 1080, &focus_.scrolls(), id.value))
                if (p.scrolls) out.push_back({id.value, p.node->name, p.offset, p.most, p.node->stick_end});
        }
        return out;
    }

    // What can be dragged or dropped on, and where its middle is.
    struct Handle {
        std::uint64_t key = 0;
        std::string name;
        float x = 0, y = 0;
        bool drag = false, drop = false;
    };
    std::vector<Handle> handles(float width) {
        std::vector<Handle> out;
        for (const auto& [id, screen] : screens_) {
            if (!screen.root) continue;
            for (const ui::Placed& p : ui::layout(*screen.root, fonts_, width, 1080, &focus_.scrolls(), id.value))
                if (p.node->drag || p.node->drop) out.push_back({id.value, p.node->name, p.x + p.width / 2, p.y + p.height / 2, p.node->drag, p.node->drop});
        }
        return out;
    }

    // ui.drag: the pointer goes down on an element, moves and lets go, in the next three ticks.
    Result<Json> carry(const std::string& name, const Json* by, const Json* to, const std::string* onto, const std::optional<std::string>& entity) {
        if ((by != nullptr) + (to != nullptr) + (onto != nullptr) != 1) return fail(ErrorCode::invalid_value, "give one of by ([dx, dy]), to ([x, y]) or onto (a name)", "by");
        EntityId wanted{};
        if (entity && engine_.sim.world) {
            const auto found = running().resolve(*entity);
            if (!found) return fail(found.error());
            wanted = *found;
        }
        const std::vector<Handle> all = handles(width_);
        std::vector<Handle> fit;
        std::string draggable, droppable;
        for (const Handle& h : all) {
            if (h.drag) draggable += std::format("{}\"{}\"", draggable.empty() ? "" : ", ", h.name);
            if (h.drop) droppable += std::format("{}\"{}\"", droppable.empty() ? "" : ", ", h.name);
            if (h.drag && h.name == name && (!entity || belongs(h.key, wanted))) fit.push_back(h);
        }
        if (fit.empty())
            return fail(ErrorCode::not_found, std::format("nothing that can be dragged is called \"{}\"; {}", name,
                                                          draggable.empty() ? "there is none on screen (drag: true; sim.step first?)" : "there are " + draggable), "name");
        if (fit.size() > 1) return fail(ErrorCode::invalid_value, std::format("two elements that can be dragged are called \"{}\": give `entity`", name), "name");
        const Handle& from = fit.front();
        float x = from.x, y = from.y;
        if (onto) {
            const auto found = std::ranges::find_if(all, [&](const Handle& h) { return h.drop && h.name == *onto; });
            if (found == all.end())
                return fail(ErrorCode::not_found, std::format("nothing to drop on is called \"{}\"; {}", *onto,
                                                              droppable.empty() ? "there is none on screen (drop: true)" : "there are " + droppable), "onto");
            x = found->x, y = found->y;
        } else {
            const Json::Array* two = (by ? by : to)->as_array();
            if (!two || two->size() != 2 || !(*two)[0].as_number() || !(*two)[1].as_number())
                return fail(ErrorCode::invalid_value, "two numbers, [x, y] in the units of ui.tree", by ? "by" : "to");
            x = static_cast<float>((*two)[0].as_number().value_or(0)) + (by ? from.x : 0);
            y = static_cast<float>((*two)[1].as_number().value_or(0)) + (by ? from.y : 0);
        }
        const float width = width_;
        for (int step = 0; step < 3; ++step) {
            const float px = step == 0 ? from.x : x, py = step == 0 ? from.y : y;
            Json event(Json::Object{{"carry", Json(Json::Array{px, py})}});
            if (step == 0) event.set("press", true);
            if (step == 2) event.set("release", true);
            const input::Pointer point{.x = std::clamp(px / width, 0.0f, 1.0f), .y = std::clamp(py / 1080.0f, 0.0f, 1.0f), .aspect = width / 1080.0f,
                                       .buttons = step < 2 ? input::Pointer::kLeft : std::uint8_t{0}};
            if (auto queued = engine_.input->queue_pointed(std::move(event), point, static_cast<std::uint64_t>(step)); !queued) return fail(std::move(queued.error()));
        }
        return Json(Json::Object{{"entity", to_string(whose(EntityId{from.key}))}, {"tick", engine_.sim.tick + 1}, {"ends", engine_.sim.tick + 3}});
    }

    // ui.scroll: done in the next tick, like what a player does.
    Result<Json> scroll(const std::string& name, const Json* by, const Json* to, const std::optional<std::string>& entity) {
        if ((by == nullptr) == (to == nullptr)) return fail(ErrorCode::invalid_value, "give by (units down) or to (\"start\", \"end\" or units from the top)", "by");
        if (to && !to->as_number() && !(to->as_string() && (*to->as_string() == "start" || *to->as_string() == "end")))
            return fail(ErrorCode::invalid_value, "to is \"start\", \"end\" or a number", "to");
        EntityId wanted{};
        if (entity && engine_.sim.world) {
            const auto found = running().resolve(*entity);
            if (!found) return fail(found.error());
            wanted = *found;
        }
        std::vector<Scroller> fit;
        std::string there;
        for (const Scroller& s : scrollers(width_)) {
            there += std::format("{}\"{}\"", there.empty() ? "" : ", ", s.name);
            if (s.name == name && (!entity || belongs(s.key, wanted))) fit.push_back(s);
        }
        if (auto own = own_first(fit, entity.has_value(), name); !own) return fail(std::move(own.error()));
        if (fit.empty())
            return fail(ErrorCode::not_found, std::format("nothing that scrolls is called \"{}\"; {}", name,
                                                          there.empty() ? "there is none on screen (sim.step first?)" : "there are " + there), "name");
        if (fit.size() > 1) return fail(ErrorCode::invalid_value, std::format("two elements that scroll are called \"{}\": give `entity`", name), "name");
        Json event(Json::Object{{"scroll", name}, {"entity", to_string(EntityId{fit.front().key})}});
        if (by) event.set("by", *by);
        if (to) event.set("to", *to);
        if (auto queued = engine_.input->queue_event(std::move(event)); !queued) return fail(std::move(queued.error()));
        return Json(Json::Object{{"entity", to_string(whose(EntityId{fit.front().key}))}, {"tick", engine_.sim.tick + 1}});
    }

    // ui.type and ui.focus: what a player does with a field, in the next tick.
    Result<Json> type(const std::string* name, Json::Array edits, const std::optional<std::string>& entity, bool focus_only) {
        EntityId wanted{};
        if (entity && engine_.sim.world) {
            const auto found = running().resolve(*entity);
            if (!found) return fail(found.error());
            wanted = *found;
        }
        Json event = Json::make_object();
        if (name) {
            std::vector<ui::Target> fit;
            std::string there;
            for (const ui::Target& t : pressables(width_)) {
                if (t.node->kind != ui::Kind::field) continue;
                there += std::format("{}\"{}\"", there.empty() ? "" : ", ", ui::called(*t.node));
                if (ui::called(*t.node) == *name && (!entity || belongs(t.key, wanted))) fit.push_back(t);
            }
            if (auto own = own_first(fit, entity.has_value(), *name); !own) return fail(std::move(own.error()));
            if (fit.empty())
                return fail(ErrorCode::not_found, std::format("no field is called \"{}\"; {}", *name,
                                                              there.empty() ? "there is none on screen (sim.step first?)" : "there are " + there), "name");
            if (fit.size() > 1) return fail(ErrorCode::invalid_value, std::format("two fields are called \"{}\": give `entity`", *name), "name");
            event.set("type", *name).set("entity", to_string(EntityId{fit.front().key}));
        } else if (focus_only) {
            event.set("type", "");
        } else {
            if (!focus_.typing()) return fail(ErrorCode::invalid_value, "no field has the keyboard: give `name`, as ui.tree has it", "name");
            event.set("type", focus_.name()).set("entity", to_string(EntityId{focus_.key()}));
        }
        event.set("edits", std::move(edits));
        const Json* whose = event.find("entity");
        Json out(Json::Object{{"tick", engine_.sim.tick + 1}});
        if (whose) out.set("entity", *whose->as_string());
        if (auto queued = engine_.input->queue_event(std::move(event)); !queued) return fail(std::move(queued.error()));
        return out;
    }

    // ui.press: the event of the next tick, as if the player had done it.
    Result<Json> press(const std::string& name, const Json* value, const std::optional<std::string>& entity) {
        const World* world = engine_.sim.world ? &running() : nullptr;
        EntityId wanted{};
        if (entity && world) {
            const auto found = world->resolve(*entity);
            if (!found) return fail(found.error());
            wanted = *found;
        }
        std::vector<ui::Target> fit;
        std::string there;
        for (const ui::Target& t : pressables(width_)) {
            if (!there.empty()) there += ", ";
            there += std::format("\"{}\"", ui::called(*t.node));
            if (ui::called(*t.node) == name && (!entity || belongs(t.key, wanted))) fit.push_back(t);
        }
        if (auto own = own_first(fit, entity.has_value(), name); !own) return fail(std::move(own.error()));
        // What can only be dragged is clicked too.
        if (fit.empty() && !value)
            for (const Handle& h : handles(width_))
                if (h.drag && h.name == name && (!entity || belongs(h.key, wanted))) {
                    Json event(Json::Object{{"click", name}, {"entity", to_string(EntityId{h.key})}});
                    if (auto queued = engine_.input->queue_event(std::move(event)); !queued) return fail(std::move(queued.error()));
                    return Json(Json::Object{{"entity", to_string(whose(EntityId{h.key}))}, {"tick", engine_.sim.tick + 1}});
                }
        if (fit.empty())
            return fail(ErrorCode::not_found,
                        std::format("nothing that can be pressed is called \"{}\"; {}", name, there.empty() ? "there is nothing on screen (sim.step first?)" : "there are " + there),
                        "name");
        if (fit.size() > 1) {
            std::string both;
            for (const ui::Target& t : fit)
                both += std::format("{}a {} of {}", both.empty() ? "" : " and ", ui::to_string(t.node->kind), describe(whose(EntityId{t.key})));
            return fail(ErrorCode::invalid_value, std::format("\"{}\" is {}: give `entity`, or the elements names of their own", name, both), "name");
        }
        const ui::Node& n = *fit.front().node;
        if (n.kind == ui::Kind::field) return fail(ErrorCode::invalid_value, std::format("\"{}\" is a field: ui.type types into it", name), "name");
        Json event = Json::make_object();
        if (n.kind == ui::Kind::button) {
            if (value) return fail(ErrorCode::invalid_value, "a button takes no value", "value");
            event.set("click", name);
        } else {
            if (!value && n.kind == ui::Kind::slider) return fail(ErrorCode::invalid_value, std::format("a slider wants a value, {} to {}", n.min, n.max), "value");
            event.set("change", name).set("value", value ? value->as_number().value_or(0) : n.value == 0 ? 1.0 : 0.0);
        }
        event.set("entity", to_string(EntityId{fit.front().key}));
        if (auto queued = engine_.input->queue_event(std::move(event)); !queued) return fail(std::move(queued.error()));
        return Json(Json::Object{{"entity", to_string(whose(EntityId{fit.front().key}))}, {"tick", engine_.sim.tick + 1}});
    }

    // The screens as a renderer's painter takes them, the same object until one of them changes. Null: none.
    std::shared_ptr<const ui::Picture> picture() {
        if (picture_ || screens_.empty()) return picture_;
        auto out = std::make_shared<ui::Picture>();
        Json problems = Json::make_array();
        for (const bool authors : {true, false})  // the game's screens are over those of authors
            for (const auto& [id, screen] : screens_) {
                if (!screen.root || screen.author.empty() == authors) continue;
                fonts_for(*screen.root, problems);
                out->screens.push_back(screen.root);
                out->keys.push_back(id.value);
                if (authors) out->strangers.emplace(id.value, screen.author);
            }
        out->focus_key = focus_.key();
        out->focus_name = focus_.name();
        out->hover_key = focus_.hover_key();
        out->hover_name = focus_.hover_name();
        out->held = focus_.held();
        out->typing = focus_.typing();
        out->caret = focus_.caret();
        out->composing = focus_.composing();
        out->scrolls = focus_.scrolls();
        out->copies = focus_.copies();
        out->copied = focus_.copied();
        out->menu = ui::is_menu(*out);
        for (const auto& [src, pixels] : images_)
            if (pixels) out->images.emplace(src, pixels);
        out->fonts = std::make_shared<const ui::Fonts>(fonts_);
        if (!out->screens.empty()) picture_ = std::move(out);
        return picture_;
    }

    void reset() override {
        screens_.clear();
        secrets_.clear();
        picture_.reset();
        focus_ = {};
        menu_open_ = false;
        withheld_.clear();
        taken_ = 0;
        under_pointer_ = false;
        carried_ = carry_ends_ = false;
        images_.clear();
        missing_.clear();
        fonts_ = {};
        unread_.clear();
        runtime_.reset();
        // A restarted run keeps what was compiled, so that it begins at once and with the same code.
        if (!engine_.restarting) files_.clear();
        ways_.clear();
        inside_.clear();
        waiting_.clear();
        next_ = {};
        told_.clear();
        // What players have sent and has had no turn stays with the table.
        if (!engine_.changing_level && !engine_.keeping_table) {
            from_player_.clear();
            spent_.clear();
            costly_.clear();
            turn_[0] = turn_[1] = 0;
            notices_.clear();
        }
    }

    std::vector<std::uint32_t> behind() const {
        std::vector<std::uint32_t> out;
        for (const auto& [player, queue] : from_player_)
            if (queue.size() >= kBehind) out.push_back(player);
        return out;
    }

    script::Toolchain& toolchain() { return toolchain_; }
    Compiled compiled_now(const std::string& path) { return submit(path).get(); }

    // For script.check: the file and message of everything that went wrong in the last run.
    std::vector<std::pair<std::string, std::string>> went_wrong() const {
        std::vector<std::pair<std::string, std::string>> out;
        for (const auto& [id, said] : said_) out.emplace_back(said.file, to_string(id) + ": " + said.message);
        return out;
    }

    // The scripts of a scene that has been opened are compiled beside everything else; the first tick finds what is
    // done and waits for the rest.
    void compile_ahead(const World& world) {
        std::set<std::string> paths;
        for (const EntityId id : world.query(std::array{scene::ComponentType::script}))
            if (const auto* component = world.get<scene::Script>(id); !component->file.empty()) paths.insert(component->file);
        if (paths.empty()) return;
        const std::string declarations = types(engine_);
        for (const std::string& path : paths) toolchain_.compile_ahead(engine_.options.project, path, declarations);
    }

    // For a saved game: the runtime's part and what this system keeps beside it. Null before the first tick with a script.
    Result<Json> save() {
        if (!runtime_) return Json();
        auto runtime = runtime_->save();
        if (!runtime) return fail(std::move(runtime.error()));
        const auto ids = [](const std::vector<EntityId>& all) {
            Json out = Json::make_array();
            for (const EntityId id : all) out.push(id.value);
            return out;
        };
        Json inside = Json::make_array(), waiting = Json::make_array();
        for (const auto& [id, others] : inside_) inside.push(Json(Json::Array{id.value, ids(others)}));
        for (const auto& [id, contacts] : waiting_) {
            Json list = Json::make_array();
            for (const script::Contact& c : contacts) list.push(Json(Json::Array{c.other.value, c.entered}));
            if (!contacts.empty()) waiting.push(Json(Json::Array{id.value, std::move(list)}));
        }
        Json withheld = Json::make_array();
        for (const std::string& name : withheld_) withheld.push(name);
        return Json(Json::Object{{"runtime", std::move(*runtime)}, {"inside", std::move(inside)}, {"waiting", std::move(waiting)}, {"next", next_.value}, {"paused", engine_.sim.frozen}, {"menu", menu_open_}, {"withheld", std::move(withheld)}, {"taken", std::uint64_t{taken_}}});
    }

    // Into a system that has been reset, with the running world in place.
    Result<void> load(SimContext& context, const Json& saved) {
        if (saved.is_null()) return {};
        const auto unfit = [](const std::string& why) { return fail(ErrorCode::invalid_value, "the saved scripts do not fit: " + why, "scripts"); };
        const Json *runtime = saved.find("runtime"), *inside = saved.find("inside"), *waiting = saved.find("waiting"), *next = saved.find("next");
        if (!runtime || !inside || !inside->as_array() || !waiting || !waiting->as_array() || !next || !next->as_uint()) return unfit("not as written");
        const World& world = context.world();
        std::vector<std::string> wanted;
        if (const Json* files = runtime->find("files"); files && files->as_array())
            for (const Json& one : *files->as_array())
                if (const Json* file = one.find("file"); file && file->as_string()) wanted.push_back(*file->as_string());
        const std::vector<EntityId> ids = world.query(std::array{scene::ComponentType::script});
        for (const EntityId id : ids)
            if (const std::string& file = world.get<scene::Script>(id)->file; !file.empty()) wanted.push_back(file);
        runtime_ = std::make_unique<script::Runtime>(static_cast<script::Host&>(*this));
        context_ = &context;
        runtime_->begin_tick(static_cast<double>(context.tick() - engine_.sim.still) * context.dt());  // stands while paused
        for (const std::string& path : wanted) {
            // Only what the running world names, or has a file in the project or, in a shipped game, a compiled form.
            std::error_code error;
            const auto resolved = platform::resolve_within(engine_.options.project, path);
            if (files_.contains(path) || (!toolchain_.kept(path) && (!resolved || !fs::is_regular_file(*resolved, error)))) continue;
            File& file = files_[path];
            file.watched = {stamp(path)};
            file.submitted = fs::file_time_type::clock::now();
            file.pending = submit(path);
            load(path, file, file.pending.get());
        }
        for (const EntityId id : ids) {
            const scene::Script component = *world.get<scene::Script>(id);
            if (!component.file.empty() && runtime_->loaded(component.file)) runtime_->attach(id, component.file, component.params);
        }
        auto restored = runtime_->restore(*runtime);
        context_ = nullptr;
        report();
        if (!restored) return restored;
        for (const Json& one : *inside->as_array()) {
            const Json::Array* a = one.as_array();
            if (!a || a->size() != 2 || !(*a)[0].as_uint() || !(*a)[1].as_array()) return unfit("who is inside");
            std::vector<EntityId>& others = inside_[EntityId{*(*a)[0].as_uint()}];
            for (const Json& other : *(*a)[1].as_array()) others.push_back(EntityId{other.as_uint().value_or(0)});
        }
        for (const Json& one : *waiting->as_array()) {
            const Json::Array* a = one.as_array();
            if (!a || a->size() != 2 || !(*a)[0].as_uint() || !(*a)[1].as_array()) return unfit("what waits");
            std::vector<script::Contact>& contacts = waiting_[EntityId{*(*a)[0].as_uint()}];
            for (const Json& c : *(*a)[1].as_array()) {
                const Json::Array* pair = c.as_array();
                if (!pair || pair->size() != 2 || !(*pair)[0].as_uint() || !(*pair)[1].as_bool()) return unfit("a contact");
                contacts.push_back({EntityId{*(*pair)[0].as_uint()}, *(*pair)[1].as_bool()});
            }
        }
        next_ = EntityId{*next->as_uint()};
        if (const Json* paused = saved.find("paused")) engine_.sim.frozen = paused->as_bool().value_or(false);
        if (const Json* open = saved.find("menu")) menu_open_ = open->as_bool().value_or(false);
        if (const Json* taken = saved.find("taken")) taken_ = static_cast<std::uint8_t>(taken->as_uint().value_or(0) & 7);
        if (const Json* names = saved.find("withheld"); names && names->as_array())
            for (const Json& name : *names->as_array())
                if (name.as_string()) withheld_.insert(*name.as_string());
        // The screens are not saved: they follow from the state. Drawn now, so that what is clicked in the next tick is there.
        context_ = &context;
        draw();
        context_ = nullptr;
        report();
        return {};
    }

    // Asks for the files of a world that has not begun; true once each has an answer.
    bool ready(const World& world) {
        if (runtime_) return true;
        bool all = true;
        for (const EntityId id : world.query(std::array{scene::ComponentType::script})) {
            const std::string path = world.get<scene::Script>(id)->file;
            if (path.empty()) continue;
            File& file = files_[path];
            if (file.watched.empty()) {
                file.watched = {stamp(path)};
                file.submitted = fs::file_time_type::clock::now();
                file.pending = submit(path);
            }
            if (file.pending.valid() && file.pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready) all = false;
        }
        return all;
    }

    void tick(SimContext& context) override {
        const World& world = context.world();
        const std::vector<EntityId> ids = world.query(std::array{scene::ComponentType::script});
        // A table is heard without any script too: the game's C++ takes its share from here.
        if (ids.empty() && !runtime_ && !engine_.net->at_a_table() && engine_.net->events().empty() && !game_waits(engine_)) {
            // A pause asked from outside is one of the screens' events, which count without any script too.
            context_ = &context;
            for (const auto& [id, event] : menus(context.tick()))
                if (id.value & kAuthorScreen) author_ui(engine_, whose(id), event);
            context_ = nullptr;
            return;
        }
        const bool fresh = !runtime_;
        if (fresh) {
            said_.clear();
            runtime_ = std::make_unique<script::Runtime>(static_cast<script::Host&>(*this));
        }
        context_ = &context;
        runtime_->begin_tick(static_cast<double>(context.tick() - engine_.sim.still) * context.dt());  // stands while paused
        const bool frozen = engine_.sim.frozen;
        runtime_->freeze(frozen);
        runtime_->at_table(engine_.net->table_open(), static_cast<double>(context.tick()) * context.dt());
        if (fresh)
            for (auto& [path, file] : files_)
                if (!file.good.empty() && !runtime_->loaded(path)) static_cast<void>(runtime_->load(path, file.good));
        follow_files();
        std::set<EntityId> present;
        for (const EntityId id : ids) {
            const scene::Script component = *world.get<scene::Script>(id);  // a copy: scripts change the world
            if (component.file.empty()) continue;
            present.insert(id);
            if (!files_.contains(component.file)) compile(component.file);
            if (runtime_->loaded(component.file)) runtime_->attach(id, component.file, component.params);
            else runtime_->detach(id);
        }
        for (const EntityId id : runtime_->entities())
            if (!present.contains(id)) {
                runtime_->detach(id);
                inside_.erase(id);
                waiting_.erase(id);
                ways_.erase(id);
            }
        report();

        // What came and went is noted for everyone, and kept until the script has had its turn.
        std::vector<EntityId> order = runtime_->entities();
        // Whether a menu is open, as the screens of the tick before have it. What is down as one closes was meant for it.
        const std::shared_ptr<const ui::Picture> drawn = picture();
        const bool open = drawn && drawn->menu;
        for (const auto& [name, action] : engine_.input->map().actions) {
            const InputSystem::State now = engine_.input->action(name);
            if (menu_open_ && !open && (now.held || now.was_held)) withheld_.insert(name);
            else if (!now.was_held) withheld_.erase(name);  // let go since: what is down now is a new press
        }
        menu_open_ = open;
        // The pointer: whether a screen is under it, and which of its buttons went down on one.
        const std::optional<input::Pointer>& point = engine_.input->pointer();
        under_pointer_ = false;
        if (point)
            for (const ui::Target& t : pressables(point->aspect * 1080))
                under_pointer_ = under_pointer_ || (t.clickable && t.holds(point->x * point->aspect * 1080, point->y * 1080));
        under_pointer_ = under_pointer_ || focus_.over_scroll();  // its wheel is the screen's
        const std::uint8_t down = point ? point->buttons : 0;
        const std::uint8_t was = engine_.input->pointer_before() ? engine_.input->pointer_before()->buttons : 0;
        taken_ = static_cast<std::uint8_t>(taken_ & was);  // through the tick in which it is let go
        if (menu_open_ || under_pointer_) taken_ = static_cast<std::uint8_t>(taken_ | (down & ~was));
        // On the screens as they were drawn at the end of the tick before, which is what the player saw.
        const std::vector<std::pair<EntityId, Json>> done = menus(context.tick());
        if (focus_.over_drag()) {  // what can be dragged takes its presses, as a button does
            under_pointer_ = true;
            taken_ = static_cast<std::uint8_t>(taken_ | (down & ~was));
        }
        for (const EntityId id : order) {
            if (frozen || !runtime_->watches(id)) continue;
            std::vector<EntityId> now = touching(engine_, id), entered, left;
            std::vector<EntityId>& before = inside_[id];
            std::ranges::set_difference(now, before, std::back_inserter(entered));
            std::ranges::set_difference(before, now, std::back_inserter(left));
            before = std::move(now);
            std::vector<script::Contact>& waiting = waiting_[id];
            for (const EntityId other : entered) waiting.push_back({other, true});
            for (const EntityId other : left) waiting.push_back({other, false});
            // What came and went again within one step.
            for (const EntityId other : passed(engine_, id)) {
                waiting.push_back({other, true});
                waiting.push_back({other, false});
            }
        }
        // Those whom the last tick had no room for go first.
        std::ranges::rotate(order, std::ranges::lower_bound(order, next_));
        next_ = {};
        // What arrived over the network, before anyone's update; also to those that stand while the game is paused.
        hear(order);
        // At a table the game's C++ has its turn here: after what arrived, as every script's update is.
        SimContext* const mine = std::exchange(context_, nullptr);
        game_run(engine_, context.dt());
        context_ = mine;
        for (const EntityId id : order) {
            if (!context_->world().alive(id)) continue;
            std::vector<script::NavEvent>& ways = ways_[id];
            std::ranges::move(take_nav_events(engine_, id), std::back_inserter(ways));
            if (runtime_->tick(id, waiting_[id], context.dt(), ways)) waiting_.erase(id), ways_.erase(id);
            else if (next_.value == 0) next_ = id;
        }
        for (const auto& [id, event] : done) {
            if (id.value & kAuthorScreen) author_ui(engine_, whose(id), event);
            else game_ui(engine_, id, event);
        }
        for (const auto& [id, event] : done)
            if (!(id.value & kAuthorScreen)) runtime_->ui_event(id, event);
        runtime_->deliver();
        draw();
        report();
        context_ = nullptr;
    }

    void events(SimContext& context, std::span<const animation::Player::Fired> fired) {
        if (!runtime_ || fired.empty()) return;
        context_ = &context;
        for (const animation::Player::Fired& f : fired) runtime_->post(f.entity, f.entity, f.name);
        runtime_->deliver();
        report();
        context_ = nullptr;
    }

    Json take_broke() { return Json(std::exchange(broke_, {})); }
    // For the project's C++: the same calls and input as a script has.
    Result<Json> from_game(std::string_view command, const Json& args, const std::vector<script::Numbers>& numbers) {
        std::vector<TypedResult> returned;
        return call_numbers(command, args, numbers, returned);
    }
    std::optional<script::Action> game_action(std::string_view name) { return action(name); }
    std::optional<script::Pointer> game_pointer() { return pointer(); }
    void emit(EntityId to, std::string name, Json data) {
        if (runtime_) runtime_->post(to, to, std::move(name), std::move(data));
    }
    // What the check of a committed Script found, for script.status while no run has read the file.
    void remember(EntityId id, const std::string& file, const std::string& message) { checked_[id] = {file, stamp(file).second, message}; }

    // Why the script of an entity does not run; empty if it does, or has not had its turn and nothing is known against it.
    std::string trouble(EntityId id, const scene::Script& component) const {
        if (component.file.empty()) return {};
        const auto file = files_.find(component.file);
        if (file != files_.end() && !file->second.errors.empty() && !(runtime_ && runtime_->loaded(component.file))) return place(file->second.errors.front());
        if (file == files_.end())
            if (const auto found = checked_.find(id); found != checked_.end() && found->second.file == component.file &&
                                                      found->second.time == stamp(component.file).second && !found->second.message.empty())
                return found->second.message;
        if (runtime_)
            if (std::string stopped = runtime_->stopped(id); !stopped.empty()) return stopped;
        std::error_code error;
        const auto resolved = platform::resolve_within(engine_.options.project, component.file);
        if (!resolved || !fs::is_regular_file(*resolved, error)) return component.file + ": there is no such file in the project; write it, or point Script.file at one that is there";
        return {};
    }

    std::vector<Json> warnings(const World& world) const {
        std::vector<Json> out;
        for (const EntityId id : world.query(std::array{scene::ComponentType::script})) {
            const scene::Script& component = *world.get<scene::Script>(id);
            std::string why = trouble(id, component);
            // A file with errors whose earlier version goes on running.
            if (why.empty()) {
                const auto file = files_.find(component.file);
                if (file != files_.end() && !file->second.errors.empty()) why = place(file->second.errors.front()) + " (the version that ran goes on)";
            }
            if (why.empty()) continue;
            if (out.size() == 20) break;
            out.push_back(Json(Json::Object{{"code", "script"}, {"entity", world.path(id).value_or(to_string(id))}, {"file", component.file},
                                            {"message", why + ". Fix it and save the file (it is read again by itself), or change Script"}}));
        }
        return out;
    }

    Json status(const World& world) const {
        Json list = Json::make_array();
        std::set<EntityId> attached;
        if (runtime_)
            for (const EntityId id : runtime_->entities()) attached.insert(id);
        // Every entity that has a Script, whether or not it got as far as running.
        for (const EntityId id : world.query(std::array{scene::ComponentType::script})) {
            const scene::Script& component = *world.get<scene::Script>(id);
            if (component.file.empty()) continue;
            std::string error = trouble(id, component);
            const bool running = error.empty() && attached.contains(id);
            if (error.empty() && !running) error = "not begun: sim.step or sim.play starts it; script.check finds mistakes without";
            Json one(Json::Object{{"entity", to_string(id)}, {"running", running}, {"error", error}, {"file", component.file}});
            if (auto path = world.path(id)) one.set("entity_path", *path);
            if (const auto said = said_.find(id); said != said_.end() && said->second.message != error) one.set("last_error", said->second.message);
            if (const std::string why = runtime_ ? runtime_->resting(id) : std::string(); !why.empty()) one.set("resting", why);
            list.push(std::move(one));
        }
        Json files = Json::make_array();
        for (const auto& [path, file] : files_) {
            Json errors = Json::make_array();
            for (const Diagnostic& d : file.errors) errors.push(place(d));
            Json one(Json::Object{{"file", path}, {"loaded", runtime_ && runtime_->loaded(path)}, {"errors", std::move(errors)}});
            if (const auto memory = runtime_ ? runtime_->memory(path) : std::nullopt) {
                const auto mb = [](std::size_t bytes) { return std::round(static_cast<double>(bytes) / (1 << 20) * 10) / 10; };
                one.set("memory", Json(Json::Object{{"used_mb", mb(memory->used)}, {"allowed_mb", mb(memory->allowed)}}));
            }
            files.push(std::move(one));
        }
        return Json(Json::Object{{"scripts", std::move(list)}, {"files", std::move(files)}});
    }

private:
    struct Said {
        std::string file, message;
    };
    std::map<EntityId, Said> said_;  // what went wrong in the last run, until the next one begins
    void note(EntityId entity, const std::string& message) {
        const auto* script = running().get<scene::Script>(entity);
        said_[entity] = {script ? script->file : std::string(), message};
    }

    // What the player did on the screens in this tick: from the devices, through the focus, and as sim.input asked. It is
    // all recorded as events, so that a run repeats without the devices. Returns them by the script they are for.
    std::vector<std::pair<EntityId, Json>> menus(std::uint64_t tick) {
        Json::Array events = engine_.input->take_events();
        const input::Menu& m = engine_.input->controls();
        ui::Controls controls{.x = m.x, .y = m.y, .accept = m.accept, .back = m.back, .pointer = m.pointer, .moved = m.moved,
                              .pressed = m.pressed, .released = m.released, .px = m.px, .py = m.py, .width = m.width, .tab = m.tab};
        for (const input::Typed& t : m.typed) controls.edits.push_back({t.text, t.what});
        controls.composing = m.composing;
        controls.wheel = m.wheel;
        controls.lost = m.lost;
        width_ = m.width;
        Json::Array done;
        const auto say = [&](const std::vector<ui::Event>& happened) {
            for (const ui::Event& e : happened) {
                Json one = Json::make_object();
                if (e.kind == ui::Event::Kind::click) one.set("click", e.name);
                else if (e.kind == ui::Event::Kind::back) one.set("back", true);
                else if (e.kind == ui::Event::Kind::hover) one.set("hover", e.name).set("phase", e.phase);
                else if (e.kind == ui::Event::Kind::drag) {
                    one.set("drag", e.name).set("phase", e.phase).set("x", e.x).set("y", e.y).set("dx", e.dx).set("dy", e.dy).set("over_ui", e.over_ui);
                    if (!e.over.empty()) one.set("over", e.over);
                    if (e.cancelled) one.set("cancelled", true);
                } else {
                    one.set(e.kind == ui::Event::Kind::change ? "change" : "submit", e.name);
                    if (e.field) one.set("value", e.text);
                    else one.set("value", e.value);
                }
                if (e.kind != ui::Event::Kind::back) one.set("entity", to_string(EntityId{e.key}));
                done.push_back(std::move(one));
            }
        };
        if (m.x != 0 || m.y != 0 || m.tab != 0 || m.accept || m.back || m.moved || m.pressed || m.released || m.wheel != 0 || m.lost || focus_.holding() || !m.typed.empty() ||
            m.composing != focus_.composing() || focus_.waiting())
            say(settle(controls));
        // What ui.type and ui.focus asked for is done here, and what comes of it is what is recorded.
        for (std::size_t i = 0; i < events.size(); ++i) {
            if (const Json* at = events[i].find("carry")) {  // ui.drag: the pointer of one tick
                const auto flag = [&](const char* name) { const Json* v = events[i].find(name); return v && v->as_bool().value_or(false); };
                say(settle({.pointer = true, .moved = true, .pressed = flag("press"), .released = flag("release"),
                            .px = static_cast<float>((*at->as_array())[0].as_number().value_or(0)),
                            .py = static_cast<float>((*at->as_array())[1].as_number().value_or(0)), .width = width_}));
                continue;
            }
            if (const Json* named = events[i].find("scroll")) {  // ui.scroll: the player's own, not recorded
                const Json* entity = events[i].find("entity");
                for (const Scroller& s : scrollers(width_)) {
                    if (s.name != *named->as_string() || to_string(EntityId{s.key}) != *entity->as_string()) continue;
                    float to = s.offset;
                    if (const Json* by = events[i].find("by")) to += static_cast<float>(by->as_number().value_or(0));
                    else if (const Json* at = events[i].find("to")) {
                        if (const std::string* word = at->as_string()) to = *word == "end" ? ui::kAtEnd : 0;
                        else to = static_cast<float>(at->as_number().value_or(0));
                    }
                    const float held = std::clamp(to, 0.0f, s.most);
                    focus_.scroll_to(s.key, s.name, s.sticks && held >= s.most ? ui::kAtEnd : held);
                    picture_.reset();
                }
                continue;
            }
            const Json* asked = events[i].find("type");
            if (!asked) {
                done.push_back(events[i]);
                continue;
            }
            const std::string name = *asked->as_string();
            const Json* entity = events[i].find("entity");
            if (name.empty()) {
                focus_.leave();
                picture_.reset();
                continue;
            }
            // All that was asked of one field in one tick is one typing: its text is the script's until the next.
            ui::Controls typing{.width = width_};
            std::size_t last = i;
            for (std::size_t k = i; k < events.size(); ++k) {
                const Json* other = events[k].find("type");
                if (!other || *other->as_string() != name || *events[k].find("entity")->as_string() != *entity->as_string()) break;
                for (const Json& one : *events[k].find("edits")->as_array())
                    typing.edits.push_back({(*one.as_array())[0].as_bool().value_or(false), *(*one.as_array())[1].as_string()});
                last = k;
            }
            const ui::Node* field = nullptr;
            std::uint64_t key = 0;
            const std::vector<ui::Target> targets = pressables(width_);
            for (const ui::Target& t : targets)
                if (t.node->kind == ui::Kind::field && ui::called(*t.node) == name && to_string(EntityId{t.key}) == *entity->as_string()) field = t.node, key = t.key;
            i = last;
            if (!field) {
                engine_.logger.log(LogLevel::warn, "ui", std::format("there is no field called \"{}\" on a screen to type into; see ui.tree", name));
                continue;
            }
            focus_.type_into(key, *field);
            picture_.reset();
            if (!typing.edits.empty()) say(settle(typing));
        }
        events = std::move(done);
        engine_.devices->set_dragging(focus_.dragging());
        // What goes into a secret field is not recorded: the record has a dot for each character.
        Json::Array recorded = events;
        for (Json& e : recorded) {
            const Json* value = e.find("value");
            const Json* named = e.find("change") ? e.find("change") : e.find("submit");
            if (!named || !value || !value->as_string()) continue;
            const Json* entity = e.find("entity");
            for (const ui::Target& t : pressables(width_)) {
                if (!t.node->secret || ui::called(*t.node) != *named->as_string() || (entity && to_string(EntityId{t.key}) != *entity->as_string())) continue;
                std::string dots;
                for (std::size_t n = ui::length_of(*value->as_string()); n > 0; --n) dots += "\u2022";
                e.set("value", std::move(dots));
                break;
            }
        }
        engine_.input->keep(recorded, tick);
        std::vector<std::pair<EntityId, Json>> out;
        if (std::exchange(carry_ends_, false)) carried_ = false;
        for (const Json& e : events) {
            const bool drag = e.find("drag") != nullptr;
            if (drag || e.find("hover")) {
                const Json* entity = e.find("entity");
                const auto found = entity ? named_screen(*entity->as_string()) : std::nullopt;
                if (!found) continue;
                Json data(Json::Object{{"kind", drag ? "drag" : "hover"}, {"name", *e.find(drag ? "drag" : "hover")->as_string()}});
                for (const char* key : {"phase", "x", "y", "dx", "dy", "over", "over_ui", "cancelled"})
                    if (const Json* v = e.find(key)) data.set(key, *v);
                // The script sees the pointer while something is carried, and so does a replay of it.
                if (drag) {
                    const Json* phase = e.find("phase");
                    carried_ = true;
                    carry_ends_ = phase && phase->as_string() && *phase->as_string() == "end";
                }
                out.emplace_back(*found, std::move(data));
                continue;
            }
            if (const Json* pause = e.find("pause")) {
                engine_.freeze_asked = pause->as_bool().value_or(false);
                continue;
            }
            if (e.find("back")) {
                for (const auto& [id, screen] : screens_)
                    if (screen.root && ui::is_menu({.screens = {screen.root}})) out.emplace_back(id, Json(Json::Object{{"kind", "back"}}));
                continue;
            }
            const bool change = e.find("change") != nullptr, submit = e.find("submit") != nullptr;
            const std::string name = *e.find(change ? "change" : submit ? "submit" : "click")->as_string();
            const Json* value = e.find("value");
            const std::string* typed = value ? value->as_string() : nullptr;
            const Json* entity = e.find("entity");
            EntityId named{};  // none if there is no such entity
            if (entity)
                if (const auto found = named_screen(*entity->as_string())) named = *found;
            std::vector<ui::Target> fit = pressables(width_);
            std::erase_if(fit, [&](const ui::Target& t) {
                const ui::Kind kind = t.node->kind;
                const bool fits = typed || submit ? kind == ui::Kind::field
                                  : change         ? kind == ui::Kind::slider || kind == ui::Kind::toggle
                                                   : kind == ui::Kind::button;
                return !fits || ui::called(*t.node) != name || (entity && !(named == EntityId{t.key}) && !belongs(t.key, named));
            });
            static_cast<void>(own_first(fit, entity != nullptr, name));
            const ui::Node* found = fit.empty() ? nullptr : fit.front().node;
            const EntityId owner{fit.empty() ? 0 : fit.front().key};
            // A box that can be dragged is clicked by a press that goes nowhere.
            if (!found && !change && !submit)
                for (const Handle& h : handles(width_))
                    if (h.drag && h.name == name && (!entity || named == EntityId{h.key})) {
                        out.emplace_back(EntityId{h.key}, Json(Json::Object{{"kind", "click"}, {"name", name}}));
                        break;
                    }
            if (!found && !change && !submit && !out.empty() && out.back().second.find("name") && *out.back().second.find("name")->as_string() == name) continue;
            if (!found || (submit && !typed)) {
                engine_.logger.log(LogLevel::warn, "ui", std::format("there is no {} called \"{}\" on a screen to {}; see ui.tree",
                                                                     typed || submit ? "field" : change ? "slider or toggle" : "button", name,
                                                                     submit ? "submit" : change ? "change" : "click"));
                continue;
            }
            // Events of a replay, or of sim.input, have not been through a field. (keep_secret replaces the screen's tree.)
            const std::string said = typed ? typed->substr(0, ui::kMostText) : std::string();
            Json data(Json::Object{{"kind", change ? "change" : submit ? "submit" : "click"}, {"name", name}});
            if (typed) {
                data.set("value", said);
                keep_secret(owner.value, name, submit ? std::string() : said);
            } else if (change) {
                const double number = value->as_number().value_or(0);
                if (found->kind == ui::Kind::toggle) data.set("value", number != 0);
                else data.set("value", std::clamp(number, found->min, found->max));
            }
            out.emplace_back(owner, std::move(data));
        }
        return out;
    }

    // Moves the focus, and gives it to something where nothing has it.
    std::vector<ui::Event> settle(const ui::Controls& controls) {
        const std::shared_ptr<const ui::Picture> shown = picture();
        if (!shown) {  // every screen has gone: what was dragged is given up
            static const ui::Picture kNone;
            std::vector<ui::Event> last = controls.quiet ? std::vector<ui::Event>() : focus_.step(kNone, controls);
            if (!controls.quiet || !focus_.holding()) focus_.clear();
            return last;
        }
        const auto look = [&] {
            return std::tuple(focus_.key(), focus_.name(), focus_.hover_key(), focus_.hover_name(), focus_.held(), focus_.typing(), focus_.caret().cursor,
                              focus_.caret().anchor, focus_.composing(), focus_.copies(), focus_.scrolls());
        };
        const auto before = look();
        std::vector<ui::Event> out = focus_.step(*shown, controls);
        for (const ui::Event& e : out)
            if (e.field) keep_secret(e.key, e.name, e.kind == ui::Event::Kind::submit ? std::string() : e.text);
        if (before != look()) picture_.reset();
        return out;
    }

    // What is typed into a secret field is kept here and nowhere else: not in the script's `value`, saved games, the
    // record or ui.tree. It is shown as dots, the script hears of it, and it goes with the field or a submit.
    std::map<std::pair<std::uint64_t, std::string>, std::string> secrets_;

    void fill_secrets(ui::Node& node, std::uint64_t key, std::set<std::string>& seen) {
        if (node.kind == ui::Kind::field && node.secret) {
            seen.insert(node.name);
            const auto held = secrets_.find({key, node.name});
            node.text = held == secrets_.end() ? std::string() : held->second;
        }
        for (ui::Node& child : node.children) fill_secrets(child, key, seen);
    }
    void forget_secrets(std::uint64_t key, const std::set<std::string>& but) {
        std::erase_if(secrets_, [&](const auto& s) { return s.first.first == key && !but.contains(s.first.second); });
    }
    // The text of a secret field after what was typed; nothing if that screen has no such field.
    void keep_secret(std::uint64_t key, const std::string& name, const std::string& text) {
        const auto found = screens_.find(EntityId{key});
        if (found == screens_.end() || !found->second.root) return;
        const auto secret = [&](const auto& self, const ui::Node& n) -> bool {
            return (n.kind == ui::Kind::field && n.secret && n.name == name) || std::ranges::any_of(n.children, [&](const ui::Node& c) { return self(self, c); });
        };
        if (!secret(secret, *found->second.root)) return;
        secrets_[{key, name}] = text;
        ui::Node filled = *found->second.root;
        std::set<std::string> seen;
        fill_secrets(filled, key, seen);
        found->second.root = std::make_shared<const ui::Node>(std::move(filled));
        picture_.reset();
    }

    // What each script's ui() shows. A tree that is as it was is not read again, and its version stays.
    struct Screen {
        std::string shown;  // as JSON
        std::string author{};  // whose script it is of, if it is not the game's
        std::uint64_t version = 0;
        std::shared_ptr<const ui::Node> root;
        std::string error;
    };

    // A player's picture goes when its file does, and one that was not there is looked for again.
    void refresh_images() {
        if (assets_seen_ == engine_.assets_version) return;
        assets_seen_ = engine_.assets_version;
        const std::size_t dropped = std::erase_if(images_, [&](const auto& image) {
            if (!image.first.starts_with(assets::kFilePrefix)) return false;
            const bool there = player_image_file(engine_.options, image.first).has_value();
            // What did not fit or could not be read is not decoded again at every change of an asset.
            return image.second ? !there : there && missing_.erase(image.first) != 0;
        });
        if (dropped == 0) return;
        picture_.reset();
        for (auto& [id, screen] : screens_) screen.shown.clear();  // read again on the next draw
    }

    // on_net of every script for what the table told. What is of one player waits in that player's queue, and the queues
    // take turns: a player whose messages have cost their share of steps is heard again in a later tick.
    void hear(const std::vector<EntityId>& order) {
        // What no step counted is forgotten little by little, never at once: under the allowance in every tick is not free.
        for (auto& [player, ms] : unseen_) ms = std::max(0.0, ms - kForgottenMs);
        std::erase_if(unseen_, [](const auto& u) { return u.second == 0; });
        const auto everyone = [&](const Json& event, std::uint32_t player = 0) {
            // The game's C++ first. No step counts in it: the clock alone says what a player's message took there.
            const bool theirs = player > net::kHost;
            const auto began = theirs ? platform::thread_processor_time() : std::chrono::nanoseconds{};
            runtime_->caused_by(theirs ? player : 0);
            const double waited = game_heard(engine_, event, theirs ? player : 0);
            if (theirs) native_ms_[player] += waited + std::chrono::duration<double, std::milli>(platform::thread_processor_time() - began).count();
            runtime_->caused_by(0);
            for (const EntityId id : order)
                if (context_->world().alive(id)) runtime_->net_event(id, event);
        };
        for (const auto& [id, event] : std::exchange(notices_, {})) {
            if (context_->world().alive(id)) runtime_->net_event(id, event);
            telling_ = true;
            report();
            telling_ = false;
        }
        owed_.clear();
        heard_.clear();
        for (auto& [player, left] : costly_) --left;
        std::erase_if(costly_, [](const auto& c) { return c.second <= 0; });
        for (const Json& event : engine_.net->events()) {
            const Json* peer = event.find("peer");
            const auto player = peer ? static_cast<std::uint32_t>(peer->as_uint().value_or(0)) : 0;
            const std::string type = *event.find("type")->as_string();
            if (type == "debt") {  // not for scripts: what a player's calls took beyond their steps
                const Json* steps = event.find("steps");
                const Json* after = event.find("after");
                if (steps && after) owed_[{player, after->as_uint().value_or(0)}] += std::min(steps->as_uint().value_or(0), kMostDebt);
                continue;
            }
            if (type == "lost" || type == "failed") from_player_.clear(), spent_.clear(), costly_.clear();
            // Of who is put out, what still waits is not heard.
            if (const Json* reason = event.find("reason"); type == "leave" && reason && reason->as_string() && reason->as_string()->starts_with("put out"))
                silence(player);
            if (player == 0 || type == "joined") everyone(event);
            else from_player_[player].push_back(event);
        }
        // The host is one sender and has the whole tick; the players share it.
        const auto budget = [](std::uint32_t player) { return player == net::kHost ? kPlayersSteps : kPlayerSteps; };
        for (auto& [player, steps] : spent_) steps -= std::min(steps, budget(player));
        // What a replay was told of this tick; a run finds it out as it goes.
        const auto owes = [&](std::uint32_t player) {
            const auto found = owed_.find({player, heard_[player]});
            if (found == owed_.end()) return std::uint64_t{0};
            spent_[player] += found->second;
            return found->second;
        };
        for (const auto& [which, steps] : owed_)
            if (which.second == 0) spent_[which.first] += steps;
        charge();
        std::uint64_t all = 0;
        // Those whose messages have been costly come after the others, so that however many they are, they do not make a
        // quiet player wait. One of their messages is heard even when the others have used up the tick.
        bool served = false;
        for (const bool costly : {false, true}) for (bool more = true; more;) {
            const auto open = [&] { return all < kPlayersSteps || (costly && !served); };
            if (!open()) break;
            more = false;
            // From a different player each time, so that none is always last.
            auto at = from_player_.upper_bound(turn_[costly]);
            for (std::size_t n = from_player_.size(); n > 0 && open(); --n) {
                if (at == from_player_.end()) at = from_player_.begin();
                auto& [player, queue] = *at++;
                if (queue.empty() || costly_.contains(player) != costly || spent_[player] >= budget(player) || (player > net::kHost && game_holds(engine_, player))) continue;
                const Json event = std::move(queue.front());
                queue.pop_front();
                turn_[costly] = player;
                // A player's message costs before it is heard: parsing and the like are work that no step counts.
                std::uint64_t price = 0;
                if (player > net::kHost && *event.find("type")->as_string() == "message") {
                    const Json* data = event.find("data");
                    if (!data) data = event.find("bytes");
                    price = kMessageSteps + (data && data->as_string() ? data->as_string()->size() / 16 : 0);
                    spent_[player] += price;
                }
                everyone(event, player);
                ++heard_[player];
                const std::uint64_t cost = price + charge(player, price) + owes(player);
                all += cost;
                served = served || costly;
                // By what the record holds, so that a replay orders them the same. It wears off by ticks alone: neither
                // cheap messages in between nor leaving, with messages still waiting, undo it.
                if (player > net::kHost && cost >= kPlayerSteps) costly_[player] = kForgiven;
                more = true;
            }
        }
        std::erase_if(from_player_, [](const auto& q) { return q.second.empty(); });
        std::erase_if(spent_, [](const auto& s) { return s.second == 0; });
    }
    // `price`: what `of` has paid already for what was just heard.
    std::uint64_t charge(std::uint32_t of = 0, std::uint64_t price = 0) {
        std::uint64_t sum = 0;
        std::map<std::uint32_t, std::uint64_t> counted;
        if (price != 0) counted[of] = price;
        for (const auto& [player, steps] : runtime_->take_player_work()) spent_[player] += steps, counted[player] += steps, sum += steps;
        // Steps do not see inside a built-in function, a regular expression or the game's C++. Where the clock says far
        // more, the player owes it. The clock is of this run, so the debt is told as an event of the network, which the
        // record keeps: a replay holds the same player back at the same tick and measures nothing.
        std::map<std::uint32_t, double> took = runtime_->take_player_ms();
        for (const auto& [player, ms] : std::exchange(native_ms_, {})) took[player] += ms;
        for (const auto& [player, ms] : took) {
            if (player <= net::kHost) continue;
            // Added up over the tick, so that many messages that each stay under the allowance do not get it each.
            double& more = unseen_[player];
            more += std::max(0.0, ms - static_cast<double>(counted[player]) * kMsPerStep);
            if (more <= kUnseenMs) continue;
            const auto steps = std::min(static_cast<std::uint64_t>(more / kMsPerStep), kMostDebt);
            if (engine_.net->owe(player, steps, heard_[player], context_->tick())) spent_[player] += steps, sum += steps;
            more = 0;
        }
        return sum;
    }
    // What waits of a player's words; that they came or went is still heard.
    void silence(std::uint32_t player) {
        if (const auto queue = from_player_.find(player); queue != from_player_.end())
            std::erase_if(queue->second, [](const Json& e) { return *e.find("type")->as_string() == "message"; });
    }

    void draw() {
        refresh_images();
        std::size_t gone = std::erase_if(screens_, [&](const auto& s) { return !context_->world().alive(whose(s.first)); });
        std::set<EntityId> here;
        for (const EntityId id : runtime_->entities()) {
            here.insert(id);
            if (!context_->world().alive(id)) continue;
            const std::optional<Json> tree = runtime_->draw(id);
            if (!tree) continue;  // the tick is full
            if (tree->is_null() || tree->as_bool() == false) {  // false: `open && ui.box()`
                gone += screens_.erase(id);
                forget_secrets(id.value, {});
                continue;
            }
            Screen& screen = screens_[id];
            std::string shown = write_json(*tree);
            if (shown == screen.shown) continue;
            screen.shown = std::move(shown);
            ++screen.version;
            picture_.reset();
            auto parsed = ui::parse(*tree);
            const std::string error = parsed ? std::string() : parsed.error().front().message;
            if (!error.empty() && error != screen.error) engine_.logger.log(LogLevel::error, "ui", describe(id) + ": " + error);
            screen.error = error;
            if (!error.empty()) note(id, "ui(): " + error);
            else if (const auto said = said_.find(id); said != said_.end() && said->second.message.starts_with("ui(): ")) said_.erase(said);
            if (parsed) {
                images_for(*parsed);
                std::set<std::string> seen;
                fill_secrets(*parsed, id.value, seen);
                forget_secrets(id.value, seen);
            }
            screen.root = parsed ? std::make_shared<const ui::Node>(std::move(*parsed)) : nullptr;
        }
        gone += std::erase_if(screens_, [&](const auto& s) { return s.second.author.empty() && !here.contains(s.first); });
        if (gone != 0) picture_.reset();
        // Changed screens: a new menu gets its focus at once, so that it is seen.
        if (!picture_ && !screens_.empty()) (void)settle({.width = width_, .quiet = true});
    }

  public:
    // The screen of an author's script, made by commands_author.cpp of what that may show. Null: none. Returns what is wrong.
    std::string show_author(EntityId on, const std::string& author, const Json& tree) {
        const EntityId key{on.value | kAuthorScreen};
        if (tree.is_null()) {
            if (screens_.erase(key) != 0) picture_.reset();
            return {};
        }
        Screen& screen = screens_[key];
        std::string shown = write_json(tree);
        if (shown == screen.shown) return screen.error;
        screen.shown = std::move(shown);
        screen.author = author;
        ++screen.version;
        picture_.reset();
        auto parsed = ui::parse(tree);
        screen.error = parsed ? std::string() : "ui(): " + parsed.error().front().message;
        screen.root = parsed ? std::make_shared<const ui::Node>(std::move(*parsed)) : nullptr;
        return screen.error;
    }
    std::uint64_t author_said(SimContext& context, const Json& event, EntityId from) {
        if (!runtime_) return 0;
        context_ = &context;
        const std::uint64_t before = runtime_->used();
        for (const EntityId id : runtime_->entities())
            if (context.world().alive(id)) runtime_->author_event(id, event, from);
        runtime_->deliver();
        report();
        context_ = nullptr;
        return runtime_->used() - before;
    }
    bool drawing() const { return runtime_ && runtime_->drawing(); }

  private:
    // Reads the images that a tree shows, once each, and gives those without a size their own.
    void images_for(ui::Node& node) {
        if (node.kind == ui::Kind::image && !node.src.empty()) {
            auto known = images_.find(node.src);
            if (known == images_.end() && images_.size() < kImages) {
                std::string why;
                if (node.src.starts_with(assets::kFilePrefix) && !player_image_file(engine_.options, node.src)) missing_.insert(node.src);
                auto pixels = read_image(node.src, why);
                std::size_t held = pixels ? pixels->rgba.size() : 0;
                for (const auto& [src, other] : images_) held += other ? other->rgba.size() : 0;
                if (held > kMostImageHeld) pixels = nullptr, why = "the pictures shown would take more than 512 MB together";
                known = images_.emplace(node.src, std::move(pixels)).first;
                if (!why.empty()) engine_.logger.log(LogLevel::error, "ui", node.src + ": " + why);
            }
            if (known != images_.end() && known->second && !node.style.find("width") && !node.style.find("height")) {
                if (!node.style.as_object()) node.style = Json::make_object();
                node.style.set("width", static_cast<double>(known->second->width)).set("height", static_cast<double>(known->second->height));
            }
        }
        for (ui::Node& child : node.children) images_for(child);
    }
    std::shared_ptr<const ui::Pixels> read_image(const std::string& path, std::string& why) {
        // A picked file is bounded by what game.pick takes, not by what a project may carry.
        const auto picked = player_image_file(engine_.options, path);
        const auto resolved = picked ? Result<fs::path>(*picked) : platform::resolve_within(engine_.options.project, path);
        if (!resolved) return why = resolved.error().front().message, nullptr;
        std::error_code error;
        const auto size = fs::file_size(*resolved, error);
        if (error || (!picked && size > kMostImageBytes)) return why = error ? "it cannot be read" : "this image is refused: its file is over 32 MB", nullptr;
        const auto read = platform::read_file(*resolved, std::size_t{512} << 20, picked ? platform::Links::refuse : platform::Links::follow);
        if (!read) return why = "it cannot be read", nullptr;
        const std::string& bytes = *read;
        auto mip = assets::decode_image(bytes, {.max_image_dimension = picked ? 16384u : 4096u});
        if (!mip) return why = mip.error().front().message, nullptr;
        // A player's large picture is made smaller, as its texture is; game.picked has said so.
        while (std::max(mip->width, mip->height) > 4096) halve(*mip);
        return std::make_shared<const ui::Pixels>(ui::Pixels{.width = mip->width, .height = mip->height, .rgba = {mip->bytes.begin(), mip->bytes.end()}});
    }

    // Reads the font files that styles name, once each. A file of a project is taken as hostile: Font::load says.
    void fonts_for(const ui::Node& node, Json& problems) {
        if (const Json* font = node.style.find("font"); font && font->as_string()) {
            const std::string& path = *font->as_string();
            if (const auto it = unread_.find(path); it != unread_.end()) {
                problems.push(path + ": " + it->second);
            } else if (!fonts_.named.contains(path)) {
                const std::string why = read_font(path);
                if (!why.empty()) {
                    unread_[path] = why;
                    problems.push(path + ": " + why);
                    engine_.logger.log(LogLevel::error, "ui", path + ": " + why);
                }
            }
        }
        for (const ui::Node& child : node.children) fonts_for(child, problems);
    }
    std::string read_font(const std::string& path) {
        if (fonts_.named.size() >= kFonts) return std::format("a project has at most {} fonts at once", kFonts);
        const auto resolved = platform::resolve_within(engine_.options.project, path);
        if (!resolved) return resolved.error().front().message;
        std::error_code error;
        const auto size = fs::file_size(*resolved, error);
        if (error || size > ui::kMostFontBytes) return error ? "it cannot be read" : "this font file is refused: it is over 32 MB";
        std::ifstream in(*resolved, std::ios::binary);
        auto font = ui::Font::load(std::string(std::istreambuf_iterator<char>(in), {}));
        if (!font) return font.error().front().message;
        fonts_.named[path] = std::move(*font);
        return {};
    }

    static constexpr std::size_t kFonts = 16, kImages = 64, kMostImageBytes = std::size_t{32} << 20;
    static constexpr std::size_t kMostImageHeld = std::size_t{512} << 20;
    std::uint64_t assets_seen_ = 0;
    std::set<std::string> missing_;  // players' pictures that were asked for before they were there
    std::map<std::string, std::shared_ptr<const ui::Pixels>> images_;  // null: could not be read
    // While a menu is open, scripts without `always` see no input; what was down when it closed, not until it is let go.
  public:
    std::set<std::string, std::less<>> menu_inputs(const input::Frame& held) const {
        std::set<std::string, std::less<>> out = withheld_;
        if (menu_open_)
            for (const auto& [name, value] : held) out.insert(name);
        // The pointer's buttons go along, under names that no action has.
        const std::uint8_t down = engine_.input->pointer() ? engine_.input->pointer()->buttons : 0;
        if (const auto bits = static_cast<std::uint8_t>(taken_ | (menu_open_ ? down : 0))) out.insert(std::string(kPointerBits) + std::to_string(bits));
        return out;
    }
    void withhold(const std::set<std::string, std::less<>>& names) {
        for (const std::string& name : names)
            if (name.starts_with(kPointerBits)) taken_ = static_cast<std::uint8_t>(taken_ | (name.back() - '0'));
            else withheld_.insert(name);
    }
    static constexpr std::string_view kPointerBits = "\npointer ";

  private:
    bool menu_open_ = false;
    std::set<std::string, std::less<>> withheld_;
    std::uint8_t taken_ = 0;      // pointer buttons that are a screen's
    bool under_pointer_ = false;  // something on a screen is
    bool carried_ = false, carry_ends_ = false;  // by the events: a drag is going on, and this is its last tick
    std::map<EntityId, Screen> screens_;
    std::shared_ptr<const ui::Picture> picture_;  // of the screens; empty after a change
    ui::Focus focus_;
    float width_ = 1920;  // of the picture that the pointer is over, in units of the screens
    ui::Fonts fonts_;
    std::map<std::string, std::string> unread_;  // and why

    using Stamp = std::pair<std::string, fs::file_time_type>;
    struct File {
        std::vector<Stamp> watched;  // the file and what it imports, as last compiled
        std::future<Compiled> pending;
        fs::file_time_type submitted{};
        std::vector<Diagnostic> errors;
        std::vector<script::Module> good;  // of the version that loaded
    };

    Stamp stamp(const std::string& path) const {
        std::error_code error;
        const auto resolved = platform::resolve_within(engine_.options.project, path);
        const auto time = resolved ? fs::last_write_time(*resolved, error) : fs::file_time_type{};
        return {path, error ? fs::file_time_type{} : time};
    }

    std::future<Compiled> submit(const std::string& path) {
        auto result = std::make_shared<std::promise<Compiled>>();
        std::future<Compiled> out = result->get_future();
        toolchain_.compile(engine_.options.project, path, types(engine_), [result](Compiled c) { result->set_value(std::move(c)); });
        return out;
    }

    // The first time a file is wanted, it is waited for.
    void compile(const std::string& path) {
        File& file = files_[path];
        file.watched = {stamp(path)};
        file.submitted = fs::file_time_type::clock::now();
        file.pending = submit(path);
        // While the clock runs the game goes on; follow_files takes the answer in.
        if (engine_.sim.state != Simulation::State::playing) load(path, file, file.pending.get());
    }

    void load(const std::string& path, File& file, Compiled compiled) {
        file.errors = std::move(compiled.errors);
        for (const Compiled::File& f : compiled.files)
            if (f.path != path && std::ranges::none_of(file.watched, [&](const Stamp& s) { return s.first == f.path; })) {
                Stamp found = stamp(f.path);
                // Saved while the compiler worked: what it read may be the old text.
                if (found.second >= file.submitted) found.second = {};
                file.watched.push_back(std::move(found));
            }
        if (file.errors.empty()) {
            std::vector<script::Module> modules;
            for (Compiled::File& f : compiled.files) modules.push_back({std::move(f.path), std::move(f.code)});
            if (const auto problem = runtime_->load(path, modules))
                file.errors.push_back({.file = problem->file, .line = problem->line, .column = problem->column, .message = problem->message});
            else {
                // A new version of a file that ran: what the old one threw is no longer about these scripts.
                if (!file.good.empty()) std::erase_if(said_, [](const auto& s) { return !s.second.message.starts_with("ui(): "); });
                file.good = std::move(modules);
            }
        }
        for (std::size_t i = 0; i < file.errors.size() && i < 10; ++i)
            engine_.logger.log(LogLevel::error, "script", place(file.errors[i]) + (runtime_->loaded(path) ? " (the version that ran goes on)" : ""));
    }

    // Takes in what has changed on disk. While the clock runs, checking goes on beside it; while it is stepped, a step
    // has the new version.
    void follow_files() {
        // While a film is made it is as when stepped, and nothing that changes on disk is taken up: the same film twice is of the same code.
        const bool filming = engine_.filming.on;
        const bool running = engine_.sim.state == Simulation::State::playing && !filming;
        const auto now = Clock::now();
        const bool look = !filming && (!running || now - looked_ >= std::chrono::milliseconds(200));
        if (look) looked_ = now;
        for (auto& [path, file] : files_) {
            if (look && !file.pending.valid() && std::ranges::any_of(file.watched, [&](const Stamp& s) { return stamp(s.first) != s; })) {
                for (Stamp& s : file.watched) s = stamp(s.first);
                file.submitted = fs::file_time_type::clock::now();
                file.pending = submit(path);
            }
            if (file.pending.valid() && (!running || file.pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready))
                load(path, file, file.pending.get());
        }
    }

    void report() {
        for (const script::Problem& p : runtime_->take_problems()) {
            const std::string where = p.line > 0 ? std::format("{}:{}:{}", p.file, p.line, p.column) : p.file;
            if (p.clock) {  // for sim.recording
                ++engine_.sim.cuts;
                if (engine_.sim.cut.size() < 100) engine_.sim.cut.push_back({context_ ? context_->tick() : engine_.sim.tick, p.file});
            }
            if (p.skipped) {
                skipped(p, where);
                continue;
            }
            if (broke_.size() < 50)
                broke_.push_back(Json(Json::Object{{"entity", describe(p.entity)}, {"file", p.file}, {"message", where + ": " + p.message}}));
            engine_.logger.log(LogLevel::error, "script", std::format("{} on {}: {}; this script is switched off until it changes", where, describe(p.entity), p.message));
            if (p.entity) note(p.entity, where + ": " + p.message);
        }
    }

    // A call that was passed over at a table: the script hears of one for a player's message, and the log says each error
    // at most once a second.
    void skipped(const script::Problem& p, const std::string& where) {
        std::string text = where + ": " + p.message;
        if (p.player != 0) {
            text += std::format(" (on what player {} sent)", p.player);
            const bool told = std::ranges::any_of(notices_, [&](const auto& n) { return n.second.find("peer")->as_uint() == p.player; });
            // Not of a failure to handle such a notice.
            if (!told && !telling_) notices_.emplace_back(p.entity, Json(Json::Object{{"type", "error"}, {"peer", p.player}, {"reason", where + ": " + p.message}}));
        }
        if (p.entity) note(p.entity, text);
        const auto now = Clock::now();
        // By the place and not the words, which a script may make of what was sent.
        const auto [said, fresh] = told_.try_emplace({p.entity, where + (p.slow ? " slow" : "") + (p.rests ? " rests" : "")}, now);
        if (!fresh && now - said->second < std::chrono::seconds(1)) return;
        said->second = now;
        if (told_.size() > 256) told_.clear();
        if (broke_.size() < 50) broke_.push_back(Json(Json::Object{{"entity", describe(p.entity)}, {"file", p.file}, {"message", text}}));
        engine_.logger.log(LogLevel::error, "script",
                           std::format("{} on {}; {}", text, describe(p.entity), p.rests ? "this call rests for 1 s" : "this call was skipped"));
    }

    // ---- script::Host

    const World& running() const { return *engine_.sim.world; }

    Result<Json> call(std::string_view command, const Json& given) override {
        std::vector<TypedResult> none;
        return call_numbers(command, given, {}, none);
    }
    Result<Json> call_numbers(std::string_view command, const Json& given, const std::vector<script::Numbers>& numbers,
                              std::vector<TypedResult>& returned) override {
        if (!numbers.empty() && command != "mesh.set" && command != "terrain.query")
            return fail(ErrorCode::invalid_value, "only mesh.set and terrain.query take typed arrays; give a plain array (Array.from)", numbers.front().name);
        if (std::ranges::find(kAllowed, command) == std::end(kAllowed))
            return fail(ErrorCode::permission_denied, "scripts may not use this command");
        const CommandSpec* spec = builtin_registry().find(command);
        if (!spec) return fail(ErrorCode::unknown_command, "unknown command");
        Json args = given.as_object() ? given : Json::make_object();
        // What a menu sounds is heard while the game it paused stands still.
        if (command == "audio.play" && !args.find("while_paused") && runtime_ && runtime_->acting_always()) args.set("while_paused", true);
        if (std::ranges::any_of(spec->args.fields, [](const Field& f) { return f.name == "world"; })) args.set("world", "running");
        Errors errors;
        validate(spec->args, args, "", errors);
        if (!errors.empty()) return fail(std::move(errors));
        // Nothing more is heard of who a script puts out, from here on: in a replay as in the run.
        if (command == "net.drop")
            silence(static_cast<std::uint32_t>(*args.find("player")->as_number()));
        // The command itself changes the authored scene and writes the journal; a script acts on the running one.
        if (command == "animator.play") return play(args);
        Call call{.engine = engine_, .args = args, .connection = 0, .session = session_};
        call.script = true;
        call.numbers = &numbers;
        call.deadline = engine_.worked() + std::chrono::seconds(1);
        auto reply = spec->handler(call);
        if (!reply) return fail(std::move(reply.error()));
        returned = std::move(reply->typed);
        return std::move(reply->result);
    }

    Result<Json> play(const Json& args) {
        const auto id = running().resolve(*args.find("entity")->as_string());
        if (!id || !running().alive(*id)) return fail(ErrorCode::not_found, "there is no such entity in the running world", "entity");
        auto read = Engine::Impl::play_of(args);
        if (!read) return fail(std::move(read.error()));
        const Engine::Impl::Play& what = *read;
        if (what.clip.contains('#')) await_file(engine_, what.clip);
        if (what.reference && what.reference->first.contains('#')) await_file(engine_, what.reference->first);
        auto next = engine_.played(running(), *id, what);
        if (!next) return fail(std::move(next.error()));
        Json out(Json::Object{{"clip", what.layer ? scene::animator_layer(*next, *what.layer).clip : next->clip}});
        if (auto set = context_->set(*id, std::move(*next)); !set) return fail(std::move(set.error()));
        return out;
    }

    std::optional<EntityId> find(std::string_view reference) override {
        const auto id = running().resolve(reference);
        if (!id || !running().alive(*id)) return std::nullopt;
        return *id;
    }
    bool alive(EntityId entity) override { return running().alive(entity); }
    std::string describe(EntityId entity) override {
        if (!engine_.sim.world) return to_string(entity);
        return running().path(entity).value_or(to_string(entity));
    }
    std::optional<script::Action> action(std::string_view name) override {
        if (!engine_.input->map().actions.contains(name)) return std::nullopt;
        const InputSystem::State s = engine_.input->action(name);
        if ((menu_open_ || withheld_.contains(name)) && !(runtime_ && runtime_->acting_always())) return script::Action{};
        return script::Action{s.x, s.y, s.held, s.was_held};
    }

    std::optional<script::Pointer> pointer() override {
        const std::optional<input::Pointer>& now = engine_.input->pointer();
        // Held, the cursor is nowhere, without a window too.
        if (!now || !(engine_.input->cursor_free() || focus_.dragging() || carried_)) return std::nullopt;
        const std::optional<input::Pointer>& was = engine_.input->pointer_before();
        script::Pointer out{.x = now->x, .y = now->y, .aspect = now->aspect, .wheel = now->wheel, .height = now->height, .held = now->buttons,
                            .before = was ? was->buttons : std::uint8_t{0}, .over_ui = menu_open_ || under_pointer_ || taken_ != 0};
        // What was pressed on a screen is the screen's until it has been let go.
        if (!(runtime_ && runtime_->acting_always())) {
            out.held = static_cast<std::uint8_t>(out.held & ~taken_);
            out.before = static_cast<std::uint8_t>(out.before & ~taken_);
            if (menu_open_ || under_pointer_) out.wheel = 0;
        }
        ray_through(*now, out);
        return out;
    }
    // From the camera that the picture is taken with: the first active one, or else the first.
    void ray_through(const input::Pointer& p, script::Pointer& out) {
        const World& world = running();
        const scene::ComponentType type = scene::ComponentType::camera;
        std::vector<EntityId> cameras = world.query({&type, 1});
        std::ranges::sort(cameras);
        if (cameras.empty()) return;
        EntityId chosen = cameras.front();
        for (const EntityId id : cameras)
            if (world.get<scene::Camera>(id)->active) {
                chosen = id;
                break;
            }
        const scene::Camera camera = *world.get<scene::Camera>(chosen);
        const std::optional<Mat4> at = world.world_transform(chosen);
        if (!at) return;
        const auto axis = [&](std::size_t column) {
            const Vec3 v{at->m[column * 4], at->m[column * 4 + 1], at->m[column * 4 + 2]};
            const float length = std::hypot(v.x, v.y, v.z);
            return length > 0 ? Vec3{v.x / length, v.y / length, v.z / length} : v;
        };
        const Vec3 right = axis(0), up = axis(1), back = axis(2);
        const bool flat = camera.projection == scene::Projection::orthographic;
        const float half = flat ? camera.ortho_height / 2 : std::tan(camera.fov_y / 2);
        const float sx = (2 * p.x - 1) * half * p.aspect, sy = (1 - 2 * p.y) * half;
        Vec3 from{at->m[12], at->m[13], at->m[14]}, along{-back.x, -back.y, -back.z};
        Vec3& moved = flat ? from : along;
        moved = {moved.x + right.x * sx + up.x * sy, moved.y + right.y * sx + up.y * sy, moved.z + right.z * sx + up.z * sy};
        const float length = std::hypot(along.x, along.y, along.z);
        out.has_ray = length > 0;
        out.origin = from;
        if (length > 0) out.direction = {along.x / length, along.y / length, along.z / length};
    }

    bool has(EntityId entity, scene::ComponentType type) override { return running().component(entity, type).has_value(); }

    std::optional<scene::FieldValue> read(EntityId entity, scene::ComponentType type, std::size_t field) override {
        // The one that is read hundreds of times a tick, without copying the component.
        if (type == scene::ComponentType::transform) {
            const auto* t = running().get<scene::Transform>(entity);
            if (!t) return std::nullopt;
            if (field == 0) return scene::FieldValue(t->position);
            if (field == 1) return scene::FieldValue(t->rotation);
            return scene::FieldValue(t->scale);
        }
        const auto value = running().component(entity, type);
        if (!value) return std::nullopt;
        return scene::schema_of(type).fields[field].get(*value);
    }

    Result<void> write(EntityId entity, scene::ComponentType type, std::size_t field, const scene::FieldValue& given) override {
        auto value = running().component(entity, type);
        if (!value) return fail(ErrorCode::not_found, std::format("{} has no {}", describe(entity), scene::schema_of(type).name));
        scene::schema_of(type).fields[field].set(*value, given);
        return context_->set(entity, std::move(*value));
    }

    void log(LogLevel level, std::string_view message) override { engine_.logger.log(level, "script", message); }

    Engine::Impl& engine_;
    Connection session_;
    script::Toolchain toolchain_;
    std::unique_ptr<script::Runtime> runtime_;
    SimContext* context_ = nullptr;  // of the tick that is running
    std::map<std::string, File> files_;
    std::map<EntityId, std::vector<EntityId>> inside_;  // what touched each watching entity at the last tick
    std::map<EntityId, std::vector<script::Contact>> waiting_;  // for those who have had no turn
    std::map<EntityId, std::vector<script::NavEvent>> ways_;    // likewise, of nav.go
    EntityId next_{};                                    // who goes first
    // Steps of on_net and what it sends, of one player and of all of them, in a tick.
    static constexpr std::uint64_t kPlayerSteps = 1'000, kPlayersSteps = 5'000;
    static constexpr std::size_t kBehind = 64;
    static constexpr int kForgiven = 120;
    static constexpr std::uint64_t kMessageSteps = 100, kMostDebt = 200'000;
    static constexpr double kMsPerStep = 0.002, kUnseenMs = 4, kForgottenMs = 0.1;
    std::map<std::uint32_t, std::deque<Json>> from_player_;
    std::map<std::uint32_t, std::uint64_t> spent_;
    std::map<std::uint32_t, std::uint64_t> heard_;  // events of each player in this tick
    std::map<std::uint32_t, double> native_ms_, unseen_;  // of this tick: what the C++ took for them, and what no step counted
    std::map<std::pair<std::uint32_t, std::uint64_t>, std::uint64_t> owed_;  // by player and `heard_`: from a replay's record
    std::uint32_t turn_[2] = {};  // whose turn it was last, of the quiet and of the costly
    std::map<std::uint32_t, int> costly_;  // ticks until a player counts as quiet again
    std::vector<std::pair<EntityId, Json>> notices_;     // of failures, for the next tick
    bool telling_ = false;                               // on_net is being given one
    std::map<std::pair<EntityId, std::string>, Clock::time_point> told_;
    Json::Array broke_;                                  // since take_broke()
    struct Found {
        std::string file;
        std::filesystem::file_time_type time;
        std::string message;
    };
    std::map<EntityId, Found> checked_;
    Clock::time_point looked_{};
};

namespace {

Result<Reply> script_types(Call& call) {
    Reply reply;
    reply.result.set("text", types(call.engine));
    return reply;
}

Result<Reply> ui_tree(Call& call) {
    const auto side = [&](const char* name, double otherwise) {
        const Json* given = call.args.find(name);
        return static_cast<float>(given ? given->as_number().value_or(otherwise) : otherwise);
    };
    Reply reply;
    reply.result = call.engine.scripts->screens(call.engine.sim.world ? *call.engine.sim.world : call.engine.authored, side("width", 1920), side("height", 1080));
    return reply;
}

Result<Reply> ui_press(Call& call) {
    std::optional<std::string> entity;
    if (const Json* given = call.args.find("entity")) entity = *given->as_string();
    Reply reply;
    auto done = call.engine.scripts->press(*call.args.find("name")->as_string(), call.args.find("value"), entity);
    if (!done) return fail(std::move(done.error()));
    reply.result = std::move(*done);
    return reply;
}

Result<Reply> ui_type(Call& call) {
    std::optional<std::string> entity;
    if (const Json* given = call.args.find("entity")) entity = *given->as_string();
    Json::Array edits;
    const auto add = [&](bool text, const std::string& what) { edits.push_back(Json(Json::Array{text, what})); };
    if (const Json* text = call.args.find("text")) add(true, *text->as_string());
    if (const Json* keys = call.args.find("keys"))
        for (const Json& key : *keys->as_array()) {
            std::string_view rest = *key.as_string();
            for (const std::string_view prefix : {"shift+", "alt+", "cmd+", "ctrl+"})
                if (rest.starts_with(prefix)) rest.remove_prefix(prefix.size());
            constexpr std::string_view known[]{"left", "right", "up", "down", "home", "end", "backspace", "delete", "enter", "escape", "tab", "all",
                                               "copy", "cut", "paste"};
            if (std::ranges::find(known, rest) == std::end(known))
                return fail(ErrorCode::invalid_value,
                            "there is no key \"" + *key.as_string() +
                                "\": left, right, up, down, home, end, backspace, delete, enter, escape, tab, all, copy, cut, paste, with shift+, alt+, cmd+ or ctrl+",
                            "keys");
            add(false, *key.as_string());
        }
    if (const Json* submit = call.args.find("submit"); submit && submit->as_bool().value_or(false)) add(false, "enter");
    const Json* name = call.args.find("name");
    auto done = call.engine.scripts->type(name ? name->as_string() : nullptr, std::move(edits), entity, false);
    if (!done) return fail(std::move(done.error()));
    Reply reply;
    reply.result = std::move(*done);
    return reply;
}

Result<Reply> ui_scroll(Call& call) {
    std::optional<std::string> entity;
    if (const Json* given = call.args.find("entity")) entity = *given->as_string();
    Reply reply;
    auto done = call.engine.scripts->scroll(*call.args.find("name")->as_string(), call.args.find("by"), call.args.find("to"), entity);
    if (!done) return fail(std::move(done.error()));
    reply.result = std::move(*done);
    return reply;
}

Result<Reply> ui_drag(Call& call) {
    std::optional<std::string> entity;
    if (const Json* given = call.args.find("entity")) entity = *given->as_string();
    const Json* onto = call.args.find("onto");
    Reply reply;
    auto done = call.engine.scripts->carry(*call.args.find("name")->as_string(), call.args.find("by"), call.args.find("to"), onto ? onto->as_string() : nullptr, entity);
    if (!done) return fail(std::move(done.error()));
    reply.result = std::move(*done);
    return reply;
}

Result<Reply> ui_focus(Call& call) {
    std::optional<std::string> entity;
    if (const Json* given = call.args.find("entity")) entity = *given->as_string();
    const Json* name = call.args.find("name");
    auto done = call.engine.scripts->type(name ? name->as_string() : nullptr, {}, entity, true);
    if (!done) return fail(std::move(done.error()));
    Reply reply;
    reply.result = std::move(*done);
    return reply;
}

Result<Reply> script_status(Call& call) {
    Reply reply;
    reply.result = call.engine.scripts->status(call.engine.sim.world ? *call.engine.sim.world : call.engine.authored);
    return reply;
}

Json describe(const Diagnostic& d) {
    Json out(Json::Object{{"file", d.file}, {"line", d.line}, {"column", d.column}, {"message", d.message}});
    if (d.code) out.set("code", std::format("TS{}", d.code));
    if (!d.expected.empty()) out.set("expected", d.expected).set("found", d.found);
    return out;
}

// What a scene gives a script's parameters, against what the script declares.
struct Use {
    std::string entity;
    Json params;
    std::vector<std::string> missing;  // entities named by params that the scene does not have
};

void check_use(const std::string& file, const Compiled& compiled, const Use& use, Json& errors) {
    const auto wrong = [&](const std::string& message) {
        errors.push(Json(Json::Object{{"file", file}, {"line", 0}, {"column", 0}, {"entity", use.entity}, {"message", message}}));
    };
    if (const Json::Object* given = use.params.as_object())
        for (const auto& [name, value] : *given) {
            const Json* declared = compiled.params.find(name);
            const std::string problem = declared ? script::param_problem(*declared, value) : "the script declares no such parameter";
            if (!problem.empty()) wrong("params." + name + ": " + problem);
        }
}

// Everything about the scene is read before; the compiler answers on its own thread.
struct Gathered {
    std::mutex mutex;
    std::map<std::string, std::vector<Use>> uses;
    std::map<std::string, Compiled> done;
    std::set<std::string> names;  // of every entity, to find those that params name
};

void gather_names(const World& world, Gathered& into) {
    for (const EntityId id : world.entities()) {
        into.names.insert(to_string(id));
        if (auto path = world.path(id)) into.names.insert(*path);
    }
}

// What is wrong with one file of the check and with what entities give it.
void problems_of(const Gathered& gathered, const std::string& file, const Compiled& compiled, Json& errors) {
    for (const Diagnostic& d : compiled.errors) errors.push(describe(d));
    if (!compiled.errors.empty()) return;
    const auto uses = gathered.uses.find(file);
    if (uses == gathered.uses.end()) return;
    for (const Use& use : uses->second) {
        check_use(file, compiled, use, errors);
        if (const Json::Object* declared = compiled.params.as_object())
            for (const auto& [name, value] : *declared) {
                if (!value.find("entity")) continue;
                const Json* given = use.params.find(name);
                const Json& named = given ? *given : *value.find("entity");
                if (const std::string* at = named.as_string(); at && !gathered.names.contains(*at))
                    errors.push(Json(Json::Object{{"file", file}, {"line", 0}, {"column", 0}, {"entity", use.entity},
                                                  {"message", "params." + name + ": there is no entity at " + *at}}));
            }
    }
}

// Compiles the files of the uses, then calls `done`: on the compiler's thread, or at once if there are none.
void compile_all(script::Toolchain& toolchain, const fs::path& project, const std::string& declarations, const std::shared_ptr<Gathered>& gathered,
                 const std::function<void()>& done) {
    const std::size_t count = gathered->uses.size();
    if (count == 0) return done();
    std::vector<std::string> paths;
    for (const auto& [file, uses] : gathered->uses) paths.push_back(file);
    for (const std::string& path : paths)
        toolchain.compile(project, path, declarations, [gathered, path, count, done](Compiled c) {
            bool all = false;
            {
                const std::lock_guard guard(gathered->mutex);
                gathered->done[path] = std::move(c);
                all = gathered->done.size() == count;
            }
            if (all) done();
        });
}

Result<Reply> script_check(Call& call) {
    Engine::Impl& engine = call.engine;
    const World& world = engine.sim.world ? *engine.sim.world : engine.authored;
    const Json* only = call.args.find("file");

    auto gathered = std::make_shared<Gathered>();
    if (only) gathered->uses[*only->as_string()];
    for (const EntityId id : world.query(std::array{scene::ComponentType::script})) {
        const auto& component = *world.get<scene::Script>(id);
        if (component.file.empty() || (only && component.file != *only->as_string())) continue;
        gathered->uses[component.file].push_back({.entity = world.path(id).value_or(to_string(id)), .params = component.params});
    }
    gather_names(world, *gathered);

    std::vector<std::string> last_run;
    for (const auto& [file, what] : engine.scripts->went_wrong())
        if (!only || file == *only->as_string()) last_run.push_back(what);

    Reply reply;
    reply.later = [gathered, last_run, system = engine.scripts, project = engine.options.project, declarations = types(engine)](std::function<void(Result<Reply>)> done) {
        compile_all(system->toolchain(), project, declarations, gathered, [gathered, last_run, done = std::move(done)] {
            Json errors = Json::make_array();
            Json warnings = Json::make_array();
            Json files = Json::make_array();
            std::set<std::string> warned;  // an import that several files share is told of once
            for (const auto& [file, compiled] : gathered->done) {
                files.push(file);
                for (const Diagnostic& d : compiled.warnings)
                    if (warned.insert(std::format("{}:{}:{}", d.file, d.line, d.column)).second) warnings.push(describe(d));
                problems_of(*gathered, file, compiled, errors);
            }
            Reply answer;
            answer.result.set("ok", errors.as_array()->empty()).set("files", std::move(files)).set("errors", std::move(errors));
            for (const std::string& what : last_run) warnings.push(Json(Json::Object{{"message", "in the last run, " + what}}));
            answer.result.set("warnings", std::move(warnings));
            done(std::move(answer));
        });
    };
    return reply;
}

}  // namespace

// A file without a script of its own, which others import; nothing else is wrong with it.
static bool for_imports_only(const Compiled& compiled) {
    return compiled.errors.size() == 1 && compiled.errors.front().file == compiled.entry && compiled.errors.front().message == "has no `export default script({...})`";
}

void compile_scripts_ahead(Engine::Impl& engine) { if (engine.scripts) engine.scripts->compile_ahead(engine.authored); }

void refresh_types(Engine::Impl& engine) {
    const auto path = engine.options.project / "aether.d.ts";
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return;
    const std::string now = types(engine);
    if (const auto old = platform::read_file(path, std::size_t{4} << 20); old && *old == now) return;
    if (auto written = platform::write_file_atomic(path, now); !written)
        engine.logger.log(LogLevel::warn, "script", "aether.d.ts is out of date and cannot be written: " + written.error().front().message + "; script.types gives its text");
}

Result<Json> Engine::compile_scripts(const std::vector<std::string>& entries) {
    Json scripts = Json::make_object();
    Errors errors;
    for (const std::string& entry : entries) {
        Compiled compiled = impl_->scripts->compiled_now(entry);
        if (for_imports_only(compiled)) compiled.errors.clear();  // for author.release; an entity that names it is told as the game runs
        for (const Diagnostic& d : compiled.errors) errors.push_back({.code = ErrorCode::invalid_value, .message = place(d), .path = entry});
        Json files = Json::make_array();
        for (const Compiled::File& file : compiled.files) files.push(Json(Json::Object{{"path", file.path}, {"code", file.code}}));
        scripts.set(entry, Json(Json::Object{{"files", std::move(files)}}));
    }
    if (!errors.empty()) return fail(std::move(errors));
    return Json(Json::Object{{"scripts", std::move(scripts)}});
}

Result<void> Engine::ship_scripts(const Json& shipped) {
    const auto unfit = [] { return fail(ErrorCode::invalid_value, "the compiled scripts are damaged", "scripts"); };
    const Json* scripts = shipped.find("scripts");
    if (!scripts || !scripts->as_object()) return unfit();
    for (const auto& [entry, value] : *scripts->as_object()) {
        const Json* files = value.find("files");
        if (!files || !files->as_array()) return unfit();
        Compiled compiled;
        compiled.entry = entry;
        for (const Json& one : *files->as_array()) {
            const Json *path = one.find("path"), *code = one.find("code");
            if (!path || !path->as_string() || !code || !code->as_string()) return unfit();
            compiled.files.push_back({*path->as_string(), *code->as_string()});
        }
        impl_->scripts->toolchain().keep(std::move(compiled));
    }
    return {};
}

void script_events(Engine::Impl& engine, SimContext& context, std::span<const animation::Player::Fired> fired) { engine.scripts->events(context, fired); }

Json take_broken_scripts(Engine::Impl& engine) { return engine.scripts->take_broke(); }
std::vector<std::uint32_t> players_behind(Engine::Impl& engine) { return engine.scripts ? engine.scripts->behind() : std::vector<std::uint32_t>(); }
std::vector<Json> script_warnings(Engine::Impl& engine) {
    return engine.sim.world ? engine.scripts->warnings(*engine.sim.world) : std::vector<Json>{};
}

void check_changed_scripts(Engine::Impl& engine, Reply& reply) {
    if (engine.scripts_changed.empty() || reply.later) return;
    auto gathered = std::make_shared<Gathered>();
    for (const EntityId id : std::exchange(engine.scripts_changed, {})) {
        const auto* component = engine.authored.alive(id) ? engine.authored.get<scene::Script>(id) : nullptr;
        if (component && !component->file.empty())
            gathered->uses[component->file].push_back({.entity = engine.authored.path(id).value_or(to_string(id)), .params = component->params});
    }
    if (gathered->uses.empty()) return;
    gather_names(engine.authored, *gathered);
    // What the command answered stays; the warnings are added to it. It waits for the compiler, but not for long: the
    // answer then says so, and script.status tells once the check is done.
    struct Checked {
        std::mutex mutex;
        bool ready = false;
    };
    reply.later = [gathered, result = reply.result, &engine, declarations = types(engine)](std::function<void(Result<Reply>)> done) {
        auto state = std::make_shared<Checked>();
        compile_all(engine.scripts->toolchain(), engine.options.project, declarations, gathered, [state] {
            const std::lock_guard guard(state->mutex);
            state->ready = true;
        });
        engine.waiting.push_back([gathered, state, result, done = std::move(done), &engine, until = Clock::now() + std::chrono::seconds(2)](Clock::time_point now) mutable {
            Reply answer;
            answer.result = result;
            {
                const std::lock_guard guard(state->mutex);
                if (!state->ready) {
                    if (done && now >= until) {
                        answer.warnings.push_back(Json(Json::Object{{"code", "script"}, {"message", "still checking the script after 2 s, see script.status"}}));
                        std::exchange(done, nullptr)(std::move(answer));
                    }
                    return false;
                }
            }
            for (const auto& [file, compiled] : gathered->done) {
                Json errors = Json::make_array();
                problems_of(*gathered, file, compiled, errors);
                std::map<std::string, std::string> first;  // by entity, for script.status
                for (const Json& error : *errors.as_array()) {
                    const auto text = [&](std::string_view key) { const Json* v = error.find(key); return v && v->as_string() ? *v->as_string() : std::string(); };
                    const Json* line = error.find("line");
                    const double at = line ? line->as_number().value_or(0) : 0;
                    std::string where = text("file");
                    if (at > 0) where += std::format(":{}:{}", static_cast<int>(at), static_cast<int>(error.find("column")->as_number().value_or(0)));
                    const std::string named = text("entity");
                    for (const Use& use : gathered->uses[file]) {
                        if (!named.empty() && use.entity != named) continue;
                        first.try_emplace(use.entity, where + ": " + text("message"));
                        if (answer.warnings.size() < 20)
                            answer.warnings.push_back(Json(Json::Object{
                                {"code", "script"}, {"entity", use.entity}, {"file", text("file")}, {"line", at},
                                {"message", where + ": " + text("message") + ". The script of " + use.entity + " does not run as written until this is fixed: edit the file, or change Script"}}));
                    }
                }
                for (const Use& use : gathered->uses[file])
                    if (const auto id = engine.authored.resolve(use.entity)) engine.scripts->remember(*id, file, first[use.entity]);
            }
            if (done) std::exchange(done, nullptr)(std::move(answer));
            return true;
        });
    };
}

Result<Json> save_scripts(Engine::Impl& engine) { return engine.scripts->save(); }

std::set<std::string, std::less<>> menu_inputs(Engine::Impl& engine, const input::Frame& held) { return engine.scripts->menu_inputs(held); }
void withhold_inputs(Engine::Impl& engine, const std::set<std::string, std::less<>>& names) { engine.scripts->withhold(names); }

Result<void> load_scripts(Engine::Impl& engine, const Json& saved) {
    Result<void> out;
    engine.scripts->reset();
    engine.between_ticks([&](SimContext& context) { out = engine.scripts->load(context, saved); });
    return out;
}

bool scripts_ready(Engine::Impl& engine) { return !engine.scripts || !engine.sim.world || engine.scripts->ready(*engine.sim.world); }

Result<Json> call_as_game(Engine::Impl& engine, std::string_view command, const Json& args, const std::vector<script::Numbers>& numbers) {
    return engine.scripts->from_game(command, args, numbers);
}
std::optional<script::Action> game_action(Engine::Impl& engine, std::string_view name) { return engine.scripts->game_action(name); }
std::optional<script::Pointer> game_pointer(Engine::Impl& engine) { return engine.scripts->game_pointer(); }
void game_emit(Engine::Impl& engine, EntityId to, std::string name, Json data) { engine.scripts->emit(to, std::move(name), std::move(data)); }

std::string show_author(Engine::Impl& engine, EntityId on, const std::string& author, const Json& tree) { return engine.scripts->show_author(on, author, tree); }
std::uint64_t author_said(Engine::Impl& engine, SimContext& context, const Json& event, EntityId from) { return engine.scripts->author_said(context, event, from); }
bool scripts_drawing(const Engine::Impl& engine) { return engine.scripts->drawing(); }
Result<std::vector<script::Module>> script_modules(Engine::Impl& engine, const std::string& path) {
    Compiled compiled = engine.scripts->compiled_now(path);
    if (for_imports_only(compiled)) compiled.errors.clear();
    if (!compiled.errors.empty()) return fail(ErrorCode::invalid_value, place(compiled.errors.front()), "path");
    std::vector<script::Module> out;
    for (Compiled::File& f : compiled.files) out.push_back({std::move(f.path), std::move(f.code)});
    if (std::ranges::none_of(out, [&](const script::Module& m) { return m.path == path; })) return fail(ErrorCode::not_found, path + ": there is no such script file in the project", "path");
    return out;
}

void add_scripts(Engine::Impl& engine) {
    auto system = std::make_unique<ScriptSystem>(engine);
    engine.scripts = system.get();
    engine.systems.push_back(std::move(system));
}

void register_script_commands(Registry& registry) {
    using namespace shape;
    registry.add({.name = "script.check",
                  .doc = "Type-check scripts in strict mode without running them, and the params that entities give them. "
                         "Without file: every script of the scene.",
                  .kind = CommandKind::query,
                  .args = object({{"file", string("Path within the project", 1024)}}),
                  .result = object({{"ok", boolean("")}, {"files", array(string(""), "")},
                                    {"errors", array(map(""), "file, line, column, message; code, expected and found where TypeScript says; entity for params")},
                                    {"warnings", array(map(""), "file, line, column, message: what runs but will surprise")}}),
                  .handler = &script_check});
    registry.add({.name = "script.types",
                  .doc = "aether.d.ts: the TypeScript declarations of everything a script has.",
                  .kind = CommandKind::query,
                  .result = object({{"text", string("")}}),
                  .handler = &script_types});
    registry.add({.name = "script.status",
                  .doc = "The scripts of the running world: which run, which are switched off and why, which rest at a network table (resting), and errors of their files.",
                  .kind = CommandKind::query,
                  .result = object({{"scripts", array(map(""), "")}, {"files", array(map(""), "file, loaded, errors; memory: used_mb and allowed_mb of its heap")}}),
                  .handler = &script_status});
}

std::shared_ptr<const ui::Picture> ui_picture(Engine::Impl& engine) { return guard_picture(engine, engine.scripts ? engine.scripts->picture() : nullptr); }
bool ui_typing(Engine::Impl& engine) { return engine.scripts && engine.scripts->typing(); }

void register_ui_commands(Registry& registry) {
    using namespace shape;
    registry.add({.name = "ui.tree",
                  .doc = "Text and menus as the scripts' ui() shows them now: every element with its kind, name, text and box "
                         "[x, y, width, height], parents first. Units are 1/1080 of the picture's height.",
                  .kind = CommandKind::query,
                  .args = object({{"width", number("Of the picture in units; 1920 by default", 64, 16384)},
                                  {"height", number("1080 by default", 64, 16384)}}),
                  .result = object({{"screens", array(map(""), "entity, version, elements or error")}, {"problems", array(string(""), "Font files that were refused")}}),
                  .handler = &ui_tree});
    registry.add({.name = "ui.press", .game = true,
                  .doc = "Press a button, or set a slider or toggle, of what the scripts' ui() shows, by the name ui.tree gives it as `pressable`: "
                         "for a menu without a window or a mouse. The script hears of it in the next tick (sim.step while the sim is not playing), "
                         "and it is in sim.recording. Works while the game is paused.",
                  .kind = CommandKind::mutation,
                  .args = object({{"name", string("As ui.tree's `pressable`"), true},
                                  {"value", number("Of a slider, or of a toggle (0 or 1); a toggle without it flips")},
                                  {"entity", string("ID or /path of whose screen, if two have the name")}}),
                  .result = object({{"entity", string("")}, {"tick", integer("When the script hears of it")}}),
                  .handler = &ui_press});
    registry.add({.name = "ui.type", .game = true,
                  .doc = "Type into a field of what the scripts' ui() shows, as a player would, in the next tick: text, then keys, then enter if submit. "
                         "The field takes the keyboard. The script hears change and submit, and those are what sim.recording keeps.",
                  .kind = CommandKind::mutation,
                  .args = object({{"name", string("As ui.tree's `pressable`; the field that has the keyboard if not given")},
                                  {"text", string("Typed at the cursor, over what is selected", 4096)},
                                  {"keys", array(string(""), "Such as [\"all\", \"backspace\"] or [\"shift+left\", \"cut\"]", 1, 200)},
                                  {"submit", boolean("Press enter after it")},
                                  {"entity", string("ID or /path of whose screen, if two have the name")}}),
                  .result = object({{"entity", string("")}, {"tick", integer("When it is typed")}}),
                  .handler = &ui_type});
    registry.add({.name = "ui.scroll", .game = true,
                  .doc = "Scroll an element with overflow \"scroll\" of what the scripts' ui() shows, in the next tick: by units down, or to a place. "
                         "ui.tree gives its `scroll` and the height of its `content`.",
                  .kind = CommandKind::mutation,
                  .args = object({{"name", string("Its name"), true},
                                  {"by", number("Units down; negative: up")},
                                  {"to", any("\"start\", \"end\" or units from the top")},
                                  {"entity", string("ID or /path of whose screen, if two have the name")}}),
                  .result = object({{"entity", string("")}, {"tick", integer("")}}),
                  .handler = &ui_scroll});
    registry.add({.name = "ui.drag", .game = true,
                  .doc = "Drag an element with drag: true as the pointer would, in the next three ticks: down on its middle, to the place, let go. "
                         "The script hears drag start, move and end, and sees input.pointer (and its ray) meanwhile. A distance of 6 units or less is a click.",
                  .kind = CommandKind::mutation,
                  .args = object({{"name", string("The element's name"), true},
                                  {"by", any("[dx, dy] in the units of ui.tree")},
                                  {"to", any("[x, y] in the units of ui.tree: 1080 high, 1920 wide at 16:9")},
                                  {"onto", string("The name of an element with drop: true")},
                                  {"entity", string("ID or /path of whose screen, if two have the name")}}),
                  .result = object({{"entity", string("")}, {"tick", integer("When it begins")}, {"ends", integer("When it is let go")}}),
                  .handler = &ui_drag});
    registry.add({.name = "ui.focus", .game = true,
                  .doc = "Give a field the keyboard, the cursor at its end, in the next tick; without name, take it back. While a field has it the game gets no actions.",
                  .kind = CommandKind::mutation,
                  .args = object({{"name", string("As ui.tree's `pressable`")}, {"entity", string("ID or /path of whose screen, if two have the name")}}),
                  .result = object({{"entity", string("")}, {"tick", integer("")}}),
                  .handler = &ui_focus});
}

}  // namespace aether::nexus
