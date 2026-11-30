#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "OntoTwinOverlayWidget.h"
#include "SceneInteraction/OntoTwinRuntimeDockWidget.h"
#include "SceneInteraction/Minimap/OntoTwinMinimapWidget.h"
#include "SceneInteraction/TwinInteractionManagerComponent.h"
#include "TwinSceneManager.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Button.h"
#include "Components/HorizontalBox.h"
#include "Components/Overlay.h"
#include "Components/ScrollBox.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBoxSlot.h"
#include "Components/WrapBox.h"
#include "Engine/World.h"
#include "Widgets/SWidget.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinRecoveredUiTest,
    "OntoTwin.UI.RecoveredDockOverlayAndSchemeSelection",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinRecoveredUiTest::RunTest(const FString& Parameters)
{
    // Transient world: no BeginPlay, backend requests, map saves or business writes.
    const auto Settings = UWorld::InitializationValues().AllowAudioPlayback(false)
        .CreatePhysicsScene(false).CreateNavigation(false).CreateAISystem(false);
    UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, NAME_None,
        nullptr, true, ERHIFeatureLevel::Num, &Settings);
    auto* Overlay = NewObject<UOntoTwinOverlayWidget>(World);
    const TSharedRef<SWidget> OverlaySlate = Overlay->TakeWidget();
    auto Data = MakeShared<FJsonObject>();
    auto Slots = MakeShared<FJsonObject>();
    auto Title = MakeShared<FJsonObject>();
    auto Body = MakeShared<FJsonObject>();
    auto Subtitle = MakeShared<FJsonObject>();
    Title->SetStringField(TEXT("display_value"), TEXT("仅有标题"));
    Subtitle->SetStringField(TEXT("display_value"), TEXT(" \t "));
    Slots->SetObjectField(TEXT("title"), Title);
    Slots->SetObjectField(TEXT("body"), Body);
    Slots->SetObjectField(TEXT("subtitle"), Subtitle);
    Data->SetObjectField(TEXT("resolved_slots"), Slots);
    for (const TCHAR* Template : {TEXT("title_body"), TEXT("title_subtitle_body")})
    {
        Data->SetStringField(TEXT("template_id"), Template);
        for (bool bWorld : {false, true})
        {
            Overlay->SetWorldSpacePresentation(bWorld);
            Body->SetStringField(TEXT("display_value"), TEXT("正文内容"));
            Overlay->ApplyOverlayData(Data);
            OverlaySlate->SlatePrepass(1.0f);
            const float FullHeight = Overlay->GetDesiredRenderSize().Y;
            for (const TCHAR* Empty : {TEXT(""), TEXT(" \n\t ")})
            {
                Body->SetStringField(TEXT("display_value"), Empty);
                Overlay->ApplyOverlayData(Data);
                OverlaySlate->SlatePrepass(1.0f);
                const float EmptyHeight = Overlay->GetDesiredRenderSize().Y;
                auto* Text = Cast<UTextBlock>(Overlay->WidgetTree->FindWidget(TEXT("OverlayBody")));
                auto* Slot = Text ? Cast<UVerticalBoxSlot>(Text->Slot) : nullptr;
                TestTrue(TEXT("Empty body collapsed"), Text && Text->GetVisibility() == ESlateVisibility::Collapsed);
                TestTrue(TEXT("Empty body has no reserved gap"), Slot && Slot->GetPadding() == FMargin(0.0f));
                TestTrue(TEXT("Title remains visible and card shrinks"), EmptyHeight > 0 && EmptyHeight < FullHeight);
            }
            Body->SetStringField(TEXT("display_value"), TEXT("正文内容"));
            Overlay->ApplyOverlayData(Data);
            TestTrue(TEXT("Content height restored"), FMath::IsNearlyEqual(Overlay->GetDesiredRenderSize().Y, FullHeight));
        }
    }
    auto* Dock = NewObject<UOntoTwinRuntimeDockWidget>(World);
    const TSharedRef<SWidget> DockSlate = Dock->TakeWidget();
    auto* Enter = Cast<UButton>(Dock->WidgetTree->FindWidget(TEXT("RuntimeDockEnterRoaming")));
    TestNotNull(TEXT("Dock entry is a real button"), Enter);
    TestTrue(TEXT("Dock entry has a click handler"), Enter && Enter->OnClicked.IsBound());

    auto* Scene = World->SpawnActor<ATwinSceneManager>();
    auto* Manager = NewObject<UTwinInteractionManagerComponent>(Scene);
    auto* Minimap = NewObject<UOntoTwinMinimapWidget>(World);
    const TSharedRef<SWidget> MinimapSlate = Minimap->TakeWidget();
    Minimap->SetInteractionManager(Manager);
    Scene->DisplaySchemeInstanceIds = {TEXT("one"), TEXT("two"), TEXT("three")};
    UButton* Buttons[] = {Minimap->DisplaySchemeButton, Minimap->DisplaySchemeButtonTwo, Minimap->DisplaySchemeButtonThree};
    for (int32 Active = 0; Active < 3; ++Active)
    {
        Scene->DisplaySchemeIndex = Active;
        Minimap->RefreshDisplaySchemeControl();
        TestFalse(TEXT("Current scheme cannot be selected again"), Buttons[Active]->GetIsEnabled());
        TestTrue(TEXT("Current scheme is named in tooltip"), Buttons[Active]->GetToolTipText().ToString().Contains(TEXT("当前")));
        TestTrue(TEXT("Selected disabled brush stays distinct"),
            Buttons[Active]->GetStyle().Disabled.TintColor.GetSpecifiedColor() !=
            Buttons[(Active + 1) % 3]->GetStyle().Disabled.TintColor.GetSpecifiedColor());
    }
    World->DestroyWorld(false);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinDockExitAndBusinessBlocksTest,
    "OntoTwin.UI.DockExitAndBusinessBlocks",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinDockExitAndBusinessBlocksTest::RunTest(const FString& Parameters)
{
    const auto Settings = UWorld::InitializationValues().AllowAudioPlayback(false)
        .CreatePhysicsScene(false).CreateNavigation(false).CreateAISystem(false);
    UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, NAME_None,
        nullptr, true, ERHIFeatureLevel::Num, &Settings);
    auto* Scene = World->SpawnActor<ATwinSceneManager>();
    auto* Manager = NewObject<UTwinInteractionManagerComponent>(Scene);
    int32 ExitCalls = 0;
    Manager->SetExitApplicationHandlerForTest([&ExitCalls]() { ++ExitCalls; });

    auto* Dock = NewObject<UOntoTwinRuntimeDockWidget>(World);
    const TSharedRef<SWidget> DockSlate = Dock->TakeWidget();
    Dock->SetInteractionManager(Manager);
    Dock->SetDockOpen(true);

    // 1. Exit button sits at the far right of Header, outside NavRail.
    auto* Header = Cast<UHorizontalBox>(Dock->WidgetTree->FindWidget(TEXT("RuntimeDockHeader")));
    auto* NavRail = Dock->WidgetTree->FindWidget(TEXT("RuntimeDockNavigationRail"));
    auto* ExitBounds = Cast<USizeBox>(Dock->WidgetTree->FindWidget(TEXT("RuntimeDockExitBounds")));
    auto* ExitBtn = Cast<UButton>(Dock->WidgetTree->FindWidget(TEXT("RuntimeDockExitApp")));
    auto* ConfirmOverlay = Cast<UOverlay>(Dock->WidgetTree->FindWidget(TEXT("RuntimeDockExitConfirmOverlay")));
    auto* CancelBtn = Cast<UButton>(Dock->WidgetTree->FindWidget(TEXT("RuntimeDockExitCancel")));
    auto* ConfirmBtn = Cast<UButton>(Dock->WidgetTree->FindWidget(TEXT("RuntimeDockExitConfirm")));
    TestNotNull(TEXT("Exit button exists"), ExitBtn);
    TestNull(TEXT("Exit button renders text without leading icon"),
        Dock->WidgetTree->FindWidget(TEXT("RuntimeDockExitIcon")));
    TestTrue(TEXT("Exit button has click handler"), ExitBtn && ExitBtn->OnClicked.IsBound());
    TestTrue(TEXT("Exit bounds is direct last child of Header outside NavRail"),
        Header && ExitBounds && NavRail
        && Header->GetChildrenCount() >= 3
        && Header->GetChildAt(Header->GetChildrenCount() - 1) == ExitBounds
        && ExitBounds->GetParent() == Header);
    TestTrue(TEXT("Exit confirmation starts collapsed"),
        ConfirmOverlay && ConfirmOverlay->GetVisibility() == ESlateVisibility::Collapsed);
    TestFalse(TEXT("Exit confirmation flag starts false"), Dock->IsExitConfirmOpen());

    // 2. Exit confirmation open / cancel / dock-close / confirm flow.
    Dock->HandleDockAction(EOntoTwinRuntimeDockAction::RequestExit, FString(), INDEX_NONE);
    TestTrue(TEXT("RequestExit opens confirmation"), Dock->IsExitConfirmOpen());
    TestTrue(TEXT("Confirmation overlay becomes visible"),
        ConfirmOverlay && ConfirmOverlay->GetVisibility() == ESlateVisibility::Visible);
    TestEqual(TEXT("Opening confirmation does not exit immediately"), ExitCalls, 0);

    TestNotNull(TEXT("Cancel button exists"), CancelBtn);
    TestTrue(TEXT("Cancel button bound"), CancelBtn && CancelBtn->OnClicked.IsBound());
    Dock->HandleDockAction(EOntoTwinRuntimeDockAction::CancelExit, FString(), INDEX_NONE);
    TestFalse(TEXT("CancelExit closes confirmation"), Dock->IsExitConfirmOpen());
    TestTrue(TEXT("Confirmation overlay collapses on cancel"),
        ConfirmOverlay && ConfirmOverlay->GetVisibility() == ESlateVisibility::Collapsed);
    TestEqual(TEXT("Cancel does not exit"), ExitCalls, 0);

    Dock->HandleDockAction(EOntoTwinRuntimeDockAction::RequestExit, FString(), INDEX_NONE);
    Dock->SetDockOpen(false);
    TestFalse(TEXT("Closing dock auto-dismisses confirmation"), Dock->IsExitConfirmOpen());
    Dock->SetDockOpen(true);

    TestNotNull(TEXT("Confirm button exists"), ConfirmBtn);
    TestTrue(TEXT("Confirm button bound"), ConfirmBtn && ConfirmBtn->OnClicked.IsBound());
    Dock->HandleDockAction(EOntoTwinRuntimeDockAction::RequestExit, FString(), INDEX_NONE);
    Dock->HandleDockAction(EOntoTwinRuntimeDockAction::ConfirmExit, FString(), INDEX_NONE);
    TestFalse(TEXT("ConfirmExit closes confirmation"), Dock->IsExitConfirmOpen());
    TestEqual(TEXT("ConfirmExit triggers application exit once"), ExitCalls, 1);

    // 3. Business tab uses a UWrapBox grid of 2-line block cards inside 110px height.
    Dock->HandleDockAction(EOntoTwinRuntimeDockAction::TabBusiness, FString(), INDEX_NONE);
    auto* BusinessScroll = Cast<UScrollBox>(Dock->WidgetTree->FindWidget(TEXT("RuntimeDockBusinessScroll")));
    auto* BusinessGrid = Cast<UWrapBox>(Dock->WidgetTree->FindWidget(TEXT("RuntimeDockBusinessGrid")));
    TestNotNull(TEXT("Business scroll exists"), BusinessScroll);
    TestNotNull(TEXT("Business grid is a UWrapBox"), BusinessGrid);
    TestTrue(TEXT("Business scroll uses visible slim scrollbar on overflow"),
        BusinessScroll
        && BusinessScroll->GetScrollBarVisibility() == ESlateVisibility::Visible
        && !BusinessScroll->IsAlwaysShowScrollbar());
    TestTrue(TEXT("Empty business state renders placeholder"),
        BusinessGrid && BusinessGrid->GetChildrenCount() == 1
        && Cast<UTextBlock>(BusinessGrid->GetChildAt(0)) != nullptr);

    TArray<FString> Ids;
    TArray<FString> Names;
    TArray<int32> Counts;
    for (int32 Index = 0; Index < 8; ++Index)
    {
        Ids.Add(FString::Printf(TEXT("biz_%d"), Index + 1));
        Names.Add(Index == 0
            ? TEXT("超长业务名称产线全流程监控预警总览")
            : FString::Printf(TEXT("业务视图 %d"), Index + 1));
        Counts.Add((Index + 1) * 3);
    }
    Dock->ApplyBusinessCatalog(Ids, Names, Counts);
    DockSlate->SlatePrepass(1.0f);
    TestEqual(TEXT("8 businesses create 8 block cards"),
        BusinessGrid ? BusinessGrid->GetChildrenCount() : 0, 8);
    const FVector2D EightItemSize = BusinessGrid
        ? BusinessGrid->GetDesiredSize() : FVector2D::ZeroVector;
    AddInfo(FString::Printf(TEXT("BusinessGrid 8-item desired size: %.1f x %.1f"),
        EightItemSize.X, EightItemSize.Y));
    TestTrue(TEXT("8 cards fit in 2 rows (<= 80px) without vertical scrolling"),
        EightItemSize.Y > 60.0f && EightItemSize.Y <= 80.0f);
    TestTrue(TEXT("4 cards per row fit within wrap width"),
        EightItemSize.X > 400.0f && EightItemSize.X <= 580.0f);

    if (BusinessGrid && BusinessGrid->GetChildrenCount() > 0)
    {
        auto* FirstBounds = Cast<USizeBox>(BusinessGrid->GetChildAt(0));
        auto* FirstBtn = FirstBounds ? Cast<UButton>(FirstBounds->GetContent()) : nullptr;
        TestTrue(TEXT("First card button bound with full tooltip"),
            FirstBtn && FirstBtn->OnClicked.IsBound()
            && FirstBtn->GetToolTipText().ToString().Contains(TEXT("超长业务名称产线全流程监控预警总览")));
    }

    for (int32 Index = 8; Index < 12; ++Index)
    {
        Ids.Add(FString::Printf(TEXT("biz_%d"), Index + 1));
        Names.Add(FString::Printf(TEXT("业务视图 %d"), Index + 1));
        Counts.Add(Index + 1);
    }
    Dock->ApplyBusinessCatalog(Ids, Names, Counts);
    DockSlate->SlatePrepass(1.0f);
    TestEqual(TEXT("12 businesses create 12 block cards"),
        BusinessGrid ? BusinessGrid->GetChildrenCount() : 0, 12);
    const FVector2D TwelveItemSize = BusinessGrid
        ? BusinessGrid->GetDesiredSize() : FVector2D::ZeroVector;
    AddInfo(FString::Printf(TEXT("BusinessGrid 12-item desired size: %.1f x %.1f"),
        TwelveItemSize.X, TwelveItemSize.Y));
    TestTrue(TEXT("12 cards wrap to 3 rows (> 80px) enabling overflow scroll"),
        TwelveItemSize.Y > 100.0f);

    World->DestroyWorld(false);
    return true;
}
#endif
