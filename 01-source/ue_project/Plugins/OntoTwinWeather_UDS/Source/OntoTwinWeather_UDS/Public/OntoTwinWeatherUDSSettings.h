#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "Engine/World.h"
#include "OntoTwinWeatherUDSSettings.generated.h"

/**
 * How UDS rain/snow Niagara particles collide with roofs and ceilings to stay
 * out of interiors (mirrors UDS 9.x Particle Collision Mode).
 */
UENUM(BlueprintType)
enum class EOntoTwinUDSParticleCollisionMode : uint8
{
    /** Visibility-channel simple collision traces (default; works on Windows & Linux without manual volumes). */
    SimpleCollision UMETA(DisplayName="简单碰撞射线（默认，推荐）"),
    /** GPU Global Distance Field queries (requires GenerateMeshDistanceFields=True). */
    DistanceFieldCollision UMETA(DisplayName="全局距离场（纯 GPU）"),
    /** Disable collision checks completely. */
    NoCollision UMETA(DisplayName="关闭碰撞")
};

/**
 * Project Settings > Plugins > OntoTwin 天气 (UDS) (stored in DefaultGame.ini).
 * Controls UDS 9.x asset root, per-map opt-out (e.g. enclosed showrooms),
 * volumetric clouds, and particle collision behavior.
 */
UCLASS(Config=Game, DefaultConfig, meta=(DisplayName="OntoTwin 天气 (UDS)"))
class ONTOTWINWEATHER_UDS_API UOntoTwinWeatherUDSSettings : public UDeveloperSettings
{
    GENERATED_BODY()

public:
    UOntoTwinWeatherUDSSettings();

    /** Content mount path of the Ultra Dynamic Sky 9.x asset pack. */
    UPROPERTY(EditAnywhere, Config, Category="UDS", meta=(DisplayName="UDS 素材根目录"))
    FString UdsContentRoot = TEXT("/Game/UltraDynamicSky");

    /** Maps where weather is disabled (e.g. enclosed showrooms). IsAvailable returns false on these maps. */
    UPROPERTY(EditAnywhere, Config, Category="Maps", meta=(DisplayName="禁用天气的地图"))
    TArray<TSoftObjectPtr<UWorld>> DisabledMaps;

    /** Render UDS 9.x volumetric clouds for overcast/rain/snow when the map has no existing volumetric cloud. */
    UPROPERTY(EditAnywhere, Config, Category="Clouds", meta=(DisplayName="启用 UDS 体积云"))
    bool bEnableVolumetricClouds = true;

    /** Volumetric cloud view sample count scale (lower = faster, higher = crisper). */
    UPROPERTY(EditAnywhere, Config, Category="Clouds", meta=(DisplayName="体积云采样倍率", ClampMin="0.25", ClampMax="3.0"))
    float CloudViewSampleCountScale = 1.4f;

    /** Particle collision mode for keeping rain/snow out of roofed interiors. */
    UPROPERTY(EditAnywhere, Config, Category="Particles", meta=(DisplayName="室内遮挡碰撞模式"))
    EOntoTwinUDSParticleCollisionMode CollisionMode = EOntoTwinUDSParticleCollisionMode::SimpleCollision;

    /** Upward ceiling check distance in cm (8000 cm = 80 m, handles tall industrial halls). */
    UPROPERTY(EditAnywhere, Config, Category="Particles", meta=(DisplayName="屋顶遮挡检测高度 (cm)", ClampMin="500.0", ClampMax="30000.0"))
    float CeilingCheckHeightCm = 8000.0f;

    /** Horizontal spawn radius around the active camera in cm. */
    UPROPERTY(EditAnywhere, Config, Category="Particles", meta=(DisplayName="粒子生成半径 (cm)", ClampMin="500.0", ClampMax="6000.0"))
    float MaxSpawnDistanceCm = 2200.0f;

    /** Vertical spawn height above the active camera in cm. */
    UPROPERTY(EditAnywhere, Config, Category="Particles", meta=(DisplayName="粒子生成高度 (cm)", ClampMin="200.0", ClampMax="3000.0"))
    float SpawnBoxHeightCm = 700.0f;

    /** Enable small ground splash sprites for rain (no puddles/wet decals per PRD E1). */
    UPROPERTY(EditAnywhere, Config, Category="Particles", meta=(DisplayName="启用雨滴落地水花"))
    bool bEnableRainSplashes = true;

    /** Multiplier over UDS 9.x default rain spawn counts. */
    UPROPERTY(EditAnywhere, Config, Category="Particles", meta=(DisplayName="雨量倍率", ClampMin="0.1", ClampMax="2.0"))
    float RainSpawnMultiplier = 1.0f;

    /** Multiplier over UDS 9.x default snow spawn counts. */
    UPROPERTY(EditAnywhere, Config, Category="Particles", meta=(DisplayName="雪量倍率", ClampMin="0.1", ClampMax="2.0"))
    float SnowSpawnMultiplier = 1.0f;

    /** Normalized content root without trailing slash (falls back to /Game/UltraDynamicSky). */
    FString NormalizedUdsRoot() const;

    /** Package path of a sub-asset under the UDS root, e.g. "Particles/Rain" -> "/Game/UltraDynamicSky/Particles/Rain". */
    FString UdsPackagePath(const TCHAR* RelativePath) const;

    /** Full object path "Package.AssetName" for LoadObject. */
    FString UdsObjectPath(const TCHAR* RelativePath) const;

    /** True when the world's map package (with PIE prefix stripped) appears in DisabledMaps. */
    bool IsMapDisabled(const UWorld* World) const;

    /** Collects the exact UDS 9.x packages used at runtime for ModifyCook. */
    static void CollectCookPackages(TArray<FName>& OutPackages);

    /** Returns true when required UDS 9.x particle assets exist in this project. */
    static bool AreRequiredUdsAssetsPresent();
};
