#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Containers/Queue.h"
#include "Interfaces/IPv4/IPv4Endpoint.h"
#include "Common/UdpSocketReceiver.h"
#include "OscParser.h"
#include "OscReceiverActor.generated.h"

class FSocket;
class UStaticMeshComponent;

/**
 * UDP로 들어오는 OSC 메시지를 직접 수신·파싱해 큐브를 움직이는 액터.
 *
 * 언리얼 OSC 플러그인(UOSCServer)을 쓰면 아래 네 가지가 전부 감춰진다.
 *   1) UDP 소켓 생성과 바인딩
 *   2) 수신 전용 백그라운드 스레드
 *   3) 바이트 → OSC 메시지 파싱
 *   4) 수신 스레드 → 게임 스레드 마샬링
 * 이 액터는 그 네 가지를 전부 직접 처리한다.
 */
UCLASS()
class MINIOSCRECEIVER_API AOscReceiverActor : public AActor
{
	GENERATED_BODY()

public:
	AOscReceiverActor();

	virtual void Tick(float DeltaSeconds) override;

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	// ── 설정 ──

	/** 수신 포트. python-osc 송신 스크립트와 반드시 일치해야 한다. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "OSC")
	int32 ListenPort = 7000;

	/** 이 주소로 온 메시지만 큐브 이동에 사용한다. 예: "/cube/pos" */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "OSC")
	FString PositionAddress = TEXT("/cube/pos");

	/** 이 주소는 위치와 분리해 로그로만 처리한다. Stage On의 "주소별 분리 처리"를 재현한 것. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "OSC")
	FString FacialAddress = TEXT("/face/blend");

	/** 수신한 좌표에 곱할 배율. 송신 측 단위와 언리얼 단위(cm)를 맞추는 용도. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "OSC")
	float PositionScale = 100.f;

	/** 소켓 수신 버퍼 크기(바이트). 작으면 버스트 트래픽에서 커널이 패킷을 버린다. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "OSC")
	int32 ReceiveBufferSize = 1 << 20;	// 1MB

	/** 계측 로그 출력 주기(초). 0이면 출력하지 않는다. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "OSC|계측")
	float StatsInterval = 1.f;

	/** 움직일 대상 큐브. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "OSC")
	TObjectPtr<UStaticMeshComponent> CubeMesh;

private:
	/** 소켓을 만들고 수신 스레드를 시작한다. 실패 시 false. */
	bool StartReceiving();

	/** 수신 스레드를 정지하고 소켓을 해제한다. */
	void StopReceiving();

	/**
	 * ⚠️ 이 함수는 게임 스레드가 아니라 FUdpSocketReceiver의 전용 스레드에서 호출된다.
	 *
	 * 그래서 여기서는 절대 다음을 하면 안 된다.
	 *   - AActor / UObject 의 상태 변경 (SetActorLocation 등)
	 *   - UPROPERTY 접근, 컴포넌트 조작
	 *   - UE_LOG 외의 엔진 서브시스템 호출
	 *
	 * 이유: 언리얼의 UObject는 스레드 세이프하지 않다.
	 *   게임 스레드가 Tick을 도는 도중 다른 스레드가 Transform을 건드리면
	 *   값이 찢어지거나(데이터 레이스), GC 타이밍과 겹치면 크래시로 이어진다.
	 *
	 * 따라서 여기서는 "파싱해서 큐에 넣는 일"까지만 하고,
	 * 실제 적용은 게임 스레드인 Tick()에서 꺼내 처리한다.
	 */
	void HandleDataReceived(const FArrayReaderPtr& DataPtr, const FIPv4Endpoint& Endpoint);

	/** 게임 스레드에서 큐를 비우며 메시지를 실제로 적용한다. */
	void DrainMessageQueue();

	/** 계측값을 주기적으로 출력한다. */
	void ReportStats(float DeltaSeconds);

	// ── 런타임 상태 ──

	FSocket* Socket = nullptr;
	FUdpSocketReceiver* Receiver = nullptr;

	/**
	 * 수신 스레드(생산자) → 게임 스레드(소비자) 전달용 큐.
	 *
	 * Spsc(Single Producer Single Consumer) 모드를 쓰는 이유:
	 *   생산자가 수신 스레드 하나, 소비자가 게임 스레드 하나로 확정되어 있어
	 *   락 없이(lock-free) 동작할 수 있고, 그만큼 수신 스레드가 블로킹되지 않는다.
	 *   수신 스레드가 멈추면 커널 버퍼가 차서 패킷이 유실되므로 이 점이 중요하다.
	 */
	TQueue<FOscMessage, EQueueMode::Spsc> MessageQueue;

	// ── 계측 ──
	// 수신 스레드에서 증가시키므로 원자적 연산을 쓴다.
	volatile int32 TotalPacketsReceived = 0;
	volatile int32 TotalParseFailures = 0;

	int32 LastReportedPackets = 0;
	int32 AppliedSinceLastReport = 0;
	float TimeSinceLastReport = 0.f;
};
