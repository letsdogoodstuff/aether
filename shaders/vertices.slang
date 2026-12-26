// Where the vertices of what is drawn lie: as they came with their mesh, or as skin.slang has placed them for a figure.
module vertices;
import common;

public struct MeshVertices
{
    public StructuredBuffer<float> positions;   // 3 per vertex
    public StructuredBuffer<float> attributes;  // 9 per vertex: normal, uv, tangent
    public StructuredBuffer<uint> posed;        // words, see posed_* below
    public StructuredBuffer<uint> colors;       // vertex colours of the meshes that have some, see pack_colors() in rt_scene.h

    float3 fetch(StructuredBuffer<float> from, uint at) { return float3(from[at], from[at + 1], from[at + 2]); }
    float3 fetch(StructuredBuffer<uint> from, uint at) { return asfloat(uint3(from[at], from[at + 1], from[at + 2])); }

    public float3 position(Instance n, uint vertex)
    {
        if (n.posed_count != 0) return fetch(posed, n.posed + vertex * 3);
        return fetch(positions, (n.base_vertex + vertex) * 3);
    }
    // Where it was in the object, when the picture before was drawn.
    public float3 previous(Instance n, uint vertex, float3 position)
    {
        return n.posed_count != 0 ? fetch(posed, n.posed + posed_previous(n.posed_count) + vertex * 3) : position;
    }
    public float2 uv(Instance n, uint vertex)
    {
        uint at = (n.base_vertex + vertex) * 9 + 3;
        return float2(attributes[at], attributes[at + 1]);
    }
    // Linear; 1 for a mesh without. A figure's vertices keep theirs.
    public float4 color(Instance n, uint vertex)
    {
        if (n.color == 0) return 1;
        if ((n.color & 1) != 0)
        {
            uint at = n.color >> 31 != 0 ? ((n.color & 0x7FFFFFFF) >> 1) + vertex * 4 : (n.color >> 1) + vertex * 2;
            uint a = colors[at], b = colors[at + 1];
            return float4(a & 0xFFFF, a >> 16, b & 0xFFFF, b >> 16) / 65535.0;
        }
        uint v = colors[(n.color >> 1) + vertex];
        return float4(v & 0xFF, v >> 8 & 0xFF, v >> 16 & 0xFF, v >> 24) / 255.0;
    }
    // How much of each of up to eight layers of ground, of a mesh that says: its colours are then 16-bit, with these after
    // them, a byte each, and Instance::color has its highest bit set. All 0: none said.
    public void weights(Instance n, uint vertex, out float4 first, out float4 second)
    {
        first = 0;
        second = 0;
        if (n.color >> 31 == 0) return;
        uint at = ((n.color & 0x7FFFFFFF) >> 1) + vertex * 4 + 2;
        uint a = colors[at], b = colors[at + 1];
        first = float4(a & 0xFF, a >> 8 & 0xFF, a >> 16 & 0xFF, a >> 24) / 255.0;
        second = float4(b & 0xFF, b >> 8 & 0xFF, b >> 16 & 0xFF, b >> 24) / 255.0;
    }
    public float3 normal(Instance n, uint vertex)
    {
        if (n.posed_count != 0) return unpack_normal(posed[n.posed + posed_attributes(n.posed_count) + vertex * 3]);
        return fetch(attributes, (n.base_vertex + vertex) * 9);
    }
    // w: sign of the bitangent. 0 for a mesh without tangents.
    public float4 tangent(Instance n, uint vertex)
    {
        if (n.posed_count != 0) return unpack_tangent(posed[n.posed + posed_tangents(n.posed_count) + vertex]);
        uint at = (n.base_vertex + vertex) * 9 + 5;
        return float4(fetch(attributes, at), attributes[at + 3]);
    }
}

// The vertices of one mesh in one pose, `count` of them, as words from Instance::posed on: positions (3 each), positions in the
// picture before (3), packed normal and uv (3, as rt_scene.slang reads them), packed tangents (1).
public uint posed_previous(uint count) { return count * 3; }
public uint posed_attributes(uint count) { return count * 6; }
public uint posed_tangents(uint count) { return count * 9; }

// Direction as pack_normal() has it, but for the last bit, which says that the bitangent is turned round. 0: there is none.
public uint pack_tangent(float3 t, float sign) { return (pack_normal(t) & 0xFFFEFFFF) | (sign < 0 ? 0x10000 : 0); }
public float4 unpack_tangent(uint v) { return v == 0 ? 0 : float4(unpack_normal(v), (v & 0x10000) != 0 ? -1 : 1); }
