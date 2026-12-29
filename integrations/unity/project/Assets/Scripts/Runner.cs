using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Text;
using UnityEngine;
using UnityEngine.Experimental.Rendering;
using UnityEngine.Rendering;
using UnityEngine.Rendering.Universal;
using UnityEngine.UI;
using Debug = UnityEngine.Debug;

// Goes through the phases of a text file and writes times and pictures:  name mode=aether|urp|blank|load key=number...
public class Runner : MonoBehaviour
{
    public Room room;
    public Text label;

    static string Argument(string name)
    {
        var all = Environment.GetCommandLineArgs();
        int at = Array.IndexOf(all, name);
        return at >= 0 && at + 1 < all.Length ? all[at + 1] : null;
    }

    readonly Bridge bridge = new();
    RoomCapture capture;
    ulong number;
    bool feeds, moves = true, cut;
    float begun;
    double handed;
    readonly Stopwatch watch = new();
    readonly StringBuilder rows = new();
    readonly FrameTiming[] timing = new FrameTiming[1];
    bool keeps;

    bool StartSession(bool offscreen)
    {
        if (!Native.Start(Argument("-shaders"), 1920, 1080)) { Debug.LogError("RUN start: " + Native.Problem); Application.Quit(1); return false; }
        Debug.Log("RUN " + Native.About);
        if (offscreen) RoomCapture.CheckStyle();
        AetherFeature.Ring = new RTHandle[Native.RingSize];
        for (uint i = 0; i < Native.RingSize; ++i)
        {
            var texture = Texture2D.CreateExternalTexture(1920, 1080, TextureFormat.BGRA32, false, false, Native.RingTexture(i));
            texture.filterMode = FilterMode.Point;
            AetherFeature.Ring[i] = RTHandles.Alloc(texture);
        }
        bridge.Collect();
        AetherFeature.Marks = true;
        return true;
    }

    IEnumerator EndSession()
    {
        AetherFeature.Marks = AetherFeature.Shows = feeds = false;
        for (int i = 0; i < 5; ++i) yield return null;
        foreach (var handle in AetherFeature.Ring)
        {
            var texture = handle.externalTexture;
            handle.Release();
            Destroy(texture);
        }
        AetherFeature.Ring = null;
        yield return null;
        Native.Stop();
    }

    IEnumerator Start()
    {
        bool offscreen = Array.IndexOf(Environment.GetCommandLineArgs(), "-aether-offscreen") >= 0;
        if (offscreen && (!Application.isBatchMode || SystemInfo.graphicsDeviceType != GraphicsDeviceType.Metal))
        {
            Debug.LogError("RUN offscreen needs a batch player with Metal enabled");
            Application.Quit(1);
            yield break;
        }
        if (offscreen) Application.logMessageReceived += (_, _, kind) =>
        {
            if (kind is LogType.Exception or LogType.Assert or LogType.Error) Application.Quit(1);
        };
        QualitySettings.vSyncCount = 0;
        Application.targetFrameRate = -1;
        string to = Argument("-out");
        room.Build(Argument("-room"));
        if (offscreen) capture = new RoomCapture(room.Eye);
        if (!offscreen && (Screen.width != 1920 || Screen.height != 1080)) Screen.SetResolution(1920, 1080, FullScreenMode.Windowed);
        yield return null;
        yield return null;
        Debug.Log($"RUN screen {Screen.width}x{Screen.height}, {SystemInfo.graphicsDeviceVersion}, threads {SystemInfo.renderingThreadingMode}, {SystemInfo.graphicsDeviceName}, refresh {Screen.currentResolution.refreshRateRatio.value:F1}");
        if (!StartSession(offscreen)) yield break;

        foreach (var line in File.ReadAllLines(Argument("-plan")))
        {
            var words = line.Split(' ', StringSplitOptions.RemoveEmptyEntries);
            if (words.Length < 2 || words[0].StartsWith("#")) continue;
            string name = words[0], mode = "urp";
            var with = new Dictionary<string, float>();
            for (int i = 1; i < words.Length; ++i)
            {
                var pair = words[i].Split('=');
                if (pair[0] == "mode") mode = pair[1];
                else with[pair[0]] = float.Parse(pair[1], CultureInfo.InvariantCulture);
            }
            float Get(string key, float otherwise) => with.TryGetValue(key, out var v) ? v : otherwise;
            uint Whole(string key, float otherwise) => (uint)Get(key, otherwise);

            if (Get("restart", 0) != 0)
            {
                yield return EndSession();
                if (!StartSession(offscreen)) yield break;
                Debug.Log("RUN renderer restarted");
            }

            bool ours = mode is "aether" or "load" or "blank";
            float scale = Get("scale", 1);
            uint stylized = Whole("stylized", 0);
            var style = stylized == 0 ? Native.DefaultStyle : Native.Stylized(scale);
            Vector3 Color3(string key, Vector3 color) => new(Get(key + "_r", color.x), Get(key + "_g", color.y), Get(key + "_b", color.z));
            style.enabled = stylized;
            style.bands = Whole("bands", style.bands);
            style.shadowColor = Color3("shadow", style.shadowColor);
            style.shadowStrength = Get("shadow_strength", style.shadowStrength);
            style.bounceSaturation = Get("bounce_saturation", style.bounceSaturation);
            style.bounceStrength = Get("bounce_strength", style.bounceStrength);
            style.highlightSoftness = Get("highlight_softness", style.highlightSoftness);
            style.hazeColor = Color3("haze", style.hazeColor);
            style.haze = Get("haze", style.haze);
            style.reflectionDetail = Get("detail", style.reflectionDetail);
            style.spill = Get("spill", style.spill);
            if (!Native.SetStyle(style)) { Debug.LogError($"RUN {name}: invalid style"); Application.Quit(1); yield break; }
            // The offscreen camera has no presentation step to flush the previous Metal command buffer.
            Native.Set(new Native.Options { work = mode == "aether" ? 2u : mode == "load" ? 1u : 0u, events = Whole("events", 1), split = Whole("split", offscreen ? 1 : 0), verify = Whole("verify", 0), loops = Whole("loops", 0),
                                            radiance = Whole("radiance", 1), resolutionScale = scale, look = Whole("look", 0), exposure = Get("exposure", 1) });
            if (offscreen) Debug.Log(FormattableString.Invariant($"STYLE {name} enabled={style.enabled} detail={style.reflectionDetail}"));
            var eye = room.Eye;
            var data = eye.GetUniversalAdditionalCameraData();
            eye.cullingMask = ours ? 0 : ~0;  // where Aether draws, URP has nothing to do
            eye.allowMSAA = eye.allowHDR = !ours;
            data.renderShadows = !ours;
            data.renderPostProcessing = false;
            room.UseProbe(Get("probe", 0) != 0);
            AetherFeature.Shows = ours;
            feeds = mode == "aether";
            moves = Get("move", 1) != 0;
            QualitySettings.vSyncCount = (int)Get("vsync", 0);
            label.transform.parent.gameObject.SetActive(Get("ui", 0) != 0);
            label.text = mode == "aether" ? "Unity's UI over Aether's picture" : "Unity's UI over URP's picture";
            cut = true;
            begun = Time.realtimeSinceStartup;

            float warm = Get("warm", 3), length = Get("seconds", 5);
            while (Time.realtimeSinceStartup - begun < warm) yield return null;
            Native.WriteTimes("/dev/null");
            rows.Clear().Append("number,interval_ms,handed_ms,cpu_ms,main_ms,render_ms,present_wait_ms,gpu_ms\n");
            keeps = true;
            long startMs = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();
            float from = Time.realtimeSinceStartup;
            int first = Time.frameCount;
            while (Time.realtimeSinceStartup - from < length) yield return null;
            keeps = false;
            float took = Time.realtimeSinceStartup - from;
            int frames = Time.frameCount - first;
            if (offscreen) Debug.Log($"WINDOW {name} {startMs} {DateTimeOffset.UtcNow.ToUnixTimeMilliseconds()}");
            Native.WriteTimes(Path.Combine(to, name + ".csv"));
            File.WriteAllText(Path.Combine(to, name + "_unity.csv"), rows.ToString());
            Debug.Log(FormattableString.Invariant($"RUN {name}: {line} | {frames} frames in {took:F2} s, {took * 1000 / Mathf.Max(frames, 1):F3} ms | problem '{Native.Problem}'"));
            if (Get("shot", 0) != 0)
            {
                if (offscreen) capture.Save(to, name);
                else ScreenCapture.CaptureScreenshot(Path.Combine(to, name + ".png"));
                for (int i = 0; i < 5; ++i) yield return null;
            }
        }
        yield return EndSession();
        capture?.Release();
        Debug.Log("RUN done");
        Application.Quit(0);
    }

    void Update()
    {
        FrameTimingManager.CaptureFrameTimings();
        if (keeps && FrameTimingManager.GetLatestTimings(1, timing) == 1)
        {
            var t = timing[0];
            rows.Append(FormattableString.Invariant($"{number},{Time.unscaledDeltaTime * 1000:F4},{handed:F4},{t.cpuFrameTime:F4},{t.cpuMainThreadFrameTime:F4},{t.cpuRenderThreadFrameTime:F4},{t.cpuMainThreadPresentWaitTime:F4},{t.gpuFrameTime:F4}\n"));
        }
    }

    void LateUpdate()
    {
        if (!AetherFeature.Marks) return;
        room.Pose(moves, Time.realtimeSinceStartup - begun);
        AetherFeature.Number = ++number;
        watch.Restart();
        if (feeds) bridge.Frame(number, room.Eye, cut);
        cut = false;
        handed = watch.Elapsed.TotalMilliseconds;
        capture?.Render();
    }
}
