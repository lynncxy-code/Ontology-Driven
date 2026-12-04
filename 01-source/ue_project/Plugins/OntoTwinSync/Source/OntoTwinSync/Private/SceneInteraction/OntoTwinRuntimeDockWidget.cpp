#include "SceneInteraction/OntoTwinRuntimeDockWidget.h"

#include "SceneInteraction/TwinInteractionManagerComponent.h"
#include "ScenePresentation/OntoTwinEnvironmentComponent.h"
#include "ScenePresentation/OntoTwinLevelSwitchSubsystem.h"
#include "TwinSceneManager.h"
#include "UI/OntoTwinGlassRenderer.h"
#include "UI/OntoTwinGlassTheme.h"

#include "Blueprint/WidgetTree.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Text/STextBlock.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Components/BackgroundBlur.h"
#include "Components/Border.h"
#include "Components/ButtonSlot.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/ComboBoxString.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/Image.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"
#include "Components/ScrollBox.h"
#include "Components/ScrollBoxSlot.h"
#include "Components/SizeBox.h"
#include "Components/SizeBoxSlot.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Components/WidgetSwitcher.h"
#include "Components/WrapBox.h"
#include "Components/WrapBoxSlot.h"
#include "GameFramework/PlayerController.h"
#include "Input/Events.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Rendering/DrawElements.h"
#include "Styling/CoreStyle.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Misc/Paths.h"
#include "UObject/UObjectIterator.h"
#include "UnrealClient.h"

namespace
{
constexpr float CompactDockWidth = 870.0f;
constexpr float ReloadDockWidth = 930.0f;
constexpr float CompactActionWidth = 194.0f;
constexpr float ReloadActionWidth = 254.0f;
constexpr float SectionDividerMargin = 9.0f;
// Tab panel sizing rule (NEW-15; NEW-14 builds on it):
// - content height = desired height of the active tab's content, clamped to
//   [MinContentHeight, MaxContentHeight]; taller content scrolls inside the tab;
// - Dock height = content height + DockChromeHeight (header 30 + paddings 18);
// - one control row is SpaceControlHeight (44) high, rows are 8 apart;
// - the business tab keeps its fixed 110 and scrolls its own list.
constexpr float DockChromeHeight = 48.0f;
constexpr float MinContentHeight = 110.0f;
constexpr float MaxContentHeight = 236.0f;
constexpr float ContentHeightBlendSpeed = 16.0f;
constexpr float SurfaceRadius = 18.0f;
constexpr float DrawerHandleVisualWidth = 56.0f;
constexpr float DrawerHandleVisualHeight = 24.0f;
constexpr float DrawerHandleHitWidth = 64.0f;
constexpr float DrawerHandleHitHeight = 48.0f;
constexpr float DrawerHandleBottomSafeInset = 4.0f;
constexpr float DrawerHandleTopOverlap = 8.0f;
constexpr float DrawerOpenDuration = 0.22f;
constexpr float DrawerCloseDuration = 0.16f;
constexpr float DrawerReduceMotionDuration = 0.12f;
// Space controls use the same typeface, size, radii and motion as the Dock.
constexpr float DockBodyFontSize = 10.0f;
constexpr float SpaceControlHeight = 44.0f;
// Business tab grid: 4 two-line block cards per row, 2 full rows visible within
// the 110px business tab height without scrolling; slim scrollbar on overflow.
constexpr float BusinessGridWrapWidth = 578.0f;
constexpr float BusinessTileWidth = 139.0f;
constexpr float BusinessTileHeight = 36.0f;
constexpr float BusinessTileGapX = 6.0f;
constexpr float BusinessTileGapY = 5.0f;
constexpr float ExitButtonWidth = 52.0f;
constexpr float ExitButtonHeight = 28.0f;
constexpr float ExitConfirmCardWidth = 304.0f;

FLinearColor InnerFill()
{
    return FLinearColor(0.055f, 0.055f, 0.055f, 0.42f);
}

FLinearColor InnerHover()
{
    return FLinearColor(0.18f, 0.18f, 0.18f, 0.70f);
}

FLinearColor ActiveFill()
{
    return FLinearColor(0.82f, 0.82f, 0.82f, 0.24f);
}

FLinearColor InactiveFill()
{
    return FLinearColor(0.10f, 0.10f, 0.10f, 0.34f);
}

FLinearColor CardRim()
{
    FLinearColor Rim = FOntoTwinGlassTheme::Rim();
    Rim.A = FMath::Min(Rim.A, 0.18f);
    return Rim;
}

FButtonStyle BuildButtonStyle(const float Radius = 8.0f)
{
    FButtonStyle Style = FCoreStyle::Get().GetWidgetStyle<FButtonStyle>(TEXT("Button"));
    return Style
        .SetNormal(FSlateRoundedBoxBrush(
            InactiveFill(), Radius, CardRim(), 1.0f))
        .SetHovered(FSlateRoundedBoxBrush(
            InnerHover(), Radius, FOntoTwinGlassTheme::Rim(), 1.0f))
        .SetPressed(FSlateRoundedBoxBrush(
            ActiveFill(), Radius, FOntoTwinGlassTheme::Rim(), 1.0f))
        .SetDisabled(FSlateRoundedBoxBrush(
            FLinearColor(0.05f, 0.05f, 0.05f, 0.22f),
            Radius,
            FLinearColor(0.8f, 0.8f, 0.8f, 0.08f),
        1.0f));
}

FButtonStyle BuildSelectedButtonStyle(const float Radius = 7.0f)
{
    return BuildButtonStyle(Radius)
        .SetNormal(FSlateRoundedBoxBrush(ActiveFill(), Radius, FOntoTwinGlassTheme::Rim(), 1.0f))
        .SetHovered(FSlateRoundedBoxBrush(ActiveFill(), Radius, FOntoTwinGlassTheme::Rim(), 1.0f));
}

FButtonStyle BuildTabButtonStyle(const bool bActive)
{
    FButtonStyle Style = FCoreStyle::Get().GetWidgetStyle<FButtonStyle>(TEXT("Button"));
    const FLinearColor Normal = bActive
        ? FLinearColor(0.96f, 0.96f, 0.96f, 0.15f)
        : FLinearColor::Transparent;
    return Style
        .SetNormal(FSlateRoundedBoxBrush(Normal, 7.0f))
        .SetHovered(FSlateRoundedBoxBrush(
            FLinearColor(0.96f, 0.96f, 0.96f, bActive ? 0.21f : 0.08f), 7.0f))
        .SetPressed(FSlateRoundedBoxBrush(
            FLinearColor(0.96f, 0.96f, 0.96f, 0.25f), 7.0f))
        .SetDisabled(FSlateRoundedBoxBrush(FLinearColor::Transparent, 7.0f))
        .SetNormalForeground(FSlateColor(FOntoTwinGlassTheme::PrimaryText()))
        .SetHoveredForeground(FSlateColor(FOntoTwinGlassTheme::PrimaryText()))
        .SetPressedForeground(FSlateColor(FOntoTwinGlassTheme::PrimaryText()))
        .SetDisabledForeground(FSlateColor(FOntoTwinGlassTheme::MutedText()));
}

FButtonStyle BuildExitButtonStyle()
{
    FButtonStyle Style = FCoreStyle::Get().GetWidgetStyle<FButtonStyle>(TEXT("Button"));
    const FSlateColor Foreground(FOntoTwinGlassTheme::PrimaryText());
    return Style
        .SetNormal(FSlateRoundedBoxBrush(
            FLinearColor(0.025f, 0.025f, 0.025f, 0.38f),
            10.0f,
            FLinearColor(0.96f, 0.96f, 0.96f, 0.14f),
            1.0f))
        .SetHovered(FSlateRoundedBoxBrush(
            FLinearColor(0.72f, 0.18f, 0.18f, 0.42f),
            10.0f,
            FLinearColor(0.95f, 0.45f, 0.45f, 0.55f),
            1.0f))
        .SetPressed(FSlateRoundedBoxBrush(
            FLinearColor(0.78f, 0.20f, 0.20f, 0.58f),
            10.0f,
            FLinearColor(1.0f, 0.55f, 0.55f, 0.70f),
            1.0f))
        .SetDisabled(FSlateRoundedBoxBrush(
            FLinearColor(0.04f, 0.04f, 0.04f, 0.22f),
            10.0f,
            FLinearColor(0.8f, 0.8f, 0.8f, 0.08f),
            1.0f))
        .SetNormalForeground(Foreground)
        .SetHoveredForeground(Foreground)
        .SetPressedForeground(Foreground)
        .SetDisabledForeground(FSlateColor(FOntoTwinGlassTheme::MutedText()))
        .SetNormalPadding(FMargin(0.0f))
        .SetPressedPadding(FMargin(0.0f));
}

FButtonStyle BuildDangerConfirmButtonStyle(const float Radius = 8.0f)
{
    FButtonStyle Style = FCoreStyle::Get().GetWidgetStyle<FButtonStyle>(TEXT("Button"));
    const FSlateColor Foreground(FOntoTwinGlassTheme::PrimaryText());
    return Style
        .SetNormal(FSlateRoundedBoxBrush(
            FLinearColor(0.74f, 0.18f, 0.18f, 0.72f),
            Radius,
            FLinearColor(0.98f, 0.52f, 0.52f, 0.55f),
            1.0f))
        .SetHovered(FSlateRoundedBoxBrush(
            FLinearColor(0.84f, 0.22f, 0.22f, 0.86f),
            Radius,
            FLinearColor(1.0f, 0.62f, 0.62f, 0.78f),
            1.0f))
        .SetPressed(FSlateRoundedBoxBrush(
            FLinearColor(0.64f, 0.14f, 0.14f, 0.90f),
            Radius,
            FLinearColor(1.0f, 0.62f, 0.62f, 0.78f),
            1.0f))
        .SetDisabled(FSlateRoundedBoxBrush(
            FLinearColor(0.32f, 0.12f, 0.12f, 0.35f),
            Radius,
            FLinearColor(0.8f, 0.8f, 0.8f, 0.10f),
            1.0f))
        .SetNormalForeground(Foreground)
        .SetHoveredForeground(Foreground)
        .SetPressedForeground(Foreground)
        .SetDisabledForeground(FSlateColor(FOntoTwinGlassTheme::MutedText()))
        .SetNormalPadding(FMargin(0.0f))
        .SetPressedPadding(FMargin(0.0f));
}

FButtonStyle BuildBackdropScrimStyle()
{
    FButtonStyle Style = FCoreStyle::Get().GetWidgetStyle<FButtonStyle>(TEXT("Button"));
    const FSlateRoundedBoxBrush Scrim(FLinearColor(0.0f, 0.0f, 0.0f, 0.42f), 0.0f);
    return Style
        .SetNormal(Scrim)
        .SetHovered(Scrim)
        .SetPressed(Scrim)
        .SetDisabled(Scrim)
        .SetNormalPadding(FMargin(0.0f))
        .SetPressedPadding(FMargin(0.0f));
}

FButtonStyle BuildBusinessCardStyle()
{
    FButtonStyle Style = FCoreStyle::Get().GetWidgetStyle<FButtonStyle>(TEXT("Button"));
    const FSlateColor Foreground(FOntoTwinGlassTheme::PrimaryText());
    return Style
        .SetNormal(FSlateRoundedBoxBrush(
            FLinearColor(0.11f, 0.11f, 0.11f, 0.42f), 8.0f, CardRim(), 1.0f))
        .SetHovered(FSlateRoundedBoxBrush(
            InnerHover(), 8.0f, FOntoTwinGlassTheme::Rim(), 1.0f))
        .SetPressed(FSlateRoundedBoxBrush(
            ActiveFill(), 8.0f, FOntoTwinGlassTheme::Rim(), 1.0f))
        .SetDisabled(FSlateRoundedBoxBrush(
            FLinearColor(0.05f, 0.05f, 0.05f, 0.22f),
            8.0f,
            FLinearColor(0.8f, 0.8f, 0.8f, 0.08f),
            1.0f))
        .SetNormalForeground(Foreground)
        .SetHoveredForeground(Foreground)
        .SetPressedForeground(Foreground)
        .SetDisabledForeground(FSlateColor(FOntoTwinGlassTheme::MutedText()))
        .SetNormalPadding(FMargin(0.0f))
        .SetPressedPadding(FMargin(0.0f));
}

FScrollBarStyle BuildSlimScrollBarStyle()
{
    const FSlateRoundedBoxBrush ClearTrack(FLinearColor::Transparent, 0.0f);
    FScrollBarStyle Style = FScrollBarStyle::GetDefault();
    return Style
        .SetThickness(5.0f)
        .SetVerticalBackgroundImage(ClearTrack)
        .SetVerticalTopSlotImage(ClearTrack)
        .SetVerticalBottomSlotImage(ClearTrack)
        .SetHorizontalBackgroundImage(ClearTrack)
        .SetHorizontalTopSlotImage(ClearTrack)
        .SetHorizontalBottomSlotImage(ClearTrack)
        .SetNormalThumbImage(FSlateRoundedBoxBrush(
            FLinearColor(0.96f, 0.96f, 0.96f, 0.24f), 2.5f))
        .SetHoveredThumbImage(FSlateRoundedBoxBrush(
            FLinearColor(0.96f, 0.96f, 0.96f, 0.42f), 2.5f))
        .SetDraggedThumbImage(FSlateRoundedBoxBrush(
            FLinearColor(0.96f, 0.96f, 0.96f, 0.56f), 2.5f));
}

FButtonStyle BuildIconButtonStyle(const bool bActive)
{
    FButtonStyle Style = FCoreStyle::Get().GetWidgetStyle<FButtonStyle>(TEXT("Button"));
    const FLinearColor Normal = bActive
        ? FLinearColor(0.96f, 0.96f, 0.96f, 0.20f)
        : FLinearColor(0.96f, 0.96f, 0.96f, 0.06f);
    const FLinearColor Rim = bActive
        ? FLinearColor(0.96f, 0.96f, 0.96f, 0.24f)
        : FLinearColor::Transparent;
    return Style
        .SetNormal(FSlateRoundedBoxBrush(Normal, 18.0f, Rim, 1.0f))
        .SetHovered(FSlateRoundedBoxBrush(
            FLinearColor(0.96f, 0.96f, 0.96f, 0.15f), 18.0f))
        .SetPressed(FSlateRoundedBoxBrush(
            FLinearColor(0.96f, 0.96f, 0.96f, 0.24f), 18.0f))
        .SetDisabled(FSlateRoundedBoxBrush(
            FLinearColor(0.96f, 0.96f, 0.96f, 0.025f), 18.0f))
        .SetNormalForeground(FSlateColor(FOntoTwinGlassTheme::PrimaryText()))
        .SetHoveredForeground(FSlateColor(FOntoTwinGlassTheme::PrimaryText()))
        .SetPressedForeground(FSlateColor(FOntoTwinGlassTheme::PrimaryText()))
        .SetDisabledForeground(FSlateColor(FOntoTwinGlassTheme::MutedText()));
}

FButtonStyle BuildDrawerHandleStyle()
{
    FButtonStyle Style = FCoreStyle::Get().GetWidgetStyle<FButtonStyle>(TEXT("Button"));
    const FSlateColor Foreground(FOntoTwinGlassTheme::PrimaryText());
    return Style
        .SetNormal(FSlateRoundedBoxBrush(
            FLinearColor(0.055f, 0.055f, 0.055f, 0.78f),
            DrawerHandleVisualHeight * 0.5f,
            FLinearColor(0.96f, 0.96f, 0.96f, 0.24f),
            1.0f))
        .SetHovered(FSlateRoundedBoxBrush(
            FLinearColor(0.13f, 0.13f, 0.13f, 0.86f),
            DrawerHandleVisualHeight * 0.5f,
            FLinearColor(0.96f, 0.96f, 0.96f, 0.34f),
            1.0f))
        .SetPressed(FSlateRoundedBoxBrush(
            FLinearColor(0.20f, 0.20f, 0.20f, 0.90f),
            DrawerHandleVisualHeight * 0.5f,
            FLinearColor(0.96f, 0.96f, 0.96f, 0.40f),
            1.0f))
        .SetDisabled(FSlateRoundedBoxBrush(
            FLinearColor(0.04f, 0.04f, 0.04f, 0.48f),
            DrawerHandleVisualHeight * 0.5f,
            FLinearColor(0.96f, 0.96f, 0.96f, 0.12f),
            1.0f))
        .SetNormalForeground(Foreground)
        .SetHoveredForeground(Foreground)
        .SetPressedForeground(Foreground)
        .SetDisabledForeground(FSlateColor(FOntoTwinGlassTheme::MutedText()))
        .SetNormalPadding(FMargin(0.0f))
        .SetPressedPadding(FMargin(0.0f));
}

FComboBoxStyle BuildComboStyle()
{
    FComboBoxStyle Style =
        FCoreStyle::Get().GetWidgetStyle<FComboBoxStyle>(TEXT("ComboBox"));
    FComboButtonStyle ComboButton = Style.ComboButtonStyle;
    FButtonStyle SelectorStyle =
        FCoreStyle::Get().GetWidgetStyle<FButtonStyle>(TEXT("Button"));
    SelectorStyle
        .SetNormal(FSlateRoundedBoxBrush(
            FLinearColor(0.025f, 0.025f, 0.025f, 0.54f), 9.0f))
        .SetHovered(FSlateRoundedBoxBrush(
            FLinearColor(0.075f, 0.075f, 0.075f, 0.66f), 9.0f))
        .SetPressed(FSlateRoundedBoxBrush(
            FLinearColor(0.11f, 0.11f, 0.11f, 0.74f), 9.0f))
        .SetDisabled(FSlateRoundedBoxBrush(
            FLinearColor(0.025f, 0.025f, 0.025f, 0.30f), 9.0f))
        .SetNormalForeground(FSlateColor(FOntoTwinGlassTheme::PrimaryText()))
        .SetHoveredForeground(FSlateColor(FOntoTwinGlassTheme::PrimaryText()))
        .SetPressedForeground(FSlateColor(FOntoTwinGlassTheme::PrimaryText()))
        .SetDisabledForeground(FSlateColor(FOntoTwinGlassTheme::MutedText()));
    FSlateBrush Arrow = ComboButton.DownArrowImage;
    Arrow.TintColor = FSlateColor(FOntoTwinGlassTheme::PrimaryText());
    ComboButton
        .SetButtonStyle(SelectorStyle)
        .SetDownArrowImage(Arrow)
        .SetMenuBorderBrush(FSlateRoundedBoxBrush(
            FLinearColor(0.035f, 0.035f, 0.035f, 0.98f),
            10.0f,
            FOntoTwinGlassTheme::Rim(),
            1.0f))
        .SetMenuBorderPadding(FMargin(4.0f))
        .SetDownArrowPadding(FMargin(8.0f, 0.0f));
    return Style.SetComboButtonStyle(ComboButton).SetMenuRowPadding(FMargin(8.0f, 5.0f));
}

FTableRowStyle BuildComboRowStyle()
{
    const FSlateRoundedBoxBrush Clear(FLinearColor::Transparent, 6.0f);
    const FSlateRoundedBoxBrush Hover(
        FLinearColor(0.92f, 0.92f, 0.92f, 0.10f), 6.0f);
    const FSlateRoundedBoxBrush Selected(
        FLinearColor(0.92f, 0.92f, 0.92f, 0.18f),
        6.0f,
        FOntoTwinGlassTheme::Rim(),
        1.0f);
    FTableRowStyle Style =
        FCoreStyle::Get().GetWidgetStyle<FTableRowStyle>(TEXT("ComboBox.Row"));
    return Style
        .SetSelectorFocusedBrush(Selected)
        .SetActiveHoveredBrush(Selected)
        .SetActiveBrush(Selected)
        .SetInactiveHoveredBrush(Selected)
        .SetInactiveBrush(Selected)
        .SetEvenRowBackgroundHoveredBrush(Hover)
        .SetEvenRowBackgroundBrush(Clear)
        .SetOddRowBackgroundHoveredBrush(Hover)
        .SetOddRowBackgroundBrush(Clear)
        .SetTextColor(FSlateColor(FOntoTwinGlassTheme::PrimaryText()))
        .SetSelectedTextColor(FSlateColor(FOntoTwinGlassTheme::PrimaryText()));
}

UBorder* MakeInnerCard(
    UWidgetTree* Tree,
    const FName Name,
    const FMargin& Padding,
    const float Radius = 12.0f)
{
    UBorder* Card = Tree->ConstructWidget<UBorder>(UBorder::StaticClass(), Name);
    Card->SetPadding(Padding);
    Card->SetBrush(FSlateRoundedBoxBrush(InnerFill(), Radius, CardRim(), 1.0f));
    Card->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    return Card;
}

FString JoinPathNames(
    const TArray<FString>& Path,
    const TArray<FString>& Ids,
    const TArray<FString>& Names)
{
    TArray<FString> Parts;
    for (const FString& Id : Path)
    {
        const int32 Index = Ids.IndexOfByKey(Id);
        Parts.Add(Names.IsValidIndex(Index) && !Names[Index].IsEmpty()
            ? Names[Index] : TEXT("未命名空间"));
    }
    return Parts.Num() > 0 ? FString::Join(Parts, TEXT("  /  ")) : TEXT("全部空间");
}
}

void UOntoTwinRuntimeDockIconWidget::SetIcon(EOntoTwinRuntimeDockIcon InIcon)
{
    Icon = InIcon;
    SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    InvalidateLayoutAndVolatility();
}

int32 UOntoTwinRuntimeDockIconWidget::NativePaint(
    const FPaintArgs& Args,
    const FGeometry& AllottedGeometry,
    const FSlateRect& MyCullingRect,
    FSlateWindowElementList& OutDrawElements,
    int32 LayerId,
    const FWidgetStyle& InWidgetStyle,
    bool bParentEnabled) const
{
    const int32 BaseLayer = Super::NativePaint(
        Args,
        AllottedGeometry,
        MyCullingRect,
        OutDrawElements,
        LayerId,
        InWidgetStyle,
        bParentEnabled);
    const FVector2D LocalSize = AllottedGeometry.GetLocalSize();
    const float Scale = FMath::Max(0.1f, FMath::Min(LocalSize.X, LocalSize.Y) / 20.0f);
    const FVector2D Offset =
        (LocalSize - FVector2D(20.0f * Scale, 20.0f * Scale)) * 0.5f;
    const auto P = [&Offset, Scale](const float X, const float Y)
    {
        return FVector2f(
            static_cast<float>(Offset.X + X * Scale),
            static_cast<float>(Offset.Y + Y * Scale));
    };
    const FLinearColor Tint =
        FOntoTwinGlassTheme::PrimaryText() * InWidgetStyle.GetColorAndOpacityTint();
    const float Stroke =
        (Icon == EOntoTwinRuntimeDockIcon::DrawerUp
            || Icon == EOntoTwinRuntimeDockIcon::DrawerDown
            ? 2.0f
            : 1.55f) * Scale;
    const int32 PaintLayer = BaseLayer + 1;
    const auto Draw = [&](TArray<FVector2f> Points)
    {
        if (Points.Num() < 2)
        {
            return;
        }
        FSlateDrawElement::MakeLines(
            OutDrawElements,
            PaintLayer,
            AllottedGeometry.ToPaintGeometry(),
            MoveTemp(Points),
            ESlateDrawEffect::None,
            Tint,
            true,
            Stroke);
    };
    const auto Circle = [&](const float X, const float Y, const float Radius)
    {
        TArray<FVector2f> Points;
        constexpr int32 SegmentCount = 18;
        Points.Reserve(SegmentCount + 1);
        for (int32 Index = 0; Index <= SegmentCount; ++Index)
        {
            const float Angle = 2.0f * PI * static_cast<float>(Index) / SegmentCount;
            Points.Add(P(X + FMath::Cos(Angle) * Radius, Y + FMath::Sin(Angle) * Radius));
        }
        Draw(MoveTemp(Points));
    };
    const auto Arc = [&](
        const float X,
        const float Y,
        const float Radius,
        const float StartDegrees,
        const float EndDegrees)
    {
        TArray<FVector2f> Points;
        constexpr int32 SegmentCount = 14;
        Points.Reserve(SegmentCount + 1);
        for (int32 Index = 0; Index <= SegmentCount; ++Index)
        {
            const float Alpha = static_cast<float>(Index) / SegmentCount;
            const float Angle = FMath::DegreesToRadians(
                FMath::Lerp(StartDegrees, EndDegrees, Alpha));
            Points.Add(P(X + FMath::Cos(Angle) * Radius, Y + FMath::Sin(Angle) * Radius));
        }
        Draw(MoveTemp(Points));
    };

    switch (Icon)
    {
    case EOntoTwinRuntimeDockIcon::Home:
        Draw({P(3.0f, 9.0f), P(10.0f, 3.0f), P(17.0f, 9.0f)});
        Draw({P(5.0f, 8.0f), P(5.0f, 17.0f), P(15.0f, 17.0f), P(15.0f, 8.0f)});
        Draw({P(9.0f, 17.0f), P(9.0f, 12.0f), P(12.0f, 12.0f), P(12.0f, 17.0f)});
        break;
    case EOntoTwinRuntimeDockIcon::DrawerUp:
        Draw({P(4.0f, 13.0f), P(10.0f, 7.0f), P(16.0f, 13.0f)});
        break;
    case EOntoTwinRuntimeDockIcon::DrawerDown:
        Draw({P(4.0f, 7.0f), P(10.0f, 13.0f), P(16.0f, 7.0f)});
        break;
    case EOntoTwinRuntimeDockIcon::ViewGlobal:
        Draw({P(2.0f, 10.0f), P(5.0f, 6.0f), P(10.0f, 4.0f), P(15.0f, 6.0f), P(18.0f, 10.0f)});
        Draw({P(2.0f, 10.0f), P(5.0f, 14.0f), P(10.0f, 16.0f), P(15.0f, 14.0f), P(18.0f, 10.0f)});
        Circle(10.0f, 10.0f, 2.6f);
        break;
    case EOntoTwinRuntimeDockIcon::ViewShoulder:
        Circle(5.5f, 6.0f, 2.5f);
        Draw({P(1.8f, 16.5f), P(2.8f, 11.0f), P(8.2f, 10.5f), P(10.5f, 16.5f)});
        Draw({P(12.0f, 7.0f), P(12.0f, 4.0f), P(15.0f, 4.0f)});
        Draw({P(18.0f, 7.0f), P(18.0f, 4.0f), P(15.0f, 4.0f)});
        Draw({P(12.0f, 13.0f), P(12.0f, 16.0f), P(15.0f, 16.0f)});
        Draw({P(18.0f, 13.0f), P(18.0f, 16.0f), P(15.0f, 16.0f)});
        Circle(15.0f, 10.0f, 1.2f);
        break;
    case EOntoTwinRuntimeDockIcon::ViewFirstPerson:
        Draw({P(7.0f, 3.0f), P(3.0f, 3.0f), P(3.0f, 7.0f)});
        Draw({P(13.0f, 3.0f), P(17.0f, 3.0f), P(17.0f, 7.0f)});
        Draw({P(3.0f, 13.0f), P(3.0f, 17.0f), P(7.0f, 17.0f)});
        Draw({P(17.0f, 13.0f), P(17.0f, 17.0f), P(13.0f, 17.0f)});
        Circle(10.0f, 10.0f, 1.5f);
        break;
    case EOntoTwinRuntimeDockIcon::Crosshair:
        Circle(10.0f, 10.0f, 4.0f);
        Draw({P(10.0f, 2.0f), P(10.0f, 6.0f)});
        Draw({P(10.0f, 14.0f), P(10.0f, 18.0f)});
        Draw({P(2.0f, 10.0f), P(6.0f, 10.0f)});
        Draw({P(14.0f, 10.0f), P(18.0f, 10.0f)});
        break;
    case EOntoTwinRuntimeDockIcon::Skin:
        Draw({P(7.0f, 4.0f), P(3.0f, 6.5f), P(5.0f, 10.0f), P(7.0f, 9.0f),
              P(7.0f, 17.0f), P(13.0f, 17.0f), P(13.0f, 9.0f), P(15.0f, 10.0f),
              P(17.0f, 6.5f), P(13.0f, 4.0f)});
        Draw({P(7.0f, 4.0f), P(10.0f, 6.5f), P(13.0f, 4.0f)});
        break;
    case EOntoTwinRuntimeDockIcon::ReturnRoute:
        Draw({P(17.0f, 15.0f), P(17.0f, 9.0f), P(4.0f, 9.0f)});
        Draw({P(8.0f, 5.0f), P(4.0f, 9.0f), P(8.0f, 13.0f)});
        break;
    case EOntoTwinRuntimeDockIcon::RestartRoute:
        Draw({P(6.5f, 4.5f), P(15.0f, 10.0f), P(6.5f, 15.5f), P(6.5f, 4.5f)});
        break;
    case EOntoTwinRuntimeDockIcon::ReloadCharacter:
        Circle(6.0f, 6.0f, 2.2f);
        Draw({P(2.5f, 16.0f), P(3.5f, 11.0f), P(8.5f, 11.0f), P(9.5f, 16.0f)});
        Arc(12.0f, 10.0f, 5.5f, -75.0f, 70.0f);
        Draw({P(17.0f, 14.0f), P(14.0f, 15.2f), P(14.5f, 12.0f)});
        break;
    case EOntoTwinRuntimeDockIcon::Exit:
        Draw({P(10.0f, 3.2f), P(10.0f, 10.0f)});
        Arc(10.0f, 11.0f, 5.5f, -52.0f, 232.0f);
        break;
    }
    return PaintLayer;
}

void UOntoTwinRuntimeDockButton::Configure(
    UOntoTwinRuntimeDockWidget* InOwner,
    EOntoTwinRuntimeDockAction InAction,
    const FString& InPayload,
    int32 InDepth)
{
    DockOwner = InOwner;
    DockAction = InAction;
    Payload = InPayload;
    Depth = InDepth;
    OnClicked.RemoveDynamic(this, &UOntoTwinRuntimeDockButton::HandleClicked);
    OnClicked.AddDynamic(this, &UOntoTwinRuntimeDockButton::HandleClicked);
}

void UOntoTwinRuntimeDockButton::HandleClicked()
{
    if (DockOwner)
    {
        DockOwner->HandleDockAction(DockAction, Payload, Depth);
    }
}

void UOntoTwinRuntimeDockButton::SetAccessibleLabel(const FText& InLabel)
{
    SetToolTipText(InLabel);

#if WITH_EDITORONLY_DATA
    bOverrideAccessibleDefaults = true;
    bCanChildrenBeAccessible = false;
    AccessibleBehavior = ESlateAccessibleBehavior::Custom;
    AccessibleSummaryBehavior = ESlateAccessibleBehavior::Custom;
    AccessibleText = InLabel;
    AccessibleSummaryText = InLabel;
    SynchronizeAccessibleData();
#endif
}

TSharedRef<SWidget> UOntoTwinRuntimeDockWidget::RebuildWidget()
{
    if (!WidgetTree)
    {
        WidgetTree = NewObject<UWidgetTree>(this, TEXT("RuntimeDockWidgetTree"), RF_Transient);
    }
    if (WidgetTree && !WidgetTree->RootWidget)
    {
        BuildDefaultLayout();
    }
    TSharedRef<SWidget> Result = Super::RebuildWidget();
    RefreshFromManager();
    SetDockOpen(bDockOpen);
    return Result;
}

void UOntoTwinRuntimeDockWidget::SetInteractionManager(
    UTwinInteractionManagerComponent* InManager)
{
    Manager = InManager;
    RefreshFromManager();
}

UTextBlock* UOntoTwinRuntimeDockWidget::MakeText(
    const FName Name,
    const FString& Text,
    float Size,
    bool bSemibold,
    const FLinearColor& Color)
{
    UTextBlock* Label = WidgetTree->ConstructWidget<UTextBlock>(
        UTextBlock::StaticClass(), Name);
    Label->SetText(FText::FromString(Text));
    Label->SetFont(FOntoTwinGlassTheme::Font(Size, bSemibold));
    Label->SetColorAndOpacity(Color);
    Label->SetShadowOffset(FVector2D(1.0f, 1.0f));
    Label->SetShadowColorAndOpacity(FLinearColor(0.0f, 0.0f, 0.0f, 0.52f));
    Label->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    return Label;
}

UOntoTwinRuntimeDockButton* UOntoTwinRuntimeDockWidget::MakeButton(
    const FName Name,
    const FString& Label,
    EOntoTwinRuntimeDockAction Action,
    const FString& Payload,
    int32 Depth,
    bool bCompact)
{
    UOntoTwinRuntimeDockButton* Button =
        WidgetTree->ConstructWidget<UOntoTwinRuntimeDockButton>(
            UOntoTwinRuntimeDockButton::StaticClass(), Name);
    Button->Configure(this, Action, Payload, Depth);
    Button->SetAccessibleLabel(FText::FromString(Label));
    Button->SetStyle(BuildButtonStyle(bCompact ? 7.0f : 9.0f));
    UTextBlock* Text = MakeText(
        NAME_None,
        Label,
        bCompact ? DockBodyFontSize : 11.0f,
        false,
        FOntoTwinGlassTheme::PrimaryText());
    Text->SetJustification(ETextJustify::Center);
    Button->AddChild(Text);
    if (UButtonSlot* ContentSlot = Cast<UButtonSlot>(Text->Slot))
    {
        ContentSlot->SetPadding(
            bCompact ? FMargin(8.0f, 4.0f) : FMargin(11.0f, 7.0f));
    }
    return Button;
}

UOverlay* UOntoTwinRuntimeDockWidget::MakeGlassLayers(const FName Name)
{
    UOverlay* GlassLayers = WidgetTree->ConstructWidget<UOverlay>(
        UOverlay::StaticClass(), Name);
    GlassLayers->SetVisibility(ESlateVisibility::SelfHitTestInvisible);

    const FVector4 Corners(
        SurfaceRadius, SurfaceRadius, SurfaceRadius, SurfaceRadius);
    const FOntoTwinGlassDecision GlassDecision = FOntoTwinGlassRenderer::Resolve(false);
    const bool bUseHigh =
        GlassDecision.EffectiveQuality == EOntoTwinGlassQuality::High
        && GlassDecision.HighMaterial != nullptr;
    const bool bUseBalanced =
        GlassDecision.EffectiveQuality == EOntoTwinGlassQuality::Balanced;

    UImage* HighGlass = WidgetTree->ConstructWidget<UImage>(
        UImage::StaticClass(), NAME_None);
    if (bUseHigh)
    {
        FSlateRoundedBoxBrush HighBrush(FLinearColor::White, Corners);
        HighBrush.ImageType = ESlateBrushImageType::FullColor;
        HighBrush.SetResourceObject(GlassDecision.HighMaterial);
        HighGlass->SetBrush(HighBrush);
    }
    HighGlass->SetVisibility(bUseHigh
        ? ESlateVisibility::SelfHitTestInvisible
        : ESlateVisibility::Collapsed);
    UOverlaySlot* HighSlot = GlassLayers->AddChildToOverlay(HighGlass);
    HighSlot->SetHorizontalAlignment(HAlign_Fill);
    HighSlot->SetVerticalAlignment(VAlign_Fill);

    UBackgroundBlur* BalancedBlur = WidgetTree->ConstructWidget<UBackgroundBlur>(
        UBackgroundBlur::StaticClass(), NAME_None);
    BalancedBlur->SetBlurStrength(16.0f);
    BalancedBlur->SetApplyAlphaToBlur(true);
    BalancedBlur->SetCornerRadius(Corners);
    BalancedBlur->SetLowQualityFallbackBrush(FSlateRoundedBoxBrush(
        FOntoTwinGlassTheme::ScreenTint(EOntoTwinGlassQuality::Performance),
        SurfaceRadius,
        FOntoTwinGlassTheme::Rim(),
        1.0f));
    BalancedBlur->SetVisibility(bUseBalanced
        ? ESlateVisibility::SelfHitTestInvisible
        : ESlateVisibility::Collapsed);
    UOverlaySlot* BlurSlot = GlassLayers->AddChildToOverlay(BalancedBlur);
    BlurSlot->SetHorizontalAlignment(HAlign_Fill);
    BlurSlot->SetVerticalAlignment(VAlign_Fill);

    FLinearColor SurfaceTint =
        FOntoTwinGlassTheme::ScreenTint(GlassDecision.EffectiveQuality);
    FLinearColor SurfaceRim = FOntoTwinGlassTheme::Rim();
    if (FOntoTwinGlassRenderer::ShouldUseHighContrast())
    {
        SurfaceTint.A = FMath::Clamp(SurfaceTint.A + 0.12f, 0.0f, 0.96f);
        SurfaceRim.A = 0.38f;
    }
    UBorder* TintLayer = WidgetTree->ConstructWidget<UBorder>(
        UBorder::StaticClass(), NAME_None);
    TintLayer->SetBrush(FSlateRoundedBoxBrush(
        SurfaceTint, SurfaceRadius, SurfaceRim, 1.0f));
    TintLayer->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UOverlaySlot* TintSlot = GlassLayers->AddChildToOverlay(TintLayer);
    TintSlot->SetHorizontalAlignment(HAlign_Fill);
    TintSlot->SetVerticalAlignment(VAlign_Fill);

    UImage* NoiseLayer = WidgetTree->ConstructWidget<UImage>(
        UImage::StaticClass(), NAME_None);
    if (UTexture2D* Noise = FOntoTwinGlassTheme::FineNoiseTexture())
    {
        FSlateBrush NoiseBrush;
        NoiseBrush.DrawAs = ESlateBrushDrawType::Image;
        NoiseBrush.ImageSize = FVector2D(32.0f, 32.0f);
        NoiseBrush.Tiling = ESlateBrushTileType::Both;
        NoiseBrush.SetResourceObject(Noise);
        NoiseLayer->SetBrush(NoiseBrush);
    }
    const float NoiseOpacity =
        GlassDecision.EffectiveQuality == EOntoTwinGlassQuality::High ? 0.018f
        : GlassDecision.EffectiveQuality == EOntoTwinGlassQuality::Balanced ? 0.012f
        : 0.0f;
    NoiseLayer->SetRenderOpacity(NoiseOpacity);
    NoiseLayer->SetVisibility(NoiseOpacity > 0.0f
        ? ESlateVisibility::SelfHitTestInvisible
        : ESlateVisibility::Collapsed);
    UOverlaySlot* NoiseSlot = GlassLayers->AddChildToOverlay(NoiseLayer);
    NoiseSlot->SetHorizontalAlignment(HAlign_Fill);
    NoiseSlot->SetVerticalAlignment(VAlign_Fill);

    return GlassLayers;
}

void UOntoTwinRuntimeDockWidget::BuildDefaultLayout()
{
    SetIsFocusable(true);
    UCanvasPanel* Root = WidgetTree->ConstructWidget<UCanvasPanel>(
        UCanvasPanel::StaticClass(), TEXT("RuntimeDockCanvas"));
    Root->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    WidgetTree->RootWidget = Root;

    DockTrigger = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockTriggerBounds"));
    DockTrigger->SetWidthOverride(DrawerHandleHitWidth);
    DockTrigger->SetHeightOverride(DrawerHandleHitHeight);
    DockTriggerButton =
        WidgetTree->ConstructWidget<UOntoTwinRuntimeDockButton>(
            UOntoTwinRuntimeDockButton::StaticClass(), TEXT("RuntimeDockTrigger"));
    DockTriggerButton->Configure(this, EOntoTwinRuntimeDockAction::ToggleDock);
    DockTriggerButton->SetStyle(BuildDrawerHandleStyle());
    DockTriggerButton->SetAccessibleLabel(FText::FromString(TEXT("展开控制面板")));
    DockTriggerButton->SetVisibility(ESlateVisibility::Visible);

    UOverlay* TriggerOverlay = WidgetTree->ConstructWidget<UOverlay>(
        UOverlay::StaticClass(), TEXT("RuntimeDockTriggerOverlay"));
    TriggerOverlay->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    DockTrigger->AddChild(TriggerOverlay);

    USizeBox* TriggerVisualBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockTriggerVisualBounds"));
    TriggerVisualBounds->SetWidthOverride(DrawerHandleVisualWidth);
    TriggerVisualBounds->SetHeightOverride(DrawerHandleVisualHeight);
    TriggerVisualBounds->AddChild(DockTriggerButton);
    UOverlaySlot* TriggerVisualSlot =
        TriggerOverlay->AddChildToOverlay(TriggerVisualBounds);
    TriggerVisualSlot->SetHorizontalAlignment(HAlign_Center);
    TriggerVisualSlot->SetVerticalAlignment(VAlign_Center);

    USizeBox* TriggerIconBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockTriggerIconBounds"));
    TriggerIconBounds->SetWidthOverride(16.0f);
    TriggerIconBounds->SetHeightOverride(16.0f);
    DockTriggerIcon = WidgetTree->ConstructWidget<UOntoTwinRuntimeDockIconWidget>(
        UOntoTwinRuntimeDockIconWidget::StaticClass(), TEXT("RuntimeDockTriggerIcon"));
    DockTriggerIcon->SetIcon(EOntoTwinRuntimeDockIcon::DrawerUp);
    TriggerIconBounds->AddChild(DockTriggerIcon);
    DockTriggerButton->AddChild(TriggerIconBounds);
    if (UButtonSlot* HandleContentSlot = Cast<UButtonSlot>(TriggerIconBounds->Slot))
    {
        HandleContentSlot->SetPadding(FMargin(0.0f));
    }

    USizeBox* FocusRingBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockTriggerFocusBounds"));
    FocusRingBounds->SetWidthOverride(DrawerHandleHitWidth);
    FocusRingBounds->SetHeightOverride(DrawerHandleVisualHeight + 2.0f);
    DockTriggerFocusRing = WidgetTree->ConstructWidget<UBorder>(
        UBorder::StaticClass(), TEXT("RuntimeDockTriggerFocusRing"));
    DockTriggerFocusRing->SetBrush(FSlateRoundedBoxBrush(
        FLinearColor::Transparent,
        (DrawerHandleVisualHeight + 2.0f) * 0.5f,
        FLinearColor(1.0f, 1.0f, 1.0f, 0.34f),
        1.0f));
    DockTriggerFocusRing->SetVisibility(ESlateVisibility::Collapsed);
    FocusRingBounds->AddChild(DockTriggerFocusRing);
    UOverlaySlot* FocusRingSlot = TriggerOverlay->AddChildToOverlay(FocusRingBounds);
    FocusRingSlot->SetHorizontalAlignment(HAlign_Center);
    FocusRingSlot->SetVerticalAlignment(VAlign_Center);

    DockTriggerSlot = Root->AddChildToCanvas(DockTrigger);
    DockTriggerSlot->SetAnchors(FAnchors(0.5f, 1.0f));
    DockTriggerSlot->SetAlignment(FVector2D(0.5f, 1.0f));
    DockTriggerSlot->SetPosition(FVector2D::ZeroVector);
    DockTriggerSlot->SetAutoSize(true);
    DockTriggerSlot->SetZOrder(2);

    DockShell = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockFixedBounds"));
    DockShell->SetWidthOverride(CompactDockWidth);
    DockShell->SetHeightOverride(CurrentDockHeight());
    DockShellSlot = Root->AddChildToCanvas(DockShell);
    DockShellSlot->SetAnchors(FAnchors(0.5f, 1.0f));
    DockShellSlot->SetAlignment(FVector2D(0.5f, 1.0f));
    DockShellSlot->SetPosition(FVector2D::ZeroVector);
    DockShellSlot->SetAutoSize(true);
    DockShellSlot->SetZOrder(4);
    DockTriggerSlot->SetZOrder(5);

    UOverlay* GlassLayers = MakeGlassLayers(TEXT("RuntimeDockGlassLayers"));
    DockShell->AddChild(GlassLayers);

    UVerticalBox* Stack = WidgetTree->ConstructWidget<UVerticalBox>(
        UVerticalBox::StaticClass(), TEXT("RuntimeDockContentStack"));
    Stack->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UOverlaySlot* ContentLayerSlot = GlassLayers->AddChildToOverlay(Stack);
    ContentLayerSlot->SetHorizontalAlignment(HAlign_Fill);
    ContentLayerSlot->SetVerticalAlignment(VAlign_Fill);
    ContentLayerSlot->SetPadding(FMargin(14.0f, 8.0f, 14.0f, 6.0f));

    USizeBox* HeaderBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockHeaderBounds"));
    HeaderBounds->SetHeightOverride(30.0f);
    UHorizontalBox* Header = WidgetTree->ConstructWidget<UHorizontalBox>(
        UHorizontalBox::StaticClass(), TEXT("RuntimeDockHeader"));
    Header->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    HeaderBounds->AddChild(Header);
    Stack->AddChildToVerticalBox(HeaderBounds);

    USizeBox* BrandBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockBrandBounds"));
    BrandBounds->SetWidthOverride(112.0f);
    BrandBounds->AddChild(MakeText(
        TEXT("RuntimeDockTitle"), TEXT("控制面板"), 11.0f, true,
        FOntoTwinGlassTheme::PrimaryText()));
    UHorizontalBoxSlot* BrandSlot = Header->AddChildToHorizontalBox(BrandBounds);
    BrandSlot->SetVerticalAlignment(VAlign_Center);

    UBorder* NavRail = WidgetTree->ConstructWidget<UBorder>(
        UBorder::StaticClass(), TEXT("RuntimeDockNavigationRail"));
    NavRail->SetBrush(FSlateRoundedBoxBrush(
        FLinearColor(0.025f, 0.025f, 0.025f, 0.38f), 10.0f));
    NavRail->SetPadding(FMargin(2.0f));
    NavRail->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UHorizontalBox* NavRow = WidgetTree->ConstructWidget<UHorizontalBox>(
        UHorizontalBox::StaticClass(), TEXT("RuntimeDockNavigationRow"));
    NavRow->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    NavRail->SetContent(NavRow);
    UHorizontalBoxSlot* NavRailSlot = Header->AddChildToHorizontalBox(NavRail);
    NavRailSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
    NavRailSlot->SetVerticalAlignment(VAlign_Center);

    USizeBox* HomeBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockHomeBounds"));
    HomeBounds->SetWidthOverride(52.0f);
    HomeBounds->SetHeightOverride(26.0f);
    UOntoTwinRuntimeDockButton* HomeButton =
        WidgetTree->ConstructWidget<UOntoTwinRuntimeDockButton>(
            UOntoTwinRuntimeDockButton::StaticClass(), TEXT("RuntimeDockHome"));
    HomeButton->Configure(this, EOntoTwinRuntimeDockAction::Home);
    HomeButton->SetStyle(BuildTabButtonStyle(false));
    HomeButton->SetToolTipText(FText::FromString(TEXT("返回主页")));
    UTextBlock* HomeLabel = MakeText(
        TEXT("RuntimeDockHomeLabel"), TEXT("主页"), 10.0f, false,
        FOntoTwinGlassTheme::PrimaryText());
    HomeLabel->SetJustification(ETextJustify::Center);
    HomeButton->AddChild(HomeLabel);
    if (UButtonSlot* HomeContentSlot = Cast<UButtonSlot>(HomeLabel->Slot))
    {
        HomeContentSlot->SetPadding(FMargin(8.0f, 3.0f));
    }
    HomeBounds->AddChild(HomeButton);
    UHorizontalBoxSlot* HomeSlot = NavRow->AddChildToHorizontalBox(HomeBounds);
    HomeSlot->SetVerticalAlignment(VAlign_Center);
    HomeSlot->SetPadding(FMargin(0.0f, 0.0f, 3.0f, 0.0f));

    const auto AddNavSeparator = [this, NavRow]()
    {
        USizeBox* SeparatorBounds = WidgetTree->ConstructWidget<USizeBox>(
            USizeBox::StaticClass(), NAME_None);
        SeparatorBounds->SetWidthOverride(1.0f);
        SeparatorBounds->SetHeightOverride(16.0f);
        UBorder* Separator = WidgetTree->ConstructWidget<UBorder>(
            UBorder::StaticClass(), NAME_None);
        Separator->SetBrush(FSlateRoundedBoxBrush(
            FLinearColor(0.96f, 0.96f, 0.96f, 0.13f), 0.5f));
        Separator->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
        SeparatorBounds->AddChild(Separator);
        UHorizontalBoxSlot* SeparatorSlot = NavRow->AddChildToHorizontalBox(SeparatorBounds);
        SeparatorSlot->SetVerticalAlignment(VAlign_Center);
        SeparatorSlot->SetPadding(FMargin(3.0f, 0.0f));
    };
    AddNavSeparator();

    SpaceTabButton = MakeButton(
        TEXT("RuntimeDockSpaceTab"), TEXT("空间"),
        EOntoTwinRuntimeDockAction::TabSpace, FString(), INDEX_NONE, true);
    BusinessTabButton = MakeButton(
        TEXT("RuntimeDockBusinessTab"), TEXT("业务"),
        EOntoTwinRuntimeDockAction::TabBusiness, FString(), INDEX_NONE, true);
    RoamingTabButton = MakeButton(
        TEXT("RuntimeDockRoamingTab"), TEXT("漫游"),
        EOntoTwinRuntimeDockAction::TabRoaming, FString(), INDEX_NONE, true);
    EnvironmentTabButton = MakeButton(
        TEXT("RuntimeDockEnvironmentTab"), TEXT("环境"),
        EOntoTwinRuntimeDockAction::TabEnvironment, FString(), INDEX_NONE, true);
    const TArray<UOntoTwinRuntimeDockButton*> Tabs = {
        RoamingTabButton, SpaceTabButton, BusinessTabButton, EnvironmentTabButton};
    for (int32 TabIndex = 0; TabIndex < Tabs.Num(); ++TabIndex)
    {
        if (TabIndex > 0)
        {
            AddNavSeparator();
        }
        UHorizontalBoxSlot* TabSlot = NavRow->AddChildToHorizontalBox(Tabs[TabIndex]);
        TabSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
        TabSlot->SetVerticalAlignment(VAlign_Center);
        TabSlot->SetPadding(FMargin(2.0f, 0.0f));
    }

    AddNavSeparator();
    USizeBox* SceneEditBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockSceneEditBounds"));
    SceneEditBounds->SetWidthOverride(52.0f);
    SceneEditBounds->SetHeightOverride(26.0f);
    SceneEditButton = WidgetTree->ConstructWidget<UOntoTwinRuntimeDockButton>(
        UOntoTwinRuntimeDockButton::StaticClass(), TEXT("RuntimeDockSceneEdit"));
    SceneEditButton->Configure(this, EOntoTwinRuntimeDockAction::ToggleRuntimeEditor);
    SceneEditButton->SetStyle(BuildTabButtonStyle(false));
    SceneEditButton->SetToolTipText(FText::FromString(TEXT("进入场景编辑（F10）")));
    SceneEditButton->SetAccessibleLabel(FText::FromString(TEXT("进入场景编辑，快捷键 F10")));
    UTextBlock* SceneEditLabel = MakeText(
        TEXT("RuntimeDockSceneEditLabel"), TEXT("编辑"), 10.0f, false,
        FOntoTwinGlassTheme::PrimaryText());
    SceneEditLabel->SetJustification(ETextJustify::Center);
    SceneEditButton->AddChild(SceneEditLabel);
    if (UButtonSlot* SceneEditContentSlot = Cast<UButtonSlot>(SceneEditLabel->Slot))
    {
        SceneEditContentSlot->SetPadding(FMargin(8.0f, 3.0f));
    }
    SceneEditBounds->AddChild(SceneEditButton);
    UHorizontalBoxSlot* SceneEditSlot =
        NavRow->AddChildToHorizontalBox(SceneEditBounds);
    SceneEditSlot->SetVerticalAlignment(VAlign_Center);
    SceneEditSlot->SetPadding(FMargin(2.0f, 0.0f));

    USizeBox* ExitBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockExitBounds"));
    ExitBounds->SetWidthOverride(ExitButtonWidth);
    ExitBounds->SetHeightOverride(ExitButtonHeight);
    ExitAppButton = WidgetTree->ConstructWidget<UOntoTwinRuntimeDockButton>(
        UOntoTwinRuntimeDockButton::StaticClass(), TEXT("RuntimeDockExitApp"));
    ExitAppButton->Configure(this, EOntoTwinRuntimeDockAction::RequestExit);
    ExitAppButton->SetStyle(BuildExitButtonStyle());
    ExitAppButton->SetAccessibleLabel(FText::FromString(TEXT("退出程序")));
    UTextBlock* ExitLabel = MakeText(
        TEXT("RuntimeDockExitLabel"), TEXT("退出"), 10.0f, false,
        FOntoTwinGlassTheme::PrimaryText());
    ExitLabel->SetJustification(ETextJustify::Center);
    ExitAppButton->AddChild(ExitLabel);
    if (UButtonSlot* ExitButtonSlot = Cast<UButtonSlot>(ExitLabel->Slot))
    {
        ExitButtonSlot->SetHorizontalAlignment(HAlign_Center);
        ExitButtonSlot->SetVerticalAlignment(VAlign_Center);
        ExitButtonSlot->SetPadding(FMargin(8.0f, 3.0f));
    }
    ExitBounds->AddChild(ExitAppButton);
    UHorizontalBoxSlot* ExitSlot = Header->AddChildToHorizontalBox(ExitBounds);
    ExitSlot->SetVerticalAlignment(VAlign_Center);
    ExitSlot->SetPadding(FMargin(8.0f, 0.0f, 0.0f, 0.0f));

    ContentBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockAdaptiveContentBounds"));
    ContentBounds->SetHeightOverride(CurrentContentHeight);
    ContentSwitcher = WidgetTree->ConstructWidget<UWidgetSwitcher>(
        UWidgetSwitcher::StaticClass(), TEXT("RuntimeDockContentSwitcher"));
    ContentBounds->AddChild(ContentSwitcher);
    UVerticalBoxSlot* SwitcherSlot = Stack->AddChildToVerticalBox(ContentBounds);
    SwitcherSlot->SetPadding(FMargin(0.0f, 4.0f, 0.0f, 0.0f));

    TabContentWrappers.Reset();
    BuildRoamingPanel();
    BuildSpacePanel();
    BuildBusinessPanel();
    BuildEnvironmentPanel();
    BuildExitConfirmOverlay(Root);

    SetActiveTab(0);
    DockShell->SetVisibility(ESlateVisibility::Collapsed);
    DockTrigger->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
}

void UOntoTwinRuntimeDockWidget::BuildExitConfirmOverlay(UCanvasPanel* Root)
{
    if (!Root) return;

    ExitConfirmOverlay = WidgetTree->ConstructWidget<UOverlay>(
        UOverlay::StaticClass(), TEXT("RuntimeDockExitConfirmOverlay"));
    ExitConfirmOverlay->SetVisibility(ESlateVisibility::Collapsed);
    UCanvasPanelSlot* OverlaySlot = Root->AddChildToCanvas(ExitConfirmOverlay);
    OverlaySlot->SetAnchors(FAnchors(0.0f, 0.0f, 1.0f, 1.0f));
    OverlaySlot->SetOffsets(FMargin(0.0f));
    OverlaySlot->SetZOrder(20);

    UOntoTwinRuntimeDockButton* Backdrop =
        WidgetTree->ConstructWidget<UOntoTwinRuntimeDockButton>(
            UOntoTwinRuntimeDockButton::StaticClass(), TEXT("RuntimeDockExitConfirmBackdrop"));
    Backdrop->Configure(this, EOntoTwinRuntimeDockAction::CancelExit);
    Backdrop->SetStyle(BuildBackdropScrimStyle());
    Backdrop->InitIsFocusable(false);
    UOverlaySlot* BackdropSlot = ExitConfirmOverlay->AddChildToOverlay(Backdrop);
    BackdropSlot->SetHorizontalAlignment(HAlign_Fill);
    BackdropSlot->SetVerticalAlignment(VAlign_Fill);

    USizeBox* CardBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockExitConfirmCardBounds"));
    CardBounds->SetWidthOverride(ExitConfirmCardWidth);
    UOverlaySlot* CardSlot = ExitConfirmOverlay->AddChildToOverlay(CardBounds);
    CardSlot->SetHorizontalAlignment(HAlign_Center);
    CardSlot->SetVerticalAlignment(VAlign_Center);

    UOverlay* CardGlass = MakeGlassLayers(TEXT("RuntimeDockExitConfirmGlass"));
    CardBounds->AddChild(CardGlass);

    // Opaque hit-blocker on the card surface keeps accidental clicks inside the
    // dialog from falling through to the scrim behind it.
    UBorder* CardHitSurface = WidgetTree->ConstructWidget<UBorder>(
        UBorder::StaticClass(), TEXT("RuntimeDockExitConfirmSurface"));
    CardHitSurface->SetBrushColor(FLinearColor::Transparent);
    CardHitSurface->SetPadding(FMargin(20.0f, 16.0f, 20.0f, 16.0f));
    CardHitSurface->SetVisibility(ESlateVisibility::Visible);
    UOverlaySlot* SurfaceSlot = CardGlass->AddChildToOverlay(CardHitSurface);
    SurfaceSlot->SetHorizontalAlignment(HAlign_Fill);
    SurfaceSlot->SetVerticalAlignment(VAlign_Fill);

    UVerticalBox* CardStack = WidgetTree->ConstructWidget<UVerticalBox>(
        UVerticalBox::StaticClass(), TEXT("RuntimeDockExitConfirmStack"));
    CardStack->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    CardHitSurface->SetContent(CardStack);

    UTextBlock* TitleText = MakeText(
        TEXT("RuntimeDockExitConfirmTitle"), TEXT("确认退出程序？"), 12.0f, true,
        FOntoTwinGlassTheme::PrimaryText());
    CardStack->AddChildToVerticalBox(TitleText);

    UTextBlock* BodyText = MakeText(
        TEXT("RuntimeDockExitConfirmBody"),
        TEXT("退出后将关闭当前运行窗口，按 Esc 可取消。"),
        9.5f, false, FOntoTwinGlassTheme::SecondaryText());
    BodyText->SetAutoWrapText(true);
    UVerticalBoxSlot* BodySlot = CardStack->AddChildToVerticalBox(BodyText);
    BodySlot->SetPadding(FMargin(0.0f, 8.0f, 0.0f, 0.0f));

    UHorizontalBox* ActionRow = WidgetTree->ConstructWidget<UHorizontalBox>(
        UHorizontalBox::StaticClass(), TEXT("RuntimeDockExitConfirmActions"));
    ActionRow->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UVerticalBoxSlot* ActionRowSlot = CardStack->AddChildToVerticalBox(ActionRow);
    ActionRowSlot->SetHorizontalAlignment(HAlign_Right);
    ActionRowSlot->SetPadding(FMargin(0.0f, 14.0f, 0.0f, 0.0f));

    USizeBox* CancelBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), NAME_None);
    CancelBounds->SetWidthOverride(80.0f);
    CancelBounds->SetHeightOverride(30.0f);
    ExitCancelButton = WidgetTree->ConstructWidget<UOntoTwinRuntimeDockButton>(
        UOntoTwinRuntimeDockButton::StaticClass(), TEXT("RuntimeDockExitCancel"));
    ExitCancelButton->Configure(this, EOntoTwinRuntimeDockAction::CancelExit);
    ExitCancelButton->SetStyle(BuildButtonStyle(8.0f)
        .SetNormalPadding(FMargin(0.0f))
        .SetPressedPadding(FMargin(0.0f)));
    ExitCancelButton->SetAccessibleLabel(FText::FromString(TEXT("取消退出")));
    UTextBlock* CancelLabel = MakeText(
        NAME_None, TEXT("取消"), 10.0f, false, FOntoTwinGlassTheme::PrimaryText());
    CancelLabel->SetJustification(ETextJustify::Center);
    ExitCancelButton->AddChild(CancelLabel);
    if (UButtonSlot* CancelContentSlot = Cast<UButtonSlot>(CancelLabel->Slot))
    {
        CancelContentSlot->SetHorizontalAlignment(HAlign_Center);
        CancelContentSlot->SetVerticalAlignment(VAlign_Center);
        CancelContentSlot->SetPadding(FMargin(0.0f));
    }
    CancelBounds->AddChild(ExitCancelButton);
    ActionRow->AddChildToHorizontalBox(CancelBounds);

    USizeBox* ConfirmBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), NAME_None);
    ConfirmBounds->SetWidthOverride(92.0f);
    ConfirmBounds->SetHeightOverride(30.0f);
    ExitConfirmButton = WidgetTree->ConstructWidget<UOntoTwinRuntimeDockButton>(
        UOntoTwinRuntimeDockButton::StaticClass(), TEXT("RuntimeDockExitConfirm"));
    ExitConfirmButton->Configure(this, EOntoTwinRuntimeDockAction::ConfirmExit);
    ExitConfirmButton->SetStyle(BuildDangerConfirmButtonStyle(8.0f));
    ExitConfirmButton->SetAccessibleLabel(FText::FromString(TEXT("确认退出程序")));
    UTextBlock* ConfirmLabel = MakeText(
        NAME_None, TEXT("确认退出"), 10.0f, true, FOntoTwinGlassTheme::PrimaryText());
    ConfirmLabel->SetJustification(ETextJustify::Center);
    ExitConfirmButton->AddChild(ConfirmLabel);
    if (UButtonSlot* ConfirmContentSlot = Cast<UButtonSlot>(ConfirmLabel->Slot))
    {
        ConfirmContentSlot->SetHorizontalAlignment(HAlign_Center);
        ConfirmContentSlot->SetVerticalAlignment(VAlign_Center);
        ConfirmContentSlot->SetPadding(FMargin(0.0f));
    }
    ConfirmBounds->AddChild(ExitConfirmButton);
    UHorizontalBoxSlot* ConfirmSlot = ActionRow->AddChildToHorizontalBox(ConfirmBounds);
    ConfirmSlot->SetPadding(FMargin(8.0f, 0.0f, 0.0f, 0.0f));
}

USizeBox* UOntoTwinRuntimeDockWidget::WrapSpaceControl(UWidget* Control)
{
    USizeBox* Bounds = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), NAME_None);
    Bounds->SetHeightOverride(SpaceControlHeight);
    Bounds->SetMinDesiredWidth(SpaceControlHeight);
    Bounds->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    Bounds->AddChild(Control);
    return Bounds;
}

void UOntoTwinSpaceComboBox::Configure(UOntoTwinRuntimeDockWidget* InOwner, const int32 InDepth)
{
    DockOwner = InOwner;
    Depth = InDepth;
}

TSharedRef<SWidget> UOntoTwinSpaceComboBox::RebuildWidget()
{
    TSharedRef<SWidget> Widget = Super::RebuildWidget();
    MyComboBox->SetMenuPlacement(MenuPlacement_AboveAnchor);
    return Widget;
}

void UOntoTwinSpaceComboBox::CloseMenu()
{
    if (MyComboBox.IsValid()) MyComboBox->SetIsOpen(false);
}

TSharedRef<SWidget> UOntoTwinSpaceComboBox::HandleGenerateWidget(TSharedPtr<FString> Item) const
{
    return SNew(SBox).MinDesiredHeight(32.0f).VAlign(VAlign_Center)
    [
        SNew(STextBlock)
        .Text(FText::FromString(Item.IsValid() ? *Item : TEXT("请选择")))
        .Font(FOntoTwinGlassTheme::Font(DockBodyFontSize, false))
        .ColorAndOpacity(FOntoTwinGlassTheme::PrimaryText())
        .OverflowPolicy(ETextOverflowPolicy::Ellipsis)
    ];
}

void UOntoTwinSpaceComboBox::HandleSelectionChanged(TSharedPtr<FString> Item, ESelectInfo::Type SelectionType)
{
    Super::HandleSelectionChanged(Item, SelectionType);
    if (SelectionType == ESelectInfo::Direct || !DockOwner || !Item.IsValid()) return;
    const int32 Index = FindOptionIndex(*Item);
    if (ZoneOptionIds.IsValidIndex(Index))
        DockOwner->HandleDockAction(EOntoTwinRuntimeDockAction::SelectZone, ZoneOptionIds[Index], Depth);
}

void UOntoTwinRuntimeDockWidget::BuildSpacePanel()
{
    UVerticalBox* Panel = WidgetTree->ConstructWidget<UVerticalBox>(
        UVerticalBox::StaticClass(), TEXT("RuntimeDockSpacePanel"));
    Panel->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    AddTabPanel(Panel);

    SpaceBreadcrumb = MakeText(TEXT("RuntimeDockSpaceBreadcrumb"),
        TEXT("当前位置：全部空间"), DockBodyFontSize, false, FOntoTwinGlassTheme::PrimaryText());
    SpaceBreadcrumb->SetTextOverflowPolicy(ETextOverflowPolicy::Ellipsis);
    USizeBox* Location = WrapSpaceControl(SpaceBreadcrumb);
    CastChecked<USizeBoxSlot>(SpaceBreadcrumb->Slot)->SetVerticalAlignment(VAlign_Center);
    Panel->AddChildToVerticalBox(Location);

    // 4.7 NEW-14: levels are the top tier (关卡 -> 楼栋 -> 楼层 -> 房间).
    // OPT-16: the list comes from the platform after the panel is built, so the
    // row always exists and is only shown while there is another level to go to;
    // otherwise the tab looks exactly as before.
    const UOntoTwinLevelSwitchSubsystem* Levels = UOntoTwinLevelSwitchSubsystem::Get(this);
    if (Levels)
    {
        UHorizontalBox* LevelRow = WidgetTree->ConstructWidget<UHorizontalBox>(
            UHorizontalBox::StaticClass(), TEXT("RuntimeDockLevelRow"));
        LevelRow->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
        UTextBlock* LevelLabel = MakeText(NAME_None, TEXT("关卡："),
            DockBodyFontSize, false, FOntoTwinGlassTheme::SecondaryText());
        LevelRow->AddChildToHorizontalBox(LevelLabel)->SetVerticalAlignment(VAlign_Center);
        LevelSelector = WidgetTree->ConstructWidget<UOntoTwinLevelComboBox>(
            UOntoTwinLevelComboBox::StaticClass(), TEXT("RuntimeDockLevelSelector"));
        LevelSelector->Configure(this);
        LevelSelector->SetWidgetStyle(BuildComboStyle());
        LevelSelector->SetItemStyle(BuildComboRowStyle());
        LevelSelector->SetMaxListHeight(264.0f);
        UHorizontalBoxSlot* LevelSlot = LevelRow->AddChildToHorizontalBox(WrapSpaceControl(LevelSelector));
        LevelSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
        LevelSlot->SetPadding(FMargin(8.0f, 0.0f, 0.0f, 0.0f));
        LevelRowBox = WrapSpaceControl(LevelRow);
        UVerticalBoxSlot* LevelRowSlot = Panel->AddChildToVerticalBox(LevelRowBox);
        LevelRowSlot->SetPadding(FMargin(0.0f, 8.0f, 0.0f, 0.0f));
        SeenLevelGeneration = Levels->GetStatusGeneration();
        UpdateLevelRow();
    }

    UHorizontalBox* TargetRow = WidgetTree->ConstructWidget<UHorizontalBox>(
        UHorizontalBox::StaticClass(), TEXT("RuntimeDockSpaceTargetRow"));
    TargetRow->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UTextBlock* TargetLabel = MakeText(NAME_None, TEXT("目标位置："),
        DockBodyFontSize, false, FOntoTwinGlassTheme::SecondaryText());
    TargetRow->AddChildToHorizontalBox(TargetLabel)->SetVerticalAlignment(VAlign_Center);

    SpaceSelectorsHost = WidgetTree->ConstructWidget<UHorizontalBox>(
        UHorizontalBox::StaticClass(), TEXT("RuntimeDockSpaceSelectors"));
    SpaceSelectorsHost->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UHorizontalBoxSlot* SelectorsSlot = TargetRow->AddChildToHorizontalBox(SpaceSelectorsHost);
    SelectorsSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
    SelectorsSlot->SetPadding(FMargin(8.0f, 0.0f));

    EnterSpaceButton = MakeButton(TEXT("RuntimeDockEnterSpace"), TEXT("前往位置"),
        EOntoTwinRuntimeDockAction::EnterZone, FString(), INDEX_NONE, true);
    TargetRow->AddChildToHorizontalBox(WrapSpaceControl(EnterSpaceButton));
    UVerticalBoxSlot* TargetSlot = Panel->AddChildToVerticalBox(WrapSpaceControl(TargetRow));
    TargetSlot->SetPadding(FMargin(0.0f, 8.0f, 0.0f, 0.0f));
    RefreshSpaceSelector();
}

void UOntoTwinRuntimeDockWidget::BuildBusinessPanel()
{
    UHorizontalBox* Panel = WidgetTree->ConstructWidget<UHorizontalBox>(
        UHorizontalBox::StaticClass(), TEXT("RuntimeDockBusinessPanel"));
    Panel->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    AddTabPanel(Panel, MinContentHeight);

    USizeBox* ScopeBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockBusinessScopeBounds"));
    ScopeBounds->SetWidthOverride(224.0f);
    ScopeBounds->SetClipping(EWidgetClipping::ClipToBounds);
    UBorder* ScopeCard = MakeInnerCard(
        WidgetTree,
        TEXT("RuntimeDockBusinessScopeCard"),
        FMargin(10.0f, 5.0f),
        10.0f);
    ScopeBounds->AddChild(ScopeCard);
    UVerticalBox* ScopeStack = WidgetTree->ConstructWidget<UVerticalBox>(
        UVerticalBox::StaticClass(), TEXT("RuntimeDockBusinessScopeStack"));
    ScopeStack->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    ScopeCard->SetContent(ScopeStack);
    ScopeStack->AddChildToVerticalBox(MakeText(
        TEXT("RuntimeDockBusinessScopeTitle"), TEXT("作用范围"), 10.0f, true,
        FOntoTwinGlassTheme::PrimaryText()));
    ScopeAllButton = MakeButton(
        TEXT("RuntimeDockScopeAll"), TEXT("全部空间"),
        EOntoTwinRuntimeDockAction::ScopeAll, FString(), INDEX_NONE, true);
    UVerticalBoxSlot* ScopeAllSlot = ScopeStack->AddChildToVerticalBox(ScopeAllButton);
    ScopeAllSlot->SetPadding(FMargin(0.0f, 3.0f, 0.0f, 2.0f));
    ScopeCurrentButton = MakeButton(
        TEXT("RuntimeDockScopeCurrent"), TEXT("当前空间"),
        EOntoTwinRuntimeDockAction::ScopeCurrent, FString(), INDEX_NONE, true);
    ScopeStack->AddChildToVerticalBox(ScopeCurrentButton);
    BusinessScopeText = MakeText(
        TEXT("RuntimeDockBusinessScopeText"), TEXT("当前：全部空间"), 8.0f, false,
        FOntoTwinGlassTheme::SecondaryText());
    BusinessScopeText->SetAutoWrapText(false);
    BusinessScopeText->SetTextOverflowPolicy(ETextOverflowPolicy::Ellipsis);
    UVerticalBoxSlot* ScopeTextSlot = ScopeStack->AddChildToVerticalBox(BusinessScopeText);
    ScopeTextSlot->SetPadding(FMargin(0.0f, 3.0f, 0.0f, 0.0f));
    UHorizontalBoxSlot* ScopeSlot = Panel->AddChildToHorizontalBox(ScopeBounds);
    ScopeSlot->SetPadding(FMargin(0.0f, 0.0f, 10.0f, 0.0f));

    UBorder* ListCard = MakeInnerCard(
        WidgetTree,
        TEXT("RuntimeDockBusinessListCard"),
        FMargin(10.0f, 5.0f, 8.0f, 5.0f),
        10.0f);
    UHorizontalBoxSlot* ListCardSlot = Panel->AddChildToHorizontalBox(ListCard);
    ListCardSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
    UVerticalBox* ListStack = WidgetTree->ConstructWidget<UVerticalBox>(
        UVerticalBox::StaticClass(), TEXT("RuntimeDockBusinessListStack"));
    ListStack->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    ListCard->SetContent(ListStack);

    USizeBox* HeaderRowBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockBusinessHeaderBounds"));
    HeaderRowBounds->SetHeightOverride(16.0f);
    UHorizontalBox* HeaderRow = WidgetTree->ConstructWidget<UHorizontalBox>(
        UHorizontalBox::StaticClass(), TEXT("RuntimeDockBusinessHeader"));
    HeaderRow->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    HeaderRowBounds->AddChild(HeaderRow);
    UTextBlock* ListTitle = MakeText(
        TEXT("RuntimeDockBusinessTitle"), TEXT("业务视图"), 9.5f, true,
        FOntoTwinGlassTheme::PrimaryText());
    UHorizontalBoxSlot* TitleSlot = HeaderRow->AddChildToHorizontalBox(ListTitle);
    TitleSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
    TitleSlot->SetVerticalAlignment(VAlign_Center);
    UTextBlock* ListHint = MakeText(
        TEXT("RuntimeDockBusinessHint"), TEXT("选择业务进入对应页面"),
        8.5f, false, FOntoTwinGlassTheme::MutedText());
    UHorizontalBoxSlot* HintSlot = HeaderRow->AddChildToHorizontalBox(ListHint);
    HintSlot->SetVerticalAlignment(VAlign_Center);
    UVerticalBoxSlot* HeaderRowSlot = ListStack->AddChildToVerticalBox(HeaderRowBounds);
    HeaderRowSlot->SetPadding(FMargin(0.0f, 0.0f, 0.0f, 4.0f));

    UScrollBox* ListScroll = WidgetTree->ConstructWidget<UScrollBox>(
        UScrollBox::StaticClass(), TEXT("RuntimeDockBusinessScroll"));
    ListScroll->SetScrollBarVisibility(ESlateVisibility::Visible);
    ListScroll->SetAlwaysShowScrollbar(false);
    ListScroll->SetScrollbarThickness(FVector2D(5.0f, 5.0f));
    ListScroll->SetScrollbarPadding(FMargin(4.0f, 0.0f, 0.0f, 0.0f));
    ListScroll->SetWidgetBarStyle(BuildSlimScrollBarStyle());
    UVerticalBoxSlot* ListScrollSlot = ListStack->AddChildToVerticalBox(ListScroll);
    ListScrollSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));

    BusinessList = WidgetTree->ConstructWidget<UWrapBox>(
        UWrapBox::StaticClass(), TEXT("RuntimeDockBusinessGrid"));
    BusinessList->SetOrientation(EOrientation::Orient_Horizontal);
    BusinessList->SetExplicitWrapSize(true);
    BusinessList->SetWrapSize(BusinessGridWrapWidth);
    BusinessList->SetInnerSlotPadding(FVector2D(BusinessTileGapX, BusinessTileGapY));
    BusinessList->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    ListScroll->AddChild(BusinessList);
    BuildBusinessRows();
}

void UOntoTwinRuntimeDockWidget::BuildRoamingPanel()
{
    UOverlay* Panel = WidgetTree->ConstructWidget<UOverlay>(
        UOverlay::StaticClass(), TEXT("RuntimeDockRoamingPanel"));
    Panel->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    AddTabPanel(Panel);

    RoamingControls = WidgetTree->ConstructWidget<UHorizontalBox>(
        UHorizontalBox::StaticClass(), TEXT("RuntimeDockRoamingControlDeck"));
    RoamingControls->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UOverlaySlot* ControlsOverlaySlot = Panel->AddChildToOverlay(RoamingControls);
    ControlsOverlaySlot->SetHorizontalAlignment(HAlign_Fill);
    ControlsOverlaySlot->SetVerticalAlignment(VAlign_Center);

    const auto AddSeparator = [this]()
    {
        USizeBox* SeparatorBounds = WidgetTree->ConstructWidget<USizeBox>(
            USizeBox::StaticClass(), NAME_None);
        SeparatorBounds->SetWidthOverride(1.0f);
        SeparatorBounds->SetHeightOverride(78.0f);
        UBorder* Separator = WidgetTree->ConstructWidget<UBorder>(
            UBorder::StaticClass(), NAME_None);
        Separator->SetBrush(FSlateRoundedBoxBrush(
            FLinearColor(0.96f, 0.96f, 0.96f, 0.13f), 0.5f));
        Separator->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
        SeparatorBounds->AddChild(Separator);
        UHorizontalBoxSlot* Slot = RoamingControls->AddChildToHorizontalBox(SeparatorBounds);
        Slot->SetVerticalAlignment(VAlign_Center);
        Slot->SetPadding(FMargin(SectionDividerMargin, 0.0f));
    };

    const auto MakeCommandButton = [this](
        const FName Name,
        EOntoTwinRuntimeDockIcon Icon,
        const FString& Label,
        EOntoTwinRuntimeDockAction Action,
        const FString& Tooltip)
    {
        UOntoTwinRuntimeDockButton* Button =
            WidgetTree->ConstructWidget<UOntoTwinRuntimeDockButton>(
                UOntoTwinRuntimeDockButton::StaticClass(), Name);
        Button->Configure(this, Action);
        Button->SetStyle(BuildIconButtonStyle(false));
        Button->SetToolTipText(FText::FromString(Tooltip));
        Button->SetAccessibleLabel(FText::FromString(Tooltip));
        UVerticalBox* Content = WidgetTree->ConstructWidget<UVerticalBox>(
            UVerticalBox::StaticClass(), NAME_None);
        Content->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
        USizeBox* IconBounds = WidgetTree->ConstructWidget<USizeBox>(
            USizeBox::StaticClass(), NAME_None);
        IconBounds->SetWidthOverride(18.0f);
        IconBounds->SetHeightOverride(18.0f);
        UOntoTwinRuntimeDockIconWidget* IconWidget =
            WidgetTree->ConstructWidget<UOntoTwinRuntimeDockIconWidget>(
                UOntoTwinRuntimeDockIconWidget::StaticClass(), NAME_None);
        IconWidget->SetIcon(Icon);
        IconBounds->AddChild(IconWidget);
        UVerticalBoxSlot* IconSlot = Content->AddChildToVerticalBox(IconBounds);
        IconSlot->SetHorizontalAlignment(HAlign_Center);
        USizeBox* LabelBounds = WidgetTree->ConstructWidget<USizeBox>(
            USizeBox::StaticClass(), NAME_None);
        LabelBounds->SetHeightOverride(10.0f);
        if (!Label.IsEmpty())
        {
            UTextBlock* LabelText = MakeText(
                NAME_None, Label, 8.0f, false, FOntoTwinGlassTheme::SecondaryText());
            LabelText->SetJustification(ETextJustify::Center);
            LabelBounds->AddChild(LabelText);
        }
        UVerticalBoxSlot* LabelSlot = Content->AddChildToVerticalBox(LabelBounds);
        LabelSlot->SetHorizontalAlignment(HAlign_Fill);
        LabelSlot->SetPadding(FMargin(0.0f, 1.0f, 0.0f, 0.0f));
        Button->AddChild(Content);
        if (UButtonSlot* ContentSlot = Cast<UButtonSlot>(Content->Slot))
        {
            ContentSlot->SetPadding(FMargin(5.0f, 3.0f));
        }
        return Button;
    };

    USizeBox* SessionBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockSessionBounds"));
    SessionBounds->SetWidthOverride(350.0f);
    SessionBounds->SetHeightOverride(90.0f);
    UHorizontalBox* Session = WidgetTree->ConstructWidget<UHorizontalBox>(
        UHorizontalBox::StaticClass(), TEXT("RuntimeDockSession"));
    Session->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    SessionBounds->AddChild(Session);
    UHorizontalBoxSlot* SessionSlot = RoamingControls->AddChildToHorizontalBox(SessionBounds);
    SessionSlot->SetVerticalAlignment(VAlign_Center);

    USizeBox* AvatarBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockAvatarBounds"));
    AvatarBounds->SetWidthOverride(48.0f);
    AvatarBounds->SetHeightOverride(48.0f);
    UBorder* AvatarPlate = WidgetTree->ConstructWidget<UBorder>(
        UBorder::StaticClass(), TEXT("RuntimeDockAvatarPlate"));
    AvatarPlate->SetBrush(FSlateRoundedBoxBrush(
        FLinearColor(0.96f, 0.96f, 0.96f, 0.09f), 24.0f));
    AvatarPlate->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    AvatarBounds->AddChild(AvatarPlate);
    UCanvasPanel* AvatarIcon = WidgetTree->ConstructWidget<UCanvasPanel>(
        UCanvasPanel::StaticClass(), TEXT("RuntimeDockAvatarIcon"));
    AvatarIcon->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    AvatarPlate->SetContent(AvatarIcon);
    UBorder* AvatarHead = WidgetTree->ConstructWidget<UBorder>(
        UBorder::StaticClass(), TEXT("RuntimeDockAvatarHead"));
    AvatarHead->SetBrush(FSlateRoundedBoxBrush(
        FOntoTwinGlassTheme::PrimaryText(), 6.0f));
    AvatarHead->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UCanvasPanelSlot* AvatarHeadSlot = AvatarIcon->AddChildToCanvas(AvatarHead);
    AvatarHeadSlot->SetAnchors(FAnchors(0.5f, 0.5f));
    AvatarHeadSlot->SetAlignment(FVector2D(0.5f, 0.5f));
    AvatarHeadSlot->SetPosition(FVector2D(0.0f, -7.0f));
    AvatarHeadSlot->SetSize(FVector2D(12.0f, 12.0f));
    UBorder* AvatarBody = WidgetTree->ConstructWidget<UBorder>(
        UBorder::StaticClass(), TEXT("RuntimeDockAvatarBody"));
    AvatarBody->SetBrush(FSlateRoundedBoxBrush(
        FOntoTwinGlassTheme::PrimaryText(), 9.0f));
    AvatarBody->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UCanvasPanelSlot* AvatarBodySlot = AvatarIcon->AddChildToCanvas(AvatarBody);
    AvatarBodySlot->SetAnchors(FAnchors(0.5f, 0.5f));
    AvatarBodySlot->SetAlignment(FVector2D(0.5f, 0.5f));
    AvatarBodySlot->SetPosition(FVector2D(0.0f, 9.0f));
    AvatarBodySlot->SetSize(FVector2D(25.0f, 14.0f));
    UHorizontalBoxSlot* AvatarSlot = Session->AddChildToHorizontalBox(AvatarBounds);
    AvatarSlot->SetVerticalAlignment(VAlign_Center);
    AvatarSlot->SetPadding(FMargin(0.0f, 0.0f, 12.0f, 0.0f));

    UVerticalBox* Selectors = WidgetTree->ConstructWidget<UVerticalBox>(
        UVerticalBox::StaticClass(), TEXT("RuntimeDockSessionSelectors"));
    Selectors->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UHorizontalBoxSlot* SelectorsSlot = Session->AddChildToHorizontalBox(Selectors);
    SelectorsSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
    SelectorsSlot->SetVerticalAlignment(VAlign_Fill);

    UVerticalBox* CharacterStack = WidgetTree->ConstructWidget<UVerticalBox>(
        UVerticalBox::StaticClass(), TEXT("RuntimeDockCharacterStack"));
    CharacterStack->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    CharacterStack->AddChildToVerticalBox(MakeText(
        TEXT("RuntimeDockCharacterLabel"), TEXT("人物"), 9.0f, true,
        FOntoTwinGlassTheme::MutedText()));
    CharacterSelector = WidgetTree->ConstructWidget<UComboBoxString>(
        UComboBoxString::StaticClass(), TEXT("RuntimeDockCharacterSelector"));
PRAGMA_DISABLE_DEPRECATION_WARNINGS
    CharacterSelector->ForegroundColor =
        FSlateColor(FOntoTwinGlassTheme::PrimaryText());
PRAGMA_ENABLE_DEPRECATION_WARNINGS
    CharacterSelector->SetWidgetStyle(BuildComboStyle());
    CharacterSelector->SetItemStyle(BuildComboRowStyle());
    CharacterSelector->SetContentPadding(FMargin(8.0f, 2.0f));
    CharacterSelector->SetMaxListHeight(260.0f);
    CharacterSelector->OnGenerateWidgetEvent.BindDynamic(
        this, &UOntoTwinRuntimeDockWidget::GenerateSelectorItem);
    CharacterSelector->OnSelectionChanged.AddDynamic(
        this, &UOntoTwinRuntimeDockWidget::OnCharacterSelected);
    UVerticalBoxSlot* CharacterSelectorSlot =
        CharacterStack->AddChildToVerticalBox(CharacterSelector);
    CharacterSelectorSlot->SetPadding(FMargin(0.0f, 2.0f, 0.0f, 0.0f));
    UVerticalBoxSlot* CharacterStackSlot =
        Selectors->AddChildToVerticalBox(CharacterStack);
    CharacterStackSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
    CharacterStackSlot->SetPadding(FMargin(0.0f, 0.0f, 0.0f, 2.0f));

    UVerticalBox* RouteStack = WidgetTree->ConstructWidget<UVerticalBox>(
        UVerticalBox::StaticClass(), TEXT("RuntimeDockRouteStack"));
    RouteStack->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    RouteStack->AddChildToVerticalBox(MakeText(
        TEXT("RuntimeDockRouteLabel"), TEXT("路线"), 9.0f, true,
        FOntoTwinGlassTheme::MutedText()));
    RouteSelector = WidgetTree->ConstructWidget<UComboBoxString>(
        UComboBoxString::StaticClass(), TEXT("RuntimeDockRouteSelector"));
PRAGMA_DISABLE_DEPRECATION_WARNINGS
    RouteSelector->ForegroundColor =
        FSlateColor(FOntoTwinGlassTheme::PrimaryText());
PRAGMA_ENABLE_DEPRECATION_WARNINGS
    RouteSelector->SetWidgetStyle(BuildComboStyle());
    RouteSelector->SetItemStyle(BuildComboRowStyle());
    RouteSelector->SetContentPadding(FMargin(8.0f, 2.0f));
    RouteSelector->SetMaxListHeight(260.0f);
    RouteSelector->OnGenerateWidgetEvent.BindDynamic(
        this, &UOntoTwinRuntimeDockWidget::GenerateSelectorItem);
    RouteSelector->OnSelectionChanged.AddDynamic(
        this, &UOntoTwinRuntimeDockWidget::OnRouteSelected);
    UVerticalBoxSlot* RouteSelectorSlot = RouteStack->AddChildToVerticalBox(RouteSelector);
    RouteSelectorSlot->SetPadding(FMargin(0.0f, 2.0f, 0.0f, 0.0f));
    UVerticalBoxSlot* RouteStackSlot = Selectors->AddChildToVerticalBox(RouteStack);
    RouteStackSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));

    AddSeparator();

    USizeBox* ViewBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockViewBounds"));
    ViewBounds->SetWidthOverride(254.0f);
    ViewBounds->SetHeightOverride(90.0f);
    UVerticalBox* ViewStack = WidgetTree->ConstructWidget<UVerticalBox>(
        UVerticalBox::StaticClass(), TEXT("RuntimeDockViewStack"));
    ViewStack->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    ViewBounds->AddChild(ViewStack);
    ViewStack->AddChildToVerticalBox(MakeText(
        TEXT("RuntimeDockViewLabel"), TEXT("视角"), 9.0f, true,
        FOntoTwinGlassTheme::MutedText()));
    UHorizontalBox* ViewRow = WidgetTree->ConstructWidget<UHorizontalBox>(
        UHorizontalBox::StaticClass(), TEXT("RuntimeDockViewActions"));
    ViewRow->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UVerticalBoxSlot* ViewRowSlot = ViewStack->AddChildToVerticalBox(ViewRow);
    ViewRowSlot->SetPadding(FMargin(0.0f, 7.0f, 0.0f, 0.0f));
    CameraGlobalButton = MakeCommandButton(
        TEXT("RuntimeDockCameraGlobal"), EOntoTwinRuntimeDockIcon::ViewGlobal, TEXT("全局"),
        EOntoTwinRuntimeDockAction::CameraGlobal, TEXT("上帝视角"));
    CameraShoulderButton = MakeCommandButton(
        TEXT("RuntimeDockCameraShoulder"), EOntoTwinRuntimeDockIcon::ViewShoulder, TEXT("过肩"),
        EOntoTwinRuntimeDockAction::CameraShoulder, TEXT("过肩视角"));
    CameraFirstPersonButton = MakeCommandButton(
        TEXT("RuntimeDockCameraFirst"), EOntoTwinRuntimeDockIcon::ViewFirstPerson, TEXT("第一"),
        EOntoTwinRuntimeDockAction::CameraFirstPerson, TEXT("第一人称"));
    CrosshairButton = MakeCommandButton(
        TEXT("RuntimeDockCrosshair"), EOntoTwinRuntimeDockIcon::Crosshair, TEXT("准星"),
        EOntoTwinRuntimeDockAction::ToggleCrosshair,
        TEXT("第一人称准星（默认关闭）"));
    for (UOntoTwinRuntimeDockButton* Button :
        {CameraGlobalButton, CameraShoulderButton, CameraFirstPersonButton, CrosshairButton})
    {
        USizeBox* ButtonBounds = WidgetTree->ConstructWidget<USizeBox>(
            USizeBox::StaticClass(), NAME_None);
        ButtonBounds->SetWidthOverride(54.0f);
        ButtonBounds->SetHeightOverride(58.0f);
        ButtonBounds->AddChild(Button);
        UHorizontalBoxSlot* ButtonSlot = ViewRow->AddChildToHorizontalBox(ButtonBounds);
        ButtonSlot->SetPadding(FMargin(0.0f, 0.0f, 6.0f, 0.0f));
    }
    UHorizontalBoxSlot* ViewBoundsSlot = RoamingControls->AddChildToHorizontalBox(ViewBounds);
    ViewBoundsSlot->SetVerticalAlignment(VAlign_Center);

    AddSeparator();

    QuickActionBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockActionBounds"));
    QuickActionBounds->SetWidthOverride(CompactActionWidth);
    QuickActionBounds->SetHeightOverride(90.0f);
    UVerticalBox* ActionStack = WidgetTree->ConstructWidget<UVerticalBox>(
        UVerticalBox::StaticClass(), TEXT("RuntimeDockActionStack"));
    ActionStack->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    QuickActionBounds->AddChild(ActionStack);
    ActionStack->AddChildToVerticalBox(MakeText(
        TEXT("RuntimeDockActionLabel"), TEXT("快捷操作"), 9.0f, true,
        FOntoTwinGlassTheme::MutedText()));
    UHorizontalBox* ActionRow = WidgetTree->ConstructWidget<UHorizontalBox>(
        UHorizontalBox::StaticClass(), TEXT("RuntimeDockActionRow"));
    ActionRow->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UVerticalBoxSlot* ActionRowSlot = ActionStack->AddChildToVerticalBox(ActionRow);
    ActionRowSlot->SetPadding(FMargin(0.0f, 7.0f, 0.0f, 0.0f));
    struct FActionDef
    {
        EOntoTwinRuntimeDockIcon Icon;
        FString Label;
        FString Tooltip;
        EOntoTwinRuntimeDockAction Action;
    };
    const TArray<FActionDef> ActionDefs = {
        {EOntoTwinRuntimeDockIcon::Skin, TEXT("换肤"), TEXT("切换皮肤"), EOntoTwinRuntimeDockAction::CycleSkin},
        {EOntoTwinRuntimeDockIcon::ReturnRoute, TEXT("返回"), TEXT("返回线路"), EOntoTwinRuntimeDockAction::ResumeRoute},
        {EOntoTwinRuntimeDockIcon::RestartRoute, TEXT("重播"), TEXT("从头开始"), EOntoTwinRuntimeDockAction::RestartRoute},
        {EOntoTwinRuntimeDockIcon::ReloadCharacter, TEXT("重载"), TEXT("重载人物"), EOntoTwinRuntimeDockAction::ReloadCharacter}
    };
    for (int32 Index = 0; Index < ActionDefs.Num(); ++Index)
    {
        const FActionDef& Def = ActionDefs[Index];
        UOntoTwinRuntimeDockButton* Button = MakeCommandButton(
            NAME_None, Def.Icon, Def.Label, Def.Action, Def.Tooltip);
        USizeBox* ButtonBounds = WidgetTree->ConstructWidget<USizeBox>(
            USizeBox::StaticClass(), NAME_None);
        ButtonBounds->SetWidthOverride(54.0f);
        ButtonBounds->SetHeightOverride(58.0f);
        ButtonBounds->AddChild(Button);
        if (Def.Action == EOntoTwinRuntimeDockAction::ReloadCharacter)
        {
            ReloadCharacterBounds = ButtonBounds;
            ReloadCharacterBounds->SetVisibility(ESlateVisibility::Collapsed);
        }
        UHorizontalBoxSlot* ButtonSlot = ActionRow->AddChildToHorizontalBox(ButtonBounds);
        ButtonSlot->SetPadding(FMargin(0.0f, 0.0f, 6.0f, 0.0f));
    }
    UHorizontalBoxSlot* ActionBoundsSlot =
        RoamingControls->AddChildToHorizontalBox(QuickActionBounds);
    ActionBoundsSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
    ActionBoundsSlot->SetVerticalAlignment(VAlign_Center);

    RoamingUnavailable = WidgetTree->ConstructWidget<UVerticalBox>(
        UVerticalBox::StaticClass(), TEXT("RuntimeDockRoamingUnavailable"));
    RoamingUnavailable->SetVisibility(ESlateVisibility::Collapsed);
    RoamingUnavailable->AddChildToVerticalBox(MakeText(
        TEXT("RuntimeDockRoamingUnavailableTitle"), TEXT("尚未进入漫游模式"),
        12.0f, true, FOntoTwinGlassTheme::PrimaryText()));
    EnterRoamingButton = MakeButton(
        TEXT("RuntimeDockEnterRoaming"), TEXT("F7 进入漫游"),
        EOntoTwinRuntimeDockAction::EnterRoaming, FString(), INDEX_NONE, false);
    EnterRoamingButton->SetToolTipText(FText::FromString(TEXT("进入漫游模式（快捷键 F7）")));
    UVerticalBoxSlot* EnterRoamingSlot = RoamingUnavailable->AddChildToVerticalBox(EnterRoamingButton);
    EnterRoamingSlot->SetHorizontalAlignment(HAlign_Center);
    EnterRoamingSlot->SetPadding(FMargin(0.0f, 8.0f, 0.0f, 0.0f));
    UOverlaySlot* UnavailableSlot = Panel->AddChildToOverlay(RoamingUnavailable);
    UnavailableSlot->SetHorizontalAlignment(HAlign_Center);
    UnavailableSlot->SetVerticalAlignment(VAlign_Center);
}

void UOntoTwinRuntimeDockWidget::RefreshFromManager()
{
    if (!Manager) return;
    RefreshSpaceCatalog();
    RefreshBusinessCatalog();
    RefreshCharacterSelector();
    RefreshRouteSelector();
    UpdateBusinessScope();
    UpdateRoamingState();
    UpdateEnvironmentState();
}

void UOntoTwinRuntimeDockWidget::AddTabPanel(UWidget* Panel, const float MaxHeight)
{
    // ScrollBox -> min-height SizeBox -> panel. The SizeBox keeps short tabs at
    // the old 110 (so centred content stays centred) and is what gets measured.
    UScrollBox* Scroll = WidgetTree->ConstructWidget<UScrollBox>(UScrollBox::StaticClass(), NAME_None);
    // The bar only appears when the content really exceeds MaxContentHeight.
    Scroll->SetScrollBarVisibility(ESlateVisibility::Collapsed);
    Scroll->SetAlwaysShowScrollbar(false);
    Scroll->SetScrollbarThickness(FVector2D(3.0f, 3.0f));
    Scroll->SetConsumeMouseWheel(EConsumeMouseWheel::WhenScrollingPossible);
    USizeBox* Wrapper = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), NAME_None);
    Wrapper->SetMinDesiredHeight(MinContentHeight);
    if (MaxHeight > 0.0f) Wrapper->SetMaxDesiredHeight(MaxHeight);
    Wrapper->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    Wrapper->AddChild(Panel);
    Scroll->AddChild(Wrapper);
    ContentSwitcher->AddChild(Scroll);
    TabContentWrappers.Add(Wrapper);
    TabScrollBoxes.Add(Scroll);
}

float UOntoTwinRuntimeDockWidget::CurrentDockHeight() const
{
    return CurrentContentHeight + DockChromeHeight;
}

void UOntoTwinRuntimeDockWidget::UpdateContentHeight(const float DeltaTime)
{
    if (!ContentBounds || !TabContentWrappers.IsValidIndex(ActiveTabIndex)) return;
    const float Desired = TabContentWrappers[ActiveTabIndex]->GetDesiredSize().Y;
    if (Desired <= KINDA_SMALL_NUMBER) return;  // not measured yet (tab just shown)
    const float Target = FMath::Clamp(Desired, MinContentHeight, MaxContentHeight);
    if (UScrollBox* Scroll = TabScrollBoxes.IsValidIndex(ActiveTabIndex) ? TabScrollBoxes[ActiveTabIndex].Get() : nullptr)
    {
        const ESlateVisibility Bar = Desired > MaxContentHeight + 0.5f
            ? ESlateVisibility::Visible : ESlateVisibility::Collapsed;
        if (Scroll->GetScrollBarVisibility() != Bar) Scroll->SetScrollBarVisibility(Bar);
    }
    if (FMath::IsNearlyEqual(CurrentContentHeight, Target, 0.25f)) return;
    CurrentContentHeight = (FOntoTwinGlassRenderer::ShouldReduceMotion() || !bDockOpen)
        ? Target
        : FMath::FInterpTo(CurrentContentHeight, Target, DeltaTime, ContentHeightBlendSpeed);
    if (FMath::IsNearlyEqual(CurrentContentHeight, Target, 0.5f)) CurrentContentHeight = Target;
    ContentBounds->SetHeightOverride(CurrentContentHeight);
    if (DockShell) DockShell->SetHeightOverride(CurrentDockHeight());
    ApplyDockVisualState(DockAnimationProgress);
}

UOntoTwinEnvironmentComponent* UOntoTwinRuntimeDockWidget::GetEnvironmentComponent() const
{
    const ATwinSceneManager* Scene = Manager ? Cast<ATwinSceneManager>(Manager->GetOwner()) : nullptr;
    return Scene ? Scene->EnvironmentComponent : nullptr;
}

void UOntoTwinRuntimeDockWidget::BuildEnvironmentPanel()
{
    UVerticalBox* Panel = WidgetTree->ConstructWidget<UVerticalBox>(
        UVerticalBox::StaticClass(), TEXT("RuntimeDockEnvironmentPanel"));
    Panel->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    AddTabPanel(Panel);

    UHorizontalBox* PresetRow = WidgetTree->ConstructWidget<UHorizontalBox>(
        UHorizontalBox::StaticClass(), TEXT("RuntimeDockLightingPresetRow"));
    PresetRow->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UTextBlock* PresetLabel = MakeText(NAME_None, TEXT("灯光方案："),
        DockBodyFontSize, false, FOntoTwinGlassTheme::SecondaryText());
    UHorizontalBoxSlot* LabelSlot = PresetRow->AddChildToHorizontalBox(PresetLabel);
    LabelSlot->SetVerticalAlignment(VAlign_Center);
    LabelSlot->SetPadding(FMargin(0.0f, 0.0f, 8.0f, 0.0f));
    LightingPresetButtons.Reset();
    for (const EOntoTwinLightingPreset Preset : UOntoTwinEnvironmentComponent::AllPresets())
    {
        UOntoTwinRuntimeDockButton* Button = MakeButton(
            NAME_None, UOntoTwinEnvironmentComponent::PresetLabel(Preset),
            EOntoTwinRuntimeDockAction::SelectLightingPreset,
            UOntoTwinEnvironmentComponent::PresetId(Preset), INDEX_NONE, true);
        Button->SetToolTipText(FText::FromString(TEXT("临时切换，只在本次运行有效，不会保存")));
        UHorizontalBoxSlot* ButtonSlot = PresetRow->AddChildToHorizontalBox(Button);
        ButtonSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
        ButtonSlot->SetVerticalAlignment(VAlign_Center);
        ButtonSlot->SetPadding(FMargin(2.0f, 0.0f));
        LightingPresetButtons.Add(Button);
    }
    Panel->AddChildToVerticalBox(WrapSpaceControl(PresetRow));

    UHorizontalBox* StatusRow = WidgetTree->ConstructWidget<UHorizontalBox>(
        UHorizontalBox::StaticClass(), TEXT("RuntimeDockLightingStatusRow"));
    StatusRow->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    LightingStatusText = MakeText(TEXT("RuntimeDockLightingStatus"), TEXT("当前：关卡原样"),
        DockBodyFontSize, false, FOntoTwinGlassTheme::PrimaryText());
    LightingStatusText->SetTextOverflowPolicy(ETextOverflowPolicy::Ellipsis);
    UHorizontalBoxSlot* StatusSlot = StatusRow->AddChildToHorizontalBox(LightingStatusText);
    StatusSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
    StatusSlot->SetVerticalAlignment(VAlign_Center);
    RestoreWebLightingBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockRestoreWebLightingBounds"));
    RestoreWebLightingBounds->SetHeightOverride(30.0f);
    RestoreWebLightingBounds->AddChild(MakeButton(
        TEXT("RuntimeDockRestoreWebLighting"), TEXT("恢复后台设定"),
        EOntoTwinRuntimeDockAction::RestoreWebLighting, FString(), INDEX_NONE, true));
    RestoreWebLightingBounds->SetVisibility(ESlateVisibility::Collapsed);
    StatusRow->AddChildToHorizontalBox(RestoreWebLightingBounds)->SetVerticalAlignment(VAlign_Center);
    USizeBox* StatusBounds = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), NAME_None);
    StatusBounds->SetHeightOverride(32.0f);
    StatusBounds->AddChild(StatusRow);
    UVerticalBoxSlot* StatusRowSlot = Panel->AddChildToVerticalBox(StatusBounds);
    StatusRowSlot->SetPadding(FMargin(0.0f, 8.0f, 0.0f, 0.0f));

    LightingBakedHint = MakeText(TEXT("RuntimeDockLightingBakedHint"),
        TEXT("灯光含烘焙，部分效果不生效"), 9.0f, false, FOntoTwinGlassTheme::MutedText());
    LightingBakedHint->SetVisibility(ESlateVisibility::Collapsed);
    Panel->AddChildToVerticalBox(LightingBakedHint);

    // NEW-17 weather: same temporary-switch rules as the lighting.
    UHorizontalBox* WeatherRow = WidgetTree->ConstructWidget<UHorizontalBox>(
        UHorizontalBox::StaticClass(), TEXT("RuntimeDockWeatherRow"));
    WeatherRow->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UTextBlock* WeatherLabel = MakeText(NAME_None, TEXT("天气："),
        DockBodyFontSize, false, FOntoTwinGlassTheme::SecondaryText());
    UHorizontalBoxSlot* WeatherLabelSlot = WeatherRow->AddChildToHorizontalBox(WeatherLabel);
    WeatherLabelSlot->SetVerticalAlignment(VAlign_Center);
    WeatherLabelSlot->SetPadding(FMargin(0.0f, 0.0f, 8.0f, 0.0f));
    WeatherTypeButtons.Reset();
    for (const EOntoTwinWeatherType Type : UOntoTwinEnvironmentComponent::AllWeatherTypes())
    {
        UOntoTwinRuntimeDockButton* Button = MakeButton(
            NAME_None, UOntoTwinEnvironmentComponent::WeatherTypeLabel(Type),
            EOntoTwinRuntimeDockAction::SelectWeatherType,
            UOntoTwinEnvironmentComponent::WeatherTypeId(Type), INDEX_NONE, true);
        Button->SetToolTipText(FText::FromString(TEXT("临时切换，只在本次运行有效，不会保存")));
        UHorizontalBoxSlot* ButtonSlot = WeatherRow->AddChildToHorizontalBox(Button);
        ButtonSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
        ButtonSlot->SetVerticalAlignment(VAlign_Center);
        ButtonSlot->SetPadding(FMargin(2.0f, 0.0f));
        WeatherTypeButtons.Add(Button);
    }
    UTextBlock* IntensityLabel = MakeText(NAME_None, TEXT("强度："),
        DockBodyFontSize, false, FOntoTwinGlassTheme::SecondaryText());
    UHorizontalBoxSlot* IntensityLabelSlot = WeatherRow->AddChildToHorizontalBox(IntensityLabel);
    IntensityLabelSlot->SetVerticalAlignment(VAlign_Center);
    IntensityLabelSlot->SetPadding(FMargin(14.0f, 0.0f, 8.0f, 0.0f));
    WeatherIntensityButtons.Reset();
    for (const EOntoTwinWeatherIntensity Intensity : UOntoTwinEnvironmentComponent::AllWeatherIntensities())
    {
        UOntoTwinRuntimeDockButton* Button = MakeButton(
            NAME_None, UOntoTwinEnvironmentComponent::WeatherIntensityLabel(Intensity),
            EOntoTwinRuntimeDockAction::SelectWeatherIntensity,
            UOntoTwinEnvironmentComponent::WeatherIntensityId(Intensity), INDEX_NONE, true);
        Button->SetToolTipText(FText::FromString(TEXT("临时切换，只在本次运行有效，不会保存")));
        UHorizontalBoxSlot* ButtonSlot = WeatherRow->AddChildToHorizontalBox(Button);
        ButtonSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
        ButtonSlot->SetVerticalAlignment(VAlign_Center);
        ButtonSlot->SetPadding(FMargin(2.0f, 0.0f));
        WeatherIntensityButtons.Add(Button);
    }
    UVerticalBoxSlot* WeatherRowSlot = Panel->AddChildToVerticalBox(WrapSpaceControl(WeatherRow));
    WeatherRowSlot->SetPadding(FMargin(0.0f, 8.0f, 0.0f, 0.0f));

    UHorizontalBox* WeatherStatusRow = WidgetTree->ConstructWidget<UHorizontalBox>(
        UHorizontalBox::StaticClass(), TEXT("RuntimeDockWeatherStatusRow"));
    WeatherStatusRow->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    WeatherStatusText = MakeText(TEXT("RuntimeDockWeatherStatus"), TEXT("当前：晴"),
        DockBodyFontSize, false, FOntoTwinGlassTheme::PrimaryText());
    WeatherStatusText->SetTextOverflowPolicy(ETextOverflowPolicy::Ellipsis);
    UHorizontalBoxSlot* WeatherStatusSlot = WeatherStatusRow->AddChildToHorizontalBox(WeatherStatusText);
    WeatherStatusSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
    WeatherStatusSlot->SetVerticalAlignment(VAlign_Center);
    RestoreWebWeatherBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("RuntimeDockRestoreWebWeatherBounds"));
    RestoreWebWeatherBounds->SetHeightOverride(30.0f);
    RestoreWebWeatherBounds->AddChild(MakeButton(
        TEXT("RuntimeDockRestoreWebWeather"), TEXT("恢复后台设定"),
        EOntoTwinRuntimeDockAction::RestoreWebWeather, FString(), INDEX_NONE, true));
    RestoreWebWeatherBounds->SetVisibility(ESlateVisibility::Collapsed);
    WeatherStatusRow->AddChildToHorizontalBox(RestoreWebWeatherBounds)->SetVerticalAlignment(VAlign_Center);
    USizeBox* WeatherStatusBounds = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), NAME_None);
    WeatherStatusBounds->SetHeightOverride(32.0f);
    WeatherStatusBounds->AddChild(WeatherStatusRow);
    UVerticalBoxSlot* WeatherStatusRowSlot = Panel->AddChildToVerticalBox(WeatherStatusBounds);
    WeatherStatusRowSlot->SetPadding(FMargin(0.0f, 8.0f, 0.0f, 0.0f));
    UpdateEnvironmentState();
}

void UOntoTwinRuntimeDockWidget::UpdateEnvironmentState()
{
    if (!LightingStatusText) return;
    const UOntoTwinEnvironmentComponent* Environment = GetEnvironmentComponent();
    const EOntoTwinLightingPreset Effective = Environment
        ? Environment->GetEffectivePreset() : EOntoTwinLightingPreset::LevelDefault;
    const TArray<EOntoTwinLightingPreset>& Presets = UOntoTwinEnvironmentComponent::AllPresets();
    for (int32 Index = 0; Index < LightingPresetButtons.Num(); ++Index)
    {
        UOntoTwinRuntimeDockButton* Button = LightingPresetButtons[Index];
        if (!Button) continue;
        const bool bActive = Presets.IsValidIndex(Index) && Presets[Index] == Effective;
        Button->SetStyle(bActive ? BuildSelectedButtonStyle(7.0f) : BuildButtonStyle(7.0f));
        Button->SetIsEnabled(Environment != nullptr);
    }
    FString Status;
    if (!Environment)
    {
        Status = TEXT("当前场景没有环境组件，无法切换灯光");
    }
    else if (Environment->IsTemporary())
    {
        Status = Environment->HasWebSettings()
            ? FString::Printf(TEXT("临时：%s（后台设定为：%s）"),
                *UOntoTwinEnvironmentComponent::PresetLabel(Effective),
                *UOntoTwinEnvironmentComponent::PresetLabel(Environment->GetWebPreset()))
            : FString::Printf(TEXT("临时：%s（未连接后台设定，恢复后回到关卡原样）"),
                *UOntoTwinEnvironmentComponent::PresetLabel(Effective));
    }
    else
    {
        Status = FString::Printf(TEXT("当前：%s%s"),
            *UOntoTwinEnvironmentComponent::PresetLabel(Effective),
            Environment->HasWebSettings() ? TEXT("（后台设定）") : TEXT(""));
    }
    LightingStatusText->SetText(FText::FromString(Status));
    if (RestoreWebLightingBounds)
    {
        RestoreWebLightingBounds->SetVisibility(Environment && Environment->IsTemporary()
            ? ESlateVisibility::SelfHitTestInvisible : ESlateVisibility::Collapsed);
    }
    if (LightingBakedHint)
    {
        LightingBakedHint->SetVisibility(Environment && Environment->HasBakedLighting()
            ? ESlateVisibility::SelfHitTestInvisible : ESlateVisibility::Collapsed);
    }
    UpdateWeatherState(Environment);
}

void UOntoTwinRuntimeDockWidget::UpdateWeatherState(const UOntoTwinEnvironmentComponent* Environment)
{
    if (!WeatherStatusText) return;
    const bool bAvailable = Environment && Environment->IsWeatherAvailable();
    const FOntoTwinWeatherSettings Effective = Environment ? Environment->GetEffectiveWeather() : FOntoTwinWeatherSettings();
    const TArray<EOntoTwinWeatherType>& Types = UOntoTwinEnvironmentComponent::AllWeatherTypes();
    for (int32 Index = 0; Index < WeatherTypeButtons.Num(); ++Index)
    {
        UOntoTwinRuntimeDockButton* Button = WeatherTypeButtons[Index];
        if (!Button) continue;
        const bool bActive = bAvailable && Types.IsValidIndex(Index) && Types[Index] == Effective.Type;
        Button->SetStyle(bActive ? BuildSelectedButtonStyle(7.0f) : BuildButtonStyle(7.0f));
        Button->SetIsEnabled(bAvailable);
    }
    // Clear weather has no strength.
    const bool bHasStrength = bAvailable && Effective.Type != EOntoTwinWeatherType::Clear;
    const TArray<EOntoTwinWeatherIntensity>& Intensities = UOntoTwinEnvironmentComponent::AllWeatherIntensities();
    for (int32 Index = 0; Index < WeatherIntensityButtons.Num(); ++Index)
    {
        UOntoTwinRuntimeDockButton* Button = WeatherIntensityButtons[Index];
        if (!Button) continue;
        const bool bActive = bHasStrength && Intensities.IsValidIndex(Index) && Intensities[Index] == Effective.Intensity;
        Button->SetStyle(bActive ? BuildSelectedButtonStyle(7.0f) : BuildButtonStyle(7.0f));
        Button->SetIsEnabled(bHasStrength);
    }
    FString Status;
    if (!Environment)
    {
        Status = TEXT("当前场景没有环境组件，无法切换天气");
    }
    else if (!bAvailable)
    {
        Status = TEXT("本工程未安装天气插件");
    }
    else if (Environment->IsWeatherTemporary())
    {
        Status = Environment->HasWebWeather()
            ? FString::Printf(TEXT("天气临时：%s（后台设定为：%s）"),
                *UOntoTwinEnvironmentComponent::WeatherLabel(Effective),
                *UOntoTwinEnvironmentComponent::WeatherLabel(Environment->GetWebWeather()))
            : FString::Printf(TEXT("天气临时：%s（未连接后台设定，恢复后回到晴）"),
                *UOntoTwinEnvironmentComponent::WeatherLabel(Effective));
    }
    else
    {
        Status = FString::Printf(TEXT("天气当前：%s%s"),
            *UOntoTwinEnvironmentComponent::WeatherLabel(Effective),
            Environment->HasWebWeather() ? TEXT("（后台设定）") : TEXT(""));
    }
    WeatherStatusText->SetText(FText::FromString(Status));
    WeatherStatusText->SetColorAndOpacity(FSlateColor(bAvailable
        ? FOntoTwinGlassTheme::PrimaryText() : FOntoTwinGlassTheme::MutedText()));
    if (RestoreWebWeatherBounds)
    {
        RestoreWebWeatherBounds->SetVisibility(bAvailable && Environment->IsWeatherTemporary()
            ? ESlateVisibility::SelfHitTestInvisible : ESlateVisibility::Collapsed);
    }
}



void UOntoTwinRuntimeDockWidget::NativeTick(
    const FGeometry& MyGeometry,
    const float InDeltaTime)
{
    Super::NativeTick(MyGeometry, InDeltaTime);
    SpaceRefreshElapsed += FMath::Max(0.0f, InDeltaTime);
    if (bDockOpen && SpaceRefreshElapsed >= 0.5f)
    {
        SpaceRefreshElapsed = 0.0f;
        RefreshSpaceCatalog();
    }
    if (bSpaceSelectorsDirty)
    {
        bSpaceSelectorsDirty = false;
        RefreshSpaceSelector();
    }
    if (const UOntoTwinLevelSwitchSubsystem* Levels = UOntoTwinLevelSwitchSubsystem::Get(this);
        Levels && Levels->GetStatusGeneration() != SeenLevelGeneration)
    {
        // OPT-16: the platform list changed (arrived, refreshed, a level added or
        // left out). Never rebuild under an open menu: that would close it.
        if (!LevelSelector || !LevelSelector->IsOpen())
        {
            SeenLevelGeneration = Levels->GetStatusGeneration();
            UpdateLevelRow();
        }
    }
    if (bLevelSelectorDirty)
    {
        // A dialog may keep the user on this level: show the current level again.
        bLevelSelectorDirty = false;
        RefreshLevelSelector();
    }
    EnvironmentRefreshElapsed += FMath::Max(0.0f, InDeltaTime);
    if (bDockOpen && ActiveTabIndex == 3 && EnvironmentRefreshElapsed >= 0.5f)
    {
        // The web may change the lighting (and cancel a temporary preset) at any time.
        EnvironmentRefreshElapsed = 0.0f;
        UpdateEnvironmentState();
    }
    UpdateContentHeight(InDeltaTime);

    if (bDockAnimationActive)
    {
        const float DeltaTime = FMath::Max(0.0f, InDeltaTime);
        if (FOntoTwinGlassRenderer::ShouldReduceMotion())
        {
            DockAnimationDuration = FMath::Min(
                DockAnimationDuration,
                DrawerReduceMotionDuration);
        }
        DockAnimationElapsed += DeltaTime;
        const float Alpha = DockAnimationDuration > KINDA_SMALL_NUMBER
            ? FMath::Clamp(
                DockAnimationElapsed / DockAnimationDuration,
                0.0f,
                1.0f)
            : 1.0f;
        const float EasedAlpha = FMath::InterpEaseOut(
            0.0f,
            1.0f,
            Alpha,
            2.0f);
        DockAnimationProgress = FMath::Lerp(
            DockAnimationStartProgress,
            DockAnimationTargetProgress,
            EasedAlpha);
        ApplyDockVisualState(DockAnimationProgress);

        if (Alpha >= 1.0f)
        {
            bDockAnimationActive = false;
            DockAnimationProgress = DockAnimationTargetProgress;
            ApplyDockVisualState(DockAnimationProgress);
            if (!bDockOpen && DockShell)
            {
                DockShell->SetVisibility(ESlateVisibility::Collapsed);
            }
        }
    }

    if (bExitConfirmOpen)
    {
        if (APlayerController* OwningPC = GetOwningPlayer())
        {
            if (OwningPC->WasInputKeyJustPressed(EKeys::Escape))
            {
                SetExitConfirmOpen(false);
            }
        }
    }

    UpdateDockTriggerFocusVisual();
}

FReply UOntoTwinRuntimeDockWidget::NativeOnPreviewKeyDown(
    const FGeometry& InGeometry,
    const FKeyEvent& InKeyEvent)
{
    if (bExitConfirmOpen && InKeyEvent.GetKey() == EKeys::Escape)
    {
        SetExitConfirmOpen(false);
        return FReply::Handled();
    }
    return Super::NativeOnPreviewKeyDown(InGeometry, InKeyEvent);
}

FReply UOntoTwinRuntimeDockWidget::NativeOnKeyDown(
    const FGeometry& InGeometry,
    const FKeyEvent& InKeyEvent)
{
    if (bExitConfirmOpen && InKeyEvent.GetKey() == EKeys::Escape)
    {
        SetExitConfirmOpen(false);
        return FReply::Handled();
    }
    return Super::NativeOnKeyDown(InGeometry, InKeyEvent);
}

void UOntoTwinRuntimeDockWidget::ApplyDockVisualState(const float OpenProgress)
{
    const float Progress = FMath::Clamp(OpenProgress, 0.0f, 1.0f);
    const float HitVerticalPadding =
        (DrawerHandleHitHeight - DrawerHandleVisualHeight) * 0.5f;
    // Keep the complete 48px hit target inside the bottom safe area. The
    // visual capsule therefore sits 9px above that minimum inset.
    const float CollapsedPositionY = -DrawerHandleBottomSafeInset;
    const float ExpandedPositionY =
        -CurrentDockHeight() + DrawerHandleTopOverlap + HitVerticalPadding;

    if (DockShellSlot)
    {
        DockShellSlot->SetPosition(FVector2D(
            0.0f,
            CurrentDockHeight() * (1.0f - Progress)));
    }
    if (DockTriggerSlot)
    {
        DockTriggerSlot->SetPosition(FVector2D(
            0.0f,
            FMath::Lerp(CollapsedPositionY, ExpandedPositionY, Progress)));
    }
    if (DockShell && Progress > KINDA_SMALL_NUMBER
        && DockShell->GetVisibility() == ESlateVisibility::Collapsed)
    {
        DockShell->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    }
}

void UOntoTwinRuntimeDockWidget::UpdateDockTriggerAccessibility()
{
    if (!DockTriggerButton)
    {
        return;
    }

    const FText AccessibleLabel = FText::FromString(
        bDockOpen ? TEXT("收起控制面板") : TEXT("展开控制面板"));
    DockTriggerButton->SetAccessibleLabel(AccessibleLabel);
}

void UOntoTwinRuntimeDockWidget::UpdateDockTriggerFocusVisual()
{
    if (!DockTriggerFocusRing || !DockTriggerButton)
    {
        return;
    }

    const bool bFocused = DockTriggerButton->HasKeyboardFocus();
    if (bFocused == bDrawerFocusVisible)
    {
        return;
    }

    bDrawerFocusVisible = bFocused;
    DockTriggerFocusRing->SetVisibility(
        bFocused
            ? ESlateVisibility::SelfHitTestInvisible
            : ESlateVisibility::Collapsed);
}

void UOntoTwinRuntimeDockWidget::SetDockOpen(bool bOpen)
{
    const float TargetProgress = bOpen ? 1.0f : 0.0f;
    const bool bSameTarget = FMath::IsNearlyEqual(
        DockAnimationTargetProgress,
        TargetProgress);
    bDockOpen = bOpen;
    if (!bOpen)
    {
        SetExitConfirmOpen(false);
        for (UOntoTwinSpaceComboBox* Selector : SpaceSelectors) Selector->CloseMenu();
    }
    if (bOpen)
    {
        RefreshFromManager();
    }
    UpdateDockTriggerAccessibility();

    if (bSameTarget && bDockAnimationActive)
    {
        return;
    }

    if (bSameTarget && !bDockAnimationActive)
    {
        DockAnimationProgress = TargetProgress;
        ApplyDockVisualState(DockAnimationProgress);
        if (!bOpen && DockShell)
        {
            DockShell->SetVisibility(ESlateVisibility::Collapsed);
        }
        return;
    }

    DockAnimationStartProgress = DockAnimationProgress;
    DockAnimationTargetProgress = TargetProgress;
    DockAnimationElapsed = 0.0f;
    DockAnimationDuration = FOntoTwinGlassRenderer::ShouldReduceMotion()
        ? DrawerReduceMotionDuration
        : (bOpen ? DrawerOpenDuration : DrawerCloseDuration);
    bDockAnimationActive = !FMath::IsNearlyEqual(
        DockAnimationStartProgress,
        DockAnimationTargetProgress);

    if (bOpen && DockShell)
    {
        DockShell->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    }
    ApplyDockVisualState(DockAnimationProgress);

    if (!bDockAnimationActive)
    {
        if (!bOpen && DockShell)
        {
            DockShell->SetVisibility(ESlateVisibility::Collapsed);
        }
    }
    if (DockTriggerIcon)
    {
        DockTriggerIcon->SetIcon(
            bOpen
                ? EOntoTwinRuntimeDockIcon::DrawerDown
                : EOntoTwinRuntimeDockIcon::DrawerUp);
    }
    if (DockTrigger)
    {
        DockTrigger->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    }
    SetVisibility(ESlateVisibility::SelfHitTestInvisible);
}

void UOntoTwinRuntimeDockWidget::SetExitConfirmOpen(const bool bOpen)
{
    bExitConfirmOpen = bOpen;
    if (ExitConfirmOverlay)
    {
        ExitConfirmOverlay->SetVisibility(
            bOpen ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
    }
    if (bOpen)
    {
        for (UOntoTwinSpaceComboBox* Selector : SpaceSelectors) Selector->CloseMenu();
        if (ExitCancelButton)
        {
            ExitCancelButton->SetKeyboardFocus();
        }
        else
        {
            SetKeyboardFocus();
        }
    }
}

void UOntoTwinRuntimeDockWidget::SetActiveTab(int32 TabIndex)
{
    for (UOntoTwinSpaceComboBox* Selector : SpaceSelectors) Selector->CloseMenu();
    const int32 PreviousTab = ActiveTabIndex;
    ActiveTabIndex = FMath::Clamp(TabIndex, 0, 3);
    if (ContentSwitcher)
    {
        ContentSwitcher->SetActiveWidgetIndex(ActiveTabIndex);
    }
    // OPT-16: showing 「空间」 fetches the level list, so a level bound on the
    // web meanwhile shows up even while the row is hidden.
    if (ActiveTabIndex == 1 && PreviousTab != 1)
    {
        if (UOntoTwinLevelSwitchSubsystem* Levels = UOntoTwinLevelSwitchSubsystem::Get(this)) Levels->RefreshStatuses();
    }
    UpdateTabStyles();
    UpdateRoamingState();
    UpdateEnvironmentState();
}

void UOntoTwinRuntimeDockWidget::UpdateTabStyles()
{
    if (SpaceTabButton)
    {
        SpaceTabButton->SetStyle(BuildTabButtonStyle(ActiveTabIndex == 1));
    }
    if (BusinessTabButton)
    {
        BusinessTabButton->SetStyle(BuildTabButtonStyle(ActiveTabIndex == 2));
    }
    if (RoamingTabButton)
    {
        RoamingTabButton->SetStyle(BuildTabButtonStyle(ActiveTabIndex == 0));
    }
    if (EnvironmentTabButton)
    {
        EnvironmentTabButton->SetStyle(BuildTabButtonStyle(ActiveTabIndex == 3));
    }
}

void UOntoTwinRuntimeDockWidget::RefreshSpaceCatalog()
{
    if (!Manager || !SpaceSelectorsHost) return;
    TArray<FString> NextIds;
    TArray<FString> NextNames;
    TArray<FString> NextParents;
    Manager->GetAvailableWebZoneTree(NextIds, NextNames, NextParents);
    FString Signature;
    for (int32 Index = 0; Index < NextIds.Num(); ++Index)
    {
        Signature += NextIds[Index] + TEXT("|");
        Signature += NextNames.IsValidIndex(Index) ? NextNames[Index] : FString();
        Signature += TEXT("|");
        Signature += NextParents.IsValidIndex(Index) ? NextParents[Index] : FString();
        Signature += TEXT("\x1e");
    }
    if (Signature == ZoneCatalogSignature) return;
    ZoneCatalogSignature = Signature;
    ZoneIds = MoveTemp(NextIds);
    ZoneNames = MoveTemp(NextNames);
    ZoneParentIds = MoveTemp(NextParents);

    FString ExpectedParent;
    for (int32 Depth = 0; Depth < SelectedZonePath.Num(); ++Depth)
    {
        const int32 Index = ZoneIds.IndexOfByKey(SelectedZonePath[Depth]);
        const FString ActualParent = ZoneParentIds.IsValidIndex(Index)
            ? ZoneParentIds[Index] : FString();
        if (Index == INDEX_NONE || (Depth > 0 && ActualParent != ExpectedParent))
        {
            SelectedZonePath.SetNum(Depth);
            break;
        }
        ExpectedParent = SelectedZonePath[Depth];
    }
    bSpaceSelectorsDirty = true;
}

void UOntoTwinLevelComboBox::Configure(UOntoTwinRuntimeDockWidget* InOwner)
{
    DockOwner = InOwner;
}

TSharedRef<SWidget> UOntoTwinLevelComboBox::RebuildWidget()
{
    TSharedRef<SWidget> Widget = Super::RebuildWidget();
    MyComboBox->SetMenuPlacement(MenuPlacement_AboveAnchor);
    return Widget;
}

void UOntoTwinLevelComboBox::CloseMenu()
{
    if (MyComboBox.IsValid()) MyComboBox->SetIsOpen(false);
}

void UOntoTwinLevelComboBox::OpenMenu()
{
    if (MyComboBox.IsValid()) MyComboBox->SetIsOpen(true);
}

void UOntoTwinRuntimeDockWidget::DebugOpenLevelMenu()
{
    if (!LevelSelector) return;
    HandleDockAction(EOntoTwinRuntimeDockAction::OpenLevelMenu, FString(), INDEX_NONE);
    LevelSelector->OpenMenu();
}

TSharedRef<SWidget> UOntoTwinLevelComboBox::HandleGenerateWidget(TSharedPtr<FString> Item) const
{
    const int32 Index = Item.IsValid() ? FindOptionIndex(*Item) : INDEX_NONE;
    const FString Map = MapPackages.IsValidIndex(Index) ? MapPackages[Index] : FString();
    const TWeakObjectPtr<UOntoTwinRuntimeDockWidget> WeakOwner(DockOwner);
    const FString Fallback = Item.IsValid() ? *Item : FString();
    // Bound to the owner so a status answer arriving while the menu is open relabels the row.
    return SNew(SBox).MinDesiredHeight(32.0f).MinDesiredWidth(300.0f).VAlign(VAlign_Center)
    [
        SNew(STextBlock)
        .Text_Lambda([WeakOwner, Map, Fallback]()
        {
            const UOntoTwinRuntimeDockWidget* Owner = WeakOwner.Get();
            return FText::FromString(Owner && !Map.IsEmpty() ? Owner->LevelOptionLabel(Map) : Fallback);
        })
        .Font(FOntoTwinGlassTheme::Font(DockBodyFontSize, false))
        .ColorAndOpacity(FOntoTwinGlassTheme::PrimaryText())
        .OverflowPolicy(ETextOverflowPolicy::Ellipsis)
    ];
}

void UOntoTwinLevelComboBox::HandleSelectionChanged(TSharedPtr<FString> Item, ESelectInfo::Type SelectionType)
{
    Super::HandleSelectionChanged(Item, SelectionType);
    if (SelectionType == ESelectInfo::Direct || !DockOwner || !Item.IsValid()) return;
    const int32 Index = FindOptionIndex(*Item);
    if (MapPackages.IsValidIndex(Index) && !MapPackages[Index].IsEmpty())
        DockOwner->HandleDockAction(EOntoTwinRuntimeDockAction::SelectLevel, MapPackages[Index], INDEX_NONE);
}

void UOntoTwinLevelComboBox::HandleOpening()
{
    Super::HandleOpening();
    if (DockOwner) DockOwner->HandleDockAction(EOntoTwinRuntimeDockAction::OpenLevelMenu, FString(), INDEX_NONE);
}

FString UOntoTwinRuntimeDockWidget::LevelOptionLabel(const FString& MapPackage) const
{
    const UOntoTwinLevelSwitchSubsystem* Levels = UOntoTwinLevelSwitchSubsystem::Get(this);
    if (!Levels) return MapPackage;
    for (const FOntoTwinLevelOption& Option : Levels->GetOptions())
    {
        if (Option.Level.MapPackage != MapPackage) continue;
        // OPT-16: every listed level is bound; name it by its dataset.
        return Option.ProjectName.IsEmpty() ? Option.Level.DisplayName
            : Option.Level.DisplayName + TEXT("  ·  数据集：") + Option.ProjectName;
    }
    return MapPackage;
}

void UOntoTwinRuntimeDockWidget::UpdateLevelRow()
{
    const UOntoTwinLevelSwitchSubsystem* Levels = UOntoTwinLevelSwitchSubsystem::Get(this);
    bLevelRowShown = Levels && Levels->HasLevels();
    if (LevelRowBox)
    {
        // The content height follows the desired size, so the dock resizes by itself.
        LevelRowBox->SetVisibility(bLevelRowShown ? ESlateVisibility::SelfHitTestInvisible : ESlateVisibility::Collapsed);
    }
    if (bLevelRowShown) RefreshLevelSelector();
    UpdateSpaceSummary();
}

void UOntoTwinRuntimeDockWidget::RefreshLevelSelector()
{
    const UOntoTwinLevelSwitchSubsystem* Levels = UOntoTwinLevelSwitchSubsystem::Get(this);
    if (!LevelSelector || !Levels) return;
    LevelSelector->CloseMenu();
    LevelSelector->ClearOptions();
    LevelSelector->MapPackages.Reset();
    int32 SelectedIndex = INDEX_NONE;
    for (const FOntoTwinLevelOption& Option : Levels->GetOptions())
    {
        FString Name = Option.Level.DisplayName;
        const FString BaseName = Name;
        int32 Suffix = 2;
        while (LevelSelector->FindOptionIndex(Name) != INDEX_NONE)
            Name = FString::Printf(TEXT("%s (%d)"), *BaseName, Suffix++);
        LevelSelector->AddOption(Name);
        LevelSelector->MapPackages.Add(Option.Level.MapPackage);
        if (Option.bCurrent) SelectedIndex = LevelSelector->MapPackages.Num() - 1;
    }
    // A level that is not in the list (e.g. started directly) shows a prompt.
    if (SelectedIndex == INDEX_NONE)
    {
        LevelSelector->AddOption(TEXT("选择关卡"));
        LevelSelector->MapPackages.Add(FString());
        SelectedIndex = LevelSelector->MapPackages.Num() - 1;
    }
    LevelSelector->SetSelectedIndex(SelectedIndex);
}

void UOntoTwinRuntimeDockWidget::RefreshSpaceSelector()
{
    if (!SpaceSelectorsHost) return;
    // Rebuild after the selecting Slate callback has returned.
    for (UOntoTwinSpaceComboBox* Selector : SpaceSelectors) Selector->CloseMenu();
    SpaceSelectorsHost->ClearChildren();
    SpaceSelectors.Reset();
    const int32 Count = FMath::Max(3, SelectedZonePath.Num() + 1);
    FString Parent;
    for (int32 Depth = 0; Depth < Count; ++Depth)
    {
        TArray<int32> Children;
        for (int32 Index = 0; Index < ZoneIds.Num(); ++Index)
        {
            const FString CandidateParent = ZoneParentIds.IsValidIndex(Index) ? ZoneParentIds[Index] : FString();
            const bool bRoot = CandidateParent.IsEmpty() || !ZoneIds.Contains(CandidateParent);
            if ((Depth == 0 && bRoot) || (Depth > 0 && SelectedZonePath.IsValidIndex(Depth - 1)
                && CandidateParent == Parent))
                Children.Add(Index);
        }
        if (Depth >= 3 && Children.IsEmpty()) break;
        auto* Selector = WidgetTree->ConstructWidget<UOntoTwinSpaceComboBox>(
            UOntoTwinSpaceComboBox::StaticClass(), NAME_None);
        Selector->Configure(this, Depth);
        Selector->SetWidgetStyle(BuildComboStyle());
        Selector->SetItemStyle(BuildComboRowStyle());
        Selector->SetMaxListHeight(264.0f);
        const FString Prompt = Depth == 0 ? (ZoneIds.IsEmpty() ? TEXT("暂无可用空间") : TEXT("选择公司"))
            : Depth == 1 ? TEXT("选择楼层") : TEXT("选择区域");
        Selector->AddOption(Prompt);
        Selector->ZoneOptionIds.Add(FString());
        int32 SelectedIndex = 0;
        for (const int32 Index : Children)
        {
            FString Name = ZoneNames.IsValidIndex(Index) && !ZoneNames[Index].IsEmpty()
                ? ZoneNames[Index] : TEXT("未命名空间");
            const FString BaseName = Name;
            int32 Suffix = 2;
            while (Selector->FindOptionIndex(Name) != INDEX_NONE)
                Name = FString::Printf(TEXT("%s (%d)"), *BaseName, Suffix++);
            Selector->AddOption(Name);
            Selector->ZoneOptionIds.Add(ZoneIds[Index]);
            if (SelectedZonePath.IsValidIndex(Depth) && SelectedZonePath[Depth] == ZoneIds[Index])
                SelectedIndex = Selector->ZoneOptionIds.Num() - 1;
        }
        Selector->SetSelectedIndex(SelectedIndex);
        Selector->SetIsEnabled(!Children.IsEmpty());
        UHorizontalBoxSlot* SelectorSlot = SpaceSelectorsHost->AddChildToHorizontalBox(WrapSpaceControl(Selector));
        SelectorSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
        SelectorSlot->SetPadding(FMargin(0.0f, 0.0f, 8.0f, 0.0f));
        SpaceSelectors.Add(Selector);
        Parent = SelectedZonePath.IsValidIndex(Depth) ? SelectedZonePath[Depth] : FString();
    }
    UpdateSpaceSummary();
}

void UOntoTwinRuntimeDockWidget::UpdateSpaceSummary()
{
    // Browsing a target never changes the committed current location.
    FString Current = TEXT("当前位置：") + JoinPathNames(CurrentZonePath, ZoneIds, ZoneNames);
    if (LevelSelector && bLevelRowShown)
    {
        if (const UOntoTwinLevelSwitchSubsystem* Levels = UOntoTwinLevelSwitchSubsystem::Get(this))
            Current = TEXT("当前位置：") + Levels->CurrentLevelDisplayName() + TEXT("  /  ")
                + JoinPathNames(CurrentZonePath, ZoneIds, ZoneNames);
    }
    if (SpaceBreadcrumb) SpaceBreadcrumb->SetText(FText::FromString(Current));
    if (EnterSpaceButton)
    {
        EnterSpaceButton->SetIsEnabled(!SelectedZonePath.IsEmpty());
        EnterSpaceButton->SetAccessibleLabel(FText::FromString(
            SelectedZonePath.IsEmpty() ? TEXT("请先选择目标位置")
            : TEXT("前往位置：") + JoinPathNames(SelectedZonePath, ZoneIds, ZoneNames)));
    }
    UpdateBusinessScope();
}

void UOntoTwinRuntimeDockWidget::RefreshBusinessCatalog()
{
    if (!Manager || !BusinessList) return;
    TArray<FString> NextIds;
    TArray<FString> NextNames;
    TArray<int32> NextCounts;
    Manager->GetAvailableWebBusinessViewSummaries(NextIds, NextNames, NextCounts);
    ApplyBusinessCatalog(NextIds, NextNames, NextCounts);
}

void UOntoTwinRuntimeDockWidget::ApplyBusinessCatalog(
    const TArray<FString>& InIds,
    const TArray<FString>& InNames,
    const TArray<int32>& InCounts)
{
    if (!BusinessList) return;
    FString Signature;
    for (int32 Index = 0; Index < InIds.Num(); ++Index)
    {
        Signature += InIds[Index] + TEXT("|");
        Signature += InNames.IsValidIndex(Index) ? InNames[Index] : FString();
        Signature += FString::Printf(TEXT("|%d\x1e"),
            InCounts.IsValidIndex(Index) ? InCounts[Index] : 0);
    }
    if (bBusinessCatalogInitialized && Signature == BusinessCatalogSignature) return;
    bBusinessCatalogInitialized = true;
    BusinessCatalogSignature = Signature;
    BusinessIds = InIds;
    BusinessNames = InNames;
    BusinessMemberCounts = InCounts;
    BuildBusinessRows();
}

void UOntoTwinRuntimeDockWidget::BuildBusinessRows()
{
    if (!BusinessList) return;
    BusinessList->ClearChildren();
    if (BusinessIds.Num() == 0)
    {
        UTextBlock* Empty = MakeText(
            TEXT("RuntimeDockBusinessEmpty"), TEXT("暂无可用业务视图"), 9.5f, false,
            FOntoTwinGlassTheme::MutedText());
        UWrapBoxSlot* EmptySlot = BusinessList->AddChildToWrapBox(Empty);
        if (EmptySlot)
        {
            EmptySlot->SetPadding(FMargin(2.0f, 4.0f));
        }
        return;
    }
    for (int32 Index = 0; Index < BusinessIds.Num(); ++Index)
    {
        const FString Name = BusinessNames.IsValidIndex(Index) && !BusinessNames[Index].IsEmpty()
            ? BusinessNames[Index]
            : BusinessIds[Index];
        const int32 Count = BusinessMemberCounts.IsValidIndex(Index)
            ? BusinessMemberCounts[Index]
            : 0;

        USizeBox* CardBounds = WidgetTree->ConstructWidget<USizeBox>(
            USizeBox::StaticClass(), NAME_None);
        CardBounds->SetWidthOverride(BusinessTileWidth);
        CardBounds->SetHeightOverride(BusinessTileHeight);
        CardBounds->SetClipping(EWidgetClipping::ClipToBounds);
        CardBounds->SetVisibility(ESlateVisibility::SelfHitTestInvisible);

        UOntoTwinRuntimeDockButton* Button =
            WidgetTree->ConstructWidget<UOntoTwinRuntimeDockButton>(
                UOntoTwinRuntimeDockButton::StaticClass(), NAME_None);
        Button->Configure(
            this, EOntoTwinRuntimeDockAction::OpenBusiness, BusinessIds[Index]);
        Button->SetStyle(BuildBusinessCardStyle());
        Button->SetAccessibleLabel(FText::FromString(
            FString::Printf(TEXT("%s（%d 个实例）"), *Name, Count)));

        UVerticalBox* CardStack = WidgetTree->ConstructWidget<UVerticalBox>(
            UVerticalBox::StaticClass(), NAME_None);
        CardStack->SetVisibility(ESlateVisibility::SelfHitTestInvisible);

        UTextBlock* NameText = MakeText(
            NAME_None, Name, 9.5f, true, FOntoTwinGlassTheme::PrimaryText());
        NameText->SetAutoWrapText(false);
        NameText->SetTextOverflowPolicy(ETextOverflowPolicy::Ellipsis);
        UVerticalBoxSlot* NameSlot = CardStack->AddChildToVerticalBox(NameText);
        NameSlot->SetHorizontalAlignment(HAlign_Fill);

        UHorizontalBox* MetaRow = WidgetTree->ConstructWidget<UHorizontalBox>(
            UHorizontalBox::StaticClass(), NAME_None);
        MetaRow->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
        UTextBlock* CountText = MakeText(
            NAME_None,
            FString::Printf(TEXT("%d 个实例"), Count),
            8.0f,
            false,
            FOntoTwinGlassTheme::MutedText());
        CountText->SetAutoWrapText(false);
        CountText->SetTextOverflowPolicy(ETextOverflowPolicy::Ellipsis);
        UHorizontalBoxSlot* CountSlot = MetaRow->AddChildToHorizontalBox(CountText);
        CountSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
        CountSlot->SetVerticalAlignment(VAlign_Center);

        UTextBlock* ChevronText = MakeText(
            NAME_None, TEXT("›"), 9.0f, false, FOntoTwinGlassTheme::SecondaryText());
        UHorizontalBoxSlot* ChevronSlot = MetaRow->AddChildToHorizontalBox(ChevronText);
        ChevronSlot->SetVerticalAlignment(VAlign_Center);
        ChevronSlot->SetPadding(FMargin(4.0f, 0.0f, 0.0f, 0.0f));

        UVerticalBoxSlot* MetaSlot = CardStack->AddChildToVerticalBox(MetaRow);
        MetaSlot->SetHorizontalAlignment(HAlign_Fill);
        MetaSlot->SetPadding(FMargin(0.0f, 1.0f, 0.0f, 0.0f));

        Button->AddChild(CardStack);
        if (UButtonSlot* ContentSlot = Cast<UButtonSlot>(CardStack->Slot))
        {
            ContentSlot->SetHorizontalAlignment(HAlign_Fill);
            ContentSlot->SetVerticalAlignment(VAlign_Center);
            ContentSlot->SetPadding(FMargin(8.0f, 2.0f));
        }

        CardBounds->AddChild(Button);
        BusinessList->AddChildToWrapBox(CardBounds);
    }
}

void UOntoTwinRuntimeDockWidget::UpdateBusinessScope()
{
    if (bBusinessScopeUsesCurrent && CurrentZonePath.Num() > 0)
    {
        SelectedBusinessZoneId = CurrentZonePath.Last();
    }
    else
    {
        SelectedBusinessZoneId.Reset();
    }
    if (ScopeCurrentButton)
    {
        ScopeCurrentButton->SetIsEnabled(CurrentZonePath.Num() > 0);
        ScopeCurrentButton->SetBackgroundColor(
            bBusinessScopeUsesCurrent ? ActiveFill() : InactiveFill());
    }
    if (ScopeAllButton)
    {
        ScopeAllButton->SetBackgroundColor(
            bBusinessScopeUsesCurrent ? InactiveFill() : ActiveFill());
    }
    if (BusinessScopeText)
    {
        const FString Scope = bBusinessScopeUsesCurrent
            ? JoinPathNames(CurrentZonePath, ZoneIds, ZoneNames)
            : TEXT("全部空间");
        BusinessScopeText->SetText(FText::FromString(TEXT("当前：") + Scope));
    }
}

void UOntoTwinRuntimeDockWidget::RefreshCharacterSelector()
{
    if (!Manager || !CharacterSelector) return;
    TArray<FString> NextIds;
    TArray<FString> NextLabels;
    Manager->GetAvailableRuntimeCharacters(NextIds, NextLabels);
    FString Signature = Manager->GetActiveRuntimeCharacterId();
    Signature += Manager->IsCharacterSwitching() ? TEXT("|switching") : TEXT("|ready");
    for (int32 Index = 0; Index < NextIds.Num(); ++Index)
    {
        Signature += TEXT("|") + NextIds[Index] + TEXT(":");
        Signature += NextLabels.IsValidIndex(Index) ? NextLabels[Index] : FString();
    }
    if (Signature == CharacterSignature) return;
    CharacterSignature = Signature;
    CharacterIds = MoveTemp(NextIds);
    CharacterLabels = MoveTemp(NextLabels);
    bRefreshingSelectors = true;
    CharacterSelector->ClearOptions();
    for (const FString& Label : CharacterLabels) CharacterSelector->AddOption(Label);
    const int32 ActiveIndex = CharacterIds.IndexOfByKey(
        Manager->GetActiveRuntimeCharacterId());
    if (CharacterLabels.IsValidIndex(ActiveIndex))
    {
        CharacterSelector->SetSelectedOption(CharacterLabels[ActiveIndex]);
    }
    else if (CharacterLabels.Num() > 0)
    {
        CharacterSelector->SetSelectedIndex(0);
    }
    bRefreshingSelectors = false;
}

void UOntoTwinRuntimeDockWidget::RefreshRouteSelector()
{
    if (!Manager || !RouteSelector) return;
    TArray<FString> NextIds;
    TArray<FString> NextLabels;
    TArray<bool> DefaultFlags;
    Manager->GetAvailableRuntimeRoutes(NextIds, NextLabels, DefaultFlags);
    FString Signature = Manager->GetActiveRuntimeRouteId();
    Signature += Manager->IsRouteSwitching() ? TEXT("|switching") : TEXT("|ready");
    for (int32 Index = 0; Index < NextIds.Num(); ++Index)
    {
        Signature += TEXT("|") + NextIds[Index] + TEXT(":");
        Signature += NextLabels.IsValidIndex(Index) ? NextLabels[Index] : FString();
        if (DefaultFlags.IsValidIndex(Index) && DefaultFlags[Index]) Signature += TEXT(":default");
    }
    if (Signature == RouteSignature) return;
    RouteSignature = Signature;
    RouteIds = MoveTemp(NextIds);
    RouteLabels = MoveTemp(NextLabels);
    bRefreshingSelectors = true;
    RouteSelector->ClearOptions();
    for (const FString& Label : RouteLabels) RouteSelector->AddOption(Label);
    const int32 ActiveIndex = RouteIds.IndexOfByKey(Manager->GetActiveRuntimeRouteId());
    if (RouteLabels.IsValidIndex(ActiveIndex))
    {
        RouteSelector->SetSelectedOption(RouteLabels[ActiveIndex]);
    }
    else if (RouteLabels.Num() > 0)
    {
        RouteSelector->SetSelectedIndex(0);
    }
    bRefreshingSelectors = false;
}

void UOntoTwinRuntimeDockWidget::UpdateRoamingState()
{
    if (!Manager) return;
    const bool bActive = Manager->IsRoamingActive();
    if (SceneEditButton)
    {
        SceneEditButton->SetIsEnabled(Manager->CanToggleRuntimeEditor());
        SceneEditButton->SetStyle(BuildTabButtonStyle(false));
    }
    const bool bShowReload = bActive && Manager->HasPendingReload();
    if (ReloadCharacterBounds)
    {
        ReloadCharacterBounds->SetVisibility(
            bShowReload ? ESlateVisibility::SelfHitTestInvisible : ESlateVisibility::Collapsed);
    }
    if (DockShell)
    {
        DockShell->SetWidthOverride(
            bShowReload && ActiveTabIndex == 0
                ? ReloadDockWidth
                : CompactDockWidth);
    }
    if (QuickActionBounds)
    {
        QuickActionBounds->SetWidthOverride(
            bShowReload ? ReloadActionWidth : CompactActionWidth);
    }
    if (RoamingControls)
    {
        RoamingControls->SetVisibility(
            bActive ? ESlateVisibility::SelfHitTestInvisible : ESlateVisibility::Collapsed);
    }
    if (RoamingUnavailable)
    {
        RoamingUnavailable->SetVisibility(
            bActive ? ESlateVisibility::Collapsed : ESlateVisibility::SelfHitTestInvisible);
    }
    if (EnterRoamingButton)
    {
        EnterRoamingButton->SetIsEnabled(!bActive);
    }
    if (CharacterSelector)
    {
        CharacterSelector->SetIsEnabled(bActive && !Manager->IsCharacterSwitching());
    }
    if (RouteSelector)
    {
        RouteSelector->SetIsEnabled(bActive && !Manager->IsRouteSwitching());
    }
    const ETwinRoamingCameraMode Mode = Manager->GetCameraMode();
    if (CameraGlobalButton)
    {
        CameraGlobalButton->SetIsEnabled(bActive);
        CameraGlobalButton->SetStyle(BuildIconButtonStyle(
            Mode == ETwinRoamingCameraMode::God));
    }
    if (CameraShoulderButton)
    {
        CameraShoulderButton->SetIsEnabled(bActive);
        CameraShoulderButton->SetStyle(BuildIconButtonStyle(
            Mode == ETwinRoamingCameraMode::NearFollow));
    }
    if (CameraFirstPersonButton)
    {
        CameraFirstPersonButton->SetIsEnabled(bActive);
        CameraFirstPersonButton->SetStyle(BuildIconButtonStyle(
            Mode == ETwinRoamingCameraMode::FirstPerson));
    }
    if (CrosshairButton)
    {
        CrosshairButton->SetIsEnabled(Manager->CanToggleFirstPersonCrosshair());
        CrosshairButton->SetStyle(BuildIconButtonStyle(
            Manager->IsFirstPersonCrosshairEnabled()));
    }
}

UWidget* UOntoTwinRuntimeDockWidget::GenerateSelectorItem(FString Item)
{
    UTextBlock* Text = MakeText(
        NAME_None, Item, 10.0f, false, FOntoTwinGlassTheme::PrimaryText());
    RetainedComboTextWidgets.Add(Text);
    return Text;
}

void UOntoTwinRuntimeDockWidget::OnCharacterSelected(
    FString SelectedItem,
    ESelectInfo::Type SelectionType)
{
    (void)SelectionType;
    if (bRefreshingSelectors || !Manager) return;
    const int32 Index = CharacterLabels.IndexOfByKey(SelectedItem);
    if (CharacterIds.IsValidIndex(Index)
        && !Manager->SelectRuntimeCharacter(CharacterIds[Index]))
    {
        CharacterSignature.Reset();
        RefreshCharacterSelector();
    }
}

void UOntoTwinRuntimeDockWidget::OnRouteSelected(
    FString SelectedItem,
    ESelectInfo::Type SelectionType)
{
    (void)SelectionType;
    if (bRefreshingSelectors || !Manager) return;
    const int32 Index = RouteLabels.IndexOfByKey(SelectedItem);
    if (RouteIds.IsValidIndex(Index)
        && !Manager->SelectRuntimeRoute(RouteIds[Index]))
    {
        RouteSignature.Reset();
        RefreshRouteSelector();
    }
}

void UOntoTwinRuntimeDockWidget::HandleDockAction(
    EOntoTwinRuntimeDockAction Action,
    const FString& Payload,
    int32 Depth)
{
    if (Action == EOntoTwinRuntimeDockAction::RequestExit)
    {
        SetExitConfirmOpen(true);
        return;
    }
    if (Action == EOntoTwinRuntimeDockAction::CancelExit)
    {
        SetExitConfirmOpen(false);
        return;
    }
    if (Action == EOntoTwinRuntimeDockAction::ConfirmExit)
    {
        SetExitConfirmOpen(false);
        if (Manager)
        {
            Manager->RequestExitApplication();
        }
        else if (UWorld* World = GetWorld())
        {
            UKismetSystemLibrary::QuitGame(
                World, GetOwningPlayer(), EQuitPreference::Quit, false);
        }
        return;
    }
    if (!Manager) return;
    switch (Action)
    {
    case EOntoTwinRuntimeDockAction::ToggleDock:
        Manager->ToggleHudInteraction();
        return;
    case EOntoTwinRuntimeDockAction::Home:
        CurrentZonePath.Reset();
        UpdateSpaceSummary();
        Manager->ActivateRuntimeHome();
        return;
    case EOntoTwinRuntimeDockAction::ToggleRuntimeEditor:
        Manager->ToggleRuntimeEditor();
        return;
    case EOntoTwinRuntimeDockAction::EnterRoaming:
    {
        if (!Manager->IsRoamingActive()) Manager->ToggleRoaming();
        RefreshFromManager();
        return;
    }
    case EOntoTwinRuntimeDockAction::TabSpace:
        SetActiveTab(1);
        return;
    case EOntoTwinRuntimeDockAction::OpenLevelMenu:
        if (UOntoTwinLevelSwitchSubsystem* Levels = UOntoTwinLevelSwitchSubsystem::Get(this)) Levels->RefreshStatuses();
        return;
    case EOntoTwinRuntimeDockAction::SelectLevel:
        bLevelSelectorDirty = true;  // rebuild after this Slate callback returns
        if (UOntoTwinLevelSwitchSubsystem* Levels = UOntoTwinLevelSwitchSubsystem::Get(this)) Levels->RequestSwitch(Payload);
        return;
    case EOntoTwinRuntimeDockAction::TabBusiness:
        SetActiveTab(2);
        return;
    case EOntoTwinRuntimeDockAction::TabRoaming:
        SetActiveTab(0);
        return;
    case EOntoTwinRuntimeDockAction::TabEnvironment:
        SetActiveTab(3);
        return;
    case EOntoTwinRuntimeDockAction::SelectLightingPreset:
    {
        EOntoTwinLightingPreset Preset = EOntoTwinLightingPreset::LevelDefault;
        UOntoTwinEnvironmentComponent* Environment = GetEnvironmentComponent();
        if (Environment && UOntoTwinEnvironmentComponent::ParsePresetId(Payload, Preset))
        {
            Environment->SetTemporaryPreset(Preset);
        }
        UpdateEnvironmentState();
        return;
    }
    case EOntoTwinRuntimeDockAction::RestoreWebLighting:
        if (UOntoTwinEnvironmentComponent* Environment = GetEnvironmentComponent())
        {
            Environment->RestoreWebSettings();
        }
        UpdateEnvironmentState();
        return;
    case EOntoTwinRuntimeDockAction::SelectWeatherType:
    case EOntoTwinRuntimeDockAction::SelectWeatherIntensity:
    {
        UOntoTwinEnvironmentComponent* Environment = GetEnvironmentComponent();
        if (Environment)
        {
            // Change one half of the request, keep the other half as shown now.
            FOntoTwinWeatherSettings Settings = Environment->GetEffectiveWeather();
            const bool bParsed = Action == EOntoTwinRuntimeDockAction::SelectWeatherType
                ? UOntoTwinEnvironmentComponent::ParseWeatherTypeId(Payload, Settings.Type)
                : UOntoTwinEnvironmentComponent::ParseWeatherIntensityId(Payload, Settings.Intensity);
            if (bParsed) Environment->SetTemporaryWeather(Settings);
        }
        UpdateEnvironmentState();
        return;
    }
    case EOntoTwinRuntimeDockAction::RestoreWebWeather:
        if (UOntoTwinEnvironmentComponent* Environment = GetEnvironmentComponent())
        {
            Environment->RestoreWebWeather();
        }
        UpdateEnvironmentState();
        return;
    case EOntoTwinRuntimeDockAction::SelectZone:
        if (Depth >= 0 && Depth <= SelectedZonePath.Num())
        {
            SelectedZonePath.SetNum(Depth);
            if (!Payload.IsEmpty() && ZoneIds.Contains(Payload)) SelectedZonePath.Add(Payload);
            bSpaceSelectorsDirty = true;
            UpdateSpaceSummary();
        }
        return;
    case EOntoTwinRuntimeDockAction::EnterZone:
        if (!SelectedZonePath.IsEmpty())
        {
            const TArray<FString> TargetPath = SelectedZonePath;
            if (Manager->OpenWebZone(TargetPath.Last()))
            {
                CurrentZonePath = TargetPath;
                UpdateSpaceSummary();
            }
            else if (EnterSpaceButton)
            {
                EnterSpaceButton->SetToolTipText(FText::FromString(
                    TEXT("前往失败：该空间没有可用页面绑定或配置已失效")));
            }
        }
        return;
    case EOntoTwinRuntimeDockAction::OpenBusiness:
        Manager->OpenWebBusinessView(Payload, SelectedBusinessZoneId);
        return;
    case EOntoTwinRuntimeDockAction::ScopeAll:
        bBusinessScopeUsesCurrent = false;
        UpdateBusinessScope();
        return;
    case EOntoTwinRuntimeDockAction::ScopeCurrent:
        if (CurrentZonePath.Num() > 0)
        {
            bBusinessScopeUsesCurrent = true;
            UpdateBusinessScope();
        }
        return;
    case EOntoTwinRuntimeDockAction::CameraGlobal:
        Manager->SetCameraMode(ETwinRoamingCameraMode::God);
        break;
    case EOntoTwinRuntimeDockAction::CameraShoulder:
        Manager->SetCameraMode(ETwinRoamingCameraMode::NearFollow);
        break;
    case EOntoTwinRuntimeDockAction::CameraFirstPerson:
        Manager->SetCameraMode(ETwinRoamingCameraMode::FirstPerson);
        break;
    case EOntoTwinRuntimeDockAction::ToggleCrosshair:
        Manager->ToggleFirstPersonCrosshair();
        break;
    case EOntoTwinRuntimeDockAction::CycleSkin:
        Manager->CycleSkin();
        break;
    case EOntoTwinRuntimeDockAction::ResumeRoute:
        Manager->ResumeRoute();
        break;
    case EOntoTwinRuntimeDockAction::RestartRoute:
        Manager->RestartRoute();
        break;
    case EOntoTwinRuntimeDockAction::ReloadCharacter:
        Manager->ApplyPendingReload();
        break;
    default:
        return;
    }
    RefreshFromManager();
}

#if !UE_BUILD_SHIPPING
// Developer check of the Tab panel layout: opens the panel, walks the
// 「环境」tab (normal, temporary) and the 「空间」tab, saving one screenshot
// with UI each under Saved/Screenshots/NEW15/dock_*.png; optional "quit".
static FAutoConsoleCommandWithWorldAndArgs GDockEnvironmentDemoCommand(
    TEXT("ot.Dock.EnvironmentDemo"),
    TEXT("Open the runtime Dock on the Environment tab and save layout screenshots"),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        const bool bQuit = Args.Contains(TEXT("quit"));
        const TWeakObjectPtr<UWorld> WeakWorld(World);
        TSharedRef<int32> Step = MakeShared<int32>(0);
        TSharedRef<float> Elapsed = MakeShared<float>(0.0f);
        FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
            [WeakWorld, bQuit, Step, Elapsed](float DeltaTime)
            {
                UWorld* DemoWorld = WeakWorld.Get();
                if (!DemoWorld) return false;
                *Elapsed += DeltaTime;
                if (*Elapsed < 2.0f) return true;
                *Elapsed = 0.0f;
                UOntoTwinRuntimeDockWidget* Dock = nullptr;
                for (TObjectIterator<UOntoTwinRuntimeDockWidget> It; It; ++It)
                {
                    if (It->GetWorld() == DemoWorld) Dock = *It;
                }
                if (!Dock) return true;
                const auto Shot = [](const TCHAR* Name)
                {
                    FScreenshotRequest::RequestScreenshot(
                        FPaths::ProjectSavedDir() / TEXT("Screenshots/NEW15") / Name, true, false);
                };
                switch ((*Step)++)
                {
                case 0: Dock->SetDockOpen(true); Dock->HandleDockAction(EOntoTwinRuntimeDockAction::TabEnvironment, FString(), INDEX_NONE); break;
                case 1: Shot(TEXT("dock_environment.png")); break;
                case 2: Dock->HandleDockAction(EOntoTwinRuntimeDockAction::SelectLightingPreset, TEXT("dusk"), INDEX_NONE); break;
                case 3: Shot(TEXT("dock_environment_temporary.png")); break;
                case 4: Dock->HandleDockAction(EOntoTwinRuntimeDockAction::TabSpace, FString(), INDEX_NONE); break;
                case 5: Shot(TEXT("dock_space.png")); break;
                case 6: Dock->HandleDockAction(EOntoTwinRuntimeDockAction::TabRoaming, FString(), INDEX_NONE); break;
                case 7: Shot(TEXT("dock_roaming.png")); break;
                case 8: Dock->HandleDockAction(EOntoTwinRuntimeDockAction::TabBusiness, FString(), INDEX_NONE); break;
                case 9: Shot(TEXT("dock_business.png")); break;
                default:
                    if (bQuit) GEngine->Exec(DemoWorld, TEXT("quit"));
                    return false;
                }
                return true;
            }));
    }));

// NEW-14 developer check: the 「空间」tab with the level row, the open level
// dropdown with binding states, the missing-map dialog, then picking another
// level, which switches right away (OPT-13).
// Screenshots with UI under Saved/Screenshots/NEW14/; optional "quit".
static FAutoConsoleCommandWithWorldAndArgs GDockLevelDemoCommand(
    TEXT("ot.Dock.LevelDemo"),
    TEXT("Open the Space tab, the level dropdown and the switch dialogs, saving screenshots"),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        const bool bQuit = Args.Contains(TEXT("quit"));
        const FString Missing = Args.Num() > 0 && Args[0] != TEXT("quit") ? Args[0] : FString();
        const TWeakObjectPtr<UWorld> WeakWorld(World);
        TSharedRef<int32> Step = MakeShared<int32>(0);
        TSharedRef<float> Elapsed = MakeShared<float>(0.0f);
        FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
            [WeakWorld, bQuit, Missing, Step, Elapsed](float DeltaTime)
            {
                UWorld* DemoWorld = WeakWorld.Get();
                if (!DemoWorld) return false;
                *Elapsed += DeltaTime;
                if (*Elapsed < 2.0f) return true;
                *Elapsed = 0.0f;
                UOntoTwinRuntimeDockWidget* Dock = nullptr;
                for (TObjectIterator<UOntoTwinRuntimeDockWidget> It; It; ++It)
                {
                    if (It->GetWorld() == DemoWorld) Dock = *It;
                }
                UOntoTwinLevelSwitchSubsystem* Levels = UOntoTwinLevelSwitchSubsystem::Get(DemoWorld);
                if (!Dock || !Levels) return true;
                const auto Shot = [](const TCHAR* Name)
                {
                    FScreenshotRequest::RequestScreenshot(
                        FPaths::ProjectSavedDir() / TEXT("Screenshots/NEW14") / Name, true, false);
                };
                TArray<FOntoTwinLevelOption> Options = Levels->GetOptions();
                const FOntoTwinLevelOption* Other = Options.FindByPredicate(
                    [](const FOntoTwinLevelOption& Option) { return !Option.bCurrent; });
                switch ((*Step)++)
                {
                case 0: Dock->SetDockOpen(true); Dock->HandleDockAction(EOntoTwinRuntimeDockAction::TabSpace, FString(), INDEX_NONE); break;
                case 1: Shot(TEXT("dock_space_levels.png")); break;
                case 2: Dock->DebugOpenLevelMenu(); break;
                case 3: Shot(TEXT("dock_level_menu.png")); break;
                case 4: if (!Missing.IsEmpty()) Levels->RequestSwitch(Missing); break;
                case 5: if (!Missing.IsEmpty()) Shot(TEXT("dialog_missing_map.png")); break;
                case 6: Levels->DismissDialog(); if (Other) Dock->HandleDockAction(EOntoTwinRuntimeDockAction::SelectLevel, Other->Level.MapPackage, INDEX_NONE); break;
                default:
                    if (bQuit) GEngine->Exec(DemoWorld, TEXT("quit"));
                    return false;
                }
                return true;
            }));
    }));
#endif

// ── 4.7 NEW-16: room of a newly placed light ────────────────────────────────

FString UOntoTwinRuntimeDockWidget::GetCurrentLeafZoneId() const
{
    if (CurrentZonePath.Num() == 0) return FString();
    const FString& Zone = CurrentZonePath.Last();
    return ZoneParentIds.Contains(Zone) ? FString() : Zone;
}

void UOntoTwinRuntimeDockWidget::GetLeafZones(TArray<FString>& OutIds, TArray<FString>& OutPaths) const
{
    OutIds.Reset();
    OutPaths.Reset();
    for (int32 Index = 0; Index < ZoneIds.Num(); ++Index)
    {
        if (ZoneParentIds.Contains(ZoneIds[Index])) continue;
        TArray<FString> Names;
        TSet<FString> Seen;
        int32 ZoneCursor = Index;
        while (ZoneIds.IsValidIndex(ZoneCursor) && !Seen.Contains(ZoneIds[ZoneCursor]))
        {
            Seen.Add(ZoneIds[ZoneCursor]);
            Names.Insert(ZoneNames.IsValidIndex(ZoneCursor) && !ZoneNames[ZoneCursor].IsEmpty() ? ZoneNames[ZoneCursor] : ZoneIds[ZoneCursor], 0);
            ZoneCursor = ZoneParentIds.IsValidIndex(ZoneCursor) ? ZoneIds.IndexOfByKey(ZoneParentIds[ZoneCursor]) : INDEX_NONE;
        }
        OutIds.Add(ZoneIds[Index]);
        OutPaths.Add(FString::Join(Names, TEXT(" / ")));
    }
}
