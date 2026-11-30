#include "ScenePresentation/OntoTwinPlacedLight.h"

#include "Components/PointLightComponent.h"
#include "Components/RectLightComponent.h"
#include "Components/SpotLightComponent.h"
#include "HAL/IConsoleManager.h"

DEFINE_LOG_CATEGORY_STATIC(LogOntoTwinPlacedLight, Log, All);

namespace OntoTwinPlacedLight
{
const TCHAR* const TypeRid = TEXT("ontotwin.placed_light");

namespace
{
const TCHAR* const KeyPrefix = TEXT("ot.light.");

struct FColorValue { const TCHAR* Id; float Kelvin; FLinearColor Color; };
// Whites by colour temperature, the rest as plain colours (PRD 3.2).
const FColorValue ColorValues[] = {
    {TEXT("warm_white"), 3000.f, FLinearColor::White},
    {TEXT("white"), 4500.f, FLinearColor::White},
    {TEXT("cool_white"), 6500.f, FLinearColor::White},
    {TEXT("red"), 0.f, FLinearColor(1.f, .15f, .1f)},
    {TEXT("green"), 0.f, FLinearColor(.15f, 1.f, .2f)},
    {TEXT("blue"), 0.f, FLinearColor(.15f, .35f, 1.f)},
    {TEXT("yellow"), 0.f, FLinearColor(1.f, .85f, .2f)},
};
const FColorPreset Presets[] = {
    {TEXT("warm_white"), TEXT("暖白")}, {TEXT("white"), TEXT("白")}, {TEXT("cool_white"), TEXT("冷白")},
    {TEXT("red"), TEXT("红")}, {TEXT("green"), TEXT("绿")}, {TEXT("blue"), TEXT("蓝")}, {TEXT("yellow"), TEXT("黄")},
};

double Number(const TSharedPtr<FJsonObject>& Light, const TCHAR* Field, double Fallback)
{
    double Value = Fallback;
    return Light.IsValid() && Light->TryGetNumberField(Field, Value) && FMath::IsFinite(Value) ? Value : Fallback;
}

bool Flag(const TSharedPtr<FJsonObject>& Light, const TCHAR* Field, bool Fallback)
{
    bool Value = Fallback;
    return Light.IsValid() && Light->TryGetBoolField(Field, Value) ? Value : Fallback;
}
}

const TArray<FString>& LibraryKeys()
{
    static const TArray<FString> Keys = {TEXT("ot.light.point"), TEXT("ot.light.spot"), TEXT("ot.light.rect")};
    return Keys;
}

bool IsLightKey(const FString& Key) { return LibraryKeys().Contains(Key); }

FString LightTypeFromKey(const FString& Key)
{
    return IsLightKey(Key) ? Key.RightChop(FCString::Strlen(KeyPrefix)) : FString();
}

FString TypeLabel(const FString& LightType)
{
    if (LightType == TEXT("spot")) return TEXT("射灯");
    if (LightType == TEXT("rect")) return TEXT("面光源");
    return TEXT("点光源");
}

TSharedRef<FJsonObject> DefaultLight(const FString& LightType)
{
    auto Light = MakeShared<FJsonObject>();
    const FString Type = LightType == TEXT("spot") || LightType == TEXT("rect") ? LightType : TEXT("point");
    Light->SetStringField(TEXT("light_type"), Type);
    Light->SetBoolField(TEXT("enabled"), true);
    Light->SetNumberField(TEXT("intensity_lm"), Type == TEXT("spot") ? 1200. : Type == TEXT("rect") ? 1000. : 800.);
    Light->SetStringField(TEXT("color"), TEXT("warm_white"));
    Light->SetNumberField(TEXT("radius_cm"), 1000.);
    Light->SetBoolField(TEXT("cast_shadows"), false);
    if (Type == TEXT("spot")) Light->SetNumberField(TEXT("cone_deg"), 30.);
    if (Type == TEXT("rect"))
    {
        Light->SetNumberField(TEXT("width_cm"), 100.);
        Light->SetNumberField(TEXT("height_cm"), 20.);
    }
    return Light;
}

TConstArrayView<FColorPreset> ColorPresets() { return Presets; }
}

// ── component ───────────────────────────────────────────────────────────────

void UOntoTwinPlacedLightComponent::ApplyConfirmed(const TSharedPtr<FJsonObject>& Light)
{
    if (!Light.IsValid()) return;
    Confirmed = Light;
    Show(Light);
}

void UOntoTwinPlacedLightComponent::ApplyPreview(const TSharedPtr<FJsonObject>& Light)
{
    if (Light.IsValid()) Show(Light);
}

void UOntoTwinPlacedLightComponent::RevertPreview()
{
    if (Confirmed.IsValid()) Show(Confirmed);
}

FString UOntoTwinPlacedLightComponent::GetLightType() const
{
    FString Type;
    if (Confirmed.IsValid()) Confirmed->TryGetStringField(TEXT("light_type"), Type);
    return Type.IsEmpty() ? BuiltType : Type;
}

FString UOntoTwinPlacedLightComponent::GetZoneId() const
{
    FString Zone;
    if (Confirmed.IsValid()) Confirmed->TryGetStringField(TEXT("zone_id"), Zone);
    return Zone;
}

bool UOntoTwinPlacedLightComponent::HasShadowSetting() const
{
    return OntoTwinPlacedLight::Flag(Confirmed, TEXT("cast_shadows"), false);
}

void UOntoTwinPlacedLightComponent::Show(const TSharedPtr<FJsonObject>& Light)
{
    using namespace OntoTwinPlacedLight;
    FString Type;
    Light->TryGetStringField(TEXT("light_type"), Type);
    if (Type != TEXT("spot") && Type != TEXT("rect")) Type = TEXT("point");
    if (!LightComponent || BuiltType != Type)
    {
        if (LightComponent) LightComponent->DestroyComponent();
        UClass* Class = Type == TEXT("spot") ? USpotLightComponent::StaticClass()
            : Type == TEXT("rect") ? URectLightComponent::StaticClass() : UPointLightComponent::StaticClass();
        LightComponent = NewObject<ULocalLightComponent>(GetOwner(), Class, NAME_None, RF_Transient);
        LightComponent->SetMobility(EComponentMobility::Movable);
        LightComponent->SetupAttachment(this);
        LightComponent->RegisterComponent();
        BuiltType = Type;
    }
    const bool bEnabled = Flag(Light, TEXT("enabled"), true);
    const bool bShadows = Flag(Light, TEXT("cast_shadows"), false);
    LightComponent->SetIntensityUnits(ELightUnits::Lumens);
    LightComponent->SetIntensity(FMath::Clamp(Number(Light, TEXT("intensity_lm"), 800.), 0., 100000.));
    LightComponent->SetAttenuationRadius(FMath::Clamp(Number(Light, TEXT("radius_cm"), 1000.), 50., 3000.));
    FString ColorId;
    Light->TryGetStringField(TEXT("color"), ColorId);
    const FColorValue* Color = &ColorValues[0];
    for (const FColorValue& Item : ColorValues)
        if (ColorId == Item.Id) Color = &Item;
    LightComponent->SetUseTemperature(Color->Kelvin > 0.f);
    if (Color->Kelvin > 0.f) LightComponent->SetTemperature(Color->Kelvin);
    LightComponent->SetLightColor(Color->Color);
    LightComponent->SetCastShadows(bShadows);
    LightComponent->SetVisibility(bEnabled);
    if (auto* Spot = Cast<USpotLightComponent>(LightComponent))
    {
        const float Cone = FMath::Clamp(Number(Light, TEXT("cone_deg"), 30.), 1., 89.);
        Spot->SetOuterConeAngle(Cone);
        Spot->SetInnerConeAngle(Cone * .75f);
    }
    if (auto* Rect = Cast<URectLightComponent>(LightComponent))
    {
        Rect->SetSourceWidth(FMath::Clamp(Number(Light, TEXT("width_cm"), 100.), 10., 1000.));
        Rect->SetSourceHeight(FMath::Clamp(Number(Light, TEXT("height_cm"), 20.), 10., 1000.));
    }
    SetShadowBudget(bEnabled && bShadows);
}

void UOntoTwinPlacedLightComponent::SetShadowBudget(bool bCasting)
{
    if (bCasting == bCountsShadowBudget) return;
    bCountsShadowBudget = bCasting;
    if (bCasting) FOntoTwinPlacedLightShadowBudget::Acquire();
    else FOntoTwinPlacedLightShadowBudget::Release();
}

void UOntoTwinPlacedLightComponent::OnUnregister()
{
    SetShadowBudget(false);
    Super::OnUnregister();
}

// ── shadow budget (D37) ─────────────────────────────────────────────────────

namespace
{
struct FRaisedCVar
{
    const TCHAR* Name;
    int32 Minimum;
    int32 Previous = 0;
    bool bRaised = false;
};
FRaisedCVar GShadowCVars[] = {
    {TEXT("r.Shadow.Virtual.MaxPhysicalPages"), 8192},
    {TEXT("r.Shadow.Virtual.OnePassProjection.MaxLightsPerPixel"), 32},
};
int32 GShadowedPlacedLights = 0;
}

void FOntoTwinPlacedLightShadowBudget::Acquire()
{
    if (GShadowedPlacedLights++ > 0) return;
    for (FRaisedCVar& Item : GShadowCVars)
    {
        IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Item.Name);
        if (!CVar) continue;
        Item.Previous = CVar->GetInt();
        Item.bRaised = Item.Previous < Item.Minimum;
        if (Item.bRaised) CVar->Set(Item.Minimum, ECVF_SetByCode);
    }
    UE_LOG(LogOntoTwinPlacedLight, Log, TEXT("[OT-PlacedLight] shadowed placed lights present: VSM pages %d, lights per pixel %d"),
        IConsoleManager::Get().FindConsoleVariable(GShadowCVars[0].Name) ? IConsoleManager::Get().FindConsoleVariable(GShadowCVars[0].Name)->GetInt() : -1,
        IConsoleManager::Get().FindConsoleVariable(GShadowCVars[1].Name) ? IConsoleManager::Get().FindConsoleVariable(GShadowCVars[1].Name)->GetInt() : -1);
}

void FOntoTwinPlacedLightShadowBudget::Release()
{
    if (GShadowedPlacedLights <= 0 || --GShadowedPlacedLights > 0) return;
    for (FRaisedCVar& Item : GShadowCVars)
    {
        IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Item.Name);
        if (CVar && Item.bRaised) CVar->Set(Item.Previous, ECVF_SetByCode);
        Item.bRaised = false;
    }
    UE_LOG(LogOntoTwinPlacedLight, Log, TEXT("[OT-PlacedLight] no shadowed placed lights: VSM settings restored"));
}

int32 FOntoTwinPlacedLightShadowBudget::ActiveCount() { return GShadowedPlacedLights; }
