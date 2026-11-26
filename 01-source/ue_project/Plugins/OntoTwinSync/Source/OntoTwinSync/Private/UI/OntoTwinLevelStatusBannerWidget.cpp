#include "UI/OntoTwinLevelStatusBannerWidget.h"

#include "Blueprint/WidgetTree.h"
#include "Brushes/SlateColorBrush.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Components/BackgroundBlur.h"
#include "Components/Border.h"
#include "Components/Button.h"
#include "Components/ButtonSlot.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "Styling/CoreStyle.h"
#include "UI/OntoTwinGlassTheme.h"

namespace
{
FButtonStyle BuildCloseButtonStyle()
{
    FButtonStyle Style = FCoreStyle::Get().GetWidgetStyle<FButtonStyle>(TEXT("Button"));
    return Style
        .SetNormal(FSlateRoundedBoxBrush(FLinearColor(1.0f, 1.0f, 1.0f, 0.05f), 10.0f))
        .SetHovered(FSlateRoundedBoxBrush(FLinearColor(1.0f, 1.0f, 1.0f, 0.16f), 10.0f))
        .SetPressed(FSlateRoundedBoxBrush(FLinearColor(1.0f, 1.0f, 1.0f, 0.24f), 10.0f))
        .SetDisabled(FSlateRoundedBoxBrush(FLinearColor::Transparent, 10.0f))
        .SetNormalPadding(FMargin(0.0f))
        .SetPressedPadding(FMargin(0.0f));
}
}

TSharedRef<SWidget> UOntoTwinLevelStatusBannerWidget::RebuildWidget()
{
    if (!WidgetTree)
    {
        WidgetTree = NewObject<UWidgetTree>(this, TEXT("LevelStatusBannerTree"), RF_Transient);
    }
    if (WidgetTree && !WidgetTree->RootWidget)
    {
        BuildDefaultLayout();
    }
    TSharedRef<SWidget> Result = Super::RebuildWidget();
    ApplyVisualState();
    return Result;
}

void UOntoTwinLevelStatusBannerWidget::BuildDefaultLayout()
{
    UCanvasPanel* Root = WidgetTree->ConstructWidget<UCanvasPanel>(
        UCanvasPanel::StaticClass(), TEXT("BannerCanvas"));
    Root->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    WidgetTree->RootWidget = Root;

    USizeBox* CapsuleBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("BannerCapsuleBounds"));
    CapsuleBounds->SetMaxDesiredWidth(760.0f);
    CapsuleBounds->SetVisibility(ESlateVisibility::SelfHitTestInvisible);

    UOverlay* GlassLayers = WidgetTree->ConstructWidget<UOverlay>(
        UOverlay::StaticClass(), TEXT("BannerGlassLayers"));
    GlassLayers->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    CapsuleBounds->AddChild(GlassLayers);

    constexpr float CapsuleRadius = 18.0f;
    const FVector4 RoundedCorners(CapsuleRadius, CapsuleRadius, CapsuleRadius, CapsuleRadius);

    UBackgroundBlur* Blur = WidgetTree->ConstructWidget<UBackgroundBlur>(
        UBackgroundBlur::StaticClass(), TEXT("BannerBackgroundBlur"));
    Blur->SetBlurStrength(14.0f);
    Blur->SetApplyAlphaToBlur(true);
    Blur->SetCornerRadius(RoundedCorners);
    Blur->SetLowQualityFallbackBrush(FSlateRoundedBoxBrush(
        FOntoTwinGlassTheme::ScreenTint(EOntoTwinGlassQuality::Performance),
        CapsuleRadius,
        FOntoTwinGlassTheme::Rim(),
        1.0f));
    Blur->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UOverlaySlot* BlurSlot = GlassLayers->AddChildToOverlay(Blur);
    BlurSlot->SetHorizontalAlignment(HAlign_Fill);
    BlurSlot->SetVerticalAlignment(VAlign_Fill);

    UBorder* Plate = WidgetTree->ConstructWidget<UBorder>(
        UBorder::StaticClass(), TEXT("BannerPlate"));
    Plate->SetBrush(FSlateRoundedBoxBrush(
        FOntoTwinGlassTheme::ScreenTint(EOntoTwinGlassQuality::Balanced),
        CapsuleRadius,
        FOntoTwinGlassTheme::Rim(),
        1.0f));
    Plate->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UOverlaySlot* PlateSlot = GlassLayers->AddChildToOverlay(Plate);
    PlateSlot->SetHorizontalAlignment(HAlign_Fill);
    PlateSlot->SetVerticalAlignment(VAlign_Fill);

    UBorder* ContentPadding = WidgetTree->ConstructWidget<UBorder>(
        UBorder::StaticClass(), TEXT("BannerContentPadding"));
    ContentPadding->SetBrush(FSlateColorBrush(FLinearColor::Transparent));
    ContentPadding->SetPadding(FMargin(14.0f, 7.0f, 10.0f, 7.0f));
    ContentPadding->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UOverlaySlot* ContentSlot = GlassLayers->AddChildToOverlay(ContentPadding);
    ContentSlot->SetHorizontalAlignment(HAlign_Fill);
    ContentSlot->SetVerticalAlignment(VAlign_Fill);

    UHorizontalBox* Row = WidgetTree->ConstructWidget<UHorizontalBox>(
        UHorizontalBox::StaticClass(), TEXT("BannerRow"));
    Row->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    ContentPadding->SetContent(Row);

    USizeBox* DotBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("BannerStatusDotBounds"));
    DotBounds->SetWidthOverride(8.0f);
    DotBounds->SetHeightOverride(8.0f);
    DotBounds->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    DotBorder = WidgetTree->ConstructWidget<UBorder>(
        UBorder::StaticClass(), TEXT("BannerStatusDot"));
    DotBorder->SetBrush(FSlateRoundedBoxBrush(
        FOntoTwinGlassTheme::StatusAccent(TEXT("warning")), 4.0f));
    DotBorder->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    DotBounds->AddChild(DotBorder);
    UHorizontalBoxSlot* DotSlot = Row->AddChildToHorizontalBox(DotBounds);
    DotSlot->SetVerticalAlignment(VAlign_Center);
    DotSlot->SetPadding(FMargin(0.0f, 0.0f, 9.0f, 0.0f));

    MessageText = WidgetTree->ConstructWidget<UTextBlock>(
        UTextBlock::StaticClass(), TEXT("BannerMessageText"));
    MessageText->SetFont(FOntoTwinGlassTheme::Font(11.0f, true));
    MessageText->SetColorAndOpacity(FOntoTwinGlassTheme::PrimaryText());
    MessageText->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    UHorizontalBoxSlot* TextSlot = Row->AddChildToHorizontalBox(MessageText);
    TextSlot->SetVerticalAlignment(VAlign_Center);
    TextSlot->SetPadding(FMargin(0.0f, 0.0f, 10.0f, 0.0f));

    USizeBox* CloseBounds = WidgetTree->ConstructWidget<USizeBox>(
        USizeBox::StaticClass(), TEXT("BannerCloseBounds"));
    CloseBounds->SetWidthOverride(20.0f);
    CloseBounds->SetHeightOverride(20.0f);
    CloseBounds->SetVisibility(ESlateVisibility::SelfHitTestInvisible);

    CloseButton = WidgetTree->ConstructWidget<UButton>(
        UButton::StaticClass(), TEXT("BannerCloseButton"));
    CloseButton->SetStyle(BuildCloseButtonStyle());
    CloseButton->SetVisibility(ESlateVisibility::Visible);
    CloseButton->SetToolTipText(FText::FromString(TEXT("暂时收起提示")));
    CloseButton->OnClicked.RemoveDynamic(this, &UOntoTwinLevelStatusBannerWidget::HandleCloseClicked);
    CloseButton->OnClicked.AddDynamic(this, &UOntoTwinLevelStatusBannerWidget::HandleCloseClicked);

    UTextBlock* CloseGlyph = WidgetTree->ConstructWidget<UTextBlock>(
        UTextBlock::StaticClass(), TEXT("BannerCloseGlyph"));
    CloseGlyph->SetText(FText::FromString(TEXT("×")));
    CloseGlyph->SetFont(FOntoTwinGlassTheme::Font(12.0f, true));
    CloseGlyph->SetColorAndOpacity(FOntoTwinGlassTheme::SecondaryText());
    CloseGlyph->SetJustification(ETextJustify::Center);
    CloseGlyph->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    CloseButton->AddChild(CloseGlyph);
    if (UButtonSlot* BtnSlot = Cast<UButtonSlot>(CloseGlyph->Slot))
    {
        BtnSlot->SetHorizontalAlignment(HAlign_Center);
        BtnSlot->SetVerticalAlignment(VAlign_Center);
        BtnSlot->SetPadding(FMargin(0.0f));
    }
    CloseBounds->AddChild(CloseButton);
    UHorizontalBoxSlot* CloseSlot = Row->AddChildToHorizontalBox(CloseBounds);
    CloseSlot->SetVerticalAlignment(VAlign_Center);

    UCanvasPanelSlot* CapsuleSlot = Root->AddChildToCanvas(CapsuleBounds);
    CapsuleSlot->SetAnchors(FAnchors(0.5f, 0.0f));
    CapsuleSlot->SetAlignment(FVector2D(0.5f, 0.0f));
    CapsuleSlot->SetPosition(FVector2D(0.0f, 20.0f));
    CapsuleSlot->SetAutoSize(true);
}

void UOntoTwinLevelStatusBannerWidget::SetBannerState(
    const EOntoTwinLevelBannerKind InKind,
    const FString& InMessage)
{
    CurrentKind = InKind;
    CurrentMessage = InMessage;
    ApplyVisualState();
}

void UOntoTwinLevelStatusBannerWidget::ApplyVisualState()
{
    if (CurrentKind == EOntoTwinLevelBannerKind::Hidden || CurrentMessage.IsEmpty())
    {
        SetVisibility(ESlateVisibility::Collapsed);
        return;
    }

    SetVisibility(ESlateVisibility::SelfHitTestInvisible);
    if (MessageText)
    {
        MessageText->SetText(FText::FromString(CurrentMessage));
    }
    if (DotBorder)
    {
        const FLinearColor DotColor = CurrentKind == EOntoTwinLevelBannerKind::Unbound
            ? FOntoTwinGlassTheme::StatusAccent(TEXT("warning"))
            : FOntoTwinGlassTheme::StatusAccent(TEXT("offline"));
        DotBorder->SetBrush(FSlateRoundedBoxBrush(DotColor, 4.0f));
    }
}

void UOntoTwinLevelStatusBannerWidget::HandleCloseClicked()
{
    if (OnDismissClicked)
    {
        OnDismissClicked();
    }
    else
    {
        SetBannerState(EOntoTwinLevelBannerKind::Hidden, FString());
    }
}
