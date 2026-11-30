#pragma once

#include "CoreMinimal.h"
#include "Components/SceneComponent.h"
#include "Dom/JsonObject.h"
#include "OntoTwinPlacedLight.generated.h"

class ULocalLightComponent;

/**
 * 4.7 NEW-16 placed lights.
 *
 * A placed light is an ATwinInstance of type ``ontotwin.placed_light``. Its
 * parameters arrive as the ``I3D_Light`` interface of the snapshot and are
 * saved by the backend in ``render_config.light``. The light shines along the
 * actor's +X axis (UE spot/rect convention), so the instance rotation is the
 * light direction.
 */
namespace OntoTwinPlacedLight
{
    ONTOTWINSYNC_API extern const TCHAR* const TypeRid;
    /** Library keys of the three built-in entries: ot.light.point / spot / rect. */
    ONTOTWINSYNC_API const TArray<FString>& LibraryKeys();
    ONTOTWINSYNC_API bool IsLightKey(const FString& Key);
    ONTOTWINSYNC_API FString LightTypeFromKey(const FString& Key);
    ONTOTWINSYNC_API FString TypeLabel(const FString& LightType);
    ONTOTWINSYNC_API TSharedRef<FJsonObject> DefaultLight(const FString& LightType);

    struct FColorPreset { const TCHAR* Id; const TCHAR* Label; };
    ONTOTWINSYNC_API TConstArrayView<FColorPreset> ColorPresets();
}

UCLASS(ClassGroup=(OntoTwin))
class ONTOTWINSYNC_API UOntoTwinPlacedLightComponent : public USceneComponent
{
    GENERATED_BODY()

public:
    /** Parameters confirmed by the backend (snapshot or save response). */
    void ApplyConfirmed(const TSharedPtr<FJsonObject>& Light);
    /** Show unsaved values while the user drags a control; RevertPreview() undoes it. */
    void ApplyPreview(const TSharedPtr<FJsonObject>& Light);
    void RevertPreview();

    const TSharedPtr<FJsonObject>& GetConfirmed() const { return Confirmed; }
    FString GetLightType() const;
    FString GetZoneId() const;
    /** cast_shadows as saved; counts against the shadow limit whether on or off. */
    bool HasShadowSetting() const;

protected:
    virtual void OnUnregister() override;

private:
    UPROPERTY(Transient)
    TObjectPtr<ULocalLightComponent> LightComponent;

    TSharedPtr<FJsonObject> Confirmed;
    FString BuiltType;
    bool bCountsShadowBudget = false;

    void Show(const TSharedPtr<FJsonObject>& Light);
    void SetShadowBudget(bool bCasting);
};

/**
 * Keeps virtual shadow maps from overflowing while shadowed placed lights exist
 * (product decision D37, 2026-11-29): page pool at least 8192 pages and up to
 * 32 shadowed lights per pixel; the previous values come back when the last
 * shadowed placed light goes away.
 */
struct ONTOTWINSYNC_API FOntoTwinPlacedLightShadowBudget
{
    static void Acquire();
    static void Release();
    static int32 ActiveCount();
};
