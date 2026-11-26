#include "ScenePresentation/OntoTwinEnvironmentPresetAsset.h"

const TCHAR* UOntoTwinEnvironmentPresetAsset::AssetPath =
    TEXT("/OntoTwinSync/ScenePresentation/DA_OntoTwinLightingPresets.DA_OntoTwinLightingPresets");

UOntoTwinEnvironmentPresetAsset::UOntoTwinEnvironmentPresetAsset()
{
    // Starting values; tuned on the standard levels and confirmed by the product owner.
    Day.bOverrideSunPitch = true;
    Day.SunPitchDeg = -50.0f;
    Day.bOverrideSunColor = true;
    Day.SunColor = FLinearColor(1.0f, 0.97f, 0.92f);

    Dusk.bOverrideSunPitch = true;
    Dusk.SunPitchDeg = -12.0f;
    Dusk.SunIntensityScale = 0.9f;
    Dusk.bOverrideSunColor = true;
    Dusk.SunColor = FLinearColor(1.0f, 0.74f, 0.52f);
    Dusk.SkyLightIntensityScale = 0.85f;
    Dusk.SkyLightTint = FLinearColor(1.0f, 0.85f, 0.74f);
    Dusk.FogDensityScale = 1.1f;
    Dusk.FogInscatteringTint = FLinearColor(1.0f, 0.86f, 0.74f);
    Dusk.ExposureBiasAdd = 0.2f;
    Dusk.WhiteTempShiftKelvin = 250.0f;

    // "Moonlight": a very dim, cool sun high in the sky keeps the physical sky a
    // deep blue and shapes readable, while exposure may not brighten it back.
    Night.bOverrideSunPitch = true;
    Night.SunPitchDeg = -40.0f;
    Night.SunIntensityScale = 0.08f;
    Night.bOverrideSunColor = true;
    Night.SunColor = FLinearColor(0.62f, 0.72f, 1.0f);
    Night.SkyLightIntensityScale = 0.3f;
    Night.SkyLightTint = FLinearColor(0.6f, 0.7f, 1.0f);
    Night.FogDensityScale = 0.8f;
    Night.FogInscatteringTint = FLinearColor(0.15f, 0.2f, 0.35f);
    Night.SkySphereBrightnessScale = 0.08f;
    Night.bLimitExposureToLevelSun = true;
    // Lift dark outdoor scenes through the exposure cap only; a bias would also
    // brighten interiors lit by their own lamps.
    Night.ExposureLimitOffsetEV = -1.1f;
    Night.WhiteTempShiftKelvin = -700.0f;

    Showcase.bOverrideSunPitch = true;
    Showcase.SunPitchDeg = -62.0f;
    Showcase.SunIntensityScale = 0.9f;
    Showcase.bOverrideSunColor = true;
    Showcase.SunColor = FLinearColor::White;
    Showcase.bOverrideSunSourceAngle = true;
    Showcase.SunSourceAngleDeg = 4.0f;
    Showcase.SkyLightIntensityScale = 1.5f;
    Showcase.FogDensityScale = 0.4f;
    Showcase.ExposureBiasAdd = 0.4f;
}

const FOntoTwinLightingPresetParams& UOntoTwinEnvironmentPresetAsset::Get(
    const EOntoTwinLightingPreset Preset) const
{
    static const FOntoTwinLightingPresetParams Identity;
    switch (Preset)
    {
    case EOntoTwinLightingPreset::Day: return Day;
    case EOntoTwinLightingPreset::Dusk: return Dusk;
    case EOntoTwinLightingPreset::Night: return Night;
    case EOntoTwinLightingPreset::Showcase: return Showcase;
    default: return Identity;
    }
}

const UOntoTwinEnvironmentPresetAsset* UOntoTwinEnvironmentPresetAsset::LoadOrDefault()
{
    if (const UOntoTwinEnvironmentPresetAsset* Asset =
            LoadObject<UOntoTwinEnvironmentPresetAsset>(nullptr, AssetPath, nullptr, LOAD_NoWarn | LOAD_Quiet))
    {
        return Asset;
    }
    return GetDefault<UOntoTwinEnvironmentPresetAsset>();
}
