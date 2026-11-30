#include "ScenePresentation/OntoTwinPlacedLightPanel.h"

#include "Brushes/SlateRoundedBoxBrush.h"
#include "ScenePresentation/OntoTwinPlacedLight.h"
#include "TwinInstance.h"
#include "TwinSceneManager.h"
#include "UI/OntoTwinGlassTheme.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Input/STextComboBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SGridPanel.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
using EField = ATwinSceneManager::ENumericField;

class SOntoTwinPlacedLightPanel : public SCompoundWidget
{
public:
    SLATE_BEGIN_ARGS(SOntoTwinPlacedLightPanel) {}
        SLATE_ARGUMENT(TFunction<ATwinSceneManager*()>, Manager)
    SLATE_END_ARGS()

    void Construct(const FArguments& Args)
    {
        GetManager = Args._Manager;
        for (const auto& Preset : OntoTwinPlacedLight::ColorPresets())
        {
            ColorIds.Add(Preset.Id);
            ColorOptions.Add(MakeShared<FString>(Preset.Label));
        }
        const FSlateFontInfo Font = FOntoTwinGlassTheme::Font(11.f);
        auto Grid = SNew(SGridPanel).FillColumn(1, 1.f);
        int32 Row = 0;
        auto AddRow = [&](const TCHAR* Label, TSharedRef<SWidget> Control, TFunction<bool()> Visible = nullptr,
                          const TCHAR* Tip = nullptr)
        {
            auto Visibility = [Visible] { return !Visible || Visible() ? EVisibility::Visible : EVisibility::Collapsed; };
            Grid->AddSlot(0, Row).VAlign(VAlign_Center).Padding(0, 3, 10, 3)
                [SNew(STextBlock).Font(Font).Text(FText::FromString(Label)).Visibility_Lambda(Visibility)
                    .ToolTipText(Tip ? FText::FromString(Tip) : FText::GetEmpty())];
            Grid->AddSlot(1, Row).VAlign(VAlign_Center).Padding(0, 3)
                [SNew(SBox).Visibility_Lambda(Visibility)[Control]];
            ++Row;
        };
        auto Number = [this, Font](const TCHAR* Field, double Min, double Max)
        {
            return SNew(SNumericEntryBox<double>).Font(Font).AllowSpin(false).MinValue(Min).MaxValue(Max)
                .Value_Lambda([this, Field] { return LightNumber(Field); })
                .OnValueCommitted_Lambda([this, Field, Min, Max](double Value, ETextCommit::Type Commit)
                {
                    if (Commit == ETextCommit::OnCleared || !FMath::IsFinite(Value)) return;
                    SendLight(Field, MakeShared<FJsonValueNumber>(FMath::Clamp(Value, Min, Max)));
                });
        };
        auto Aim = [this, Font](EField Field, double Min, double Max)
        {
            return SNew(SSpinBox<double>).Font(Font).MinValue(Min).MaxValue(Max).Delta(1.)
                .Value_Lambda([this, Field] { return AimValue(Field); })
                .OnBeginSliderMovement_Lambda([this] { BeginAim(); })
                .OnValueChanged_Lambda([this, Field](double Value) { PreviewAim(Field, Value); })
                .OnValueCommitted_Lambda([this, Field](double Value, ETextCommit::Type) { CommitAim(Field, Value); });
        };
        const auto IsType = [this](const TCHAR* Type) { return [this, Type] { return LightType() == Type; }; };

        AddRow(TEXT("名称"), SAssignNew(NameBox, SEditableTextBox).Font(Font)
            .OnTextCommitted_Lambda([this](const FText& Text, ETextCommit::Type) { SendName(Text.ToString()); }));
        AddRow(TEXT("开关"), SNew(SCheckBox)
            .IsChecked_Lambda([this] { return LightFlag(TEXT("enabled"), true) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
            .OnCheckStateChanged_Lambda([this](ECheckBoxState State)
                { SendLight(TEXT("enabled"), MakeShared<FJsonValueBoolean>(State == ECheckBoxState::Checked)); })
            [SNew(STextBlock).Font(Font).Text_Lambda([this]
                { return FText::FromString(LightFlag(TEXT("enabled"), true) ? TEXT("开") : TEXT("关")); })]);
        AddRow(TEXT("亮度 lm"), Number(TEXT("intensity_lm"), 0., 100000.), nullptr,
            TEXT("单位流明。普通办公室吸顶灯约 800，十几米高的厂房要几万"));
        AddRow(TEXT("颜色"), SAssignNew(ColorBox, STextComboBox).Font(Font).OptionsSource(&ColorOptions)
            .OnSelectionChanged_Lambda([this](TSharedPtr<FString> Item, ESelectInfo::Type How)
            {
                const int32 Index = ColorOptions.IndexOfByKey(Item);
                if (How != ESelectInfo::Direct && ColorIds.IsValidIndex(Index))
                    SendLight(TEXT("color"), MakeShared<FJsonValueString>(ColorIds[Index]));
            }));
        AddRow(TEXT("照射范围 cm"), Number(TEXT("radius_cm"), 50., 3000.));
        AddRow(TEXT("光束角 °"), Number(TEXT("cone_deg"), 1., 89.), IsType(TEXT("spot")), TEXT("光束的半角，越小越集中"));
        AddRow(TEXT("宽 cm"), Number(TEXT("width_cm"), 10., 1000.), IsType(TEXT("rect")));
        AddRow(TEXT("高 cm"), Number(TEXT("height_cm"), 10., 1000.), IsType(TEXT("rect")));
        AddRow(TEXT("照射俯仰角 °"), Aim(EField::Pitch, -89., 89.), [this] { return LightType() != TEXT("point"); },
            TEXT("-90 朝正下方，0 水平，90 朝正上方；按“保存修改”保存"));
        AddRow(TEXT("水平朝向 °"), Aim(EField::Yaw, -180., 180.), [this] { return LightType() != TEXT("point"); },
            TEXT("按“保存修改”保存"));
        AddRow(TEXT("阴影"), SNew(SCheckBox)
            .IsEnabled_Lambda([this] { return LightFlag(TEXT("cast_shadows"), false) || ShadowSlotFree(); })
            .ToolTipText_Lambda([this] { return FText::FromString(ShadowTip()); })
            .IsChecked_Lambda([this] { return LightFlag(TEXT("cast_shadows"), false) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
            .OnCheckStateChanged_Lambda([this](ECheckBoxState State)
                { SendLight(TEXT("cast_shadows"), MakeShared<FJsonValueBoolean>(State == ECheckBoxState::Checked)); })
            [SNew(STextBlock).Font(Font).Text_Lambda([this] { return FText::FromString(ShadowLine()); })]);
        AddRow(TEXT("所属房间"), SAssignNew(ZoneBox, STextComboBox).Font(Font).OptionsSource(&ZoneOptions)
            .OnSelectionChanged_Lambda([this](TSharedPtr<FString> Item, ESelectInfo::Type How)
            {
                const int32 Index = ZoneOptions.IndexOfByKey(Item);
                if (How == ESelectInfo::Direct || !ZoneOptionIds.IsValidIndex(Index)) return;
                auto Change = MakeShared<FJsonObject>();
                if (ZoneOptionIds[Index].IsEmpty()) Change->SetField(TEXT("zone_id"), MakeShared<FJsonValueNull>());
                else Change->SetStringField(TEXT("zone_id"), ZoneOptionIds[Index]);
                Send(Change);
            }), nullptr, TEXT("只能归到最底层的区域。没进入任何区域时摆的灯归到“未分配”"));

        static const FSlateRoundedBoxBrush Card(FLinearColor(.095f, .10f, .11f, .94f), 9.f,
            FLinearColor(1.f, 1.f, 1.f, .08f), 1.f);
        ChildSlot
        [
            SNew(SBox).Visibility_Lambda([this] { return Selected() ? EVisibility::Visible : EVisibility::Collapsed; })
            .Padding(FMargin(0, 0, 0, 8))
            [
                SNew(SBorder).BorderImage(&Card).Padding(FMargin(12, 9))
                .IsEnabled_Lambda([this]
                {
                    ATwinSceneManager* Manager = GetManager ? GetManager() : nullptr;
                    return Manager && Manager->CanPlaceRuntimeModel() && !Manager->IsRuntimeEditSaving();
                })
                [
                    SNew(SVerticalBox)
                    + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 6)
                    [
                        SNew(STextBlock).Font(FOntoTwinGlassTheme::Font(12.f, true)).Text_Lambda([this]
                        {
                            return FText::FromString(TEXT("灯光 · ") + OntoTwinPlacedLight::TypeLabel(LightType()));
                        })
                        .ToolTipText(FText::FromString(TEXT("灯的参数改完立即保存，约 1 秒同步到网页；位置和朝向跟着“保存修改”走")))
                    ]
                    + SVerticalBox::Slot().AutoHeight()[Grid]
                ]
            ]
        ];
    }

    virtual void Tick(const FGeometry& Geometry, const double Time, const float DeltaTime) override
    {
        SCompoundWidget::Tick(Geometry, Time, DeltaTime);
        ATwinInstance* Light = Selected();
        const UOntoTwinPlacedLightComponent* Component = Light ? Light->GetPlacedLight() : nullptr;
        const FJsonObject* Confirmed = Component ? Component->GetConfirmed().Get() : nullptr;
        const FString Id = Light ? Light->GetInstanceId() : FString();
        const FString Name = Light ? Light->GetTwinDisplayName() : FString();
        if (Id == ShownId && Confirmed == ShownLight && Name == ShownName) return;
        const bool bOtherLight = Id != ShownId;
        ShownId = Id;
        ShownLight = Confirmed;
        ShownName = Name;
        if (!Light) return;
        if (bOtherLight || !NameBox->HasKeyboardFocus()) NameBox->SetText(FText::FromString(Name));
        const int32 ColorIndex = ColorIds.IndexOfByKey(LightString(TEXT("color")));
        ColorBox->SetSelectedItem(ColorOptions.IsValidIndex(ColorIndex) ? ColorOptions[ColorIndex] : nullptr);
        RefreshZones();
    }

private:
    TFunction<ATwinSceneManager*()> GetManager;
    TSharedPtr<SEditableTextBox> NameBox;
    TSharedPtr<STextComboBox> ColorBox, ZoneBox;
    TArray<TSharedPtr<FString>> ColorOptions, ZoneOptions;
    TArray<FString> ColorIds, ZoneOptionIds;
    FString ShownId, ShownName;
    const FJsonObject* ShownLight = nullptr;
    bool bAiming = false;
    FRotator AimStart;

    ATwinInstance* Selected() const
    {
        ATwinSceneManager* Manager = GetManager ? GetManager() : nullptr;
        return Manager ? Manager->GetSelectedPlacedLight() : nullptr;
    }
    TSharedPtr<FJsonObject> Confirmed() const
    {
        ATwinInstance* Light = Selected();
        return Light && Light->GetPlacedLight() ? Light->GetPlacedLight()->GetConfirmed() : nullptr;
    }
    FString LightString(const TCHAR* Field) const
    {
        FString Value;
        if (const auto Light = Confirmed()) Light->TryGetStringField(Field, Value);
        return Value;
    }
    FString LightType() const { const FString Type = LightString(TEXT("light_type")); return Type.IsEmpty() ? TEXT("point") : Type; }
    bool LightFlag(const TCHAR* Field, bool Fallback) const
    {
        bool Value = Fallback;
        if (const auto Light = Confirmed()) Light->TryGetBoolField(Field, Value);
        return Value;
    }
    TOptional<double> LightNumber(const TCHAR* Field) const
    {
        double Value = 0.;
        if (const auto Light = Confirmed(); Light && Light->TryGetNumberField(Field, Value)) return Value;
        return {};
    }
    bool ShadowSlotFree() const
    {
        ATwinSceneManager* Manager = GetManager ? GetManager() : nullptr;
        if (!Manager) return false;
        int32 Total = 0, Shadowed = 0;
        Manager->CountPlacedLights(Total, Shadowed);
        return Shadowed < Manager->GetPlacedLightMaxShadowed();
    }
    FString ShadowLine() const
    {
        ATwinSceneManager* Manager = GetManager ? GetManager() : nullptr;
        if (!Manager) return FString();
        int32 Total = 0, Shadowed = 0;
        Manager->CountPlacedLights(Total, Shadowed);
        return FString::Printf(TEXT("%s（阴影灯 %d / %d）"), LightFlag(TEXT("cast_shadows"), false) ? TEXT("开") : TEXT("关"),
            Shadowed, Manager->GetPlacedLightMaxShadowed());
    }
    FString ShadowTip() const
    {
        if (LightFlag(TEXT("cast_shadows"), false) || ShadowSlotFree()) return TEXT("开阴影更真实，但更耗性能");
        ATwinSceneManager* Manager = GetManager ? GetManager() : nullptr;
        return Manager ? FString::Printf(TEXT("打开阴影的灯已达上限（%d / %d）"), Manager->GetPlacedLightMaxShadowed(),
            Manager->GetPlacedLightMaxShadowed()) : FString();
    }

    void Send(const TSharedRef<FJsonObject>& Change)
    {
        ATwinSceneManager* Manager = GetManager ? GetManager() : nullptr;
        ATwinInstance* Light = Selected();
        if (Manager && Light) Manager->UpdatePlacedLight(Light->GetInstanceId(), Change);
    }
    void SendLight(const TCHAR* Field, const TSharedRef<FJsonValue>& Value)
    {
        ATwinInstance* Light = Selected();
        const auto Current = Confirmed();
        if (!Light || !Current) return;
        // Show the new value at once; the save response (or a revert on failure) settles it.
        auto Preview = MakeShared<FJsonObject>();
        Preview->Values = Current->Values;
        Preview->SetField(Field, Value);
        Light->GetPlacedLight()->ApplyPreview(Preview);
        auto Patch = MakeShared<FJsonObject>();
        Patch->SetField(Field, Value);
        auto Change = MakeShared<FJsonObject>();
        Change->SetObjectField(TEXT("light"), Patch);
        Send(Change);
    }
    void SendName(const FString& Text)
    {
        ATwinInstance* Light = Selected();
        const FString Name = Text.TrimStartAndEnd();
        if (!Light || Name.IsEmpty() || Name == Light->GetTwinDisplayName())
        {
            if (Light) NameBox->SetText(FText::FromString(Light->GetTwinDisplayName()));
            return;
        }
        auto Change = MakeShared<FJsonObject>();
        Change->SetStringField(TEXT("display_name"), Name);
        Send(Change);
    }
    void RefreshZones()
    {
        ATwinSceneManager* Manager = GetManager ? GetManager() : nullptr;
        TArray<FString> Ids, Paths;
        if (Manager) Manager->GetLeafZones(Ids, Paths);
        ZoneOptionIds = {FString()};
        ZoneOptions = {MakeShared<FString>(TEXT("未分配"))};
        const FString Current = LightString(TEXT("zone_id"));
        int32 Chosen = 0;
        for (int32 Index = 0; Index < Ids.Num(); ++Index)
        {
            ZoneOptionIds.Add(Ids[Index]);
            ZoneOptions.Add(MakeShared<FString>(Paths[Index]));
            if (Ids[Index] == Current) Chosen = ZoneOptions.Num() - 1;
        }
        if (!Current.IsEmpty() && Chosen == 0)
        {
            // The room is not in the Tab panel's tree (yet): keep showing it rather than "未分配".
            ZoneOptionIds.Add(Current);
            ZoneOptions.Add(MakeShared<FString>(Current));
            Chosen = ZoneOptions.Num() - 1;
        }
        ZoneBox->RefreshOptions();
        ZoneBox->SetSelectedItem(ZoneOptions[Chosen]);
    }

    double AimValue(EField Field) const
    {
        ATwinInstance* Light = Selected();
        if (!Light) return 0.;
        const FRotator Rotation = Light->GetActorRotation();
        return Field == EField::Pitch ? Rotation.Pitch : Rotation.Yaw;
    }
    void BeginAim()
    {
        if (ATwinInstance* Light = Selected()) { bAiming = true; AimStart = Light->GetActorRotation(); }
    }
    void PreviewAim(EField Field, double Value)
    {
        ATwinInstance* Light = Selected();
        if (!bAiming || !Light) return;
        FRotator Rotation = Light->GetActorRotation();
        (Field == EField::Pitch ? Rotation.Pitch : Rotation.Yaw) = Value;
        Light->SetActorRotation(Rotation);
    }
    void CommitAim(EField Field, double Value)
    {
        ATwinInstance* Light = Selected();
        ATwinSceneManager* Manager = GetManager ? GetManager() : nullptr;
        if (!Light || !Manager) return;
        // One undo step per drag: put the start back, then record the final angle like the number panel.
        if (bAiming) Light->SetActorRotation(AimStart);
        bAiming = false;
        Manager->SetNumericTransform(Field, Value);
    }
};
}

TSharedRef<SWidget> MakePlacedLightPanel(TFunction<ATwinSceneManager*()> GetManager)
{
    return SNew(SOntoTwinPlacedLightPanel).Manager(MoveTemp(GetManager));
}
