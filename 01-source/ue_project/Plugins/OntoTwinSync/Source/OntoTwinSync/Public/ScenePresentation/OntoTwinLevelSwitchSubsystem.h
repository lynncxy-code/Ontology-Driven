#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "Interfaces/IHttpRequest.h"
#include "ScenePresentation/OntoTwinLevelSwitchSettings.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "OntoTwinLevelSwitchSubsystem.generated.h"

class ATwinSceneManager;
class SWidget;
class UTexture2D;
struct FSlateBrush;
struct FSlateDynamicImageBrush;

enum class EOntoTwinLevelBindingState : uint8
{
    Unknown,    // not in the platform list (e.g. a console switch to any map)
    Querying,
    Bound,
    Unbound
};

/** The entry transition stored in the target level's dataset (web page, PRD 1.6). */
struct ONTOTWINSYNC_API FOntoTwinLevelTransitionConfig
{
    FString Mode = TEXT("fade");
    float DurationSeconds = 0.5f;
    bool bShowProgress = true;
};

/** One row of the Tab panel level dropdown (OPT-16: from the platform list). */
struct ONTOTWINSYNC_API FOntoTwinLevelOption
{
    FOntoTwinResolvedLevel Level;
    bool bCurrent = false;
    /** The web page's "默认打开" level (D42). */
    bool bDefault = false;
    EOntoTwinLevelBindingState State = EOntoTwinLevelBindingState::Unknown;
    FString ProjectName;
    FOntoTwinLevelTransitionConfig Transition;
};

/** What a transition draws. ``Image`` is the preview (cover) or the old frame (dissolve). */
struct ONTOTWINSYNC_API FOntoTwinLevelTransitionView
{
    FString TargetName;
    const FSlateBrush* Image = nullptr;
    bool bShowProgress = true;
    TAttribute<FText> Progress;
};

/**
 * A transition style. New styles register under a new mode id; the switch flow
 * itself never changes (PRD 1.5 "可扩展的注册表").
 */
class ONTOTWINSYNC_API IOntoTwinLevelTransition
{
public:
    virtual ~IOntoTwinLevelTransition() = default;
    /** Keep the last rendered frame of the old level and show it while loading. */
    virtual bool NeedsSnapshot() const { return false; }
    /** Stay covered until the first device batch is in (at most 5 s). */
    virtual bool WaitsForDevices() const { return false; }
    /** Full-screen content: shown on the viewport and, for the load itself, by MoviePlayer. */
    virtual TSharedRef<SWidget> BuildContent(const FOntoTwinLevelTransitionView& View, bool bLoadingScreen) const = 0;
};

/**
 * 4.7 NEW-14 level switch. Lives on the GameInstance so it survives OpenLevel
 * (snapshot, overlay, pending transition) without depending on the host
 * project's GameInstance class.
 */
UCLASS()
class ONTOTWINSYNC_API UOntoTwinLevelSwitchSubsystem : public UGameInstanceSubsystem
{
    GENERATED_BODY()

public:
    static UOntoTwinLevelSwitchSubsystem* Get(const UObject* WorldContext);
    /** True while a transition overlay covers the screen (the model loading card waits). */
    static bool IsCovering(const UObject* WorldContext);
    static void RegisterTransition(FName Mode, TSharedRef<IOntoTwinLevelTransition> Transition);

    virtual void Initialize(FSubsystemCollectionBase& Collection) override;
    virtual void Deinitialize() override;

    /**
     * OPT-16: true when the platform list has at least one level besides the
     * current one. Never fetched a list (offline from the start): false.
     */
    bool HasLevels() const;
    TArray<FOntoTwinLevelOption> GetOptions() const;
    FString CurrentLevelDisplayName() const;
    /** Bumped whenever the list changes, so the Tab panel can show / hide / relabel the row. */
    int32 GetStatusGeneration() const { return StatusGeneration; }

    /**
     * Fetch the level list again (Space tab shown, dropdown opened). A failed
     * fetch keeps the last list (PRD 1.2).
     */
    void RefreshStatuses();
    /**
     * Entry point from the dropdown: switches right away (OPT-13, no plain
     * confirmation); only unsaved / saving / missing-map cases show a dialog.
     */
    void RequestSwitch(const FString& MapPackage);
    bool IsBusy() const { return Phase != EPhase::Idle; }
    /** Close an open dialog as if "取消" was pressed. */
    void DismissDialog();

    // Shared with the self-test console commands.
    static bool IsMapInProgram(const FString& MapPackage);

private:
    enum class EPhase : uint8
    {
        Idle, Dialog, WaitingSave, Preparing, Capturing, FadingIn, Holding, Loading, Waiting, FadingOut
    };
    enum class EDialog : uint8 { Dirty, Saving, MissingMap, SaveFailed };

    bool Tick(float DeltaTime);
    void SetPhase(EPhase InPhase);
    double Now() const { return FPlatformTime::Seconds(); }
    UWorld* CurrentWorld() const;
    ATwinSceneManager* FindSceneManager() const;
    FOntoTwinLevelOption OptionFor(const FString& MapPackage) const;

    void ShowDialog(EDialog Kind);
    void CloseDialog();
    void HandleDialogPrimary();
    void HandleDialogSecondary();

    void BeginSwitch();
    void StartTransition();
    void OnSnapshotCaptured(int32 Width, int32 Height, const TArray<FColor>& Colors);
    void ShowOverlay(float Opacity);
    void DetachOverlay();
    void OpenTarget();
    void FinishSwitch(const TCHAR* Reason);
    void OnPreLoadMap(const FString& MapName);
    void OnPostLoadMap(UWorld* World);
    bool DevicesSettled() const;
    FText ProgressText() const;

    void SendStatusQuery(TFunction<void()> OnDone);
    void OnStatusResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bSucceeded, int32 Generation);
    /** D42: once per program start, enter the web page's default level. */
    void MaybeEnterDefaultLevel();
    static bool AutoDefaultAllowed();

    TSharedPtr<IOntoTwinLevelTransition> ResolveTransition(FString& InOutMode) const;

    // ── state ─────────────────────────────────────────────────────────
    EPhase Phase = EPhase::Idle;
    EDialog DialogKind = EDialog::Dirty;
    double PhaseStart = 0.0;
    double SwitchStart = 0.0;
    FString TargetMap;
    FString FromMap;
    FOntoTwinLevelTransitionConfig ActiveConfig;
    FString ActiveMode;
    float ActiveDuration = 0.5f;
    TSharedPtr<IOntoTwinLevelTransition> ActiveTransition;
    bool bScreenMessagesWereEnabled = true;
    bool bWaitingLogged = false;

    // OPT-16: the list comes from POST /api/v2/scene-presentation/levels.
    TArray<FOntoTwinLevelOption> PlatformLevels;
    bool bListLoaded = false;
    bool bListQueryPending = true;   // new map: fetch once the scene manager is up
    FString PlatformCurrentName;
    // D42 default level: one try per program start, only shortly after the first map.
    bool bAutoDefaultDone = false;
    bool bAutoDefaultSwitch = false;
    double FirstMapTime = 0.0;
    int32 StatusGeneration = 0;
    int32 QueryGeneration = 0;
    TArray<TFunction<void()>> QueryWaiters;
    bool bQueryInFlight = false;

    UPROPERTY(Transient)
    TObjectPtr<UTexture2D> CoverTexture;

    TSharedPtr<FSlateBrush> CoverBrush;
    TSharedPtr<FSlateDynamicImageBrush> SnapshotBrush;  // raw pixels: never touched by GC
    TSharedPtr<SWidget> Overlay;
    TSharedPtr<SWidget> Dialog;
    FDelegateHandle CaptureHandle;
    FDelegateHandle PreLoadHandle;
    FDelegateHandle PostLoadHandle;
    FTSTicker::FDelegateHandle TickHandle;
    int32 SwitchCount = 0;
};
