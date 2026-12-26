/* The border between the engine and a game's C++: plain C, versioned, no exceptions across it.
   Games include aether/game.h, which puts C++ over this. A change here raises AETHER_GAME_ABI. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#define AETHER_GAME_ABI 5

#define AETHER_MAX_LIGHTS 256 /* that are shown at once; the renderer's own number (commands_render.cpp compares the two) */

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { const char* data; size_t size; } AetherText;
typedef struct { float position[3]; float rotation[4]; float scale[3]; } AetherTransform;
typedef struct { float velocity[3], angular[3]; int32_t on_ground; } AetherMotion;
typedef struct { float x, y; int32_t held, was_held; } AetherAction;
typedef struct {
    float x, y, aspect, wheel, height;
    uint8_t held, before, over_ui, has_ray;
    float origin[3], direction[3];
} AetherPointer;
enum { AETHER_FLOAT32, AETHER_UINT32 };
typedef struct { AetherText name; const void* values; size_t count; int32_t type; } AetherArray; /* a typed array of a command: mesh.set */

/* What a command, a script or the engine gives the game: read only, alive for the call that hands it over. */
typedef struct AetherValue AetherValue;
/* What the game gives back, written member by member; a key is empty in an array and for the value itself. */
typedef struct AetherOut AetherOut;

enum { AETHER_NULL, AETHER_BOOL, AETHER_NUMBER, AETHER_STRING, AETHER_ARRAY, AETHER_OBJECT };

/* A field of a kept type that is flat, named so that it can be carried over when the type changes. */
typedef struct { const char* name; size_t offset, size; uint64_t type; } AetherField;
typedef struct AetherBytes AetherBytes; /* where save() writes */
typedef struct {
    size_t size, align;
    const char* name;          /* as the compiler calls the type */
    int32_t polymorphic;
    void (*construct)(void*);
    void (*destroy)(void*);
    const AetherField* fields; /* null if none were listed */
    size_t field_count;
    void (*save)(const void* object, AetherBytes* into);          /* null if the type has none */
    int (*load)(void* object, const uint8_t* bytes, size_t size);  /* likewise; 0: it could not */
    const char* unit; /* the source file that asks: its headers are the ones that count */
} AetherType;

typedef struct { int32_t off; uint32_t errors; double ms, memory_mb; } AetherAuthorStatus;

typedef struct {
    uint32_t abi, size;
    void* engine;
    void (*log)(void* engine, int level, AetherText message); /* 0 info, 1 warning, 2 error */

    uint64_t (*find)(void* engine, AetherText path_or_id); /* 0: none */
    int (*alive)(void* engine, uint64_t entity);
    /* Entities that have all the components, ascending. Returns how many; writes at most `capacity`. */
    size_t (*query)(void* engine, const AetherText* components, size_t count, uint64_t* out, size_t capacity);
    /* One Transform for each entity; `done[i]` (if given) says whether there was one. Returns how many there were. */
    size_t (*get_transforms)(void* engine, const uint64_t* entities, size_t count, AetherTransform* out, uint8_t* done);
    size_t (*set_transforms)(void* engine, const uint64_t* entities, size_t count, const AetherTransform* in, uint8_t* done);
    /* A field of a component by name. Numbers, booleans and vectors in `out` (up to 4); 0: no such thing. */
    int (*get_field)(void* engine, uint64_t entity, AetherText component, AetherText field, float out[4]);
    int (*set_field)(void* engine, uint64_t entity, AetherText component, AetherText field, const float* values, size_t count);
    int (*get_text)(void* engine, uint64_t entity, AetherText component, AetherText field, void (*answer)(void* user, AetherText), void* user);
    int (*set_text)(void* engine, uint64_t entity, AetherText component, AetherText field, AetherText value);

    /* A command of the engine, as scripts call it. `json` is its arguments ("" for none). `answer` gets the result, or
       on failure (0) the error's message. */
    int (*call)(void* engine, AetherText command, AetherText json, const AetherArray* arrays, size_t count,
                void (*answer)(void* user, AetherText), void* user);

    int (*action)(void* engine, AetherText name, AetherAction* out); /* 0: no such action */
    int (*pointer)(void* engine, AetherPointer* out);               /* 0: there is none */
    double (*time)(void* engine);
    uint64_t (*tick)(void* engine);

    /* The object kept under `name`, made and kept by the engine; `fresh` is set when it has just been constructed. */
    void* (*keep)(void* engine, AetherText name, const AetherType* type, int32_t* fresh);
    void (*write_bytes)(AetherBytes* into, const void* data, size_t size);

    int (*kind)(const AetherValue* value);
    double (*number)(const AetherValue* value);
    AetherText (*string)(const AetherValue* value);
    size_t (*count)(const AetherValue* value);
    const AetherValue* (*at)(const AetherValue* value, size_t index);
    const AetherValue* (*member)(const AetherValue* value, AetherText key); /* null: none */
    void (*out_value)(AetherOut* out, AetherText key, int kind, double number, AetherText string);
    void (*out_end)(AetherOut* out); /* ends the array or object that out_value began */

    /* Tell the script of an entity (its on_message). */
    void (*emit)(void* engine, uint64_t entity, AetherText name, const AetherValue* value);

    /* A message to a player of the table, or from a player to the host; `to` 0: all. 0: nobody by that number. */
    int (*send)(void* engine, uint32_t to, const void* data, size_t size, int bytes);
    /* run(user, begin, end) over [0, count) on the engine's workers and the caller; returns when all of it is done.
       Meanwhile the engine only answers what reads: alive, get_transforms, get_field, get_text, time, tick, log. */
    void (*parallel)(void* engine, size_t count, size_t grain, void (*run)(void* user, size_t begin, size_t end), void* user);
    /* work(user) on a worker; done(user, 1) on the game's thread `ticks` ticks of the game from now, which waits for
       the work if it must. done(user, 0): it will not be wanted; only free what `user` is. */
    void (*later)(void* engine, uint32_t ticks, void (*work)(void* user), void (*done)(void* user, int wanted), void* user);
    /* A file of the project as text, read once: 0 and the reason if it cannot be. */
    int (*text)(void* engine, AetherText path, void (*answer)(void* user, AetherText), void* user);
    /* A model into the running world, under `parent` (0: a root), at `at` if given; 0 and the reason if it cannot be. */
    uint64_t (*instantiate)(void* engine, AetherText asset, uint64_t parent, AetherText name, const AetherTransform* at,
                            void (*answer)(void* user, AetherText), void* user);
    /* A snapshot of the run at the end of this tick: after a move, a door, a roll; see the guard. */
    void (*checkpoint)(void* engine);
    /* Scripts by others than the game's makers: a player's, or an AI's. JavaScript. `author` is who it is, for a player
       AetherNetEvent.who; `name` is only shown, and may be empty. 0 and the reason if it cannot be. `entity` 0 for unload: all of the author's. `area`: x, y, width, height, 0 to 1; null: none. */
    int (*author_load)(void* engine, AetherText author, AetherText name, uint64_t entity, AetherText source, void (*answer)(void* user, AetherText), void* user);
    int (*author_file)(void* engine, AetherText author, AetherText name, AetherText source, void (*answer)(void* user, AetherText), void* user);
    int (*author_unload)(void* engine, AetherText author, uint64_t entity);
    int (*author_send)(void* engine, AetherText author, uint64_t entity, AetherText name, void (*write)(void* user, AetherOut* data), void* user);
    int (*author_area)(void* engine, AetherText author, const float* area);
    int (*author_off)(void* engine, AetherText author, int off);
    void (*author_status)(void* engine, AetherText author, AetherAuthorStatus* out);
    int (*author_release)(void* engine, AetherText path, void (*answer)(void* user, AetherText), void* user);
    int (*author_budget)(void* engine, uint32_t each, uint32_t all);
    /* How the entity's body moves now: m/s and rad/s in world space. 0: it has none. */
    int (*motion)(void* engine, uint64_t entity, AetherMotion* out);
    /* A model of the project to be read beside the game. Returns at once; 1: it is there or on its way, 0 and the reason if
       it cannot be. */
    int (*prefetch)(void* engine, AetherText path, void (*answer)(void* user, AetherText), void* user);
} AetherHost;

typedef struct {
    AetherText kind, name, value_text; /* "click", "change", "submit", "back", "drag", "hover" */
    double value_number;
    uint64_t entity;                   /* whose screen */
    const AetherValue* all;            /* everything it says, as on_ui of a script gets it */
} AetherUiEvent;

/* What happened at the network table: hosting, joined, join, leave, message, lost, failed, back, in this order
   from 0. */
typedef struct {
    int32_t type, bytes; /* bytes: `data` was sent as bytes, not text */
    uint32_t peer;
    AetherText name, reason, data;
    AetherText who, table; /* NetEvent in game.h */
} AetherNetEvent;

/* What a script by somebody else sent with game.send. */
typedef struct { AetherText author, name; uint64_t entity; const AetherValue* data; } AetherAuthorMessage;

typedef struct {
    void* game;
    void (*tick)(void* game, float dt);                                     /* null: none */
    void (*ui)(void* game, const AetherUiEvent* event);                     /* null: none */
    int (*call)(void* game, AetherText name, const AetherValue* args, AetherOut* out); /* 0: no such function; -1: it threw, out says what */
    int (*view)(void* game, AetherOut* out);                                /* what menus may see; 0: nothing */
    void (*names)(void* game, AetherOut* out);                              /* the functions, for messages */
    void (*net)(void* game, const AetherNetEvent* event);                   /* null: none */
    void (*restored)(void* game);                                           /* a snapshot has been put back; null: none */
    void (*author)(void* game, const AetherAuthorMessage* message);         /* null: none */
    /* Frees all that this registration made. Called once nothing of it can run any more; `game` is gone afterwards. */
    void (*release)(void* game);
} AetherModule;

/* The two symbols of a game's library, aether_game_abi and aether_game_load. The first says the AETHER_GAME_ABI that it was
   built with: another one, or a library without it (4 and before), is refused, and nothing else of it is called. */
typedef uint32_t (*AetherGameAbi)(void);
/* 0: it refuses, or it failed. */
typedef int (*AetherGameLoad)(const AetherHost* host, AetherModule* out);

#ifdef __cplusplus
}
#endif
