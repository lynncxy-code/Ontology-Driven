// 4.7 NEW-16 placed lights: placement confirm, limits, rooms and immediate saves.
#include "TwinSceneManager.h"
#include "TwinInstance.h"
#include "OntoTwinRuntimeEditorPanel.h"
#include "RuntimeEditor/TwinRuntimeEditorCameraPawn.h"
#include "ScenePresentation/OntoTwinPlacedLight.h"
#include "SceneInteraction/OntoTwinRuntimeDockWidget.h"
#include "SceneInteraction/TwinInteractionManagerComponent.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "Serialization/JsonSerializer.h"

DEFINE_LOG_CATEGORY_STATIC(LogOntoTwinPlacedLightManager, Log, All);

namespace
{
FString ResponseMessage(const FHttpResponsePtr& Response, const TSharedPtr<FJsonObject>& Root, const TCHAR* Fallback)
{
    FString Message;
    if (Root) Root->TryGetStringField(TEXT("message"), Message);
    if (Message.IsEmpty() && Root)
    {
        const TArray<TSharedPtr<FJsonValue>>* Fields = nullptr;
        if (Root->TryGetArrayField(TEXT("fields"), Fields) && Fields && Fields->Num() > 0)
        {
            const TSharedPtr<FJsonObject> First = (*Fields)[0]->AsObject();
            if (First) First->TryGetStringField(TEXT("message"), Message);
        }
    }
    return Message.IsEmpty() ? FString(Fallback) : Message;
}
}

ATwinInstance* ATwinSceneManager::GetSelectedPlacedLight() const
{
    return RuntimeSelectedInstances.Num() == 1 && IsValid(RuntimeSelectedInstances[0])
        && RuntimeSelectedInstances[0]->IsPlacedLight() ? RuntimeSelectedInstances[0] : nullptr;
}

void ATwinSceneManager::CountPlacedLights(int32& OutTotal, int32& OutShadowed) const
{
    OutTotal = OutShadowed = 0;
    for (const auto& Pair : InstanceRegistry)
    {
        const ATwinInstance* Instance = Pair.Value;
        if (!IsValid(Instance) || !Instance->IsPlacedLight()) continue;
        ++OutTotal;
        if (Instance->GetPlacedLight()->HasShadowSetting()) ++OutShadowed;
    }
}

void ATwinSceneManager::GetPlacedLightsList(TArray<FPlacedLightListItem>& OutItems) const
{
    OutItems.Reset();
    TArray<FString> ZoneIds, ZonePaths;
    GetLeafZones(ZoneIds, ZonePaths);
    TMap<FString, FString> ZoneMap;
    for (int32 Index = 0; Index < ZoneIds.Num() && Index < ZonePaths.Num(); ++Index)
        ZoneMap.Add(ZoneIds[Index], ZonePaths[Index]);

    for (const auto& Pair : InstanceRegistry)
    {
        const ATwinInstance* Instance = Pair.Value;
        if (!IsValid(Instance) || !Instance->IsPlacedLight()) continue;
        const UOntoTwinPlacedLightComponent* Light = Instance->GetPlacedLight();
        FPlacedLightListItem Item;
        Item.Id = Instance->GetInstanceId();
        Item.DisplayName = Instance->GetTwinDisplayName();
        if (Item.DisplayName.IsEmpty()) Item.DisplayName = Item.Id;
        Item.LightType = Light ? Light->GetLightType() : TEXT("point");
        const FString ZoneId = Light ? Light->GetZoneId() : FString();
        if (!ZoneId.IsEmpty()) Item.ZonePath = ZoneMap.Contains(ZoneId) ? ZoneMap[ZoneId] : ZoneId;
        Item.bCastShadows = Light && Light->HasShadowSetting();
        Item.bEnabled = true;
        if (Light && Light->GetConfirmed().IsValid())
            Light->GetConfirmed()->TryGetBoolField(TEXT("enabled"), Item.bEnabled);
        OutItems.Add(MoveTemp(Item));
    }
    OutItems.Sort([](const FPlacedLightListItem& A, const FPlacedLightListItem& B)
    {
        const bool bAUnassigned = A.ZonePath.IsEmpty();
        const bool bBUnassigned = B.ZonePath.IsEmpty();
        if (bAUnassigned != bBUnassigned) return !bAUnassigned;
        if (A.ZonePath != B.ZonePath) return A.ZonePath < B.ZonePath;
        if (A.DisplayName != B.DisplayName) return A.DisplayName < B.DisplayName;
        return A.Id < B.Id;
    });
}

bool ATwinSceneManager::FocusPlacedLight(const FString& InstanceId)
{
    ATwinInstance* Light = InstanceRegistry.FindRef(InstanceId);
    if (!IsValid(Light) || !Light->IsPlacedLight()) return false;
    CancelModelPlacement();
    SelectRuntimeInstance(Light, false);

    const FVector Target = Light->GetActorLocation();
    const FVector LightForward = Light->GetActorForwardVector().GetSafeNormal();
    FVector ViewOffset;
    if (FMath::Abs(LightForward.Z) < 0.7f && !LightForward.IsNearlyZero())
    {
        // Wall light: stand on the room side along its outward normal.
        ViewOffset = LightForward * 220.f + FVector(0.f, 0.f, 25.f);
    }
    else
    {
        // Ceiling or floor light: approach from the current camera's horizontal angle.
        FVector HorizDir(-1.f, 0.f, 0.f);
        if (RuntimeEditorCameraPawn && IsValid(RuntimeEditorCameraPawn))
        {
            const FVector Delta = (RuntimeEditorCameraPawn->GetActorLocation() - Target).GetSafeNormal2D();
            if (!Delta.IsNearlyZero()) HorizDir = Delta;
        }
        const float VerticalOffset = LightForward.Z < 0.f ? -90.f : 110.f;
        ViewOffset = HorizDir * 220.f + FVector(0.f, 0.f, VerticalOffset);
    }
    const FVector CameraLocation = Target + ViewOffset;
    const FRotator CameraRotation = (Target - CameraLocation).Rotation();
    if (RuntimeEditorCameraPawn && IsValid(RuntimeEditorCameraPawn))
    {
        RuntimeEditorCameraPawn->FocusToTransform(FTransform(CameraRotation, CameraLocation), 0.35f);
        if (APlayerController* PC = UGameplayStatics::GetPlayerController(this, 0))
            PC->SetControlRotation(CameraRotation);
        return true;
    }
    FocusManagedInstance(Light);
    return true;
}

bool ATwinSceneManager::DeletePlacedLightById(const FString& InstanceId)
{
    if (!CanPlaceRuntimeModel() || bRuntimeEditSaving) return false;
    ATwinInstance* Light = InstanceRegistry.FindRef(InstanceId);
    if (!IsValid(Light) || !Light->IsPlacedLight()) return false;
    CancelModelPlacement();
    SelectRuntimeInstance(Light, false);
    DeleteSelectedObjects();
    return true;
}

bool ATwinSceneManager::CanAddPlacedLight(FString& OutReason) const
{
    int32 Total = 0, Shadowed = 0;
    CountPlacedLights(Total, Shadowed);
    if (Total < PlacedLightMax) return true;
    OutReason = FString::Printf(TEXT("已达上限（%d / %d）"), Total, PlacedLightMax);
    return false;
}

void ATwinSceneManager::ApplyPlacedLightLimits(const TSharedPtr<FJsonObject>& Environment)
{
    const TSharedPtr<FJsonObject>* Limits = nullptr;
    if (!Environment.IsValid() || !Environment->TryGetObjectField(TEXT("placed_light_limits"), Limits) || !Limits) return;
    int32 MaxLights = PlacedLightMax, MaxShadowed = PlacedLightMaxShadowed;
    (*Limits)->TryGetNumberField(TEXT("max_lights"), MaxLights);
    (*Limits)->TryGetNumberField(TEXT("max_shadowed"), MaxShadowed);
    MaxLights = FMath::Clamp(MaxLights, 0, 128);
    MaxShadowed = FMath::Clamp(MaxShadowed, 0, 16);
    if (MaxLights == PlacedLightMax && MaxShadowed == PlacedLightMaxShadowed) return;
    PlacedLightMax = MaxLights;
    PlacedLightMaxShadowed = MaxShadowed;
    UE_LOG(LogOntoTwinPlacedLightManager, Log, TEXT("[OT-PlacedLight] limits %d lights, %d shadowed"), MaxLights, MaxShadowed);
}

FString ATwinSceneManager::GetCurrentLeafZoneId() const
{
    const auto* Dock = InteractionManager ? InteractionManager->GetRuntimeDock() : nullptr;
    return Dock ? Dock->GetCurrentLeafZoneId() : FString();
}

void ATwinSceneManager::GetLeafZones(TArray<FString>& OutIds, TArray<FString>& OutPaths) const
{
    OutIds.Reset();
    OutPaths.Reset();
    if (const auto* Dock = InteractionManager ? InteractionManager->GetRuntimeDock() : nullptr)
        Dock->GetLeafZones(OutIds, OutPaths);
}

void ATwinSceneManager::RefreshPlacedLightIcons()
{
    for (const auto& Pair : InstanceRegistry)
        if (IsValid(Pair.Value) && Pair.Value->IsPlacedLight())
            Pair.Value->SetPlacedLightEditorVisible(bRuntimeEditMode);
}

void ATwinSceneManager::ConfirmLightPlacement()
{
    if (!PlacementPreview || bPlacementSending) return;
    if (!bRuntimeCanSave || BoundProjectId.IsEmpty() || BoundProjectId != PlacementProjectId)
    {
        if (RuntimeEditorPanel) RuntimeEditorPanel->ShowToast(TEXT("请先为当前关卡绑定可写数据集，再摆放灯"), EOntoTwinRuntimeToastType::Warning);
        return;
    }
    const FString LightType = OntoTwinPlacedLight::LightTypeFromKey(PlacementModelKey);
    const FVector Location = PlacementPreview->GetActorLocation();
    const FRotator Rotation = PlacementPreview->GetActorRotation();
    const FString ZoneId = GetCurrentLeafZoneId();
    auto Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("placement_id"), PlacementId);
    Payload->SetStringField(TEXT("expected_project_id"), PlacementProjectId);
    Payload->SetStringField(TEXT("light_type"), LightType);
    auto Position = MakeShared<FJsonObject>();
    Position->SetNumberField(TEXT("x"), Location.X);
    Position->SetNumberField(TEXT("y"), Location.Y);
    Position->SetNumberField(TEXT("z"), Location.Z);
    Payload->SetObjectField(TEXT("position"), Position);
    // Same axis convention as the I3D_Spatial snapshot: x = roll, y = pitch, z = yaw.
    auto Rot = MakeShared<FJsonObject>();
    Rot->SetNumberField(TEXT("x"), Rotation.Roll);
    Rot->SetNumberField(TEXT("y"), Rotation.Pitch);
    Rot->SetNumberField(TEXT("z"), Rotation.Yaw);
    Payload->SetObjectField(TEXT("rotation"), Rot);
    if (ZoneId.IsEmpty()) Payload->SetField(TEXT("zone_id"), MakeShared<FJsonValueNull>());
    else Payload->SetStringField(TEXT("zone_id"), ZoneId);
    FString Body;
    FJsonSerializer::Serialize(Payload, TJsonWriterFactory<>::Create(&Body));
    auto Request = FHttpModule::Get().CreateRequest();
    Request->SetURL(BackendBaseUrl / TEXT("api/v2/runtime-editor/placed-lights"));
    Request->SetVerb(TEXT("POST"));
    Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
    AddUEProjectHeaders(Request);
    Request->SetContentAsString(Body);
    Request->SetTimeout(15.f);
    bPlacementSending = true;
    bPlacementPositionFrozen = true;
    Request->OnProcessRequestComplete().BindWeakLambda(this,
        [this, Id = PlacementId, LightType](FHttpRequestPtr, FHttpResponsePtr Response, bool bOk)
        {
            if (Id != PlacementId) return;
            bPlacementSending = false;
            TSharedPtr<FJsonObject> Root;
            if (Response) FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Response->GetContentAsString()), Root);
            const TSharedPtr<FJsonObject>* Snapshot = nullptr;
            if (!bOk || !Response || !EHttpResponseCodes::IsOk(Response->GetResponseCode())
                || !Root || !Root->TryGetObjectField(TEXT("snapshot"), Snapshot))
            {
                // Let the user pick another spot or press Esc; nothing was created.
                bPlacementPositionFrozen = false;
                if (RuntimeEditorPanel)
                    RuntimeEditorPanel->ShowToast(ResponseMessage(Response, Root, TEXT("灯没有保存成功，请再点一次，或按 Esc 取消")),
                        EOntoTwinRuntimeToastType::Error);
                return;
            }
            const bool bSameProject = BoundProjectId == PlacementProjectId;
            CancelModelPlacement();
            if (!bSameProject || !bRuntimeEditMode) return;
            const FString InstanceId = Root->GetStringField(TEXT("instance_id"));
            ProcessSnapshot(*Snapshot);
            FRuntimeEditCommand History;
            History.Label = OntoTwinPlacedLight::TypeLabel(LightType);
            if (const auto* Instance = InstanceRegistry.FindRef(InstanceId))
                History.Label = Instance->GetTwinDisplayName();
            History.SavedObjectIds.Add(InstanceId);
            History.bCreatedObjects = true;
            RecordRuntimeCommand(MoveTemp(History));
            if (auto* Instance = InstanceRegistry.FindRef(InstanceId))
                SelectRuntimeInstance(Instance, false);
            UE_LOG(LogOntoTwinPlacedLightManager, Log, TEXT("[OT-PlacedLight] placed %s %s"), *LightType, *InstanceId);
            if (RuntimeEditorPanel) RuntimeEditorPanel->ShowToast(TEXT("灯已摆放并保存"), EOntoTwinRuntimeToastType::Success);
        });
    if (!Request->ProcessRequest())
    {
        bPlacementSending = false;
        bPlacementPositionFrozen = false;
        if (RuntimeEditorPanel) RuntimeEditorPanel->ShowToast(TEXT("无法连接后台，请重试"), EOntoTwinRuntimeToastType::Error);
    }
}

void ATwinSceneManager::UpdatePlacedLight(const FString& InstanceId, const TSharedRef<FJsonObject>& Change)
{
    ATwinInstance* Instance = InstanceRegistry.FindRef(InstanceId);
    if (!IsValid(Instance) || !Instance->IsPlacedLight()) return;
    if (!CanWriteBoundDataset())
    {
        Instance->GetPlacedLight()->RevertPreview();
        if (RuntimeEditorPanel) RuntimeEditorPanel->ShowToast(TEXT("当前关卡没有可写数据集，灯的修改没有保存"), EOntoTwinRuntimeToastType::Warning);
        return;
    }
    auto Item = MakeShared<FJsonObject>();
    Item->Values = Change->Values;
    Item->SetStringField(TEXT("id"), InstanceId);
    auto Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("expected_project_id"), BoundProjectId);
    Payload->SetArrayField(TEXT("updates"), {MakeShared<FJsonValueObject>(Item)});
    FString Body;
    FJsonSerializer::Serialize(Payload, TJsonWriterFactory<>::Create(&Body));
    auto Request = FHttpModule::Get().CreateRequest();
    Request->SetURL(BackendBaseUrl / TEXT("api/v2/runtime-editor/placed-lights/update"));
    Request->SetVerb(TEXT("POST"));
    Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
    AddUEProjectHeaders(Request);
    Request->SetContentAsString(Body);
    Request->SetTimeout(15.f);
    ++PlacedLightSavesInFlight;
    Request->OnProcessRequestComplete().BindWeakLambda(this,
        [this, InstanceId](FHttpRequestPtr, FHttpResponsePtr Response, bool bOk)
        {
            PlacedLightSavesInFlight = FMath::Max(0, PlacedLightSavesInFlight - 1);
            TSharedPtr<FJsonObject> Root;
            if (Response) FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Response->GetContentAsString()), Root);
            const TArray<TSharedPtr<FJsonValue>>* Snapshots = nullptr;
            if (bOk && Response && EHttpResponseCodes::IsOk(Response->GetResponseCode())
                && Root && Root->TryGetArrayField(TEXT("snapshots"), Snapshots) && Snapshots)
            {
                for (const auto& Value : *Snapshots)
                    if (const TSharedPtr<FJsonObject> Snapshot = Value->AsObject()) ProcessSnapshot(Snapshot);
                UpdateRuntimeEditorPanel();
                return;
            }
            if (ATwinInstance* Light = InstanceRegistry.FindRef(InstanceId); IsValid(Light) && Light->IsPlacedLight())
                Light->GetPlacedLight()->RevertPreview();
            if (RuntimeEditorPanel)
                RuntimeEditorPanel->ShowToast(ResponseMessage(Response, Root, TEXT("灯的修改没有保存成功，请重试")),
                    EOntoTwinRuntimeToastType::Error);
        });
    if (!Request->ProcessRequest())
    {
        PlacedLightSavesInFlight = FMath::Max(0, PlacedLightSavesInFlight - 1);
        Instance->GetPlacedLight()->RevertPreview();
        if (RuntimeEditorPanel) RuntimeEditorPanel->ShowToast(TEXT("无法连接后台，灯的修改没有保存"), EOntoTwinRuntimeToastType::Error);
    }
}
