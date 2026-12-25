#pragma once

// SkyLight.cloud_cover is the share of the sky that clouds cover, as level ground sees it. The shape of the clouds is set by a level instead
// (shaders/cloud_layer.slang): up to 1 it is where the map of cover begins to count, and above 1 it fills the holes that are left in the heaps.
// The table between both was computed from that shape: docs/research/clouds.md, "The setting is the share".
namespace aether::scene {

float cloud_level(float share);  // share: 0 to 1, what lies outside counts as the nearer end
float cloud_share(float level);  // the other way. SkyLight.clouds of older scene files was the level, 0 to 1

}  // namespace aether::scene
