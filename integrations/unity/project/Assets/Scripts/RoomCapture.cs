using System;
using System.IO;
using UnityEngine;
using UnityEngine.Rendering;
using UnityEngine.Rendering.Universal;

// A real camera target for the batch Player. Read the output of Unity's render graph
// after the plug-in blit, not the shared texture the native code gives to Unity.
sealed class RoomCapture
{
    readonly RenderTexture target;
    readonly Camera eye;
    readonly UniversalRenderPipeline.SingleCameraRequest request;
    Color32[] first;

    public RoomCapture(Camera camera)
    {
        eye = camera;
        target = new RenderTexture(1920, 1080, 24, RenderTextureFormat.ARGB32, RenderTextureReadWrite.sRGB);
        if (!target.Create()) throw new InvalidOperationException("Offscreen room texture unavailable");
        eye.enabled = false;
        eye.targetTexture = target;
        request = new UniversalRenderPipeline.SingleCameraRequest { destination = target };
        Debug.Log($"RUN offscreen {target.width}x{target.height}, batch {Application.isBatchMode}, {SystemInfo.graphicsDeviceType}, Unity {Application.unityVersion}");
    }

    // Batch mode runs the player loop without drawing the cameras automatically. Ask URP for
    // one complete camera pass per measured frame, including both Aether events and the blit.
    public void Render() => RenderPipeline.SubmitRenderRequest(eye, request);

    public static void CheckStyle()
    {
        var defaults = Native.DefaultStyle;
        if (defaults.enabled != 0 || !Native.SetStyle(defaults)) throw new InvalidOperationException("Invalid default style");
        var invalid = defaults;
        invalid.bands = 1;
        if (Native.SetStyle(invalid)) throw new InvalidOperationException("Accepted one band");
        invalid = defaults;
        invalid.bounceStrength = float.NaN;
        if (Native.SetStyle(invalid)) throw new InvalidOperationException("Accepted a non-finite multiplier");
        invalid = defaults;
        invalid.hazeColor.y = -1;
        if (Native.SetStyle(invalid)) throw new InvalidOperationException("Accepted a negative colour");
        Debug.Log("RUN style defaults and range checks passed");
    }

    public void Save(string folder, string name)
    {
        var previous = RenderTexture.active;
        var copy = new Texture2D(target.width, target.height, TextureFormat.RGBA32, false, false);
        try
        {
            RenderTexture.active = target;
            copy.ReadPixels(new Rect(0, 0, target.width, target.height), 0, 0, false);
            var pixels = copy.GetPixels32();
            first ??= pixels;
            long distance = 0, light = 0;
            int low = 255, high = 0;
            for (int i = 0; i < pixels.Length; ++i)
            {
                var a = pixels[i];
                var b = first[i];
                distance += Math.Abs(a.r - b.r) + Math.Abs(a.g - b.g) + Math.Abs(a.b - b.b);
                int value = (54 * a.r + 183 * a.g + 19 * a.b) / 256;
                low = Math.Min(low, value);
                high = Math.Max(high, value);
                light += value;
            }
            File.WriteAllBytes(Path.Combine(folder, name + ".png"), copy.EncodeToPNG());
            if (low == high)
            {
                Debug.LogError($"RUN empty camera output for {name}");
                Application.Quit(1);
            }
            Debug.Log(FormattableString.Invariant($"SNAP {name} low={low} high={high} mean={(double)light / pixels.Length:F4} difference={distance / (3.0 * pixels.Length):F4}"));
            // Landmarks in the supplied room, in image coordinates measured from the top left.
            Color32 At(int x, int y) => pixels[(target.height - 1 - y) * target.width + x];
            var wall = At(250, 256);
            var pillar = At(750, 680);
            var sky = At(1860, 300);
            // The window is visible on the metal sphere when glossy reflection rays are enabled.
            var reflection = At(1410, 690);
            bool mirror = reflection.b > 210 && reflection.b > reflection.r + 18;
            Debug.Log($"ROOM {name} red={wall.r > wall.g + 12} green={pillar.g > pillar.r + 12} sky={sky.b > sky.r + 12} mirror={mirror}");
        }
        finally
        {
            RenderTexture.active = previous;
            UnityEngine.Object.Destroy(copy);
        }
    }

    public void Release()
    {
        eye.targetTexture = null;
        target.Release();
        UnityEngine.Object.Destroy(target);
    }
}
