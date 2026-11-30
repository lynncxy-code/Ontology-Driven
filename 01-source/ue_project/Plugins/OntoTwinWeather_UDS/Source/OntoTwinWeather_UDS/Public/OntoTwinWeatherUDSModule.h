#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"
#include "ScenePresentation/OntoTwinWeatherProvider.h"

class AOntoTwinUDSWeatherActor;

/**
 * 4.7 NEW-17 Ultra Dynamic Sky 9.x weather adapter module.
 * Registers IOntoTwinWeatherProvider with UE's IModularFeatures on startup
 * and unregisters cleanly on shutdown.
 */
class ONTOTWINWEATHER_UDS_API FOntoTwinWeatherUDSModule final
    : public IModuleInterface
    , public IOntoTwinWeatherProvider
{
public:
    virtual void StartupModule() override;
    virtual void ShutdownModule() override;

    // IOntoTwinWeatherProvider
    virtual FString GetWeatherProviderId() const override;
    virtual int32 GetWeatherProviderPriority() const override;
    virtual bool IsAvailable(const UWorld* World) const override;
    virtual FOntoTwinWeatherLightingModifier Apply(
        UWorld* World, EOntoTwinWeatherType Type, EOntoTwinWeatherIntensity Intensity) override;
    virtual void Clear(UWorld* World) override;

    /** Active weather actor for a world (used by automation tests and diagnostics). */
    AOntoTwinUDSWeatherActor* FindWeatherActor(const UWorld* World) const;

private:
    void PruneStaleActors();

    TMap<TWeakObjectPtr<UWorld>, TWeakObjectPtr<AOntoTwinUDSWeatherActor>> WorldActors;
    mutable bool bLoggedMissingAssets = false;
#if WITH_EDITOR
    FDelegateHandle CookHandle;
#endif
};
