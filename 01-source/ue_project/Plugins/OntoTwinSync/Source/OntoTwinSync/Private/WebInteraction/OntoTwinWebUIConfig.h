#pragma once

#include "CoreMinimal.h"

namespace OntoTwinWebUIConfig
{
	/**
	 * Pure INI text helper: ensures [/Script/WebUI.WebInterfaceSettings] sets
	 * bForceDisableAcceleratedPaint=True unless LicenseKey (non-empty) or an
	 * explicit bForceDisableAcceleratedPaint entry already exists in that section.
	 * Returns true if OutText differs from InText.
	 */
	bool ApplyUnlicensedDefaultToIniText(const FString& InText, FString& OutText);

#if WITH_EDITOR
	/**
	 * Persists bForceDisableAcceleratedPaint=True into the host project's
	 * Config/DefaultGame.ini (and updates GGameIni + WebInterfaceSettings CDO)
	 * when the project has neither a WebUI LicenseKey nor an explicit setting.
	 */
	bool EnsureProjectDefaultGameIniConfigured();
#endif
}
