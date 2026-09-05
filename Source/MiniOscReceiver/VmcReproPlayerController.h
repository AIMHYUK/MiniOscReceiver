#pragma once

#include "CoreMinimal.h"
#include "GameFramework/PlayerController.h"
#include "VmcPayload.h"
#include "VmcReproPlayerController.generated.h"

/**
 * VirtualIdol 3f3d48ba 의 RPC 두 개를 시그니처·지정자 그대로 복제한 컨트롤러.
 *
 * ── 원본 ──
 *   Source/VirtualIdol/Public/JJH/JJH_IdolPlayerController.h:25-29
 *       UFUNCTION(Server, Unreliable)      void ServerGetVMCData(const FVMCData& Data);
 *       UFUNCTION(NetMulticast, Unreliable) void MulticastSendVMCData(const FVMCData& Data);
 *   Source/VirtualIdol/Private/JJH/JJH_IdolPlayerController.cpp:6-20
 *       Server:    MyData = Data; if (HasAuthority()) MulticastSendVMCData(MyData);
 *       Multicast: MyData = Data; bIsReceived = true;
 *
 * ── 원본과 다르게 한 것 (의도적) ──
 *   1. 발화 지점이 AnimNode가 아니라 PlayerController::Tick 이다.
 *      원본은 FAnimNode_VrmVMC::EvaluateSkeletalControl_AnyThread 안에서
 *      AsyncTask(GameThread)로 넘겨 쐈다(AnimNode_VrmVMC.cpp:151-162).
 *      그 함수도 프레임당 한 번 돌므로 발화 빈도는 같다. 애님 스레드 →
 *      게임 스레드 마샬링만 뺀 것이다.
 *   2. bCanSendData / bIsReceived 핑퐁을 뺐다. 크기 문제만 먼저 분리해서 재기
 *      위해서다. 핑퐁을 켜면 "한 번에 하나만 떠 있게" 되어 유실률이 왜곡된다.
 *      핑퐁 자체의 영향은 별도 단계로 잰다(bUseFlagPingPong).
 *   3. OSC 수신 대신 매 프레임 합성 데이터로 최신값을 덮어쓴다. 원본의 OSC
 *      경로는 이미 TMap에 덮어쓰기만 하고 있었으므로(VrmVMCObject.cpp:67-75)
 *      RPC 다리를 재는 데는 차이가 없다.
 *
 * ── 미리 알아둘 구조적 사실 ──
 * PlayerController에 건 NetMulticast는 **보낸 클라이언트에게만 되돌아온다.**
 * AController 생성자가 bOnlyRelevantToOwner = true 로 두고
 * (Engine/Private/Controller.cpp:63), AActor::IsNetRelevantFor는 소유자가
 * 아니면 false를 돌려준다(Engine/Private/ActorReplication.cpp:384-397).
 * 즉 원본 구조에서는 A의 모션이 B에게 갈 수 없다. SenderId를 페이로드에 넣은
 * 것은 이걸 수치로 확인하기 위해서다.
 */
UCLASS()
class MINIOSCRECEIVER_API AVmcReproPlayerController : public APlayerController
{
	GENERATED_BODY()

public:
	AVmcReproPlayerController();

	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;

	// ── 원본 그대로의 RPC 쌍 (0-A) ──
	UFUNCTION(Server, Unreliable)
	void ServerGetVmcAsIs(const FVmcDataAsIs& Data);

	UFUNCTION(NetMulticast, Unreliable)
	void MulticastSendVmcAsIs(const FVmcDataAsIs& Data);

	// ── 0-B: 이름 + FTransform 전부 (지정자는 3f3d48ba와 동일) ──
	UFUNCTION(Server, Unreliable)
	void ServerGetVmcFull(const FVmcDataFull& Data);

	UFUNCTION(NetMulticast, Unreliable)
	void MulticastSendVmcFull(const FVmcDataFull& Data);

	// ── 0-C: 같은 페이로드, Multicast만 Reliable (52f4e96a 조건) ──
	UFUNCTION(Server, Unreliable)
	void ServerGetVmcFullReliable(const FVmcDataFull& Data);

	UFUNCTION(NetMulticast, Reliable)
	void MulticastSendVmcFullReliable(const FVmcDataFull& Data);

	// ── 1단계: 이름 → 인덱스 ──
	UFUNCTION(Server, Unreliable)
	void ServerGetVmcIndexed(const FVmcDataIndexed& Data);

	UFUNCTION(NetMulticast, Unreliable)
	void MulticastSendVmcIndexed(const FVmcDataIndexed& Data);

	// ── 2단계: 회전 양자화 + 루트만 위치 ──
	UFUNCTION(Server, Unreliable)
	void ServerGetVmcQuantized(const FVmcDataQuantized& Data);

	UFUNCTION(NetMulticast, Unreliable)
	void MulticastSendVmcQuantized(const FVmcDataQuantized& Data);

	// ── 콘솔에서 조건을 바꾸기 위한 Exec ──
	/** 0=0-A, 1=0-B, 2=0-C, 3=1단계, 4=2단계. 바꾸면 카운터도 리셋된다. */
	UFUNCTION(Exec)
	void VmcStage(int32 InStage);

	/** 본 개수를 바꾼다. 실제 VMC는 56 근처다. */
	UFUNCTION(Exec)
	void VmcBones(int32 InCount);

	/** 커브 개수를 바꾼다. 퍼펙트싱크는 52다. */
	UFUNCTION(Exec)
	void VmcCurves(int32 InCount);

	/** 송신 빈도. 0이면 프레임당 1회(원본과 동일), 30이면 4단계-3번 조건. */
	UFUNCTION(Exec)
	void VmcHz(float InHz);

	/** bCanSendData/bIsReceived 핑퐁을 켜고 끈다. */
	UFUNCTION(Exec)
	void VmcPingPong(int32 bEnable);

	/** 카운터 전부 리셋. 조건 바꾼 뒤 깨끗하게 재려고. */
	UFUNCTION(Exec)
	void VmcReset();

	/** 지금까지 누적된 결과를 표 한 줄로 찍는다. */
	UFUNCTION(Exec)
	void VmcReport();

	/** 멀티캐스트를 PC에서 쏠지, 모두에게 릴러번트한 중계 액터에서 쏠지. */
	UFUNCTION(Exec)
	void VmcRelay(int32 bEnable);

	/**
	 * 커맨드라인에서 조건을 받는다. 헤드리스로 단계를 돌려 재기 위한 것.
	 *   -vmcstage=0..4  -vmcbones=56  -vmccurves=52  -vmchz=0
	 *   -vmcpingpong=0|1  -vmcrelay=0|1  -vmcduration=20   (초 뒤 결과 찍고 종료)
	 */
	void ApplyCommandLineOverrides();

	/**
	 * 중계 액터가 받은 것을 이 PC의 계측기로 넘길 때 쓴다.
	 * 계측을 한 벌만 두어야 경로 A(PC 멀티캐스트)와 경로 B(중계기 멀티캐스트)가
	 * 같은 자로 재진다.
	 */
	void NotifyArrival(int32 InSenderId, int32 InFrameIndex, double InSendTime);

protected:
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "VMC")
	EVmcSendStage Stage = EVmcSendStage::Stage0_AsIs;

	/** VMC가 실제로 보내는 본 수. VRM 0.x 휴머노이드 55 + root. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "VMC", meta = (ClampMin = "0", ClampMax = "512"))
	int32 BoneCount = 56;

	/** 퍼펙트싱크 블렌드셰이프 수. ARKit 52. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "VMC", meta = (ClampMin = "0", ClampMax = "512"))
	int32 CurveCount = 52;

	/** 0이면 프레임당 1회(원본). >0이면 그 빈도로 제한한다. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "VMC", meta = (ClampMin = "0", ClampMax = "240"))
	float SendHz = 0.f;

	/**
	 * 원본의 bCanSendData / bIsReceived 핑퐁.
	 * 켜면 "직전 것이 돌아오기 전에는 다음 것을 안 보낸다"가 된다.
	 * 기본값은 꺼짐 — 크기 문제만 먼저 분리해 재기 위해서다.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "VMC")
	bool bUseFlagPingPong = false;

	/**
	 * false → 멀티캐스트를 이 PlayerController에서 쏜다 (3f3d48ba 그대로).
	 * true  → 서버가 중계 액터(AVmcRelayActor)에서 쏜다.
	 *
	 * 이 값 하나만 바꿔 두 경로를 비교한다. 페이로드·Server RPC 다리·지정자·
	 * 발화 빈도는 모두 같다. 바뀌는 것은 멀티캐스트를 얹은 액터의 릴러번시뿐이다.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "VMC")
	bool bUseRelayActor = false;

	/** 리포트 주기(초). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "VMC")
	float ReportInterval = 1.f;

private:
	// ── OSC 수신을 대신하는 최신값 저장소 ──
	// 원본과 같은 자료구조를 쓴다. 원본도 TMap에 FindOrAdd로 덮어쓰기만 했다.
	TMap<FString, FTransform> LatestBoneData;
	TMap<FString, float> LatestCurveData;

	/** 본/커브 이름표. VRM4U의 UE↔VRM 매핑 테이블에서 뽑은 실제 이름들. */
	TArray<FString> BoneNameTable;
	TArray<FString> CurveNameTable;

	void RebuildNameTables();

	/** OSC 수신 대신 매 프레임 최신값을 덮어쓴다. 발화는 하지 않는다. */
	void OverwriteLatestValues(float TimeSeconds);

	/** 프레임당 1회 발화. 단계에 맞는 구조체를 만들어 Server RPC를 부른다. */
	void SendOnce();

	template <typename TPayload>
	void FillCommon(TPayload& Out) const;

	/**
	 * RPC 인자가 실제로 몇 바이트로 직렬화되는지 잰다.
	 *
	 * ── 왜 FRepLayout인가 ──
	 * 처음엔 UFunction의 파라미터 프로퍼티를 꺼내 NetSerializeItem을 직접
	 * 부르려 했다. 죽는다. FStructProperty::NetSerializeItem은
	 * STRUCT_NetSerializeNative가 없으면 UE_LOG(Fatal, "Deprecated code path")로
	 * 끝난다 — CoreUObject/Private/UObject/PropertyStruct.cpp:191.
	 *
	 * 언리얼은 RPC 인자를 프로퍼티 단위로 훑지 않는다. UFunction 하나에
	 * FRepLayout을 만들어 두고 SendPropertiesForRPC로 한 번에 쓴다
	 * (Engine/Private/RepLayout.cpp:7013-7078). 그래서 같은 경로를 그대로
	 * 부른다. 엔진이 회선에 얹는 것과 같은 비트열이다.
	 *
	 * 포함되지 않은 것: 번치 헤더, 채널 헤더, 함수 인덱스, 패킷 헤더/트레일러.
	 * 즉 이 값은 페이로드 하한이고 실제 회선 바이트는 이보다 크다.
	 *
	 * @return 바이트 수. 액터 채널이 아직 없으면 -1.
	 */
	int32 MeasureRpcParamBytes(FName FunctionName, const void* PayloadData) const;

	/** 송신에 쓸 넷커넥션. 클라에서는 ServerConnection이다. */
	class UNetConnection* ResolveConnection() const;

	/** 서버측에서 중계 액터를 찾아 캐시한다. 없으면 널. */
	class AVmcRelayActor* ResolveRelay();

	TWeakObjectPtr<class AVmcRelayActor> CachedRelay;

	/** 수신 쪽 공통 처리: 도착 프레임 수, 누락, 지연을 적는다. */
	void RecordArrival(int32 InSenderId, int32 InFrameIndex, double InSendTime);

	/** 빈 페이로드일 때의 바이트 수 = 헤더 + 계측 오버헤드. */
	int32 MeasureOverheadBytes() const;

	UPackageMap* ResolvePackageMap() const;

	FName CurrentServerFunctionName() const;
	FName CurrentMulticastFunctionName() const;

	static const TCHAR* StageLabel(EVmcSendStage InStage);

	/** -vmcduration 이 주어졌을 때 결과를 찍고 프로세스를 끝낸다. */
	void AutoQuit();

	FTimerHandle AutoQuitHandle;

	// ── 송신 측(로컬 컨트롤러) 상태 ──
	int32 TxFrameIndex = 0;			// 다음에 보낼 프레임 번호
	int32 TxSentFrames = 0;			// 실제로 Server RPC를 부른 횟수
	int32 TxSkippedByPingPong = 0;	// 핑퐁 때문에 건너뛴 프레임 수
	int32 LastMeasuredBytes = 0;	// 직전 송신의 직렬화 바이트
	int32 LastOverheadBytes = 0;
	float TimeSinceSend = 0.f;

	// 원본의 핑퐁 플래그 두 개. 이름도 원본 그대로 둔다.
	bool bCanSendData = true;
	bool bIsReceived = false;

	// ── 서버 측 상태 ──
	int32 ServerRxFrames = 0;		// Server RPC가 실제로 도착한 횟수
	int32 ServerMulticastCalls = 0;	// 서버가 Multicast를 부른 횟수

	// ── 수신 측(클라이언트) 상태 ──
	int32 RxFrames = 0;				// Multicast가 도착한 횟수
	int32 RxFromOthers = 0;			// 내가 보낸 게 아닌 데이터가 온 횟수
	int32 RxGaps = 0;				// FrameIndex가 건너뛴 총 개수
	int32 RxOutOfOrder = 0;

	/**
	 * ⚠️ 송신자별로 갈라 잰다. 처음에는 `LastRxFrameIndex` 하나로 갭을 셌는데,
	 * 중계 액터 경로에서는 송신자 셋(호스트·클라1·클라2)의 프레임 번호가 섞여
	 * 들어와 갭 수치가 통째로 무의미해졌다. 경로 A에서는 송신자가 하나라
	 * 드러나지 않던 결함이다.
	 *
	 * Key = SenderId, Value = 그 송신자로부터 마지막으로 본 FrameIndex.
	 */
	TMap<int32, int32> LastFrameIndexBySender;

	/** Key = SenderId, Value = 그 송신자로부터 받은 개수. */
	TMap<int32, int32> RxCountBySender;

	/** Key = SenderId, Value = 그 송신자 기준 누락 개수. */
	TMap<int32, int32> RxGapsBySender;
	double LatencySumMs = 0.0;
	double LatencyMaxMs = 0.0;
	int32 LatencySamples = 0;

	// ── 리포트 ──
	float TimeSinceReport = 0.f;
	int32 ReportedTxFrames = 0;
	int32 ReportedRxFrames = 0;
	int32 ReportedServerRxFrames = 0;
};
