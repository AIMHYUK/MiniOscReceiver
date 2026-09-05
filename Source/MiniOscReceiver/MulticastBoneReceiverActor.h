#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Containers/Queue.h"
#include "Common/UdpSocketReceiver.h"
#include "MulticastBoneReceiverActor.generated.h"

class FSocket;
class UReceiveStatsComponent;

/**
 * 압축한 본 데이터를 UDP 멀티캐스트로 받는 액터.
 *
 * ── 무엇을 재현하는가 ─────────────────────────────────────────────────────
 * Stage On에서 호스트가 받은 모션을 관객 PC로 재전송하려다 실패했다.
 * 그때 구조는 "본 하나마다 RPC"였고, 원고에 스스로 이렇게 적었다.
 *
 *     "다시 한다면 프레임마다 본을 묶어서 한번에 보낼 것 같다"
 *
 * 이 액터가 그 문장의 수신 측이다. 송신은 Tools/multicast_bones.py 가 한다.
 * RPC를 쓰지 않고 멀티캐스트 그룹 하나에 프레임당 한 번만 보내므로,
 * 수신자가 몇 명이든 송신 측 패킷 수는 늘지 않는다.
 *
 * ── 기존 실험과의 관계 ────────────────────────────────────────────────────
 * Docs/EXPERIMENT_VMC_PAYLOAD.md 는 같은 사다리(원본 → 인덱스 → 양자화)를
 * 언리얼 RPC 직렬화 바이트로 쟀다. 이 액터는 같은 사다리를 **회선 위에서**
 * 잰다. 두 숫자를 직접 비교하지 말 것 — 비교 대상은 줄어드는 비율이다.
 *
 * 계측은 AOscReceiverActor / ARpcMotionActor 와 **같은 컴포넌트**를 쓴다.
 * 서로 다른 방식으로 재면 비교가 성립하지 않기 때문이다.
 */
UCLASS()
class MINIOSCRECEIVER_API AMulticastBoneReceiverActor : public AActor
{
	GENERATED_BODY()

public:
	AMulticastBoneReceiverActor();

	virtual void Tick(float DeltaSeconds) override;

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	/** 멀티캐스트 그룹. Stage On에서 쓴 주소를 그대로 뒀다. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "멀티캐스트")
	FString MulticastGroup = TEXT("239.1.1.1");

	/** 포트. Stage On의 SendMulticastMessage와 같은 값. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "멀티캐스트")
	int32 Port = 5500;

	/**
	 * 그룹에 가입할 랜카드의 IP.
	 * 기본값 0.0.0.0은 "OS가 알아서 고르게" 둔다는 뜻인데, 랜카드가 여럿인 기계에서는
	 * 그게 엉뚱한 어댑터(가상 스위치·VPN)로 가입해 **가입은 성공하고 패킷은 0개**인
	 * 상태를 만든다. Tools/multicast_recv.py 의 --iface 와 같은 목적이다.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "멀티캐스트")
	FString MulticastInterface = TEXT("0.0.0.0");

	/**
	 * 소켓 수신 버퍼(바이트).
	 * 작으면 커널이 조용히 버린다. 페이로드가 클수록 같은 버퍼에 담기는
	 * 프레임 수가 줄어드는데, 그게 유실과 지연에 어떻게 나타나는지가
	 * 이 실험에서 실제로 갈린 지점이다.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "멀티캐스트")
	int32 ReceiveBufferSize = 1 << 20;

	/** 계측기. OSC/RPC 경로와 같은 컴포넌트. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "계측")
	TObjectPtr<UReceiveStatsComponent> Stats;

	/** 마지막으로 디코드한 본 개수. 화면 확인용. */
	UPROPERTY(VisibleInstanceOnly, BlueprintReadOnly, Category = "계측")
	int32 LastBoneCount = 0;

	/** 마지막 프레임의 회선 바이트. */
	UPROPERTY(VisibleInstanceOnly, BlueprintReadOnly, Category = "계측")
	int32 LastPayloadBytes = 0;

private:
	/** 패키징 빌드에서 그룹·인터페이스·포트를 커맨드라인으로 덮어쓴다. */
	void ApplyCommandLineOverrides();

	bool StartReceiving();
	void StopReceiving();

	/** ⚠️ 수신 전용 스레드에서 호출된다. 게임 스레드 물건을 만지면 안 된다. */
	void HandleDataReceived(const FArrayReaderPtr& Data, const FIPv4Endpoint& Sender);

	/** 게임 스레드로 넘길 한 프레임. */
	struct FBoneFrame
	{
		int32 FrameIndex = 0;
		int32 BoneCount = 0;
		int32 CurveCount = 0;
		int32 Bytes = 0;
		uint8 Encoding = 0;
		/** 양자화(int16 x4)를 풀어놓은 회전. 인코딩 2일 때만 채운다. */
		TArray<FQuat> Rotations;
		FVector RootLocation = FVector::ZeroVector;
	};

	/**
	 * 수신 스레드 → 게임 스레드 마샬링.
	 * 생산자 하나(수신 스레드) · 소비자 하나(게임 스레드)라 SPSC로 충분하다.
	 */
	TQueue<FBoneFrame, EQueueMode::Spsc> PendingFrames;

	FSocket* Socket = nullptr;
	FUdpSocketReceiver* Receiver = nullptr;
};
