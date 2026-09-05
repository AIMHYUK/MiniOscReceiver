#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "RpcMotionActor.generated.h"

class UStaticMeshComponent;
class UReceiveStatsComponent;

/**
 * OSC 경로와 비교하기 위한 RPC 경로 구현.
 *
 * 서버가 매 프레임 위치를 계산해 Multicast RPC로 뿌리고,
 * 클라이언트가 실제로 몇 번 받았는지를 OSC와 **같은 계측 컴포넌트**로 잰다.
 *
 * ── 이 실험이 확인하려는 것 ──
 * 서버가 초당 60번 RPC를 호출해도, 클라이언트가 초당 60번 받는다는 보장은 없다.
 * 언리얼의 네트워크 전송은 `NetServerMaxTickRate`(기본값 30)에 묶이기 때문이다.
 * RPC 호출은 즉시 큐에 들어가지만, 실제 송신은 네트워크 틱에서 일어난다.
 *
 * 반면 OSC 경로는 소켓에 직접 쓰므로 이 상한이 없다.
 * "RPC가 느리다"가 아니라 "RPC 경로는 엔진 틱레이트에 묶인다"가 정확한 설명이며,
 * 이 액터는 그 차이를 수치로 보여주기 위한 것이다.
 *
 * ── 테스트 방법 ──
 *   1. 에디터 Play 설정 → Net Mode: Play As Listen Server, Players: 2
 *   2. 서버 창과 클라이언트 창의 계측 로그를 비교
 *   3. 콘솔에서 `NetServerMaxTickRate 60` 등으로 바꿔가며 재측정
 */
UCLASS()
class MINIOSCRECEIVER_API ARpcMotionActor : public AActor
{
	GENERATED_BODY()

public:
	ARpcMotionActor();

	virtual void Tick(float DeltaSeconds) override;

protected:
	virtual void BeginPlay() override;

	/**
	 * 서버가 초당 몇 번 RPC 호출을 시도할지.
	 * 이 값을 60으로 두어도 클라이언트 수신은 NetServerMaxTickRate에 눌린다.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "RPC")
	float SendHz = 60.f;

	/**
	 * true  → Reliable   : 순서 보장 + 재전송. 유실은 없지만 밀리면 뒤가 전부 대기한다.
	 * false → Unreliable : 유실 가능. 최신 값만 중요한 스트림에는 이쪽이 맞다.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "RPC")
	bool bUseReliable = true;

	/**
	 * 한 프레임에 전송할 본 개수. 실제 모션캡처는 본 단위로 데이터가 온다.
	 *
	 * ── 이 값이 이 실험의 핵심 변수다 ──
	 * 초당 RPC 호출 수 = BoneCount × SendHz
	 *   본  1개 × 120Hz =    120 회/초   ← 여기서는 아무 문제도 없다
	 *   본 50개 × 120Hz =  6,000 회/초
	 *   본 100개 × 120Hz = 12,000 회/초  ← 대역폭·버퍼 한계에 걸리기 시작
	 *
	 * ⚠️ 정정 (2026-09-05) — 위 "10~15KB/s"는 **틀렸다.** 구버전 값이다.
	 * UE 5.6의 실제 기본값은 100,000 B/s 다.
	 *   Engine/Config/BaseEngine.ini:1747-1769
	 *     ConfiguredInternetSpeed=100000 / ConfiguredLanSpeed=100000
	 *     MaxClientRate=100000 / MaxInternetClientRate=100000
	 * 그리고 헤더 오버헤드 때문에 그 중 약 92%만 페이로드로 쓸 수 있다.
	 * (Docs/EXPERIMENT_WAN_RPC.md 5단계에서 상한을 바꿔가며 실측)
	 *
	 * 본 개수를 올려가며 어디서 무너지는지 확인한다.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "RPC", meta = (ClampMin = "1", ClampMax = "200"))
	int32 BoneCount = 1;

	/** 원 궤도 반지름(cm). send_osc.py 의 radius × PositionScale 과 맞추면 동일 조건이 된다. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "RPC")
	float OrbitRadius = 300.f;

	/**
	 * 서버의 네트워크 틱레이트를 강제로 바꾼다. 0이면 엔진 기본값(보통 30)을 그대로 쓴다.
	 *
	 * NetServerMaxTickRate는 콘솔 변수가 아니라 UNetDriver의 config 프로퍼티라서
	 * 콘솔에 입력해도 바뀌지 않는다. 실험 편의를 위해 여기서 직접 덮어쓴다.
	 *
	 * 이 값이 클라이언트 수신 Hz의 상한이 된다 — 그것을 확인하는 것이 이 실험의 목적이다.
	 * 30 → 60 → 120 으로 바꿔가며 클라이언트 수신 Hz가 따라 오르는지 본다.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "RPC", meta = (ClampMin = "0", ClampMax = "240"))
	int32 OverrideNetServerMaxTickRate = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "RPC")
	TObjectPtr<UStaticMeshComponent> CubeMesh;

	/** OSC 경로와 동일한 계측기. 같은 자로 재야 비교가 성립한다. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "RPC")
	TObjectPtr<UReceiveStatsComponent> Stats;

private:
	/** 서버 → 모든 클라이언트. Reliable 버전. */
	UFUNCTION(NetMulticast, Reliable)
	void MulticastMotionReliable(int32 BoneIndex, FVector Location, int32 SequenceNumber);

	/** 서버 → 모든 클라이언트. Unreliable 버전. */
	UFUNCTION(NetMulticast, Unreliable)
	void MulticastMotionUnreliable(int32 BoneIndex, FVector Location, int32 SequenceNumber);

	/** 두 RPC의 공통 처리. */
	void HandleMotion(int32 BoneIndex, const FVector& Location, int32 SequenceNumber);

	/** 시간에 따른 원 궤도 위치. send_osc.py 와 같은 식을 쓴다. */
	FVector ComputeLocation(float TimeSeconds) const;

	// ── 서버 측 상태 ──
	int32 SequenceCounter = 0;
	int32 AttemptedSends = 0;
	int32 LastReportedAttempts = 0;
	float TimeSinceLastSend = 0.f;
	float TimeSinceServerReport = 0.f;
};
