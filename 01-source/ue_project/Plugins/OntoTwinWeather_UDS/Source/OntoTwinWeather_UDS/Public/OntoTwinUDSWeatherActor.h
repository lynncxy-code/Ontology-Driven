#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "ScenePresentation/OntoTwinWeatherProvider.h"
#include "OntoTwinUDSWeatherActor.generated.h"

class UMaterialInstanceDynamic;
class UMaterialParameterCollection;
class UNiagaraComponent;
class UNiagaraSystem;
class UVolumetricCloudComponent;

/**
 * Transient world actor owned by OntoTwinWeather_UDS.
 *
 * Strictly obeys PRD 2.2 (single lighting composition pipeline):
 * - NEVER modifies the level's DirectionalLight, SkyLight, SkyAtmosphere,
 *   ExponentialHeightFog, or PostProcess volumes.
 * - Directly drives UDS 9.x's Niagara rain/snow systems and volumetric cloud
 *   material/MPC, keeping rain/snow out of interiors via UDS particle collision.
 * - Tracks PlayerCameraManager every frame in TG_PostUpdateWork so weather
 *   follows default camera, god view, roaming character, and F10 editor camera.
 */
UCLASS(NotPlaceable, Transient)
class ONTOTWINWEATHER_UDS_API AOntoTwinUDSWeatherActor : public AActor
{
    GENERATED_BODY()

public:
    AOntoTwinUDSWeatherActor();

    /** Applies the requested weather and returns the light correction for UOntoTwinEnvironmentComponent. */
    FOntoTwinWeatherLightingModifier ApplyWeather(
        EOntoTwinWeatherType Type, EOntoTwinWeatherIntensity Intensity);

    /** Clears active Niagara effects, clouds, and resets UDS MPC state cleanly. */
    void ClearWeather();

    /** Computes the calibrated lighting modifier without spawning/mutating world state. */
    static FOntoTwinWeatherLightingModifier ComputeLightingModifier(
        EOntoTwinWeatherType Type, EOntoTwinWeatherIntensity Intensity);

    /** Latest camera location tracked by this actor (exposed for automated verification). */
    FVector GetTrackedCameraLocation() const { return LastCameraLocation; }
    FVector GetTrackedCameraForward() const { return LastCameraForward; }
    EOntoTwinWeatherType GetActiveWeatherType() const { return ActiveType; }
    EOntoTwinWeatherIntensity GetActiveWeatherIntensity() const { return ActiveIntensity; }
    UNiagaraComponent* GetActiveNiagaraComponent() const { return ActiveNiagara; }
    UVolumetricCloudComponent* GetVolumetricCloudComponent() const { return VolumetricCloud; }

    /** Public hook so tests can force an immediate camera sync without ticking a full frame. */
    void UpdateCameraTracking();

protected:
    virtual void Tick(float DeltaTime) override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
    UPROPERTY(Transient)
    TObjectPtr<USceneComponent> Root = nullptr;

    UPROPERTY(Transient)
    TObjectPtr<UNiagaraComponent> RainComponent = nullptr;

    UPROPERTY(Transient)
    TObjectPtr<UNiagaraComponent> SnowComponent = nullptr;

    UPROPERTY(Transient)
    TObjectPtr<UVolumetricCloudComponent> VolumetricCloud = nullptr;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInstanceDynamic> CloudMID = nullptr;

    UPROPERTY(Transient)
    TObjectPtr<UNiagaraSystem> CachedRainSystem = nullptr;

    UPROPERTY(Transient)
    TObjectPtr<UNiagaraSystem> CachedSnowSystem = nullptr;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialParameterCollection> WeatherMPC = nullptr;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialParameterCollection> ParticleMPC = nullptr;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialParameterCollection> CloudsMPC = nullptr;

    UNiagaraComponent* ActiveNiagara = nullptr;
    EOntoTwinWeatherType ActiveType = EOntoTwinWeatherType::Clear;
    EOntoTwinWeatherIntensity ActiveIntensity = EOntoTwinWeatherIntensity::Medium;
    float ActiveCloudCoverage = 0.0f;
    float CloudDriftElapsed = 0.0f;
    FVector LastCameraLocation = FVector::ZeroVector;
    FVector LastCameraForward = FVector::ForwardVector;

    void LoadMaterialCollections();
    void ConfigureSharedNiagaraParameters(UNiagaraComponent* Component) const;
    void EnsureRainComponent();
    void EnsureSnowComponent();
    void DeactivateParticles();
    void ApplyClouds(float CloudCoverage0to10);
    void ClearClouds();
    void UpdateCloudLightingAndDrift(float DeltaTime);
    void ResetWeatherMpcState();
    bool LevelHasExternalVolumetricCloud() const;
    bool ResolveCameraView(FVector& OutLocation, FVector& OutForward) const;
};
