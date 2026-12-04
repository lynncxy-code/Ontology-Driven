#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Dom/JsonObject.h"
#include "Engine/Scene.h"
#include "ScenePresentation/OntoTwinEnvironmentPresetAsset.h"
#include "ScenePresentation/OntoTwinWeatherProvider.h"
#include "OntoTwinEnvironmentComponent.generated.h"

class UDirectionalLightComponent;
class UExponentialHeightFogComponent;
class UMaterialInstanceDynamic;
class UPostProcessComponent;
class USkyAtmosphereComponent;
class USkyLightComponent;

/** The three user parameters plus the preset, as set on the web (D23). */
struct ONTOTWINSYNC_API FOntoTwinLightingSettings
{
    EOntoTwinLightingPreset Preset = EOntoTwinLightingPreset::LevelDefault;
    float ExposureBias = 0.0f;   // EV, -2..+2
    float ColorShift = 0.0f;     // dimensionless, -1 (cooler) .. +1 (warmer)
    bool bShadows = true;        // false forces the main sun to stop casting shadows

    bool operator==(const FOntoTwinLightingSettings& Other) const
    {
        return Preset == Other.Preset
            && FMath::IsNearlyEqual(ExposureBias, Other.ExposureBias, 0.001f)
            && FMath::IsNearlyEqual(ColorShift, Other.ColorShift, 0.001f)
            && bShadows == Other.bShadows;
    }
    bool operator!=(const FOntoTwinLightingSettings& Other) const { return !(*this == Other); }
};

/**
 * 4.7 NEW-15 global lighting. The only object allowed to write the level's sun,
 * sky light, sky, fog and exposure (single composition pipeline, PRD 2.2):
 *
 *   level snapshot -> lighting preset -> 3 parameters -> weather modifier
 *
 * NEW-17: also owns the weather request (web value or Tab temporary switch) and
 * drives the registered IOntoTwinWeatherProvider, whose light correction comes
 * back through the same pipeline.
 *
 * Every change recomputes the final values from the snapshot in one pass, so
 * returning to "clear + level default" always restores the level exactly.
 */
UCLASS(ClassGroup=(OntoTwin), meta=(BlueprintSpawnableComponent))
class ONTOTWINSYNC_API UOntoTwinEnvironmentComponent : public UActorComponent
{
    GENERATED_BODY()

public:
    UOntoTwinEnvironmentComponent();

    /** `environment` block of /api/v2/scene-interactions/runtime; ignored when absent. */
    void ApplyRuntimeProjection(const TSharedPtr<FJsonObject>& Environment);

    /** Tab panel: switch the preset for this run only (not saved). */
    void SetTemporaryPreset(EOntoTwinLightingPreset Preset);

    /** Tab panel: drop the temporary preset and return to the web settings. */
    void RestoreWebSettings();

    /** Folds a weather light correction into the pipeline (normally set by the weather provider). */
    void SetWeatherModifier(const FOntoTwinWeatherLightingModifier& Modifier);

    // ---- NEW-17 weather ------------------------------------------------

    /** Tab panel: switch the weather for this run only (not saved). Ignored while unavailable. */
    void SetTemporaryWeather(const FOntoTwinWeatherSettings& Settings);

    /** Tab panel: drop the temporary weather and return to the web settings. */
    void RestoreWebWeather();

    /** True when a registered weather provider allows weather on this map. */
    bool IsWeatherAvailable() const;
    FOntoTwinWeatherSettings GetEffectiveWeather() const;
    FOntoTwinWeatherSettings GetWebWeather() const { return WebWeather; }
    bool IsWeatherTemporary() const { return bWeatherTemporary; }
    bool HasWebWeather() const { return bHasWebWeather; }
    FOntoTwinWeatherLightingModifier GetWeatherModifier() const { return Weather; }

    static FString WeatherTypeId(EOntoTwinWeatherType Type);
    static FString WeatherTypeLabel(EOntoTwinWeatherType Type);
    static FString WeatherIntensityId(EOntoTwinWeatherIntensity Intensity);
    static FString WeatherIntensityLabel(EOntoTwinWeatherIntensity Intensity);
    static bool ParseWeatherTypeId(const FString& Id, EOntoTwinWeatherType& OutType);
    static bool ParseWeatherIntensityId(const FString& Id, EOntoTwinWeatherIntensity& OutIntensity);
    static const TArray<EOntoTwinWeatherType>& AllWeatherTypes();
    static const TArray<EOntoTwinWeatherIntensity>& AllWeatherIntensities();
    /** "雨 · 大", or "晴" for clear weather. */
    static FString WeatherLabel(const FOntoTwinWeatherSettings& Settings);

    /** Re-evaluates the provider and re-applies the effective weather. */
    void RefreshWeather(const TCHAR* Reason);

    /** `environment` block of the 2 s heartbeat. */
    TSharedRef<FJsonObject> BuildHeartbeatStatus() const;

    EOntoTwinLightingPreset GetEffectivePreset() const;
    EOntoTwinLightingPreset GetWebPreset() const { return WebSettings.Preset; }
    /** The user adjustment applied now: the web one, or the temporary preset's own. */
    FOntoTwinLightingSettings GetAppliedAdjustment() const;
    /** Test hook: the web-side adjustment saved for one preset (neutral if none). */
    FOntoTwinLightingSettings GetWebAdjustment(EOntoTwinLightingPreset Preset) const;
    bool IsTemporary() const { return bTemporary; }
    bool HasWebSettings() const { return bHasWebSettings; }
    bool HasBakedLighting() const { return bBakedLighting; }
    TArray<FString> GetMissingTargets() const;

    static FString PresetId(EOntoTwinLightingPreset Preset);
    static FString PresetLabel(EOntoTwinLightingPreset Preset);
    static bool ParsePresetId(const FString& Id, EOntoTwinLightingPreset& OutPreset);
    static const TArray<EOntoTwinLightingPreset>& AllPresets();

    /** Loads presets, adds the post process component and snapshots the level. BeginPlay calls it. */
    void InitializeEnvironment();
    void CaptureLevelSnapshot();
    void Recompose(const TCHAR* Reason);
    UPostProcessComponent* GetPostProcessComponent() const { return PostProcess; }
    UExponentialHeightFogComponent* GetWeatherFogComponent() const { return WeatherFog; }

protected:
    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
    struct FSunSnapshot
    {
        TWeakObjectPtr<UDirectionalLightComponent> Light;
        float Intensity = 0.0f;
        FColor Color = FColor::White;
        FRotator Rotation = FRotator::ZeroRotator;
        float SourceAngle = 0.0f;
        bool bCastShadows = true;
    };
    struct FSkyLightSnapshot
    {
        TWeakObjectPtr<USkyLightComponent> Light;
        float Intensity = 0.0f;
        FColor Color = FColor::White;
    };
    struct FFogSnapshot
    {
        TWeakObjectPtr<UExponentialHeightFogComponent> Fog;
        float Density = 0.0f;
        FLinearColor Inscattering = FLinearColor::Black;
    };
    struct FSkySphereParam
    {
        TWeakObjectPtr<UMaterialInstanceDynamic> Material;
        FName Name;
        float Original = 0.0f;
    };

    UPROPERTY(Transient)
    TObjectPtr<UPostProcessComponent> PostProcess = nullptr;

    // On-demand height fog used only when the level has no artist-placed fog
    // and weather requests FogDensityAdd > 0 (e.g. Fog weather in fogless maps).
    UPROPERTY(Transient)
    TObjectPtr<UExponentialHeightFogComponent> WeatherFog = nullptr;

    UPROPERTY(Transient)
    TObjectPtr<const UOntoTwinEnvironmentPresetAsset> Presets = nullptr;

    // Sky sphere materials we turned into dynamic instances; kept alive here.
    UPROPERTY(Transient)
    TArray<TObjectPtr<UMaterialInstanceDynamic>> SkySphereMaterials;

    TWeakObjectPtr<AActor> SkySphereActor;
    FSunSnapshot Sun;
    FSkyLightSnapshot SkyLight;
    FFogSnapshot Fog;
    TWeakObjectPtr<USkyAtmosphereComponent> Atmosphere;
    TArray<FSkySphereParam> SkySphereParams;
    float BaselineExposureBias = 0.0f;
    bool bHasBaselineAutoExposureMinBrightness = false;
    float BaselineAutoExposureMinBrightness = 0.0f;
    float BaselineWhiteTemp = 6500.0f;
    TEnumAsByte<ETemperatureMethod> BaselineTemperatureType = ETemperatureMethod::TEMP_WhiteBalance;
    bool bSnapshotCaptured = false;
    bool bBakedLighting = false;

    FOntoTwinLightingSettings WebSettings;
    // Each preset keeps its own adjustment on the web (2026-11-29). WebSettings
    // holds the active preset's; this map serves the Tab panel's temporary switch.
    TMap<uint8, FOntoTwinLightingSettings> WebAdjustments;
    bool bHasWebSettings = false;
    int32 WebRevision = INDEX_NONE;
    bool bTemporary = false;
    EOntoTwinLightingPreset TemporaryPreset = EOntoTwinLightingPreset::LevelDefault;
    FOntoTwinWeatherLightingModifier Weather;

    FOntoTwinWeatherSettings WebWeather;
    bool bHasWebWeather = false;
    bool bWeatherTemporary = false;
    FOntoTwinWeatherSettings TemporaryWeather;
    // The provider that currently has weather in this world (to Clear it later).
    // Only compared against the live modular feature list, never dereferenced blindly.
    IOntoTwinWeatherProvider* AppliedWeatherProvider = nullptr;
    FOntoTwinWeatherSettings AppliedWeather;
    FDelegateHandle WeatherProviderRegisteredHandle;
    FDelegateHandle WeatherProviderUnregisteredHandle;

    IOntoTwinWeatherProvider* FindWeatherProvider() const;
    bool IsRegisteredWeatherProvider(const IOntoTwinWeatherProvider* Provider) const;
    void ClearAppliedWeather();
    void ApplyWeatherProjection(const TSharedPtr<FJsonObject>& Environment);
    void OnWeatherProviderRegistered(const FName& Type, IModularFeature* Feature);
    void OnWeatherProviderUnregistered(const FName& Type, IModularFeature* Feature);

    void EnsurePostProcessComponent();
    void EnsureWeatherFogComponent();
    void CaptureSkySphere();
    void RestoreLevel();
};
