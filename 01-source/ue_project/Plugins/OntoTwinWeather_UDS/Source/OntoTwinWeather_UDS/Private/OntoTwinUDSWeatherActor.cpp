#include "OntoTwinUDSWeatherActor.h"

#include "OntoTwinWeatherUDSSettings.h"

#include "Camera/PlayerCameraManager.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SceneComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "Engine/EngineTypes.h"
#include "Engine/Texture.h"
#include "Engine/Texture2D.h"
#include "Engine/VolumeTexture.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/KismetMaterialLibrary.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialParameterCollection.h"
#include "NiagaraComponent.h"
#include "NiagaraSystem.h"
#if !UE_BUILD_SHIPPING
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Paths.h"
#include "RenderCore.h"
#include "ScenePresentation/OntoTwinEnvironmentComponent.h"
#include "UnrealClient.h"
#endif

namespace
{
struct FWeatherPresetProfile
{
    float SunScale = 1.0f;
    float SkyScale = 1.0f;
    float FogDensityAdd = 0.0f;
    float CloudCoverage = 0.0f;   // UDS 0..10 scale
    float RainAmount = 0.0f;      // UDS 0..10 scale
    float SnowAmount = 0.0f;      // UDS 0..10 scale
};

int32 IntensityIndex(const EOntoTwinWeatherIntensity Intensity)
{
    switch (Intensity)
    {
    case EOntoTwinWeatherIntensity::Light: return 0;
    case EOntoTwinWeatherIntensity::Heavy: return 2;
    default: return 1;
    }
}

FWeatherPresetProfile ProfileFor(
    const EOntoTwinWeatherType Type, const EOntoTwinWeatherIntensity Intensity)
{
    const int32 Idx = IntensityIndex(Intensity);
    switch (Type)
    {
    case EOntoTwinWeatherType::Overcast:
    {
        static const FWeatherPresetProfile Table[3] = {
            { 0.72f, 0.90f, 0.004f, 5.0f, 0.0f, 0.0f },  // Light
            { 0.50f, 0.80f, 0.008f, 7.5f, 0.0f, 0.0f },  // Medium
            { 0.32f, 0.68f, 0.015f, 9.2f, 0.0f, 0.0f },  // Heavy
        };
        return Table[Idx];
    }
    case EOntoTwinWeatherType::Fog:
    {
        static const FWeatherPresetProfile Table[3] = {
            { 0.78f, 0.92f, 0.025f, 2.5f, 0.0f, 0.0f },  // Light
            { 0.58f, 0.85f, 0.060f, 4.0f, 0.0f, 0.0f },  // Medium
            { 0.40f, 0.75f, 0.130f, 5.5f, 0.0f, 0.0f },  // Heavy
        };
        return Table[Idx];
    }
    case EOntoTwinWeatherType::Rain:
    {
        static const FWeatherPresetProfile Table[3] = {
            { 0.65f, 0.86f, 0.008f, 6.0f, 3.5f, 0.0f },  // Light
            { 0.45f, 0.74f, 0.018f, 7.8f, 7.0f, 0.0f },  // Medium
            { 0.28f, 0.62f, 0.035f, 9.2f, 10.0f, 0.0f }, // Heavy
        };
        return Table[Idx];
    }
    case EOntoTwinWeatherType::Snow:
    {
        static const FWeatherPresetProfile Table[3] = {
            { 0.74f, 0.92f, 0.010f, 6.0f, 0.0f, 3.5f },  // Light
            { 0.56f, 0.84f, 0.024f, 8.2f, 0.0f, 6.8f },  // Medium
            { 0.38f, 0.74f, 0.048f, 9.6f, 0.0f, 10.0f }, // Heavy
        };
        return Table[Idx];
    }
    default:
        return FWeatherPresetProfile();
    }
}

// Mirrors UDW 9.6 Rain/Snow Spawn Rate curves:
//   Rain: BaseCount * pow(Rain / 10, 1.7)
//   Snow: BaseCount * pow(Snow / 10, 1.5)
float ComputeUdsRainSpawnRate(const float Rain0to10, const float Multiplier)
{
    if (Rain0to10 <= 0.0f) return 0.0f;
    const float Normalized = FMath::Clamp(Rain0to10 / 10.0f, 0.0f, 1.0f);
    return 20000.0f * FMath::Pow(Normalized, 1.7f) * FMath::Clamp(Multiplier, 0.1f, 2.0f);
}

float ComputeUdsSnowSpawnRate(const float Snow0to10, const float Multiplier)
{
    if (Snow0to10 <= 0.0f) return 0.0f;
    const float Normalized = FMath::Clamp(Snow0to10 / 10.0f, 0.0f, 1.0f);
    return 20000.0f * FMath::Pow(Normalized, 1.5f) * FMath::Clamp(Multiplier, 0.1f, 2.0f);
}
}

AOntoTwinUDSWeatherActor::AOntoTwinUDSWeatherActor()
{
    // Tick after camera updates so default camera, god view, roaming pawn and
    // F10 editor camera never lag by a frame.
    PrimaryActorTick.bCanEverTick = true;
    PrimaryActorTick.TickGroup = TG_PostUpdateWork;
    PrimaryActorTick.bStartWithTickEnabled = false;

    Root = CreateDefaultSubobject<USceneComponent>(TEXT("WeatherRoot"));
    SetRootComponent(Root);
}

FOntoTwinWeatherLightingModifier AOntoTwinUDSWeatherActor::ComputeLightingModifier(
    const EOntoTwinWeatherType Type, const EOntoTwinWeatherIntensity Intensity)
{
    const FWeatherPresetProfile Profile = ProfileFor(Type, Intensity);
    FOntoTwinWeatherLightingModifier Modifier;
    Modifier.SunIntensityScale = Profile.SunScale;
    Modifier.SkyLightIntensityScale = Profile.SkyScale;
    Modifier.FogDensityAdd = Profile.FogDensityAdd;
    return Modifier.Clamped();
}

void AOntoTwinUDSWeatherActor::LoadMaterialCollections()
{
    const UOntoTwinWeatherUDSSettings* Settings = GetDefault<UOntoTwinWeatherUDSSettings>();
    if (!Settings) return;
    if (!WeatherMPC)
    {
        WeatherMPC = LoadObject<UMaterialParameterCollection>(
            nullptr, *Settings->UdsObjectPath(TEXT("Materials/Weather/UltraDynamicWeather_Parameters")));
    }
    if (!ParticleMPC)
    {
        ParticleMPC = LoadObject<UMaterialParameterCollection>(
            nullptr, *Settings->UdsObjectPath(TEXT("Particles/UDW_WeatherParticle_Parameters")));
    }
    if (!CloudsMPC)
    {
        CloudsMPC = LoadObject<UMaterialParameterCollection>(
            nullptr, *Settings->UdsObjectPath(TEXT("Materials/Material_Functions/UDS_VolumetricClouds_MPC")));
    }
}

void AOntoTwinUDSWeatherActor::ConfigureSharedNiagaraParameters(UNiagaraComponent* Component) const
{
    if (!Component) return;
    const UOntoTwinWeatherUDSSettings* Settings = GetDefault<UOntoTwinWeatherUDSSettings>();
    const EOntoTwinUDSParticleCollisionMode Mode = Settings
        ? Settings->CollisionMode : EOntoTwinUDSParticleCollisionMode::SimpleCollision;
    const bool bCollisionEnabled = Mode != EOntoTwinUDSParticleCollisionMode::NoCollision;
    const bool bDistanceField = Mode == EOntoTwinUDSParticleCollisionMode::DistanceFieldCollision;
    const float MaxSpawnDist = Settings ? Settings->MaxSpawnDistanceCm : 2200.0f;
    const float SpawnBoxHeight = Settings ? Settings->SpawnBoxHeightCm : 700.0f;
    const float CeilingCheck = Settings ? Settings->CeilingCheckHeightCm : 8000.0f;

    constexpr int32 BufferLength = 2000;
    constexpr float BufferPeriod = 1.0f;

    Component->SetVariableFloat(TEXT("User.Camera Forward Offset"), 50.0f);
    Component->SetVariableFloat(TEXT("User.Ceiling Check Height"), CeilingCheck);
    Component->SetVariableFloat(TEXT("User.Max Spawn Distance"), MaxSpawnDist);
    Component->SetVariableFloat(TEXT("User.Minimum View Distance"), 45.0f);
    Component->SetVariableFloat(TEXT("User.Spawn Box Height"), SpawnBoxHeight);
    Component->SetVariableFloat(TEXT("User.Spawn Distance Distribution"), 1.0f);
    Component->SetVariableVec3(TEXT("User.World Spawn Offset"), FVector::ZeroVector);
    Component->SetVariableFloat(TEXT("User.Forward Spawn Bias"), 0.9f);
    Component->SetVariableFloat(TEXT("User.Camera Affects Sprite Angle"), 1.0f);
    Component->SetVariableFloat(TEXT("User.Motion Stretching"), 1.0f);
    Component->SetVariableFloat(TEXT("User.Alpha Scale Max Distance"), 2500.0f);
    Component->SetVariableFloat(TEXT("User.Alpha Scale Multiplier"), 3.0f);
    Component->SetVariableBool(TEXT("User.Use Water Level"), false);
    Component->SetVariableBool(TEXT("User.Override Camera Transform"), true);
    Component->SetVariableBool(TEXT("User.Particle Collision Enabled"), bCollisionEnabled);
    Component->SetVariableInt(TEXT("User.Particle Collision Channel"), static_cast<int32>(ECC_Visibility));
    Component->SetVariableInt(TEXT("User.Particle Paths Count"), BufferLength);
    Component->SetVariableFloat(TEXT("User.CPU Spawn Rate"), static_cast<float>(BufferLength) / BufferPeriod);
    Component->SetVariableFloat(TEXT("User.GPU Buffer Period"), BufferPeriod);
    Component->SetVariableFloat(TEXT("User.Custom Time Dilation"), 1.0f);

    // UDW 9.6 switches between CPU_Collision (Simple Collision traces) and
    // GPU_Collision (Global Distance Fields) via emitter enable flags.
    Component->SetEmitterEnable(TEXT("CPU_Collision"), bCollisionEnabled && !bDistanceField);
    Component->SetEmitterEnable(TEXT("GPU_Collision"), bCollisionEnabled && bDistanceField);
}

void AOntoTwinUDSWeatherActor::EnsureRainComponent()
{
    if (RainComponent) return;
    const UOntoTwinWeatherUDSSettings* Settings = GetDefault<UOntoTwinWeatherUDSSettings>();
    if (!Settings) return;
    if (!CachedRainSystem)
    {
        CachedRainSystem = LoadObject<UNiagaraSystem>(nullptr, *Settings->UdsObjectPath(TEXT("Particles/Rain")));
    }
    if (!CachedRainSystem)
    {
        UE_LOG(LogTemp, Warning, TEXT("[OT-Weather-UDS] failed to load UDS Rain Niagara system at %s"),
            *Settings->UdsObjectPath(TEXT("Particles/Rain")));
        return;
    }

    RainComponent = NewObject<UNiagaraComponent>(this, TEXT("OntoTwinUDSRain"), RF_Transient);
    RainComponent->bAutoActivate = false;
    RainComponent->SetupAttachment(Root);
    RainComponent->RegisterComponent();
    RainComponent->SetAsset(CachedRainSystem, true);

    ConfigureSharedNiagaraParameters(RainComponent);

    // PRD E1: no puddles/wet decals, no wind, no thunder/sound.
    const bool bSplashes = Settings->bEnableRainSplashes;
    RainComponent->SetEmitterEnable(TEXT("GPU_Drop_Decal"), false);
    RainComponent->SetEmitterEnable(TEXT("GPU_Rain_Ripples"), false);
    RainComponent->SetEmitterEnable(TEXT("GPU_Splashes"), bSplashes);
    RainComponent->SetEmitterEnable(TEXT("GPU_Splash_Droplets"), bSplashes);
    RainComponent->SetVariableBool(TEXT("User.Raindrop Decals"), false);
    RainComponent->SetVariableBool(TEXT("User.Use Splash Droplets"), bSplashes);
    RainComponent->SetVariableFloat(TEXT("User.Splash Percentage"), bSplashes ? 0.65f : 0.0f);
    RainComponent->SetVariableFloat(TEXT("User.Splash Duplicate Range"), 22.0f);
    RainComponent->SetVariableFloat(TEXT("User.Splash Min Z"), 0.02f);
    RainComponent->SetVariableFloat(TEXT("User.SplashParticleSize"), 1.0f);
    RainComponent->SetVariableFloat(TEXT("User.Splash Droplets Scale"), 1.0f);
    RainComponent->SetVariableFloat(TEXT("User.Sprite Scale"), 1.0f);
    RainComponent->SetVariableFloat(TEXT("User.Sprite Alpha"), 1.0f);
    RainComponent->SetVariableFloat(TEXT("User.Rain Sparkle"), 4.0f);
    RainComponent->SetVariableFloat(TEXT("User.Wind Velocity Scale"), 0.0f);
    RainComponent->SetVariableFloat(TEXT("User.Velocity Randomization Scale"), 0.6f);

    // Bind UDS 9.6 rain & splash materials explicitly so packaged builds never fall back to DefaultMaterial.
    if (UMaterialInterface* RainMat = LoadObject<UMaterialInterface>(
        nullptr, *Settings->UdsObjectPath(TEXT("Materials/Weather/Rain_ParticleMat"))))
    {
        RainComponent->SetVariableMaterial(TEXT("User.Rain Sprite Material"), RainMat);
    }
    if (UMaterialInterface* SplashMat = LoadObject<UMaterialInterface>(
        nullptr, *Settings->UdsObjectPath(TEXT("Materials/Weather/Splash_ParticleMat"))))
    {
        RainComponent->SetVariableMaterial(TEXT("User.Splash Material"), SplashMat);
    }
    if (UMaterialInterface* SplashDropMat = LoadObject<UMaterialInterface>(
        nullptr, *Settings->UdsObjectPath(TEXT("Materials/Weather/Splash_Droplet_Particle"))))
    {
        RainComponent->SetVariableMaterial(TEXT("User.Splash Droplet Material"), SplashDropMat);
    }
}

void AOntoTwinUDSWeatherActor::EnsureSnowComponent()
{
    if (SnowComponent) return;
    const UOntoTwinWeatherUDSSettings* Settings = GetDefault<UOntoTwinWeatherUDSSettings>();
    if (!Settings) return;
    if (!CachedSnowSystem)
    {
        CachedSnowSystem = LoadObject<UNiagaraSystem>(nullptr, *Settings->UdsObjectPath(TEXT("Particles/Snow")));
    }
    if (!CachedSnowSystem)
    {
        UE_LOG(LogTemp, Warning, TEXT("[OT-Weather-UDS] failed to load UDS Snow Niagara system at %s"),
            *Settings->UdsObjectPath(TEXT("Particles/Snow")));
        return;
    }

    SnowComponent = NewObject<UNiagaraComponent>(this, TEXT("OntoTwinUDSSnow"), RF_Transient);
    SnowComponent->bAutoActivate = false;
    SnowComponent->SetupAttachment(Root);
    SnowComponent->RegisterComponent();
    SnowComponent->SetAsset(CachedSnowSystem, true);

    ConfigureSharedNiagaraParameters(SnowComponent);

    // PRD E1: no snow accumulation / stuck decals, no wind.
    SnowComponent->SetEmitterEnable(TEXT("GPU_Stuck_Snow"), false);
    SnowComponent->SetVariableBool(TEXT("User.Stuck Snow Enabled"), false);
    SnowComponent->SetVariableFloat(TEXT("User.Particles Stick Time"), 0.0f);
    SnowComponent->SetVariableFloat(TEXT("User.Sprite Scale"), 1.0f);
    SnowComponent->SetVariableFloat(TEXT("User.Sprite Alpha"), 1.0f);
    SnowComponent->SetVariableFloat(TEXT("User.Snow_Twirl"), 1.0f);
    SnowComponent->SetVariableFloat(TEXT("User.Wind Velocity Scale"), 0.0f);
    SnowComponent->SetVariableFloat(TEXT("User.Velocity Randomization Scale"), 0.8f);

    if (UMaterialInterface* SnowMat = LoadObject<UMaterialInterface>(
        nullptr, *Settings->UdsObjectPath(TEXT("Materials/Weather/Snow_ParticleMat"))))
    {
        SnowComponent->SetVariableMaterial(TEXT("User.Snow Sprite Material"), SnowMat);
    }
}

void AOntoTwinUDSWeatherActor::DeactivateParticles()
{
    if (RainComponent)
    {
        RainComponent->SetVariableFloat(TEXT("User.Spawn Rate"), 0.0f);
        RainComponent->DeactivateImmediate();
        RainComponent->SetVisibility(false);
    }
    if (SnowComponent)
    {
        SnowComponent->SetVariableFloat(TEXT("User.Spawn Rate"), 0.0f);
        SnowComponent->DeactivateImmediate();
        SnowComponent->SetVisibility(false);
    }
    ActiveNiagara = nullptr;
}

bool AOntoTwinUDSWeatherActor::LevelHasExternalVolumetricCloud() const
{
    UWorld* World = GetWorld();
    if (!World) return false;
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        AActor* Actor = *It;
        if (!Actor || Actor == this) continue;
        if (const UVolumetricCloudComponent* Existing = Actor->FindComponentByClass<UVolumetricCloudComponent>())
        {
            if (Existing->IsRegistered() && Existing->IsVisible())
            {
                return true;
            }
        }
    }
    return false;
}

void AOntoTwinUDSWeatherActor::ApplyClouds(const float CloudCoverage0to10)
{
    ActiveCloudCoverage = FMath::Clamp(CloudCoverage0to10, 0.0f, 10.0f);
    const UOntoTwinWeatherUDSSettings* Settings = GetDefault<UOntoTwinWeatherUDSSettings>();
    if (!Settings || !Settings->bEnableVolumetricClouds || ActiveCloudCoverage <= KINDA_SMALL_NUMBER)
    {
        ClearClouds();
        return;
    }
    if (!VolumetricCloud && LevelHasExternalVolumetricCloud())
    {
        UE_LOG(LogTemp, Log, TEXT("[OT-Weather-UDS] level already has a VolumetricCloudComponent; skipping UDS cloud spawn"));
        return;
    }
    if (!VolumetricCloud)
    {
        UMaterialInterface* CloudMat = LoadObject<UMaterialInterface>(
            nullptr, *Settings->UdsObjectPath(TEXT("Materials/Material_Instances/Volumetric_Clouds_default")));
        if (!CloudMat)
        {
            UE_LOG(LogTemp, Warning, TEXT("[OT-Weather-UDS] UDS Volumetric_Clouds_default material not found; clouds skipped"));
            return;
        }
        CloudMID = UMaterialInstanceDynamic::Create(CloudMat, this);
        if (CloudMID)
        {
            CloudMID->SetScalarParameterValue(TEXT("Path Tracer"), 0.0f);
            if (UTexture* Tex = LoadObject<UTexture2D>(nullptr, *Settings->UdsObjectPath(TEXT("Textures/Clouds/CloudsTurbulence"))))
                CloudMID->SetTextureParameterValue(TEXT("2D Turbulence"), Tex);
            if (UTexture* Tex = LoadObject<UTexture2D>(nullptr, *Settings->UdsObjectPath(TEXT("Textures/Volumetric_Clouds/Cloud_Profile"))))
                CloudMID->SetTextureParameterValue(TEXT("Cloud_Profile"), Tex);
            if (UTexture* Tex = LoadObject<UVolumeTexture>(nullptr, *Settings->UdsObjectPath(TEXT("Textures/3D_Clouds/FormationVolume"))))
                CloudMID->SetTextureParameterValue(TEXT("Formation Texture"), Tex);
            if (UTexture* Tex = LoadObject<UVolumeTexture>(nullptr, *Settings->UdsObjectPath(TEXT("Textures/3D_Clouds/3D_Cells_64"))))
                CloudMID->SetTextureParameterValue(TEXT("3D_Texture"), Tex);
        }

        VolumetricCloud = NewObject<UVolumetricCloudComponent>(this, TEXT("OntoTwinUDSClouds"), RF_Transient);
        VolumetricCloud->SetupAttachment(Root);
        VolumetricCloud->SetLayerBottomAltitude(0.6f);
        VolumetricCloud->SetLayerHeight(0.7f);
        VolumetricCloud->SetTracingStartMaxDistance(100.0f);
        VolumetricCloud->SetTracingMaxDistance(20.0f);
        VolumetricCloud->SetPlanetRadius(6360.0f);
        VolumetricCloud->SetGroundAlbedo(FColor(170, 170, 170, 255));
        VolumetricCloud->SetbUsePerSampleAtmosphericLightTransmittance(true);
        VolumetricCloud->SetViewSampleCountScale(FMath::Clamp(Settings->CloudViewSampleCountScale, 0.25f, 3.0f));
        VolumetricCloud->SetShadowViewSampleCountScale(0.4f);
        VolumetricCloud->SetShadowTracingDistance(0.156f);
        VolumetricCloud->SetStopTracingTransmittanceThreshold(0.005f);
        VolumetricCloud->SetMaterial(CloudMID ? static_cast<UMaterialInterface*>(CloudMID) : CloudMat);
        VolumetricCloud->RegisterComponent();
    }
    VolumetricCloud->SetVisibility(true);

    // Populate UDS_VolumetricClouds_MPC with UDS 9.6's calibrated constants & coverage curves.
    UWorld* World = GetWorld();
    if (World && CloudsMPC)
    {
        auto SetS = [World, this](const TCHAR* Name, const float Value)
        {
            UKismetMaterialLibrary::SetScalarParameterValue(World, CloudsMPC, Name, Value);
        };
        auto SetV = [World, this](const TCHAR* Name, const FLinearColor& Value)
        {
            UKismetMaterialLibrary::SetVectorParameterValue(World, CloudsMPC, Name, Value);
        };

        const float Density = FMath::Clamp(ActiveCloudCoverage * 0.345f, 0.0f, 3.0f);
        const float AlbedoScalar = FMath::Lerp(0.225f, 0.712f, FMath::Clamp((ActiveCloudCoverage - 4.5f) / 3.5f, 0.0f, 1.0f));

        SetS(TEXT("PhaseG"), 0.85f);
        SetS(TEXT("PhaseG2"), 0.40f);
        SetS(TEXT("Phase Blend"), 0.65f);
        SetS(TEXT("MultiScattering Contribution"), 0.85f);
        SetS(TEXT("MultiScattering Occlusion"), 0.50f);
        SetS(TEXT("Eccentricity"), 0.40f);
        SetS(TEXT("Reflection Density Scale"), 1.0f);
        SetS(TEXT("Floor Variation Color"), 0.96f);
        SetS(TEXT("Inner Emit Limit"), 0.20f);
        SetS(TEXT("Outer Emit Limit"), 0.07f);
        SetS(TEXT("Close Fade Offset"), 5000.0f);
        SetS(TEXT("Close Fade Distance"), 100000.0f);
        SetS(TEXT("Ambient Occlusion"), 1.0f);
        SetS(TEXT("Layer Scale"), 0.50f);
        SetS(TEXT("Clouds Scale"), 1200000.0f);
        SetS(TEXT("Layer2 X Scale"), 0.60f);
        SetS(TEXT("Layer2 Y Scale"), 1.40f);
        SetS(TEXT("Layer 2 MipOffset"), 1.0f);
        SetS(TEXT("Clouds B Speed"), 0.70f);
        SetS(TEXT("Cloud Density"), Density);
        SetS(TEXT("Layer 2 Density"), 0.0f);
        SetS(TEXT("Macro Scale"), 1.755f);
        SetS(TEXT("Macro Offset"), 0.52f);
        SetS(TEXT("Macro Variation"), 0.16f);
        SetS(TEXT("Cloud Coverage Target Opacity"), 1.0f);
        SetS(TEXT("Floor Variation Clear"), 0.08f);
        SetS(TEXT("Floor Variation Cloudy"), 0.64f);
        SetS(TEXT("HF Distortion"), 0.21f);
        SetS(TEXT("HF Octaves"), 2.0f);
        SetS(TEXT("HF Octave Zero Distance"), 130000.0f);
        SetS(TEXT("3D Erosion Power"), 3.0f);
        SetS(TEXT("3D Erosion"), 1.20f);
        SetS(TEXT("High Frequency Noise"), 0.24f);
        SetS(TEXT("Extinction Scale"), 10.0f);
        SetS(TEXT("Layer 2 Extinction"), 0.05f);
        SetS(TEXT("Bottom Altitude"), 60000.0f);
        SetS(TEXT("Top Altitude"), 130000.0f);
        SetS(TEXT("Shadows Altitude"), 77500.0f);
        SetS(TEXT("Cloud Shadow Falloff"), 15000.0f);
        SetS(TEXT("Cloud Layer Height"), 100000.0f);
        SetS(TEXT("Cloud Shadows Cancel"), 1.0f);
        SetS(TEXT("Volumetric Cloud Target Active"), 0.0f);

        SetV(TEXT("Albedo"), FLinearColor(AlbedoScalar, AlbedoScalar, AlbedoScalar, 1.0f));
        SetV(TEXT("3D Noise Scale"), FLinearColor(120000.0f, 120000.0f, 69600.0f, 1.0f));
        SetV(TEXT("Clouds Position Phase"), FLinearColor::Black);
        SetV(TEXT("Drawn Target Mapping"), FLinearColor::Black);
        UpdateCloudLightingAndDrift(0.0f);
    }
}

void AOntoTwinUDSWeatherActor::ClearClouds()
{
    ActiveCloudCoverage = 0.0f;
    if (VolumetricCloud)
    {
        VolumetricCloud->DestroyComponent();
        VolumetricCloud = nullptr;
    }
    CloudMID = nullptr;
    if (UWorld* World = GetWorld(); World && CloudsMPC)
    {
        UKismetMaterialLibrary::SetScalarParameterValue(World, CloudsMPC, TEXT("Cloud Density"), 0.0f);
    }
}

void AOntoTwinUDSWeatherActor::UpdateCloudLightingAndDrift(const float DeltaTime)
{
    UWorld* World = GetWorld();
    if (!World || !CloudsMPC || !VolumetricCloud || ActiveCloudCoverage <= KINDA_SMALL_NUMBER)
    {
        return;
    }
    CloudDriftElapsed += FMath::Clamp(DeltaTime, 0.0f, 0.25f);
    const float DriftX = -150.0f + CloudDriftElapsed * 180.0f;
    const float DriftY = 250.0f + CloudDriftElapsed * 75.0f;
    UKismetMaterialLibrary::SetVectorParameterValue(
        World, CloudsMPC, TEXT("Clouds Position"), FLinearColor(DriftX, DriftY, -90.0f, 1.0f));
    UKismetMaterialLibrary::SetVectorParameterValue(
        World, CloudsMPC, TEXT("Fog Position"), FLinearColor(DriftX, DriftY, -90.0f, 1.0f));

    // Read-only query of the level's primary directional light so cloud shading
    // adapts naturally across Day / Dusk / Night presets without touching any light.
    FVector SunDir(0.40f, -0.59f, 0.70f);
    float Brightness = 1.0f;
    UDirectionalLightComponent* PrimarySun = nullptr;
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        if (UDirectionalLightComponent* Dir = (*It)->FindComponentByClass<UDirectionalLightComponent>())
        {
            if (Dir->IsRegistered() && Dir->IsVisible())
            {
                if (!PrimarySun || (Dir->IsUsedAsAtmosphereSunLight() && !PrimarySun->IsUsedAsAtmosphereSunLight())
                    || Dir->Intensity > PrimarySun->Intensity)
                {
                    PrimarySun = Dir;
                }
            }
        }
    }
    if (PrimarySun)
    {
        SunDir = (-PrimarySun->GetForwardVector()).GetSafeNormal();
        Brightness = FMath::Clamp(PrimarySun->Intensity / 3.0f, 0.06f, 1.25f);
    }
    UKismetMaterialLibrary::SetVectorParameterValue(
        World, CloudsMPC, TEXT("Cloud Shadows Light Vector"), FLinearColor(SunDir.X, SunDir.Y, SunDir.Z, 0.0f));
    UKismetMaterialLibrary::SetVectorParameterValue(
        World, CloudsMPC, TEXT("Top Emissive Color"),
        FLinearColor(0.048f * Brightness, 0.052f * Brightness, 0.062f * Brightness, 1.45f));
    UKismetMaterialLibrary::SetVectorParameterValue(
        World, CloudsMPC, TEXT("Bottom Emissive Color"),
        FLinearColor(0.027f * Brightness, 0.042f * Brightness, 0.075f * Brightness, 0.45f));
}

void AOntoTwinUDSWeatherActor::ResetWeatherMpcState()
{
    UWorld* World = GetWorld();
    if (!World) return;
    if (WeatherMPC)
    {
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Wet"), 0.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Raining"), 0.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Snowy"), 0.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Snowing"), 0.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Dusty"), 0.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Wind Intensity"), 0.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Fog"), 0.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Cloud Coverage"), 0.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Weather Uses Water Level"), 0.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Water Level"), -10000000.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(
            World, WeatherMPC, TEXT("Weather Particle Collision Channel"), static_cast<float>(ECC_Visibility));
        UKismetMaterialLibrary::SetVectorParameterValue(
            World, WeatherMPC, TEXT("Wind Force"), FLinearColor(0.0f, 0.0f, 0.0f, 0.0f));
    }
    if (CloudsMPC)
    {
        UKismetMaterialLibrary::SetScalarParameterValue(World, CloudsMPC, TEXT("Cloud Density"), 0.0f);
    }
}

bool AOntoTwinUDSWeatherActor::ResolveCameraView(FVector& OutLocation, FVector& OutForward) const
{
    UWorld* World = GetWorld();
    if (!World) return false;
    APlayerController* PC = World->GetFirstPlayerController();
    if (!PC)
    {
        for (TActorIterator<APlayerController> It(World); It; ++It)
        {
            PC = *It;
            break;
        }
    }
    if (!PC) return false;

    if (const APlayerCameraManager* CameraManager = PC->PlayerCameraManager)
    {
        OutLocation = CameraManager->GetCameraLocation();
        OutForward = CameraManager->GetCameraRotation().Vector().GetSafeNormal();
        return true;
    }
    FRotator ViewRot = FRotator::ZeroRotator;
    PC->GetPlayerViewPoint(OutLocation, ViewRot);
    OutForward = ViewRot.Vector().GetSafeNormal();
    return true;
}

void AOntoTwinUDSWeatherActor::UpdateCameraTracking()
{
    FVector CamLoc = LastCameraLocation;
    FVector CamFwd = LastCameraForward;
    if (!ResolveCameraView(CamLoc, CamFwd))
    {
        return;
    }
    LastCameraLocation = CamLoc;
    LastCameraForward = CamFwd;
    SetActorLocation(CamLoc, false, nullptr, ETeleportType::TeleportPhysics);

    if (ActiveNiagara && ActiveNiagara->IsActive())
    {
        ActiveNiagara->SetVariableBool(TEXT("User.Override Camera Transform"), true);
        ActiveNiagara->SetVariablePosition(TEXT("User.Custom Camera Position"), CamLoc);
        ActiveNiagara->SetVariableVec3(TEXT("User.Custom Camera Forward"), CamFwd);
    }
}

FOntoTwinWeatherLightingModifier AOntoTwinUDSWeatherActor::ApplyWeather(
    const EOntoTwinWeatherType Type, const EOntoTwinWeatherIntensity Intensity)
{
    ActiveType = Type;
    ActiveIntensity = Intensity;
    LoadMaterialCollections();

    if (Type == EOntoTwinWeatherType::Clear)
    {
        ClearWeather();
        return FOntoTwinWeatherLightingModifier();
    }

    const FWeatherPresetProfile Profile = ProfileFor(Type, Intensity);
    const UOntoTwinWeatherUDSSettings* Settings = GetDefault<UOntoTwinWeatherUDSSettings>();
    UWorld* World = GetWorld();

    // Keep material puddles/snow-accumulation/wind disabled (PRD E1) while
    // updating Niagara NPC values (Snowing, Collision Channel, Water Level off).
    if (World && WeatherMPC)
    {
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Wet"), 0.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Raining"), 0.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Snowy"), 0.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Dusty"), 0.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Wind Intensity"), 0.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Weather Uses Water Level"), 0.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Water Level"), -10000000.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(
            World, WeatherMPC, TEXT("Weather Particle Collision Channel"), static_cast<float>(ECC_Visibility));
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Snowing"), Profile.SnowAmount);
        UKismetMaterialLibrary::SetScalarParameterValue(World, WeatherMPC, TEXT("Cloud Coverage"), Profile.CloudCoverage);
        UKismetMaterialLibrary::SetVectorParameterValue(
            World, WeatherMPC, TEXT("Wind Force"), FLinearColor(0.0f, 0.0f, 0.0f, 0.0f));
    }
    if (World && ParticleMPC)
    {
        UKismetMaterialLibrary::SetScalarParameterValue(World, ParticleMPC, TEXT("Rain Sprite Alpha"), 1.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, ParticleMPC, TEXT("Rain Refraction Intensity"), 1.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, ParticleMPC, TEXT("Rain Ambient Light Intensity"), 1.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, ParticleMPC, TEXT("Splash Sprite Alpha"), 1.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, ParticleMPC, TEXT("Scale Decal Alpha"), 0.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, ParticleMPC, TEXT("Snow Sprite Alpha"), 1.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, ParticleMPC, TEXT("Snow Ambient Light Intensity"), 1.0f);
        UKismetMaterialLibrary::SetScalarParameterValue(World, ParticleMPC, TEXT("Weather Particle DOF Scale"), 1.0f);
        UKismetMaterialLibrary::SetVectorParameterValue(World, ParticleMPC, TEXT("Rain Color"), FLinearColor::White);
        UKismetMaterialLibrary::SetVectorParameterValue(World, ParticleMPC, TEXT("Snow Color"), FLinearColor::White);
    }

    // 1) Volumetric clouds (UDS 9.6)
    ApplyClouds(Profile.CloudCoverage);

    // 2) Rain / Snow particles (UDS 9.6 Niagara)
    DeactivateParticles();
    if (Type == EOntoTwinWeatherType::Rain)
    {
        EnsureRainComponent();
        if (RainComponent)
        {
            const float SpawnRate = ComputeUdsRainSpawnRate(
                Profile.RainAmount, Settings ? Settings->RainSpawnMultiplier : 1.0f);
            RainComponent->SetVariableFloat(TEXT("User.Spawn Rate"), SpawnRate);
            RainComponent->SetVisibility(true);
            RainComponent->Activate(true);
            ActiveNiagara = RainComponent;
        }
    }
    else if (Type == EOntoTwinWeatherType::Snow)
    {
        EnsureSnowComponent();
        if (SnowComponent)
        {
            const float SpawnRate = ComputeUdsSnowSpawnRate(
                Profile.SnowAmount, Settings ? Settings->SnowSpawnMultiplier : 1.0f);
            SnowComponent->SetVariableFloat(TEXT("User.Spawn Rate"), SpawnRate);
            SnowComponent->SetVisibility(true);
            SnowComponent->Activate(true);
            ActiveNiagara = SnowComponent;
        }
    }

    // Sync camera immediately on frame 0 and enable per-frame tracking/cloud drift.
    UpdateCameraTracking();
    SetActorTickEnabled(ActiveNiagara != nullptr || VolumetricCloud != nullptr);

    return ComputeLightingModifier(Type, Intensity);
}

void AOntoTwinUDSWeatherActor::ClearWeather()
{
    ActiveType = EOntoTwinWeatherType::Clear;
    DeactivateParticles();
    ClearClouds();
    ResetWeatherMpcState();
    SetActorTickEnabled(false);
}

void AOntoTwinUDSWeatherActor::Tick(const float DeltaTime)
{
    Super::Tick(DeltaTime);
    UpdateCameraTracking();
    UpdateCloudLightingAndDrift(DeltaTime);
}

void AOntoTwinUDSWeatherActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    ClearWeather();
    Super::EndPlay(EndPlayReason);
}

#if !UE_BUILD_SHIPPING
namespace
{
// ot.Weather.CaptureTour [seconds_per_step] [quit]
// Cycles Clear -> Overcast/Fog/Rain/Snow -> Night+Rain -> Clear, captures PNGs
// under Saved/Screenshots/NEW17_UDS/ and logs median frame/GPU ms per stage.
FAutoConsoleCommandWithWorldAndArgs GWeatherCaptureTourCommand(
    TEXT("ot.Weather.CaptureTour"),
    TEXT("Cycle UDS weather presets, measure frame/GPU ms, save screenshots; optional: seconds, quit"),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        if (!World) return;
        const float Seconds = Args.Num() > 0 ? FMath::Max(2.0f, FCString::Atof(*Args[0])) : 4.0f;
        const bool bQuit = Args.Contains(TEXT("quit"));

        struct FStepSpec
        {
            const TCHAR* Name;
            EOntoTwinLightingPreset Preset;
            EOntoTwinWeatherType Type;
            EOntoTwinWeatherIntensity Intensity;
        };
        static const TArray<FStepSpec> Steps = {
            { TEXT("01_clear_before"),   EOntoTwinLightingPreset::LevelDefault, EOntoTwinWeatherType::Clear,    EOntoTwinWeatherIntensity::Medium },
            { TEXT("02_overcast_heavy"), EOntoTwinLightingPreset::LevelDefault, EOntoTwinWeatherType::Overcast, EOntoTwinWeatherIntensity::Heavy  },
            { TEXT("03_fog_heavy"),      EOntoTwinLightingPreset::LevelDefault, EOntoTwinWeatherType::Fog,      EOntoTwinWeatherIntensity::Heavy  },
            { TEXT("04_rain_light"),     EOntoTwinLightingPreset::LevelDefault, EOntoTwinWeatherType::Rain,     EOntoTwinWeatherIntensity::Light  },
            { TEXT("05_rain_heavy"),     EOntoTwinLightingPreset::LevelDefault, EOntoTwinWeatherType::Rain,     EOntoTwinWeatherIntensity::Heavy  },
            { TEXT("06_snow_light"),     EOntoTwinLightingPreset::LevelDefault, EOntoTwinWeatherType::Snow,     EOntoTwinWeatherIntensity::Light  },
            { TEXT("07_snow_heavy"),     EOntoTwinLightingPreset::LevelDefault, EOntoTwinWeatherType::Snow,     EOntoTwinWeatherIntensity::Heavy  },
            { TEXT("08_night_rain"),     EOntoTwinLightingPreset::Night,        EOntoTwinWeatherType::Rain,     EOntoTwinWeatherIntensity::Heavy  },
            { TEXT("09_clear_after"),    EOntoTwinLightingPreset::LevelDefault, EOntoTwinWeatherType::Clear,    EOntoTwinWeatherIntensity::Medium },
        };

        auto FindEnv = [](UWorld* W) -> UOntoTwinEnvironmentComponent*
        {
            for (TActorIterator<AActor> It(W); W && It; ++It)
            {
                if (UOntoTwinEnvironmentComponent* Env = It->FindComponentByClass<UOntoTwinEnvironmentComponent>())
                    return Env;
            }
            return nullptr;
        };

        const TWeakObjectPtr<UWorld> WeakWorld(World);
        TSharedRef<int32> StepIdx = MakeShared<int32>(-1);
        TSharedRef<bool> bShotPending = MakeShared<bool>(false);
        TSharedRef<float> Elapsed = MakeShared<float>(0.0f);
        TSharedRef<TArray<float>> FrameMs = MakeShared<TArray<float>>();
        TSharedRef<TArray<float>> GpuMs = MakeShared<TArray<float>>();

        FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
            [WeakWorld, Seconds, bQuit, StepIdx, bShotPending, Elapsed, FrameMs, GpuMs, FindEnv](float DeltaTime)
            {
                UWorld* W = WeakWorld.Get();
                if (!W) return false;
                *Elapsed += DeltaTime;
                if (*StepIdx >= 0 && !*bShotPending && *Elapsed > 1.0f)
                {
                    FrameMs->Add(DeltaTime * 1000.0f);
                    const uint32 Cycles = RHIGetGPUFrameCycles(0);
                    if (Cycles > 0)
                    {
                        GpuMs->Add(FPlatformTime::ToMilliseconds(Cycles));
                    }
                }
                if (*Elapsed < (*bShotPending ? 0.5f : Seconds)) return true;
                *Elapsed = 0.0f;

                const FString Map = W->GetMapName().Replace(*W->StreamingLevelsPrefix, TEXT(""));
                if (!*bShotPending && Steps.IsValidIndex(*StepIdx))
                {
                    auto Median = [](TArray<float>& Arr) -> float
                    {
                        if (Arr.IsEmpty()) return 0.0f;
                        Arr.Sort();
                        return Arr[Arr.Num() / 2];
                    };
                    const float MedFrame = Median(*FrameMs);
                    const float MedGpu = Median(*GpuMs);
                    const float Fps = MedFrame > 0.001f ? 1000.0f / MedFrame : 0.0f;
                    UE_LOG(LogTemp, Log,
                        TEXT("[OT-Weather-UDS] perf map=%s step=%s samples=%d median_frame_ms=%.2f median_gpu_ms=%.2f fps=%.1f"),
                        *Map, Steps[*StepIdx].Name, FrameMs->Num(), MedFrame, MedGpu, Fps);

                    const FString ShotPath = FPaths::ProjectSavedDir() / TEXT("Screenshots/NEW17_UDS")
                        / (Map + TEXT("_") + Steps[*StepIdx].Name + TEXT(".png"));
                    FScreenshotRequest::RequestScreenshot(ShotPath, false, false);
                    *bShotPending = true;
                    return true;
                }

                *bShotPending = false;
                FrameMs->Reset();
                GpuMs->Reset();
                ++(*StepIdx);

                if (UOntoTwinEnvironmentComponent* Env = FindEnv(W))
                {
                    if (Steps.IsValidIndex(*StepIdx))
                    {
                        const FStepSpec& Spec = Steps[*StepIdx];
                        Env->SetTemporaryPreset(Spec.Preset);
                        FOntoTwinWeatherSettings WS;
                        WS.Type = Spec.Type;
                        WS.Intensity = Spec.Intensity;
                        Env->SetTemporaryWeather(WS);
                        UE_LOG(LogTemp, Log, TEXT("[OT-Weather-UDS] tour_step map=%s step=%s"), *Map, Spec.Name);
                    }
                    else
                    {
                        Env->RestoreWebSettings();
                        Env->RestoreWebWeather();
                    }
                }
                if (Steps.IsValidIndex(*StepIdx)) return true;
                if (bQuit) GEngine->Exec(W, TEXT("quit"));
                return false;
            }));
    }));
}
#endif
