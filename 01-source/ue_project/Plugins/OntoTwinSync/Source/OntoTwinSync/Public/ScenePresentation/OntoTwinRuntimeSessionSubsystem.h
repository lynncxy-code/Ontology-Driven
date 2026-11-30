#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "OntoTwinRuntimeSessionSubsystem.generated.h"

/**
 * State that must survive level changes inside one program run (4.7, 0.3).
 * Does not depend on the host project's own GameInstance class.
 */
UCLASS()
class ONTOTWINSYNC_API UOntoTwinRuntimeSessionSubsystem : public UGameInstanceSubsystem
{
    GENERATED_BODY()

public:
    virtual void Initialize(FSubsystemCollectionBase& Collection) override;

    /** Random id generated once per program start; sent as X-OntoTwin-UE-Run-Id. */
    const FString& GetRunId() const { return RunId; }

    static FString RunIdFor(const UWorld* World);

private:
    FString RunId;
};
