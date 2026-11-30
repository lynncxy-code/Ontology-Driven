#include "OntoTwinWeatherUDSModule.h"

#include "OntoTwinUDSWeatherActor.h"
#include "OntoTwinWeatherUDSSettings.h"

#include "Engine/World.h"
#include "Features/IModularFeatures.h"
#include "GameDelegates.h"

void FOntoTwinWeatherUDSModule::StartupModule()
{
#if WITH_EDITOR
    // UDS 9.x assets are loaded dynamically by path at runtime; list them for the cooker.
    CookHandle = FGameDelegates::Get().GetModifyCookDelegate().AddLambda(
        [](TConstArrayView<const ITargetPlatform*>, TArray<FName>& Packages, TArray<FName>&)
        {
            UOntoTwinWeatherUDSSettings::CollectCookPackages(Packages);
        });
#endif
    IModularFeatures::Get().RegisterModularFeature(
        IOntoTwinWeatherProvider::GetModularFeatureName(), this);
    UE_LOG(LogTemp, Log, TEXT("[OT-Weather-UDS] provider registered (assets_present=%d)"),
        UOntoTwinWeatherUDSSettings::AreRequiredUdsAssetsPresent() ? 1 : 0);
}

void FOntoTwinWeatherUDSModule::ShutdownModule()
{
#if WITH_EDITOR
    FGameDelegates::Get().GetModifyCookDelegate().Remove(CookHandle);
#endif
    // Clean up any spawned actors before unregistering.
    for (auto& Pair : WorldActors)
    {
        if (AOntoTwinUDSWeatherActor* Actor = Pair.Value.Get())
        {
            Actor->ClearWeather();
            Actor->Destroy();
        }
    }
    WorldActors.Reset();

    if (IModularFeatures::Get().IsModularFeatureAvailable(
        IOntoTwinWeatherProvider::GetModularFeatureName()))
    {
        IModularFeatures::Get().UnregisterModularFeature(
            IOntoTwinWeatherProvider::GetModularFeatureName(), this);
    }
}

FString FOntoTwinWeatherUDSModule::GetWeatherProviderId() const
{
    return TEXT("uds");
}

int32 FOntoTwinWeatherUDSModule::GetWeatherProviderPriority() const
{
    return 10;
}

bool FOntoTwinWeatherUDSModule::IsAvailable(const UWorld* World) const
{
    if (!World)
    {
        return false;
    }
    if (!UOntoTwinWeatherUDSSettings::AreRequiredUdsAssetsPresent())
    {
        if (!bLoggedMissingAssets)
        {
            bLoggedMissingAssets = true;
            const UOntoTwinWeatherUDSSettings* Settings = GetDefault<UOntoTwinWeatherUDSSettings>();
            UE_LOG(LogTemp, Warning,
                TEXT("[OT-Weather-UDS] UDS 9.x assets not found under %s; weather unavailable on this project"),
                Settings ? *Settings->NormalizedUdsRoot() : TEXT("/Game/UltraDynamicSky"));
        }
        return false;
    }
    const UOntoTwinWeatherUDSSettings* Settings = GetDefault<UOntoTwinWeatherUDSSettings>();
    if (Settings && Settings->IsMapDisabled(World))
    {
        return false;
    }
    return true;
}

AOntoTwinUDSWeatherActor* FOntoTwinWeatherUDSModule::FindWeatherActor(const UWorld* World) const
{
    if (!World)
    {
        return nullptr;
    }
    const TWeakObjectPtr<UWorld> Key(const_cast<UWorld*>(World));
    if (const TWeakObjectPtr<AOntoTwinUDSWeatherActor>* Found = WorldActors.Find(Key))
    {
        return Found->Get();
    }
    return nullptr;
}

void FOntoTwinWeatherUDSModule::PruneStaleActors()
{
    for (auto It = WorldActors.CreateIterator(); It; ++It)
    {
        if (!It.Key().IsValid() || !It.Value().IsValid())
        {
            It.RemoveCurrent();
        }
    }
}

FOntoTwinWeatherLightingModifier FOntoTwinWeatherUDSModule::Apply(
    UWorld* World, const EOntoTwinWeatherType Type, const EOntoTwinWeatherIntensity Intensity)
{
    PruneStaleActors();
    if (!World || World->bIsTearingDown || !IsAvailable(World))
    {
        return FOntoTwinWeatherLightingModifier();
    }
    if (Type == EOntoTwinWeatherType::Clear)
    {
        Clear(World);
        return FOntoTwinWeatherLightingModifier();
    }

    AOntoTwinUDSWeatherActor* Actor = FindWeatherActor(World);
    if (!Actor)
    {
        FActorSpawnParameters Params;
        Params.ObjectFlags = RF_Transient;
        Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
        Actor = World->SpawnActor<AOntoTwinUDSWeatherActor>(
            AOntoTwinUDSWeatherActor::StaticClass(), FTransform::Identity, Params);
        if (!Actor)
        {
            UE_LOG(LogTemp, Warning, TEXT("[OT-Weather-UDS] failed to spawn AOntoTwinUDSWeatherActor"));
            return FOntoTwinWeatherLightingModifier();
        }
        WorldActors.Add(World, Actor);
    }

    const FOntoTwinWeatherLightingModifier Modifier = Actor->ApplyWeather(Type, Intensity);
    UE_LOG(LogTemp, Log,
        TEXT("[OT-Weather-UDS] applied type=%d intensity=%d sun=%.2f sky=%.2f fog_add=%.3f"),
        static_cast<int32>(Type), static_cast<int32>(Intensity),
        Modifier.SunIntensityScale, Modifier.SkyLightIntensityScale, Modifier.FogDensityAdd);
    return Modifier;
}

void FOntoTwinWeatherUDSModule::Clear(UWorld* World)
{
    PruneStaleActors();
    if (!World)
    {
        return;
    }
    const TWeakObjectPtr<UWorld> Key(World);
    TWeakObjectPtr<AOntoTwinUDSWeatherActor> Found;
    if (WorldActors.RemoveAndCopyValue(Key, Found))
    {
        if (AOntoTwinUDSWeatherActor* Actor = Found.Get())
        {
            Actor->ClearWeather();
            if (!World->bIsTearingDown)
            {
                Actor->Destroy();
            }
        }
    }
}

IMPLEMENT_MODULE(FOntoTwinWeatherUDSModule, OntoTwinWeather_UDS)
