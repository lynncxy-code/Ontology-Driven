#include "ScenePresentation/OntoTwinEnvironmentComponent.h"

#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/MeshComponent.h"
#include "Components/PostProcessComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/SkyLightComponent.h"
#include "Engine/PostProcessVolume.h"
#include "Engine/World.h"
#include "Features/IModularFeatures.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Misc/Paths.h"
#include "UnrealClient.h"

namespace
{
// Brightness-like scalar parameters seen on HDRI sky spheres / backdrops.
const FName SkySphereBrightnessParams[] = {
    TEXT("Intensity"), TEXT("Brightness"), TEXT("Sky Brightness"), TEXT("SkyBrightness"),
    TEXT("Cubemap Brightness"), TEXT("Exposure"), TEXT("Emissive"), TEXT("EmissiveIntensity"),
};

bool IsSkySphereActor(const AActor* Actor)
{
    const FString ClassName = Actor ? Actor->GetClass()->GetName() : FString();
    return ClassName.Contains(TEXT("SkySphere")) || ClassName.Contains(TEXT("Sky_Sphere"))
        || ClassName.Contains(TEXT("HDRIBackdrop")) || ClassName.Contains(TEXT("SkyDome"));
}

float CVarFloat(const TCHAR* Name, const float Fallback)
{
    const IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(Name);
    return Var ? Var->GetFloat() : Fallback;
}

FColor ToSRGB(const FLinearColor& Linear)
{
    return Linear.ToFColor(true);
}

FLinearColor FromSRGB(const FColor& Color)
{
    return FLinearColor::FromSRGBColor(Color);
}

bool SameModifier(const FOntoTwinWeatherLightingModifier& A, const FOntoTwinWeatherLightingModifier& B)
{
    return FMath::IsNearlyEqual(A.SunIntensityScale, B.SunIntensityScale)
        && FMath::IsNearlyEqual(A.SkyLightIntensityScale, B.SkyLightIntensityScale)
        && FMath::IsNearlyEqual(A.FogDensityAdd, B.FogDensityAdd);
}

// Clear weather has no strength, so the intensity does not tell two clear skies apart.
bool SameWeather(const FOntoTwinWeatherSettings& A, const FOntoTwinWeatherSettings& B)
{
    return A.Type == B.Type && (A.Type == EOntoTwinWeatherType::Clear || A.Intensity == B.Intensity);
}
}

UOntoTwinEnvironmentComponent::UOntoTwinEnvironmentComponent()
{
    PrimaryComponentTick.bCanEverTick = false;
}

const TArray<EOntoTwinLightingPreset>& UOntoTwinEnvironmentComponent::AllPresets()
{
    static const TArray<EOntoTwinLightingPreset> Presets = {
        EOntoTwinLightingPreset::LevelDefault, EOntoTwinLightingPreset::Day,
        EOntoTwinLightingPreset::Dusk, EOntoTwinLightingPreset::Night,
        EOntoTwinLightingPreset::Showcase,
    };
    return Presets;
}

FString UOntoTwinEnvironmentComponent::PresetId(const EOntoTwinLightingPreset Preset)
{
    switch (Preset)
    {
    case EOntoTwinLightingPreset::Day: return TEXT("day");
    case EOntoTwinLightingPreset::Dusk: return TEXT("dusk");
    case EOntoTwinLightingPreset::Night: return TEXT("night");
    case EOntoTwinLightingPreset::Showcase: return TEXT("showcase");
    default: return TEXT("level_default");
    }
}

FString UOntoTwinEnvironmentComponent::PresetLabel(const EOntoTwinLightingPreset Preset)
{
    switch (Preset)
    {
    case EOntoTwinLightingPreset::Day: return TEXT("白天");
    case EOntoTwinLightingPreset::Dusk: return TEXT("黄昏");
    case EOntoTwinLightingPreset::Night: return TEXT("夜晚");
    case EOntoTwinLightingPreset::Showcase: return TEXT("展示");
    default: return TEXT("关卡原样");
    }
}

bool UOntoTwinEnvironmentComponent::ParsePresetId(const FString& Id, EOntoTwinLightingPreset& OutPreset)
{
    for (const EOntoTwinLightingPreset Preset : AllPresets())
    {
        if (PresetId(Preset) == Id)
        {
            OutPreset = Preset;
            return true;
        }
    }
    return false;
}

const TArray<EOntoTwinWeatherType>& UOntoTwinEnvironmentComponent::AllWeatherTypes()
{
    static const TArray<EOntoTwinWeatherType> Types = {
        EOntoTwinWeatherType::Clear, EOntoTwinWeatherType::Overcast, EOntoTwinWeatherType::Fog,
        EOntoTwinWeatherType::Rain, EOntoTwinWeatherType::Snow,
    };
    return Types;
}

const TArray<EOntoTwinWeatherIntensity>& UOntoTwinEnvironmentComponent::AllWeatherIntensities()
{
    static const TArray<EOntoTwinWeatherIntensity> Intensities = {
        EOntoTwinWeatherIntensity::Light, EOntoTwinWeatherIntensity::Medium, EOntoTwinWeatherIntensity::Heavy,
    };
    return Intensities;
}

FString UOntoTwinEnvironmentComponent::WeatherTypeId(const EOntoTwinWeatherType Type)
{
    switch (Type)
    {
    case EOntoTwinWeatherType::Overcast: return TEXT("overcast");
    case EOntoTwinWeatherType::Fog: return TEXT("fog");
    case EOntoTwinWeatherType::Rain: return TEXT("rain");
    case EOntoTwinWeatherType::Snow: return TEXT("snow");
    default: return TEXT("clear");
    }
}

FString UOntoTwinEnvironmentComponent::WeatherTypeLabel(const EOntoTwinWeatherType Type)
{
    switch (Type)
    {
    case EOntoTwinWeatherType::Overcast: return TEXT("阴");
    case EOntoTwinWeatherType::Fog: return TEXT("雾");
    case EOntoTwinWeatherType::Rain: return TEXT("雨");
    case EOntoTwinWeatherType::Snow: return TEXT("雪");
    default: return TEXT("晴");
    }
}

FString UOntoTwinEnvironmentComponent::WeatherIntensityId(const EOntoTwinWeatherIntensity Intensity)
{
    switch (Intensity)
    {
    case EOntoTwinWeatherIntensity::Light: return TEXT("light");
    case EOntoTwinWeatherIntensity::Heavy: return TEXT("heavy");
    default: return TEXT("medium");
    }
}

FString UOntoTwinEnvironmentComponent::WeatherIntensityLabel(const EOntoTwinWeatherIntensity Intensity)
{
    switch (Intensity)
    {
    case EOntoTwinWeatherIntensity::Light: return TEXT("小");
    case EOntoTwinWeatherIntensity::Heavy: return TEXT("大");
    default: return TEXT("中");
    }
}

bool UOntoTwinEnvironmentComponent::ParseWeatherTypeId(const FString& Id, EOntoTwinWeatherType& OutType)
{
    for (const EOntoTwinWeatherType Type : AllWeatherTypes())
    {
        if (WeatherTypeId(Type) == Id)
        {
            OutType = Type;
            return true;
        }
    }
    return false;
}

bool UOntoTwinEnvironmentComponent::ParseWeatherIntensityId(const FString& Id, EOntoTwinWeatherIntensity& OutIntensity)
{
    for (const EOntoTwinWeatherIntensity Intensity : AllWeatherIntensities())
    {
        if (WeatherIntensityId(Intensity) == Id)
        {
            OutIntensity = Intensity;
            return true;
        }
    }
    return false;
}

FString UOntoTwinEnvironmentComponent::WeatherLabel(const FOntoTwinWeatherSettings& Settings)
{
    if (Settings.Type == EOntoTwinWeatherType::Clear) return WeatherTypeLabel(Settings.Type);
    return WeatherTypeLabel(Settings.Type) + TEXT(" · ") + WeatherIntensityLabel(Settings.Intensity);
}

void UOntoTwinEnvironmentComponent::BeginPlay()
{
    Super::BeginPlay();
    InitializeEnvironment();
    Recompose(TEXT("begin_play"));
    RefreshWeather(TEXT("begin_play"));
}

void UOntoTwinEnvironmentComponent::InitializeEnvironment()
{
    Presets = UOntoTwinEnvironmentPresetAsset::LoadOrDefault();
    EnsurePostProcessComponent();
    CaptureLevelSnapshot();
    // A weather adapter plugin may register after this level started (NEW-17).
    IModularFeatures& Features = IModularFeatures::Get();
    if (!WeatherProviderRegisteredHandle.IsValid())
    {
        WeatherProviderRegisteredHandle = Features.OnModularFeatureRegistered().AddUObject(
            this, &UOntoTwinEnvironmentComponent::OnWeatherProviderRegistered);
    }
    if (!WeatherProviderUnregisteredHandle.IsValid())
    {
        WeatherProviderUnregisteredHandle = Features.OnModularFeatureUnregistered().AddUObject(
            this, &UOntoTwinEnvironmentComponent::OnWeatherProviderUnregistered);
    }
}

void UOntoTwinEnvironmentComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    IModularFeatures& Features = IModularFeatures::Get();
    Features.OnModularFeatureRegistered().Remove(WeatherProviderRegisteredHandle);
    Features.OnModularFeatureUnregistered().Remove(WeatherProviderUnregisteredHandle);
    WeatherProviderRegisteredHandle.Reset();
    WeatherProviderUnregisteredHandle.Reset();
    // On level teardown the lights die with the level; only hand the level back
    // when this component goes away while the level lives on.
    if (EndPlayReason == EEndPlayReason::Destroyed || EndPlayReason == EEndPlayReason::RemovedFromWorld)
    {
        RestoreLevel();
    }
    // The weather provider always cleans up its own objects when the level ends (PRD 4.3).
    ClearAppliedWeather();
    if (WeatherFog)
    {
        WeatherFog->DestroyComponent();
        WeatherFog = nullptr;
    }
    if (PostProcess)
    {
        PostProcess->DestroyComponent();
        PostProcess = nullptr;
    }
    Super::EndPlay(EndPlayReason);
}

void UOntoTwinEnvironmentComponent::EnsureWeatherFogComponent()
{
    AActor* Owner = GetOwner();
    if (WeatherFog || !Owner) return;
    WeatherFog = NewObject<UExponentialHeightFogComponent>(
        Owner, TEXT("OntoTwinWeatherHeightFog"), RF_Transient);
    WeatherFog->SetFogDensity(0.0f);
    WeatherFog->SetFogHeightFalloff(0.08f);
    WeatherFog->SetFogMaxOpacity(0.92f);
    WeatherFog->SetStartDistance(0.0f);
    WeatherFog->SetFogInscatteringColor(FLinearColor(0.55f, 0.60f, 0.68f, 1.0f));
    WeatherFog->SetVisibility(false);
    if (USceneComponent* Root = Owner->GetRootComponent())
    {
        WeatherFog->SetupAttachment(Root);
    }
    WeatherFog->RegisterComponent();
}

void UOntoTwinEnvironmentComponent::EnsurePostProcessComponent()
{
    AActor* Owner = GetOwner();
    if (PostProcess || !Owner) return;
    PostProcess = NewObject<UPostProcessComponent>(
        Owner, TEXT("OntoTwinEnvironmentPostProcess"), RF_Transient);
    PostProcess->bUnbound = true;
    PostProcess->Priority = 1.0e6f;  // above any level volume, including interior boxes
    PostProcess->BlendWeight = 1.0f;
    PostProcess->bEnabled = false;   // only enabled while deviating from the level as-is
    if (USceneComponent* Root = Owner->GetRootComponent())
    {
        PostProcess->SetupAttachment(Root);
    }
    PostProcess->RegisterComponent();
}

void UOntoTwinEnvironmentComponent::CaptureLevelSnapshot()
{
    UWorld* World = GetWorld();
    if (!World) return;
    if (!Presets) Presets = UOntoTwinEnvironmentPresetAsset::LoadOrDefault();

    Sun = FSunSnapshot();
    SkyLight = FSkyLightSnapshot();
    Fog = FFogSnapshot();
    Atmosphere.Reset();

    UDirectionalLightComponent* BestSun = nullptr;
    bool bBestIsAtmosphereSun = false;
    TArray<UDirectionalLightComponent*> Directionals;
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        AActor* Actor = *It;
        if (!Actor || Actor == GetOwner()) continue;
        Directionals.Reset();
        Actor->GetComponents<UDirectionalLightComponent>(Directionals);
        for (UDirectionalLightComponent* Light : Directionals)
        {
            if (!Light || !Light->IsRegistered() || !Light->IsVisible()) continue;
            const bool bAtmosphereSun = Light->IsUsedAsAtmosphereSunLight()
                && Light->GetAtmosphereSunLightIndex() == 0;
            if (!BestSun
                || (bAtmosphereSun && !bBestIsAtmosphereSun)
                || (bAtmosphereSun == bBestIsAtmosphereSun && Light->Intensity > BestSun->Intensity))
            {
                BestSun = Light;
                bBestIsAtmosphereSun = bAtmosphereSun;
            }
        }
        if (!SkyLight.Light.IsValid())
        {
            if (USkyLightComponent* Sky = Actor->FindComponentByClass<USkyLightComponent>())
            {
                if (Sky->IsRegistered() && Sky->IsVisible())
                {
                    SkyLight.Light = Sky;
                    SkyLight.Intensity = Sky->Intensity;
                    SkyLight.Color = Sky->LightColor;
                }
            }
        }
        if (!Fog.Fog.IsValid())
        {
            if (UExponentialHeightFogComponent* FogComponent =
                    Actor->FindComponentByClass<UExponentialHeightFogComponent>())
            {
                if (FogComponent->IsRegistered() && FogComponent->IsVisible())
                {
                    Fog.Fog = FogComponent;
                    Fog.Density = FogComponent->FogDensity;
                    Fog.Inscattering = FogComponent->FogInscatteringLuminance;
                }
            }
        }
        if (!Atmosphere.IsValid())
        {
            if (USkyAtmosphereComponent* AtmosphereComponent =
                    Actor->FindComponentByClass<USkyAtmosphereComponent>())
            {
                Atmosphere = AtmosphereComponent;
            }
        }
    }
    if (BestSun)
    {
        Sun.Light = BestSun;
        Sun.Intensity = BestSun->Intensity;
        Sun.Color = BestSun->LightColor;
        Sun.Rotation = BestSun->GetComponentRotation();
        Sun.SourceAngle = BestSun->LightSourceAngle;
        Sun.bCastShadows = BestSun->CastShadows != 0;
    }
    // Static and stationary suns both carry baked lighting (PRD 2.3).
    bBakedLighting = BestSun && BestSun->Mobility != EComponentMobility::Movable;

    // Exposure / white balance of the level: the highest-priority enabled global volume.
    BaselineExposureBias = CVarFloat(TEXT("r.DefaultFeature.AutoExposure.Bias"), 1.0f);
    bHasBaselineAutoExposureMinBrightness = false;
    BaselineAutoExposureMinBrightness = 0.0f;
    BaselineWhiteTemp = 6500.0f;
    BaselineTemperatureType = ETemperatureMethod::TEMP_WhiteBalance;
    float BestExposurePriority = -MAX_flt;
    float BestMinBrightnessPriority = -MAX_flt;
    float BestWhitePriority = -MAX_flt;
    float BestTempTypePriority = -MAX_flt;
    for (TActorIterator<APostProcessVolume> It(World); It; ++It)
    {
        const APostProcessVolume* Volume = *It;
        if (!Volume || !Volume->bEnabled || !Volume->bUnbound || Volume->BlendWeight <= 0.0f) continue;
        if (Volume->Settings.bOverride_AutoExposureBias && Volume->Priority > BestExposurePriority)
        {
            BestExposurePriority = Volume->Priority;
            BaselineExposureBias = Volume->Settings.AutoExposureBias;
        }
        if (Volume->Settings.bOverride_AutoExposureMinBrightness && Volume->Priority > BestMinBrightnessPriority)
        {
            BestMinBrightnessPriority = Volume->Priority;
            BaselineAutoExposureMinBrightness = Volume->Settings.AutoExposureMinBrightness;
            bHasBaselineAutoExposureMinBrightness = true;
        }
        if (Volume->Settings.bOverride_WhiteTemp && Volume->Priority > BestWhitePriority)
        {
            BestWhitePriority = Volume->Priority;
            BaselineWhiteTemp = Volume->Settings.WhiteTemp;
        }
        if (Volume->Settings.bOverride_TemperatureType && Volume->Priority > BestTempTypePriority)
        {
            BestTempTypePriority = Volume->Priority;
            BaselineTemperatureType = Volume->Settings.TemperatureType;
        }
    }

    CaptureSkySphere();
    bSnapshotCaptured = true;
    UE_LOG(LogTemp, Log,
        TEXT("[OT-Environment] snapshot sun=%s intensity=%.2f mobility=%d sky_light=%d fog=%d atmosphere=%d sky_sphere_params=%d baked=%d exposure_bias=%.2f white_temp=%.0f temp_type=%d"),
        Sun.Light.IsValid() ? *Sun.Light->GetOwner()->GetName() : TEXT("none"), Sun.Intensity,
        Sun.Light.IsValid() ? static_cast<int32>(Sun.Light->Mobility.GetValue()) : -1,
        SkyLight.Light.IsValid() ? 1 : 0, Fog.Fog.IsValid() ? 1 : 0, Atmosphere.IsValid() ? 1 : 0,
        SkySphereParams.Num(), bBakedLighting ? 1 : 0, BaselineExposureBias, BaselineWhiteTemp,
        static_cast<int32>(BaselineTemperatureType.GetValue()));
}

void UOntoTwinEnvironmentComponent::CaptureSkySphere()
{
    SkySphereParams.Reset();
    SkySphereMaterials.Reset();
    SkySphereActor.Reset();
    UWorld* World = GetWorld();
    if (!World) return;
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        AActor* Actor = *It;
        if (!IsSkySphereActor(Actor)) continue;
        SkySphereActor = Actor;
        TArray<UMeshComponent*> Meshes;
        Actor->GetComponents<UMeshComponent>(Meshes);
        for (UMeshComponent* Mesh : Meshes)
        {
            for (int32 Index = 0; Mesh && Index < Mesh->GetNumMaterials(); ++Index)
            {
                UMaterialInterface* Material = Mesh->GetMaterial(Index);
                if (!Material) continue;
                TArray<TPair<FName, float>> Found;
                for (const FName& Name : SkySphereBrightnessParams)
                {
                    float Value = 0.0f;
                    if (Material->GetScalarParameterValue(FHashedMaterialParameterInfo(Name), Value))
                    {
                        Found.Emplace(Name, Value);
                    }
                }
                if (Found.IsEmpty()) continue;
                UMaterialInstanceDynamic* Dynamic = Cast<UMaterialInstanceDynamic>(Material);
                if (!Dynamic) Dynamic = Mesh->CreateAndSetMaterialInstanceDynamic(Index);
                if (!Dynamic) continue;
                SkySphereMaterials.AddUnique(Dynamic);
                for (const TPair<FName, float>& Param : Found)
                {
                    SkySphereParams.Add({Dynamic, Param.Key, Param.Value});
                }
            }
        }
        break;  // one sky sphere per level
    }
}

EOntoTwinLightingPreset UOntoTwinEnvironmentComponent::GetEffectivePreset() const
{
    return bTemporary ? TemporaryPreset : WebSettings.Preset;
}

TArray<FString> UOntoTwinEnvironmentComponent::GetMissingTargets() const
{
    TArray<FString> Missing;
    if (!bSnapshotCaptured) return Missing;
    if (!Sun.Light.IsValid()) Missing.Add(TEXT("sun"));
    if (!SkyLight.Light.IsValid()) Missing.Add(TEXT("sky_light"));
    if (!Fog.Fog.IsValid()) Missing.Add(TEXT("fog"));
    if (!Atmosphere.IsValid() && !SkySphereActor.IsValid()) Missing.Add(TEXT("sky_atmosphere"));
    return Missing;
}

void UOntoTwinEnvironmentComponent::ApplyRuntimeProjection(const TSharedPtr<FJsonObject>& Environment)
{
    if (!Environment.IsValid()) return;  // older backend without NEW-15
    int32 Revision = INDEX_NONE;
    if (Environment->TryGetNumberField(TEXT("revision"), Revision)) WebRevision = Revision;
    ApplyWeatherProjection(Environment);

    const TSharedPtr<FJsonObject>* Lighting = nullptr;
    if (!Environment->TryGetObjectField(TEXT("lighting"), Lighting) || !Lighting || !Lighting->IsValid()) return;

    FOntoTwinLightingSettings Incoming;
    FString PresetText;
    double Exposure = 0.0;
    double Color = 0.0;
    bool bShadows = true;
    if (!(*Lighting)->TryGetStringField(TEXT("preset"), PresetText)
        || !ParsePresetId(PresetText, Incoming.Preset)
        || !(*Lighting)->TryGetNumberField(TEXT("exposure_bias"), Exposure)
        || !(*Lighting)->TryGetNumberField(TEXT("color_shift"), Color)
        || !(*Lighting)->TryGetBoolField(TEXT("shadows"), bShadows))
    {
        UE_LOG(LogTemp, Warning, TEXT("[OT-Environment] ignored malformed lighting projection revision=%d"), Revision);
        return;
    }
    Incoming.ExposureBias = FMath::Clamp(static_cast<float>(Exposure), -2.0f, 2.0f);
    Incoming.ColorShift = FMath::Clamp(static_cast<float>(Color), -1.0f, 1.0f);
    Incoming.bShadows = bShadows;

    // Per-preset adjustments (optional: an older backend sends only the flat set).
    TMap<uint8, FOntoTwinLightingSettings> IncomingAdjustments;
    const TSharedPtr<FJsonObject>* Adjustments = nullptr;
    if ((*Lighting)->TryGetObjectField(TEXT("adjustments"), Adjustments) && Adjustments && Adjustments->IsValid())
    {
        for (const auto& Pair : (*Adjustments)->Values)
        {
            EOntoTwinLightingPreset Key;
            const TSharedPtr<FJsonObject>* Item = nullptr;
            if (!ParsePresetId(Pair.Key, Key) || !Pair.Value.IsValid() || !Pair.Value->TryGetObject(Item) || !Item) continue;
            FOntoTwinLightingSettings Value;
            Value.Preset = Key;
            double ItemExposure = 0.0;
            double ItemColor = 0.0;
            bool bItemShadows = true;
            (*Item)->TryGetNumberField(TEXT("exposure_bias"), ItemExposure);
            (*Item)->TryGetNumberField(TEXT("color_shift"), ItemColor);
            (*Item)->TryGetBoolField(TEXT("shadows"), bItemShadows);
            Value.ExposureBias = FMath::Clamp(static_cast<float>(ItemExposure), -2.0f, 2.0f);
            Value.ColorShift = FMath::Clamp(static_cast<float>(ItemColor), -1.0f, 1.0f);
            Value.bShadows = bItemShadows;
            IncomingAdjustments.Add(static_cast<uint8>(Key), Value);
        }
    }
    IncomingAdjustments.Add(static_cast<uint8>(Incoming.Preset), Incoming);

    // Compare the lighting content only (never the shared scene revision), so a
    // roaming-route edit on the web does not cancel a temporary preset.
    bool bSameAdjustments = IncomingAdjustments.Num() == WebAdjustments.Num();
    for (const auto& Pair : IncomingAdjustments)
    {
        const FOntoTwinLightingSettings* Existing = WebAdjustments.Find(Pair.Key);
        bSameAdjustments = bSameAdjustments && Existing && *Existing == Pair.Value;
    }
    if (bHasWebSettings && Incoming == WebSettings && bSameAdjustments) return;
    const bool bContentChanged = bHasWebSettings;
    WebSettings = Incoming;
    WebAdjustments = MoveTemp(IncomingAdjustments);
    bHasWebSettings = true;
    if (bContentChanged && bTemporary)
    {
        bTemporary = false;
        Recompose(TEXT("web_changed_temporary_cleared"));
        return;
    }
    Recompose(bContentChanged ? TEXT("web_changed") : TEXT("web_first"));
}

FOntoTwinLightingSettings UOntoTwinEnvironmentComponent::GetWebAdjustment(const EOntoTwinLightingPreset Preset) const
{
    if (const FOntoTwinLightingSettings* Found = WebAdjustments.Find(static_cast<uint8>(Preset))) return *Found;
    FOntoTwinLightingSettings Neutral;
    Neutral.Preset = Preset;
    return Neutral;
}

FOntoTwinLightingSettings UOntoTwinEnvironmentComponent::GetAppliedAdjustment() const
{
    return bTemporary ? GetWebAdjustment(TemporaryPreset) : WebSettings;
}

void UOntoTwinEnvironmentComponent::SetTemporaryPreset(const EOntoTwinLightingPreset Preset)
{
    if (Preset == WebSettings.Preset)
    {
        RestoreWebSettings();
        return;
    }
    if (bTemporary && TemporaryPreset == Preset) return;
    bTemporary = true;
    TemporaryPreset = Preset;
    Recompose(TEXT("temporary"));
}

void UOntoTwinEnvironmentComponent::RestoreWebSettings()
{
    if (!bTemporary) return;
    bTemporary = false;
    Recompose(TEXT("restore_web"));
}

void UOntoTwinEnvironmentComponent::SetWeatherModifier(const FOntoTwinWeatherLightingModifier& Modifier)
{
    Weather = Modifier.Clamped();
    Recompose(TEXT("weather"));
}

void UOntoTwinEnvironmentComponent::RestoreLevel()
{
    if (!bSnapshotCaptured) return;
    WebSettings = FOntoTwinLightingSettings();
    WebAdjustments.Reset();
    bTemporary = false;
    WebWeather = FOntoTwinWeatherSettings();
    bHasWebWeather = false;
    bWeatherTemporary = false;
    ClearAppliedWeather();
    Weather = FOntoTwinWeatherLightingModifier();
    Recompose(TEXT("restore_level"));
}

// ---- NEW-17 weather ----------------------------------------------------

IOntoTwinWeatherProvider* UOntoTwinEnvironmentComponent::FindWeatherProvider() const
{
    const UWorld* World = GetWorld();
    if (!World) return nullptr;
    IModularFeatures::FScopedLockModularFeatureList Lock;
    const TArray<IOntoTwinWeatherProvider*> Providers =
        IModularFeatures::Get().GetModularFeatureImplementations<IOntoTwinWeatherProvider>(
            IOntoTwinWeatherProvider::GetModularFeatureName());
    IOntoTwinWeatherProvider* Best = nullptr;
    for (IOntoTwinWeatherProvider* Provider : Providers)
    {
        if (!Provider || !Provider->IsAvailable(World)) continue;
        if (!Best || Provider->GetWeatherProviderPriority() > Best->GetWeatherProviderPriority())
        {
            Best = Provider;
        }
    }
    return Best;
}

bool UOntoTwinEnvironmentComponent::IsRegisteredWeatherProvider(const IOntoTwinWeatherProvider* Provider) const
{
    if (!Provider) return false;
    IModularFeatures::FScopedLockModularFeatureList Lock;
    return IModularFeatures::Get().GetModularFeatureImplementations<IOntoTwinWeatherProvider>(
        IOntoTwinWeatherProvider::GetModularFeatureName()).Contains(Provider);
}

bool UOntoTwinEnvironmentComponent::IsWeatherAvailable() const
{
    return FindWeatherProvider() != nullptr;
}

FOntoTwinWeatherSettings UOntoTwinEnvironmentComponent::GetEffectiveWeather() const
{
    return bWeatherTemporary ? TemporaryWeather : WebWeather;
}

void UOntoTwinEnvironmentComponent::ClearAppliedWeather()
{
    IOntoTwinWeatherProvider* Provider = AppliedWeatherProvider;
    AppliedWeatherProvider = nullptr;
    AppliedWeather = FOntoTwinWeatherSettings();
    UWorld* World = GetWorld();
    if (Provider && World && IsRegisteredWeatherProvider(Provider))
    {
        Provider->Clear(World);
        UE_LOG(LogTemp, Log, TEXT("[OT-Weather] cleared provider=%s"), *Provider->GetWeatherProviderId());
    }
}

void UOntoTwinEnvironmentComponent::RefreshWeather(const TCHAR* Reason)
{
    UWorld* World = GetWorld();
    // A component of a world that is going away never drives a provider again.
    if (!World || World->bIsTearingDown || !IsRegistered()) return;
    IOntoTwinWeatherProvider* Provider = FindWeatherProvider();
    const FOntoTwinWeatherSettings Desired = GetEffectiveWeather();
    const bool bWantWeather = Provider && Desired.Type != EOntoTwinWeatherType::Clear;

    if (AppliedWeatherProvider && (!bWantWeather || AppliedWeatherProvider != Provider))
    {
        ClearAppliedWeather();
    }
    FOntoTwinWeatherLightingModifier Modifier = Weather;
    bool bApplied = false;
    if (!bWantWeather)
    {
        Modifier = FOntoTwinWeatherLightingModifier();
    }
    else if (AppliedWeatherProvider != Provider || !SameWeather(AppliedWeather, Desired))
    {
        Modifier = Provider->Apply(World, Desired.Type, Desired.Intensity).Clamped();
        AppliedWeatherProvider = Provider;
        AppliedWeather = Desired;
        bApplied = true;
    }

    UE_LOG(LogTemp, Log,
        TEXT("[OT-Weather] reason=%s available=%d provider=%s type=%s intensity=%s temporary=%d web=%s/%s applied=%d sun=%.2f sky=%.2f fog_add=%.3f"),
        Reason, Provider ? 1 : 0, Provider ? *Provider->GetWeatherProviderId() : TEXT("none"),
        *WeatherTypeId(Desired.Type), *WeatherIntensityId(Desired.Intensity), bWeatherTemporary ? 1 : 0,
        *WeatherTypeId(WebWeather.Type), *WeatherIntensityId(WebWeather.Intensity), bApplied ? 1 : 0,
        Modifier.SunIntensityScale, Modifier.SkyLightIntensityScale, Modifier.FogDensityAdd);

    if (!SameModifier(Modifier, Weather))
    {
        Weather = Modifier;
        Recompose(TEXT("weather"));
    }
}

void UOntoTwinEnvironmentComponent::ApplyWeatherProjection(const TSharedPtr<FJsonObject>& Environment)
{
    const TSharedPtr<FJsonObject>* WeatherObject = nullptr;
    if (!Environment->TryGetObjectField(TEXT("weather"), WeatherObject) || !WeatherObject || !WeatherObject->IsValid())
    {
        return;  // backend without NEW-17
    }
    FString TypeText;
    FString IntensityText;
    FOntoTwinWeatherSettings Incoming;
    if (!(*WeatherObject)->TryGetStringField(TEXT("type"), TypeText)
        || !ParseWeatherTypeId(TypeText, Incoming.Type)
        || !(*WeatherObject)->TryGetStringField(TEXT("intensity"), IntensityText)
        || !ParseWeatherIntensityId(IntensityText, Incoming.Intensity))
    {
        UE_LOG(LogTemp, Warning, TEXT("[OT-Weather] ignored malformed weather projection revision=%d"), WebRevision);
        return;
    }
    // Compare the weather content only, like the lighting: other web edits never
    // cancel a temporary weather. Clear weather has no strength, so two clear
    // settings with different saved intensities count as unchanged.
    if (bHasWebWeather && SameWeather(Incoming, WebWeather)) return;
    const bool bContentChanged = bHasWebWeather;
    WebWeather = Incoming;
    bHasWebWeather = true;
    if (bContentChanged && bWeatherTemporary)
    {
        bWeatherTemporary = false;
        RefreshWeather(TEXT("web_changed_temporary_cleared"));
        return;
    }
    RefreshWeather(bContentChanged ? TEXT("web_changed") : TEXT("web_first"));
}

void UOntoTwinEnvironmentComponent::SetTemporaryWeather(const FOntoTwinWeatherSettings& Settings)
{
    if (!IsWeatherAvailable())
    {
        UE_LOG(LogTemp, Log, TEXT("[OT-Weather] temporary switch ignored: no weather provider for this map"));
        return;
    }
    if (SameWeather(Settings, WebWeather))
    {
        RestoreWebWeather();
        return;
    }
    if (bWeatherTemporary && SameWeather(TemporaryWeather, Settings)) return;
    bWeatherTemporary = true;
    TemporaryWeather = Settings;
    RefreshWeather(TEXT("temporary"));
}

void UOntoTwinEnvironmentComponent::RestoreWebWeather()
{
    if (!bWeatherTemporary) return;
    bWeatherTemporary = false;
    RefreshWeather(TEXT("restore_web"));
}

void UOntoTwinEnvironmentComponent::OnWeatherProviderRegistered(const FName& Type, IModularFeature* Feature)
{
    if (Type == IOntoTwinWeatherProvider::GetModularFeatureName()) RefreshWeather(TEXT("provider_registered"));
}

void UOntoTwinEnvironmentComponent::OnWeatherProviderUnregistered(const FName& Type, IModularFeature* Feature)
{
    if (Type != IOntoTwinWeatherProvider::GetModularFeatureName()) return;
    if (Feature == static_cast<IModularFeature*>(AppliedWeatherProvider))
    {
        // The provider is going away (module shutdown) and cleans up after itself.
        AppliedWeatherProvider = nullptr;
        AppliedWeather = FOntoTwinWeatherSettings();
    }
    // Let a lower-priority provider take over, or fall back to clear.
    const UWorld* World = GetWorld();
    if (World && !World->bIsTearingDown) RefreshWeather(TEXT("provider_unregistered"));
}


void UOntoTwinEnvironmentComponent::Recompose(const TCHAR* Reason)
{
    if (!bSnapshotCaptured) return;
    if (!Presets) Presets = UOntoTwinEnvironmentPresetAsset::LoadOrDefault();
    const EOntoTwinLightingPreset Preset = GetEffectivePreset();
    const FOntoTwinLightingPresetParams& Params = Presets->Get(Preset);
    const FOntoTwinLightingSettings User = GetAppliedAdjustment();
    bool bLightingChanged = false;
    bool bSunRotated = false;

    // 1) main sun
    if (UDirectionalLightComponent* Light = Sun.Light.Get())
    {
        if (Light->Mobility != EComponentMobility::Static)
        {
            const float Intensity = Sun.Intensity * Params.SunIntensityScale * Weather.SunIntensityScale;
            if (!FMath::IsNearlyEqual(Light->Intensity, Intensity))
            {
                Light->SetIntensity(Intensity);
                bLightingChanged = true;
            }
            const FColor Color = Params.bOverrideSunColor ? ToSRGB(Params.SunColor) : Sun.Color;
            if (Light->LightColor != Color)
            {
                Light->SetLightColor(FromSRGB(Color));
                bLightingChanged = true;
            }
            const float SourceAngle = Params.bOverrideSunSourceAngle ? Params.SunSourceAngleDeg : Sun.SourceAngle;
            if (!FMath::IsNearlyEqual(Light->LightSourceAngle, SourceAngle))
            {
                Light->SetLightSourceAngle(SourceAngle);
            }
            const bool bCast = Sun.bCastShadows && User.bShadows;
            if ((Light->CastShadows != 0) != bCast)
            {
                Light->SetCastShadows(bCast);
            }
        }
        if (Light->Mobility == EComponentMobility::Movable)
        {
            const FRotator Rotation = Params.bOverrideSunPitch
                ? FRotator(Params.SunPitchDeg, Sun.Rotation.Yaw, Sun.Rotation.Roll)
                : Sun.Rotation;
            if (!Light->GetComponentRotation().Equals(Rotation, 0.01f))
            {
                Light->SetWorldRotation(Rotation);
                bLightingChanged = true;
                bSunRotated = true;
            }
        }
    }

    // 2) sky light
    USkyLightComponent* Sky = SkyLight.Light.Get();
    if (Sky && Sky->Mobility != EComponentMobility::Static)
    {
        const float Intensity = SkyLight.Intensity * Params.SkyLightIntensityScale * Weather.SkyLightIntensityScale;
        if (!FMath::IsNearlyEqual(Sky->Intensity, Intensity))
        {
            Sky->SetIntensity(Intensity);
            bLightingChanged = true;
        }
        const FColor Color = ToSRGB(FromSRGB(SkyLight.Color) * Params.SkyLightTint);
        if (Sky->LightColor != Color)
        {
            Sky->SetLightColor(FromSRGB(Color));
            bLightingChanged = true;
        }
    }

    // 3) fog
    if (UExponentialHeightFogComponent* FogComponent = Fog.Fog.Get())
    {
        const float Density = FMath::Max(0.0f, Fog.Density * Params.FogDensityScale + Weather.FogDensityAdd);
        if (!FMath::IsNearlyEqual(FogComponent->FogDensity, Density))
        {
            FogComponent->SetFogDensity(Density);
            bLightingChanged = true;
        }
        const FLinearColor Inscattering = Fog.Inscattering * Params.FogInscatteringTint;
        if (!FogComponent->FogInscatteringLuminance.Equals(Inscattering))
        {
            FogComponent->SetFogInscatteringColor(Inscattering);
            bLightingChanged = true;
        }
        if (WeatherFog && WeatherFog->IsVisible())
        {
            WeatherFog->SetFogDensity(0.0f);
            WeatherFog->SetVisibility(false);
        }
    }
    else if (Weather.FogDensityAdd > KINDA_SMALL_NUMBER)
    {
        EnsureWeatherFogComponent();
        if (WeatherFog)
        {
            const FLinearColor NeutralFog = FLinearColor(0.55f, 0.60f, 0.68f, 1.0f) * Params.FogInscatteringTint;
            if (!WeatherFog->IsVisible() || !FMath::IsNearlyEqual(WeatherFog->FogDensity, Weather.FogDensityAdd))
            {
                WeatherFog->SetFogDensity(Weather.FogDensityAdd);
                WeatherFog->SetFogInscatteringColor(NeutralFog);
                WeatherFog->SetVisibility(true);
                bLightingChanged = true;
            }
            else if (!WeatherFog->FogInscatteringLuminance.Equals(NeutralFog))
            {
                WeatherFog->SetFogInscatteringColor(NeutralFog);
                bLightingChanged = true;
            }
        }
    }
    else if (WeatherFog && WeatherFog->IsVisible())
    {
        WeatherFog->SetFogDensity(0.0f);
        WeatherFog->SetVisibility(false);
        bLightingChanged = true;
    }

    // 4) HDRI / blueprint sky sphere
    for (const FSkySphereParam& Param : SkySphereParams)
    {
        if (UMaterialInstanceDynamic* Material = Param.Material.Get())
        {
            const float Value = Param.Original * Params.SkySphereBrightnessScale;
            float Current = 0.0f;
            if (!Material->GetScalarParameterValue(FHashedMaterialParameterInfo(Param.Name), Current)
                || !FMath::IsNearlyEqual(Current, Value))
            {
                Material->SetScalarParameterValue(Param.Name, Value);
                bLightingChanged = true;
            }
        }
    }
    if (bSunRotated)
    {
        if (AActor* SkySphere = SkySphereActor.Get())
        {
            // The classic BP sky sphere recolours itself from the sun direction.
            if (UFunction* Refresh = SkySphere->FindFunction(TEXT("RefreshMaterial")))
            {
                if (Refresh->NumParms == 0) SkySphere->ProcessEvent(Refresh, nullptr);
            }
        }
    }

    // 5) our own top-priority, unbounded post process: exposure and white balance.
    bool bPostProcess = false;
    if (PostProcess)
    {
        FPostProcessSettings Settings;
        const float ExposureDelta = Params.ExposureBiasAdd + User.ExposureBias;
        if (!FMath::IsNearlyZero(ExposureDelta, 0.001f))
        {
            Settings.bOverride_AutoExposureBias = true;
            Settings.AutoExposureBias = BaselineExposureBias + ExposureDelta;
            bPostProcess = true;
        }
        if (Params.bLimitExposureToLevelSun && Sun.Intensity > 0.0f)
        {
            // Daylight EV100 of a mid-grey ground under the level's own sun. Only
            // the lower bound is set: exposure cannot brighten past it, while
            // brighter interiors keep adapting as the artist set them up.
            const float EV100 = FMath::Log2(FMath::Max(Sun.Intensity, 0.001f) * 0.458f)
                + Params.ExposureLimitOffsetEV;
            const bool bExtendedRange =
                CVarFloat(TEXT("r.DefaultFeature.AutoExposure.ExtendDefaultLuminanceRange"), 1.0f) > 0.5f;
            float MinBrightness = bExtendedRange ? EV100 : FMath::Pow(2.0f, EV100) * 0.125f;
            if (bHasBaselineAutoExposureMinBrightness)
            {
                // Never relax an already stricter exposure floor set by the level.
                MinBrightness = FMath::Max(MinBrightness, BaselineAutoExposureMinBrightness);
            }
            Settings.bOverride_AutoExposureMinBrightness = true;
            Settings.AutoExposureMinBrightness = MinBrightness;
            bPostProcess = true;
        }
        const float WhiteShift = Params.WhiteTempShiftKelvin
            + User.ColorShift * Presets->ColorShiftKelvinPerUnit;
        if (FMath::Abs(WhiteShift) > 0.5f)
        {
            // Always override TemperatureType alongside WhiteTemp so a level volume
            // using TEMP_ColorTemperature (the inverse of TEMP_WhiteBalance) cannot
            // flip warm/cool shifts backwards.
            Settings.bOverride_TemperatureType = true;
            Settings.TemperatureType = BaselineTemperatureType;
            const float SignedShift = BaselineTemperatureType == ETemperatureMethod::TEMP_ColorTemperature
                ? -WhiteShift : WhiteShift;
            Settings.bOverride_WhiteTemp = true;
            Settings.WhiteTemp = FMath::Clamp(BaselineWhiteTemp + SignedShift, 1500.0f, 15000.0f);
            bPostProcess = true;
        }
        PostProcess->Settings = Settings;
        PostProcess->bEnabled = bPostProcess;
    }

    // Recapture once per completed change, never during a transition.
    if (bLightingChanged && Sky && Sky->Mobility != EComponentMobility::Static)
    {
        Sky->RecaptureSky();
    }

    UE_LOG(LogTemp, Log,
        TEXT("[OT-Environment] reason=%s preset=%s temporary=%d web=%s revision=%d exposure=%.2f color=%.2f shadows=%d weather=%d baked=%d postprocess=%d changed=%d applied=1"),
        Reason, *PresetId(Preset), bTemporary ? 1 : 0, *PresetId(WebSettings.Preset), WebRevision,
        User.ExposureBias, User.ColorShift, User.bShadows ? 1 : 0, Weather.IsIdentity() ? 0 : 1,
        bBakedLighting ? 1 : 0, bPostProcess ? 1 : 0, bLightingChanged ? 1 : 0);
}

TSharedRef<FJsonObject> UOntoTwinEnvironmentComponent::BuildHeartbeatStatus() const
{
    const TSharedRef<FJsonObject> Status = MakeShared<FJsonObject>();
    Status->SetStringField(TEXT("lighting_preset"), PresetId(GetEffectivePreset()));
    Status->SetStringField(TEXT("web_preset"), PresetId(WebSettings.Preset));
    Status->SetBoolField(TEXT("temporary"), bTemporary);
    Status->SetBoolField(TEXT("baked_lighting"), bBakedLighting);
    // NEW-17: what is actually shown; without a provider nothing is, so "clear".
    const bool bWeatherAvailable = IsWeatherAvailable();
    const FOntoTwinWeatherSettings Shown = bWeatherAvailable ? GetEffectiveWeather() : FOntoTwinWeatherSettings();
    Status->SetBoolField(TEXT("weather_available"), bWeatherAvailable);
    Status->SetStringField(TEXT("weather_type"), WeatherTypeId(Shown.Type));
    Status->SetStringField(TEXT("weather_intensity"), WeatherIntensityId(Shown.Intensity));
    Status->SetBoolField(TEXT("weather_temporary"), bWeatherAvailable && bWeatherTemporary);
    if (WebRevision >= 0) Status->SetNumberField(TEXT("environment_revision"), WebRevision);
    else Status->SetField(TEXT("environment_revision"), MakeShared<FJsonValueNull>());
    TArray<TSharedPtr<FJsonValue>> Missing;
    for (const FString& Target : GetMissingTargets())
    {
        Missing.Add(MakeShared<FJsonValueString>(Target));
    }
    Status->SetArrayField(TEXT("missing_targets"), Missing);
    return Status;
}

#if !UE_BUILD_SHIPPING
// Developer commands for tuning the presets and producing comparison shots.
namespace
{
TArray<UOntoTwinEnvironmentComponent*> EnvironmentComponentsIn(UWorld* World)
{
    TArray<UOntoTwinEnvironmentComponent*> Result;
    for (TActorIterator<AActor> It(World); World && It; ++It)
    {
        TArray<UOntoTwinEnvironmentComponent*> Found;
        It->GetComponents<UOntoTwinEnvironmentComponent>(Found);
        Result.Append(Found);
    }
    return Result;
}

FAutoConsoleCommandWithWorldAndArgs GEnvironmentPresetCommand(
    TEXT("ot.Environment.Preset"),
    TEXT("Temporarily switch the lighting preset: level_default | day | dusk | night | showcase | web"),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        const FString Id = Args.IsEmpty() ? FString(TEXT("web")) : Args[0];
        EOntoTwinLightingPreset Preset = EOntoTwinLightingPreset::LevelDefault;
        for (UOntoTwinEnvironmentComponent* Environment : EnvironmentComponentsIn(World))
        {
            if (Id == TEXT("web")) Environment->RestoreWebSettings();
            else if (UOntoTwinEnvironmentComponent::ParsePresetId(Id, Preset)) Environment->SetTemporaryPreset(Preset);
        }
    }));

FAutoConsoleCommandWithWorldAndArgs GWeatherCommand(
    TEXT("ot.Weather"),
    TEXT("Temporarily switch the weather: clear | overcast | fog | rain | snow [light | medium | heavy], or web"),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        const FString Id = Args.IsEmpty() ? FString(TEXT("web")) : Args[0];
        FOntoTwinWeatherSettings Settings;
        if (Args.Num() > 1) UOntoTwinEnvironmentComponent::ParseWeatherIntensityId(Args[1], Settings.Intensity);
        for (UOntoTwinEnvironmentComponent* Environment : EnvironmentComponentsIn(World))
        {
            if (Id == TEXT("web")) Environment->RestoreWebWeather();
            else if (UOntoTwinEnvironmentComponent::ParseWeatherTypeId(Id, Settings.Type)) Environment->SetTemporaryWeather(Settings);
        }
    }));

// ot.Environment.CaptureTour [seconds per preset] [quit]: screenshots of every
// preset under Saved/Screenshots/NEW15/<map>_<preset>.png, scene only (no UI).
FAutoConsoleCommandWithWorldAndArgs GEnvironmentTourCommand(
    TEXT("ot.Environment.CaptureTour"),
    TEXT("Cycle all lighting presets and save one screenshot each; optional: seconds per preset, quit"),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        const float Seconds = Args.Num() > 0 ? FMath::Max(2.0f, FCString::Atof(*Args[0])) : 6.0f;
        const bool bQuit = Args.Contains(TEXT("quit"));
        const TWeakObjectPtr<UWorld> WeakWorld(World);
        TSharedRef<int32> Step = MakeShared<int32>(-1);  // -1 = warm-up
        TSharedRef<bool> bShotPending = MakeShared<bool>(false);
        TSharedRef<float> Elapsed = MakeShared<float>(0.0f);
        FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
            [WeakWorld, Seconds, bQuit, Step, bShotPending, Elapsed](float DeltaTime)
            {
                UWorld* TourWorld = WeakWorld.Get();
                if (!TourWorld) return false;
                *Elapsed += DeltaTime;
                // Wait Seconds for the preset to settle (auto exposure), then
                // shoot; switch only 0.5 s later so the shot shows this preset.
                if (*Elapsed < (*bShotPending ? 0.5f : Seconds)) return true;
                *Elapsed = 0.0f;
                const TArray<EOntoTwinLightingPreset>& Presets = UOntoTwinEnvironmentComponent::AllPresets();
                const FString Map = TourWorld->GetMapName().Replace(*TourWorld->StreamingLevelsPrefix, TEXT(""));
                if (!*bShotPending && Presets.IsValidIndex(*Step))
                {
                    FScreenshotRequest::RequestScreenshot(FPaths::ProjectSavedDir() / TEXT("Screenshots/NEW15") /
                        Map + TEXT("_") + UOntoTwinEnvironmentComponent::PresetId(Presets[*Step]) + TEXT(".png"),
                        false, false);
                    UE_LOG(LogTemp, Log, TEXT("[OT-Environment] tour shot map=%s preset=%s"),
                        *Map, *UOntoTwinEnvironmentComponent::PresetId(Presets[*Step]));
                    *bShotPending = true;
                    return true;
                }
                *bShotPending = false;
                ++(*Step);
                const int32 Count = Presets.Num();
                for (UOntoTwinEnvironmentComponent* Environment : EnvironmentComponentsIn(TourWorld))
                {
                    if (*Step < Count) Environment->SetTemporaryPreset(Presets[*Step]);
                    else Environment->RestoreWebSettings();
                }
                if (*Step < Count) return true;
                if (bQuit) GEngine->Exec(TourWorld, TEXT("quit"));
                return false;
            }));
    }));
}
#endif
