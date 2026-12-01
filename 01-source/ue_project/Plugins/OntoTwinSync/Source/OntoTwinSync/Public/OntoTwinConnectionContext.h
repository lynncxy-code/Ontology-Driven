#pragma once

#include "CoreMinimal.h"
#include "Engine/World.h"
#include "Interfaces/IHttpRequest.h"
#include "Misc/ConfigCacheIni.h"
#include "OntoTwinBuildIdentity.h"
#include "ScenePresentation/OntoTwinRuntimeSessionSubsystem.h"

// Optional deployment settings in DefaultGame.ini. No customer identity is compiled in.
namespace OntoTwinConnectionContext
{
inline FString Setting(const TCHAR* Key, const FString& Fallback = FString())
{
    FString Value;
    if (GConfig && GConfig->GetString(TEXT("OntoTwin.Connection"), Key, Value, GGameIni))
    {
        Value.TrimStartAndEndInline();
        if (!Value.IsEmpty()) return Value;
    }
    return Fallback;
}

inline bool IsExplicit()
{
    return !Setting(TEXT("ProjectId")).IsEmpty();
}

inline void Apply(TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request, const UWorld* World)
{
    // Every request reports the installed platform version, so the web can tell whether UE matches (NEW-13).
    const FString& Release = OntoTwinInstalledRelease();
    if (!Release.IsEmpty()) Request->SetHeader(TEXT("X-OntoTwin-Plugin-Release"), Release);
    // 4.7: which UE program run this is, so several UE on one dataset are told apart.
    const FString RunId = UOntoTwinRuntimeSessionSubsystem::RunIdFor(World);
    if (!RunId.IsEmpty()) Request->SetHeader(TEXT("X-OntoTwin-UE-Run-Id"), RunId);
    const FString ProjectId = Setting(TEXT("ProjectId"));
    if (ProjectId.IsEmpty()) return;
    // BUG-35: the configured ProjectId is only a fallback. A dataset the caller already
    // resolved from this level's own binding wins, so levels bound to other datasets
    // (4.7 NEW-14 level switch) keep working.
    if (Request->GetHeader(TEXT("X-OntoTwin-Project-Id")).IsEmpty())
    {
        Request->SetHeader(TEXT("X-OntoTwin-Project-Id"), ProjectId);
    }
    const FString UEProjectId = Setting(TEXT("UEProjectId"));
    if (!UEProjectId.IsEmpty()) Request->SetHeader(TEXT("X-OntoTwin-UE-Project-Id"), UEProjectId);
    // Use the actual level; a different level must not borrow this level's binding.
    if (World)
    {
        FString SceneKey = World->GetOutermost()->GetName();
        if (!World->StreamingLevelsPrefix.IsEmpty())
        {
            SceneKey.ReplaceInline(*World->StreamingLevelsPrefix, TEXT(""));
        }
        Request->SetHeader(TEXT("X-OntoTwin-UE-Scene-Id"), SceneKey);
        Request->SetHeader(TEXT("X-OntoTwin-UE-Context"),
            World->WorldType == EWorldType::PIE ? TEXT("pie") :
            (World->WorldType == EWorldType::Editor ? TEXT("editor") : TEXT("runtime")));
    }
}
}
