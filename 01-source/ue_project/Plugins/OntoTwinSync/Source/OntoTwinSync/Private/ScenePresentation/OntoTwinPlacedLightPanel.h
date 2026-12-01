#pragma once

#include "CoreMinimal.h"
#include "Widgets/SWidget.h"

class ATwinSceneManager;

/** F10 property section for the selected placed light (4.7 NEW-16). Collapsed otherwise. */
TSharedRef<SWidget> MakePlacedLightPanel(TFunction<ATwinSceneManager*()> GetManager);

/** F10 model-library roster of placed lights: locate camera and delete (OPT-14). */
TSharedRef<SWidget> MakePlacedLightRoster(TFunction<ATwinSceneManager*()> GetManager);
