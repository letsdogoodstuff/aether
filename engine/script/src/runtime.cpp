#include "aether/script/runtime.h"

#include <quickjs.h>

#include <algorithm>
#include "aether/platform/process.h"
#include <cstring>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <format>
#include <map>
#include <set>
#include <span>

#include "aether/core/json.h"

namespace aether::script {
namespace {

// A sanitizer's frames are many times as large.
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define AETHER_DEEP_FRAMES
#endif
#endif
#ifdef AETHER_DEEP_FRAMES
constexpr std::size_t kStackScale = 12, kMostStack = std::size_t{5} << 20;
#else
constexpr std::size_t kStackScale = 1, kMostStack = std::size_t{1} << 20;
#endif
// Of the 8 MB that a thread with scripts has.
constexpr std::size_t stack_of(std::size_t asked) { return std::min(asked * kStackScale, kMostStack); }

using Clock = std::chrono::steady_clock;
using scene::ComponentType, scene::FieldType, scene::FieldValue;

// The part of the runtime that is JavaScript: the script's own globals and Entity. It gets the native functions and the
// component names as arguments, so none of them is a global that a script could reach.
constexpr std::string_view kPrelude = R"js(
(function (native, components, others) {
  "use strict";
  // What a stack trace hands out includes the functions below.
  Object.defineProperty(Error, "prepareStackTrace", { value: undefined, writable: false, configurable: false });
  // The same start gives the same run: chance from a seed, the time of the simulation, nothing that tells of the machine.
  const RealDate = Date, trunc = Math.trunc;
  let seed = native.seed() | 0;
  Math.random = () => { seed = seed + 0x6d2b79f5 | 0; let t = Math.imul(seed ^ seed >>> 15, 1 | seed); t = t + Math.imul(t ^ t >>> 7, 61 | t) ^ t; return ((t ^ t >>> 14) >>> 0) / 4294967296 };
  const now = () => trunc(native.time());
  const SimDate = function Date(...a) { return new.target ? Reflect.construct(RealDate, a.length ? a : [now()], new.target) : new RealDate(now()).toString() };
  SimDate.prototype = RealDate.prototype; SimDate.now = now; SimDate.parse = RealDate.parse; SimDate.UTC = RealDate.UTC; RealDate.prototype.constructor = SimDate;
  globalThis.Date = SimDate; delete globalThis.performance; delete globalThis.WeakRef; delete globalThis.FinalizationRegistry;
  const views = Object.create(null), types = Object.create(null);
  components.forEach((c, t) => {
    types[c.name] = t;
    const View = class { constructor(n) { this.__n = n } };
    c.fields.forEach((field, f) => Object.defineProperty(View.prototype, field, {
      enumerable: true,
      get() { return native.read(this.__n, t, f) },
      set(value) { native.write(this.__n, t, f, value) },
    }));
    views[c.name] = View;
  });
  const typeOf = name => {
    if (!(name in types)) throw new Error("there is no component " + name);
    return types[name];
  };
  const cache = new Map();
  class Entity {
    constructor(n) {
      Object.defineProperty(this, "__n", { value: n });
      Object.defineProperty(this, "transform", { value: Object.freeze(new views.Transform(n)) });
      Object.freeze(this);
    }
    get id() { return native.id(this.__n) }
    get path() { return native.describe(this.__n) }
    get exists() { return native.alive(this.__n) }
    has(name) { return native.has(this.__n, typeOf(name)) }
    get(name) { return this.has(name) ? new views[name](this.__n) : undefined }
    get animator() { return Object.freeze({ play: (clip, options) => { native.call("animator.play", { ...options, entity: this, clip: String(clip ?? "") }) } }) }
    animation(layer) { const is = native.call("sim.animation", { entity: this }); return layer === undefined ? is.playing : is.layers.filter(one => one.layer === layer) }
    play(clip, options) {
      const { variants = [], ...rest } = options ?? {};
      const all = [clip, ...variants];
      return native.call("audio.play", { ...rest, clip: String(all[trunc(Math.random() * all.length)]), entity: this }).voice;
    }
    send(name, data) { return native.send(this.__n, name, data ?? null) }
  }
  const entity = n => {
    let e = cache.get(n);
    if (e === undefined) cache.set(n, e = new Entity(n));
    return e;
  };
  const tryFind = path => { const n = native.find(String(path)); return n === undefined ? undefined : entity(n) };
  const show = v => typeof v === "string" ? v : v instanceof Entity ? v.path : JSON.stringify(v);
  // An element of ui(). What is undefined is left out, so that `width: wide ? 300 : undefined` says nothing.
  const given = o => Object.fromEntries(Object.entries(o ?? {}).filter(([, v]) => v !== undefined));
  const element = (kind, props, children) => {
    const out = { ...given(props), kind };
    if (out.style) out.style = given(out.style);
    if (children) out.children = children.flat(8).filter(c => c !== false && c !== null && c !== undefined);
    return out;
  };
  Object.assign(globalThis, {
    script: definition => definition,
    ui: Object.freeze({
      box: (props, ...children) => element("box", props, children),
      list: (props, ...children) => element("list", props, children),
      text: (text, props) => element("text", { ...props, text: String(text) }),
      image: (src, props) => element("image", { ...props, src: String(src) }),
      button: (label, props) => element("button", { ...props, text: String(label) }),
      slider: props => element("slider", props),
      toggle: props => element("toggle", props),
      field: props => element("field", props),
    }),
    entityRef: path => ({ __entity: String(path) }),
    range: (value, min, max) => ({ __range: [value, min, max] }),
    tryFind,
    find: path => {
      const e = tryFind(path);
      if (e === undefined) throw new Error("there is no entity at " + path);
      return e;
    },
    aether: Object.freeze({ call: (command, args) => native.call(String(command), args ?? {}) }),
    game: Object.freeze({
      load_level: (path, carried) => { native.call("game.load_level", carried === undefined ? { path: String(path) } : { path: String(path), carried }) },
      get carried() { return native.call("game.carried", {}).carried },
      call: (name, args) => native.call("game.call", args === undefined ? { name: String(name) } : { name: String(name), args }).value,
      read: () => native.call("game.read", {}).value,
    }),
    net: Object.freeze({
      host: options => { native.call("net.host", { ...options }) },
      join: (address, options) => { native.call("net.join", { ...options, address: String(address) }) },
      leave: () => { native.call("net.leave", {}) },
      send: (data, to) => {
        const what = typeof data === "string" ? { data } : { bytes: native.base64(data) };
        if (to !== undefined) what.to = to;
        return native.call("net.send", what).sent;
      },
      peers: () => native.call("net.peers", {}),
      code: () => native.call("net.code", {}).code,
      addresses: () => native.call("net.addresses", {}).addresses,
      drop: (player, reason) => native.call("net.drop", reason === undefined ? { player } : { player, reason }).dropped,
      newCode: () => { native.call("net.new_code", {}) },
    }),
    // Scripts by others than the game's makers, for the game to run.
    authors: Object.freeze({
      load: (author, entity, source, name) => { native.call("author.load", { author: String(author), entity, source: String(source), ...(name === undefined ? {} : { name: String(name) }) }) },
      file: (author, name, source) => { native.call("author.file", { author: String(author), name: String(name), source: String(source) }) },
      unload: (author, entity) => { native.call("author.unload", entity === undefined ? { author: String(author) } : { author: String(author), entity }) },
      send: (author, entity, name, data) => { native.call("author.send", { author: String(author), entity, name: String(name), data: data ?? null }) },
      area: (author, area) => { native.call("author.area", { author: String(author), area: area ?? null }) },
      status: author => native.call("author.status", { author: String(author) }).authors[0],
    }),
    scene: Object.freeze({ send: (name, data) => { native.send(0, name, data ?? null) } }),
    console: Object.freeze({
      log: (...v) => native.log(2, v.map(show).join(" ")),
      warn: (...v) => native.log(3, v.map(show).join(" ")),
      error: (...v) => native.log(4, v.map(show).join(" ")),
    }),
  });

  // A script by others: its own entity, a message to the game, and nothing else.
  if (others) {
    for (const k of ["animator", "animation", "play", "send"]) delete Entity.prototype[k];
    for (const k of ["aether", "authors", "net", "scene"]) delete globalThis[k];
    const { image, ...rest } = globalThis.ui;
    globalThis.ui = Object.freeze(rest);
    globalThis.game = Object.freeze({ send: (name, data) => native.send(0, name, data ?? null) });
  }
  Object.freeze(Entity.prototype); Object.freeze(Entity);
  for (const v of Object.values(views)) { Object.freeze(v.prototype); Object.freeze(v) }
  // Frozen, a property of a prototype could not be set on an object below it either (this.name = "MyError").
  const soft = [];
  for (const p of [Object, Error, EvalError, RangeError, ReferenceError, SyntaxError, TypeError, URIError, AggregateError, Array, Map, Set, Date, Function, Promise].map(c => c.prototype))
    for (const k of ["name", "message", "toString", "toLocaleString", "valueOf", "toJSON", "constructor"]) {
      const d = Reflect.getOwnPropertyDescriptor(p, k);
      if (!d || !("value" in d) || !d.configurable) continue;
      soft.push(d.value);
      Object.defineProperty(p, k, { get() { return d.value }, set(value) {
        if (this === p) throw new TypeError("'" + k + "' is read-only");
        Object.defineProperty(this, k, { value, writable: true, enumerable: true, configurable: true });
      } });
    }
  // The entities of one file share these: nothing in them can be changed.
  const seen = new Set();
  const lock = o => {
    if (o === null || (typeof o !== "object" && typeof o !== "function") || seen.has(o)) return;
    seen.add(o);
    for (const k of Reflect.ownKeys(o)) {
      const d = Reflect.getOwnPropertyDescriptor(o, k);
      if ("value" in d) lock(d.value);
      else { lock(d.get); lock(d.set) }
    }
    lock(Object.getPrototypeOf(o));
    Object.freeze(o);
  };
  for (const make of [function* () {}, async function () {}, async function* () {}]) lock(Object.getPrototypeOf(make));
  for (const it of [[], new Map(), new Set(), ""]) lock(Object.getPrototypeOf(it[Symbol.iterator]()));
  lock(Object.getPrototypeOf(/a/g[Symbol.matchAll]("")));
  const action = name => {
    const a = native.action(String(name));
    if (a === undefined) throw new Error("there is no action " + name + " (see input.json)");
    return a;
  };
  const pair = name => { const a = action(name); return [a[0], a[1]] };
  const bit = b => {
    const i = ["left", "right", "middle"].indexOf(b);
    if (i < 0) throw new Error("there is no pointer button " + b + ": left, right or middle");
    return 1 << i;
  };
  const pointer = () => {
    const p = native.pointer();
    if (p === undefined) return null;
    const [x, y, aspect, wheel, height, held, before, over_ui] = p;
    return Object.freeze({
      x, y, aspect, wheel, height, over_ui,
      held: (b = "left") => (held & bit(b)) !== 0,
      pressed: (b = "left") => (held & ~before & bit(b)) !== 0,
      released: (b = "left") => (~held & before & bit(b)) !== 0,
      ray: p.length > 8 ? Object.freeze({ origin: Object.freeze(p.slice(8, 11)), direction: Object.freeze(p.slice(11, 14)) }) : null,
    });
  };
  const input = Object.freeze({
    get pointer() { return pointer() },
    get move() { return pair("move") },
    get look() { return pair("look") },
    axis: pair,
    held: name => action(name)[2],
    pressed: name => { const a = action(name); return a[2] && !a[3] },
    released: name => { const a = action(name); return !a[2] && a[3] },
  });

  const plain = v => v !== null && typeof v === "object" && Object.getPrototypeOf(v) === Object.prototype;
  const copy = v => Array.isArray(v) ? v.map(copy)
    : plain(v) ? Object.fromEntries(Object.entries(v).map(([k, x]) => [k, copy(x)]))
    : v instanceof Map ? new Map([...v].map(([k, x]) => [copy(k), copy(x)]))
    : v instanceof Set ? new Set([...v].map(copy))
    : v instanceof RealDate ? new SimDate(+v) : ArrayBuffer.isView(v) && v.slice ? v.slice() : v;
  // What was there stays, unless the new script declares the same name with another kind of value.
  const keep = (fresh, old) => {
    if (plain(fresh) && plain(old)) {
      // Own properties only, and defined rather than assigned: a key may be called constructor or __proto__.
      for (const [k, v] of Object.entries(old)) define(fresh, k, Object.hasOwn(fresh, k) ? keep(fresh[k], v) : v);
      return fresh;
    }
    return fresh === null || fresh === undefined || old === null || kind(fresh) === kind(old) ? old : fresh;
  };
  const kind = v => typeof v === "object" ? Object.prototype.toString.call(v) : typeof v;
  // A saved game's state: a graph of nodes, so that what was one object is one again.
  const typed = { Int8Array, Uint8Array, Uint8ClampedArray, Int16Array, Uint16Array, Int32Array, Uint32Array, Float32Array, Float64Array, BigInt64Array, BigUint64Array };
  const protoOf = Object.getPrototypeOf, define = (o, k, value) => Object.defineProperty(o, k, { value, writable: true, enumerable: true, configurable: true });
  // What is read here is read by the language's own functions, not by what an object says of itself: an author's script would
  // otherwise have a turn whenever somebody saves.
  const call = Reflect.apply, getter = (proto, k) => Object.getOwnPropertyDescriptor(proto, k).get, view = protoOf(Int8Array.prototype);
  const time_of = RealDate.prototype.getTime, each_of_set = Set.prototype.forEach, each_of_map = Map.prototype.forEach;
  const length_of = getter(view, "length"), buffer_of = getter(view, "buffer"), offset_of = getter(view, "byteOffset"), bytes_of = getter(view, "byteLength");
  const values_of = view.values, floats = new Set(["Float32Array", "Float64Array"]);
  const kind_of = getter(view, Symbol.toStringTag), whole_of = getter(ArrayBuffer.prototype, "byteLength"), size_of_set = getter(Set.prototype, "size"), size_of_map = getter(Map.prototype, "size");
  // `room`: how long the text may become, about; the host looks at the text itself.
  const pack = (state, room = Infinity) => {
    const nodes = [], known = new Map(), buffers = new Set();
    const take = n => { if ((room -= n) < 0) throw new Error("this.state: more than the 256 KB that all scripts of an author can keep together") };
    // Before anything makes a list as long as the script likes: each of so many takes at least this much of the text.
    const fits = (n, each) => { if (n * each > room) take(n * each) };
    const bad = (at, what) => { throw new Error((at.length > 160 ? at.slice(0, 80) + "..." + at.slice(-70) : at) + ": " + what + " cannot be saved") };
    // About as long as a number's text, and more where that takes long to make: 2 us each, very small and very large.
    const long = v => {
      if ((v | 0) === v) return v > -10 && v < 100 ? 2 : v > -1e4 && v < 1e5 ? 6 : 12;
      const size = Math.abs(v);
      return size < 1e6 && Math.round(v * 1e3) / 1e3 === v ? 8 : size > 1e-6 && size < 1e21 ? 22 : 60;
    };
    const number = v => {
      const minus = v === 0 && 1 / v < 0;
      if (others) take(minus ? 11 : long(v));
      return minus ? ["n", "-0"] : Number.isFinite(v) ? v : ["n", String(v)];
    };
    const own = (v, at, depth, skip) => {
      const out = [];
      if (others && !native.parts(v)) take(Infinity);
      for (const k of Reflect.ownKeys(v)) {
        if (k === skip) continue;
        const d = Reflect.getOwnPropertyDescriptor(v, k);
        if (typeof k === "symbol" || !("value" in d) || !d.enumerable) bad(at + "." + String(k), "a symbol, getter or hidden property");
        take(k.length + 5);
        out.push([k, value(d.value, at, k, depth + 1)]);
      }
      return out;
    };
    const value = (v, up, key, depth) => {
      if (typeof v === "number") return number(v);
      take(typeof v === "string" ? v.length + 3 : 2);
      if (v === null || typeof v === "boolean" || typeof v === "string") return v;
      if (v === undefined) return ["u"];
      if (typeof v === "bigint") {
        // A long one in tens takes half a millisecond, with the square of its length. In sixteens it is copied.
        const size = v < 0n ? -v : v, text = others && size >> 256n ? (v < 0n ? "-" : "") + "0x" + size.toString(16) : String(v);
        take(text.length);
        return ["b", text];
      }
      const at = key === undefined ? up : up + "." + String(key);
      if (typeof v !== "object") bad(at, "a " + typeof v);
      if (others && native.proxy(v)) bad(at, "a Proxy");
      const proto = protoOf(v);
      if (proto === Entity.prototype || (!others && v instanceof Entity)) return ["e", v.__n];
      let index = known.get(v);
      if (index !== undefined) return ["o", index];
      if (depth > 100) bad(at, "something nested this deeply");
      take(others ? 30 : 0);
      known.set(v, index = nodes.length);
      const node = [];
      nodes.push(node);
      if (proto === Object.prototype || proto === null) node.push("O", proto === null, own(v, at, depth));
      else if (proto === Array.prototype && (!others || Array.isArray(v))) node.push("A", v.length, own(v, at, depth, "length"));
      else if (proto === Set.prototype) {
        const all = [];
        fits(call(size_of_set, v, []), 2);
        call(each_of_set, v, [x => { take(1); all.push(x) }]);
        node.push("S", all.map((x, i) => value(x, at, i, depth + 1)));
      } else if (proto === Map.prototype) {
        const all = [];
        fits(call(size_of_map, v, []), 5);
        call(each_of_map, v, [(x, k) => { take(3); all.push([k, x]) }]);
        node.push("M", all.map(([k, x], i) => [value(k, at, i, depth + 1), value(x, at, i, depth + 1)]));
      } else if (proto === RealDate.prototype) node.push("D", number(call(time_of, v, [])));
      else {
        const name = Object.keys(typed).find(n => typed[n].prototype === proto);
        if (name === undefined || call(kind_of, v, []) !== name) bad(at, "an object of a class of its own" + (others ? "" : " (" + Object.prototype.toString.call(v).slice(8, -1) + ")"));
        const buffer = call(buffer_of, v, []), whole = others ? call(whole_of, buffer, []) : buffer.byteLength;
        if (buffers.has(buffer) || call(offset_of, v, []) !== 0 || call(bytes_of, v, []) !== whole) bad(at, "a view on a shared or larger buffer");
        buffers.add(buffer);
        const n = call(length_of, v, []);
        fits(n, 2);
        const all = [...call(values_of, v, [])];
        if (floats.has(name)) for (let i = 0; i < n; i++) all[i] = number(all[i]);
        else if (n > 0 && typeof all[0] === "bigint") for (let i = 0; i < n; i++) all[i] = value(all[i], at, i, depth + 1);
        else take(2 * n);
        node.push("T", name, all);
      }
      node.push(Object.isFrozen(v));
      return ["o", index];
    };
    const root = value(state, "this.state", undefined, 0);
    return JSON.stringify([root, nodes]);
  };
  const index = x => Number.isSafeInteger(x) && x >= 0;
  const unpack = text => {
    const [root, nodes] = JSON.parse(text);
    const made = nodes.map(([kind, a]) => kind === "O" ? (a ? Object.create(null) : {}) : kind === "A" ? new Array(a) : kind === "S" ? new Set()
      : kind === "M" ? new Map() : kind === "D" ? null : kind === "T" ? null : (() => { throw new Error("not a saved state") })());
    const value = v => {
      if (v === null || typeof v !== "object") return v;
      const [tag, x] = v;
      if (tag === "o") { if (!index(x) || x >= made.length || !made[x]) throw new Error("not a saved state"); return made[x] }
      if (tag === "n") return Number(x);
      if (tag === "u") return undefined;
      if (tag === "b") return typeof x === "string" && x.startsWith("-0x") ? -BigInt(x.slice(1)) : BigInt(x);
      if (tag === "e" && index(x)) return entity(x);
      throw new Error("not a saved state");
    };
    // Those made from numbers first: others refer to them.
    nodes.forEach((node, i) => {
      if (node[0] === "D") made[i] = new SimDate(value(node[1]));
      if (node[0] === "T") { if (!Object.hasOwn(typed, node[1])) throw new Error("not a saved state"); made[i] = typed[node[1]].from(node[2], value) }
    });
    nodes.forEach((node, i) => {
      const o = made[i];
      if (node[0] === "O" || node[0] === "A") for (const [k, x] of node[2]) define(o, k, value(x));
      else if (node[0] === "S") for (const x of node[1]) o.add(value(x));
      else if (node[0] === "M") for (const [k, x] of node[1]) o.set(value(k), value(x));
      if (node[node.length - 1] === true && node[0] !== "T") Object.freeze(o);
    });
    return value(root);
  };
  soft.forEach(lock);
  lock(globalThis);
  return {
    entity,
    seed(value) { if (value !== undefined) seed = value | 0; return seed },
    save(self, room) {
      if (others && !native.parts(self)) throw new Error("this: only this.state is saved");
      for (const k of Reflect.ownKeys(self))
        if (k !== "entity" && k !== "input" && k !== "params" && k !== "state") throw new Error("this." + String(k) + ": only this.state is saved");
      if (!others) return pack(self.state);
      const own = Reflect.getOwnPropertyDescriptor(self, "state");
      if (own && !("value" in own)) throw new Error("this.state: a getter cannot be saved");
      return pack(own && own.value, room);
    },
    load(self, text, same) {
      const state = unpack(text);
      self.state = same ? state : keep(self.state, state);
    },
    // The declared parameters in the terms of param_problem().
    declared(definition) {
      const out = {};
      for (const [k, v] of Object.entries(definition.params ?? {})) {
        if (v && typeof v === "object" && "__entity" in v) out[k] = { entity: v.__entity };
        else if (v && typeof v === "object" && "__range" in v) out[k] = { range: v.__range };
        else if (typeof v === "number" || typeof v === "boolean" || typeof v === "string" ||
                 (Array.isArray(v) && v.length === 3 && v.every(x => typeof x === "number"))) out[k] = v;
        else throw new Error("params." + k + " must be a number, range(), boolean, string, [x, y, z] or entityRef()");
      }
      return out;
    },
    instance(definition, n, declared, given, before) {
      const self = Object.create(definition);
      const params = {};
      for (const [k, d] of Object.entries(declared)) {
        const ref = d && d.entity !== undefined;
        const value = k in given ? given[k] : ref ? d.entity : d && d.range ? d.range[0] : d;
        if (ref) Object.defineProperty(params, k, { enumerable: true, get() {
          const e = tryFind(value);
          if (e === undefined) throw new Error("params." + k + ": there is no entity at " + value);
          return e;
        } });
        else params[k] = copy(value);
      }
      const state = keep(copy(definition.state ?? {}), before ?? {});
      Object.defineProperties(self, {
        entity: { value: entity(n), enumerable: true },
        input: { value: others ? undefined : input },
        params: { value: Object.freeze(params), enumerable: true },
      });
      self.state = state;
      return self;
    },
  };
})
)js";

constexpr std::string_view kBase64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
std::string to_base64(std::string_view bytes) {
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::size_t n = std::min<std::size_t>(3, bytes.size() - i);
        std::uint32_t v = 0;
        for (std::size_t k = 0; k < 3; ++k) v = v << 8 | (k < n ? static_cast<unsigned char>(bytes[i + k]) : 0u);
        for (std::size_t k = 0; k < 4; ++k) out += k <= n ? kBase64[(v >> (18 - 6 * k)) & 63] : '=';
    }
    return out;
}
// Of text that the engine wrote, or has checked.
std::string from_base64(std::string_view text) {
    std::string out;
    out.reserve(text.size() / 4 * 3);
    std::uint32_t v = 0;
    int bits = 0;
    for (const char ch : text) {
        const std::size_t at = kBase64.find(ch);
        if (at == std::string_view::npos) break;
        v = v << 6 | static_cast<std::uint32_t>(at);
        if ((bits += 6) >= 8) out += static_cast<char>(v >> (bits -= 8));
    }
    return out;
}

struct Value {  // owns one JSValue
    JSContext* context = nullptr;
    JSValue value = JS_UNDEFINED;
    Value() = default;
    Value(JSContext* c, JSValue v) : context(c), value(v) {}
    Value(Value&& other) noexcept : context(other.context), value(std::exchange(other.value, JS_UNDEFINED)) {}
    Value& operator=(Value&& other) noexcept {
        std::swap(context, other.context);
        std::swap(value, other.value);
        return *this;
    }
    ~Value() {
        if (context) JS_FreeValue(context, value);
    }
    operator JSValueConst() const { return value; }  // NOLINT: it stands for the value
    bool failed() const { return JS_IsException(value); }
    JSValue release() { return std::exchange(value, JS_UNDEFINED); }
};

std::string text_of(JSContext* c, JSValueConst v) {
    std::size_t length = 0;
    const char* text = JS_ToCStringLen(c, &length, v);
    if (!text) {
        JS_FreeValue(c, JS_GetException(c));
        return {};
    }
    std::string out(text, length);
    JS_FreeCString(c, text);
    return out;
}

JSValue new_string(JSContext* c, std::string_view s) { return JS_NewStringLen(c, s.data(), s.size()); }

JSValue numbers(JSContext* c, std::initializer_list<float> values) {
    JSValue out = JS_NewArray(c);
    std::uint32_t i = 0;
    for (const float f : values) JS_SetPropertyUint32(c, out, i++, JS_NewFloat64(c, static_cast<double>(f)));
    return out;
}

JSValue to_js(JSContext* c, const Json& json) {
    if (const auto b = json.as_bool()) return JS_NewBool(c, *b);
    if (const auto n = json.as_number()) return JS_NewFloat64(c, *n);
    if (const std::string* s = json.as_string()) return new_string(c, *s);
    if (const Json::Array* a = json.as_array()) {
        JSValue out = JS_NewArray(c);
        for (std::size_t i = 0; i < a->size(); ++i) JS_SetPropertyUint32(c, out, static_cast<std::uint32_t>(i), to_js(c, (*a)[i]));
        return out;
    }
    if (const Json::Object* o = json.as_object()) {
        JSValue out = JS_NewObject(c);
        for (const auto& [key, value] : *o) JS_SetPropertyStr(c, out, key.c_str(), to_js(c, value));
        return out;
    }
    return JS_NULL;
}

// How deep a value may be that leaves a script. Counted from below zero, a caller has more levels.
constexpr int kDeepest = 24;

constexpr std::size_t kMostNumbers = std::size_t{4} << 20;  // of one typed array
constexpr std::size_t kMostInCall = 6'000'000;                  // of all of one call, seen to before any is copied

// The elements of a typed array of whole or floating numbers.
Result<std::vector<double>> numbers_of(JSContext* c, JSValueConst v, int type, std::size_t room) {
    std::size_t offset = 0, bytes = 0, each = 0, size = 0;
    Value buffer(c, JS_GetTypedArrayBuffer(c, v, &offset, &bytes, &each));
    const std::uint8_t* data = buffer.failed() ? nullptr : JS_GetArrayBuffer(c, &size, buffer);
    if (buffer.failed() || (!data && bytes != 0) || offset + bytes > size) {
        JS_FreeValue(c, JS_GetException(c));
        return fail(ErrorCode::invalid_value, "a typed array cannot be read");
    }
    const std::size_t count = each != 0 ? bytes / each : 0;
    if (count > kMostNumbers) return fail(ErrorCode::limit_exceeded, "the typed array is too large to pass to a command");
    if (count > room) return fail(ErrorCode::limit_exceeded, std::format("the typed arrays of one call hold at most {} numbers together", kMostInCall));
    std::vector<double> out(count);
    const auto take = [&]<class T>(T) {
        for (std::size_t i = 0; i < count; ++i) {
            T one;
            std::memcpy(&one, data + offset + i * sizeof(T), sizeof(T));
            out[i] = static_cast<double>(one);
        }
    };
    switch (type) {
        case JS_TYPED_ARRAY_UINT8C:
        case JS_TYPED_ARRAY_UINT8: take(std::uint8_t{}); break;
        case JS_TYPED_ARRAY_INT8: take(std::int8_t{}); break;
        case JS_TYPED_ARRAY_INT16: take(std::int16_t{}); break;
        case JS_TYPED_ARRAY_UINT16: take(std::uint16_t{}); break;
        case JS_TYPED_ARRAY_INT32: take(std::int32_t{}); break;
        case JS_TYPED_ARRAY_UINT32: take(std::uint32_t{}); break;
        case JS_TYPED_ARRAY_FLOAT32: take(float{}); break;
        case JS_TYPED_ARRAY_FLOAT64: take(double{}); break;
        default: return fail(ErrorCode::invalid_value, "a typed array of this kind cannot be passed to a command");
    }
    return out;
}

// What JSON can say of a value. `budget` bounds the whole of it. With `numbers`, the typed arrays that are properties of
// the value itself go there, and an empty array stands for each. With `text`, so many bytes of texts and names at most: one
// long text in a hundred places is small in the script's heap and large here.
Result<Json> to_json_value(JSContext* c, JSValueConst v, int depth, std::size_t& budget, std::vector<Numbers>* numbers = nullptr, std::size_t* text = nullptr) {
    if (depth > kDeepest || budget == 0) return fail(ErrorCode::limit_exceeded, "the value is too deep or too large to pass to a command");
    --budget;
    if (JS_IsNull(v) || JS_IsUndefined(v)) return Json();
    if (JS_IsBool(v)) return Json(JS_ToBool(c, v) != 0);
    if (JS_IsNumber(v)) {
        double d = 0;
        JS_ToFloat64(c, &d, v);
        if (!std::isfinite(d)) return fail(ErrorCode::invalid_value, "a number is NaN or infinite");
        // Whole numbers go as such: counts and ticks are integers to commands.
        if (d == std::floor(d) && std::abs(d) < 9e15) return Json(static_cast<std::int64_t>(d));
        return Json(d);
    }
    if (JS_IsString(v)) {
        if (!text) return Json(text_of(c, v));
        std::size_t length = 0;
        const char* const bytes = JS_ToCStringLen(c, &length, v);
        if (!bytes || length > *text) {
            if (bytes) JS_FreeCString(c, bytes);
            else JS_FreeValue(c, JS_GetException(c));
            return fail(ErrorCode::limit_exceeded, "there is too much text in it");
        }
        *text -= length;
        std::string out(bytes, length);
        JS_FreeCString(c, bytes);
        return Json(std::move(out));
    }
    if (JS_IsFunction(c, v) || !JS_IsObject(v)) return fail(ErrorCode::invalid_value, "only plain values can be passed to a command");
    // An entity stands for its ID.
    if (Value n(c, JS_GetPropertyStr(c, v, "__n")); JS_IsNumber(n)) {
        double d = 0;
        JS_ToFloat64(c, &d, n);
        return Json(to_string(EntityId{static_cast<std::uint64_t>(d)}));
    }
    if (JS_IsArray(v)) {
        std::int64_t length = 0;
        JS_GetLength(c, v, &length);
        if (static_cast<std::size_t>(length) > budget) return fail(ErrorCode::limit_exceeded, "the value is too large to pass to a command");
        Json out = Json::make_array();
        for (std::int64_t i = 0; i < length; ++i) {
            Value item(c, JS_GetPropertyUint32(c, v, static_cast<std::uint32_t>(i)));
            if (item.failed()) return fail(ErrorCode::invalid_value, "an element cannot be read");
            auto made = to_json_value(c, item, depth + 1, budget, nullptr, text);
            if (!made) return made;
            out.push(std::move(*made));
        }
        return out;
    }
    JSPropertyEnum* names = nullptr;
    std::uint32_t count = 0;
    if (JS_GetOwnPropertyNames(c, &names, &count, v, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) return fail(ErrorCode::invalid_value, "an object cannot be read");
    Json::Object out;
    Errors errors;
    std::size_t room = kMostInCall;
    for (std::uint32_t i = 0; i < count && errors.empty(); ++i) {
        Value item(c, JS_GetProperty(c, v, names[i].atom));
        if (JS_IsUndefined(item)) continue;
        const char* key = JS_AtomToCString(c, names[i].atom);
        const int typed = numbers ? JS_GetTypedArrayType(item) : -1;
        Result<Json> made = Json::make_array();
        const std::size_t name = text && key ? std::strlen(key) : 0;
        if (name > 0 && name > *text) made = fail(ErrorCode::limit_exceeded, "there is too much text in it");
        else if (text) *text -= name, made = to_json_value(c, item, depth + 1, budget, nullptr, text);
        else if (typed < 0) made = to_json_value(c, item, depth + 1, budget);
        else if (auto read = numbers_of(c, item, typed, room)) room -= read->size(), numbers->push_back({key ? key : "", std::move(*read)});
        else made = fail(std::move(read.error()));
        if (made) out.emplace_back(key ? key : "", std::move(*made));
        else errors = std::move(made.error());
        if (key) JS_FreeCString(c, key);
    }
    JS_FreePropertyEnum(c, names, count);
    if (!errors.empty()) return fail(std::move(errors));
    return Json(std::move(out));
}
Result<Json> to_json_value(JSContext* c, JSValueConst v) {
    std::size_t budget = 1'000'000;
    return to_json_value(c, v, 0, budget);
}

JSValue to_js(JSContext* c, const FieldValue& value) {
    if (const bool* b = std::get_if<bool>(&value)) return JS_NewBool(c, *b);
    if (const float* f = std::get_if<float>(&value)) return JS_NewFloat64(c, static_cast<double>(*f));
    if (const auto* s = std::get_if<std::string>(&value)) return new_string(c, *s);
    if (const Vec3* v = std::get_if<Vec3>(&value)) return numbers(c, {v->x, v->y, v->z});
    if (const Quat* q = std::get_if<Quat>(&value)) return numbers(c, {q->x, q->y, q->z, q->w});
    return to_js(c, std::get<Json>(value));
}

template <std::size_t N>
bool read_numbers(JSContext* c, JSValueConst v, std::array<float, N>& out) {
    if (!JS_IsArray(v)) return false;
    std::int64_t length = 0;
    JS_GetLength(c, v, &length);
    if (length != static_cast<std::int64_t>(N)) return false;
    for (std::size_t i = 0; i < N; ++i) {
        Value item(c, JS_GetPropertyUint32(c, v, static_cast<std::uint32_t>(i)));
        double d = 0;
        if (!JS_IsNumber(item) || JS_ToFloat64(c, &d, item) != 0 || !std::isfinite(d)) return false;
        out[i] = static_cast<float>(d);
    }
    return true;
}

// The value for a field, or why the given one is none.
Result<FieldValue> field_value(JSContext* c, const scene::FieldSchema& field, JSValueConst v) {
    const auto wrong = [&](std::string_view wanted) { return fail(ErrorCode::invalid_value, std::format("{} takes {}", field.name, wanted)); };
    switch (field.type) {
        case FieldType::boolean:
            if (!JS_IsBool(v)) return wrong("true or false");
            return FieldValue(JS_ToBool(c, v) != 0);
        case FieldType::number: {
            double d = 0;
            if (!JS_IsNumber(v) || JS_ToFloat64(c, &d, v) != 0 || !std::isfinite(d)) return wrong("a number");
            return FieldValue(static_cast<float>(d));
        }
        case FieldType::string:
        case FieldType::asset:
            if (!JS_IsString(v)) return wrong("a string");
            return FieldValue(text_of(c, v));
        case FieldType::enumeration: {
            std::string s = JS_IsString(v) ? text_of(c, v) : std::string();
            if (std::ranges::find(field.enum_values, std::string_view(s)) == field.enum_values.end()) return wrong("one of the values of its schema");
            return FieldValue(std::move(s));
        }
        case FieldType::vec3:
        case FieldType::color: {
            std::array<float, 3> a{};
            if (!read_numbers(c, v, a)) return wrong("[x, y, z]");
            return FieldValue(Vec3{a[0], a[1], a[2]});
        }
        case FieldType::rotation: {
            std::array<float, 4> a{};
            const bool read = read_numbers(c, v, a);
            const float length = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2] + a[3] * a[3]);
            if (!read || !(length > 1e-6f)) return wrong("a quaternion [x, y, z, w]");
            return FieldValue(Quat{a[0] / length, a[1] / length, a[2] / length, a[3] / length});
        }
        case FieldType::json:
        case FieldType::list: {
            if (field.type == FieldType::list && !JS_IsArray(v)) return wrong("a list");
            auto json = to_json_value(c, v);
            if (!json) return fail(std::move(json.error()));
            return FieldValue(std::move(*json));
        }
    }
    return wrong("something else");
}

struct Instance {
    std::string file;
    Json params;
    Value self;  // empty until made
    bool started = false, watches = false, draws = false, always = false;
    std::set<std::uint64_t> inside;  // who it has been told came and not yet left
    std::string stopped;
    // Of the calls that failed at a network table, by name, until one goes well again.
    struct Failing {
        int threw = 0, slow = 0;  // in a row
        double until = 0;         // rests up to then
        std::string why;
    };
    std::map<std::string_view, Failing> failing;
};

// One script file, with globals and promises of its own, and a heap unless the scripts are by others: they share one.
struct Unit {
    std::shared_ptr<JSRuntime> heap;
    JSRuntime* runtime = nullptr;  // of `heap`
    JSContext* context = nullptr;
    Value prelude, api, definition;  // definition: empty until a version has loaded
    std::size_t memory = 0;          // what the heap may take
    Json declared;
    std::uint32_t seed = 0;
    std::uint64_t code = 0;  // of the modules that run, for saved games

    Unit() = default;
    Unit(const Unit&) = delete;
    Unit& operator=(const Unit&) = delete;
    ~Unit() {
        definition = {};
        api = {};
        prelude = {};
        if (context) JS_FreeContext(context);
    }
};

}  // namespace

std::string param_problem(const Json& declared, const Json& given) {
    if (declared.as_bool()) return given.as_bool() ? "" : "expected true or false";
    if (declared.as_number()) return given.as_number() ? "" : "expected a number";
    if (declared.as_string()) return given.as_string() ? "" : "expected a string";
    if (declared.as_array()) {
        const Json::Array* a = given.as_array();
        return a && a->size() == 3 && std::ranges::all_of(*a, [](const Json& x) { return x.as_number().has_value(); }) ? "" : "expected [x, y, z]";
    }
    if (declared.find("entity")) return given.as_string() ? "" : "expected the path or ID of an entity";
    if (const Json* range = declared.find("range"); range && range->as_array() && range->as_array()->size() == 3) {
        const double least = (*range->as_array())[1].as_number().value_or(0), most = (*range->as_array())[2].as_number().value_or(0);
        const auto n = given.as_number();
        return n && *n >= least && *n <= most ? "" : std::format("expected a number from {} to {}", least, most);
    }
    return "this parameter cannot be set";
}

struct Runtime::Impl {
    Impl(Host& h, Limits l) : host(h), limits(l) {}

    Host& host;
    Limits limits;
    std::shared_ptr<JSRuntime> shared;                   // the heap of scripts by others, once there is one
    std::map<std::string, std::unique_ptr<Unit>> units;  // by file
    std::map<EntityId, Instance> instances;              // after the units: freed before them
    std::vector<Problem> problems;
    std::map<std::string, std::string> sources;  // module name in the context to code, while loading
    std::set<std::string> known;                 // every module path that was ever loaded
    std::uint64_t generation = 0;
    // The backstop is of the processor time of this thread, so that a computer that stalls does not switch a script off.
    // Asking for that time costs far more than for the clock, so it is asked only once a call has lasted kLookEvery, and
    // the call is then held to the limit from there: at most that much later.
    static constexpr auto kLookEvery = std::chrono::milliseconds(20);
    Clock::time_point look_at = Clock::time_point::max();  // when it is next asked; max: nothing is held to it
    std::optional<std::chrono::nanoseconds> used_from;
    Clock::time_point budget_from{};
    Clock::time_point look_next{};  // of_others: the same over all calls since set_budget(), or many short ones were never asked
    // In loop turns and calls of the script, of which a step of Limits is 100.
    static constexpr std::uint64_t kStep = 100;
    std::uint64_t work = 0, work_limit = ~std::uint64_t{0}, tick_used = 0;
    enum class Over { none, steps, clock, memory, stack } over = Over::none;
    bool told_late = false, full = false;
    Ended ended = Ended::no;  // a call of this tick
    bool skips = false;      // whatever fails now is skipped and does not count
    std::vector<Sent> sent;  // by others, for the game
    double sim_ms = 0;
    Unit* current = nullptr;                             // whose code is running
    EntityId acting{};                                   // and for which entity; none while a file loads
    bool drawing = false;                                // in ui(): the game is closed to it
    bool frozen = false;                                 // the game is paused
    struct Message {
        EntityId to{}, from{};  // to 0: every script
        std::string name;
        Json data;
        std::uint32_t cause = 0;  // the player for whose message it was sent
    };
    std::vector<Message> mail;  // sent and not yet delivered; empty between ticks
    std::size_t posted = 0, posted_for = 0;  // in this tick: the game's own, and what was sent while a player's message was handled
    static constexpr std::size_t kKept = std::size_t{256} << 10;  // of all states of scripts by others together, in a saved game
    static constexpr std::size_t kParts = kKept / 8;  // and what they are made of: ["0",1] and a comma is the shortest that there is
    std::size_t parts = 0;                            // that this save has listed, also of what could not be kept in the end
    static constexpr std::size_t kSent = 50, kMessages = 1000, kMessageName = 64, kMessageData = 4096;
    static constexpr int kRounds = 8;
    std::vector<std::pair<void*, Value>> refused;        // rejected promises nobody has taken
    int lines = 0;                                       // logged in this tick
    bool table = false;                                  // a network table is open
    double table_ms = 0;
    std::uint32_t cause = 0;                             // the player whose message is being handled
    std::map<std::uint32_t, std::uint64_t> player_work;  // in the units of `work`
    std::map<std::uint32_t, std::chrono::nanoseconds> player_time;  // of the processor, for what the steps do not count
    static constexpr std::size_t kProblemText = 300;                // at a table, of what a script throws
    static constexpr int kSlowInRow = 3, kThrowsInRow = 60;
    static constexpr double kRestMs = 1000;
    enum class Ran { done, skipped, off };

    struct States {
        explicit States(Impl& s) : impl(s) { impl.reads_states = true; }
        ~States() { impl.reads_states = false; }
        States(const States&) = delete;
        States& operator=(const States&) = delete;
        Impl& impl;
    };

    static Impl& of(JSContext* c) { return *static_cast<Impl*>(JS_GetContextOpaque(c)); }

    // Without a context: a built-in has returned, and only the clock is looked at.
    static int interrupt(JSContext* c, void* opaque) { return static_cast<Impl*>(opaque)->look(c != nullptr); }
    int look(bool counted) {
        if (counted) work += kStep;
        return spent() ? 1 : 0;
    }
    bool spent() {
        if (over == Over::none) over = work > work_limit ? Over::steps : late() ? Over::clock : Over::none;
        return over != Over::none;
    }

    // Scripts by others are not to see an allocation fail: that is where a parser written in C errs. So the engine goes over
    // their limit for as long as one step of theirs may take, and says so. What is refused is a single thing too long.
    static constexpr JSMemoryMargin kMargin{.last = std::size_t{32} << 20, .longest = 2u << 20, .source = 64u << 10, .pattern = 8u << 10};
    // Between two calls: garbage goes before anything counts.
    Over beyond() {
        JSRuntime* const heap = shared.get();  // of scripts by others only
        if (!heap) return Over::none;
        const bool fits = JS_FitMemory(heap), stack = JS_TakeStackEnded(heap), memory = JS_TakeMemoryEnded(heap);
        return stack ? Over::stack : memory || !fits ? Over::memory : Over::none;
    }
    // The host comes in. However deep it is itself, by steps or as a window plays, a script finds the same stack in a run and in its replay.
    bool reads_states = false;  // or writes them: what nothing but the depth of a state may end
    void enter() { JS_EnterStack(current->runtime, reads_states ? kMostStack : stack_of(limits.stack)); }

    std::chrono::milliseconds look_every() const { return limits.of_others ? std::chrono::milliseconds(2) : kLookEvery; }
    bool late() {
        const Clock::time_point now = Clock::now();
        if (now < look_at) return false;
        look_at = look_next = now + look_every();
        const std::chrono::nanoseconds used = platform::thread_processor_time();
        if (!used_from) used_from = used;
        const std::chrono::duration<double, std::milli> ours = used - *used_from, passed = now - budget_from;
        // Windows counts it in steps of about 16 ms, which matters where the limit is as short as for scripts of others.
        return (limits.of_others ? std::min(ours, passed) : ours).count() >= limits.backstop_ms;
    }

    void arm(std::uint64_t allowed) {
        enter();
        if (over == Over::clock) ended = Ended::by_clock;  // wherever that was
        over = Over::none;
        work_limit = work + allowed * kStep;
        if (limits.of_others) return void(look_at = look_next);  // one limit for all calls together
        look_at = Clock::now() + look_every();
        used_from.reset();
    }

    // ---- modules

    static char* normalize(JSContext* c, const char* base, const char* name, void* opaque) {
        Impl& s = *static_cast<Impl*>(opaque);
        const std::string_view from(base), wanted(name);
        const std::size_t mark = from.find('?');
        std::vector<std::string> parts;
        const auto walk = [&](std::string_view path) {
            while (!path.empty()) {
                const std::size_t end = std::min(path.find('/'), path.size());
                const std::string_view part = path.substr(0, end);
                path.remove_prefix(std::min(end + 1, path.size()));
                if (part == "..") {
                    if (!parts.empty()) parts.pop_back();
                } else if (part != "." && !part.empty()) {
                    parts.emplace_back(part);
                }
            }
        };
        if (wanted.starts_with(".")) {
            walk(from.substr(0, mark));
            if (!parts.empty()) parts.pop_back();
        }
        walk(wanted);
        std::string joined;
        for (const std::string& p : parts) joined += joined.empty() ? p : "/" + p;
        const std::string suffix = mark == std::string_view::npos ? "" : std::string(from.substr(mark));
        for (const char* ending : {"", ".ts", ".js", "/index.ts"})
            if (s.sources.contains(joined + ending + suffix)) return js_strdup(c, (joined + ending + suffix).c_str());
        JS_ThrowPlainError(c, "cannot import '%s' from %s", name, std::string(from.substr(0, mark)).c_str());
        return nullptr;
    }

    // The game's own files are read to their end; one by others only for as long as it may take.
    int how() const { return JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY | (limits.of_others ? JS_EVAL_FLAG_ASKS : 0); }
    static JSModuleDef* load_module(JSContext* c, const char* name, void* opaque) {
        Impl& s = *static_cast<Impl*>(opaque);
        const auto it = s.sources.find(name);
        if (it == s.sources.end()) {
            JS_ThrowPlainError(c, "there is no module %s", name);
            return nullptr;
        }
        Value made(c, JS_Eval(c, it->second.data(), it->second.size(), name, s.how()));
        if (made.failed()) return nullptr;
        return static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(made.value));  // the context keeps it
    }

    // ---- native functions, reached through the prelude only

    static std::uint64_t number_of(JSContext* c, JSValueConst v) {
        double d = 0;
        JS_ToFloat64(c, &d, v);
        return d >= 0 && d < 9e15 ? static_cast<std::uint64_t>(d) : 0;
    }
    static JSValue throw_text(JSContext* c, const Errors& errors) {
        std::string text = errors.front().message;
        if (!errors.front().path.empty()) text = errors.front().path + ": " + text;
        return JS_ThrowPlainError(c, "%s", text.c_str());
    }

    static JSValue interrupted(JSContext* c) {
        JS_ThrowInternalError(c, "interrupted");
        JSValue e = JS_GetException(c);
        JS_SetUncatchableError(c, e);
        return JS_Throw(c, e);
    }
    // Every native function: the limits, then the range of the component and field, and no C++ exception may go through
    // the engine's C frames.
    template <JSCFunction* F, int Typed = 0>
    static JSValue guarded(JSContext* c, JSValueConst self, int count, JSValueConst* argv) {
        Impl& s = of(c);
        if (s.spent()) return interrupted(c);
        if constexpr (Typed > 0) {
            const std::uint64_t type = number_of(c, argv[1]);
            const auto all = scene::component_schemas();
            if (type >= all.size() || (Typed > 1 && number_of(c, argv[2]) >= all[type].fields.size()))
                return JS_ThrowPlainError(c, "there is no such component or field");
        }
        try {
            return F(c, self, count, argv);
        } catch (const std::exception& e) {
            return JS_ThrowPlainError(c, "%s", e.what());
        }
    }
    static JSValue native_time(JSContext* c, JSValueConst, int, JSValueConst*) { return JS_NewFloat64(c, of(c).sim_ms); }
    static JSValue native_proxy(JSContext*, JSValueConst, int count, JSValueConst* args) { return count > 0 && JS_IsProxy(args[0]) ? JS_TRUE : JS_FALSE; }
    static JSValue native_parts(JSContext* c, JSValueConst, int count, JSValueConst* args) {
        return (of(c).parts += count > 0 ? JS_CountOwnProperties(args[0]) : 0) <= kParts ? JS_TRUE : JS_FALSE;
    }
    static JSValue native_seed(JSContext* c, JSValueConst, int, JSValueConst*) { return JS_NewUint32(c, of(c).current->seed); }

    static JSValue native_find(JSContext* c, JSValueConst, int, JSValueConst* argv) {
        if (of(c).limits.of_others) of(c).work += 200;  // it is looked for by its path, and that is not in the script's own steps
        const auto found = of(c).host.find(text_of(c, argv[0]));
        return found ? JS_NewFloat64(c, static_cast<double>(found->value)) : JS_UNDEFINED;
    }
    static JSValue native_describe(JSContext* c, JSValueConst, int, JSValueConst* argv) {
        if (of(c).limits.of_others) of(c).work += 200;
        return new_string(c, of(c).host.describe(EntityId{number_of(c, argv[0])}));
    }
    static JSValue native_alive(JSContext* c, JSValueConst, int, JSValueConst* argv) {
        return JS_NewBool(c, of(c).host.alive(EntityId{number_of(c, argv[0])}));
    }
    static JSValue native_has(JSContext* c, JSValueConst, int, JSValueConst* argv) {
        return JS_NewBool(c, of(c).host.has(EntityId{number_of(c, argv[0])}, static_cast<ComponentType>(number_of(c, argv[1]))));
    }
    static JSValue native_read(JSContext* c, JSValueConst, int, JSValueConst* argv) {
        of(c).work += 8;  // about what eight loop turns take
        Impl& s = of(c);
        const EntityId id{number_of(c, argv[0])};
        const auto type = static_cast<ComponentType>(number_of(c, argv[1]));
        const auto value = s.host.read(id, type, number_of(c, argv[2]));
        if (value) return to_js(c, *value);
        return JS_ThrowPlainError(c, "%s has no %s", s.host.describe(id).c_str(), std::string(scene::schema_of(type).name).c_str());
    }
    static JSValue native_write(JSContext* c, JSValueConst, int, JSValueConst* argv) {
        if (of(c).drawing) return JS_ThrowPlainError(c, "ui() only reads");
        of(c).work += 8;  // about what eight loop turns take
        const auto type = static_cast<ComponentType>(number_of(c, argv[1]));
        const std::size_t field = number_of(c, argv[2]);
        const scene::ComponentSchema& schema = scene::schema_of(type);
        auto value = field_value(c, schema.fields[field], argv[3]);
        if (!value) return JS_ThrowPlainError(c, "%s.%s", std::string(schema.name).c_str(), value.error().front().message.c_str());
        if (auto done = of(c).host.write(EntityId{number_of(c, argv[0])}, type, field, *value); !done) return throw_text(c, done.error());
        return JS_UNDEFINED;
    }
    static std::uint64_t size_of(const Json& v) {
        std::uint64_t n = 1;
        if (const Json::Array* a = v.as_array())
            for (const Json& x : *a) n += size_of(x);
        if (const Json::Object* o = v.as_object())
            for (const auto& [key, x] : *o) n += size_of(x);
        return n;
    }
    static JSValue native_action(JSContext* c, JSValueConst, int, JSValueConst* argv) {
        const auto a = of(c).host.action(text_of(c, argv[0]));
        if (!a) return JS_UNDEFINED;
        JSValue out = JS_NewArray(c);
        JS_SetPropertyUint32(c, out, 0, JS_NewFloat64(c, static_cast<double>(a->x)));
        JS_SetPropertyUint32(c, out, 1, JS_NewFloat64(c, static_cast<double>(a->y)));
        JS_SetPropertyUint32(c, out, 2, JS_NewBool(c, a->held));
        JS_SetPropertyUint32(c, out, 3, JS_NewBool(c, a->was_held));
        return out;
    }
    static JSValue native_pointer(JSContext* c, JSValueConst, int, JSValueConst*) {
        const auto p = of(c).host.pointer();
        if (!p) return JS_UNDEFINED;
        JSValue out = JS_NewArray(c);
        std::uint32_t at = 0;
        const auto put = [&](JSValue v) { JS_SetPropertyUint32(c, out, at++, v); };
        for (const float v : {p->x, p->y, p->aspect, p->wheel, p->height}) put(JS_NewFloat64(c, static_cast<double>(v)));
        put(JS_NewInt32(c, p->held));
        put(JS_NewInt32(c, p->before));
        put(JS_NewBool(c, p->over_ui));
        if (p->has_ray)
            for (const float v : {p->origin.x, p->origin.y, p->origin.z, p->direction.x, p->direction.y, p->direction.z}) put(JS_NewFloat64(c, static_cast<double>(v)));
        return out;
    }
    static JSValue native_call(JSContext* c, JSValueConst, int, JSValueConst* argv) {
        if (of(c).drawing && text_of(c, argv[0]) != "game.carried" && text_of(c, argv[0]) != "net.peers" && text_of(c, argv[0]) != "net.code" && text_of(c, argv[0]) != "net.addresses" && text_of(c, argv[0]) != "game.read" && text_of(c, argv[0]) != "author.status") return JS_ThrowPlainError(c, "ui() only reads: commands are for update()");
        // What a script holds is saved, sent and recorded; what it draws is not.
        if (!of(c).drawing && text_of(c, argv[0]) == "net.code") return JS_ThrowPlainError(c, "the room code is for ui() to show, and nowhere else");
        if (!of(c).drawing && text_of(c, argv[0]) == "net.addresses") return JS_ThrowPlainError(c, "this computer's addresses are for ui() to show, and nowhere else");
        const std::string command = text_of(c, argv[0]);
        of(c).work += 500;  // a command does far more than a loop turn
        std::vector<Numbers> numbers;
        std::size_t budget = 1'000'000;
        auto args = to_json_value(c, argv[1], 0, budget, &numbers);
        if (!args) return throw_text(c, args.error());
        std::vector<TypedResult> returned;
        auto result = of(c).host.call_numbers(command, *args, numbers, returned);
        if (result) of(c).work += size_of(*result) * 10;
        if (!result) return JS_ThrowPlainError(c, "%s: %s%s%s", command.c_str(), result.error().front().path.c_str(),
                                               result.error().front().path.empty() ? "" : ": ", result.error().front().message.c_str());
        JSValue out = to_js(c, *result);
        for (const TypedResult& one : returned) {
            const JSValue made = std::visit([&](const auto& values) { return typed_array(c, std::span(values)); }, one.values);
            if (JS_IsException(made)) return JS_FreeValue(c, out), made;
            of(c).work += std::visit([](const auto& values) { return values.size(); }, one.values) / 16;
            if (JS_SetPropertyStr(c, out, one.name.c_str(), made) < 0) return JS_FreeValue(c, out), JS_EXCEPTION;
        }
        return out;
    }
    // A typed array with a copy of the numbers, in the script's own memory.
    template <class T>
    static JSValue typed_array(JSContext* c, std::span<const T> values) {
        constexpr JSTypedArrayEnum kind = std::is_same_v<T, float>          ? JS_TYPED_ARRAY_FLOAT32
                                          : std::is_same_v<T, std::int32_t> ? JS_TYPED_ARRAY_INT32
                                                                            : JS_TYPED_ARRAY_UINT8;
        static constexpr std::uint8_t nothing = 0;
        JSValue buffer = JS_NewArrayBufferCopy(c, values.empty() ? &nothing : reinterpret_cast<const std::uint8_t*>(values.data()), values.size_bytes());
        if (JS_IsException(buffer)) return buffer;
        const JSValue out = JS_NewTypedArray(c, 1, &buffer, kind);
        JS_FreeValue(c, buffer);
        return out;
    }
    // The bytes of an ArrayBuffer or of a view on one, as commands take them.
    static JSValue native_base64(JSContext* c, JSValueConst, int, JSValueConst* argv) {
        std::size_t size = 0;
        const std::uint8_t* data = JS_GetArrayBuffer(c, &size, argv[0]);
        Value buffer;
        if (!data) {
            JS_FreeValue(c, JS_GetException(c));
            std::size_t offset = 0, length = 0, per = 0;
            buffer = Value(c, JS_GetTypedArrayBuffer(c, argv[0], &offset, &length, &per));
            if (JS_IsException(buffer.value)) {
                JS_FreeValue(c, JS_GetException(c));
                return JS_ThrowPlainError(c, "net.send takes text, an ArrayBuffer or a typed array");
            }
            data = JS_GetArrayBuffer(c, &size, buffer.value);
            if (!data) return JS_EXCEPTION;
            data += offset;
            size = length;
        }
        if (size > (std::size_t{4} << 20)) return JS_ThrowPlainError(c, "a message may be 4 MiB");
        of(c).work += size;
        const std::string out = to_base64({reinterpret_cast<const char*>(data), size});
        return JS_NewStringLen(c, out.data(), out.size());
    }
    static JSValue native_send(JSContext* c, JSValueConst, int, JSValueConst* argv) {
        Impl& s = of(c);
        if (s.drawing) return JS_ThrowPlainError(c, "ui() only reads: messages are for update()");
        if (s.acting.value == 0) return JS_ThrowPlainError(c, "send: only an entity's script can send, not the top level of a file");
        const EntityId to{number_of(c, argv[0])};
        if (!JS_IsString(argv[1])) return JS_ThrowPlainError(c, "send: a message has a name");
        std::string name = text_of(c, argv[1]);
        if (name.empty() || name.size() > kMessageName) return JS_ThrowPlainError(c, "send: a name has 1 to %zu bytes", kMessageName);
        std::size_t values = 2'000, bytes = kMessageData;
        auto data = s.limits.of_others ? to_json_value(c, argv[2], 0, values, nullptr, &bytes) : to_json_value(c, argv[2]);
        if (!data)
            return JS_ThrowPlainError(c, "send %s: data: %s%s", name.c_str(), data.error().front().message.c_str(), s.limits.of_others ? "; a message has at most 4096 bytes" : "");
        const std::size_t size = write_json(*data).size();
        if (size > kMessageData) return JS_ThrowPlainError(c, "send %s: data is %zu bytes of JSON, more than the %zu a message carries", name.c_str(), size, kMessageData);
        s.work += 100 + size / 4;
        if (s.limits.of_others) {
            if (s.sent.size() >= kSent) return JS_ThrowPlainError(c, "send %s: more than %zu messages in one tick", name.c_str(), kSent);
            s.sent.push_back({s.acting, std::move(name), std::move(*data)});
            return JS_UNDEFINED;
        }
        if (to.value != 0 && !s.host.alive(to)) return JS_FALSE;
        std::size_t& posted = s.cause == 0 ? s.posted : s.posted_for;
        if (posted >= kMessages) return JS_ThrowPlainError(c, "send %s: more than %zu messages in one tick", name.c_str(), kMessages);
        ++posted;
        s.mail.push_back({to, s.acting, std::move(name), std::move(*data), s.cause});
        return JS_TRUE;
    }
    static JSValue native_id(JSContext* c, JSValueConst, int, JSValueConst* argv) {
        return new_string(c, to_string(EntityId{number_of(c, argv[0])}));
    }
    static constexpr int kLines = 100;
    static constexpr std::size_t kLine = 4096;
    static JSValue native_log(JSContext* c, JSValueConst, int, JSValueConst* argv) {
        Impl& s = of(c);
        s.work += 1000;
        if (++s.lines > kLines) {
            if (s.lines == kLines + 1) s.host.log(LogLevel::warn, std::format("more than {} lines in one tick; the rest are left out", kLines));
            return JS_UNDEFINED;
        }
        std::string text = text_of(c, argv[1]);
        if (text.size() > kLine) {
            std::size_t end = kLine;
            while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;  // not within a character
            text = text.substr(0, end) + std::format(" … ({} bytes)", text.size());
        }
        s.host.log(static_cast<LogLevel>(std::min<std::uint64_t>(number_of(c, argv[0]), 4)), text);
        return JS_UNDEFINED;
    }

    // ---- promises

    static void rejected(JSContext* c, JSValueConst promise, JSValueConst reason, bool handled, void* opaque) {
        Impl& s = *static_cast<Impl*>(opaque);
        void* const key = JS_VALUE_GET_PTR(promise);
        if (handled) std::erase_if(s.refused, [&](const auto& r) { return r.first == key; });
        else s.refused.emplace_back(key, Value(c, JS_DupValue(c, reason)));
    }
    // Runs what the call has queued, under its limits. False with an exception pending.
    bool finish_jobs() {
        enter();
        for (JSContext* ran = nullptr;;) {
            if (spent() || (over = beyond()) != Over::none) {
                JS_ThrowInternalError(current->context, "interrupted");
                return false;
            }
            const int r = JS_ExecutePendingJob(current->runtime, &ran);
            if (r < 0) return false;
            if (r == 0) break;
        }
        if (refused.empty()) return true;
        JS_Throw(current->context, refused.front().second.release());
        refused.clear();
        return false;
    }

    // ---- errors

    static Ended ended_by(Over why) {
        return why == Over::clock ? Ended::by_clock : why == Over::memory ? Ended::by_memory : why == Over::stack ? Ended::by_depth : Ended::no;
    }
    // The exception that is pending, with the place in a script's own file where it came up.
    Problem exception(const std::string& file, std::uint64_t allowed) {
        JSContext* const context = current->context;
        Value thrown(context, JS_GetException(context));
        Problem out{.file = file};
        // Reading it must not be interrupted again.
        if (over == Over::none) over = beyond();
        const Over was = over;
        if (const Ended why = ended_by(was); why != Ended::no) ended = why;
        refused.clear();
        arm(1000);
        out.message = text_of(context, thrown);
        // At a table it may hold what a player sent, and it goes into logs.
        if ((table || limits.of_others) && out.message.size() > kProblemText) {
            std::size_t end = kProblemText;
            while (end > 0 && (static_cast<unsigned char>(out.message[end]) & 0xc0) == 0x80) --end;
            out.message.resize(end);
            out.message += "...";
        }
        // With no memory left for an error object, what is thrown is null.
        if (was == Over::memory || JS_IsNull(thrown) || out.message == "InternalError" || out.message.find("out of memory") != std::string::npos ||
            (!limits.of_others && JS_GetMemorySize(current->runtime) > current->memory / 10 * 9)) {
            full = true;
            out.message = std::format("needs more than the {} MB of memory that {}", current->memory >> 20,
                                      limits.of_others ? "all scripts of this author have together" : "this script file has");
            if (current->memory < limits.most_memory)
                out.message += std::format("; it can ask for more with script({{ memory_mb: {}, ... }}), at most {}",
                                           std::min(current->memory * 4, limits.most_memory) >> 20, limits.most_memory >> 20);
        }
        if (was == Over::stack) out.message = "called functions within functions more deeply than there is room for (without an end?)";
        if (was == Over::steps) out.message = std::format("did more than {} steps of work in one call (an endless loop?)", allowed);
        out.clock = was == Over::clock;
        if (was == Over::clock) {
            out.message = limits.of_others ? std::format("the author's scripts took more than {} ms of processor time in one tick", limits.backstop_ms)
                                           : std::format("took more than {} ms of processor time in one call; this run may now differ from that of another computer", limits.backstop_ms);
        }
        std::string stack;
        // Only of a real error, and only a file of the scripts: what is thrown may be a player's own data.
        if (JS_IsError(thrown))
            if (Value s(context, JS_GetPropertyStr(context, thrown, "stack")); JS_IsString(s)) stack = text_of(context, s);
        // Frames read "at name (path?gen:line:column)"; the prelude's have no '?'.
        if (const std::size_t mark = stack.find('?'); mark != std::string::npos) {
            std::size_t start = stack.find_last_of("( \n", mark);
            start = start == std::string::npos ? 0 : start + 1;
            if (!known.contains(stack.substr(start, mark - start))) return out;
            out.file = stack.substr(start, mark - start);
            if (const std::size_t colon = stack.find(':', mark); colon != std::string::npos) {
                out.line = std::atoi(stack.c_str() + colon + 1);
                if (const std::size_t second = stack.find(':', colon + 1); second != std::string::npos) out.column = std::atoi(stack.c_str() + second + 1);
            }
        }
        return out;
    }

    std::unique_ptr<Unit> make_unit(const std::string& file) {
        auto unit = std::make_unique<Unit>();
        for (const char c : file) unit->seed = (unit->seed ^ static_cast<unsigned char>(c)) * 16777619u;
        if (limits.of_others) {
            if (!shared) shared.reset(JS_NewRuntime(), &JS_FreeRuntime);
            unit->heap = shared;
        } else {
            unit->heap.reset(JS_NewRuntime(), &JS_FreeRuntime);
        }
        unit->runtime = unit->heap.get();
        if (!unit->runtime) return nullptr;
        unit->memory = limits.memory;
        if (limits.of_others) JS_SetMemoryMargin(unit->runtime, &kMargin);
        JS_SetMemoryLimit(unit->runtime, unit->memory);
        JS_EnterStack(unit->runtime, stack_of(limits.stack));
        JS_SetInterruptHandler(unit->runtime, &interrupt, this);
        JS_SetModuleLoaderFunc(unit->runtime, &normalize, &load_module, this);
        JS_SetHostPromiseRejectionTracker(unit->runtime, &rejected, this);
        JSContext* const context = unit->context = JS_NewContext(unit->runtime);
        if (!context) return nullptr;
        JS_SetContextOpaque(context, this);
        current = unit.get();
        arm(limits.start_steps);
        Value function(context, JS_Eval(context, kPrelude.data(), kPrelude.size(), "<aether>", JS_EVAL_TYPE_GLOBAL));
        Value native(context, JS_NewObject(context));
        const auto add = [&](const char* name, JSCFunction* f, int count) { JS_SetPropertyStr(context, native, name, JS_NewCFunction(context, f, name, count)); };
        add("find", &guarded<&native_find>, 1);
        add("describe", &guarded<&native_describe>, 1);
        add("alive", &guarded<&native_alive>, 1);
        add("has", &guarded<&native_has, 1>, 2);
        add("read", &guarded<&native_read, 2>, 3);
        add("write", &guarded<&native_write, 2>, 4);
        add("call", &guarded<&native_call>, 2);
        add("log", &guarded<&native_log>, 2);
        add("id", &guarded<&native_id>, 1);
        add("time", &native_time, 0);
        add("seed", &native_seed, 0);
        add("action", &guarded<&native_action>, 1);
        add("pointer", &guarded<&native_pointer>, 0);
        add("send", &guarded<&native_send>, 3);
        add("base64", &guarded<&native_base64>, 1);
        add("proxy", &native_proxy, 1);
        add("parts", &native_parts, 1);
        Json components = Json::make_array();
        for (const scene::ComponentSchema& c : scene::component_schemas()) {
            Json fields = Json::make_array();
            for (const scene::FieldSchema& f : c.fields) fields.push(std::string(f.name));
            components.push(Json(Json::Object{{"name", std::string(c.name)}, {"fields", std::move(fields)}}));
        }
        Value list(context, to_js(context, components));
        JSValueConst args[]{native, list, limits.of_others ? JS_TRUE : JS_FALSE};
        unit->api = Value(context, JS_Call(context, function, JS_UNDEFINED, 3, args));
        if (unit->api.failed()) return nullptr;
        return unit;
    }

    Value invoke(JSValueConst self, const char* method, std::initializer_list<JSValueConst> args) {
        enter();
        JSContext* const context = current->context;
        Value function(context, JS_GetPropertyStr(context, self, method));
        if (!JS_IsFunction(context, function)) return Value(context, function.failed() ? JS_EXCEPTION : JS_UNDEFINED);
        std::vector<JSValueConst> list(args);
        return Value(context, JS_Call(context, function, self, static_cast<int>(list.size()), list.data()));
    }

    void stop(EntityId entity, Instance& i, Problem problem) {
        problem.entity = entity;
        i.stopped = problem.line > 0 ? std::format("{}:{}:{}: {}", problem.file, problem.line, problem.column, problem.message)
                                     : std::format("{}: {}", problem.file, problem.message);
        problems.push_back(std::move(problem));
    }

    bool resting(const Instance& i, const char* name) const {
        const auto found = i.failing.find(name);
        return (table || limits.of_others) && found != i.failing.end() && table_ms < found->second.until;
    }

    // A call failed: the script is switched off, or at a table the call is passed over.
    Ran failed(EntityId entity, Instance& i, const char* name, Problem problem, bool slow) {
        if (!table && !skips && !limits.of_others) {
            stop(entity, i, std::move(problem));
            return Ran::off;
        }
        problem.entity = entity;
        problem.skipped = true;
        problem.player = cause;
        problem.slow = slow;
        Instance::Failing& f = i.failing[name];
        f.why = problem.message;
        // What a player sends must not count against the script: it costs that player's share.
        if (cause == 0 && !skips && (slow ? ++f.slow >= kSlowInRow : ++f.threw >= kThrowsInRow)) {
            problem.rests = true;
            f.until = table_ms + kRestMs;
            f.slow = f.threw = 0;
        }
        problems.push_back(std::move(problem));
        return Ran::skipped;
    }

    // One of the handlers of an entity's script, under its limits.
    Ran run(EntityId entity, Instance& i, const char* name, std::uint64_t allowed, std::initializer_list<JSValueConst> args) {
        if (resting(i, name)) return Ran::skipped;
        current = units.at(i.file).get();
        acting = entity;
        arm(allowed);
        const std::uint64_t before = work;
        const auto began = cause != 0 ? platform::thread_processor_time() : std::chrono::nanoseconds{};
        const Value result = invoke(i.self, name, args);
        const bool good = !result.failed() && finish_jobs();
        tick_used += work - before;
        if (cause != 0) player_work[cause] += work - before;
        Ran ran = Ran::done;
        if (good) {
            look_at = Clock::time_point::max();  // nothing is being held to it until the next call
            if (!i.failing.empty()) i.failing.erase(name);
        } else {
            const bool slow = over != Over::none;
            ran = failed(entity, i, name, exception(i.file, allowed), slow);
        }
        if (cause != 0) player_time[cause] += platform::thread_processor_time() - began;
        acting = {};
        return ran;
    }

    // Whether a script has this handler. A getter may stand there, and then to look is to run its code: of others under the
    // limits of a call, and what goes wrong is a failure of the handler.
    bool has(EntityId entity, Instance& i, const char* name) {
        if (!limits.of_others) {
            enter();
            const Value handler(current->context, JS_GetPropertyStr(current->context, i.self, name));
            return JS_IsFunction(current->context, handler);
        }
        if (resting(i, name)) return false;
        arm(limits.call_steps);
        const std::uint64_t before = work;
        const Value handler(current->context, JS_GetPropertyStr(current->context, i.self, name));
        const bool good = !handler.failed() && finish_jobs();
        tick_used += work - before;
        if (good) return JS_IsFunction(current->context, handler);
        const bool slow = over != Over::none;
        (void)failed(entity, i, name, exception(i.file, limits.call_steps), slow);
        return false;
    }

    bool start(EntityId entity, Instance& i) {
        if (i.started) return true;
        if (run(entity, i, "start", limits.of_others ? limits.call_steps : limits.start_steps, {}) != Ran::done) return false;
        i.started = true;
        return true;
    }

    // Makes (or makes anew) the object of an entity's script, keeping the state of the one before.
    void make(EntityId entity, Instance& i) {
        const auto found = units.find(i.file);
        if (found == units.end()) return;
        current = found->second.get();
        Unit& script = *current;
        JSContext* const context = script.context;
        i.stopped.clear();
        i.failing.clear();
        const Json::Object* given = i.params.as_object();
        if (given)
            for (const auto& [name, value] : *given) {
                const Json* declared = script.declared.find(name);
                const std::string wrong = declared ? param_problem(*declared, value) : "the script declares no such parameter";
                if (!wrong.empty()) return stop(entity, i, {.file = i.file, .message = "params." + name + ": " + wrong});
            }
        arm(limits.call_steps);
        Value before(context, i.self.context ? JS_GetPropertyStr(context, i.self, "state") : JS_UNDEFINED);
        if (before.failed()) return stop(entity, i, exception(i.file, limits.call_steps));
        Value n(context, JS_NewFloat64(context, static_cast<double>(entity.value)));
        Value declared(context, to_js(context, script.declared));
        Value params(context, given ? to_js(context, i.params) : JS_NewObject(context));
        arm(limits.call_steps);
        acting = entity;
        Value self = invoke(script.api, "instance", {script.definition, n, declared, params, before});
        const bool made = !self.failed() && finish_jobs();
        acting = {};
        if (!made) return stop(entity, i, exception(i.file, limits.call_steps));
        i.self = std::move(self);
        // These may be getters as well. One that throws ends a script by others; in the game's own it is as if there were nothing.
        bool read = true;
        const auto property = [&](JSValueConst of, const char* name) {
            Value v(context, read ? JS_GetPropertyStr(context, of, name) : JS_UNDEFINED);
            if (v.failed() && limits.of_others) read = false;
            else if (v.failed()) JS_FreeValue(context, JS_GetException(context));
            return v;
        };
        const auto function = [&](const char* name) { return JS_IsFunction(context, property(i.self, name)); };
        i.watches = function("on_enter") || function("on_leave");
        i.draws = function("ui");
        const Value always = property(script.definition, "always");
        i.always = !always.failed() && JS_ToBool(context, always) == 1;
        if (!read) stop(entity, i, exception(i.file, limits.call_steps));
    }
};

Runtime::Runtime(Host& host, Limits limits) : impl_(std::make_unique<Impl>(host, limits)) {}
Runtime::~Runtime() = default;

std::optional<Problem> Runtime::load(const std::string& file, const std::vector<Module>& modules) {
    auto problem = load(file, modules, false);
    // Whatever went wrong may be for want of memory, which has many faces: only a new heap can tell.
    if (problem && impl_->units.contains(file) && ended() == Ended::no) problem = load(file, modules, true);
    return problem;
}

std::optional<Problem> Runtime::load(const std::string& file, const std::vector<Module>& modules, bool anew) {
    Impl& s = *impl_;
    s.full = false;
    const std::string suffix = "?" + std::to_string(++s.generation);
    s.sources.clear();
    for (const Module& m : modules) s.sources[m.path + suffix] = m.code, s.known.insert(m.path);
    const auto entry = s.sources.find(file + suffix);
    if (entry == s.sources.end()) return Problem{.file = file, .message = "there is no code for it"};

    // The new version goes into the heap of the old one, where the states are; one that is full or has work left over
    // gets a new one, and its entities begin again.
    std::unique_ptr<Unit> fresh;
    const auto old = s.units.find(file);
    if (anew || old == s.units.end() || JS_IsJobPending(old->second->runtime)) {
        fresh = s.make_unit(file);
        if (!fresh) return Problem{.file = file, .message = "the script engine could not start"};
    }
    Unit& unit = fresh ? *fresh : *old->second;
    s.current = &unit;
    JSContext* const c = unit.context;
    const auto failed = [&] {
        Problem out = s.exception(file, s.limits.start_steps);
        if (s.full && unit.memory == s.limits.memory && !s.limits.of_others)
            out.message += std::format(". What the top level of a file makes is under {} MB whatever it asks for: make it in start()", s.limits.memory >> 20);
        return out;
    };

    s.arm(s.limits.start_steps);
    Value compiled(c, JS_Eval(c, entry->second.data(), entry->second.size(), entry->first.c_str(), s.how()));
    if (compiled.failed()) return failed();
    auto* const module = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(compiled.value));
    if (JS_ResolveModule(c, compiled) < 0) return failed();
    Value promise(c, JS_EvalFunction(c, compiled.release()));
    if (promise.failed()) return failed();
    const bool finished = s.finish_jobs();
    if (JS_PromiseState(c, promise) == JS_PROMISE_REJECTED) {
        if (!finished) JS_FreeValue(c, JS_GetException(c));
        JS_Throw(c, JS_PromiseResult(c, promise));
        return failed();
    }
    if (!finished) return failed();
    if (JS_PromiseState(c, promise) == JS_PROMISE_PENDING) return Problem{.file = file, .message = "a script must not wait at its top level"};
    Value exports(c, JS_GetModuleNamespace(c, module));
    Value definition(c, exports.failed() ? JS_EXCEPTION : JS_GetPropertyStr(c, exports, "default"));
    if (definition.failed()) return failed();
    if (!JS_IsObject(definition)) return Problem{.file = file, .message = "has no `export default script({...})`"};
    // What it asks for is its own word, so it is known only now that the top level has run.
    std::size_t memory = s.limits.memory;
    {
        const Value asked(c, JS_GetPropertyStr(c, definition, "memory_mb"));
        if (asked.failed()) return failed();
        if (!JS_IsUndefined(asked)) {
            double mb = 0;
            const std::size_t most = s.limits.most_memory >> 20;
            if (!JS_IsNumber(asked) || JS_ToFloat64(c, &mb, asked) != 0 || !(mb >= 1 && mb <= static_cast<double>(most)))
                return Problem{.file = file, .message = std::format("memory_mb is the MB of memory the file asks for, a number from 1 to {}", most)};
            memory = std::max(memory, static_cast<std::size_t>(mb * 1024 * 1024));
        }
    }
    if (memory > s.limits.memory) {
        std::size_t others = 0;
        for (const auto& [name, one] : s.units)
            if (name != file && one->memory > s.limits.memory) others += one->memory;
        if (others + memory > s.limits.asked_memory)
            return Problem{.file = file, .message = std::format("asks for {} MB of memory, and other scripts have been given {} of the {} MB that those "
                                                                "asking for more than {} MB share",
                                                                memory >> 20, others >> 20, s.limits.asked_memory >> 20, s.limits.memory >> 20)};
    }
    if (!s.limits.of_others) JS_SetMemoryLimit(unit.runtime, memory);  // theirs is one for all their files, and what is over it stays so
    unit.memory = memory;
    Value declared = s.invoke(unit.api, "declared", {definition});
    if (declared.failed()) return failed();
    auto json = to_json_value(c, declared);
    if (!json) return Problem{.file = file, .message = json.error().front().message};

    if (fresh) {
        for (auto& [id, i] : s.instances)
            if (i.file == file) i.self = {}, i.started = false, i.inside.clear();
        s.units[file] = std::move(fresh);
    }
    unit.definition = std::move(definition);
    unit.declared = std::move(*json);
    unit.code = 14695981039346656037ull;
    for (const Module& m : modules)
        for (const std::string_view part : {std::string_view(m.path), std::string_view(m.code)})
            for (const char byte : part) unit.code = (unit.code ^ static_cast<unsigned char>(byte)) * 1099511628211ull;
    for (auto& [id, i] : s.instances)
        if (i.file == file) s.make(id, i);
    if (s.full && !anew) return load(file, modules, true);
    return std::nullopt;
}

bool Runtime::loaded(const std::string& file) const { return impl_->units.contains(file); }

void Runtime::unload(const std::string& file) {
    Impl& s = *impl_;
    if (std::ranges::any_of(s.instances, [&](const auto& i) { return i.second.file == file; })) return;
    s.current = nullptr;
    s.units.erase(file);
    s.known.erase(file);
    if (s.shared) JS_RunGC(s.shared.get());  // what a file made refers to itself
}

std::optional<Runtime::Memory> Runtime::memory(const std::string& file) const {
    const auto found = impl_->units.find(file);
    if (found == impl_->units.end()) return std::nullopt;
    JSRuntime* const heap = found->second->runtime;
    return Memory{JS_GetMemorySize(heap), found->second->memory, JS_GetMemoryRefusals(heap)};
}

void Runtime::attach(EntityId entity, const std::string& file, const Json& params) {
    Impl& s = *impl_;
    Instance& i = s.instances[entity];
    if (i.file == file && i.params == params && (i.self.context || !i.stopped.empty())) return;  // what is wrong is told once
    if (i.file != file) i = Instance{};
    i.file = file;
    i.params = params;
    s.make(entity, i);
}

std::optional<Problem> Runtime::exchange(EntityId entity, const std::string& file, const Json& params) {
    Impl& s = *impl_;
    auto before = s.instances.extract(entity);
    const std::size_t told = s.problems.size();
    attach(entity, file, params);
    if (s.problems.size() == told) return std::nullopt;
    Problem problem = std::move(s.problems.back());
    s.problems.resize(told);
    s.instances.erase(entity);
    if (!before.empty()) s.instances.insert(std::move(before));
    return problem;
}

void Runtime::detach(EntityId entity) { impl_->instances.erase(entity); }

std::vector<EntityId> Runtime::entities() const {
    std::vector<EntityId> out;
    out.reserve(impl_->instances.size());
    for (const auto& [id, i] : impl_->instances) out.push_back(id);
    return out;
}

bool Runtime::watches(EntityId entity) const {
    const auto it = impl_->instances.find(entity);
    return it != impl_->instances.end() && it->second.watches && it->second.stopped.empty();
}

std::optional<Json> Runtime::draw(EntityId entity) {
    Impl& s = *impl_;
    const auto it = s.instances.find(entity);
    if (s.frozen && it != s.instances.end() && !it->second.always) return std::nullopt;
    if (it == s.instances.end() || !it->second.draws || !it->second.stopped.empty() || !it->second.self.context || !it->second.started) return Json();
    if (s.tick_used >= s.limits.tick_steps * Impl::kStep) return std::nullopt;
    Instance& i = it->second;
    if (s.resting(i, "ui")) return std::nullopt;
    s.current = s.units.at(i.file).get();
    Unit& unit = *s.current;
    JSContext* const c = unit.context;
    s.arm(s.limits.call_steps);
    const Value seed = s.invoke(unit.api, "seed", {});
    s.acting = entity;
    s.drawing = true;
    const std::uint64_t before = s.work;
    const Value result = s.invoke(i.self, "ui", {});
    const bool good = !result.failed() && s.finish_jobs();
    Json tree;
    std::string wrong;
    if (good) {
        // Deeper than a command's arguments may be: an element is two levels, and a tree may have 32 elements in one another.
        const std::size_t most = s.limits.of_others ? 10'000 : 100'000;
        std::size_t budget = most, bytes = 65'536;
        auto made = to_json_value(c, result, kDeepest - 80, budget, nullptr, s.limits.of_others ? &bytes : nullptr);
        if (made) tree = std::move(*made);
        else wrong = "ui(): " + made.error().front().message;
        s.work += (most - budget);
    }
    s.drawing = false;
    s.acting = {};
    s.tick_used += s.work - before;
    bool skipped = false;
    if (!good) {
        const bool slow = s.over != Impl::Over::none;
        skipped = s.failed(entity, i, "ui", s.exception(i.file, s.limits.call_steps), slow) == Impl::Ran::skipped;
    } else if (!wrong.empty()) {
        skipped = s.failed(entity, i, "ui", {.file = i.file, .message = wrong}, false) == Impl::Ran::skipped;
    } else if (!i.failing.empty()) {
        i.failing.erase("ui");
    }
    (void)s.invoke(unit.api, "seed", {seed});
    s.look_at = Clock::time_point::max();
    if (skipped) return std::nullopt;  // what it showed before stays
    return tree;
}

void Runtime::begin_tick(double seconds) {
    Impl& s = *impl_;
    s.sim_ms = seconds * 1000;
    s.tick_used = 0;
    s.lines = 0;
    s.posted = s.posted_for = 0;
    s.mail.clear();
    s.sent.clear();
    s.ended = Ended::no;
    s.over = Impl::Over::none;
    s.look_at = Clock::time_point::max();
}

std::vector<Runtime::Sent> Runtime::take_sent() { return std::exchange(impl_->sent, {}); }
EntityId Runtime::acting() const { return impl_->acting; }
bool Runtime::drawing() const { return impl_->drawing; }
std::uint64_t Runtime::used() const { return (impl_->tick_used + Impl::kStep - 1) / Impl::kStep; }
Runtime::Ended Runtime::ended() {
    Impl& s = *impl_;
    // Also of what ran while something was read that no failure came of: a message of an error, a tree of ui().
    if (s.ended == Ended::no) s.ended = Impl::ended_by(s.over == Impl::Over::clock ? s.over : s.beyond());
    return s.ended;
}
void Runtime::set_budget(std::uint64_t call_steps, std::uint64_t tick_steps, double backstop_ms) {
    impl_->limits.call_steps = call_steps;
    impl_->limits.tick_steps = tick_steps;
    impl_->limits.backstop_ms = backstop_ms;
    impl_->used_from = platform::thread_processor_time();
    impl_->budget_from = Clock::now();
    impl_->look_next = impl_->budget_from + impl_->look_every();
}

void Runtime::author_event(EntityId entity, const Json& event, EntityId from) {
    Impl& s = *impl_;
    const auto it = s.instances.find(entity);
    if (it == s.instances.end()) return;
    Instance& i = it->second;
    if (!i.stopped.empty() || !i.self.context || (s.frozen && !i.always)) return;
    s.current = s.units.at(i.file).get();
    JSContext* const c = s.current->context;
    if (!s.has(entity, i, "on_author") || !s.start(entity, i)) return;
    const Value given(c, to_js(c, event)), n(c, JS_NewFloat64(c, static_cast<double>(from.value)));
    JS_SetPropertyStr(c, given, "from", s.invoke(s.current->api, "entity", {n}).release());
    s.skips = true;
    (void)s.run(entity, i, "on_author", s.limits.call_steps, {given});
    s.skips = false;
}

bool Runtime::tick(EntityId entity, const std::vector<Contact>& contacts, double dt, const std::vector<NavEvent>& events) {
    Impl& s = *impl_;
    const auto it = s.instances.find(entity);
    if (it == s.instances.end() || !it->second.stopped.empty() || !it->second.self.context) return true;
    if (s.frozen && !it->second.always) return true;
    if (s.tick_used >= s.limits.tick_steps * Impl::kStep) {
        if (!std::exchange(s.told_late, true))
            s.host.log(LogLevel::warn, std::format("the scripts of one tick did more than {} steps of work; the rest go first in the next", s.limits.tick_steps));
        return false;
    }
    Instance& i = it->second;
    s.current = s.units.at(i.file).get();
    Unit& unit = *s.current;
    JSContext* const c = unit.context;
    const auto run = [&](const char* name, std::uint64_t allowed, std::initializer_list<JSValueConst> args) {
        return s.run(entity, i, name, allowed, args) != Impl::Ran::off;
    };
    if (!s.start(entity, i)) return true;
    for (const Contact& contact : contacts) {
        // A script that came after something did is not told that it left.
        if (contact.entered)
            i.inside.insert(contact.other.value);
        else if (i.inside.erase(contact.other.value) == 0)
            continue;
        Value n(c, JS_NewFloat64(c, static_cast<double>(contact.other.value)));
        const Value handle = s.invoke(unit.api, "entity", {n});
        if (!run(contact.entered ? "on_enter" : "on_leave", s.limits.call_steps, {handle})) return true;
    }
    const auto handle_of = [&](EntityId id) {
        Value n(c, JS_NewFloat64(c, static_cast<double>(id.value)));
        return s.invoke(unit.api, "entity", {n});
    };
    for (const NavEvent& event : events) {
        Value point(c, JS_NewArray(c));
        const float at[]{event.at.x, event.at.y, event.at.z};
        for (std::uint32_t k = 0; k < 3; ++k) JS_SetPropertyUint32(c, point, k, JS_NewFloat64(c, static_cast<double>(at[k])));
        if (event.arrived) {
            if (!run("on_arrive", s.limits.call_steps, {point})) return true;
            continue;
        }
        Value blocked(c, JS_NewArray(c));
        for (std::uint32_t k = 0; k < event.blocked_by.size(); ++k) {
            Value handle = handle_of(event.blocked_by[k]);
            JS_SetPropertyUint32(c, blocked, k, JS_DupValue(c, handle));
        }
        Value why(c, JS_NewObject(c));
        JS_SetPropertyStr(c, why, "reason", JS_NewStringLen(c, event.reason.data(), event.reason.size()));
        JS_SetPropertyStr(c, why, "nearest", JS_DupValue(c, point));
        JS_SetPropertyStr(c, why, "blocked_by", JS_DupValue(c, blocked));
        if (!run("on_no_path", s.limits.call_steps, {why})) return true;
    }
    Value seconds(c, JS_NewFloat64(c, dt));
    (void)run("update", s.limits.call_steps, {seconds});
    return true;
}

void Runtime::post(EntityId to, EntityId from, std::string name, Json data) {
    impl_->mail.push_back({to, from, std::move(name), std::move(data), impl_->cause});
}

void Runtime::caused_by(std::uint32_t player) { impl_->cause = player; }

void Runtime::freeze(bool frozen) { impl_->frozen = frozen; }

bool Runtime::acting_always() const {
    const auto it = impl_->instances.find(impl_->acting);
    return it != impl_->instances.end() && it->second.always;
}

void Runtime::ui_event(EntityId entity, const Json& event) {
    Impl& s = *impl_;
    const auto it = s.instances.find(entity);
    if (it == s.instances.end()) return;
    Instance& i = it->second;
    if (!i.stopped.empty() || !i.self.context || (s.frozen && !i.always)) return;
    s.current = s.units.at(i.file).get();
    JSContext* const c = s.current->context;
    if (!s.has(entity, i, "on_ui") || !s.start(entity, i)) return;
    const Value given(c, to_js(c, event));
    (void)s.run(entity, i, "on_ui", s.limits.call_steps, {given});
}

void Runtime::net_event(EntityId entity, const Json& event) {
    Impl& s = *impl_;
    const auto it = s.instances.find(entity);
    if (it == s.instances.end()) return;
    Instance& i = it->second;
    if (!i.stopped.empty() || !i.self.context) return;
    s.current = s.units.at(i.file).get();
    JSContext* const c = s.current->context;
    if (!s.has(entity, i, "on_net") || !s.start(entity, i)) return;
    Json plain = Json::make_object();
    std::optional<std::string> bytes;
    for (const auto& [key, value] : *event.as_object()) {
        if (key == "bytes" && value.as_string()) bytes = from_base64(*value.as_string());
        else plain.set(key, value);
    }
    const Value given(c, to_js(c, plain));
    if (bytes) JS_SetPropertyStr(c, given, "data", JS_NewArrayBufferCopy(c, reinterpret_cast<const std::uint8_t*>(bytes->data()), bytes->size()));
    const Json* peer = event.find("peer");
    s.cause = peer ? static_cast<std::uint32_t>(peer->as_uint().value_or(0)) : 0;
    (void)s.run(entity, i, "on_net", s.limits.call_steps, {given});
    s.cause = 0;
}

void Runtime::at_table(bool open, double seconds) {
    impl_->table = open;
    impl_->table_ms = seconds * 1000;
}

std::string Runtime::resting(EntityId entity) const {
    const Impl& s = *impl_;
    const auto it = s.instances.find(entity);
    if (it == s.instances.end()) return {};
    for (const auto& [name, f] : it->second.failing)
        if (s.resting(it->second, name.data())) return std::format("{} rests: {}", name, f.why);
    return {};
}

std::map<std::uint32_t, double> Runtime::take_player_ms() {
    std::map<std::uint32_t, double> out;
    for (const auto& [player, time] : std::exchange(impl_->player_time, {})) out[player] = std::chrono::duration<double, std::milli>(time).count();
    return out;
}

std::map<std::uint32_t, std::uint64_t> Runtime::take_player_work() {
    std::map<std::uint32_t, std::uint64_t> out = std::exchange(impl_->player_work, {});
    for (auto& [player, work] : out) work = (work + Impl::kStep - 1) / Impl::kStep;
    return out;
}

void Runtime::deliver() {
    Impl& s = *impl_;
    // On top of what the tick's updates may use: what was sent cannot wait for the next tick. The game's own and what
    // was sent while a player's message was handled have a limit each, and the game's own goes first: a player cannot
    // make it get lost.
    const std::uint64_t each = s.limits.tick_steps * Impl::kStep;
    std::uint64_t used[2] = {0, 0};
    bool over[2] = {false, false};
    for (int round = 0; !s.mail.empty(); ++round) {
        std::vector<Impl::Message> now = std::exchange(s.mail, {});
        const auto dropped = [&](const Impl::Message& m, std::string_view why) {
            s.host.log(LogLevel::error, std::format("{}: {} still sends \"{}\"{}; what was not delivered is dropped", why, s.host.describe(m.from), m.name,
                                                    m.to.value != 0 ? " to " + s.host.describe(m.to) : std::string(" to all")));
        };
        if (round == Impl::kRounds) return dropped(now.front(), "messages went back and forth for 8 rounds");
        std::ranges::stable_partition(now, [](const Impl::Message& m) { return m.cause == 0; });
        for (const Impl::Message& m : now) {
            const int kind = m.cause == 0 ? 0 : 1;
            if (over[kind]) continue;
            const auto give = [&](EntityId id, Instance& i) {
                s.acting = id;
                const bool there = s.host.alive(id);
                s.acting = {};
                if (!i.stopped.empty() || !i.self.context || !there || (s.frozen && !i.always)) return;
                s.current = s.units.at(i.file).get();
                Unit& unit = *s.current;
                JSContext* const c = unit.context;
                if (!s.has(id, i, "on_message") || !s.start(id, i)) return;
                Value name(c, new_string(c, m.name));
                Value data(c, to_js(c, m.data));
                Value n(c, JS_NewFloat64(c, static_cast<double>(m.from.value)));
                const Value from = s.invoke(unit.api, "entity", {n});
                s.cause = m.cause;
                (void)s.run(id, i, "on_message", s.limits.call_steps, {name, data, from});
                s.cause = 0;
            };
            const auto full = [&] {
                if (used[kind] <= each) return false;
                over[kind] = true;
                dropped(m, "the messages of one tick did too much work");
                return true;
            };
            const auto one = [&](EntityId id, Instance& i) {
                const std::uint64_t before = s.work;
                give(id, i);
                used[kind] += s.work - before;
            };
            if (full()) continue;
            if (m.to.value != 0) {
                if (const auto it = s.instances.find(m.to); it != s.instances.end()) one(it->first, it->second);
            } else {
                for (auto& [id, i] : s.instances) {
                    if (full()) break;
                    one(id, i);
                }
            }
        }
        std::erase_if(s.mail, [&](const Impl::Message& m) { return over[m.cause == 0 ? 0 : 1]; });
    }
}

std::string Runtime::stopped(EntityId entity) const {
    const auto it = impl_->instances.find(entity);
    return it == impl_->instances.end() ? std::string() : it->second.stopped;
}

std::vector<Problem> Runtime::take_problems() { return std::exchange(impl_->problems, {}); }

Result<Json> Runtime::save() {
    Impl& s = *impl_;
    const Impl::States deep(s);
    s.ended = Ended::no, s.over = Impl::Over::none;  // whatever ended in this tick, or in a save before this one, was heard of
    // A replay knows of no save and no hash that somebody asked for: they must not move where a limit cuts the next call.
    struct Turns {
        std::vector<std::pair<JSContext*, JSTurns>> all;
        ~Turns() {
            for (const auto& [context, turns] : all) JS_SetTurns(context, turns);
        }
    } as_found;
    for (const auto& [name, unit] : s.units) as_found.all.emplace_back(unit->context, JS_GetTurns(unit->context));
    Json instances = Json::make_array(), files = Json::make_array();
    for (const auto& [name, unit] : s.units) {
        s.current = unit.get();
        s.arm(s.limits.call_steps);
        const Value seed = s.invoke(unit->api, "seed", {});
        std::int32_t at = 0;
        if (seed.failed() || JS_ToInt32(unit->context, &at, seed) != 0)
            return fail(ErrorCode::internal, name + ": cannot read its random numbers: " + s.exception(name, s.limits.call_steps).message);
        files.push(Json(Json::Object{{"file", name}, {"random", std::int64_t{at}}, {"code", unit->code}}));
    }
    // Of scripts by others one limit for all of them together: a save is asked for by the host, every few seconds too.
    std::size_t room = Impl::kKept;
    s.parts = 0;
    // The lists that reading makes are not the script's: with them it may take twice as much.
    JSRuntime* const heap = s.limits.of_others ? s.shared.get() : nullptr;
    if (heap) JS_SetMemoryLimit(heap, 2 * s.limits.memory);
    struct Back {
        JSRuntime* heap;
        std::size_t memory;
        ~Back() {
            if (heap) JS_SetMemoryLimit(heap, memory);
        }
    } const back{heap, s.limits.memory};
    const std::uint64_t until = s.work + s.limits.start_steps * Impl::kStep;
    for (auto& [id, i] : s.instances) {
        Json inside = Json::make_array();
        for (const std::uint64_t other : i.inside) inside.push(other);
        Json one(Json::Object{{"entity", id.value}, {"file", i.file}, {"started", i.started}, {"inside", std::move(inside)}, {"stopped", i.stopped}});
        const auto unit = s.units.find(i.file);
        if (s.limits.of_others && s.ended != Ended::no) {
            one.set("started", false);  // the clock or the memory has ended the reading: no other of theirs begins with it anew
        } else if (unit != s.units.end() && i.self.context && i.stopped.empty()) {
            s.current = unit->second.get();
            s.arm(!s.limits.of_others ? s.limits.start_steps : until > s.work ? (until - s.work) / Impl::kStep : 0);
            const Value most(unit->second->context, s.limits.of_others ? JS_NewInt64(unit->second->context, static_cast<std::int64_t>(room)) : JS_UNDEFINED);
            const Value text = s.invoke(unit->second->api, "save", {i.self, most});
            // Of others only what they are is looked at; what they still want to do waits for their turn.
            std::optional<std::string> state;
            if (!text.failed() && (s.limits.of_others || s.finish_jobs())) state = text_of(unit->second->context, text);
            if (state && s.limits.of_others && state->size() > room) {
                Problem problem;
                problem.entity = id;
                problem.file = i.file;
                problem.message = "this.state: more than the 256 KB that all scripts of an author can keep together";
                s.problems.push_back(std::move(problem));
                one.set("started", false);
            } else if (state) {
                if (s.limits.of_others) room -= state->size();
                one.set("state", std::move(*state));
            } else {
                Problem problem = s.exception(i.file, s.limits.start_steps);
                if (!s.limits.of_others) return fail(ErrorCode::invalid_value, to_string(id) + " " + problem.message, "scripts");
                problem.entity = id;
                s.problems.push_back(std::move(problem));
                one.set("started", false);  // it must not keep the game from being saved: it begins anew
            }
        }
        instances.push(std::move(one));
    }
    s.look_at = Clock::time_point::max();
    return Json(Json::Object{{"files", std::move(files)}, {"instances", std::move(instances)}});
}

Result<void> Runtime::restore(const Json& saved) {
    Impl& s = *impl_;
    const Impl::States deep(s);
    const auto unfit = [](const std::string& why) { return fail(ErrorCode::invalid_value, "the saved scripts do not fit: " + why, "scripts"); };
    const Json* files = saved.find("files");
    const Json* instances = saved.find("instances");
    if (!files || !files->as_array() || !instances || !instances->as_array()) return unfit("not as written");
    std::map<std::string, bool> same;  // the file's code is the code that saved
    for (const Json& one : *files->as_array()) {
        const Json *file = one.find("file"), *random = one.find("random"), *code = one.find("code");
        if (!file || !file->as_string() || !random || !random->as_number() || !code || !code->as_uint()) return unfit("not as written");
        const auto unit = s.units.find(*file->as_string());
        if (unit == s.units.end()) continue;  // no entity runs it any more
        same[unit->first] = unit->second->code == *code->as_uint();
        const double at = std::clamp(*random->as_number(), -2147483648.0, 2147483647.0);
        s.current = unit->second.get();
        s.arm(s.limits.call_steps);
        const Value value(unit->second->context, JS_NewInt32(unit->second->context, static_cast<std::int32_t>(at)));
        if (s.invoke(unit->second->api, "seed", {value}).failed()) return unfit("random numbers");
    }
    for (const Json& one : *instances->as_array()) {
        const Json *entity = one.find("entity"), *file = one.find("file"), *started = one.find("started"), *inside = one.find("inside"),
                   *stopped = one.find("stopped"), *state = one.find("state");
        if (!entity || !entity->as_uint() || !file || !file->as_string() || !started || !started->as_bool() || !inside || !inside->as_array() ||
            !stopped || !stopped->as_string() || (state && !state->as_string()))
            return unfit("not as written");
        const auto it = s.instances.find(EntityId{*entity->as_uint()});
        if (it == s.instances.end()) continue;  // skipped
        // Another script there now. One by others is named after what it is made of: of the same with a newer file of the game
        // the state goes on, as with a script of the game that has been changed.
        if (it->second.file != *file->as_string()) {
            if (!s.limits.of_others) continue;
            Problem problem;
            problem.entity = it->first;
            problem.file = it->second.file;
            problem.message = "it is made of other files than when the game was saved, and goes on with what it kept";
            s.problems.push_back(std::move(problem));
        }
        Instance& i = it->second;
        i.started = *started->as_bool();
        i.inside.clear();
        for (const Json& other : *inside->as_array()) i.inside.insert(other.as_uint().value_or(0));
        if (same[i.file] || !stopped->as_string()->empty()) i.stopped = *stopped->as_string();
        const auto unit = s.units.find(i.file);
        if (!state || unit == s.units.end() || !i.self.context) continue;
        s.current = unit->second.get();
        JSContext* const c = unit->second->context;
        s.arm(s.limits.start_steps);
        const Value text(c, new_string(c, *state->as_string()));
        const Value keeps(c, JS_NewBool(c, same[i.file]));
        if (s.invoke(unit->second->api, "load", {i.self, text, keeps}).failed() || !s.finish_jobs()) {
            const std::string why = s.exception(i.file, s.limits.start_steps).message;
            if (!s.limits.of_others) return unfit(why);
            i.started = false;
        }
    }
    s.look_at = Clock::time_point::max();
    return {};
}

}  // namespace aether::script
