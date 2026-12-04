#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "ScenePresentation/OntoTwinEnvironmentComponent.h"
#include "ScenePresentation/OntoTwinRuntimeSessionSubsystem.h"
#include "ScenePresentation/OntoTwinWeatherProvider.h"

#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/PostProcessComponent.h"
#include "Components/SkyLightComponent.h"
#include "Engine/DirectionalLight.h"
#include "Engine/ExponentialHeightFog.h"
#include "Engine/PostProcessVolume.h"
#include "Engine/SkyLight.h"
#include "Engine/World.h"
#include "Features/IModularFeatures.h"
#include "GameFramework/Actor.h"

#include <limits>

namespace
{
struct FEnvironmentTestWorld
{
    UWorld* World = nullptr;
    UDirectionalLightComponent* Sun = nullptr;
    USkyLightComponent* Sky = nullptr;
    UExponentialHeightFogComponent* Fog = nullptr;
    UOntoTwinEnvironmentComponent* Environment = nullptr;

    FEnvironmentTestWorld(const EComponentMobility::Type SunMobility, const bool bWithFog)
    {
        const auto Settings = UWorld::InitializationValues().AllowAudioPlayback(false)
            .CreatePhysicsScene(false).CreateNavigation(false).CreateAISystem(false);
        World = UWorld::CreateWorld(EWorldType::Game, false, NAME_None,
            nullptr, true, ERHIFeatureLevel::Num, &Settings);
        ADirectionalLight* SunActor = World->SpawnActor<ADirectionalLight>();
        Sun = CastChecked<UDirectionalLightComponent>(SunActor->GetLightComponent());
        Sun->SetMobility(EComponentMobility::Movable);
        Sun->SetWorldRotation(FRotator(-35.0f, 120.0f, 0.0f));
        Sun->SetMobility(SunMobility);
        Sun->SetIntensity(7.5f);
        Sun->SetLightColor(FLinearColor::FromSRGBColor(FColor(250, 240, 220)));
        Sky = World->SpawnActor<ASkyLight>()->GetLightComponent();
        Sky->SetMobility(EComponentMobility::Movable);
        Sky->SetIntensity(1.3f);
        if (bWithFog)
        {
            Fog = World->SpawnActor<AExponentialHeightFog>()->GetComponent();
            Fog->SetFogDensity(0.03f);
        }
        AActor* Owner = World->SpawnActor<AActor>();
        Owner->SetRootComponent(NewObject<USceneComponent>(Owner, TEXT("Root")));
        Owner->GetRootComponent()->RegisterComponent();
        Environment = NewObject<UOntoTwinEnvironmentComponent>(Owner);
        Environment->RegisterComponent();
        Environment->InitializeEnvironment();
        Environment->Recompose(TEXT("test_begin"));
    }

    ~FEnvironmentTestWorld()
    {
        World->DestroyWorld(false);
    }
};

TSharedPtr<FJsonObject> Projection(int32 Revision, const TCHAR* Preset,
    double Exposure = 0.0, double Color = 0.0, bool bShadows = true)
{
    const TSharedPtr<FJsonObject> Lighting = MakeShared<FJsonObject>();
    Lighting->SetStringField(TEXT("preset"), Preset);
    Lighting->SetNumberField(TEXT("exposure_bias"), Exposure);
    Lighting->SetNumberField(TEXT("color_shift"), Color);
    Lighting->SetBoolField(TEXT("shadows"), bShadows);
    const TSharedPtr<FJsonObject> Environment = MakeShared<FJsonObject>();
    Environment->SetNumberField(TEXT("revision"), Revision);
    Environment->SetObjectField(TEXT("lighting"), Lighting);
    return Environment;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinEnvironmentRoundTripTest,
    "OntoTwin.Environment.PresetsRoundTripToLevelDefault",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinEnvironmentRoundTripTest::RunTest(const FString& Parameters)
{
    FEnvironmentTestWorld Test(EComponentMobility::Movable, true);
    UOntoTwinEnvironmentComponent* Env = Test.Environment;
    const float SunIntensity = Test.Sun->Intensity;
    const FColor SunColor = Test.Sun->LightColor;
    const FRotator SunRotation = Test.Sun->GetComponentRotation();
    const float SkyIntensity = Test.Sky->Intensity;
    const FColor SkyColor = Test.Sky->LightColor;
    const float FogDensity = Test.Fog->FogDensity;

    Env->ApplyRuntimeProjection(Projection(0, TEXT("level_default")));
    TestFalse(TEXT("Upgrade keeps the post process off"), Env->GetPostProcessComponent()->bEnabled != 0);
    TestEqual(TEXT("Upgrade keeps sun intensity"), Test.Sun->Intensity, SunIntensity);
    TestTrue(TEXT("No baked lighting for a movable sun"), !Env->HasBakedLighting());

    for (const EOntoTwinLightingPreset Preset : UOntoTwinEnvironmentComponent::AllPresets())
    {
        Env->ApplyRuntimeProjection(Projection(1, *UOntoTwinEnvironmentComponent::PresetId(Preset), 0.5, -0.4, false));
        TestEqual(TEXT("Effective preset follows the web"), Env->GetEffectivePreset(), Preset);
        TestFalse(TEXT("Shadows switch turns the sun shadow off"), Test.Sun->CastShadows != 0);
        TestTrue(TEXT("Parameters enable the post process"), Env->GetPostProcessComponent()->bEnabled != 0);
    }
    Env->ApplyRuntimeProjection(Projection(2, TEXT("night")));
    TestTrue(TEXT("Night turns the sun into dim moonlight"), Test.Sun->Intensity < SunIntensity * 0.2f);
    TestTrue(TEXT("Night dims the sky light"), Test.Sky->Intensity < SkyIntensity);
    TestTrue(TEXT("Night stops exposure from brightening the scene back"),
        Env->GetPostProcessComponent()->Settings.bOverride_AutoExposureMinBrightness != 0);

    Env->ApplyRuntimeProjection(Projection(3, TEXT("level_default")));
    TestEqual(TEXT("Sun intensity restored"), Test.Sun->Intensity, SunIntensity);
    TestTrue(TEXT("Sun colour restored"), Test.Sun->LightColor == SunColor);
    TestTrue(TEXT("Sun rotation restored"), Test.Sun->GetComponentRotation().Equals(SunRotation, 0.01f));
    TestTrue(TEXT("Sun shadows restored"), Test.Sun->CastShadows != 0);
    TestEqual(TEXT("Sky light restored"), Test.Sky->Intensity, SkyIntensity);
    TestTrue(TEXT("Sky light colour restored"), Test.Sky->LightColor == SkyColor);
    TestEqual(TEXT("Fog restored"), Test.Fog->FogDensity, FogDensity);
    TestFalse(TEXT("Post process off again"), Env->GetPostProcessComponent()->bEnabled != 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinEnvironmentTemporaryTest,
    "OntoTwin.Environment.TemporaryPresetRules",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinEnvironmentTemporaryTest::RunTest(const FString& Parameters)
{
    FEnvironmentTestWorld Test(EComponentMobility::Movable, true);
    UOntoTwinEnvironmentComponent* Env = Test.Environment;

    // Unbound level: temporary switching works without any web settings.
    Env->SetTemporaryPreset(EOntoTwinLightingPreset::Night);
    TestTrue(TEXT("Temporary without web"), Env->IsTemporary());
    Env->RestoreWebSettings();
    TestEqual(TEXT("Restore without web returns to level default"),
        Env->GetEffectivePreset(), EOntoTwinLightingPreset::LevelDefault);

    Env->ApplyRuntimeProjection(Projection(4, TEXT("level_default")));
    Env->SetTemporaryPreset(EOntoTwinLightingPreset::Night);
    // Same lighting content with a new revision (e.g. a roaming-route edit elsewhere).
    Env->ApplyRuntimeProjection(Projection(9, TEXT("level_default")));
    TestTrue(TEXT("Unrelated web edits keep the temporary preset"), Env->IsTemporary());
    TestEqual(TEXT("Still night"), Env->GetEffectivePreset(), EOntoTwinLightingPreset::Night);

    const TSharedRef<FJsonObject> Status = Env->BuildHeartbeatStatus();
    TestEqual(TEXT("Heartbeat preset"), Status->GetStringField(TEXT("lighting_preset")), FString(TEXT("night")));
    TestEqual(TEXT("Heartbeat web preset"), Status->GetStringField(TEXT("web_preset")), FString(TEXT("level_default")));
    TestTrue(TEXT("Heartbeat temporary"), Status->GetBoolField(TEXT("temporary")));
    TestEqual(TEXT("Heartbeat revision"), static_cast<int32>(Status->GetNumberField(TEXT("environment_revision"))), 9);

    Env->ApplyRuntimeProjection(Projection(10, TEXT("level_default"), 0.0, 0.3));
    TestFalse(TEXT("A web lighting change cancels the temporary preset"), Env->IsTemporary());
    TestEqual(TEXT("Back to the web preset"), Env->GetEffectivePreset(), EOntoTwinLightingPreset::LevelDefault);

    Env->SetTemporaryPreset(EOntoTwinLightingPreset::Dusk);
    Env->SetTemporaryPreset(EOntoTwinLightingPreset::LevelDefault);
    TestFalse(TEXT("Choosing the web preset ends the temporary state"), Env->IsTemporary());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinEnvironmentPartialLevelTest,
    "OntoTwin.Environment.BakedSunAndMissingFog",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinEnvironmentPartialLevelTest::RunTest(const FString& Parameters)
{
    FEnvironmentTestWorld Test(EComponentMobility::Stationary, false);
    UOntoTwinEnvironmentComponent* Env = Test.Environment;
    const FRotator SunRotation = Test.Sun->GetComponentRotation();
    TestTrue(TEXT("Stationary sun counts as baked"), Env->HasBakedLighting());
    TestTrue(TEXT("Missing fog is reported"), Env->GetMissingTargets().Contains(TEXT("fog")));

    Env->ApplyRuntimeProjection(Projection(1, TEXT("night"), 1.0));
    TestEqual(TEXT("Switching still works"), Env->GetEffectivePreset(), EOntoTwinLightingPreset::Night);
    TestTrue(TEXT("A stationary sun is never rotated"), Test.Sun->GetComponentRotation().Equals(SunRotation, 0.01f));
    TestTrue(TEXT("Sky light still follows the preset"), Test.Sky->Intensity < 1.3f);
    TestTrue(TEXT("Heartbeat reports baked lighting"),
        Env->BuildHeartbeatStatus()->GetBoolField(TEXT("baked_lighting")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinEnvironmentPresetIdTest,
    "OntoTwin.Environment.PresetIdsMatchBackend",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinEnvironmentPresetIdTest::RunTest(const FString& Parameters)
{
    // Must equal LIGHTING_PRESETS in backend/scene_presentation/validators.py.
    const TArray<FString> Expected = {
        TEXT("level_default"), TEXT("day"), TEXT("dusk"), TEXT("night"), TEXT("showcase")};
    TArray<FString> Actual;
    for (const EOntoTwinLightingPreset Preset : UOntoTwinEnvironmentComponent::AllPresets())
    {
        Actual.Add(UOntoTwinEnvironmentComponent::PresetId(Preset));
        EOntoTwinLightingPreset Parsed;
        TestTrue(TEXT("Id parses back"), UOntoTwinEnvironmentComponent::ParsePresetId(Actual.Last(), Parsed)
            && Parsed == Preset);
    }
    TestEqual(TEXT("Preset ids"), Actual, Expected);
    EOntoTwinLightingPreset Ignored;
    TestFalse(TEXT("Unknown id rejected"), UOntoTwinEnvironmentComponent::ParsePresetId(TEXT("overcast"), Ignored));
    TestTrue(TEXT("Run id is empty without a game instance"), UOntoTwinRuntimeSessionSubsystem::RunIdFor(nullptr).IsEmpty());
    return true;
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinEnvironmentPerPresetTest,
    "OntoTwin.Environment.PerPresetAdjustments",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinEnvironmentPerPresetTest::RunTest(const FString& Parameters)
{
    FEnvironmentTestWorld Test(EComponentMobility::Movable, true);
    UOntoTwinEnvironmentComponent* Env = Test.Environment;

    // Web: active preset day (-0.9), showcase tuned to +0.6 / warmer, no shadows.
    const TSharedPtr<FJsonObject> Environment = Projection(1, TEXT("day"), -0.9, 0.0, true);
    const TSharedPtr<FJsonObject> Adjustments = MakeShared<FJsonObject>();
    auto Add = [&Adjustments](const TCHAR* Id, double Exposure, double Color, bool bShadows)
    {
        const TSharedPtr<FJsonObject> Item = MakeShared<FJsonObject>();
        Item->SetNumberField(TEXT("exposure_bias"), Exposure);
        Item->SetNumberField(TEXT("color_shift"), Color);
        Item->SetBoolField(TEXT("shadows"), bShadows);
        Adjustments->SetObjectField(Id, Item);
    };
    Add(TEXT("level_default"), 0.0, 0.0, true);
    Add(TEXT("day"), -0.9, 0.0, true);
    Add(TEXT("showcase"), 0.6, 0.4, false);
    Environment->GetObjectField(TEXT("lighting"))->SetObjectField(TEXT("adjustments"), Adjustments);
    Env->ApplyRuntimeProjection(Environment);

    TestTrue(TEXT("Web preset uses its own exposure"),
        FMath::IsNearlyEqual(Env->GetAppliedAdjustment().ExposureBias, -0.9f, 0.001f));
    Env->SetTemporaryPreset(EOntoTwinLightingPreset::Showcase);
    const FOntoTwinLightingSettings Showcase = Env->GetAppliedAdjustment();
    TestTrue(TEXT("Temporary showcase uses showcase's exposure"), FMath::IsNearlyEqual(Showcase.ExposureBias, 0.6f, 0.001f));
    TestTrue(TEXT("Temporary showcase uses showcase's color"), FMath::IsNearlyEqual(Showcase.ColorShift, 0.4f, 0.001f));
    TestFalse(TEXT("Temporary showcase uses showcase's shadows"), Showcase.bShadows);
    TestFalse(TEXT("Showcase turns the sun's shadows off"), Test.Sun->CastShadows != 0);
    Env->SetTemporaryPreset(EOntoTwinLightingPreset::Night);
    TestTrue(TEXT("A preset never tuned on the web is neutral"),
        FMath::IsNearlyEqual(Env->GetAppliedAdjustment().ExposureBias, 0.0f, 0.001f));
    Env->RestoreWebSettings();
    TestTrue(TEXT("Restore returns to day's own exposure"),
        FMath::IsNearlyEqual(Env->GetAppliedAdjustment().ExposureBias, -0.9f, 0.001f));

    // Changing only another preset's values on the web is still a web change.
    Env->SetTemporaryPreset(EOntoTwinLightingPreset::Showcase);
    Add(TEXT("showcase"), 1.0, 0.4, false);
    Env->ApplyRuntimeProjection(Environment);
    TestFalse(TEXT("Editing showcase on the web cancels the temporary state"), Env->IsTemporary());
    TestTrue(TEXT("Showcase keeps the new web value"),
        FMath::IsNearlyEqual(Env->GetWebAdjustment(EOntoTwinLightingPreset::Showcase).ExposureBias, 1.0f, 0.001f));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinEnvironmentColorTempModeTest,
    "OntoTwin.Environment.ColorTemperatureModeAndExposureFloor",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinEnvironmentColorTempModeTest::RunTest(const FString& Parameters)
{
    // 1) Default level (TEMP_WhiteBalance): Dusk warms by raising WhiteTemp (>6500K), Night cools by lowering it (<6500K).
    {
        FEnvironmentTestWorld DefaultTest(EComponentMobility::Movable, true);
        UOntoTwinEnvironmentComponent* Env = DefaultTest.Environment;
        Env->ApplyRuntimeProjection(Projection(1, TEXT("dusk"), 0.0, 0.5));
        const FPostProcessSettings& DuskPP = Env->GetPostProcessComponent()->Settings;
        TestTrue(TEXT("WhiteBalance: TemperatureType is explicitly overridden"), DuskPP.bOverride_TemperatureType != 0);
        TestEqual(TEXT("WhiteBalance: keeps TEMP_WhiteBalance"), DuskPP.TemperatureType.GetValue(), ETemperatureMethod::TEMP_WhiteBalance);
        TestTrue(TEXT("WhiteBalance: Dusk raises WhiteTemp to warm"), DuskPP.bOverride_WhiteTemp != 0 && DuskPP.WhiteTemp > 7500.0f);

        Env->ApplyRuntimeProjection(Projection(2, TEXT("night"), 0.0, -0.5));
        const FPostProcessSettings& NightPP = Env->GetPostProcessComponent()->Settings;
        TestTrue(TEXT("WhiteBalance: Night lowers WhiteTemp to cool"), NightPP.bOverride_WhiteTemp != 0 && NightPP.WhiteTemp < 5500.0f);
    }

    // 2) Level with an unbound PostProcessVolume in TEMP_ColorTemperature (inverse of WhiteBalance) + locked exposure floor.
    {
        FEnvironmentTestWorld ColorTempTest(EComponentMobility::Movable, true);
        APostProcessVolume* Volume = ColorTempTest.World->SpawnActor<APostProcessVolume>();
        Volume->bEnabled = true;
        Volume->bUnbound = true;
        Volume->BlendWeight = 1.0f;
        Volume->Settings.bOverride_TemperatureType = true;
        Volume->Settings.TemperatureType = ETemperatureMethod::TEMP_ColorTemperature;
        Volume->Settings.bOverride_WhiteTemp = true;
        Volume->Settings.WhiteTemp = 6500.0f;
        Volume->Settings.bOverride_AutoExposureMinBrightness = true;
        Volume->Settings.AutoExposureMinBrightness = 1.2f;

        UOntoTwinEnvironmentComponent* Env = ColorTempTest.Environment;
        Env->CaptureLevelSnapshot();

        Env->ApplyRuntimeProjection(Projection(1, TEXT("dusk"), 0.0, 0.5));
        const FPostProcessSettings& DuskPP = Env->GetPostProcessComponent()->Settings;
        TestTrue(TEXT("ColorTemp: TemperatureType is explicitly overridden"), DuskPP.bOverride_TemperatureType != 0);
        TestEqual(TEXT("ColorTemp: preserves TEMP_ColorTemperature"), DuskPP.TemperatureType.GetValue(), ETemperatureMethod::TEMP_ColorTemperature);
        TestTrue(TEXT("ColorTemp: Dusk + warm slider lowers WhiteTemp (<5500K) to stay warm"),
            DuskPP.bOverride_WhiteTemp != 0 && DuskPP.WhiteTemp < 5500.0f);

        Env->ApplyRuntimeProjection(Projection(2, TEXT("night"), 0.0, -0.5));
        const FPostProcessSettings& NightPP = Env->GetPostProcessComponent()->Settings;
        TestTrue(TEXT("ColorTemp: Night + cool slider raises WhiteTemp (>7500K) to stay cool"),
            NightPP.bOverride_WhiteTemp != 0 && NightPP.WhiteTemp > 7500.0f);
        TestTrue(TEXT("Night does not relax a stricter level AutoExposureMinBrightness"),
            NightPP.bOverride_AutoExposureMinBrightness != 0 && NightPP.AutoExposureMinBrightness >= 1.2f);
    }
    return true;
}

// ---- NEW-17 weather --------------------------------------------------------

namespace
{
/** Suspends any already-registered weather providers (e.g. OntoTwinWeather_UDS) for unit test isolation. */
struct FScopedSuspendOtherWeatherProviders
{
    TArray<IOntoTwinWeatherProvider*> Suspended;

    FScopedSuspendOtherWeatherProviders()
    {
        IModularFeatures& Features = IModularFeatures::Get();
        const FName FeatureName = IOntoTwinWeatherProvider::GetModularFeatureName();
        Suspended = Features.GetModularFeatureImplementations<IOntoTwinWeatherProvider>(FeatureName);
        for (IOntoTwinWeatherProvider* Provider : Suspended)
        {
            if (Provider)
            {
                Features.UnregisterModularFeature(FeatureName, Provider);
            }
        }
    }

    ~FScopedSuspendOtherWeatherProviders()
    {
        IModularFeatures& Features = IModularFeatures::Get();
        const FName FeatureName = IOntoTwinWeatherProvider::GetModularFeatureName();
        for (IOntoTwinWeatherProvider* Provider : Suspended)
        {
            if (Provider)
            {
                Features.RegisterModularFeature(FeatureName, Provider);
            }
        }
    }
};

/** Test-only provider: no particles, a fixed light correction, counts the calls. */
class FFakeWeatherProvider : public IOntoTwinWeatherProvider
{
public:
    bool bAvailable = true;
    int32 Applies = 0;
    int32 Clears = 0;
    EOntoTwinWeatherType LastType = EOntoTwinWeatherType::Clear;
    EOntoTwinWeatherIntensity LastIntensity = EOntoTwinWeatherIntensity::Medium;

    FFakeWeatherProvider()
    {
        IModularFeatures::Get().RegisterModularFeature(GetModularFeatureName(), this);
    }
    virtual ~FFakeWeatherProvider()
    {
        Unregister();
    }
    void Unregister()
    {
        IModularFeatures::Get().UnregisterModularFeature(GetModularFeatureName(), this);
    }

    virtual FString GetWeatherProviderId() const override { return TEXT("fake"); }
    virtual int32 GetWeatherProviderPriority() const override { return 1000; }
    virtual bool IsAvailable(const UWorld* World) const override { return bAvailable && World; }
    virtual FOntoTwinWeatherLightingModifier Apply(
        UWorld* World, const EOntoTwinWeatherType Type, const EOntoTwinWeatherIntensity Intensity) override
    {
        ++Applies;
        LastType = Type;
        LastIntensity = Intensity;
        FOntoTwinWeatherLightingModifier Modifier;
        Modifier.SunIntensityScale = 0.4f;
        Modifier.SkyLightIntensityScale = 0.6f;
        Modifier.FogDensityAdd = Intensity == EOntoTwinWeatherIntensity::Heavy ? 0.08f : 0.02f;
        return Modifier;
    }
    virtual void Clear(UWorld* World) override { ++Clears; }
};

TSharedPtr<FJsonObject> WithWeather(const TSharedPtr<FJsonObject>& Environment, const TCHAR* Type, const TCHAR* Intensity)
{
    const TSharedPtr<FJsonObject> Weather = MakeShared<FJsonObject>();
    Weather->SetStringField(TEXT("type"), Type);
    Weather->SetStringField(TEXT("intensity"), Intensity);
    Environment->SetObjectField(TEXT("weather"), Weather);
    return Environment;
}

FOntoTwinWeatherSettings WeatherOf(const EOntoTwinWeatherType Type, const EOntoTwinWeatherIntensity Intensity)
{
    FOntoTwinWeatherSettings Settings;
    Settings.Type = Type;
    Settings.Intensity = Intensity;
    return Settings;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinWeatherWithoutProviderTest,
    "OntoTwin.Weather.NoProviderIsGrayAndHarmless",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinWeatherWithoutProviderTest::RunTest(const FString& Parameters)
{
    FScopedSuspendOtherWeatherProviders IsolateProviders;
    FEnvironmentTestWorld Test(EComponentMobility::Movable, true);
    UOntoTwinEnvironmentComponent* Env = Test.Environment;
    const float SunIntensity = Test.Sun->Intensity;
    const float FogDensity = Test.Fog->FogDensity;

    TestFalse(TEXT("No provider: weather unavailable"), Env->IsWeatherAvailable());
    Env->ApplyRuntimeProjection(WithWeather(Projection(1, TEXT("night")), TEXT("rain"), TEXT("heavy")));
    TestEqual(TEXT("Lighting still follows the web"), Env->GetEffectivePreset(), EOntoTwinLightingPreset::Night);
    TestTrue(TEXT("Web weather is remembered"), Env->HasWebWeather()
        && Env->GetWebWeather() == WeatherOf(EOntoTwinWeatherType::Rain, EOntoTwinWeatherIntensity::Heavy));
    TestTrue(TEXT("No light correction without a provider"), Env->GetWeatherModifier().IsIdentity());
    Env->SetTemporaryWeather(WeatherOf(EOntoTwinWeatherType::Snow, EOntoTwinWeatherIntensity::Light));
    TestFalse(TEXT("Temporary weather is ignored while unavailable"), Env->IsWeatherTemporary());

    const TSharedRef<FJsonObject> Status = Env->BuildHeartbeatStatus();
    TestFalse(TEXT("Heartbeat: weather unavailable"), Status->GetBoolField(TEXT("weather_available")));
    TestEqual(TEXT("Heartbeat: nothing shown"), Status->GetStringField(TEXT("weather_type")), FString(TEXT("clear")));

    Env->ApplyRuntimeProjection(WithWeather(Projection(2, TEXT("level_default")), TEXT("clear"), TEXT("medium")));
    TestEqual(TEXT("Sun back to the level"), Test.Sun->Intensity, SunIntensity);
    TestEqual(TEXT("Fog back to the level"), Test.Fog->FogDensity, FogDensity);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinWeatherPipelineTest,
    "OntoTwin.Weather.ModifierJoinsTheLightingPipeline",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinWeatherPipelineTest::RunTest(const FString& Parameters)
{
    FScopedSuspendOtherWeatherProviders IsolateProviders;
    FEnvironmentTestWorld Test(EComponentMobility::Movable, true);
    UOntoTwinEnvironmentComponent* Env = Test.Environment;
    const float SunIntensity = Test.Sun->Intensity;
    const FColor SunColor = Test.Sun->LightColor;
    const FRotator SunRotation = Test.Sun->GetComponentRotation();
    const float SkyIntensity = Test.Sky->Intensity;
    const float FogDensity = Test.Fog->FogDensity;
    FFakeWeatherProvider Provider;

    TestTrue(TEXT("Provider registered: weather available"), Env->IsWeatherAvailable());
    Env->ApplyRuntimeProjection(WithWeather(Projection(1, TEXT("level_default")), TEXT("rain"), TEXT("heavy")));
    TestEqual(TEXT("Provider applied once"), Provider.Applies, 1);
    TestTrue(TEXT("Provider got rain/heavy"), Provider.LastType == EOntoTwinWeatherType::Rain
        && Provider.LastIntensity == EOntoTwinWeatherIntensity::Heavy);
    TestTrue(TEXT("Rain dims the sun"), FMath::IsNearlyEqual(Test.Sun->Intensity, SunIntensity * 0.4f, 0.001f));
    TestTrue(TEXT("Rain dims the sky light"), FMath::IsNearlyEqual(Test.Sky->Intensity, SkyIntensity * 0.6f, 0.001f));
    TestTrue(TEXT("Rain adds fog"), FMath::IsNearlyEqual(Test.Fog->FogDensity, FogDensity + 0.08f, 0.0001f));
    const TSharedRef<FJsonObject> Status = Env->BuildHeartbeatStatus();
    TestTrue(TEXT("Heartbeat: weather available"), Status->GetBoolField(TEXT("weather_available")));
    TestEqual(TEXT("Heartbeat: rain"), Status->GetStringField(TEXT("weather_type")), FString(TEXT("rain")));
    TestEqual(TEXT("Heartbeat: heavy"), Status->GetStringField(TEXT("weather_intensity")), FString(TEXT("heavy")));

    // Unrelated web change (lighting only): the weather is not applied again.
    Env->ApplyRuntimeProjection(WithWeather(Projection(2, TEXT("night")), TEXT("rain"), TEXT("heavy")));
    TestEqual(TEXT("Same weather is not re-applied"), Provider.Applies, 1);
    TestTrue(TEXT("Weather stacks on the preset"), Test.Sun->Intensity < SunIntensity * 0.4f * 0.5f);

    // Back to "clear + level default": exactly the level again.
    Env->ApplyRuntimeProjection(WithWeather(Projection(3, TEXT("level_default")), TEXT("clear"), TEXT("heavy")));
    TestEqual(TEXT("Provider cleared"), Provider.Clears, 1);
    TestTrue(TEXT("Modifier back to identity"), Env->GetWeatherModifier().IsIdentity());
    TestEqual(TEXT("Sun intensity restored"), Test.Sun->Intensity, SunIntensity);
    TestTrue(TEXT("Sun colour restored"), Test.Sun->LightColor == SunColor);
    TestTrue(TEXT("Sun rotation restored"), Test.Sun->GetComponentRotation().Equals(SunRotation, 0.01f));
    TestEqual(TEXT("Sky light restored"), Test.Sky->Intensity, SkyIntensity);
    TestEqual(TEXT("Fog restored"), Test.Fog->FogDensity, FogDensity);
    TestFalse(TEXT("Post process off"), Env->GetPostProcessComponent()->bEnabled != 0);

    // A map that does not allow weather: shown gray, the weather is removed.
    Env->ApplyRuntimeProjection(WithWeather(Projection(4, TEXT("level_default")), TEXT("snow"), TEXT("light")));
    TestEqual(TEXT("Snow applied"), Provider.Applies, 2);
    Provider.bAvailable = false;
    Env->RefreshWeather(TEXT("test_map_disallows"));
    TestFalse(TEXT("Unavailable on this map"), Env->IsWeatherAvailable());
    TestEqual(TEXT("Snow cleared"), Provider.Clears, 2);
    TestEqual(TEXT("Sun restored when weather goes away"), Test.Sun->Intensity, SunIntensity);
    Provider.bAvailable = true;

    // The adapter plugin goes away while it is raining.
    Env->RefreshWeather(TEXT("test_map_allows"));
    TestEqual(TEXT("Snow applied again"), Provider.Applies, 3);
    Provider.Unregister();
    TestFalse(TEXT("Unregistered: unavailable"), Env->IsWeatherAvailable());
    TestEqual(TEXT("Sun restored after unregister"), Test.Sun->Intensity, SunIntensity);
    TestEqual(TEXT("Fog restored after unregister"), Test.Fog->FogDensity, FogDensity);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinWeatherTemporaryTest,
    "OntoTwin.Weather.TemporaryRulesMatchLighting",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinWeatherTemporaryTest::RunTest(const FString& Parameters)
{
    FScopedSuspendOtherWeatherProviders IsolateProviders;
    FEnvironmentTestWorld Test(EComponentMobility::Movable, true);
    UOntoTwinEnvironmentComponent* Env = Test.Environment;
    FFakeWeatherProvider Provider;

    // Unbound level: temporary weather works without web settings.
    Env->SetTemporaryWeather(WeatherOf(EOntoTwinWeatherType::Fog, EOntoTwinWeatherIntensity::Medium));
    TestTrue(TEXT("Temporary without web"), Env->IsWeatherTemporary());
    Env->RestoreWebWeather();
    TestTrue(TEXT("Restore without web returns to clear"), Env->GetEffectiveWeather().Type == EOntoTwinWeatherType::Clear);

    Env->ApplyRuntimeProjection(WithWeather(Projection(5, TEXT("level_default")), TEXT("clear"), TEXT("medium")));
    Env->SetTemporaryWeather(WeatherOf(EOntoTwinWeatherType::Snow, EOntoTwinWeatherIntensity::Heavy));
    Env->SetTemporaryPreset(EOntoTwinLightingPreset::Night);
    // Same content, new revision (a roaming-route edit elsewhere).
    Env->ApplyRuntimeProjection(WithWeather(Projection(9, TEXT("level_default")), TEXT("clear"), TEXT("medium")));
    TestTrue(TEXT("Unrelated edits keep the temporary weather"), Env->IsWeatherTemporary());
    TestTrue(TEXT("Still snowing"), Env->GetEffectiveWeather() == WeatherOf(EOntoTwinWeatherType::Snow, EOntoTwinWeatherIntensity::Heavy));
    TestTrue(TEXT("Heartbeat: weather temporary"), Env->BuildHeartbeatStatus()->GetBoolField(TEXT("weather_temporary")));

    // A lighting change on the web ends the temporary lighting only.
    Env->ApplyRuntimeProjection(WithWeather(Projection(10, TEXT("dusk")), TEXT("clear"), TEXT("medium")));
    TestFalse(TEXT("Lighting temporary cancelled"), Env->IsTemporary());
    TestTrue(TEXT("Weather temporary kept"), Env->IsWeatherTemporary());

    // A weather change on the web ends the temporary weather.
    Env->ApplyRuntimeProjection(WithWeather(Projection(11, TEXT("dusk")), TEXT("rain"), TEXT("light")));
    TestFalse(TEXT("Weather temporary cancelled"), Env->IsWeatherTemporary());
    TestTrue(TEXT("Now the web rain"), Env->GetEffectiveWeather() == WeatherOf(EOntoTwinWeatherType::Rain, EOntoTwinWeatherIntensity::Light));

    // Changing only the strength is a new weather for the provider.
    const int32 Before = Provider.Applies;
    Env->SetTemporaryWeather(WeatherOf(EOntoTwinWeatherType::Rain, EOntoTwinWeatherIntensity::Heavy));
    TestEqual(TEXT("Strength change re-applies"), Provider.Applies, Before + 1);
    Env->SetTemporaryWeather(WeatherOf(EOntoTwinWeatherType::Rain, EOntoTwinWeatherIntensity::Light));
    TestFalse(TEXT("Choosing the web weather ends the temporary state"), Env->IsWeatherTemporary());

    // Saving clear with a different stored intensity does not cancel temporary weather.
    Env->ApplyRuntimeProjection(WithWeather(Projection(12, TEXT("level_default")), TEXT("clear"), TEXT("medium")));
    Env->SetTemporaryWeather(WeatherOf(EOntoTwinWeatherType::Fog, EOntoTwinWeatherIntensity::Heavy));
    Env->ApplyRuntimeProjection(WithWeather(Projection(13, TEXT("level_default")), TEXT("clear"), TEXT("light")));
    TestTrue(TEXT("Clear intensity change keeps temporary weather"), Env->IsWeatherTemporary());

    // If the provider stops allowing this map, heartbeat stops reporting weather_temporary.
    Provider.bAvailable = false;
    TestFalse(TEXT("Unavailable map clears heartbeat weather_temporary"),
        Env->BuildHeartbeatStatus()->GetBoolField(TEXT("weather_temporary")));
    Provider.bAvailable = true;

    // A fogless map still renders weather fog on demand and hides it on Clear.
    FEnvironmentTestWorld Fogless(EComponentMobility::Movable, false);
    Fogless.Environment->ApplyRuntimeProjection(WithWeather(Projection(1, TEXT("level_default")), TEXT("fog"), TEXT("heavy")));
    TestTrue(TEXT("Fogless map spawns visible WeatherFog for FogDensityAdd"),
        Fogless.Environment->GetWeatherFogComponent() != nullptr
        && Fogless.Environment->GetWeatherFogComponent()->IsVisible()
        && FMath::IsNearlyEqual(Fogless.Environment->GetWeatherFogComponent()->FogDensity, 0.08f, 0.0001f));
    Fogless.Environment->ApplyRuntimeProjection(WithWeather(Projection(2, TEXT("level_default")), TEXT("clear"), TEXT("medium")));
    TestTrue(TEXT("Clear hides WeatherFog on fogless map"),
        Fogless.Environment->GetWeatherFogComponent() != nullptr
        && !Fogless.Environment->GetWeatherFogComponent()->IsVisible());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinWeatherIdTest,
    "OntoTwin.Weather.IdsMatchBackend",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinWeatherIdTest::RunTest(const FString& Parameters)
{
    // Must equal WEATHER_TYPES / WEATHER_INTENSITIES in backend/scene_presentation/validators.py.
    TArray<FString> Types;
    for (const EOntoTwinWeatherType Type : UOntoTwinEnvironmentComponent::AllWeatherTypes())
    {
        Types.Add(UOntoTwinEnvironmentComponent::WeatherTypeId(Type));
        EOntoTwinWeatherType Parsed;
        TestTrue(TEXT("Type id parses back"), UOntoTwinEnvironmentComponent::ParseWeatherTypeId(Types.Last(), Parsed) && Parsed == Type);
    }
    TestEqual(TEXT("Weather type ids"), Types,
        TArray<FString>{TEXT("clear"), TEXT("overcast"), TEXT("fog"), TEXT("rain"), TEXT("snow")});
    TArray<FString> Intensities;
    for (const EOntoTwinWeatherIntensity Intensity : UOntoTwinEnvironmentComponent::AllWeatherIntensities())
    {
        Intensities.Add(UOntoTwinEnvironmentComponent::WeatherIntensityId(Intensity));
    }
    TestEqual(TEXT("Weather intensity ids"), Intensities, TArray<FString>{TEXT("light"), TEXT("medium"), TEXT("heavy")});
    TestEqual(TEXT("Label"), UOntoTwinEnvironmentComponent::WeatherLabel(
        WeatherOf(EOntoTwinWeatherType::Rain, EOntoTwinWeatherIntensity::Heavy)), FString(TEXT("雨 · 大")));
    TestEqual(TEXT("Clear has no strength"), UOntoTwinEnvironmentComponent::WeatherLabel(
        WeatherOf(EOntoTwinWeatherType::Clear, EOntoTwinWeatherIntensity::Heavy)), FString(TEXT("晴")));
    FOntoTwinWeatherLightingModifier Wild;
    Wild.SunIntensityScale = 9.0f;
    Wild.SkyLightIntensityScale = -1.0f;
    Wild.FogDensityAdd = std::numeric_limits<float>::quiet_NaN();
    const FOntoTwinWeatherLightingModifier Safe = Wild.Clamped();
    TestTrue(TEXT("Provider values are clamped"), Safe.SunIntensityScale == 1.5f
        && Safe.SkyLightIntensityScale == 0.0f && Safe.FogDensityAdd == 0.0f);
    return true;
}

#endif
