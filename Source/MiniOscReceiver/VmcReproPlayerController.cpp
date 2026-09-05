#include "VmcReproPlayerController.h"

#include "Engine/Engine.h"
#include "Engine/NetConnection.h"
#include "Engine/NetDriver.h"
#include "Engine/World.h"
#include "GameFramework/PlayerState.h"
#include "HAL/PlatformTime.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "TimerManager.h"
#include "Engine/ActorChannel.h"
#include "Net/RepLayout.h"
#include "VmcRelayActor.h"
#include "EngineUtils.h"
#include "UObject/CoreNet.h"

namespace VmcRepro
{
	/**
	 * VRM 0.x 휴머노이드 본 이름.
	 *
	 * 앞 52개는 VirtualIdol의 VRM4U가 실제로 들고 있는 UE↔VRM 매핑 테이블에서
	 * 그대로 뽑았다 — Plugins/VRM4U/Source/VRM4U/Private/VrmUtil.cpp
	 * (table_ue4_vrm 중 VRM 이름이 비어 있지 않은 항목 52개).
	 *
	 * 뒤 4개(root, leftEye, rightEye, jaw)는 그 테이블에는 없지만 VMC 프로토콜이
	 * 보내는 것이다. root는 /VMC/Ext/Root/Pos 로 따로 오고(VrmVMCObject.cpp:67-69),
	 * 눈/턱은 VRM 휴머노이드 정의에 있으나 UE 마네킹에 대응 본이 없어 매핑
	 * 테이블에서 빠져 있다.
	 *
	 * ⚠️ 실제로 몇 개가 오는지는 송신 앱(VSeeFace 등)이 정한다. 원본 프로젝트가
	 *    돌던 시점의 실측치는 없다. 56은 VMC 규격 기준의 값이고 실측이 아니다.
	 */
	static const TCHAR* const BoneNames[] =
	{
		TEXT("hips"), TEXT("spine"), TEXT("chest"), TEXT("upperChest"),
		TEXT("leftShoulder"), TEXT("leftUpperArm"), TEXT("leftLowerArm"), TEXT("leftHand"),
		TEXT("leftIndexProximal"), TEXT("leftIndexIntermediate"), TEXT("leftIndexDistal"),
		TEXT("leftMiddleProximal"), TEXT("leftMiddleIntermediate"), TEXT("leftMiddleDistal"),
		TEXT("leftLittleProximal"), TEXT("leftLittleIntermediate"), TEXT("leftLittleDistal"),
		TEXT("leftRingProximal"), TEXT("leftRingIntermediate"), TEXT("leftRingDistal"),
		TEXT("leftThumbProximal"), TEXT("leftThumbIntermediate"), TEXT("leftThumbDistal"),
		TEXT("rightShoulder"), TEXT("rightUpperArm"), TEXT("rightLowerArm"), TEXT("rightHand"),
		TEXT("rightIndexProximal"), TEXT("rightIndexIntermediate"), TEXT("rightIndexDistal"),
		TEXT("rightMiddleProximal"), TEXT("rightMiddleIntermediate"), TEXT("rightMiddleDistal"),
		TEXT("rightLittleProximal"), TEXT("rightLittleIntermediate"), TEXT("rightLittleDistal"),
		TEXT("rightRingProximal"), TEXT("rightRingIntermediate"), TEXT("rightRingDistal"),
		TEXT("rightThumbProximal"), TEXT("rightThumbIntermediate"), TEXT("rightThumbDistal"),
		TEXT("neck"), TEXT("head"),
		TEXT("leftUpperLeg"), TEXT("leftLowerLeg"), TEXT("leftFoot"), TEXT("leftToes"),
		TEXT("rightUpperLeg"), TEXT("rightLowerLeg"), TEXT("rightFoot"), TEXT("rightToes"),
		TEXT("root"), TEXT("leftEye"), TEXT("rightEye"), TEXT("jaw"),
	};

	/**
	 * 퍼펙트싱크 커브 이름. ARKit 52종.
	 *
	 * 원본은 "BlendShape." 접두어가 붙어 온 것을 받아서 잘라냈다
	 * (AnimNode_VrmVMC.cpp:190-196, RightChopInline(11)).
	 * 잘라내는 건 수신한 뒤의 일이므로 회선을 타는 문자열에는 접두어가 붙어 있다.
	 * 크기를 재는 것이 목적이니 접두어를 붙인 채로 만든다.
	 */
	static const TCHAR* const ArKitCurveNames[] =
	{
		TEXT("eyeBlinkLeft"), TEXT("eyeLookDownLeft"), TEXT("eyeLookInLeft"), TEXT("eyeLookOutLeft"),
		TEXT("eyeLookUpLeft"), TEXT("eyeSquintLeft"), TEXT("eyeWideLeft"),
		TEXT("eyeBlinkRight"), TEXT("eyeLookDownRight"), TEXT("eyeLookInRight"), TEXT("eyeLookOutRight"),
		TEXT("eyeLookUpRight"), TEXT("eyeSquintRight"), TEXT("eyeWideRight"),
		TEXT("jawForward"), TEXT("jawLeft"), TEXT("jawRight"), TEXT("jawOpen"),
		TEXT("mouthClose"), TEXT("mouthFunnel"), TEXT("mouthPucker"), TEXT("mouthLeft"), TEXT("mouthRight"),
		TEXT("mouthSmileLeft"), TEXT("mouthSmileRight"), TEXT("mouthFrownLeft"), TEXT("mouthFrownRight"),
		TEXT("mouthDimpleLeft"), TEXT("mouthDimpleRight"), TEXT("mouthStretchLeft"), TEXT("mouthStretchRight"),
		TEXT("mouthRollLower"), TEXT("mouthRollUpper"), TEXT("mouthShrugLower"), TEXT("mouthShrugUpper"),
		TEXT("mouthPressLeft"), TEXT("mouthPressRight"), TEXT("mouthLowerDownLeft"), TEXT("mouthLowerDownRight"),
		TEXT("mouthUpperUpLeft"), TEXT("mouthUpperUpRight"),
		TEXT("browDownLeft"), TEXT("browDownRight"), TEXT("browInnerUp"),
		TEXT("browOuterUpLeft"), TEXT("browOuterUpRight"),
		TEXT("cheekPuff"), TEXT("cheekSquintLeft"), TEXT("cheekSquintRight"),
		TEXT("noseSneerLeft"), TEXT("noseSneerRight"), TEXT("tongueOut"),
	};

	/** -1..1 실수를 int16 전 범위로. 2단계 양자화에 쓴다. */
	FORCEINLINE int16 QuantizeUnit(double Value)
	{
		const double Clamped = FMath::Clamp(Value, -1.0, 1.0);
		return static_cast<int16>(FMath::RoundToInt(Clamped * 32767.0));
	}
}

AVmcReproPlayerController::AVmcReproPlayerController()
{
	PrimaryActorTick.bCanEverTick = true;
}

const TCHAR* AVmcReproPlayerController::StageLabel(EVmcSendStage InStage)
{
	switch (InStage)
	{
	case EVmcSendStage::Stage0_AsIs:			return TEXT("0-A 원본그대로");
	case EVmcSendStage::Stage0_Full:			return TEXT("0-B 이름+Transform");
	case EVmcSendStage::Stage0_FullReliable:	return TEXT("0-C 0-B+Reliable");
	case EVmcSendStage::Stage1_Indexed:			return TEXT("1 인덱스");
	case EVmcSendStage::Stage2_Quantized:		return TEXT("2 양자화");
	}
	return TEXT("?");
}

FName AVmcReproPlayerController::CurrentServerFunctionName() const
{
	switch (Stage)
	{
	case EVmcSendStage::Stage0_AsIs:			return TEXT("ServerGetVmcAsIs");
	case EVmcSendStage::Stage0_Full:			return TEXT("ServerGetVmcFull");
	case EVmcSendStage::Stage0_FullReliable:	return TEXT("ServerGetVmcFullReliable");
	case EVmcSendStage::Stage1_Indexed:			return TEXT("ServerGetVmcIndexed");
	case EVmcSendStage::Stage2_Quantized:		return TEXT("ServerGetVmcQuantized");
	}
	return NAME_None;
}

FName AVmcReproPlayerController::CurrentMulticastFunctionName() const
{
	switch (Stage)
	{
	case EVmcSendStage::Stage0_AsIs:			return TEXT("MulticastSendVmcAsIs");
	case EVmcSendStage::Stage0_Full:			return TEXT("MulticastSendVmcFull");
	case EVmcSendStage::Stage0_FullReliable:	return TEXT("MulticastSendVmcFullReliable");
	case EVmcSendStage::Stage1_Indexed:			return TEXT("MulticastSendVmcIndexed");
	case EVmcSendStage::Stage2_Quantized:		return TEXT("MulticastSendVmcQuantized");
	}
	return NAME_None;
}

UNetConnection* AVmcReproPlayerController::ResolveConnection() const
{
	if (UNetConnection* Connection = GetNetConnection())
	{
		return Connection;
	}

	if (UWorld* World = GetWorld())
	{
		if (UNetDriver* Driver = World->GetNetDriver())
		{
			if (Driver->ServerConnection != nullptr)
			{
				return Driver->ServerConnection;
			}
			if (Driver->ClientConnections.Num() > 0)
			{
				return Driver->ClientConnections[0];
			}
		}
	}

	return nullptr;
}

AVmcRelayActor* AVmcReproPlayerController::ResolveRelay()
{
	if (CachedRelay.IsValid())
	{
		return CachedRelay.Get();
	}

	UWorld* World = GetWorld();
	if (World == nullptr)
	{
		return nullptr;
	}

	for (TActorIterator<AVmcRelayActor> It(World); It; ++It)
	{
		CachedRelay = *It;
		return *It;
	}

	return nullptr;
}

void AVmcReproPlayerController::NotifyArrival(int32 InSenderId, int32 InFrameIndex, double InSendTime)
{
	RecordArrival(InSenderId, InFrameIndex, InSendTime);
}

int32 AVmcReproPlayerController::MeasureRpcParamBytes(FName FunctionName, const void* PayloadData) const
{
	UFunction* Function = const_cast<AVmcReproPlayerController*>(this)->FindFunction(FunctionName);
	if (Function == nullptr || PayloadData == nullptr)
	{
		return -1;
	}

	UNetConnection* Connection = ResolveConnection();
	if (Connection == nullptr || Connection->Driver == nullptr)
	{
		return -1;
	}

	// SendPropertiesForRPC는 Channel->Connection->IsInternalAck()를 본다.
	// 널을 넘길 수 없으므로 이 액터의 실제 채널을 찾아 쓴다.
	UActorChannel* Channel = Connection->FindActorChannelRef(
		TWeakObjectPtr<AActor>(const_cast<AVmcReproPlayerController*>(this)));
	if (Channel == nullptr)
	{
		return -1;
	}

	TSharedPtr<FRepLayout> Layout = Connection->Driver->GetFunctionRepLayout(Function);
	if (!Layout.IsValid())
	{
		return -1;
	}

	FNetBitWriter Writer(Connection->PackageMap, 8 * 1024 * 1024);
	Layout->SendPropertiesForRPC(Function, Channel, Writer,
		FConstRepObjectDataBuffer(reinterpret_cast<const uint8*>(PayloadData)));

	if (Writer.IsError())
	{
		return -1;
	}

	return static_cast<int32>((Writer.GetNumBits() + 7) / 8);
}

UPackageMap* AVmcReproPlayerController::ResolvePackageMap() const
{
	if (UNetConnection* Connection = GetNetConnection())
	{
		return Connection->PackageMap;
	}

	if (UWorld* World = GetWorld())
	{
		if (UNetDriver* Driver = World->GetNetDriver())
		{
			if (Driver->ServerConnection != nullptr)
			{
				return Driver->ServerConnection->PackageMap;
			}
			if (Driver->ClientConnections.Num() > 0)
			{
				return Driver->ClientConnections[0]->PackageMap;
			}
		}
	}

	// 널이어도 된다. 여기 페이로드에는 오브젝트 참조가 하나도 없어서
	// PackageMap을 탈 일이 없다 — 문자열·실수·정수뿐이다.
	return nullptr;
}

void AVmcReproPlayerController::RebuildNameTables()
{
	// ⚠️ 최신값 저장소도 같이 비운다.
	// Tick이 BeginPlay보다 먼저 한 번 돌면서 기본값(본 56 / 커브 52)으로
	// LatestBoneData를 채워버리는 경우가 있다. 그 뒤 BeginPlay가 커맨드라인을
	// 적용해 이름표를 줄여도, 0-B는 이름표가 아니라 이 TMap을 순회하므로
	// 옛 데이터를 계속 보낸다. 실제로 본 0개로 줬는데 6,868B가 그대로 나갔다.
	// (1·2단계는 이름표를 순회해서 이 결함이 드러나지 않았다)
	LatestBoneData.Reset();
	LatestCurveData.Reset();

	BoneNameTable.Reset();
	const int32 BoneTableSize = UE_ARRAY_COUNT(VmcRepro::BoneNames);
	for (int32 i = 0; i < BoneCount; ++i)
	{
		if (i < BoneTableSize)
		{
			BoneNameTable.Add(VmcRepro::BoneNames[i]);
		}
		else
		{
			// 규격 개수를 넘겨서 재보고 싶을 때를 위한 채움.
			// 이름 길이가 실제와 비슷해야 바이트 비교가 왜곡되지 않는다.
			BoneNameTable.Add(FString::Printf(TEXT("extraBone_%03d"), i));
		}
	}

	CurveNameTable.Reset();
	const int32 CurveTableSize = UE_ARRAY_COUNT(VmcRepro::ArKitCurveNames);
	for (int32 i = 0; i < CurveCount; ++i)
	{
		if (i < CurveTableSize)
		{
			CurveNameTable.Add(FString(TEXT("BlendShape.")) + VmcRepro::ArKitCurveNames[i]);
		}
		else
		{
			CurveNameTable.Add(FString::Printf(TEXT("BlendShape.extra_%03d"), i));
		}
	}
}

void AVmcReproPlayerController::BeginPlay()
{
	Super::BeginPlay();

	ApplyCommandLineOverrides();
	RebuildNameTables();

	int32 MaxBunchBytes = -1;
	if (UNetConnection* Connection = GetNetConnection())
	{
		MaxBunchBytes = static_cast<int32>(Connection->GetMaxSingleBunchSizeBits() / 8);
	}

	UE_LOG(LogTemp, Warning,
		TEXT("[VMC] 시작 — 역할=%s / 단계=%s / 본=%d / 커브=%d / 송신=%s / 핑퐁=%s / 단일번치상한=%dB"),
		HasAuthority() ? TEXT("서버") : TEXT("클라"),
		StageLabel(Stage),
		BoneCount, CurveCount,
		SendHz > 0.f ? *FString::Printf(TEXT("%.0fHz"), SendHz) : TEXT("프레임당1회"),
		bUseFlagPingPong ? TEXT("켬") : TEXT("끔"),
		MaxBunchBytes);

	UE_LOG(LogTemp, Warning, TEXT("[VMC] 멀티캐스트 경로 = %s"),
		bUseRelayActor ? TEXT("중계 액터(모두에게 릴러번트)") : TEXT("PlayerController(소유자에게만)"));
}

void AVmcReproPlayerController::ApplyCommandLineOverrides()
{
	const TCHAR* CmdLine = FCommandLine::Get();

	int32 IntValue = 0;
	float FloatValue = 0.f;

	if (FParse::Value(CmdLine, TEXT("vmcstage="), IntValue))
	{
		Stage = static_cast<EVmcSendStage>(FMath::Clamp(IntValue, 0, 4));
	}
	if (FParse::Value(CmdLine, TEXT("vmcbones="), IntValue))
	{
		BoneCount = FMath::Clamp(IntValue, 0, 512);
	}
	if (FParse::Value(CmdLine, TEXT("vmccurves="), IntValue))
	{
		CurveCount = FMath::Clamp(IntValue, 0, 512);
	}
	if (FParse::Value(CmdLine, TEXT("vmchz="), FloatValue))
	{
		SendHz = FMath::Clamp(FloatValue, 0.f, 240.f);
	}
	if (FParse::Value(CmdLine, TEXT("vmcpingpong="), IntValue))
	{
		bUseFlagPingPong = IntValue != 0;
	}
	if (FParse::Value(CmdLine, TEXT("vmcrelay="), IntValue))
	{
		bUseRelayActor = IntValue != 0;
	}
	if (FParse::Value(CmdLine, TEXT("vmcduration="), FloatValue) && FloatValue > 0.f)
	{
		GetWorldTimerManager().SetTimer(AutoQuitHandle, this, &AVmcReproPlayerController::AutoQuit, FloatValue, false);
	}
}

void AVmcReproPlayerController::AutoQuit()
{
	VmcReport();
	UE_LOG(LogTemp, Warning, TEXT("[VMC] 측정 종료 — 프로세스를 닫는다."));
	FPlatformMisc::RequestExit(false);
}

void AVmcReproPlayerController::OverwriteLatestValues(float TimeSeconds)
{
	// ── 원본의 OSC 수신 경로가 하던 일 ──
	// VrmVMCObject::OSCReceivedMessageEvent 는 메시지 하나가 올 때마다
	// BoneData.FindOrAdd(이름) = 값 으로 덮어썼다(VrmVMCObject.cpp:67-75).
	// 누적하지 않고 덮어쓰기만 한다. 여기서도 똑같이 한다.
	//
	// ⚠️ 원본은 이 함수 끝에서 곧바로 SetVMCData()를 불러 멀티캐스트까지 했다
	//    (VrmVMCObject.cpp:84). 즉 "수신 즉시 발화"였다. 여기서는 그러지 않는다.
	//    발화는 Tick의 SendOnce()가 프레임당 한 번만 한다.

	const double Phase = static_cast<double>(TimeSeconds) * 2.0;

	for (int32 i = 0; i < BoneNameTable.Num(); ++i)
	{
		const double BoneOffset = static_cast<double>(i) * 0.11;

		FTransform T;
		T.SetRotation(FQuat(FRotator(
			FMath::Sin(Phase + BoneOffset) * 20.0,
			FMath::Cos(Phase + BoneOffset) * 20.0,
			FMath::Sin(Phase * 0.5 + BoneOffset) * 10.0)));
		T.SetLocation(FVector(
			FMath::Cos(Phase + BoneOffset) * 3.0,
			FMath::Sin(Phase + BoneOffset) * 3.0,
			100.0 + i * 2.0));
		T.SetScale3D(FVector::OneVector);

		LatestBoneData.FindOrAdd(BoneNameTable[i]) = T;
	}

	for (int32 i = 0; i < CurveNameTable.Num(); ++i)
	{
		LatestCurveData.FindOrAdd(CurveNameTable[i]) =
			0.5f + 0.5f * FMath::Sin(static_cast<float>(Phase) + i * 0.2f);
	}
}

template <typename TPayload>
void AVmcReproPlayerController::FillCommon(TPayload& Out) const
{
	Out.SenderId = PlayerState != nullptr ? PlayerState->GetPlayerId() : -1;
	Out.FrameIndex = TxFrameIndex;
	Out.SendTimeSeconds = FPlatformTime::Seconds();
}

int32 AVmcReproPlayerController::MeasureOverheadBytes() const
{
	// 페이로드를 비운 같은 구조체의 바이트 수.
	// 이걸 빼면 "본/커브 때문에 늘어난 몫"만 남는다.
	switch (Stage)
	{
	case EVmcSendStage::Stage0_AsIs:
	{
		FVmcDataAsIs Empty;
		Empty.ServerAddress = TEXT("0.0.0.0");
		Empty.Port = 39539;
		return MeasureRpcParamBytes(TEXT("ServerGetVmcAsIs"), &Empty);
	}
	case EVmcSendStage::Stage0_Full:
	case EVmcSendStage::Stage0_FullReliable:
	{
		FVmcDataFull Empty;
		Empty.ServerAddress = TEXT("0.0.0.0");
		Empty.Port = 39539;
		return MeasureRpcParamBytes(CurrentServerFunctionName(), &Empty);
	}
	case EVmcSendStage::Stage1_Indexed:
	{
		FVmcDataIndexed Empty;
		return MeasureRpcParamBytes(TEXT("ServerGetVmcIndexed"), &Empty);
	}
	case EVmcSendStage::Stage2_Quantized:
	{
		FVmcDataQuantized Empty;
		return MeasureRpcParamBytes(TEXT("ServerGetVmcQuantized"), &Empty);
	}
	}
	return -1;
}

void AVmcReproPlayerController::SendOnce()
{
	switch (Stage)
	{
	case EVmcSendStage::Stage0_AsIs:
	{
		// 원본 그대로. BoneData/CurveData를 채워서 넘기지만,
		// 두 멤버에 UPROPERTY가 없으므로 회선에는 아무것도 실리지 않는다.
		FVmcDataAsIs Data;
		Data.ServerAddress = TEXT("0.0.0.0");
		Data.Port = 39539;
		FillCommon(Data);
		Data.BoneData = LatestBoneData;
		Data.CurveData = LatestCurveData;

		LastMeasuredBytes = MeasureRpcParamBytes(TEXT("ServerGetVmcAsIs"), &Data);
		ServerGetVmcAsIs(Data);
		break;
	}
	case EVmcSendStage::Stage0_Full:
	case EVmcSendStage::Stage0_FullReliable:
	{
		// VrmVMCObject::SetVMCData(VrmVMCObject.cpp:142-161)가 하던 TMap→배열 변환.
		FVmcDataFull Data;
		Data.ServerAddress = TEXT("0.0.0.0");
		Data.Port = 39539;
		FillCommon(Data);

		Data.BoneNames.Reserve(LatestBoneData.Num());
		Data.BoneTransforms.Reserve(LatestBoneData.Num());
		for (const TPair<FString, FTransform>& Bone : LatestBoneData)
		{
			Data.BoneNames.Add(Bone.Key);
			Data.BoneTransforms.Add(Bone.Value);
		}

		Data.CurveNames.Reserve(LatestCurveData.Num());
		Data.CurveValues.Reserve(LatestCurveData.Num());
		for (const TPair<FString, float>& Curve : LatestCurveData)
		{
			Data.CurveNames.Add(Curve.Key);
			Data.CurveValues.Add(Curve.Value);
		}

		LastMeasuredBytes = MeasureRpcParamBytes(CurrentServerFunctionName(), &Data);

		if (Stage == EVmcSendStage::Stage0_Full)
		{
			ServerGetVmcFull(Data);
		}
		else
		{
			ServerGetVmcFullReliable(Data);
		}
		break;
	}
	case EVmcSendStage::Stage1_Indexed:
	{
		FVmcDataIndexed Data;
		FillCommon(Data);

		Data.BoneTransforms.Reserve(BoneNameTable.Num());
		for (const FString& Name : BoneNameTable)
		{
			if (const FTransform* Found = LatestBoneData.Find(Name))
			{
				Data.BoneTransforms.Add(*Found);
			}
		}

		Data.CurveValues.Reserve(CurveNameTable.Num());
		for (const FString& Name : CurveNameTable)
		{
			if (const float* Found = LatestCurveData.Find(Name))
			{
				Data.CurveValues.Add(*Found);
			}
		}

		LastMeasuredBytes = MeasureRpcParamBytes(TEXT("ServerGetVmcIndexed"), &Data);
		ServerGetVmcIndexed(Data);
		break;
	}
	case EVmcSendStage::Stage2_Quantized:
	{
		FVmcDataQuantized Data;
		FillCommon(Data);

		Data.PackedRotations.Reserve(BoneNameTable.Num() * 4);
		for (const FString& Name : BoneNameTable)
		{
			const FTransform* Found = LatestBoneData.Find(Name);
			if (Found == nullptr)
			{
				continue;
			}

			const FQuat Q = Found->GetRotation();
			Data.PackedRotations.Add(VmcRepro::QuantizeUnit(Q.X));
			Data.PackedRotations.Add(VmcRepro::QuantizeUnit(Q.Y));
			Data.PackedRotations.Add(VmcRepro::QuantizeUnit(Q.Z));
			Data.PackedRotations.Add(VmcRepro::QuantizeUnit(Q.W));

			// 위치는 루트만 싣는다.
			if (Name == TEXT("root"))
			{
				Data.RootLocation = FVector_NetQuantize10(Found->GetLocation());
			}
		}

		Data.PackedCurves.Reserve(CurveNameTable.Num());
		for (const FString& Name : CurveNameTable)
		{
			if (const float* Found = LatestCurveData.Find(Name))
			{
				Data.PackedCurves.Add(static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(*Found * 255.f), 0, 255)));
			}
		}

		LastMeasuredBytes = MeasureRpcParamBytes(TEXT("ServerGetVmcQuantized"), &Data);
		ServerGetVmcQuantized(Data);
		break;
	}
	}

	++TxSentFrames;
	++TxFrameIndex;
}

void AVmcReproPlayerController::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	// 보내는 쪽은 로컬 컨트롤러뿐이다.
	// 원본도 PC->IsLocalController() 를 확인하고 쐈다(AnimNode_VrmVMC.cpp:154).
	if (IsLocalController())
	{
		if (BoneNameTable.Num() != BoneCount || CurveNameTable.Num() != CurveCount)
		{
			RebuildNameTables();
		}

		OverwriteLatestValues(GetWorld() != nullptr ? GetWorld()->GetTimeSeconds() : 0.f);

		bool bShouldSend = true;
		if (SendHz > 0.f)
		{
			TimeSinceSend += DeltaSeconds;
			const float Interval = 1.f / SendHz;
			if (TimeSinceSend < Interval)
			{
				bShouldSend = false;
			}
			else
			{
				// 밀린 만큼 몰아 보내지 않는다. 최신 자세 하나만 의미가 있으므로
				// 남은 시간은 버린다. (밀린 프레임을 다 보내면 그게 곧 버스트다)
				TimeSinceSend = 0.f;
			}
		}

		if (bShouldSend && bUseFlagPingPong && !bCanSendData)
		{
			// 원본의 bCanSendData 핑퐁. 직전 것이 돌아오기 전에는 안 보낸다.
			++TxSkippedByPingPong;
			bShouldSend = false;
		}

		if (bShouldSend)
		{
			SendOnce();
			if (bUseFlagPingPong)
			{
				bCanSendData = false;
			}
		}
	}

	// ── 리포트 ──
	TimeSinceReport += DeltaSeconds;
	if (ReportInterval > 0.f && TimeSinceReport >= ReportInterval)
	{
		const int32 TxDelta = TxSentFrames - ReportedTxFrames;
		const int32 RxDelta = RxFrames - ReportedRxFrames;
		const int32 SrvDelta = ServerRxFrames - ReportedServerRxFrames;

		if (LastOverheadBytes == 0)
		{
			LastOverheadBytes = MeasureOverheadBytes();
		}

		const double AvgLatency = LatencySamples > 0 ? (LatencySumMs / LatencySamples) : 0.0;

		if (IsLocalController())
		{
			UE_LOG(LogTemp, Warning,
				TEXT("[VMC][송신 %s] 단계=%s 본=%d 커브=%d | 표:본%d/커브%d 최신값:본%d/커브%d | 송신 %d/s (누적 %d) | 호출당 %dB (빈페이로드 %dB, 페이로드 %dB) | 핑퐁스킵 %d"),
				HasAuthority() ? TEXT("서버창") : TEXT("클라창"),
				StageLabel(Stage), BoneCount, CurveCount,
				BoneNameTable.Num(), CurveNameTable.Num(),
				LatestBoneData.Num(), LatestCurveData.Num(),
				TxDelta, TxSentFrames,
				LastMeasuredBytes, LastOverheadBytes,
				(LastMeasuredBytes >= 0 && LastOverheadBytes >= 0) ? LastMeasuredBytes - LastOverheadBytes : -1,
				TxSkippedByPingPong);
		}

		if (HasAuthority())
		{
			// ⚠️ 리슨서버에는 PlayerController가 둘 있다. 호스트 자신의 것과,
			// 원격 클라의 서버측 복제본. 앞의 것은 Server RPC가 로컬 호출이라
			// 네트워크를 타지 않는다. 둘을 구분하지 않으면 "서버가 다 받았다"로
			// 잘못 읽힌다 — 유실이 어느 다리에서 나는지 못 가른다.
			UE_LOG(LogTemp, Warning,
				TEXT("[VMC][서버:%s] Server RPC 도착 %d/s (누적 %d) | Multicast 호출 누적 %d"),
				IsLocalController() ? TEXT("호스트PC(로컬호출)") : TEXT("원격클라PC(회선)"),
				SrvDelta, ServerRxFrames, ServerMulticastCalls);
		}

		UE_LOG(LogTemp, Warning,
			TEXT("[VMC][수신 %s] 도착 %d/s (누적 %d) | 누락 %d | 역전 %d | 남이보낸것 %d | 지연 평균 %.2fms 최대 %.2fms"),
			HasAuthority() ? TEXT("서버창") : TEXT("클라창"),
			RxDelta, RxFrames, RxGaps, RxOutOfOrder, RxFromOthers,
			AvgLatency, LatencyMaxMs);

		if (GEngine != nullptr)
		{
			GEngine->AddOnScreenDebugMessage(11, ReportInterval * 1.2f, FColor::Yellow,
				FString::Printf(TEXT("VMC %s | 송신 %d/s %dB | 도착 %d/s | 누락 %d | 지연 %.1fms"),
					StageLabel(Stage), TxDelta, LastMeasuredBytes, RxDelta, RxGaps, AvgLatency));
		}

		ReportedTxFrames = TxSentFrames;
		ReportedRxFrames = RxFrames;
		ReportedServerRxFrames = ServerRxFrames;
		TimeSinceReport = 0.f;
	}
}

void AVmcReproPlayerController::RecordArrival(int32 InSenderId, int32 InFrameIndex, double InSendTime)
{
	// Multicast는 서버 자신에게서도 즉시 실행된다. 그건 회선을 탄 게 아니다.
	// 계측에 넣으면 항상 100% 수신으로 보여 실험이 무의미해진다.
	// (기존 MiniOsc 실험에서 이미 한 번 걸렸던 함정 — RpcMotionActor.cpp:176)
	if (HasAuthority())
	{
		return;
	}

	++RxFrames;

	const int32 MyId = PlayerState != nullptr ? PlayerState->GetPlayerId() : -1;
	// ⚠️ 양쪽 id가 유효할 때만 센다.
	// 처음에는 이 가드가 없어서, PlayerState 복제 전에 나간 첫 송신(SenderId = -1)이
	// "남이 보낸 것" 1로 잡혔다. 클라 1대 실험에서도 1이 나와 아티팩트임을 알았지만,
	// 경로 A와 B를 비교하려면 이 잡음이 없어야 한다.
	if (InSenderId >= 0 && MyId >= 0 && InSenderId != MyId)
	{
		// 여기가 올라가면 PlayerController Multicast가 다른 클라에게도 갔다는 뜻이다.
		// bOnlyRelevantToOwner 때문에 올라가지 않는 것이 정상이다.
		++RxFromOthers;
	}

	// 누락은 송신자별로 잰다. 중계 액터 경로에서는 여러 송신자의 프레임 번호가
	// 한 채널로 섞여 들어오므로, 하나의 카운터로 재면 전부 갭으로 잡힌다.
	RxCountBySender.FindOrAdd(InSenderId)++;

	if (int32* LastSeen = LastFrameIndexBySender.Find(InSenderId))
	{
		const int32 Step = InFrameIndex - *LastSeen;
		if (Step > 1)
		{
			RxGaps += Step - 1;
			RxGapsBySender.FindOrAdd(InSenderId) += Step - 1;
		}
		else if (Step <= 0)
		{
			++RxOutOfOrder;
		}
		*LastSeen = FMath::Max(*LastSeen, InFrameIndex);
	}
	else
	{
		LastFrameIndexBySender.Add(InSenderId, InFrameIndex);
	}

	// PIE는 서버와 클라가 같은 프로세스라 FPlatformTime::Seconds()가 그대로 비교된다.
	// 실제 회선의 왕복 지연은 이 숫자에 들어 있지 않다.
	const double LatencyMs = (FPlatformTime::Seconds() - InSendTime) * 1000.0;
	LatencySumMs += LatencyMs;
	LatencyMaxMs = FMath::Max(LatencyMaxMs, LatencyMs);
	++LatencySamples;

	// 핑퐁을 켰다면 여기서 다음 송신을 열어준다. 원본과 같은 구조다
	// (JJH_IdolPlayerController.cpp:19 에서 bIsReceived = true,
	//  AnimNode_VrmVMC.cpp:177-180 에서 그걸 보고 bCanSendData = true).
	bIsReceived = true;
	if (bUseFlagPingPong)
	{
		bCanSendData = true;
	}
}

// ─────────────────────────────────────────────────────────────────────────────
// RPC 구현. 서버 쪽은 원본 JJH_IdolPlayerController.cpp:6-13 과 같은 모양이다.
//   MyData = Data; if (HasAuthority()) Multicast...(MyData);
// ─────────────────────────────────────────────────────────────────────────────

void AVmcReproPlayerController::ServerGetVmcAsIs_Implementation(const FVmcDataAsIs& Data)
{
	++ServerRxFrames;
	if (HasAuthority())
	{
		++ServerMulticastCalls;

		// 경로 B: 모두에게 릴러번트한 액터에서 쏜다.
		if (bUseRelayActor)
		{
			if (AVmcRelayActor* Relay = ResolveRelay())
			{
				Relay->MulticastRelayAsIs(Data);
				return;
			}
			// 중계기를 못 찾으면 조용히 경로 A로 떨어지지 않는다 — 조건이 섞이면
			// 측정이 오염된다. 아무것도 안 보내고 로그만 남긴다.
			UE_LOG(LogTemp, Error, TEXT("[VMC] 중계 액터를 못 찾았다. 이번 프레임은 보내지 않는다."));
			return;
		}

		MulticastSendVmcAsIs(Data);
	}
}

void AVmcReproPlayerController::MulticastSendVmcAsIs_Implementation(const FVmcDataAsIs& Data)
{
	RecordArrival(Data.SenderId, Data.FrameIndex, Data.SendTimeSeconds);
}

void AVmcReproPlayerController::ServerGetVmcFull_Implementation(const FVmcDataFull& Data)
{
	++ServerRxFrames;
	if (HasAuthority())
	{
		++ServerMulticastCalls;

		// 경로 B: 모두에게 릴러번트한 액터에서 쏜다.
		if (bUseRelayActor)
		{
			if (AVmcRelayActor* Relay = ResolveRelay())
			{
				Relay->MulticastRelayFull(Data);
				return;
			}
			// 중계기를 못 찾으면 조용히 경로 A로 떨어지지 않는다 — 조건이 섞이면
			// 측정이 오염된다. 아무것도 안 보내고 로그만 남긴다.
			UE_LOG(LogTemp, Error, TEXT("[VMC] 중계 액터를 못 찾았다. 이번 프레임은 보내지 않는다."));
			return;
		}

		MulticastSendVmcFull(Data);
	}
}

void AVmcReproPlayerController::MulticastSendVmcFull_Implementation(const FVmcDataFull& Data)
{
	RecordArrival(Data.SenderId, Data.FrameIndex, Data.SendTimeSeconds);
}

void AVmcReproPlayerController::ServerGetVmcFullReliable_Implementation(const FVmcDataFull& Data)
{
	++ServerRxFrames;
	if (HasAuthority())
	{
		++ServerMulticastCalls;

		// 경로 B: 모두에게 릴러번트한 액터에서 쏜다.
		if (bUseRelayActor)
		{
			if (AVmcRelayActor* Relay = ResolveRelay())
			{
				Relay->MulticastRelayFullReliable(Data);
				return;
			}
			// 중계기를 못 찾으면 조용히 경로 A로 떨어지지 않는다 — 조건이 섞이면
			// 측정이 오염된다. 아무것도 안 보내고 로그만 남긴다.
			UE_LOG(LogTemp, Error, TEXT("[VMC] 중계 액터를 못 찾았다. 이번 프레임은 보내지 않는다."));
			return;
		}

		MulticastSendVmcFullReliable(Data);
	}
}

void AVmcReproPlayerController::MulticastSendVmcFullReliable_Implementation(const FVmcDataFull& Data)
{
	RecordArrival(Data.SenderId, Data.FrameIndex, Data.SendTimeSeconds);
}

void AVmcReproPlayerController::ServerGetVmcIndexed_Implementation(const FVmcDataIndexed& Data)
{
	++ServerRxFrames;
	if (HasAuthority())
	{
		++ServerMulticastCalls;

		// 경로 B: 모두에게 릴러번트한 액터에서 쏜다.
		if (bUseRelayActor)
		{
			if (AVmcRelayActor* Relay = ResolveRelay())
			{
				Relay->MulticastRelayIndexed(Data);
				return;
			}
			// 중계기를 못 찾으면 조용히 경로 A로 떨어지지 않는다 — 조건이 섞이면
			// 측정이 오염된다. 아무것도 안 보내고 로그만 남긴다.
			UE_LOG(LogTemp, Error, TEXT("[VMC] 중계 액터를 못 찾았다. 이번 프레임은 보내지 않는다."));
			return;
		}

		MulticastSendVmcIndexed(Data);
	}
}

void AVmcReproPlayerController::MulticastSendVmcIndexed_Implementation(const FVmcDataIndexed& Data)
{
	RecordArrival(Data.SenderId, Data.FrameIndex, Data.SendTimeSeconds);
}

void AVmcReproPlayerController::ServerGetVmcQuantized_Implementation(const FVmcDataQuantized& Data)
{
	++ServerRxFrames;
	if (HasAuthority())
	{
		++ServerMulticastCalls;

		// 경로 B: 모두에게 릴러번트한 액터에서 쏜다.
		if (bUseRelayActor)
		{
			if (AVmcRelayActor* Relay = ResolveRelay())
			{
				Relay->MulticastRelayQuantized(Data);
				return;
			}
			// 중계기를 못 찾으면 조용히 경로 A로 떨어지지 않는다 — 조건이 섞이면
			// 측정이 오염된다. 아무것도 안 보내고 로그만 남긴다.
			UE_LOG(LogTemp, Error, TEXT("[VMC] 중계 액터를 못 찾았다. 이번 프레임은 보내지 않는다."));
			return;
		}

		MulticastSendVmcQuantized(Data);
	}
}

void AVmcReproPlayerController::MulticastSendVmcQuantized_Implementation(const FVmcDataQuantized& Data)
{
	RecordArrival(Data.SenderId, Data.FrameIndex, Data.SendTimeSeconds);
}

// ─────────────────────────────────────────────────────────────────────────────
// Exec — 콘솔(~)에서 조건을 바꾼다. PIE를 껐다 켜지 않아도 된다.
// ─────────────────────────────────────────────────────────────────────────────

void AVmcReproPlayerController::VmcStage(int32 InStage)
{
	Stage = static_cast<EVmcSendStage>(FMath::Clamp(InStage, 0, 4));
	VmcReset();
	UE_LOG(LogTemp, Warning, TEXT("[VMC] 단계 → %s"), StageLabel(Stage));
}

void AVmcReproPlayerController::VmcBones(int32 InCount)
{
	BoneCount = FMath::Clamp(InCount, 0, 512);
	RebuildNameTables();
	LatestBoneData.Reset();
	VmcReset();
	UE_LOG(LogTemp, Warning, TEXT("[VMC] 본 개수 → %d"), BoneCount);
}

void AVmcReproPlayerController::VmcCurves(int32 InCount)
{
	CurveCount = FMath::Clamp(InCount, 0, 512);
	RebuildNameTables();
	LatestCurveData.Reset();
	VmcReset();
	UE_LOG(LogTemp, Warning, TEXT("[VMC] 커브 개수 → %d"), CurveCount);
}

void AVmcReproPlayerController::VmcHz(float InHz)
{
	SendHz = FMath::Clamp(InHz, 0.f, 240.f);
	VmcReset();
	UE_LOG(LogTemp, Warning, TEXT("[VMC] 송신 → %s"),
		SendHz > 0.f ? *FString::Printf(TEXT("%.0fHz"), SendHz) : TEXT("프레임당 1회"));
}

void AVmcReproPlayerController::VmcPingPong(int32 bEnable)
{
	bUseFlagPingPong = bEnable != 0;
	bCanSendData = true;
	VmcReset();
	UE_LOG(LogTemp, Warning, TEXT("[VMC] 핑퐁 → %s"), bUseFlagPingPong ? TEXT("켬") : TEXT("끔"));
}

void AVmcReproPlayerController::VmcRelay(int32 bEnable)
{
	bUseRelayActor = bEnable != 0;
	CachedRelay = nullptr;
	VmcReset();
	UE_LOG(LogTemp, Warning, TEXT("[VMC] 멀티캐스트 경로 → %s"),
		bUseRelayActor ? TEXT("중계 액터(모두에게 릴러번트)") : TEXT("PlayerController(소유자에게만)"));
}

void AVmcReproPlayerController::VmcReset()
{
	TxFrameIndex = 0;
	TxSentFrames = 0;
	TxSkippedByPingPong = 0;
	LastMeasuredBytes = 0;
	LastOverheadBytes = 0;
	TimeSinceSend = 0.f;
	bCanSendData = true;
	bIsReceived = false;

	ServerRxFrames = 0;
	ServerMulticastCalls = 0;

	RxFrames = 0;
	RxFromOthers = 0;
	RxGaps = 0;
	RxOutOfOrder = 0;
	LastFrameIndexBySender.Reset();
	RxCountBySender.Reset();
	RxGapsBySender.Reset();
	LatencySumMs = 0.0;
	LatencyMaxMs = 0.0;
	LatencySamples = 0;

	TimeSinceReport = 0.f;
	ReportedTxFrames = 0;
	ReportedRxFrames = 0;
	ReportedServerRxFrames = 0;
}

void AVmcReproPlayerController::VmcReport()
{
	const double AvgLatency = LatencySamples > 0 ? (LatencySumMs / LatencySamples) : 0.0;
	const int32 Overhead = MeasureOverheadBytes();

	UE_LOG(LogTemp, Warning,
		TEXT("[VMC][표] 단계=%s | 경로=%s | 본=%d 커브=%d | 호출당=%dB (빈=%dB) | 송신=%d | 서버도착=%d | 클라도착=%d | 누락=%d | 남이보낸것=%d | 지연 평균=%.2fms 최대=%.2fms"),
		StageLabel(Stage),
		bUseRelayActor ? TEXT("중계액터") : TEXT("PC"),
		BoneCount, CurveCount,
		LastMeasuredBytes, Overhead,
		TxSentFrames, ServerRxFrames, RxFrames, RxGaps, RxFromOthers,
		AvgLatency, LatencyMaxMs);

	const int32 MyId = PlayerState != nullptr ? PlayerState->GetPlayerId() : -1;
	for (const TPair<int32, int32>& Pair : RxCountBySender)
	{
		const int32 Gaps = RxGapsBySender.FindRef(Pair.Key);
		const int32 Expected = Pair.Value + Gaps;
		UE_LOG(LogTemp, Warning,
			TEXT("[VMC][송신자별] SenderId=%d%s | 도착=%d | 누락=%d | 도착률=%.1f%%"),
			Pair.Key,
			Pair.Key == MyId ? TEXT(" (나)") : TEXT(" (남)"),
			Pair.Value, Gaps,
			Expected > 0 ? (100.0 * Pair.Value / Expected) : 0.0);
	}
}
