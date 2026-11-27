#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Button.h"
#include "Components/TextBlock.h"
#include "Engine/World.h"
#include "HttpModule.h"
#include "OntoTwinConnectionContext.h"
#include "SceneInteraction/Minimap/TwinMinimapAnchor.h"
#include "SceneInteraction/TwinInteractionManagerComponent.h"
#include "SceneInteraction/TwinRoamingCharacter.h"
#include "SceneInteraction/TwinRoamingSpawnAnchor.h"
#include "TwinSceneManager.h"
#include "UI/OntoTwinLevelStatusBannerWidget.h"
#include "WebInteraction/OntoTwinWebInteractionComponent.h"
#include "Widgets/SWidget.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FOntoTwinUnboundLevelStandaloneTest,
    "OntoTwin.Connection.UnboundLevelStandalone",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinUnboundLevelStandaloneTest::RunTest(const FString& Parameters)
{
    const TCHAR* Section = TEXT("OntoTwin.Connection");
    FString PreviousProject;
    const bool bHadProject = GConfig->GetString(Section, TEXT("ProjectId"), PreviousProject, GGameIni);
    GConfig->SetString(Section, TEXT("ProjectId"), TEXT(""), GGameIni);

    const auto Settings = UWorld::InitializationValues().AllowAudioPlayback(false)
        .CreatePhysicsScene(false).CreateNavigation(false).CreateAISystem(false);
    UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, NAME_None,
        nullptr, true, ERHIFeatureLevel::Num, &Settings);

    // 1. Banner widget states and hit-test rules
    auto* Banner = NewObject<UOntoTwinLevelStatusBannerWidget>(World);
    const TSharedRef<SWidget> BannerSlate = Banner->TakeWidget();
    BannerSlate->SlatePrepass(1.0f);
    TestEqual(TEXT("Banner starts collapsed"), Banner->GetVisibility(), ESlateVisibility::Collapsed);

    Banner->SetBannerState(EOntoTwinLevelBannerKind::Unbound, TEXT("该关卡尚未绑定数据集"));
    BannerSlate->SlatePrepass(1.0f);
    TestEqual(TEXT("Banner becomes SelfHitTestInvisible when unbound"),
        Banner->GetVisibility(), ESlateVisibility::SelfHitTestInvisible);
    auto* CloseButton = Cast<UButton>(Banner->WidgetTree->FindWidget(TEXT("BannerCloseButton")));
    TestNotNull(TEXT("Banner close button exists"), CloseButton);
    TestTrue(TEXT("Banner close button is bound"), CloseButton && CloseButton->OnClicked.IsBound());

    // 2. SceneManager standalone suspension vs bound resumption
    auto* Scene = World->SpawnActor<ATwinSceneManager>();
    Scene->SceneId = TEXT("/Game/StandardScenes/Maps/BlankSite");
    Scene->EnterStandaloneLevelReadyState(
        EOntoTwinLevelBannerKind::Unbound,
        TEXT("该关卡尚未绑定数据集"));
    TestTrue(TEXT("Standalone state suspends full-screen loading widget"),
        Scene->bStartupLoadingSuspended);
    TestTrue(TEXT("Interaction manager receives standalone readiness"),
        Scene->InteractionManager && Scene->InteractionManager->bSceneStandaloneReady);
    Scene->bLevelStatusBannerDismissedByUser = true;
    Scene->UpdateLevelStatusBanner(EOntoTwinLevelBannerKind::Hidden, FString());
    Scene->UpdateLevelStatusBanner(EOntoTwinLevelBannerKind::Unbound, TEXT("该关卡尚未绑定数据集"));
    TestTrue(TEXT("User dismissal survives periodic unbound re-checks"),
        Scene->bLevelStatusBannerDismissedByUser);

    // Web feedback message uses explicit unbound text
    Scene->RuntimeBindingMode = TEXT("unbound");
    Scene->bRuntimeProjectBound = false;
    Scene->InteractionManager->SceneManager = Scene;
    Scene->InteractionManager->CompleteWebOpen(false, TEXT("fallback"), false);
    TestTrue(TEXT("Unbound web open message mentions unbound dataset"),
        Scene->InteractionManager->LastWebInteractionMessage.Contains(TEXT("尚未绑定数据集")));

    // 3. Dynamic BoundProjectId and SceneId propagation to Interaction & Web headers
    Scene->BoundProjectId = TEXT("ACCEPT48_dynamic_bound_proj");
    Scene->bRuntimeProjectBound = true;
    auto InteractionReq = FHttpModule::Get().CreateRequest();
    Scene->InteractionManager->AddProjectHeaders(InteractionReq);
    TestEqual(TEXT("Interaction request carries dynamic BoundProjectId"),
        InteractionReq->GetHeader(TEXT("X-OntoTwin-Project-Id")),
        FString(TEXT("ACCEPT48_dynamic_bound_proj")));
    TestEqual(TEXT("Interaction request carries SceneId"),
        InteractionReq->GetHeader(TEXT("X-OntoTwin-UE-Scene-Id")),
        FString(TEXT("/Game/StandardScenes/Maps/BlankSite")));

    Scene->WebInteractionManager->SceneManager = Scene;
    auto WebReq = FHttpModule::Get().CreateRequest();
    Scene->WebInteractionManager->AddProjectHeaders(WebReq);
    TestEqual(TEXT("Web interaction request carries dynamic BoundProjectId"),
        WebReq->GetHeader(TEXT("X-OntoTwin-Project-Id")),
        FString(TEXT("ACCEPT48_dynamic_bound_proj")));
    TestEqual(TEXT("Web interaction request carries SceneId"),
        WebReq->GetHeader(TEXT("X-OntoTwin-UE-Scene-Id")),
        FString(TEXT("/Game/StandardScenes/Maps/BlankSite")));

    // 4. Local fallback config picks up level spawn anchor and minimap anchor
    auto* SpawnAnchor = World->SpawnActor<ATwinRoamingSpawnAnchor>(
        FVector(120.0f, -340.0f, 50.0f), FRotator(0.0f, 90.0f, 0.0f));
    SpawnAnchor->SpawnId = TEXT("spawn.character.default");
    auto* MinimapAnchor = World->SpawnActor<ATwinMinimapAnchor>();
    MinimapAnchor->MinimapId = TEXT("minimap.default");

    FTwinRoamingRuntimeConfig LocalConfig;
    FString FallbackError;
    const bool bBuilt = Scene->InteractionManager->BuildLocalFallbackConfig(LocalConfig, FallbackError);
    AddInfo(FString::Printf(TEXT("LocalFallback built=%d character=%s primary=%s error=%s"),
        bBuilt ? 1 : 0, *LocalConfig.CharacterId, *LocalConfig.CharacterPrimaryAssetId, *FallbackError));
    TestTrue(TEXT("Local fallback resolves installed TwinCharacter"), bBuilt);
    if (bBuilt)
    {
        TestTrue(TEXT("Local fallback enables roaming"), LocalConfig.bEnabled);
        TestTrue(TEXT("Local fallback enables minimap when anchor exists"), LocalConfig.bMinimapEnabled);
        TestTrue(TEXT("Local fallback uses level spawn anchor"), LocalConfig.bSpawnFromAnchor);
        TestEqual(TEXT("Local fallback uses spawn.character.default"),
            LocalConfig.SpawnAnchorId, FString(TEXT("spawn.character.default")));

        Scene->InteractionManager->CurrentConfig = LocalConfig;
        FString AssetError;
        UTwinCharacterAsset* ResolvedAsset = Scene->InteractionManager->ResolveCharacterAsset(AssetError);
        TestNotNull(TEXT("Selected local fallback character asset loads"), ResolvedAsset);
        auto* TestCharacter = World->SpawnActor<ATwinRoamingCharacter>();
        FString ApplyError;
        const bool bApplied = TestCharacter && ResolvedAsset
            && TestCharacter->ApplyCharacterAsset(ResolvedAsset, ApplyError);
        AddInfo(FString::Printf(TEXT("ApplyCharacterAsset ok=%d error=%s"), bApplied ? 1 : 0, *ApplyError));
        TestTrue(TEXT("Selected local fallback character passes ApplyCharacterAsset"), bApplied);
    }

    World->DestroyWorld(false);
    if (bHadProject) GConfig->SetString(Section, TEXT("ProjectId"), *PreviousProject, GGameIni);
    else GConfig->RemoveKey(Section, TEXT("ProjectId"), GGameIni);
    return true;
}
#endif
