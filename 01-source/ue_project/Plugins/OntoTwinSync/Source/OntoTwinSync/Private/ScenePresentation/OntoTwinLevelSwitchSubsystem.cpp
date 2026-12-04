// 4.7 NEW-14 level switch (PRD 1.4 / 1.5). Techniques validated in the NEW-14
// probe (2026-11-26): raw-pixel snapshot via the async screenshot callback,
// MoviePlayer for the load itself, a top-most viewport overlay that survives
// LoadMap, and FPackageName::DoesPackageExist before OpenLevel.
#include "ScenePresentation/OntoTwinLevelSwitchSubsystem.h"

#include "SceneInteraction/TwinInteractionManagerComponent.h"
#include "TwinSceneManager.h"
#include "UI/OntoTwinGlassRenderer.h"
#include "UI/OntoTwinGlassTheme.h"

#include "Brushes/SlateDynamicImageBrush.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Dom/JsonObject.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "HttpModule.h"
#include "Interfaces/IHttpResponse.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/PackageName.h"
#include "MoviePlayer.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Styling/CoreStyle.h"
#include "UnrealClient.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Images/SThrobber.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScaleBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

DEFINE_LOG_CATEGORY_STATIC(LogOntoTwinLevelSwitch, Log, All);
#define LEVEL_LOG(Verbosity, Format, ...) \
    UE_LOG(LogOntoTwinLevelSwitch, Verbosity, TEXT("[OT-LevelSwitch] " Format), ##__VA_ARGS__)

namespace
{
// Plugin UI tops out at 2000 (model loading card); the dialog sits below the transition.
constexpr int32 TransitionZOrder = 10000;
constexpr int32 DialogZOrder = 9500;
constexpr double MaxDeviceWaitSeconds = 5.0;
constexpr double StatusQueryTimeoutSeconds = 1.5;
constexpr double SnapshotTimeoutSeconds = 1.0;
constexpr double LoadingTimeoutSeconds = 120.0;
constexpr double HoldBeforeOpenSeconds = 0.05;
// D42: only enter the default level if the list arrives this soon after the
// first map, so a slow backend never blacks out a user who already started.
constexpr double AutoDefaultWindowSeconds = 15.0;

#if !UE_BUILD_SHIPPING
// ot.LevelSwitch.DebugShots 1: screenshots with UI while covered (developer evidence only).
TAutoConsoleVariable<int32> CVarLevelSwitchDebugShots(
    TEXT("ot.LevelSwitch.DebugShots"), 0, TEXT("Save UI screenshots at each level-switch stage"));

// ot.LevelSwitch.ForceMode cover|dissolve|fade: developer override of the web setting.
TAutoConsoleVariable<FString> CVarLevelSwitchForceMode(
    TEXT("ot.LevelSwitch.ForceMode"), TEXT(""), TEXT("Developer override of the entry transition (empty = web setting)"));

// ot.LevelSwitch.AutoDefault 1: also enter the default level in editor runs (D42 testing).
TAutoConsoleVariable<int32> CVarLevelSwitchAutoDefault(
    TEXT("ot.LevelSwitch.AutoDefault"), 0, TEXT("Enter the web page's default level in editor runs too (packaged builds always do)"));

void DebugShot(int32 SwitchIndex, const TCHAR* Stage)
{
    if (CVarLevelSwitchDebugShots.GetValueOnGameThread() == 0) return;
    FScreenshotRequest::RequestScreenshot(FPaths::ProjectSavedDir() / TEXT("Screenshots/NEW14") /
        FString::Printf(TEXT("switch%02d_%s.png"), SwitchIndex, Stage), true, false);
}
#else
void DebugShot(int32, const TCHAR*) {}
#endif

TMap<FName, TSharedRef<IOntoTwinLevelTransition>>& Registry()
{
    static TMap<FName, TSharedRef<IOntoTwinLevelTransition>> Transitions;
    return Transitions;
}

bool CVarLevelSwitchDebugShotsActive()
{
#if !UE_BUILD_SHIPPING
    return CVarLevelSwitchDebugShots.GetValueOnGameThread() != 0;
#else
    return false;
#endif
}

const FSlateBrush* WhiteBrush()
{
    return FCoreStyle::Get().GetBrush(TEXT("WhiteBrush"));
}

TSharedRef<SWidget> ProgressPill(const FOntoTwinLevelTransitionView& View, bool bLoadingScreen)
{
    static const FSlateRoundedBoxBrush PillBrush(FLinearColor(0.02f, 0.02f, 0.02f, 0.62f), 14.0f);
    const TAttribute<FText> Text = bLoadingScreen
        ? TAttribute<FText>(FText::FromString(FString::Printf(TEXT("正在进入「%s」…"), *View.TargetName)))
        : View.Progress;
    return SNew(SBorder)
        .BorderImage(&PillBrush)
        .Padding(FMargin(14.0f, 8.0f))
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
            [
                SNew(SCircularThrobber).Radius(9.0f)
            ]
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(10.0f, 0.0f, 0.0f, 0.0f)
            [
                SNew(STextBlock).Text(Text)
                    .Font(FOntoTwinGlassTheme::Font(12.0f))
                    .ColorAndOpacity(FOntoTwinGlassTheme::PrimaryText())
            ]
        ];
}

class FFadeTransition final : public IOntoTwinLevelTransition
{
public:
    virtual TSharedRef<SWidget> BuildContent(const FOntoTwinLevelTransitionView&, bool) const override
    {
        return SNew(SImage).Image(WhiteBrush()).ColorAndOpacity(FLinearColor::Black);
    }
};

class FCoverTransition final : public IOntoTwinLevelTransition
{
public:
    virtual bool WaitsForDevices() const override { return true; }
    virtual TSharedRef<SWidget> BuildContent(const FOntoTwinLevelTransitionView& View, bool bLoadingScreen) const override
    {
        // No preview configured: the platform default backdrop (deep charcoal).
        TSharedRef<SOverlay> Root = SNew(SOverlay)
            + SOverlay::Slot()[SNew(SImage).Image(WhiteBrush()).ColorAndOpacity(FLinearColor(0.035f, 0.037f, 0.04f, 1.0f))];
        if (View.Image)
        {
            Root->AddSlot()[SNew(SScaleBox).Stretch(EStretch::ScaleToFill)[SNew(SImage).Image(View.Image)]];
        }
        Root->AddSlot().HAlign(HAlign_Left).VAlign(VAlign_Bottom).Padding(64.0f, 0.0f, 64.0f, 72.0f)
        [
            SNew(STextBlock).Text(FText::FromString(View.TargetName))
                .Font(FOntoTwinGlassTheme::Font(36.0f, true))
                .ColorAndOpacity(FLinearColor::White)
                .ShadowOffset(FVector2D(1.5f, 1.5f))
                .ShadowColorAndOpacity(FLinearColor(0.0f, 0.0f, 0.0f, 0.6f))
        ];
        if (View.bShowProgress)
        {
            Root->AddSlot().HAlign(HAlign_Right).VAlign(VAlign_Bottom).Padding(0.0f, 0.0f, 48.0f, 72.0f)
            [
                ProgressPill(View, bLoadingScreen)
            ];
        }
        return Root;
    }
};

class FDissolveTransition final : public IOntoTwinLevelTransition
{
public:
    virtual bool NeedsSnapshot() const override { return true; }
    virtual bool WaitsForDevices() const override { return true; }
    virtual TSharedRef<SWidget> BuildContent(const FOntoTwinLevelTransitionView& View, bool bLoadingScreen) const override
    {
        TSharedRef<SOverlay> Root = SNew(SOverlay)
            + SOverlay::Slot()[SNew(SImage).Image(WhiteBrush()).ColorAndOpacity(FLinearColor::Black)];
        if (View.Image)
        {
            Root->AddSlot()[SNew(SScaleBox).Stretch(EStretch::ScaleToFill)[SNew(SImage).Image(View.Image)]];
        }
        if (View.bShowProgress)
        {
            Root->AddSlot().HAlign(HAlign_Right).VAlign(VAlign_Bottom).Padding(0.0f, 0.0f, 32.0f, 32.0f)
            [
                ProgressPill(View, bLoadingScreen)
            ];
        }
        return Root;
    }
};

FOntoTwinLevelTransitionConfig ParseTransition(const TSharedPtr<FJsonObject>& Object)
{
    FOntoTwinLevelTransitionConfig Config;
    if (!Object.IsValid()) return Config;
    FString Mode;
    if (Object->TryGetStringField(TEXT("mode"), Mode) && !Mode.IsEmpty()) Config.Mode = Mode;
    double Duration = 0.0;
    if (Object->TryGetNumberField(TEXT("duration_s"), Duration) && FMath::IsFinite(Duration))
        Config.DurationSeconds = FMath::Clamp(static_cast<float>(Duration), 0.2f, 3.0f);
    bool bShow = true;
    if (Object->TryGetBoolField(TEXT("show_progress"), bShow)) Config.bShowProgress = bShow;
    return Config;
}

FString StateLabel(EOntoTwinLevelBindingState State)
{
    switch (State)
    {
    case EOntoTwinLevelBindingState::Bound: return TEXT("bound");
    case EOntoTwinLevelBindingState::Unbound: return TEXT("unbound");
    case EOntoTwinLevelBindingState::Querying: return TEXT("querying");
    default: return TEXT("unknown");
    }
}
}

// ── registry & lifetime ─────────────────────────────────────────────

void UOntoTwinLevelSwitchSubsystem::RegisterTransition(FName Mode, TSharedRef<IOntoTwinLevelTransition> Transition)
{
    Registry().Add(Mode, Transition);
}

UOntoTwinLevelSwitchSubsystem* UOntoTwinLevelSwitchSubsystem::Get(const UObject* WorldContext)
{
    const UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
    const UGameInstance* GameInstance = World ? World->GetGameInstance() : nullptr;
    return GameInstance ? GameInstance->GetSubsystem<UOntoTwinLevelSwitchSubsystem>() : nullptr;
}

bool UOntoTwinLevelSwitchSubsystem::IsCovering(const UObject* WorldContext)
{
    const UOntoTwinLevelSwitchSubsystem* Self = Get(WorldContext);
    return Self && Self->Overlay.IsValid();
}

void UOntoTwinLevelSwitchSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
    Super::Initialize(Collection);
    if (!Registry().Contains(TEXT("fade"))) RegisterTransition(TEXT("fade"), MakeShared<FFadeTransition>());
    if (!Registry().Contains(TEXT("cover"))) RegisterTransition(TEXT("cover"), MakeShared<FCoverTransition>());
    if (!Registry().Contains(TEXT("dissolve"))) RegisterTransition(TEXT("dissolve"), MakeShared<FDissolveTransition>());
    TickHandle = FTSTicker::GetCoreTicker().AddTicker(
        FTickerDelegate::CreateUObject(this, &UOntoTwinLevelSwitchSubsystem::Tick));
    PreLoadHandle = FCoreUObjectDelegates::PreLoadMap.AddUObject(this, &UOntoTwinLevelSwitchSubsystem::OnPreLoadMap);
    PostLoadHandle = FCoreUObjectDelegates::PostLoadMapWithWorld.AddUObject(this, &UOntoTwinLevelSwitchSubsystem::OnPostLoadMap);
}

void UOntoTwinLevelSwitchSubsystem::Deinitialize()
{
    FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
    FCoreUObjectDelegates::PreLoadMap.Remove(PreLoadHandle);
    FCoreUObjectDelegates::PostLoadMapWithWorld.Remove(PostLoadHandle);
    UGameViewportClient::OnScreenshotCaptured().Remove(CaptureHandle);
    CloseDialog();
    DetachOverlay();
    Super::Deinitialize();
}

// ── queries for the Tab panel ───────────────────────────────────────

bool UOntoTwinLevelSwitchSubsystem::HasLevels() const
{
    const FString Current = UOntoTwinLevelSwitchSettings::MapPackageOf(CurrentWorld());
    return PlatformLevels.ContainsByPredicate(
        [&Current](const FOntoTwinLevelOption& Option) { return Option.Level.MapPackage != Current; });
}

UWorld* UOntoTwinLevelSwitchSubsystem::CurrentWorld() const
{
    return GetGameInstance() ? GetGameInstance()->GetWorld() : nullptr;
}

ATwinSceneManager* UOntoTwinLevelSwitchSubsystem::FindSceneManager() const
{
    UWorld* World = CurrentWorld();
    if (!World) return nullptr;
    for (TActorIterator<ATwinSceneManager> It(World); It; ++It) return *It;
    return nullptr;
}

TArray<FOntoTwinLevelOption> UOntoTwinLevelSwitchSubsystem::GetOptions() const
{
    const FString Current = UOntoTwinLevelSwitchSettings::MapPackageOf(CurrentWorld());
    TArray<FOntoTwinLevelOption> Result = PlatformLevels;
    for (FOntoTwinLevelOption& Option : Result) Option.bCurrent = Option.Level.MapPackage == Current;
    return Result;
}

FOntoTwinLevelOption UOntoTwinLevelSwitchSubsystem::OptionFor(const FString& MapPackage) const
{
    for (const FOntoTwinLevelOption& Option : GetOptions())
        if (Option.Level.MapPackage == MapPackage) return Option;
    FOntoTwinLevelOption Missing;
    Missing.Level.MapPackage = MapPackage;
    Missing.Level.SceneId = MapPackage;
    Missing.Level.DisplayName = FPackageName::GetShortName(MapPackage);
    return Missing;
}

FString UOntoTwinLevelSwitchSubsystem::CurrentLevelDisplayName() const
{
    const FString Current = UOntoTwinLevelSwitchSettings::MapPackageOf(CurrentWorld());
    for (const FOntoTwinLevelOption& Option : PlatformLevels)
        if (Option.Level.MapPackage == Current) return Option.Level.DisplayName;
    if (!PlatformCurrentName.IsEmpty()) return PlatformCurrentName;   // bound but not switchable
    return FPackageName::GetShortName(Current);
}

bool UOntoTwinLevelSwitchSubsystem::IsMapInProgram(const FString& MapPackage)
{
    return !MapPackage.IsEmpty() && FPackageName::IsValidLongPackageName(MapPackage)
        && FPackageName::DoesPackageExist(MapPackage);
}

// ── level list from the platform (OPT-16, PRD 1.2) ──────────────────

void UOntoTwinLevelSwitchSubsystem::RefreshStatuses()
{
    SendStatusQuery(nullptr);
}

void UOntoTwinLevelSwitchSubsystem::SendStatusQuery(TFunction<void()> OnDone)
{
    if (OnDone) QueryWaiters.Add(MoveTemp(OnDone));
    if (bQueryInFlight) return;
    ATwinSceneManager* Manager = FindSceneManager();
    if (!Manager || Manager->BackendBaseUrl.IsEmpty())
    {
        // Offline: keep whatever list we had (PRD 1.2).
        TArray<TFunction<void()>> Waiters = MoveTemp(QueryWaiters);
        for (TFunction<void()>& Waiter : Waiters) Waiter();
        return;
    }
    // The UE identity headers (program, scene id, real map path) say where UE
    // is now. The endpoint never records a UE observation, so the web keeps
    // showing this level as the one UE is on.
    TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request = FHttpModule::Get().CreateRequest();
    Request->SetURL(Manager->BackendBaseUrl + TEXT("/api/v2/scene-presentation/levels"));
    Request->SetVerb(TEXT("POST"));
    Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
    Manager->AddUEProjectHeaders(Request);
    Request->SetContentAsString(TEXT("{}"));
    Request->SetTimeout(StatusQueryTimeoutSeconds + 1.5f);
    const int32 Generation = ++QueryGeneration;
    const TWeakObjectPtr<UOntoTwinLevelSwitchSubsystem> WeakThis(this);
    Request->OnProcessRequestComplete().BindLambda(
        [WeakThis, Generation](FHttpRequestPtr Req, FHttpResponsePtr Resp, bool bOk)
        {
            if (UOntoTwinLevelSwitchSubsystem* Self = WeakThis.Get()) Self->OnStatusResponse(Req, Resp, bOk, Generation);
        });
    bQueryInFlight = true;
    Request->ProcessRequest();
}

void UOntoTwinLevelSwitchSubsystem::OnStatusResponse(
    FHttpRequestPtr, FHttpResponsePtr Response, bool bSucceeded, int32 Generation)
{
    if (Generation != QueryGeneration) return;
    bQueryInFlight = false;
    bool bParsed = false;
    if (bSucceeded && Response.IsValid() && Response->GetResponseCode() == 200)
    {
        TSharedPtr<FJsonObject> Root;
        const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Response->GetContentAsString());
        const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
        if (FJsonSerializer::Deserialize(Reader, Root) && Root.IsValid() && Root->TryGetArrayField(TEXT("levels"), Items))
        {
            TArray<FOntoTwinLevelOption> Levels;
            for (const TSharedPtr<FJsonValue>& Value : *Items)
            {
                const TSharedPtr<FJsonObject> Item = Value.IsValid() ? Value->AsObject() : nullptr;
                FOntoTwinLevelOption Option;
                if (!Item.IsValid() || !Item->TryGetStringField(TEXT("scene_id"), Option.Level.SceneId)) continue;
                // D44: the platform's real map path; a custom scene id the platform
                // has no path for yet falls back to the project settings.
                Item->TryGetStringField(TEXT("map_path"), Option.Level.MapPackage);
                FOntoTwinResolvedLevel Configured;
                if (Option.Level.MapPackage.IsEmpty()
                    && UOntoTwinLevelSwitchSettings::FindBySceneId(Option.Level.SceneId, Configured))
                {
                    Option.Level.MapPackage = Configured.MapPackage;
                }
                if (Option.Level.MapPackage.IsEmpty())
                {
                    LEVEL_LOG(Warning, "level scene=%s has no known map path yet; left out of the dropdown",
                        *Option.Level.SceneId);
                    continue;
                }
                if (Levels.ContainsByPredicate([&Option](const FOntoTwinLevelOption& Other)
                    { return Other.Level.MapPackage == Option.Level.MapPackage; }))
                {
                    continue;
                }
                if (UOntoTwinLevelSwitchSettings::FindByMapPackage(Option.Level.MapPackage, Configured))
                    Option.Level.PreviewImage = Configured.PreviewImage;
                Item->TryGetStringField(TEXT("display_name"), Option.Level.DisplayName);
                if (Option.Level.DisplayName.IsEmpty())
                    Option.Level.DisplayName = FPackageName::GetShortName(Option.Level.MapPackage);
                Item->TryGetStringField(TEXT("project_name"), Option.ProjectName);
                Item->TryGetBoolField(TEXT("is_default"), Option.bDefault);
                Option.State = EOntoTwinLevelBindingState::Bound;
                const TSharedPtr<FJsonObject>* Transition = nullptr;
                TSharedPtr<FJsonObject> TransitionObject;
                if (Item->TryGetObjectField(TEXT("transition"), Transition) && Transition) TransitionObject = *Transition;
                Option.Transition = ParseTransition(TransitionObject);
                Levels.Add(MoveTemp(Option));
            }
            PlatformLevels = MoveTemp(Levels);
            PlatformCurrentName.Reset();
            Root->TryGetStringField(TEXT("current_display_name"), PlatformCurrentName);
            bListLoaded = true;
            bParsed = true;
            LEVEL_LOG(Log, "level list: %d level(s), current=%s", PlatformLevels.Num(), *CurrentLevelDisplayName());
        }
    }
    if (!bParsed)
    {
        // Keep the last list: a dropdown that was there stays usable (PRD 1.2).
        LEVEL_LOG(Warning, "level list lookup failed code=%d (keeping the last list, %d level(s))",
            Response.IsValid() ? Response->GetResponseCode() : 0, PlatformLevels.Num());
    }
    ++StatusGeneration;
    TArray<TFunction<void()>> Waiters = MoveTemp(QueryWaiters);
    for (TFunction<void()>& Waiter : Waiters) Waiter();
    if (bParsed) MaybeEnterDefaultLevel();
}

bool UOntoTwinLevelSwitchSubsystem::AutoDefaultAllowed()
{
#if WITH_EDITOR
    // Editor runs (PIE and standalone started from the editor) stay on the map
    // the artist opened, unless a developer asks for it (D42).
    return CVarLevelSwitchAutoDefault.GetValueOnGameThread() != 0;
#else
    return true;
#endif
}

void UOntoTwinLevelSwitchSubsystem::MaybeEnterDefaultLevel()
{
    if (bAutoDefaultDone) return;
    bAutoDefaultDone = true;  // one try per program start, whatever happens below
    if (!AutoDefaultAllowed())
    {
        LEVEL_LOG(Verbose, "default level: editor run, not switching");
        return;
    }
    if (SwitchCount > 0 || Phase != EPhase::Idle) return;  // the user already switched
    if (Now() - FirstMapTime > AutoDefaultWindowSeconds)
    {
        LEVEL_LOG(Log, "default level: list came %.1f s after start; staying (window %.0f s)",
            Now() - FirstMapTime, AutoDefaultWindowSeconds);
        return;
    }
    if (ATwinSceneManager* Manager = FindSceneManager())
    {
        const UTwinInteractionManagerComponent* Interaction = Manager->InteractionManager;
        if (Manager->IsRuntimeEditModeActive() || (Interaction && Interaction->IsRoamingActive()))
        {
            LEVEL_LOG(Log, "default level: user is in F10 / roaming; staying");
            return;
        }
    }
    const FOntoTwinLevelOption* Default = PlatformLevels.FindByPredicate(
        [](const FOntoTwinLevelOption& Option) { return Option.bDefault; });
    const FString Current = UOntoTwinLevelSwitchSettings::MapPackageOf(CurrentWorld());
    if (!Default || Default->Level.MapPackage == Current) return;
    if (!IsMapInProgram(Default->Level.MapPackage))
    {
        // No dialog at start-up: just stay on the start map (PRD 1.2).
        LEVEL_LOG(Warning, "default level %s is not in this program; staying on %s",
            *Default->Level.MapPackage, *Current);
        return;
    }
    LEVEL_LOG(Log, "default level: entering %s from %s", *Default->Level.MapPackage, *Current);
    FromMap = Current;
    TargetMap = Default->Level.MapPackage;
    SwitchStart = Now();
    bAutoDefaultSwitch = true;
    StartTransition();
}

// ── switch flow (PRD 1.4) ───────────────────────────────────────────

void UOntoTwinLevelSwitchSubsystem::SetPhase(EPhase InPhase)
{
    if (InPhase == EPhase::Holding) bWaitingLogged = false;
    Phase = InPhase;
    PhaseStart = Now();
}

void UOntoTwinLevelSwitchSubsystem::RequestSwitch(const FString& MapPackage)
{
    if (Phase != EPhase::Idle && Phase != EPhase::Dialog) return;
    CloseDialog();
    FromMap = UOntoTwinLevelSwitchSettings::MapPackageOf(CurrentWorld());
    if (MapPackage.IsEmpty() || MapPackage == FromMap) return;  // same level: nothing to do
    TargetMap = MapPackage;
    // OpenLevel on a missing map unloads the current level or falls back to the
    // default map; never call it unless the package is really in the program.
    if (!IsMapInProgram(TargetMap))
    {
        LEVEL_LOG(Warning, "blocked map=%s reason=not_in_program (no transition, no OpenLevel)", *TargetMap);
        ShowDialog(EDialog::MissingMap);
        return;
    }
    if (ATwinSceneManager* Manager = FindSceneManager())
    {
        if (Manager->IsRuntimeEditSaving() || Manager->IsPlacementSending())
        {
            ShowDialog(EDialog::Saving);
            return;
        }
        if (Manager->IsRuntimeEditDirty() || Manager->IsRuntimeBusinessDirty())
        {
            ShowDialog(EDialog::Dirty);
            return;
        }
    }
    // Choosing a level in the dropdown is the confirmation (OPT-13, product 2026-11-30).
    BeginSwitch();
}

void UOntoTwinLevelSwitchSubsystem::HandleDialogPrimary()
{
    const EDialog Kind = DialogKind;
    CloseDialog();
    if (Kind == EDialog::Dirty)
    {
        ATwinSceneManager* Manager = FindSceneManager();
        if (!Manager)
        {
            BeginSwitch();
            return;
        }
        LEVEL_LOG(Log, "save before switch to=%s", *TargetMap);
        Manager->SaveAndExitRuntimeEdit();
        SetPhase(EPhase::WaitingSave);
    }
    else
    {
        SetPhase(EPhase::Idle);
    }
}

void UOntoTwinLevelSwitchSubsystem::HandleDialogSecondary()
{
    const EDialog Kind = DialogKind;
    CloseDialog();
    if (Kind == EDialog::Dirty)
    {
        if (ATwinSceneManager* Manager = FindSceneManager())
        {
            LEVEL_LOG(Log, "discard changes before switch to=%s", *TargetMap);
            Manager->DiscardAndExitRuntimeEdit();
        }
        BeginSwitch();
        return;
    }
    SetPhase(EPhase::Idle);
}

void UOntoTwinLevelSwitchSubsystem::BeginSwitch()
{
    // Fetch the target's entry transition fresh, so a web change applies to
    // the very next switch; a slow or failed lookup falls back to fade.
    SetPhase(EPhase::Preparing);
    SwitchStart = Now();
    const TWeakObjectPtr<UOntoTwinLevelSwitchSubsystem> WeakThis(this);
    SendStatusQuery([WeakThis]()
    {
        UOntoTwinLevelSwitchSubsystem* Self = WeakThis.Get();
        if (Self && Self->Phase == EPhase::Preparing) Self->StartTransition();
    });
}

TSharedPtr<IOntoTwinLevelTransition> UOntoTwinLevelSwitchSubsystem::ResolveTransition(FString& InOutMode) const
{
    if (const TSharedRef<IOntoTwinLevelTransition>* Found = Registry().Find(FName(*InOutMode)))
        return *Found;
    InOutMode = TEXT("fade");
    return Registry().FindChecked(TEXT("fade"));
}

void UOntoTwinLevelSwitchSubsystem::StartTransition()
{
    if (!IsMapInProgram(TargetMap))
    {
        ShowDialog(EDialog::MissingMap);
        return;
    }
    const FOntoTwinLevelOption Target = OptionFor(TargetMap);
    // Unbound target: always fade (D19). Unknown (lookup failed): default fade too.
    // Entering the default level at start-up always uses fade (D42).
    ActiveConfig = Target.State == EOntoTwinLevelBindingState::Bound && !bAutoDefaultSwitch
        ? Target.Transition : FOntoTwinLevelTransitionConfig();
    bAutoDefaultSwitch = false;
#if !UE_BUILD_SHIPPING
    const FString Forced = CVarLevelSwitchForceMode.GetValueOnGameThread();
    if (!Forced.IsEmpty())
    {
        ActiveConfig.Mode = Forced;
        ActiveConfig.DurationSeconds = 1.0f;
    }
#endif
    ActiveMode = ActiveConfig.Mode;
    ActiveTransition = ResolveTransition(ActiveMode);
    ActiveDuration = FOntoTwinGlassRenderer::ShouldReduceMotion() ? 0.0f : ActiveConfig.DurationSeconds;
    ++SwitchCount;

    if (ATwinSceneManager* Manager = FindSceneManager())
    {
        if (UTwinInteractionManagerComponent* Interaction = Manager->InteractionManager)
        {
            if (Interaction->IsRoamingActive()) Interaction->ExitRoaming();
            if (Interaction->IsHudInteractionOpen()) Interaction->ToggleHudInteraction();
        }
    }
    // Engine debug text draws above every widget in non-shipping builds.
    bScreenMessagesWereEnabled = GAreScreenMessagesEnabled;
    GAreScreenMessagesEnabled = false;

    CoverTexture = nullptr;
    CoverBrush.Reset();
    if (ActiveMode == TEXT("cover") && Target.Level.PreviewImage.IsValid())
    {
        CoverTexture = Cast<UTexture2D>(Target.Level.PreviewImage.TryLoad());
        if (CoverTexture)
        {
            CoverBrush = MakeShared<FSlateBrush>();
            CoverBrush->SetResourceObject(CoverTexture);
            CoverBrush->ImageSize = FVector2D(CoverTexture->GetSizeX(), CoverTexture->GetSizeY());
        }
    }
    LEVEL_LOG(Log, "start #%d from=%s to=%s target_state=%s mode=%s duration=%.2f progress=%d",
        SwitchCount, *FromMap, *TargetMap, *StateLabel(Target.State), *ActiveMode, ActiveDuration,
        ActiveConfig.bShowProgress ? 1 : 0);

    if (ActiveTransition->NeedsSnapshot())
    {
        // The next rendered frame, scene only (no UI), handed over in memory.
        CaptureHandle = UGameViewportClient::OnScreenshotCaptured().AddUObject(
            this, &UOntoTwinLevelSwitchSubsystem::OnSnapshotCaptured);
        FScreenshotRequest::RequestScreenshot(/*bInShowUI*/ false);
        SetPhase(EPhase::Capturing);
        return;
    }
    ShowOverlay(ActiveDuration > 0.0f ? 0.0f : 1.0f);
    SetPhase(EPhase::FadingIn);
}

void UOntoTwinLevelSwitchSubsystem::OnSnapshotCaptured(int32 Width, int32 Height, const TArray<FColor>& Colors)
{
    UGameViewportClient::OnScreenshotCaptured().Remove(CaptureHandle);
    if (Phase != EPhase::Capturing) return;
    if (Width > 0 && Height > 0 && Colors.Num() == Width * Height)
    {
        // Raw BGRA bytes owned by the Slate renderer: no UObject, so the full
        // garbage collection inside OpenLevel cannot pull it away.
        TArray<uint8> Bytes;
        Bytes.SetNumUninitialized(Colors.Num() * 4);
        FMemory::Memcpy(Bytes.GetData(), Colors.GetData(), Bytes.Num());
        for (int32 Index = 3; Index < Bytes.Num(); Index += 4) Bytes[Index] = 255;
        SnapshotBrush = FSlateDynamicImageBrush::CreateWithImageData(
            FName(*FString::Printf(TEXT("OntoTwinLevelSnapshot_%d"), SwitchCount)), FVector2D(Width, Height), Bytes);
    }
    LEVEL_LOG(Log, "snapshot %dx%d ok=%d", Width, Height, SnapshotBrush.IsValid() ? 1 : 0);
    ShowOverlay(1.0f);
    SetPhase(EPhase::Holding);
}

FText UOntoTwinLevelSwitchSubsystem::ProgressText() const
{
    // Before the load the scene manager is still the old level's: never show its counts.
    const bool bArrived = Phase == EPhase::Waiting || Phase == EPhase::FadingOut;
    if (!bArrived) return FText::FromString(TEXT("正在进入…"));
    int32 Completed = 0;
    int32 Total = 0;
    if (const ATwinSceneManager* Manager = FindSceneManager();
        Manager && Manager->GetInitialModelLoadingProgress(Completed, Total) && Total > 0)
    {
        return FText::FromString(FString::Printf(TEXT("正在加载设备 %d / %d"), Completed, Total));
    }
    return FText::FromString(TEXT("正在加载设备…"));
}

void UOntoTwinLevelSwitchSubsystem::ShowOverlay(float Opacity)
{
    DetachOverlay();
    FOntoTwinLevelTransitionView View;
    View.TargetName = OptionFor(TargetMap).Level.DisplayName;
    View.Image = ActiveMode == TEXT("cover") ? CoverBrush.Get() : (ActiveMode == TEXT("dissolve") ? SnapshotBrush.Get() : nullptr);
    View.bShowProgress = ActiveConfig.bShowProgress;
    const TWeakObjectPtr<UOntoTwinLevelSwitchSubsystem> WeakThis(this);
    View.Progress = TAttribute<FText>::CreateLambda([WeakThis]()
    {
        const UOntoTwinLevelSwitchSubsystem* Self = WeakThis.Get();
        return Self ? Self->ProgressText() : FText::GetEmpty();
    });
    // Visible (not hit-test invisible): the overlay swallows clicks meant for the scene.
    Overlay = SNew(SBox).Visibility(EVisibility::Visible)[ActiveTransition->BuildContent(View, false)];
    Overlay->SetRenderOpacity(Opacity);
    if (GEngine && GEngine->GameViewport)
        GEngine->GameViewport->AddViewportWidgetContent(Overlay.ToSharedRef(), TransitionZOrder);
}

void UOntoTwinLevelSwitchSubsystem::DetachOverlay()
{
    if (Overlay.IsValid() && GEngine && GEngine->GameViewport)
        GEngine->GameViewport->RemoveViewportWidgetContent(Overlay.ToSharedRef());
    Overlay.Reset();
}

void UOntoTwinLevelSwitchSubsystem::OpenTarget()
{
    if (IsMoviePlayerEnabled() && ActiveTransition.IsValid())
    {
        // MoviePlayer draws on its own thread while the game thread loads, so
        // the picture never freezes. Not active in PIE (PRD 1.5).
        FOntoTwinLevelTransitionView View;
        View.TargetName = OptionFor(TargetMap).Level.DisplayName;
        View.Image = ActiveMode == TEXT("cover") ? CoverBrush.Get() : (ActiveMode == TEXT("dissolve") ? SnapshotBrush.Get() : nullptr);
        View.bShowProgress = ActiveConfig.bShowProgress;
        FLoadingScreenAttributes Attributes;
        Attributes.bAutoCompleteWhenLoadingCompletes = true;
        Attributes.MinimumLoadingScreenDisplayTime = 0.0f;
        Attributes.WidgetLoadingScreen = ActiveTransition->BuildContent(View, true);
        GetMoviePlayer()->SetupLoadingScreen(Attributes);
    }
    LEVEL_LOG(Log, "open level %s movieplayer=%d", *TargetMap, IsMoviePlayerEnabled() ? 1 : 0);
    SetPhase(EPhase::Loading);
    UGameplayStatics::OpenLevel(CurrentWorld(), FName(*TargetMap));
}

void UOntoTwinLevelSwitchSubsystem::OnPreLoadMap(const FString& MapName)
{
    if (Phase == EPhase::Loading) LEVEL_LOG(Verbose, "preload %s", *MapName);
}

void UOntoTwinLevelSwitchSubsystem::OnPostLoadMap(UWorld* World)
{
    // Every map (the start map too) fetches the list once its scene manager is up.
    bListQueryPending = true;
    if (FirstMapTime <= 0.0) FirstMapTime = Now();
    if (Phase != EPhase::Loading) return;
    // The overlay stays on the viewport across LoadMap (probe); re-add if a
    // host project cleared viewport widgets.
    if (Overlay.IsValid() && !Overlay->GetParentWidget().IsValid() && GEngine && GEngine->GameViewport)
        GEngine->GameViewport->AddViewportWidgetContent(Overlay.ToSharedRef(), TransitionZOrder);
    const FString Loaded = UOntoTwinLevelSwitchSettings::MapPackageOf(World);
    LEVEL_LOG(Log, "loaded %s in %.2f s", *Loaded, Now() - PhaseStart);
    bWaitingLogged = false;
    SetPhase(EPhase::Waiting);
}

bool UOntoTwinLevelSwitchSubsystem::DevicesSettled() const
{
    if (!ActiveTransition.IsValid() || !ActiveTransition->WaitsForDevices()) return true;
    if (OptionFor(TargetMap).State == EOntoTwinLevelBindingState::Unbound) return true;  // nothing to wait for
    const ATwinSceneManager* Manager = FindSceneManager();
    return !Manager || Manager->IsInitialLoadingSettled();
}

void UOntoTwinLevelSwitchSubsystem::FinishSwitch(const TCHAR* Reason)
{
    DetachOverlay();
    SnapshotBrush.Reset();
    CoverBrush.Reset();
    CoverTexture = nullptr;
    GAreScreenMessagesEnabled = bScreenMessagesWereEnabled;
    if (ATwinSceneManager* Manager = FindSceneManager()) Manager->ResumeModelLoadingCard();
    LEVEL_LOG(Log, "done #%d map=%s total=%.2f s reason=%s", SwitchCount,
        *UOntoTwinLevelSwitchSettings::MapPackageOf(CurrentWorld()), Now() - SwitchStart, Reason);
    SetPhase(EPhase::Idle);
}

bool UOntoTwinLevelSwitchSubsystem::Tick(float)
{
    if (bListQueryPending && Phase == EPhase::Idle)
    {
        const UWorld* World = CurrentWorld();
        const ATwinSceneManager* Manager = World && World->HasBegunPlay() ? FindSceneManager() : nullptr;
        if (Manager && !Manager->BackendBaseUrl.IsEmpty())
        {
            if (FirstMapTime <= 0.0) FirstMapTime = Now();
            bListQueryPending = false;
            SendStatusQuery(nullptr);
        }
    }
    if (!bAutoDefaultDone && FirstMapTime > 0.0 && Now() - FirstMapTime > AutoDefaultWindowSeconds)
    {
        bAutoDefaultDone = true;
        LEVEL_LOG(Log, "default level: no level list within %.0f s; staying on the start map", AutoDefaultWindowSeconds);
    }
    const double Elapsed = Now() - PhaseStart;
    switch (Phase)
    {
    case EPhase::WaitingSave:
        if (ATwinSceneManager* Manager = FindSceneManager())
        {
            if (Manager->IsRuntimeEditSaving() || Manager->IsPlacementSending()) break;
            if (Manager->IsRuntimeEditDirty() || Manager->IsRuntimeBusinessDirty() || Manager->IsRuntimeEditModeActive())
            {
                LEVEL_LOG(Warning, "save did not finish; staying on %s", *FromMap);
                ShowDialog(EDialog::SaveFailed);
                break;
            }
        }
        BeginSwitch();
        break;
    case EPhase::Preparing:
        if (Elapsed > StatusQueryTimeoutSeconds)
        {
            LEVEL_LOG(Warning, "status lookup slow; using the last known transition");
            ++QueryGeneration;  // ignore the late answer
            bQueryInFlight = false;
            QueryWaiters.Reset();
            StartTransition();
        }
        break;
    case EPhase::Capturing:
        if (Elapsed > SnapshotTimeoutSeconds)
        {
            UGameViewportClient::OnScreenshotCaptured().Remove(CaptureHandle);
            LEVEL_LOG(Warning, "snapshot timed out; falling back to fade");
            ActiveMode = TEXT("fade");
            ActiveTransition = ResolveTransition(ActiveMode);
            ShowOverlay(ActiveDuration > 0.0f ? 0.0f : 1.0f);
            SetPhase(EPhase::FadingIn);
        }
        break;
    case EPhase::FadingIn:
    {
        const float Alpha = ActiveDuration > 0.0f ? FMath::Clamp(float(Elapsed / ActiveDuration), 0.0f, 1.0f) : 1.0f;
        if (Overlay) Overlay->SetRenderOpacity(Alpha);
        if (Alpha >= 1.0f) SetPhase(EPhase::Holding);
        break;
    }
    case EPhase::Holding:
        // One more frame so the fully opaque overlay is on screen before the load blocks.
        if (!bWaitingLogged)
        {
            bWaitingLogged = true;
            DebugShot(SwitchCount, TEXT("1_covered"));
        }
        if (Elapsed >= HoldBeforeOpenSeconds + (CVarLevelSwitchDebugShotsActive() ? 0.2 : 0.0)) OpenTarget();
        break;
    case EPhase::Loading:
        if (Elapsed > LoadingTimeoutSeconds)
        {
            LEVEL_LOG(Error, "level load did not finish in %.0f s", LoadingTimeoutSeconds);
            FinishSwitch(TEXT("load_timeout"));
        }
        break;
    case EPhase::Waiting:
    {
        if (!bWaitingLogged && Elapsed > 0.2)
        {
            bWaitingLogged = true;
            DebugShot(SwitchCount, TEXT("2_after_load"));
        }
        const bool bSettled = DevicesSettled();
        if (bSettled || Elapsed >= MaxDeviceWaitSeconds)
        {
            if (!bSettled) LEVEL_LOG(Log, "devices still loading after %.1f s; revealing the level", Elapsed);
            SetPhase(EPhase::FadingOut);
            bWaitingLogged = false;
        }
        break;
    }
    case EPhase::FadingOut:
    {
        const float Alpha = ActiveDuration > 0.0f ? 1.0f - FMath::Clamp(float(Elapsed / ActiveDuration), 0.0f, 1.0f) : 0.0f;
        if (!bWaitingLogged && Alpha <= 0.5f)
        {
            bWaitingLogged = true;
            DebugShot(SwitchCount, TEXT("3_half_revealed"));
        }
        if (Overlay) Overlay->SetRenderOpacity(Alpha);
        if (Alpha <= 0.0f) FinishSwitch(TEXT("ok"));
        break;
    }
    default:
        break;
    }
    return true;
}

// ── confirmation dialog ─────────────────────────────────────────────

void UOntoTwinLevelSwitchSubsystem::ShowDialog(EDialog Kind)
{
    CloseDialog();
    DialogKind = Kind;
    SetPhase(EPhase::Dialog);
    const FString Name = OptionFor(TargetMap).Level.DisplayName;
    FString Title = TEXT("切换关卡");
    FString Message;
    FString Primary;
    FString Secondary;
    FString Tertiary;
    switch (Kind)
    {
    case EDialog::Dirty:
        Message = FString::Printf(TEXT("当前关卡还有没保存的修改。切换到「%s」之前要怎么处理？"), *Name);
        Primary = TEXT("保存后切换");
        Secondary = TEXT("放弃修改并切换");
        Tertiary = TEXT("继续编辑");
        break;
    case EDialog::Saving:
        Message = TEXT("正在保存，请稍后切换。");
        Tertiary = TEXT("知道了");
        break;
    case EDialog::MissingMap:
        Title = TEXT("无法切换");
        Message = FString::Printf(TEXT("无法进入「%s」：程序里没有这张地图。"), *Name);
        Tertiary = TEXT("知道了");
        break;
    case EDialog::SaveFailed:
        Message = TEXT("保存没有完成，已留在当前关卡。请继续编辑，或稍后再试。");
        Tertiary = TEXT("知道了");
        break;
    }
    LEVEL_LOG(Log, "dialog kind=%d target=%s", static_cast<int32>(Kind), *TargetMap);

    static const FSlateRoundedBoxBrush CardBrush(FLinearColor(0.06f, 0.06f, 0.065f, 0.94f), 16.0f, FOntoTwinGlassTheme::Rim(), 1.0f);
    static const FSlateRoundedBoxBrush ScrimBrush(FLinearColor(0.0f, 0.0f, 0.0f, 0.35f), 0.0f);
    static const FButtonStyle PrimaryStyle = FButtonStyle(FCoreStyle::Get().GetWidgetStyle<FButtonStyle>(TEXT("Button")))
        .SetNormal(FSlateRoundedBoxBrush(FLinearColor(0.92f, 0.92f, 0.92f, 1.0f), 8.0f))
        .SetHovered(FSlateRoundedBoxBrush(FLinearColor(1.0f, 1.0f, 1.0f, 1.0f), 8.0f))
        .SetPressed(FSlateRoundedBoxBrush(FLinearColor(0.80f, 0.80f, 0.80f, 1.0f), 8.0f));
    static const FButtonStyle PlainStyle = FButtonStyle(FCoreStyle::Get().GetWidgetStyle<FButtonStyle>(TEXT("Button")))
        .SetNormal(FSlateRoundedBoxBrush(FLinearColor(0.12f, 0.12f, 0.12f, 0.9f), 8.0f, FOntoTwinGlassTheme::Rim(), 1.0f))
        .SetHovered(FSlateRoundedBoxBrush(FLinearColor(0.20f, 0.20f, 0.20f, 0.95f), 8.0f, FOntoTwinGlassTheme::Rim(), 1.0f))
        .SetPressed(FSlateRoundedBoxBrush(FLinearColor(0.26f, 0.26f, 0.26f, 1.0f), 8.0f, FOntoTwinGlassTheme::Rim(), 1.0f));

    const TWeakObjectPtr<UOntoTwinLevelSwitchSubsystem> WeakThis(this);
    auto MakeButton = [WeakThis](const FString& Label, bool bPrimary, int32 Which) -> TSharedRef<SWidget>
    {
        return SNew(SBox).MinDesiredWidth(96.0f).HeightOverride(36.0f)
        [
            SNew(SButton)
                .ButtonStyle(bPrimary ? &PrimaryStyle : &PlainStyle)
                .HAlign(HAlign_Center).VAlign(VAlign_Center)
                .OnClicked_Lambda([WeakThis, Which]()
                {
                    if (UOntoTwinLevelSwitchSubsystem* Self = WeakThis.Get())
                    {
                        if (Which == 0) Self->HandleDialogPrimary();
                        else if (Which == 1) Self->HandleDialogSecondary();
                        else { Self->CloseDialog(); Self->SetPhase(EPhase::Idle); }
                    }
                    return FReply::Handled();
                })
            [
                SNew(STextBlock).Text(FText::FromString(Label))
                    .Font(FOntoTwinGlassTheme::Font(11.0f, bPrimary))
                    .ColorAndOpacity(bPrimary ? FLinearColor(0.05f, 0.05f, 0.05f, 1.0f) : FOntoTwinGlassTheme::PrimaryText())
            ]
        ];
    };

    TSharedRef<SHorizontalBox> Buttons = SNew(SHorizontalBox);
    if (!Tertiary.IsEmpty()) Buttons->AddSlot().AutoWidth().Padding(8.0f, 0.0f, 0.0f, 0.0f)[MakeButton(Tertiary, Primary.IsEmpty(), 2)];
    if (!Secondary.IsEmpty()) Buttons->AddSlot().AutoWidth().Padding(8.0f, 0.0f, 0.0f, 0.0f)[MakeButton(Secondary, false, 1)];
    if (!Primary.IsEmpty()) Buttons->AddSlot().AutoWidth().Padding(8.0f, 0.0f, 0.0f, 0.0f)[MakeButton(Primary, true, 0)];

    Dialog = SNew(SBorder)
        .BorderImage(&ScrimBrush)
        .HAlign(HAlign_Center).VAlign(VAlign_Center)
        .Visibility(EVisibility::Visible)
        [
            SNew(SBox).WidthOverride(440.0f)
            [
                SNew(SBorder).BorderImage(&CardBrush).Padding(FMargin(24.0f, 20.0f))
                [
                    SNew(SVerticalBox)
                    + SVerticalBox::Slot().AutoHeight()
                    [
                        SNew(STextBlock).Text(FText::FromString(Title))
                            .Font(FOntoTwinGlassTheme::Font(14.0f, true))
                            .ColorAndOpacity(FOntoTwinGlassTheme::PrimaryText())
                    ]
                    + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 10.0f, 0.0f, 20.0f)
                    [
                        SNew(STextBlock).Text(FText::FromString(Message)).AutoWrapText(true)
                            .Font(FOntoTwinGlassTheme::Font(11.0f))
                            .ColorAndOpacity(FOntoTwinGlassTheme::SecondaryText())
                    ]
                    + SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Right)[Buttons]
                ]
            ]
        ];
    if (GEngine && GEngine->GameViewport)
        GEngine->GameViewport->AddViewportWidgetContent(Dialog.ToSharedRef(), DialogZOrder);
    if (APlayerController* PC = CurrentWorld() ? CurrentWorld()->GetFirstPlayerController() : nullptr)
        PC->SetShowMouseCursor(true);
}

void UOntoTwinLevelSwitchSubsystem::DismissDialog()
{
    if (Phase != EPhase::Dialog) return;
    CloseDialog();
    SetPhase(EPhase::Idle);
}

void UOntoTwinLevelSwitchSubsystem::CloseDialog()
{
    if (Dialog.IsValid() && GEngine && GEngine->GameViewport)
        GEngine->GameViewport->RemoveViewportWidgetContent(Dialog.ToSharedRef());
    Dialog.Reset();
}

// ── self-test console commands (non-shipping) ───────────────────────

#if !UE_BUILD_SHIPPING
namespace
{
UOntoTwinLevelSwitchSubsystem* SubsystemFor(UWorld* World)
{
    return UOntoTwinLevelSwitchSubsystem::Get(World);
}

FString ResolveMapArgument(const UOntoTwinLevelSwitchSubsystem* Self, const FString& Argument)
{
    if (Self)
    {
        for (const FOntoTwinLevelOption& Option : Self->GetOptions())
            if (Option.Level.MapPackage == Argument || Option.Level.DisplayName == Argument
                || Option.Level.SceneId == Argument || FPackageName::GetShortName(Option.Level.MapPackage) == Argument)
                return Option.Level.MapPackage;
    }
    for (const FOntoTwinResolvedLevel& Level : UOntoTwinLevelSwitchSettings::ResolvedLevels())
        if (Level.MapPackage == Argument || Level.DisplayName == Argument
            || FPackageName::GetShortName(Level.MapPackage) == Argument) return Level.MapPackage;
    return Argument;
}

// ot.LevelSwitch.Go <map|name>: switch as if chosen in the Tab panel.
FAutoConsoleCommandWithWorldAndArgs GLevelSwitchGo(
    TEXT("ot.LevelSwitch.Go"), TEXT("Switch level like the Tab panel: ot.LevelSwitch.Go <map|name>"),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        if (UOntoTwinLevelSwitchSubsystem* Self = SubsystemFor(World); Self && Args.Num() > 0)
            Self->RequestSwitch(ResolveMapArgument(Self, Args[0]));
    }));

// ot.LevelSwitch.Tour <rounds> [quit]: A->B->C round trips with screenshots after each arrival.
FAutoConsoleCommandWithWorldAndArgs GLevelSwitchTour(
    TEXT("ot.LevelSwitch.Tour"), TEXT("Round trips through every level in the platform list: ot.LevelSwitch.Tour <switches> [quit]"),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        const int32 Switches = Args.Num() > 0 ? FMath::Max(1, FCString::Atoi(*Args[0])) : 9;
        const bool bQuit = Args.Contains(TEXT("quit"));
        const TWeakObjectPtr<UGameInstance> WeakGameInstance(World ? World->GetGameInstance() : nullptr);
        TSharedRef<int32> Done = MakeShared<int32>(0);
        TSharedRef<double> NextAt = MakeShared<double>(FPlatformTime::Seconds() + 6.0);
        FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
            [WeakGameInstance, Switches, bQuit, Done, NextAt](float)
            {
                UGameInstance* GameInstance = WeakGameInstance.Get();
                UOntoTwinLevelSwitchSubsystem* Self = GameInstance ? GameInstance->GetSubsystem<UOntoTwinLevelSwitchSubsystem>() : nullptr;
                if (!Self) return false;
                if (Self->IsBusy() || FPlatformTime::Seconds() < *NextAt) return true;
                TArray<FOntoTwinLevelOption> Options = Self->GetOptions();
                Options.RemoveAll([](const FOntoTwinLevelOption& Option)
                {
                    return !UOntoTwinLevelSwitchSubsystem::IsMapInProgram(Option.Level.MapPackage);
                });
                if (*Done >= Switches || Options.Num() < 2)
                {
                    UE_LOG(LogOntoTwinLevelSwitch, Log, TEXT("[OT-LevelSwitch] tour finished switches=%d"), *Done);
                    if (bQuit) GEngine->Exec(GameInstance->GetWorld(), TEXT("quit"));
                    return false;
                }
                int32 Current = Options.IndexOfByPredicate([](const FOntoTwinLevelOption& Option) { return Option.bCurrent; });
                const FString Next = Options[(Current + 1) % Options.Num()].Level.MapPackage;
                ++(*Done);
                *NextAt = FPlatformTime::Seconds() + 3.0;
                Self->RequestSwitch(Next);
                return true;
            }));
    }));
}
#endif
