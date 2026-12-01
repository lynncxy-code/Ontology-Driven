#include "ScenePresentation/OntoTwinLevelSwitchSettings.h"

#include "Misc/PackageName.h"

UOntoTwinLevelSwitchSettings::UOntoTwinLevelSwitchSettings()
{
    CategoryName = TEXT("Plugins");
    SectionName = TEXT("OntoTwinLevelSwitch");
}

TArray<FOntoTwinResolvedLevel> UOntoTwinLevelSwitchSettings::ResolvedLevels()
{
    const UOntoTwinLevelSwitchSettings* Settings = GetDefault<UOntoTwinLevelSwitchSettings>();
    TArray<TPair<int32, int32>> Order;  // (SortOrder, list index)
    for (int32 Index = 0; Index < Settings->Levels.Num(); ++Index)
        Order.Emplace(Settings->Levels[Index].SortOrder, Index);
    Order.StableSort([](const TPair<int32, int32>& A, const TPair<int32, int32>& B) { return A.Key < B.Key; });

    TArray<FOntoTwinResolvedLevel> Result;
    for (const TPair<int32, int32>& Item : Order)
    {
        const FOntoTwinSwitchableLevel& Entry = Settings->Levels[Item.Value];
        const FString Package = Entry.Map.ToSoftObjectPath().GetLongPackageName();
        if (Package.IsEmpty() || Result.ContainsByPredicate(
            [&Package](const FOntoTwinResolvedLevel& Other) { return Other.MapPackage == Package; }))
        {
            continue;
        }
        FOntoTwinResolvedLevel Level;
        Level.MapPackage = Package;
        Level.SceneId = Entry.SceneId.TrimStartAndEnd();
        if (Level.SceneId.IsEmpty()) Level.SceneId = Package;
        Level.DisplayName = Entry.DisplayName.TrimStartAndEnd();
        if (Level.DisplayName.IsEmpty()) Level.DisplayName = FPackageName::GetShortName(Package);
        Level.PreviewImage = Entry.PreviewImage.ToSoftObjectPath();
        Result.Add(MoveTemp(Level));
    }
    return Result;
}

bool UOntoTwinLevelSwitchSettings::FindByMapPackage(const FString& MapPackage, FOntoTwinResolvedLevel& OutLevel)
{
    for (const FOntoTwinResolvedLevel& Level : ResolvedLevels())
    {
        if (Level.MapPackage == MapPackage)
        {
            OutLevel = Level;
            return true;
        }
    }
    return false;
}

bool UOntoTwinLevelSwitchSettings::FindBySceneId(const FString& SceneId, FOntoTwinResolvedLevel& OutLevel)
{
    for (const FOntoTwinResolvedLevel& Level : ResolvedLevels())
    {
        if (Level.SceneId == SceneId || Level.MapPackage == SceneId)
        {
            OutLevel = Level;
            return true;
        }
    }
    return false;
}

FString UOntoTwinLevelSwitchSettings::ConfiguredSceneId(const FString& MapPackage)
{
    for (const FOntoTwinSwitchableLevel& Entry : GetDefault<UOntoTwinLevelSwitchSettings>()->Levels)
    {
        if (Entry.Map.ToSoftObjectPath().GetLongPackageName() == MapPackage)
            return Entry.SceneId.TrimStartAndEnd();
    }
    return FString();
}

FString UOntoTwinLevelSwitchSettings::MapPackageOf(const UWorld* World)
{
    if (!World) return FString();
    return UWorld::RemovePIEPrefix(World->GetOutermost()->GetName());
}

void UOntoTwinLevelSwitchSettings::CollectCookPackages(TArray<FName>& OutPackages)
{
    for (const FOntoTwinSwitchableLevel& Entry : GetDefault<UOntoTwinLevelSwitchSettings>()->Levels)
    {
        const FString Map = Entry.Map.ToSoftObjectPath().GetLongPackageName();
        if (!Map.IsEmpty()) OutPackages.AddUnique(FName(*Map));
        const FString Preview = Entry.PreviewImage.ToSoftObjectPath().GetLongPackageName();
        if (!Preview.IsEmpty()) OutPackages.AddUnique(FName(*Preview));
    }
}
