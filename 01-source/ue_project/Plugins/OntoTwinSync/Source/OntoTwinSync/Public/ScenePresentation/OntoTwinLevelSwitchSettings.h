#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "OntoTwinLevelSwitchSettings.generated.h"

/**
 * One level entry (4.7 NEW-14, PRD 1.2). Since OPT-16 the platform decides which
 * levels are switchable; an entry here only adds a preview picture, or the map
 * of a custom scene id the platform does not know the path of yet.
 */
USTRUCT(BlueprintType)
struct ONTOTWINSYNC_API FOntoTwinSwitchableLevel
{
    GENERATED_BODY()

    /** The map to open. */
    UPROPERTY(EditAnywhere, Category="Level", meta=(DisplayName="地图"))
    TSoftObjectPtr<UWorld> Map;

    /**
     * Optional. Empty = the map package path. The only place the scene id of a
     * level that is not loaded yet can come from.
     */
    UPROPERTY(EditAnywhere, Category="Level", meta=(DisplayName="场景编号"))
    FString SceneId;

    /** OPT-16: no longer used; the name comes from the web page (后台). */
    UPROPERTY(EditAnywhere, Category="Level", meta=(DisplayName="显示名称（已由后台配置取代，不再生效）"))
    FString DisplayName;

    /** Cover-page picture. Empty = the platform default backdrop. */
    UPROPERTY(EditAnywhere, Category="Level", meta=(DisplayName="预览图"))
    TSoftObjectPtr<UTexture2D> PreviewImage;

    /** OPT-16: no longer used; the platform orders the list. */
    UPROPERTY(EditAnywhere, Category="Level", meta=(DisplayName="排序（已由后台配置取代，不再生效）"))
    int32 SortOrder = 0;
};

/** A configured level with every fallback already applied. */
struct ONTOTWINSYNC_API FOntoTwinResolvedLevel
{
    FString MapPackage;      // /Game/StandardScenes/Maps/Factory
    FString SceneId;         // configured id, or the map package
    FString DisplayName;     // configured name, or the short map name
    FSoftObjectPath PreviewImage;
};

/**
 * Project Settings > Plugins > OntoTwin 关卡切换 (stored in DefaultGame.ini).
 * Optional since OPT-16 (D40): only preview pictures, and the map of a custom
 * scene id as a fallback. Which levels show up is decided on the web page.
 */
UCLASS(Config=Game, DefaultConfig, meta=(DisplayName="OntoTwin 关卡切换"))
class ONTOTWINSYNC_API UOntoTwinLevelSwitchSettings : public UDeveloperSettings
{
    GENERATED_BODY()

public:
    UOntoTwinLevelSwitchSettings();

    UPROPERTY(EditAnywhere, Config, Category="Levels", meta=(DisplayName="可切换的关卡", TitleProperty="DisplayName"))
    TArray<FOntoTwinSwitchableLevel> Levels;

    /** Valid entries (map set, no duplicates) sorted by SortOrder, then list order. */
    static TArray<FOntoTwinResolvedLevel> ResolvedLevels();

    /** The configured entry for a map package (PIE prefix already removed), if any. */
    static bool FindByMapPackage(const FString& MapPackage, FOntoTwinResolvedLevel& OutLevel);

    /** The configured entry whose scene id (or map package) matches, if any. */
    static bool FindBySceneId(const FString& SceneId, FOntoTwinResolvedLevel& OutLevel);

    /** The configured scene id for a map package; empty when the map is not listed or has no explicit id. */
    static FString ConfiguredSceneId(const FString& MapPackage);

    /** Map package of a world without the PIE prefix. */
    static FString MapPackageOf(const UWorld* World);

    /** Every map and preview picture, for the cook list (soft references are not cooked by themselves). */
    static void CollectCookPackages(TArray<FName>& OutPackages);
};
