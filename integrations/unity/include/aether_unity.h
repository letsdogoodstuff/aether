#pragma once

// What Unity's scripts call. Everything is in Unity's terms: left-handed, +Z forward, clockwise triangles, linear colours, and light
// intensities as URP has them (a white surface facing a light of intensity 1 has radiance 1).

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { float m[16]; } AetherMatrix;  // column-major, as UnityEngine.Matrix4x4 lies in memory

typedef struct {
    float base_color[3];
    float metallic;
    float smoothness;
    float emission[3];
} AetherSurface;

typedef struct {
    AetherMatrix local_to_world;
    uint64_t entity;  // the same number for the same renderer in every frame, not 0
    uint32_t mesh;    // from aether_add_mesh
    uint32_t part;    // submesh
    uint32_t surface;
    uint32_t casts_shadows;
} AetherInstance;

typedef struct {
    AetherMatrix local_to_world;
    uint64_t entity;
    uint32_t type;  // 0 directional, 1 point, 2 spot
    uint32_t casts_shadows;
    float color[3];  // times intensity
    float range;
    float inner_angle, outer_angle;  // whole angles in degrees
    float radius;                    // metres; directional: half the angular diameter in radians
} AetherLamp;

typedef struct {
    AetherMatrix local_to_world;
    float fov_y;  // degrees
    float near_plane, far_plane;
    float sky[3];
    float seconds;  // since the frame before
    uint32_t cut;
} AetherView;

typedef struct {
    uint32_t work;      // 0: nothing is drawn, only times are taken; 1: the handover test; 2: the scene
    uint32_t events;    // 0: nothing keeps the two queues in order (a control that must fail)
    uint32_t split;     // 1: Unity's commands so far go into a buffer of their own, so that they can run beside ours
    uint32_t verify;    // 1: read back what Unity's queue finds in the texture (handover test)
    uint32_t loops;     // handover test: how much work a pixel is
    uint32_t radiance;  // 0: fast mode
    float resolution_scale;
    uint32_t look;      // 0: linear and without a lens, as URP without post-processing; 1: Aether's own defaults
    float exposure;     // the picture is multiplied by this
} AetherOptions;

// Kept separate from AetherOptions so an existing player can call a newer plug-in without changing its ABI.
// Start from aether_style_defaults_v1. Both colours are linear RGB multipliers in [0,2].
typedef struct {
    uint32_t enabled;       // 0 realistic (default), 1 stylized
    uint32_t bands;         // 2..8
    float shadow_color[3];
    float shadow_strength;  // 0..1
    float bounce_saturation, bounce_strength;  // 0..2
    float highlight_softness;  // 0..1
    float haze_color[3];
    float haze, reflection_detail;  // 0..1
    float spill;  // 0..3
} AetherStyleV1;

// Both return zero for a bad pointer or size. Invalid values leave the last accepted style unchanged.
// The next aether_frame receives this style. An already queued frame keeps its own settings.
int32_t aether_style_defaults_v1(AetherStyleV1* out, uint32_t bytes);
int32_t aether_set_style_v1(const AetherStyleV1* style, uint32_t bytes);

// Creates the device, the renderer and the ring of textures. Returns 0 and leaves a message in aether_problem if it fails.
int32_t aether_start(const char* shader_directory, uint32_t width, uint32_t height);
// Disable render callbacks first. A new session needs fresh ring handles, meshes, options and style.
void aether_stop(void);
const char* aether_problem(void);  // the last error, empty if there was none
const char* aether_about(void);    // the devices, and whether both sides have the same one

uint32_t aether_ring_size(void);
void* aether_ring_texture(uint32_t index);  // id<MTLTexture>, sRGB view

void aether_set_options(const AetherOptions* options);
// `parts` holds first index and count of each submesh.
int32_t aether_add_mesh(const char* name, const float* positions, const float* normals, uint32_t vertices, const uint32_t* indices, uint32_t index_count,
                        const uint32_t* parts, uint32_t part_count);
// On the main thread, once per frame. The render thread draws it when the event with this number comes.
void aether_frame(uint64_t number, const AetherView* view, const AetherInstance* instances, uint32_t instance_count, const AetherLamp* lamps, uint32_t lamp_count,
                  const AetherSurface* surfaces, uint32_t surface_count);

// For CommandBuffer.IssuePluginEventAndData. The data is the number of the frame.
enum { AETHER_BEGIN = 1, AETHER_END = 2 };
typedef void (*AetherEvent)(int event, void* data);
AetherEvent aether_event(void);

// Times of all frames since the last call, as CSV, once the GPU is done with them.
int32_t aether_write_times(const char* path);

#ifdef __cplusplus
}
#endif
