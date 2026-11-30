#pragma once

#include "CoreMinimal.h"
#include "Features/IModularFeatures.h"

class UWorld;

/** 4.7 NEW-17 weather types (web ids: clear / overcast / fog / rain / snow). */
enum class EOntoTwinWeatherType : uint8
{
    Clear,
    Overcast,
    Fog,
    Rain,
    Snow,
};

/** Weather strength (web ids: light / medium / heavy). */
enum class EOntoTwinWeatherIntensity : uint8
{
    Light,
    Medium,
    Heavy,
};

/** Requested weather: what the web saved, or what the Tab panel switched to for this run. */
struct ONTOTWINSYNC_API FOntoTwinWeatherSettings
{
    EOntoTwinWeatherType Type = EOntoTwinWeatherType::Clear;
    EOntoTwinWeatherIntensity Intensity = EOntoTwinWeatherIntensity::Medium;

    bool operator==(const FOntoTwinWeatherSettings& Other) const
    {
        return Type == Other.Type && Intensity == Other.Intensity;
    }
    bool operator!=(const FOntoTwinWeatherSettings& Other) const { return !(*this == Other); }
};

/**
 * Weather light correction. A weather provider never writes the level's sun,
 * sky light or fog itself; it returns this and the environment component folds
 * it into its single composition pipeline (PRD 2.2):
 *
 *   level snapshot -> lighting preset -> 3 parameters -> weather modifier
 */
struct ONTOTWINSYNC_API FOntoTwinWeatherLightingModifier
{
    /** Multiplies the main sun intensity. 1 = unchanged; clamped to 0..1.5. */
    float SunIntensityScale = 1.0f;
    /** Multiplies the sky light intensity. 1 = unchanged; clamped to 0..1.5. */
    float SkyLightIntensityScale = 1.0f;
    /** Added to the height fog density. 0 = unchanged; clamped to 0..1. */
    float FogDensityAdd = 0.0f;

    bool IsIdentity() const
    {
        return FMath::IsNearlyEqual(SunIntensityScale, 1.0f)
            && FMath::IsNearlyEqual(SkyLightIntensityScale, 1.0f)
            && FMath::IsNearlyZero(FogDensityAdd);
    }

    FOntoTwinWeatherLightingModifier Clamped() const
    {
        FOntoTwinWeatherLightingModifier Result;
        Result.SunIntensityScale = FMath::Clamp(FMath::IsFinite(SunIntensityScale) ? SunIntensityScale : 1.0f, 0.0f, 1.5f);
        Result.SkyLightIntensityScale = FMath::Clamp(FMath::IsFinite(SkyLightIntensityScale) ? SkyLightIntensityScale : 1.0f, 0.0f, 1.5f);
        Result.FogDensityAdd = FMath::Clamp(FMath::IsFinite(FogDensityAdd) ? FogDensityAdd : 0.0f, 0.0f, 1.0f);
        return Result;
    }
};

/**
 * 4.7 NEW-17 weather interface (PRD 4.3). The platform plugin only defines it;
 * a separate adapter plugin (for example OntoTwinWeather_UDS) implements it and
 * registers itself as a modular feature:
 *
 *   IModularFeatures::Get().RegisterModularFeature(
 *       IOntoTwinWeatherProvider::GetModularFeatureName(), &Provider);
 *
 * OntoTwinSync never depends on any third-party weather plugin. With no
 * provider registered, weather is reported as unavailable (shown gray) and
 * every other feature keeps working.
 *
 * Contract:
 * - Clear weather is not sent to Apply: the environment component calls
 *   Clear() and uses an identity modifier, so "clear + level default" is
 *   exactly the level as the artist set it up.
 * - Rain and snow must follow the current view every frame
 *   (PlayerCameraManager's camera location), never a particular pawn: the
 *   runtime switches between the default camera, god view, the roaming
 *   character and the F10 editor camera.
 * - Apply may be called repeatedly with new settings; the provider replaces
 *   its previous weather. Clear is also called when the level ends.
 */
class ONTOTWINSYNC_API IOntoTwinWeatherProvider : public IModularFeature
{
public:
    static FName GetModularFeatureName()
    {
        static const FName Name(TEXT("OntoTwinWeatherProvider"));
        return Name;
    }

    /** Short id for logs, e.g. "uds". */
    virtual FString GetWeatherProviderId() const = 0;

    /** Higher priority wins when several providers are available for one map. */
    virtual int32 GetWeatherProviderPriority() const { return 0; }

    /**
     * Whether weather may run on this map. Having the plugin installed does not
     * mean every map allows it (an enclosed showroom can opt out).
     */
    virtual bool IsAvailable(const UWorld* World) const = 0;

    /**
     * Show the weather (rain/snow particles, clouds; only the provider's own
     * objects) and return the light correction for the environment component.
     * Must not modify the level's sun, sky light, sky atmosphere or fog.
     */
    virtual FOntoTwinWeatherLightingModifier Apply(
        UWorld* World, EOntoTwinWeatherType Type, EOntoTwinWeatherIntensity Intensity) = 0;

    /** Remove everything this provider spawned or changed in the world. */
    virtual void Clear(UWorld* World) = 0;
};
