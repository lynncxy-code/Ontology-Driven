#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "OntoTwinUDSWeatherActor.h"
#include "OntoTwinWeatherUDSModule.h"
#include "OntoTwinWeatherUDSSettings.h"
#include "ScenePresentation/OntoTwinEnvironmentComponent.h"
#include "ScenePresentation/OntoTwinWeatherProvider.h"

#include "Camera/PlayerCameraManager.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "Engine/DirectionalLight.h"
#include "Engine/ExponentialHeightFog.h"
#include "Engine/SkyLight.h"
#include "Engine/World.h"
#include "Features/IModularFeatures.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "Modules/ModuleManager.h"
#include "NiagaraComponent.h"

namespace
{
struct FUDSWeatherTestWorld
{
    UWorld* World = nullptr;
    UDirectionalLightComponent* Sun = nullptr;
    USkyLightComponent* Sky = nullptr;
    UExponentialHeightFogComponent* Fog = nullptr;
    UOntoTwinEnvironmentComponent* Environment = nullptr;

    FUDSWeatherTestWorld()
    {
        const auto Settings = UWorld::InitializationValues().AllowAudioPlayback(false)
            .CreatePhysicsScene(true).CreateNavigation(false).CreateAISystem(false);
        World = UWorld::CreateWorld(EWorldType::Game, false, NAME_None,
            nullptr, true, ERHIFeatureLevel::Num, &Settings);

        ADirectionalLight* SunActor = World->SpawnActor<ADirectionalLight>();
        Sun = CastChecked<UDirectionalLightComponent>(SunActor->GetLightComponent());
        Sun->SetMobility(EComponentMobility::Movable);
        Sun->SetWorldRotation(FRotator(-40.0f, 110.0f, 0.0f));
        Sun->SetIntensity(8.0f);
        Sun->SetLightColor(FLinearColor::FromSRGBColor(FColor(255, 245, 230)));

        Sky = World->SpawnActor<ASkyLight>()->GetLightComponent();
        Sky->SetMobility(EComponentMobility::Movable);
        Sky->SetIntensity(1.2f);

        Fog = World->SpawnActor<AExponentialHeightFog>()->GetComponent();
        Fog->SetFogDensity(0.01f);

        AActor* Owner = World->SpawnActor<AActor>();
        Owner->SetRootComponent(NewObject<USceneComponent>(Owner, TEXT("Root")));
        Owner->GetRootComponent()->RegisterComponent();
        Environment = NewObject<UOntoTwinEnvironmentComponent>(Owner);
        Environment->RegisterComponent();
        Environment->InitializeEnvironment();
        Environment->Recompose(TEXT("uds_test_begin"));
    }

    ~FUDSWeatherTestWorld()
    {
        World->DestroyWorld(false);
    }
};

FOntoTwinWeatherSettings MakeWeather(const EOntoTwinWeatherType Type, const EOntoTwinWeatherIntensity Intensity)
{
    FOntoTwinWeatherSettings S;
    S.Type = Type;
    S.Intensity = Intensity;
    return S;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinWeatherUDSRegistrationTest,
    "OntoTwin.Weather.UDS.RegistrationAndModifiers",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinWeatherUDSRegistrationTest::RunTest(const FString& Parameters)
{
    const TArray<IOntoTwinWeatherProvider*> Providers =
        IModularFeatures::Get().GetModularFeatureImplementations<IOntoTwinWeatherProvider>(
            IOntoTwinWeatherProvider::GetModularFeatureName());
    IOntoTwinWeatherProvider* UdsProvider = nullptr;
    for (IOntoTwinWeatherProvider* Provider : Providers)
    {
        if (Provider && Provider->GetWeatherProviderId() == TEXT("uds"))
        {
            UdsProvider = Provider;
            break;
        }
    }
    TestNotNull(TEXT("UDS weather provider is registered"), UdsProvider);

    // Every weather type x intensity returns monotonic, clamped modifiers.
    for (const EOntoTwinWeatherType Type : {
        EOntoTwinWeatherType::Overcast, EOntoTwinWeatherType::Fog,
        EOntoTwinWeatherType::Rain, EOntoTwinWeatherType::Snow})
    {
        const FOntoTwinWeatherLightingModifier Light =
            AOntoTwinUDSWeatherActor::ComputeLightingModifier(Type, EOntoTwinWeatherIntensity::Light);
        const FOntoTwinWeatherLightingModifier Med =
            AOntoTwinUDSWeatherActor::ComputeLightingModifier(Type, EOntoTwinWeatherIntensity::Medium);
        const FOntoTwinWeatherLightingModifier Heavy =
            AOntoTwinUDSWeatherActor::ComputeLightingModifier(Type, EOntoTwinWeatherIntensity::Heavy);
        TestTrue(TEXT("Sun dims monotonically with intensity"),
            Light.SunIntensityScale >= Med.SunIntensityScale && Med.SunIntensityScale >= Heavy.SunIntensityScale);
        TestTrue(TEXT("Fog increases monotonically with intensity"),
            Light.FogDensityAdd <= Med.FogDensityAdd && Med.FogDensityAdd <= Heavy.FogDensityAdd);
        TestTrue(TEXT("Heavy modifier is non-identity"), !Heavy.IsIdentity());
    }
    TestTrue(TEXT("Clear modifier is identity"),
        AOntoTwinUDSWeatherActor::ComputeLightingModifier(
            EOntoTwinWeatherType::Clear, EOntoTwinWeatherIntensity::Heavy).IsIdentity());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinWeatherUDSFullCycleTest,
    "OntoTwin.Weather.UDS.FullCycleAndCameraTracking",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinWeatherUDSFullCycleTest::RunTest(const FString& Parameters)
{
    if (!UOntoTwinWeatherUDSSettings::AreRequiredUdsAssetsPresent())
    {
        AddInfo(TEXT("UDS 9.x Content/UltraDynamicSky assets not present in this host; skipping live UDS asset cycle."));
        return true;
    }

    FUDSWeatherTestWorld Test;
    UOntoTwinEnvironmentComponent* Env = Test.Environment;
    const float OrigSun = Test.Sun->Intensity;
    const FColor OrigSunColor = Test.Sun->LightColor;
    const FRotator OrigSunRot = Test.Sun->GetComponentRotation();
    const float OrigSky = Test.Sky->Intensity;
    const float OrigFog = Test.Fog->FogDensity;

    TestTrue(TEXT("UDS assets present: weather is available"), Env->IsWeatherAvailable());

    FOntoTwinWeatherUDSModule& UdsModule = FModuleManager::GetModuleChecked<FOntoTwinWeatherUDSModule>(TEXT("OntoTwinWeather_UDS"));

    // Spawn a PlayerController with a PlayerCameraManager to verify camera tracking.
    APlayerController* PC = Test.World->SpawnActor<APlayerController>();
    TestNotNull(TEXT("Spawned test PlayerController"), PC);
    if (PC)
    {
        PC->SpawnPlayerCameraManager();
    }

    // Exercise all 4 non-clear weather types x 3 intensities through UOntoTwinEnvironmentComponent.
    for (const EOntoTwinWeatherType Type : {
        EOntoTwinWeatherType::Overcast, EOntoTwinWeatherType::Fog,
        EOntoTwinWeatherType::Rain, EOntoTwinWeatherType::Snow})
    {
        for (const EOntoTwinWeatherIntensity Intensity : UOntoTwinEnvironmentComponent::AllWeatherIntensities())
        {
            Env->SetTemporaryWeather(MakeWeather(Type, Intensity));
            AOntoTwinUDSWeatherActor* Actor = UdsModule.FindWeatherActor(Test.World);
            TestNotNull(TEXT("Weather actor spawned for non-clear weather"), Actor);
            if (!Actor) continue;
            TestEqual(TEXT("Weather actor tracks active type"), Actor->GetActiveWeatherType(), Type);
            TestEqual(TEXT("Weather actor tracks active intensity"), Actor->GetActiveWeatherIntensity(), Intensity);
            TestTrue(TEXT("Sun dimmed via single lighting pipeline"), Test.Sun->Intensity < OrigSun);
            TestTrue(TEXT("Fog increased via single lighting pipeline"), Test.Fog->FogDensity > OrigFog);
            if (Type == EOntoTwinWeatherType::Rain || Type == EOntoTwinWeatherType::Snow)
            {
                TestNotNull(TEXT("Rain/Snow activates Niagara component"), Actor->GetActiveNiagaraComponent());
            }
            else
            {
                TestNull(TEXT("Overcast/Fog has no active precipitation Niagara"), Actor->GetActiveNiagaraComponent());
            }
            TestNotNull(TEXT("Volumetric cloud component active"), Actor->GetVolumetricCloudComponent());
        }
    }

    // Verify camera tracking updates when PlayerCameraManager moves (simulating camera mode switches).
    Env->SetTemporaryWeather(MakeWeather(EOntoTwinWeatherType::Rain, EOntoTwinWeatherIntensity::Heavy));
    AOntoTwinUDSWeatherActor* WeatherActor = UdsModule.FindWeatherActor(Test.World);
    TestNotNull(TEXT("Weather actor present for camera tracking check"), WeatherActor);
    if (WeatherActor && PC && PC->PlayerCameraManager)
    {
        FMinimalViewInfo ViewA;
        ViewA.Location = FVector(1200.0f, -800.0f, 350.0f);
        ViewA.Rotation = FRotator(-15.0f, 45.0f, 0.0f);
        PC->PlayerCameraManager->SetCameraCachePOV(ViewA);
        WeatherActor->UpdateCameraTracking();
        TestTrue(TEXT("Weather actor follows camera target A"),
            WeatherActor->GetActorLocation().Equals(ViewA.Location, 1.0f));
        TestTrue(TEXT("Tracked forward matches camera target A"),
            WeatherActor->GetTrackedCameraForward().Equals(ViewA.Rotation.Vector().GetSafeNormal(), 0.01f));

        FMinimalViewInfo ViewB;
        ViewB.Location = FVector(-4500.0f, 2300.0f, 900.0f);
        ViewB.Rotation = FRotator(-60.0f, -120.0f, 0.0f);
        PC->PlayerCameraManager->SetCameraCachePOV(ViewB);
        WeatherActor->UpdateCameraTracking();
        TestTrue(TEXT("Weather actor follows switched camera target B"),
            WeatherActor->GetActorLocation().Equals(ViewB.Location, 1.0f));
        TestTrue(TEXT("Tracked forward matches camera target B"),
            WeatherActor->GetTrackedCameraForward().Equals(ViewB.Rotation.Vector().GetSafeNormal(), 0.01f));
    }

    // Stack with Night lighting preset, then return to Clear + LevelDefault: must restore exact original values.
    Env->SetTemporaryPreset(EOntoTwinLightingPreset::Night);
    Env->RestoreWebSettings();
    Env->RestoreWebWeather();
    TestNull(TEXT("Clear destroys spawned UDS weather actor"), UdsModule.FindWeatherActor(Test.World));
    TestEqual(TEXT("Sun intensity restored exactly"), Test.Sun->Intensity, OrigSun);
    TestTrue(TEXT("Sun color restored exactly"), Test.Sun->LightColor == OrigSunColor);
    TestTrue(TEXT("Sun rotation restored exactly"), Test.Sun->GetComponentRotation().Equals(OrigSunRot, 0.01f));
    TestEqual(TEXT("Sky light restored exactly"), Test.Sky->Intensity, OrigSky);
    TestEqual(TEXT("Fog density restored exactly"), Test.Fog->FogDensity, OrigFog);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinWeatherUDSCookAndMissingAssetsTest,
    "OntoTwin.Weather.UDS.CookListAndMissingAssetsGuard",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinWeatherUDSCookAndMissingAssetsTest::RunTest(const FString& Parameters)
{
    UOntoTwinWeatherUDSSettings* Settings = GetMutableDefault<UOntoTwinWeatherUDSSettings>();
    const FString OrigRoot = Settings->UdsContentRoot;

    // Missing UDS root -> AreRequiredUdsAssetsPresent is false, IsAvailable returns false cleanly without crash.
    Settings->UdsContentRoot = TEXT("/Game/NonExistentUDSFolder");
    TestFalse(TEXT("Missing UDS folder detected"), UOntoTwinWeatherUDSSettings::AreRequiredUdsAssetsPresent());
    FUDSWeatherTestWorld Test;
    TestFalse(TEXT("Environment reports unavailable when UDS folder missing"), Test.Environment->IsWeatherAvailable());

    Settings->UdsContentRoot = OrigRoot;
    if (UOntoTwinWeatherUDSSettings::AreRequiredUdsAssetsPresent())
    {
        TArray<FName> CookPackages;
        UOntoTwinWeatherUDSSettings::CollectCookPackages(CookPackages);
        TestTrue(TEXT("Cook list registers UDS Rain Niagara"),
            CookPackages.Contains(FName(*Settings->UdsPackagePath(TEXT("Particles/Rain")))));
        TestTrue(TEXT("Cook list registers UDS Snow Niagara"),
            CookPackages.Contains(FName(*Settings->UdsPackagePath(TEXT("Particles/Snow")))));
        TestTrue(TEXT("Cook list registers UDS Volumetric Clouds material"),
            CookPackages.Contains(FName(*Settings->UdsPackagePath(TEXT("Materials/Material_Instances/Volumetric_Clouds_default")))));
    }
    return true;
}

#endif
