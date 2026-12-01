#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "Engine/World.h"
#include "HttpModule.h"
#include "OntoTwinConnectionContext.h"
#include "SceneInteraction/TwinInteractionManagerComponent.h"
#include "TwinSceneManager.h"
#include "WebInteraction/OntoTwinWebInteractionComponent.h"

// BUG-35: DefaultGame.ini ProjectId is a fallback; a level's own binding wins, and a
// newly placed manager picks up the configured backend immediately.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FOntoTwinLevelBindingPriorityTest,
    "OntoTwin.Connection.LevelBindingPriority",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinLevelBindingPriorityTest::RunTest(const FString& Parameters)
{
    const TCHAR* Section = TEXT("OntoTwin.Connection");
    FString PreviousProject, PreviousUrl;
    const bool bHadProject = GConfig->GetString(Section, TEXT("ProjectId"), PreviousProject, GGameIni);
    const bool bHadUrl = GConfig->GetString(Section, TEXT("BackendBaseUrl"), PreviousUrl, GGameIni);
    GConfig->SetString(Section, TEXT("ProjectId"), TEXT("BUG35_configured"), GGameIni);
    GConfig->SetString(Section, TEXT("BackendBaseUrl"), TEXT("http://bug35.invalid:5501"), GGameIni);

    // Configured ProjectId still fills requests that carry no dataset yet.
    auto Plain = FHttpModule::Get().CreateRequest();
    OntoTwinConnectionContext::Apply(Plain, nullptr);
    TestEqual(TEXT("Configured ProjectId is the fallback"),
        Plain->GetHeader(TEXT("X-OntoTwin-Project-Id")), FString(TEXT("BUG35_configured")));

    // A dataset already resolved from the level's binding is not overwritten.
    auto Resolved = FHttpModule::Get().CreateRequest();
    Resolved->SetHeader(TEXT("X-OntoTwin-Project-Id"), TEXT("BUG35_level_bound"));
    OntoTwinConnectionContext::Apply(Resolved, nullptr);
    TestEqual(TEXT("Level binding wins over configured ProjectId"),
        Resolved->GetHeader(TEXT("X-OntoTwin-Project-Id")), FString(TEXT("BUG35_level_bound")));

    const auto Settings = UWorld::InitializationValues().AllowAudioPlayback(false)
        .CreatePhysicsScene(false).CreateNavigation(false).CreateAISystem(false);
    UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, NAME_None,
        nullptr, true, ERHIFeatureLevel::Num, &Settings);

    // A freshly placed manager reads the deployment config straight away.
    auto* Scene = World->SpawnActor<ATwinSceneManager>();
    TestEqual(TEXT("New manager uses configured backend"),
        Scene->BackendBaseUrl, FString(TEXT("http://bug35.invalid:5501")));
    TestEqual(TEXT("New manager starts from configured ProjectId"),
        Scene->GetBoundProjectId(), FString(TEXT("BUG35_configured")));

    // After binding_status reports this level bound to another dataset, every request uses it.
    Scene->BoundProjectId = TEXT("BUG35_level_bound");
    Scene->bRuntimeProjectBound = true;
    Scene->SceneId = TEXT("/Game/BUG35/OtherLevel");
    Scene->InteractionManager->SceneManager = Scene;
    auto InteractionReq = FHttpModule::Get().CreateRequest();
    Scene->InteractionManager->AddProjectHeaders(InteractionReq);
    TestEqual(TEXT("Interaction request keeps level dataset"),
        InteractionReq->GetHeader(TEXT("X-OntoTwin-Project-Id")), FString(TEXT("BUG35_level_bound")));
    Scene->WebInteractionManager->SceneManager = Scene;
    auto WebReq = FHttpModule::Get().CreateRequest();
    Scene->WebInteractionManager->AddProjectHeaders(WebReq);
    TestEqual(TEXT("Web request keeps level dataset"),
        WebReq->GetHeader(TEXT("X-OntoTwin-Project-Id")), FString(TEXT("BUG35_level_bound")));

    World->DestroyWorld(false);
    if (bHadProject) GConfig->SetString(Section, TEXT("ProjectId"), *PreviousProject, GGameIni);
    else GConfig->RemoveKey(Section, TEXT("ProjectId"), GGameIni);
    if (bHadUrl) GConfig->SetString(Section, TEXT("BackendBaseUrl"), *PreviousUrl, GGameIni);
    else GConfig->RemoveKey(Section, TEXT("BackendBaseUrl"), GGameIni);
    return true;
}
#endif
