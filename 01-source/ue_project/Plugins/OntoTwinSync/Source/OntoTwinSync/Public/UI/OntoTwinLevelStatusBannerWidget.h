#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "OntoTwinLevelStatusBannerWidget.generated.h"

class UBorder;
class UButton;
class UTextBlock;

UENUM()
enum class EOntoTwinLevelBannerKind : uint8
{
    Hidden,
    Unbound,
    BackendOffline,
};

/**
 * 关卡未绑定数据集或暂未连接后台时显示的顶部轻量胶囊提示条。
 * 不遮挡主画面，装饰层一律点击穿透，仅右侧关闭按钮接收点击。
 */
UCLASS()
class ONTOTWINSYNC_API UOntoTwinLevelStatusBannerWidget : public UUserWidget
{
    GENERATED_BODY()

public:
    void SetBannerState(EOntoTwinLevelBannerKind InKind, const FString& InMessage);
    EOntoTwinLevelBannerKind GetBannerKind() const { return CurrentKind; }

    TFunction<void()> OnDismissClicked;

protected:
    virtual TSharedRef<SWidget> RebuildWidget() override;

private:
    UPROPERTY()
    UBorder* DotBorder = nullptr;

    UPROPERTY()
    UTextBlock* MessageText = nullptr;

    UPROPERTY()
    UButton* CloseButton = nullptr;

    EOntoTwinLevelBannerKind CurrentKind = EOntoTwinLevelBannerKind::Hidden;
    FString CurrentMessage;

    void BuildDefaultLayout();
    void ApplyVisualState();

    UFUNCTION()
    void HandleCloseClicked();
};
