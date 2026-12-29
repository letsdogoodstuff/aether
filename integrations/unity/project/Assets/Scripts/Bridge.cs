using System.Collections.Generic;
using UnityEngine;

// Hands Unity's scene to Aether: whatever mesh renderers, lights and camera there are, read from Unity's own components.
public class Bridge
{
    readonly List<(Transform at, MeshRenderer renderer, uint mesh, int parts)> things = new();
    readonly List<Light> lights = new();
    Native.Instance[] instances;
    Native.Surface[] surfaces;
    Native.Lamp[] lamps;

    public void Collect()
    {
        // A new native session has its own mesh IDs, even if the Unity scene survived the restart.
        things.Clear();
        lights.Clear();
        var known = new Dictionary<Mesh, uint>();
        int count = 0;
        foreach (var renderer in Object.FindObjectsByType<MeshRenderer>())
        {
            var mesh = renderer.GetComponent<MeshFilter>().sharedMesh;
            if (!known.TryGetValue(mesh, out var id))
            {
                int added = Native.AddMesh(mesh);
                if (added < 0) { Debug.LogError(Native.Problem); continue; }
                known[mesh] = id = (uint)added;
            }
            things.Add((renderer.transform, renderer, id, mesh.subMeshCount));
            count += mesh.subMeshCount;
        }
        lights.AddRange(Object.FindObjectsByType<Light>());
        instances = new Native.Instance[count];
        surfaces = new Native.Surface[count];
        lamps = new Native.Lamp[lights.Count];
    }

    static readonly int BaseColor = Shader.PropertyToID("_BaseColor"), Metallic = Shader.PropertyToID("_Metallic"), Smoothness = Shader.PropertyToID("_Smoothness"),
                        Emission = Shader.PropertyToID("_EmissionColor");
    static Vector3 Linear(Color c) { c = c.linear; return new Vector3(c.r, c.g, c.b); }

    public void Frame(ulong number, Camera camera, bool cut)
    {
        int n = 0;
        for (int i = 0; i < things.Count; ++i)
        {
            var (at, renderer, mesh, parts) = things[i];
            var materials = renderer.sharedMaterials;
            for (int part = 0; part < parts; ++part, ++n)
            {
                var m = materials[Mathf.Min(part, materials.Length - 1)];
                surfaces[n] = new Native.Surface { baseColor = Linear(m.GetColor(BaseColor)), metallic = m.GetFloat(Metallic), smoothness = m.GetFloat(Smoothness),
                                                   emission = m.IsKeywordEnabled("_EMISSION") ? Linear(m.GetColor(Emission)) : Vector3.zero };
                instances[n] = new Native.Instance { localToWorld = at.localToWorldMatrix, entity = (ulong)i + 1, mesh = mesh, part = (uint)part, surface = (uint)n,
                                                     castsShadows = renderer.shadowCastingMode == UnityEngine.Rendering.ShadowCastingMode.Off ? 0u : 1u };
            }
        }
        for (int i = 0; i < lights.Count; ++i)
        {
            var l = lights[i];
            lamps[i] = new Native.Lamp { localToWorld = l.transform.localToWorldMatrix, entity = (ulong)(things.Count + i) + 1, type = l.type == LightType.Directional ? 0u : l.type == LightType.Point ? 1u : 2u,
                                         castsShadows = l.shadows == LightShadows.None ? 0u : 1u, color = Linear(l.color) * l.intensity, range = l.range, innerAngle = l.innerSpotAngle, outerAngle = l.spotAngle,
                                         radius = l.shapeRadius };
        }
        var view = new Native.View { localToWorld = camera.transform.localToWorldMatrix, fovY = camera.fieldOfView, near = camera.nearClipPlane, far = camera.farClipPlane, sky = Linear(camera.backgroundColor),
                                     seconds = Time.unscaledDeltaTime, cut = cut ? 1u : 0u };
        Native.Frame(number, view, instances, n, lamps, lights.Count, surfaces, n);
    }
}
