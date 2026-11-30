#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "ScenePresentation/OntoTwinPlacedLight.h"
#include "TwinInstance.h"

#include "Components/PointLightComponent.h"
#include "Components/RectLightComponent.h"
#include "Components/SpotLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"

namespace
{
struct FPlacedLightTestWorld
{
    UWorld* World = nullptr;
    FPlacedLightTestWorld()
    {
        const auto Settings = UWorld::InitializationValues().AllowAudioPlayback(false)
            .CreatePhysicsScene(false).CreateNavigation(false).CreateAISystem(false);
        World = UWorld::CreateWorld(EWorldType::Game, false, NAME_None, nullptr, true, ERHIFeatureLevel::Num, &Settings);
    }
    ~FPlacedLightTestWorld() { World->DestroyWorld(false); }
};

TSharedPtr<FJsonObject> LightSnapshot(const FString& Id, const TSharedRef<FJsonObject>& Light)
{
    auto Spatial = MakeShared<FJsonObject>();
    Spatial->SetNumberField(TEXT("translation_x"), 100.);
    Spatial->SetNumberField(TEXT("translation_y"), 0.);
    Spatial->SetNumberField(TEXT("translation_z"), 380.);
    Spatial->SetNumberField(TEXT("rotation_y"), -90.);
    auto Interfaces = MakeShared<FJsonObject>();
    Interfaces->SetObjectField(TEXT("I3D_Spatial"), Spatial);
    Interfaces->SetObjectField(TEXT("I3D_Light"), Light);
    auto Snapshot = MakeShared<FJsonObject>();
    Snapshot->SetStringField(TEXT("instanceId"), Id);
    Snapshot->SetStringField(TEXT("objectTypeRid"), OntoTwinPlacedLight::TypeRid);
    Snapshot->SetStringField(TEXT("displayName"), TEXT("射灯 01"));
    Snapshot->SetObjectField(TEXT("interfaces"), Interfaces);
    return Snapshot;
}

int32 CVarInt(const TCHAR* Name)
{
    IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name);
    return CVar ? CVar->GetInt() : -1;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinPlacedLightLibraryTest,
    "OntoTwin.PlacedLight.LibraryKeysAndDefaults",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinPlacedLightLibraryTest::RunTest(const FString& Parameters)
{
    using namespace OntoTwinPlacedLight;
    TestEqual(TEXT("Three built-in entries"), LibraryKeys().Num(), 3);
    TestTrue(TEXT("Spot key recognised"), IsLightKey(TEXT("ot.light.spot")));
    TestFalse(TEXT("Model keys are not lights"), IsLightKey(TEXT("models:AGV.glb")));
    TestEqual(TEXT("Type from key"), LightTypeFromKey(TEXT("ot.light.rect")), FString(TEXT("rect")));
    TestEqual(TEXT("Label"), TypeLabel(TEXT("spot")), FString(TEXT("射灯")));
    const auto Spot = DefaultLight(TEXT("spot"));
    TestEqual(TEXT("Spot default intensity"), Spot->GetNumberField(TEXT("intensity_lm")), 1200.);
    TestEqual(TEXT("Spot default cone"), Spot->GetNumberField(TEXT("cone_deg")), 30.);
    TestFalse(TEXT("Shadows off by default"), Spot->GetBoolField(TEXT("cast_shadows")));
    TestEqual(TEXT("Seven colour presets"), ColorPresets().Num(), 7);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinPlacedLightSnapshotTest,
    "OntoTwin.PlacedLight.SnapshotBuildsLightAndShadowBudget",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinPlacedLightSnapshotTest::RunTest(const FString& Parameters)
{
    FPlacedLightTestWorld Test;
    ATwinInstance* Instance = Test.World->SpawnActor<ATwinInstance>();
    Instance->PrepareAsPlacedLight();
    Instance->InitializeTwin(TEXT("light-1"), FString(), TEXT("http://127.0.0.1:9"), FString(), FString());

    auto Light = OntoTwinPlacedLight::DefaultLight(TEXT("spot"));
    Light->SetNumberField(TEXT("intensity_lm"), 30000.);
    Light->SetStringField(TEXT("color"), TEXT("cool_white"));
    Light->SetNumberField(TEXT("cone_deg"), 20.);
    Instance->ApplySnapshot(LightSnapshot(TEXT("light-1"), Light));

    TestTrue(TEXT("Instance knows it is a light"), Instance->IsPlacedLight());
    USpotLightComponent* Spot = Instance->FindComponentByClass<USpotLightComponent>();
    if (!TestNotNull(TEXT("Spot light component created"), Spot)) return false;
    TestEqual(TEXT("Movable"), Spot->Mobility.GetValue(), EComponentMobility::Movable);
    TestEqual(TEXT("Lumens"), Spot->IntensityUnits, ELightUnits::Lumens);
    TestEqual(TEXT("Intensity"), Spot->Intensity, 30000.f);
    TestTrue(TEXT("Cool white uses temperature"), Spot->bUseTemperature != 0 && FMath::IsNearlyEqual(Spot->Temperature, 6500.f));
    TestEqual(TEXT("Cone"), Spot->OuterConeAngle, 20.f);
    TestTrue(TEXT("Facing down from the snapshot rotation"),
        Instance->GetActorForwardVector().Equals(FVector(0, 0, -1), 0.01));

    Instance->SetPlacedLightEditorVisible(false);
    const UStaticMeshComponent* Bulb = nullptr;
    for (UStaticMeshComponent* Mesh : TInlineComponentArray<UStaticMeshComponent*>(Instance))
        if (Mesh->GetFName() == TEXT("PlacedLightBulb")) Bulb = Mesh;
    if (TestNotNull(TEXT("Bulb icon"), Bulb))
    {
        TestFalse(TEXT("Icon hidden outside F10"), Bulb->IsVisible());
        TestFalse(TEXT("Icon never casts shadows"), Bulb->CastShadow != 0);
        TestTrue(TEXT("Icon stays 25 cm whatever the actor scale"), Bulb->GetRelativeScale3D().Equals(FVector(.25)));
        Instance->SetPlacedLightEditorVisible(true);
        TestTrue(TEXT("Icon shown in F10"), Bulb->IsVisible());
        TestTrue(TEXT("Icon clickable in F10"), Bulb->GetCollisionEnabled() != ECollisionEnabled::NoCollision);
        Instance->SetPlacedLightEditorVisible(false);
    }

    // Preview shows unsaved values; revert goes back to what was confirmed.
    auto Preview = OntoTwinPlacedLight::DefaultLight(TEXT("spot"));
    Preview->SetBoolField(TEXT("enabled"), false);
    Instance->GetPlacedLight()->ApplyPreview(Preview);
    TestFalse(TEXT("Preview switches the light off"), Spot->IsVisible());
    Instance->GetPlacedLight()->RevertPreview();
    TestTrue(TEXT("Revert switches it back on"), Spot->IsVisible());

    // Shadow budget (D37): raised while a shadowed light exists, restored afterwards.
    const int32 Pages = CVarInt(TEXT("r.Shadow.Virtual.MaxPhysicalPages"));
    const int32 PerPixel = CVarInt(TEXT("r.Shadow.Virtual.OnePassProjection.MaxLightsPerPixel"));
    Light->SetBoolField(TEXT("cast_shadows"), true);
    Instance->ApplySnapshot(LightSnapshot(TEXT("light-1"), Light));
    TestTrue(TEXT("Shadow setting counted"), Instance->GetPlacedLight()->HasShadowSetting());
    TestEqual(TEXT("One shadowed light"), FOntoTwinPlacedLightShadowBudget::ActiveCount(), 1);
    TestTrue(TEXT("Page pool at least 8192"), CVarInt(TEXT("r.Shadow.Virtual.MaxPhysicalPages")) >= 8192);
    TestTrue(TEXT("At least 32 lights per pixel"), CVarInt(TEXT("r.Shadow.Virtual.OnePassProjection.MaxLightsPerPixel")) >= 32);
    Light->SetBoolField(TEXT("enabled"), false);
    Instance->ApplySnapshot(LightSnapshot(TEXT("light-1"), Light));
    TestEqual(TEXT("Switched-off light releases the budget"), FOntoTwinPlacedLightShadowBudget::ActiveCount(), 0);
    TestEqual(TEXT("Page pool restored"), CVarInt(TEXT("r.Shadow.Virtual.MaxPhysicalPages")), Pages);
    TestEqual(TEXT("Per pixel restored"), CVarInt(TEXT("r.Shadow.Virtual.OnePassProjection.MaxLightsPerPixel")), PerPixel);
    Light->SetBoolField(TEXT("enabled"), true);
    Instance->ApplySnapshot(LightSnapshot(TEXT("light-1"), Light));
    Instance->Destroy();
    TestEqual(TEXT("Destroying the light releases the budget"), FOntoTwinPlacedLightShadowBudget::ActiveCount(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOntoTwinPlacedLightTypesTest,
    "OntoTwin.PlacedLight.PointAndRect",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinPlacedLightTypesTest::RunTest(const FString& Parameters)
{
    FPlacedLightTestWorld Test;
    ATwinInstance* Rect = Test.World->SpawnActor<ATwinInstance>();
    auto RectLight = OntoTwinPlacedLight::DefaultLight(TEXT("rect"));
    RectLight->SetNumberField(TEXT("width_cm"), 300.);
    RectLight->SetStringField(TEXT("color"), TEXT("red"));
    Rect->ApplySnapshot(LightSnapshot(TEXT("light-r"), RectLight));
    URectLightComponent* Panel = Rect->FindComponentByClass<URectLightComponent>();
    if (!TestNotNull(TEXT("Rect light from snapshot alone"), Panel)) return false;
    TestEqual(TEXT("Rect width"), Panel->SourceWidth, 300.f);
    TestFalse(TEXT("Red is a plain colour"), Panel->bUseTemperature != 0);

    ATwinInstance* Point = Test.World->SpawnActor<ATwinInstance>();
    TestTrue(TEXT("Preview of a library key"), Point->InitializePlacementPreview(TEXT("ot.light.point")));
    UPointLightComponent* Bulb = Point->FindComponentByClass<UPointLightComponent>();
    if (!TestNotNull(TEXT("Point preview light"), Bulb)) return false;
    TestEqual(TEXT("Point default 800 lm"), Bulb->Intensity, 800.f);
    TestEqual(TEXT("Radius"), Bulb->AttenuationRadius, 1000.f);
    return true;
}
#endif
