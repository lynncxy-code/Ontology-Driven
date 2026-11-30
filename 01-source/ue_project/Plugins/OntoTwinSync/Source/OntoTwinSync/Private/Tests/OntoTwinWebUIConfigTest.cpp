#if WITH_DEV_AUTOMATION_TESTS
#include "WebInteraction/OntoTwinWebUIConfig.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FOntoTwinWebUIConfigTest,
	"OntoTwin.WebUI.UnlicensedDefaultConfig",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOntoTwinWebUIConfigTest::RunTest(const FString& Parameters)
{
	FString Out;
	TestTrue(TEXT("Empty DefaultGame.ini adds WebUI unlicensed default"),
		OntoTwinWebUIConfig::ApplyUnlicensedDefaultToIniText(TEXT(""), Out));
	TestEqual(TEXT("Empty DefaultGame.ini output"),
		Out,
		FString(TEXT("[/Script/WebUI.WebInterfaceSettings]\r\nbForceDisableAcceleratedPaint=True\r\n")));

	FString SecondPass;
	TestFalse(TEXT("Idempotent when already configured"),
		OntoTwinWebUIConfig::ApplyUnlicensedDefaultToIniText(Out, SecondPass));
	TestEqual(TEXT("Second pass leaves text unchanged"), SecondPass, Out);

	const FString WithComments = TEXT("[OntoTwin.Connection]\n# preserve comment\nBackendBaseUrl=\"http://127.0.0.1:5501\"\n");
	TestTrue(TEXT("Appends section while preserving existing comments and LF newlines"),
		OntoTwinWebUIConfig::ApplyUnlicensedDefaultToIniText(WithComments, Out));
	TestTrue(TEXT("Preserves existing comment"), Out.Contains(TEXT("# preserve comment")));
	TestTrue(TEXT("Appends WebUI section"),
		Out.EndsWith(TEXT("\n\n[/Script/WebUI.WebInterfaceSettings]\nbForceDisableAcceleratedPaint=True\n")));

	const FString Licensed = TEXT("[/Script/WebUI.WebInterfaceSettings]\nLicenseKey=\"ABCDEF012345\"\nProjectKey=\"112233\"\n");
	TestFalse(TEXT("Respects existing non-empty LicenseKey"),
		OntoTwinWebUIConfig::ApplyUnlicensedDefaultToIniText(Licensed, Out));
	TestEqual(TEXT("Licensed text untouched"), Out, Licensed);

	const FString ExplicitFalse = TEXT("[/Script/WebUI.WebInterfaceSettings]\nbForceDisableAcceleratedPaint=False\n");
	TestFalse(TEXT("Respects explicit bForceDisableAcceleratedPaint=False"),
		OntoTwinWebUIConfig::ApplyUnlicensedDefaultToIniText(ExplicitFalse, Out));
	TestEqual(TEXT("Explicit False text untouched"), Out, ExplicitFalse);

	const FString PartialSection = TEXT("[/Script/WebUI.WebInterfaceSettings]\nbCopySubresourceRegion=False\n");
	TestTrue(TEXT("Inserts key into existing WebInterfaceSettings section"),
		OntoTwinWebUIConfig::ApplyUnlicensedDefaultToIniText(PartialSection, Out));
	TestEqual(TEXT("Existing section updated in place"),
		Out,
		FString(TEXT("[/Script/WebUI.WebInterfaceSettings]\nbForceDisableAcceleratedPaint=True\nbCopySubresourceRegion=False\n")));

	return true;
}
#endif
