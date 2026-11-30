#include "ScenePresentation/OntoTwinRuntimeSessionSubsystem.h"

#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Misc/Guid.h"

void UOntoTwinRuntimeSessionSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
    Super::Initialize(Collection);
    RunId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower);
}

FString UOntoTwinRuntimeSessionSubsystem::RunIdFor(const UWorld* World)
{
    const UGameInstance* GameInstance = World ? World->GetGameInstance() : nullptr;
    const UOntoTwinRuntimeSessionSubsystem* Session =
        GameInstance ? GameInstance->GetSubsystem<UOntoTwinRuntimeSessionSubsystem>() : nullptr;
    return Session ? Session->GetRunId() : FString();
}
