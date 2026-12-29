using System;
using UnityEngine;
using UnityEngine.Rendering;
using UnityEngine.Rendering.RenderGraphModule;
using UnityEngine.Rendering.Universal;

// Puts Aether's picture where URP's would be. Without a picture it only marks the frame, so that all modes are timed the same way.
public class AetherFeature : ScriptableRendererFeature
{
    public static bool Marks, Shows;
    public static ulong Number;
    public static RTHandle[] Ring;
    public static Vector4 ScaleBias = new(1, 1, 0, 0);

    class Pass : ScriptableRenderPass
    {
        class EventData { public IntPtr callback, number; public int what; }
        class ShowData { public RTHandle from; public TextureHandle to; }

        static void AddEvent(RenderGraph graph, string name, int what)
        {
            using var builder = graph.AddUnsafePass<EventData>(name, out var data);
            data.callback = Native.Event;
            data.number = (IntPtr)(long)Number;
            data.what = what;
            builder.AllowPassCulling(false);
            builder.SetRenderFunc(static (EventData d, UnsafeGraphContext c) => c.cmd.IssuePluginEventAndData(d.callback, d.what, d.number));
        }

        public override void RecordRenderGraph(RenderGraph graph, ContextContainer frame)
        {
            AddEvent(graph, "Aether begins", Native.Begin);
            if (Shows)
            {
                using var builder = graph.AddRasterRenderPass<ShowData>("Aether shows", out var data);
                data.from = Ring[Number % (ulong)Ring.Length];
                data.to = frame.Get<UniversalResourceData>().activeColorTexture;
                builder.SetRenderAttachment(data.to, 0, AccessFlags.WriteAll);
                builder.AllowPassCulling(false);
                builder.SetRenderFunc(static (ShowData d, RasterGraphContext c) =>
                {
                    // The native Metal image starts at the top. URP render textures can start at the bottom.
                    var uv = ScaleBias;
                    if (c.GetTextureUVOrigin(d.to) == TextureUVOrigin.BottomLeft) { uv.w += uv.y; uv.y = -uv.y; }
                    Blitter.BlitTexture(c.cmd, d.from, uv, 0, false);
                });
            }
            AddEvent(graph, "Aether ends", Native.End);
        }
    }

    Pass pass;
    public override void Create() => pass = new Pass { renderPassEvent = RenderPassEvent.AfterRendering };
    public override void AddRenderPasses(ScriptableRenderer renderer, ref RenderingData data)
    {
        if (Marks && data.cameraData.cameraType == CameraType.Game) renderer.EnqueuePass(pass);
    }
}
