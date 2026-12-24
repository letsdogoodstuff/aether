using System.IO;
using UnityEditor;
using UnityEditor.Build;
using UnityEditor.Build.Reporting;
using UnityEditor.SceneManagement;
using UnityEngine;
using UnityEngine.Rendering;
using UnityEngine.Rendering.Universal;
using UnityEngine.UI;

// Makes the whole project from code: -executeMethod Build.Setup, then Build.Player.
public static class Build
{
    const string Gen = "Assets/Gen";
    static T Save<T>(T thing, string name) where T : Object { AssetDatabase.CreateAsset(thing, $"{Gen}/{name}"); return thing; }

    static Mesh Shape(PrimitiveType type)
    {
        var made = GameObject.CreatePrimitive(type);
        var mesh = Object.Instantiate(made.GetComponent<MeshFilter>().sharedMesh);
        mesh.name = type.ToString();
        Object.DestroyImmediate(made);
        return Save(mesh, type + ".asset");
    }

    static void AddFeature(ScriptableRendererData data, ScriptableRendererFeature feature, string name)
    {
        feature.name = name;
        AssetDatabase.AddObjectToAsset(feature, data);
        AssetDatabase.TryGetGUIDAndLocalFileIdentifier(feature, out _, out long id);
        var o = new SerializedObject(data);
        var list = o.FindProperty("m_RendererFeatures");
        var map = o.FindProperty("m_RendererFeatureMap");
        list.arraySize++;
        list.GetArrayElementAtIndex(list.arraySize - 1).objectReferenceValue = feature;
        map.arraySize++;
        map.GetArrayElementAtIndex(map.arraySize - 1).longValue = id;
        o.ApplyModifiedPropertiesWithoutUndo();
        EditorUtility.SetDirty(data);
    }

    static UniversalRendererData Renderer(string name)
    {
        var data = ScriptableObject.CreateInstance<UniversalRendererData>();
        Save(data, name + ".asset");
        ResourceReloader.ReloadAllNullIn(data, UniversalRenderPipelineAsset.packagePath);
        data.renderingMode = RenderingMode.ForwardPlus;
        return data;
    }

    public static void Setup()
    {
        AssetDatabase.DeleteAsset(Gen);
        AssetDatabase.CreateFolder("Assets", "Gen");

        PlayerSettings.colorSpace = ColorSpace.Linear;
        PlayerSettings.SetUseDefaultGraphicsAPIs(BuildTarget.StandaloneOSX, false);
        PlayerSettings.SetGraphicsAPIs(BuildTarget.StandaloneOSX, new[] { GraphicsDeviceType.Metal });
        PlayerSettings.enableFrameTimingStats = true;
        PlayerSettings.runInBackground = true;
        PlayerSettings.defaultIsNativeResolution = false;
        PlayerSettings.defaultScreenWidth = 1920;
        PlayerSettings.defaultScreenHeight = 1080;
        PlayerSettings.fullScreenMode = FullScreenMode.Windowed;
        PlayerSettings.resizableWindow = false;
        PlayerSettings.macRetinaSupport = false;
        PlayerSettings.SplashScreen.show = false;
        PlayerSettings.companyName = "test";
        PlayerSettings.productName = "aethertest";
        PlayerSettings.SetApplicationIdentifier(NamedBuildTarget.Standalone, "test.aether.unity");
        PlayerSettings.allowUnsafeCode = true;

        var plain = Renderer("Plain");
        AddFeature(plain, ScriptableObject.CreateInstance<ScreenSpaceAmbientOcclusion>(), "SSAO");
        AddFeature(plain, ScriptableObject.CreateInstance<AetherFeature>(), "Aether");

        var asset = Save(UniversalRenderPipelineAsset.Create(plain), "URP.asset");
        {
            var o = new SerializedObject(asset);
            void Set(string name, int value) { var p = o.FindProperty(name); if (p == null) { Debug.LogError("BUILD no " + name); return; } if (p.propertyType == SerializedPropertyType.Boolean) p.boolValue = value != 0; else p.intValue = value; }
            // The picture of URP is to be a good one: the best shadows, 4x MSAA.
            Set("m_RequireDepthTexture", 1);
            Set("m_RequireOpaqueTexture", 1);
            Set("m_SupportsHDR", 1);
            Set("m_MSAA", 4);
            Set("m_AdditionalLightsRenderingMode", 1);
            Set("m_AdditionalLightShadowsSupported", 1);
            Set("m_AdditionalLightsShadowmapResolution", 4096);
            Set("m_MainLightShadowmapResolution", 4096);
            Set("m_SoftShadowsSupported", 1);
            foreach (var (name, value) in new[] { ("m_ShadowDepthBias", 0.1f), ("m_ShadowNormalBias", 0.5f) }) o.FindProperty(name).floatValue = value;
            Set("m_SoftShadowQuality", 3);
            o.ApplyModifiedPropertiesWithoutUndo();
        }
        GraphicsSettings.defaultRenderPipeline = asset;
        for (int i = 0; i < QualitySettings.names.Length; ++i) { QualitySettings.SetQualityLevel(i, false); QualitySettings.renderPipeline = asset; }

        var shader = Shader.Find("Universal Render Pipeline/Lit");
        var litMaterial = Save(new Material(shader), "Lit.mat");
        var emissive = new Material(shader) { globalIlluminationFlags = MaterialGlobalIlluminationFlags.RealtimeDirectEmission | MaterialGlobalIlluminationFlags.RealtimeIndirectEmission };
        emissive.EnableKeyword("_EMISSION");
        emissive.SetColor("_EmissionColor", Color.white);
        Save(emissive, "Emissive.mat");
        Debug.Log("BUILD emission is on: " + emissive.IsKeywordEnabled("_EMISSION"));

        var scene = EditorSceneManager.NewScene(NewSceneSetup.EmptyScene, NewSceneMode.Single);
        Lightmapping.lightingSettings = Save(new LightingSettings { bakedGI = false, realtimeGI = false }, "Lighting.lighting");
        var room = new GameObject("room").AddComponent<Room>();
        room.cube = Shape(PrimitiveType.Cube);
        room.sphere = Shape(PrimitiveType.Sphere);
        room.lit = litMaterial;
        room.emissive = emissive;
        // The sun's shadows reach as far as the room and no further, so that URP's are as sharp as they can be.
        var always = new GameObject("shadows").AddComponent<Volume>();
        always.isGlobal = true;
        var shadowProfile = Save(ScriptableObject.CreateInstance<VolumeProfile>(), "Shadows.asset");
        var shadows = shadowProfile.Add<ShadowsVolumeOverride>(true);
        shadows.maxShadowDistance.Override(10);
        shadows.cascadeCount.Override(4);
        AssetDatabase.AddObjectToAsset(shadows, shadowProfile);
        always.sharedProfile = shadowProfile;

        var canvas = new GameObject("ui").AddComponent<Canvas>();
        canvas.renderMode = RenderMode.ScreenSpaceOverlay;
        var panel = new GameObject("panel").AddComponent<Image>();
        panel.transform.SetParent(canvas.transform, false);
        panel.color = new Color(0, 0, 0, 0.55f);
        panel.rectTransform.anchorMin = panel.rectTransform.anchorMax = panel.rectTransform.pivot = new Vector2(0, 1);
        panel.rectTransform.anchoredPosition = new Vector2(24, -24);
        panel.rectTransform.sizeDelta = new Vector2(560, 64);
        var label = new GameObject("label").AddComponent<Text>();
        label.transform.SetParent(panel.transform, false);
        label.font = Resources.GetBuiltinResource<Font>("LegacyRuntime.ttf");
        label.fontSize = 28;
        label.alignment = TextAnchor.MiddleCenter;
        label.rectTransform.anchorMin = Vector2.zero;
        label.rectTransform.anchorMax = Vector2.one;
        label.rectTransform.sizeDelta = Vector2.zero;
        var runner = new GameObject("runner").AddComponent<Runner>();
        runner.room = room;
        runner.label = label;
        EditorSceneManager.SaveScene(scene, "Assets/Gen/Room.unity");
        EditorBuildSettings.scenes = new[] { new EditorBuildSettingsScene("Assets/Gen/Room.unity", true) };

        var importer = (PluginImporter)AssetImporter.GetAtPath("Assets/Plugins/macOS/aether_unity.dylib");
        importer.SetCompatibleWithAnyPlatform(false);
        importer.SetCompatibleWithEditor(false);
        importer.SetCompatibleWithPlatform(BuildTarget.StandaloneOSX, true);
        importer.SetPlatformData(BuildTarget.StandaloneOSX, "CPU", "ARM64");
        importer.isPreloaded = true;
        importer.SaveAndReimport();
        AssetDatabase.SaveAssets();
        Debug.Log("BUILD setup done");
    }

    public static void Player()
    {
        var report = BuildPipeline.BuildPlayer(new BuildPlayerOptions { scenes = new[] { "Assets/Gen/Room.unity" }, locationPathName = Path.GetFullPath("Player/aethertest.app"), target = BuildTarget.StandaloneOSX });
        Debug.Log($"BUILD player {report.summary.result}, {report.summary.totalSize} bytes, {report.summary.totalTime}, errors {report.summary.totalErrors}");
        if (report.summary.result != BuildResult.Succeeded) EditorApplication.Exit(1);
    }

    public static void All() { Setup(); Player(); }
}
