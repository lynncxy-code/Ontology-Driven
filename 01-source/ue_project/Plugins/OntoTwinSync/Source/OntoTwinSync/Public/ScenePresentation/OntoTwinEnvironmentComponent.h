#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Dom/JsonObject.h"
#include "ScenePresentation/OntoTwinEnvironmentPresetAsset.h"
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
 * Weather light correction (NEW-17). The weather adapter never writes the
 * level's sun/sky/fog itself; it hands this to the environment component.
 */
struct ONTOTWINSYNC_API FOntoTwinWeatherLightingModifier
{
    float SunIntensityScale = 1.0f;
    float SkyLightIntensityScale = 1.0f;
    float FogDensityAdd = 0.0f;

    bool IsIdentity() const
    {
        return FMath::IsNearlyEqual(SunIntensityScale, 1.0f)
            && FMath::IsNearlyEqual(SkyLightIntensityScale, 1.0f)
            && FMath::IsNearlyZero(FogDensityAdd);
    }
};

/**
 * 4.7 NEW-15 global lighting. The only object allowed to write the level's sun,
 * sky light, sky, fog and exposure (single composition pipeline, PRD 2.2):
 *
 *   level snapshot -> lighting preset -> 3 parameters -> weather modifier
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

    /** NEW-17 entry point for the weather correction. */
    void SetWeatherModifier(const FOntoTwinWeatherLightingModifier& Modifier);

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
    float BaselineWhiteTemp = 6500.0f;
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

    void EnsurePostProcessComponent();
    void CaptureSkySphere();
    void RestoreLevel();
};
