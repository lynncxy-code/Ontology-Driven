#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Components/Button.h"
#include "Components/ComboBoxString.h"
#include "Types/SlateEnums.h"
#include "OntoTwinRuntimeDockWidget.generated.h"

class UButton;
class UBorder;
class UCanvasPanel;
class UCanvasPanelSlot;
class UComboBoxString;
class UHorizontalBox;
class UOverlay;
class UOntoTwinRuntimeDockWidget;
class UScrollBox;
class USizeBox;
class UTextBlock;
class UVerticalBox;
class UWidgetSwitcher;
class UWrapBox;
class UTwinInteractionManagerComponent;

enum class EOntoTwinRuntimeDockIcon : uint8
{
    Home,
    DrawerUp,
    DrawerDown,
    ViewGlobal,
    ViewShoulder,
    ViewFirstPerson,
    Crosshair,
    Skin,
    ReturnRoute,
    RestartRoute,
    ReloadCharacter,
    Exit
};

/** A single-stroke icon renderer shared by the runtime Dock controls. */
UCLASS()
class ONTOTWINSYNC_API UOntoTwinRuntimeDockIconWidget : public UUserWidget
{
    GENERATED_BODY()

public:
    void SetIcon(EOntoTwinRuntimeDockIcon InIcon);

protected:
    virtual int32 NativePaint(
        const FPaintArgs& Args,
        const FGeometry& AllottedGeometry,
        const FSlateRect& MyCullingRect,
        FSlateWindowElementList& OutDrawElements,
        int32 LayerId,
        const FWidgetStyle& InWidgetStyle,
        bool bParentEnabled) const override;

private:
    EOntoTwinRuntimeDockIcon Icon = EOntoTwinRuntimeDockIcon::Home;
};

enum class EOntoTwinRuntimeDockAction : uint8
{
    ToggleDock,
    Home,
    ToggleRuntimeEditor,
    EnterRoaming,
    TabSpace,
    TabBusiness,
    TabRoaming,
    TabEnvironment,
    SelectLightingPreset,
    RestoreWebLighting,
    SelectWeatherType,
    SelectWeatherIntensity,
    RestoreWebWeather,
    SelectZone,
    EnterZone,
    OpenLevelMenu,
    SelectLevel,
    OpenBusiness,
    ScopeAll,
    ScopeCurrent,
    CameraGlobal,
    CameraShoulder,
    CameraFirstPerson,
    ToggleCrosshair,
    CycleSkin,
    ResumeRoute,
    RestartRoute,
    ReloadCharacter,
    RequestExit,
    ConfirmExit,
    CancelExit
};

/** Button with a small runtime payload, used by dynamically built tree/list rows. */
UCLASS()
class ONTOTWINSYNC_API UOntoTwinRuntimeDockButton : public UButton
{
    GENERATED_BODY()

public:
    void Configure(
        UOntoTwinRuntimeDockWidget* InOwner,
        EOntoTwinRuntimeDockAction InAction,
        const FString& InPayload = FString(),
        int32 InDepth = INDEX_NONE);
    void SetAccessibleLabel(const FText& InLabel);

private:
    friend class UOntoTwinRuntimeDockWidget;

    UPROPERTY()
    UOntoTwinRuntimeDockWidget* DockOwner = nullptr;

    EOntoTwinRuntimeDockAction DockAction = EOntoTwinRuntimeDockAction::ToggleDock;
    FString Payload;
    int32 Depth = INDEX_NONE;

    UFUNCTION()
    void HandleClicked();
};

/** A Dock-anchored upward selector with a stable ID per displayed option. */
UCLASS()
class ONTOTWINSYNC_API UOntoTwinSpaceComboBox : public UComboBoxString
{
    GENERATED_BODY()
public:
    void Configure(UOntoTwinRuntimeDockWidget* InOwner, int32 InDepth);
    void CloseMenu();
    TArray<FString> ZoneOptionIds;
protected:
    virtual TSharedRef<SWidget> RebuildWidget() override;
    virtual TSharedRef<SWidget> HandleGenerateWidget(TSharedPtr<FString> Item) const override;
    virtual void HandleSelectionChanged(TSharedPtr<FString> Item, ESelectInfo::Type SelectionType) override;
private:
    UPROPERTY()
    UOntoTwinRuntimeDockWidget* DockOwner = nullptr;
    int32 Depth = 0;
};

/** 4.7 NEW-14: level dropdown; each row shows the display name and live binding state. */
UCLASS()
class ONTOTWINSYNC_API UOntoTwinLevelComboBox : public UComboBoxString
{
    GENERATED_BODY()
public:
    void Configure(UOntoTwinRuntimeDockWidget* InOwner);
    void CloseMenu();
    void OpenMenu();
    TArray<FString> MapPackages;
protected:
    virtual TSharedRef<SWidget> RebuildWidget() override;
    virtual TSharedRef<SWidget> HandleGenerateWidget(TSharedPtr<FString> Item) const override;
    virtual void HandleSelectionChanged(TSharedPtr<FString> Item, ESelectInfo::Type SelectionType) override;
    virtual void HandleOpening() override;
private:
    UPROPERTY()
    UOntoTwinRuntimeDockWidget* DockOwner = nullptr;
};

/**
 * Screen-space runtime Dock. All tabs live in one switcher whose height follows
 * the active tab's content (see the sizing rule in the .cpp), while a single
 * shared liquid-glass surface provides the backdrop.
 */
UCLASS()
class ONTOTWINSYNC_API UOntoTwinRuntimeDockWidget : public UUserWidget
{
    GENERATED_BODY()

public:
    void SetInteractionManager(UTwinInteractionManagerComponent* InManager);
    /** 4.7 NEW-16: the current position when it is a lowest-level zone, else empty. */
    FString GetCurrentLeafZoneId() const;
    /** Lowest-level zones with readable paths such as "2楼 / 会议室". */
    void GetLeafZones(TArray<FString>& OutIds, TArray<FString>& OutPaths) const;
    void RefreshFromManager();
    void SetDockOpen(bool bOpen);
    void SetExitConfirmOpen(bool bOpen);
    bool IsExitConfirmOpen() const { return bExitConfirmOpen; }
    void ApplyBusinessCatalog(
        const TArray<FString>& InIds,
        const TArray<FString>& InNames,
        const TArray<int32>& InCounts);
    void HandleDockAction(
        EOntoTwinRuntimeDockAction Action,
        const FString& Payload,
        int32 Depth);
    /** Live dropdown label: "标准厂房 · 数据集：xx" / "· 未绑定" / "· 状态未知". */
    FString LevelOptionLabel(const FString& MapPackage) const;
    /** Developer screenshots only (ot.Dock.LevelDemo). */
    void DebugOpenLevelMenu();

protected:
    virtual TSharedRef<SWidget> RebuildWidget() override;
    virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;
    virtual FReply NativeOnPreviewKeyDown(
        const FGeometry& InGeometry,
        const FKeyEvent& InKeyEvent) override;
    virtual FReply NativeOnKeyDown(
        const FGeometry& InGeometry,
        const FKeyEvent& InKeyEvent) override;

private:
    UPROPERTY()
    UTwinInteractionManagerComponent* Manager = nullptr;

    UPROPERTY()
    USizeBox* DockShell = nullptr;

    UPROPERTY()
    USizeBox* DockTrigger = nullptr;

    UPROPERTY()
    UOntoTwinRuntimeDockButton* DockTriggerButton = nullptr;

    UPROPERTY()
    UBorder* DockTriggerFocusRing = nullptr;

    UPROPERTY()
    UCanvasPanelSlot* DockTriggerSlot = nullptr;

    UPROPERTY()
    UCanvasPanelSlot* DockShellSlot = nullptr;

    UPROPERTY()
    UOntoTwinRuntimeDockIconWidget* DockTriggerIcon = nullptr;

    UPROPERTY()
    UWidgetSwitcher* ContentSwitcher = nullptr;

    UPROPERTY()
    USizeBox* ContentBounds = nullptr;

    // One min-height wrapper per tab, measured to size the Dock (NEW-15).
    UPROPERTY(Transient)
    TArray<TObjectPtr<USizeBox>> TabContentWrappers;

    UPROPERTY(Transient)
    TArray<TObjectPtr<UScrollBox>> TabScrollBoxes;

    UPROPERTY()
    UOntoTwinRuntimeDockButton* EnvironmentTabButton = nullptr;

    UPROPERTY(Transient)
    TArray<TObjectPtr<UOntoTwinRuntimeDockButton>> LightingPresetButtons;

    UPROPERTY()
    UTextBlock* LightingStatusText = nullptr;

    UPROPERTY()
    UTextBlock* LightingBakedHint = nullptr;

    UPROPERTY()
    USizeBox* RestoreWebLightingBounds = nullptr;

    // NEW-17 weather row: 5 types + 3 strengths; gray without a weather provider.
    UPROPERTY(Transient)
    TArray<TObjectPtr<UOntoTwinRuntimeDockButton>> WeatherTypeButtons;

    UPROPERTY(Transient)
    TArray<TObjectPtr<UOntoTwinRuntimeDockButton>> WeatherIntensityButtons;

    UPROPERTY()
    UTextBlock* WeatherStatusText = nullptr;

    UPROPERTY()
    USizeBox* RestoreWebWeatherBounds = nullptr;

    UPROPERTY()
    UOntoTwinRuntimeDockButton* SpaceTabButton = nullptr;

    UPROPERTY()
    UOntoTwinRuntimeDockButton* BusinessTabButton = nullptr;

    UPROPERTY()
    UOntoTwinRuntimeDockButton* RoamingTabButton = nullptr;

    UPROPERTY()
    UOntoTwinRuntimeDockButton* SceneEditButton = nullptr;

    UPROPERTY()
    UOntoTwinRuntimeDockButton* ExitAppButton = nullptr;

    UPROPERTY()
    UOverlay* ExitConfirmOverlay = nullptr;

    UPROPERTY()
    UOntoTwinRuntimeDockButton* ExitCancelButton = nullptr;

    UPROPERTY()
    UOntoTwinRuntimeDockButton* ExitConfirmButton = nullptr;

    UPROPERTY()
    UTextBlock* SpaceBreadcrumb = nullptr;

    UPROPERTY()
    UHorizontalBox* SpaceSelectorsHost = nullptr;

    UPROPERTY(Transient)
    TArray<TObjectPtr<UOntoTwinSpaceComboBox>> SpaceSelectors;

    UPROPERTY()
    UOntoTwinRuntimeDockButton* EnterSpaceButton = nullptr;

    // 4.7 NEW-14 / OPT-16: the level dropdown (row shown only while the platform list has another level).
    UPROPERTY()
    UOntoTwinLevelComboBox* LevelSelector = nullptr;
    bool bLevelSelectorDirty = false;
    // OPT-16: the level row exists from the start and is shown only while the
    // platform list has another level; it follows the list generation.
    UPROPERTY(Transient)
    TObjectPtr<USizeBox> LevelRowBox = nullptr;
    bool bLevelRowShown = false;
    int32 SeenLevelGeneration = INDEX_NONE;

    UPROPERTY()
    UWrapBox* BusinessList = nullptr;

    UPROPERTY()
    UTextBlock* BusinessScopeText = nullptr;

    UPROPERTY()
    UOntoTwinRuntimeDockButton* ScopeAllButton = nullptr;

    UPROPERTY()
    UOntoTwinRuntimeDockButton* ScopeCurrentButton = nullptr;

    UPROPERTY()
    UComboBoxString* CharacterSelector = nullptr;

    UPROPERTY()
    UComboBoxString* RouteSelector = nullptr;

    // Generated combo rows are not part of the WidgetTree hierarchy. Keep
    // their UObject owners alive for as long as Slate can render the rows.
    UPROPERTY(Transient)
    TArray<TObjectPtr<UTextBlock>> RetainedComboTextWidgets;

    UPROPERTY()
    UOntoTwinRuntimeDockButton* CameraGlobalButton = nullptr;

    UPROPERTY()
    UOntoTwinRuntimeDockButton* CameraShoulderButton = nullptr;

    UPROPERTY()
    UOntoTwinRuntimeDockButton* CameraFirstPersonButton = nullptr;

    UPROPERTY()
    UOntoTwinRuntimeDockButton* CrosshairButton = nullptr;

    UPROPERTY()
    USizeBox* ReloadCharacterBounds = nullptr;

    UPROPERTY()
    USizeBox* QuickActionBounds = nullptr;

    UPROPERTY()
    UVerticalBox* RoamingUnavailable = nullptr;

    UPROPERTY()
    UOntoTwinRuntimeDockButton* EnterRoamingButton = nullptr;

    UPROPERTY()
    UHorizontalBox* RoamingControls = nullptr;

    TArray<FString> ZoneIds;
    TArray<FString> ZoneNames;
    TArray<FString> ZoneParentIds;
    TArray<FString> SelectedZonePath;
    TArray<FString> CurrentZonePath;
    TArray<FString> BusinessIds;
    TArray<FString> BusinessNames;
    TArray<int32> BusinessMemberCounts;
    TArray<FString> CharacterIds;
    TArray<FString> CharacterLabels;
    TArray<FString> RouteIds;
    TArray<FString> RouteLabels;
    FString SelectedBusinessZoneId;
    FString ZoneCatalogSignature;
    FString BusinessCatalogSignature;
    FString CharacterSignature;
    FString RouteSignature;
    int32 ActiveTabIndex = 0;
    bool bBusinessScopeUsesCurrent = false;
    bool bRefreshingSelectors = false;
    bool bDockOpen = false;
    bool bDockAnimationActive = false;
    bool bDrawerFocusVisible = false;
    bool bSpaceSelectorsDirty = false;
    bool bExitConfirmOpen = false;
    bool bBusinessCatalogInitialized = false;
    float SpaceRefreshElapsed = 0.0f;
    float DockAnimationProgress = 0.0f;
    float DockAnimationStartProgress = 0.0f;
    float DockAnimationTargetProgress = 0.0f;
    float DockAnimationElapsed = 0.0f;
    float DockAnimationDuration = 0.0f;
    float CurrentContentHeight = 110.0f;
    float EnvironmentRefreshElapsed = 0.0f;

    void BuildDefaultLayout();
    void BuildExitConfirmOverlay(UCanvasPanel* Root);
    void BuildSpacePanel();
    UOverlay* MakeGlassLayers(const FName Name);
    USizeBox* WrapSpaceControl(UWidget* Control);
    void UpdateSpaceSummary();
    void RefreshSpaceSelector();
    void RefreshLevelSelector();
    void UpdateLevelRow();
    void BuildBusinessPanel();
    void BuildRoamingPanel();
    void BuildEnvironmentPanel();
    void AddTabPanel(UWidget* Panel, float MaxHeight = 0.0f);
    void UpdateContentHeight(float DeltaTime);
    float CurrentDockHeight() const;
    void UpdateEnvironmentState();
    void UpdateWeatherState(const class UOntoTwinEnvironmentComponent* Environment);
    class UOntoTwinEnvironmentComponent* GetEnvironmentComponent() const;
    void BuildBusinessRows();
    void RefreshSpaceCatalog();
    void RefreshBusinessCatalog();
    void RefreshCharacterSelector();
    void RefreshRouteSelector();
    void UpdateBusinessScope();
    void UpdateTabStyles();
    void UpdateRoamingState();
    void SetActiveTab(int32 TabIndex);
    void ApplyDockVisualState(float OpenProgress);
    void UpdateDockTriggerAccessibility();
    void UpdateDockTriggerFocusVisual();

    UOntoTwinRuntimeDockButton* MakeButton(
        const FName Name,
        const FString& Label,
        EOntoTwinRuntimeDockAction Action,
        const FString& Payload = FString(),
        int32 Depth = INDEX_NONE,
        bool bCompact = false);
    UTextBlock* MakeText(
        const FName Name,
        const FString& Text,
        float Size,
        bool bSemibold,
        const FLinearColor& Color);

    UFUNCTION()
    UWidget* GenerateSelectorItem(FString Item);

    UFUNCTION()
    void OnCharacterSelected(FString SelectedItem, ESelectInfo::Type SelectionType);

    UFUNCTION()
    void OnRouteSelected(FString SelectedItem, ESelectInfo::Type SelectionType);

};
