using System;
using System.Runtime.InteropServices;
using UnityEngine;

// The interface of aether_unity.h.
public static class Native
{
    const string Library = "aether_unity";
    public const int Begin = 1, End = 2;

    [StructLayout(LayoutKind.Sequential)]
    public struct Surface { public Vector3 baseColor; public float metallic, smoothness; public Vector3 emission; }

    [StructLayout(LayoutKind.Sequential)]
    public struct Instance { public Matrix4x4 localToWorld; public ulong entity; public uint mesh, part, surface, castsShadows; }

    [StructLayout(LayoutKind.Sequential)]
    public struct Lamp
    {
        public Matrix4x4 localToWorld; public ulong entity; public uint type, castsShadows;
        public Vector3 color; public float range, innerAngle, outerAngle, radius;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct View { public Matrix4x4 localToWorld; public float fovY, near, far; public Vector3 sky; public float seconds; public uint cut; }

    [StructLayout(LayoutKind.Sequential)]
    public struct Options { public uint work, events, split, verify, loops, radiance; public float resolutionScale; public uint look; public float exposure; }

    // Lighting style is independent of Options.look (tone mapping) and Options.radiance (rendering path).
    // Get DefaultStyle before editing. The two RGB triplets are linear multipliers.
    [StructLayout(LayoutKind.Sequential)]
    public struct Style
    {
        public uint enabled, bands;
        public Vector3 shadowColor;
        public float shadowStrength, bounceSaturation, bounceStrength, highlightSoftness;
        public Vector3 hazeColor;
        public float haze, reflectionDetail, spill;
    }

    static readonly uint StyleBytes = (uint)Marshal.SizeOf<Style>();
    [DllImport(Library)] static extern int aether_style_defaults_v1(out Style value, uint bytes);
    [DllImport(Library)] static extern int aether_set_style_v1(in Style value, uint bytes);
    [DllImport(Library)] static extern int aether_start(string shaders, uint width, uint height);
    [DllImport(Library)] static extern IntPtr aether_problem();
    [DllImport(Library)] static extern IntPtr aether_about();
    [DllImport(Library)] static extern IntPtr aether_ring_texture(uint index);
    [DllImport(Library)] static extern void aether_stop();
    [DllImport(Library)] static extern uint aether_ring_size();
    [DllImport(Library)] static extern void aether_set_options(in Options options);
    [DllImport(Library)] static extern IntPtr aether_event();
    [DllImport(Library)] static extern int aether_write_times(string path);
    [DllImport(Library)] static extern unsafe int aether_add_mesh(string name, Vector3* positions, Vector3* normals, uint vertices, int* indices, uint indexCount, uint* parts, uint partCount);
    [DllImport(Library)] static extern unsafe void aether_frame(ulong number, in View view, Instance* instances, uint instanceCount, Lamp* lamps, uint lampCount, Surface* surfaces, uint surfaceCount);

    public static bool Start(string shaders, int width, int height) => aether_start(shaders, (uint)width, (uint)height) != 0;
    public static void Stop() => aether_stop();
    public static string Problem => Marshal.PtrToStringUTF8(aether_problem());
    public static string About => Marshal.PtrToStringUTF8(aether_about());
    public static uint RingSize => aether_ring_size();
    public static IntPtr RingTexture(uint index) => aether_ring_texture(index);
    public static void Set(in Options options) => aether_set_options(options);
    public static Style DefaultStyle => aether_style_defaults_v1(out var value, StyleBytes) != 0
        ? value : throw new InvalidOperationException("Aether style layout differs between the native library and C#.");
    // Match Godot's automatic selection. Recompute on quality changes before applying any explicit overrides.
    public static Style Stylized(float resolutionScale)
    {
        var style = DefaultStyle;
        style.enabled = 1;
        style.reflectionDetail = resolutionScale >= 0.999f ? 0.46f : 0;
        return style;
    }
    public static bool SetStyle(in Style value) => aether_set_style_v1(value, StyleBytes) != 0;
    public static IntPtr Event => aether_event();
    public static bool WriteTimes(string path) => aether_write_times(path) != 0;

    public static unsafe int AddMesh(Mesh mesh)
    {
        var positions = mesh.vertices;
        var normals = mesh.normals;
        var indices = mesh.triangles;
        var parts = new uint[mesh.subMeshCount * 2];
        for (int i = 0; i < mesh.subMeshCount; ++i)
        {
            var part = mesh.GetSubMesh(i);
            parts[i * 2] = (uint)part.indexStart;
            parts[i * 2 + 1] = (uint)part.indexCount;
        }
        fixed (Vector3* p = positions) fixed (Vector3* n = normals) fixed (int* i = indices) fixed (uint* s = parts)
            return aether_add_mesh(mesh.name, p, n, (uint)positions.Length, i, (uint)indices.Length, s, (uint)mesh.subMeshCount);
    }

    public static unsafe void Frame(ulong number, in View view, Instance[] instances, int instanceCount, Lamp[] lamps, int lampCount, Surface[] surfaces, int surfaceCount)
    {
        fixed (Instance* i = instances) fixed (Lamp* l = lamps) fixed (Surface* s = surfaces)
            aether_frame(number, view, i, (uint)instanceCount, l, (uint)lampCount, s, (uint)surfaceCount);
    }
}
