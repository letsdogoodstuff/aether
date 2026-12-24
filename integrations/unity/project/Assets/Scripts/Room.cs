using System.Collections.Generic;
using System.Globalization;
using System.IO;
using UnityEngine;
using UnityEngine.Rendering;
using UnityEngine.Rendering.Universal;

// Builds the test room from room.txt as ordinary game objects, so that plain URP and Aether get the same scene.
public class Room : MonoBehaviour
{
    public Mesh cube, sphere;
    public Material lit, emissive;  // both, so that the build has both variants

    class Mover { public Transform what; public Vector3 at; public float reach, still; }
    readonly List<Mover> movers = new();
    ReflectionProbe probe;
    public Camera Eye { get; private set; }

    // The file has linear colours. Unity's materials and lights take them in sRGB.
    static Color Shown(Vector3 v) => new Color(v.x, v.y, v.z).gamma;

    public void Build(string path)
    {
        foreach (var line in File.ReadAllLines(path))
        {
            var words = line.Split(' ', System.StringSplitOptions.RemoveEmptyEntries);
            if (words.Length < 2 || words[0].StartsWith("#")) continue;
            var values = new Dictionary<string, float[]>();
            for (int i = 2; i < words.Length; ++i)
            {
                var pair = words[i].Split('=');
                values[pair[0]] = System.Array.ConvertAll(pair[1].Split(','), s => float.Parse(s, CultureInfo.InvariantCulture));
            }
            float One(string key, float otherwise) => values.TryGetValue(key, out var v) ? v[0] : otherwise;
            Vector3 Three(string key, Vector3 otherwise) => values.TryGetValue(key, out var v) ? new Vector3(v[0], v[1], v[2]) : otherwise;

            var thing = new GameObject(words[1]);
            thing.transform.SetPositionAndRotation(Three("pos", Vector3.zero), Quaternion.Euler(Three("euler", Vector3.zero)));
            thing.transform.localScale = Three("size", Vector3.one);
            switch (words[0])
            {
                case "box":
                case "sphere":
                    thing.AddComponent<MeshFilter>().sharedMesh = words[0] == "box" ? cube : sphere;
                    var emit = Three("emit", Vector3.zero);
                    var material = new Material(emit.sqrMagnitude > 0 ? emissive : lit) { name = words[1] };
                    material.SetColor("_BaseColor", Shown(Three("color", Vector3.zero)));
                    material.SetFloat("_Metallic", One("metal", 0));
                    material.SetFloat("_Smoothness", One("smooth", 0.2f));
                    if (emit.sqrMagnitude > 0) material.SetColor("_EmissionColor", Shown(emit));  // HDR: a value above 1 stays one
                    thing.AddComponent<MeshRenderer>().sharedMaterial = material;
                    if (values.ContainsKey("move")) movers.Add(new Mover { what = thing.transform, at = thing.transform.position, reach = One("move", 0), still = One("still", 0) });
                    break;
                case "sun":
                case "lamp":
                    var light = thing.AddComponent<Light>();
                    light.type = words[0] == "sun" ? LightType.Directional : LightType.Point;
                    light.color = Shown(Three("color", Vector3.one));
                    light.intensity = One("power", 1);
                    light.range = One("range", 10);
                    light.shadows = LightShadows.Soft;
                    light.shapeRadius = One("radius", 0);
                    break;
                case "camera":
                    Eye = thing.AddComponent<Camera>();
                    Eye.fieldOfView = One("fov", 60);
                    Eye.nearClipPlane = 0.05f;
                    Eye.farClipPlane = 100;
                    Eye.clearFlags = CameraClearFlags.SolidColor;
                    thing.AddComponent<UniversalAdditionalCameraData>();
                    break;
                case "sky":
                    RenderSettings.ambientMode = AmbientMode.Flat;
                    RenderSettings.ambientLight = Shown(Three("ambient", Vector3.zero));
                    sky = Three("color", Vector3.zero);
                    break;
            }
        }
        Eye.backgroundColor = Shown(sky);
        RenderSettings.skybox = null;
        RenderSettings.fog = false;
        probe = new GameObject("probe").AddComponent<ReflectionProbe>();
        probe.transform.position = new Vector3(0, 1.5f, 3);
        probe.size = new Vector3(6, 3, 6);
        probe.boxProjection = true;
        probe.mode = ReflectionProbeMode.Realtime;
        probe.refreshMode = ReflectionProbeRefreshMode.ViaScripting;
        probe.resolution = 256;
        probe.gameObject.SetActive(false);
    }
    Vector3 sky;
    public Vector3 Sky => sky;

    public void UseProbe(bool on)
    {
        probe.gameObject.SetActive(on);
        if (on) probe.RenderProbe();
    }

    public void Pose(bool moves, float seconds)
    {
        foreach (var m in movers) m.what.position = m.at + Vector3.right * (m.reach * Mathf.Sin((moves ? seconds : m.still) * 1.5f));
    }
}
