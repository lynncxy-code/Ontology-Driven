#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "ScenePresentation/OntoTwinEnvironmentComponent.h"
#include "ScenePresentation/OntoTwinRuntimeSessionSubsystem.h"

#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/PostProcessComponent.h"
#include "Components/SkyLightComponent.h"
#include "Engine/DirectionalLight.h"
#include "Engine/ExponentialHeightFog.h"
#include "Engine/SkyLight.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"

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

#endif
