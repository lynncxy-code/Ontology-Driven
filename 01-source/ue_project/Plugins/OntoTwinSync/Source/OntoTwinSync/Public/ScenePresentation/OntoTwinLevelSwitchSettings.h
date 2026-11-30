#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "OntoTwinLevelSwitchSettings.generated.h"

/** One level artists allow users to switch to (4.7 NEW-14, PRD 1.2). */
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

    /** Shown in the Tab panel dropdown and on the cover page, e.g. 标准厂房. */
    UPROPERTY(EditAnywhere, Category="Level", meta=(DisplayName="显示名称"))
    FString DisplayName;

    /** Cover-page picture. Empty = the platform default backdrop. */
    UPROPERTY(EditAnywhere, Category="Level", meta=(DisplayName="预览图"))
    TSoftObjectPtr<UTexture2D> PreviewImage;

    /** Order in the dropdown (ascending). */
    UPROPERTY(EditAnywhere, Category="Level", meta=(DisplayName="排序"))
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
 * An empty list keeps the Tab panel exactly as before: no level dropdown.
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

    /** The configured scene id for a map package; empty when the map is not listed or has no explicit id. */
    static FString ConfiguredSceneId(const FString& MapPackage);

    /** Map package of a world without the PIE prefix. */
    static FString MapPackageOf(const UWorld* World);

    /** Every map and preview picture, for the cook list (soft references are not cooked by themselves). */
    static void CollectCookPackages(TArray<FName>& OutPackages);
};
