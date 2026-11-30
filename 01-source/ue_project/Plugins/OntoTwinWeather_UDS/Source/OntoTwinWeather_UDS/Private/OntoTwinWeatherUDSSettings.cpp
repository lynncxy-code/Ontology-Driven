#include "OntoTwinWeatherUDSSettings.h"

#include "Misc/PackageName.h"
#include "ScenePresentation/OntoTwinLevelSwitchSettings.h"

namespace
{
const TCHAR* RequiredUdsRelativeAssets[] = {
    TEXT("Particles/Rain"),
    TEXT("Particles/Snow"),
    TEXT("Particles/UDW_WeatherParticle_Parameters"),
    TEXT("Materials/Weather/UltraDynamicWeather_Parameters"),
};

const TCHAR* RuntimeCookUdsRelativeAssets[] = {
    TEXT("Particles/Rain"),
    TEXT("Particles/Snow"),
    TEXT("Particles/UDW_Niagara_Parameters"),
    TEXT("Particles/UDW_WeatherParticle_Parameters"),
    TEXT("Materials/Weather/UltraDynamicWeather_Parameters"),
    TEXT("Materials/Weather/Rain_ParticleMat"),
    TEXT("Materials/Weather/Splash_ParticleMat"),
    TEXT("Materials/Weather/Splash_Droplet_Particle"),
    TEXT("Materials/Weather/Snow_ParticleMat"),
    TEXT("Materials/Material_Instances/Volumetric_Clouds_default"),
    TEXT("Materials/Material_Functions/UDS_VolumetricClouds_MPC"),
    TEXT("Textures/Clouds/CloudsTurbulence"),
    TEXT("Textures/Volumetric_Clouds/Cloud_Profile"),
    TEXT("Textures/3D_Clouds/FormationVolume"),
    TEXT("Textures/3D_Clouds/3D_Cells_64"),
};
}

UOntoTwinWeatherUDSSettings::UOntoTwinWeatherUDSSettings()
{
    CategoryName = TEXT("Plugins");
}

FString UOntoTwinWeatherUDSSettings::NormalizedUdsRoot() const
{
    FString Root = UdsContentRoot.TrimStartAndEnd();
    while (Root.EndsWith(TEXT("/")))
    {
        Root.LeftChopInline(1, EAllowShrinking::No);
    }
    if (Root.IsEmpty() || !Root.StartsWith(TEXT("/")))
    {
        return TEXT("/Game/UltraDynamicSky");
    }
    return Root;
}

FString UOntoTwinWeatherUDSSettings::UdsPackagePath(const TCHAR* RelativePath) const
{
    return NormalizedUdsRoot() + TEXT("/") + RelativePath;
}

FString UOntoTwinWeatherUDSSettings::UdsObjectPath(const TCHAR* RelativePath) const
{
    const FString Package = UdsPackagePath(RelativePath);
    const FString AssetName = FPackageName::GetLongPackageAssetName(Package);
    return Package + TEXT(".") + AssetName;
}

bool UOntoTwinWeatherUDSSettings::IsMapDisabled(const UWorld* World) const
{
    if (!World || DisabledMaps.IsEmpty())
    {
        return false;
    }
    const FString CurrentMap = UOntoTwinLevelSwitchSettings::MapPackageOf(World);
    if (CurrentMap.IsEmpty())
    {
        return false;
    }
    for (const TSoftObjectPtr<UWorld>& Entry : DisabledMaps)
    {
        const FString DisabledPackage = Entry.ToSoftObjectPath().GetLongPackageName();
        if (!DisabledPackage.IsEmpty() && DisabledPackage.Equals(CurrentMap, ESearchCase::IgnoreCase))
        {
            return true;
        }
    }
    return false;
}

bool UOntoTwinWeatherUDSSettings::AreRequiredUdsAssetsPresent()
{
    const UOntoTwinWeatherUDSSettings* Settings = GetDefault<UOntoTwinWeatherUDSSettings>();
    if (!Settings)
    {
        return false;
    }
    for (const TCHAR* RelativePath : RequiredUdsRelativeAssets)
    {
        if (!FPackageName::DoesPackageExist(Settings->UdsPackagePath(RelativePath)))
        {
            return false;
        }
    }
    return true;
}

void UOntoTwinWeatherUDSSettings::CollectCookPackages(TArray<FName>& OutPackages)
{
    const UOntoTwinWeatherUDSSettings* Settings = GetDefault<UOntoTwinWeatherUDSSettings>();
    if (!Settings)
    {
        return;
    }
    int32 Added = 0;
    for (const TCHAR* RelativePath : RuntimeCookUdsRelativeAssets)
    {
        const FString Package = Settings->UdsPackagePath(RelativePath);
        if (FPackageName::DoesPackageExist(Package))
        {
            OutPackages.AddUnique(FName(*Package));
            ++Added;
        }
    }
    UE_LOG(LogTemp, Log, TEXT("[OT-Weather-UDS] registered %d UDS runtime packages for cook (root=%s)"),
        Added, *Settings->NormalizedUdsRoot());
}
