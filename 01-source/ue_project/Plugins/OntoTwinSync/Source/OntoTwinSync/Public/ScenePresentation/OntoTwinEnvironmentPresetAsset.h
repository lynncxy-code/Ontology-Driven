#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "OntoTwinEnvironmentPresetAsset.generated.h"

/** The five lighting choices. Ids are shared with the backend (scene_presentation/validators.py). */
UENUM(BlueprintType)
enum class EOntoTwinLightingPreset : uint8
{
    LevelDefault UMETA(DisplayName="关卡原样"),
    Day UMETA(DisplayName="白天"),
    Dusk UMETA(DisplayName="黄昏"),
    Night UMETA(DisplayName="夜晚"),
    Showcase UMETA(DisplayName="展示")
};

/**
 * One platform lighting preset, expressed relative to the level's own lights so
 * that it adapts to however the artist scaled the original scene (D24).
 */
USTRUCT(BlueprintType)
struct ONTOTWINSYNC_API FOntoTwinLightingPresetParams
{
    GENERATED_BODY()

    /** Sun pitch in degrees; negative is above the horizon. Only movable suns can rotate. */
    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="主太阳")
    bool bOverrideSunPitch = false;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="主太阳", meta=(EditCondition="bOverrideSunPitch", ClampMin="-90", ClampMax="90"))
    float SunPitchDeg = -45.0f;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="主太阳", meta=(ClampMin="0"))
    float SunIntensityScale = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="主太阳")
    bool bOverrideSunColor = false;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="主太阳", meta=(EditCondition="bOverrideSunColor"))
    FLinearColor SunColor = FLinearColor::White;

    /** Larger source angle = softer shadow edges. */
    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="主太阳")
    bool bOverrideSunSourceAngle = false;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="主太阳", meta=(EditCondition="bOverrideSunSourceAngle", ClampMin="0", ClampMax="10"))
    float SunSourceAngleDeg = 0.5357f;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="天光", meta=(ClampMin="0"))
    float SkyLightIntensityScale = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="天光")
    FLinearColor SkyLightTint = FLinearColor::White;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="雾", meta=(ClampMin="0"))
    float FogDensityScale = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="雾")
    FLinearColor FogInscatteringTint = FLinearColor::White;

    /** Scales brightness-like scalar parameters on an HDRI sky sphere material. */
    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="天空球", meta=(ClampMin="0"))
    float SkySphereBrightnessScale = 1.0f;

    /** Added to the level's exposure compensation (EV). */
    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="曝光")
    float ExposureBiasAdd = 0.0f;

    /**
     * Stops auto exposure from brightening a dark outdoor preset back to
     * daylight: exposure may not adapt brighter than the level sun's daylight
     * exposure plus this offset. Interiors lit by their own lamps adapt as before.
     */
    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="曝光")
    bool bLimitExposureToLevelSun = false;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="曝光", meta=(EditCondition="bLimitExposureToLevelSun"))
    float ExposureLimitOffsetEV = 0.0f;

    /** Added to the white balance temperature in Kelvin; positive looks warmer. */
    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="色温")
    float WhiteTempShiftKelvin = 0.0f;
};

/**
 * Platform lighting presets (NEW-15). Stored as one Data Asset inside the plugin
 * (/OntoTwinSync/ScenePresentation/DA_OntoTwinLightingPresets) and registered in
 * the cook list. The class defaults below are the fallback when the asset is absent.
 */
UCLASS(BlueprintType)
class ONTOTWINSYNC_API UOntoTwinEnvironmentPresetAsset : public UDataAsset
{
    GENERATED_BODY()

public:
    UOntoTwinEnvironmentPresetAsset();

    static const TCHAR* AssetPath;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="方案", meta=(DisplayName="白天"))
    FOntoTwinLightingPresetParams Day;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="方案", meta=(DisplayName="黄昏"))
    FOntoTwinLightingPresetParams Dusk;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="方案", meta=(DisplayName="夜晚"))
    FOntoTwinLightingPresetParams Night;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="方案", meta=(DisplayName="展示"))
    FOntoTwinLightingPresetParams Showcase;

    /** Kelvin added per unit of the web "色温" slider (-1..+1). */
    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category="参数", meta=(ClampMin="0", ClampMax="5000"))
    float ColorShiftKelvinPerUnit = 2000.0f;

    /** Identity for LevelDefault. */
    const FOntoTwinLightingPresetParams& Get(EOntoTwinLightingPreset Preset) const;

    /** Loaded asset, or the class defaults when the asset is missing. */
    static const UOntoTwinEnvironmentPresetAsset* LoadOrDefault();
};
