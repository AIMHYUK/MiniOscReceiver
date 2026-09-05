#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "VmcPayload.h"
#include "VmcRelayActor.generated.h"

/**
 * 같은 페이로드를 "모두에게 릴러번트한 액터"에서 멀티캐스트하는 중계기.
 *
 * ── 무엇을 가르려고 만들었나 ──
 * PlayerController에 건 NetMulticast가 다른 클라에게 도달하지 않는 것을
 * 클라 2대로 관측했다(도착 0). 소스상 원인은 이것이다.
 *
 *   AController 생성자      : bOnlyRelevantToOwner = true   — Engine/Private/Controller.cpp:63
 *   AActor::IsNetRelevantFor: 소유자가 아니면 false          — Engine/Private/ActorReplication.cpp:384-397
 *
 * 다만 "PC라서 안 갔다"는 아직 추정이다. 안 간 이유가 릴러번시인지, 아니면
 * 페이로드·경로·타이밍의 다른 무엇인지 관측만으로는 못 가른다.
 *
 * 그래서 **딱 한 가지만 바꾼 대조군**을 만든다.
 *   경로 A(기존) : 클라 PC ──Server RPC──▶ 서버 ──▶ **PC**.Multicast
 *   경로 B(이것) : 클라 PC ──Server RPC──▶ 서버 ──▶ **이 액터**.Multicast
 *
 * 페이로드도, Server RPC 다리도, 지정자도, 발화 빈도도 같다.
 * 바뀌는 것은 멀티캐스트를 얹은 액터의 릴러번시뿐이다.
 * 여기서 다른 클라의 데이터가 도착하면 원인이 릴러번시라는 것이 닫힌다.
 *
 * 서버가 BeginPlay에서 하나만 스폰한다(AVmcReproGameMode).
 */
UCLASS()
class MINIOSCRECEIVER_API AVmcRelayActor : public AActor
{
	GENERATED_BODY()

public:
	AVmcRelayActor();

	virtual void BeginPlay() override;

	// ── PC와 같은 시그니처·지정자. 얹힌 액터만 다르다. ──
	UFUNCTION(NetMulticast, Unreliable)
	void MulticastRelayAsIs(const FVmcDataAsIs& Data);

	UFUNCTION(NetMulticast, Unreliable)
	void MulticastRelayFull(const FVmcDataFull& Data);

	UFUNCTION(NetMulticast, Reliable)
	void MulticastRelayFullReliable(const FVmcDataFull& Data);

	UFUNCTION(NetMulticast, Unreliable)
	void MulticastRelayIndexed(const FVmcDataIndexed& Data);

	UFUNCTION(NetMulticast, Unreliable)
	void MulticastRelayQuantized(const FVmcDataQuantized& Data);

private:
	/** 도착을 로컬 PlayerController의 계측기로 넘긴다. */
	void ForwardArrival(int32 InSenderId, int32 InFrameIndex, double InSendTime);
};
