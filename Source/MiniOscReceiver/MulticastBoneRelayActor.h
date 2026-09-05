#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Containers/Queue.h"
#include "Common/UdpSocketReceiver.h"
#include "MulticastBoneRelayActor.generated.h"

class FSocket;
class FInternetAddr;

/**
 * 받은 것을 다시 뿌리는 중계기 — Stage On의 원래 구조.
 *
 * ── 3-11과 무엇이 다른가 ─────────────────────────────────────────────────
 * 3-11의 송신기는 본 데이터를 **자기가 만들어** 보냈다. 자기 클럭으로 120Hz를
 * 찍으면 그만이라 "무엇을 보낼까"를 고민할 필요가 없었다.
 *
 * 중계기는 **받은 것을** 보낸다. 그래서 셋이 새로 생긴다.
 *   1. 수신 → 재송신 사이의 지연 (수신 스레드 → 큐 → 게임 스레드 → 송신)
 *   2. 출력이 입력에 종속된다. 입력 120Hz인데 60 FPS면 큐에 2개가 쌓이고,
 *      그 중 무엇을 보낼지가 실제 선택이 된다.
 *   3. 1구간에서 잃은 것은 2구간에서 복구가 안 된다. 유실이 곱해진다.
 *
 * ── 왜 여기서만 지연을 잴 수 있나 ────────────────────────────────────────
 * 3-9 주석에 "두 기계 사이 지연은 시계 원점이 달라 측정 불가"라고 적었다.
 * 중계 지연은 **한 기계 안**에서 일어나므로 원점이 같다. 이 실험 전체에서
 * 지연을 정직하게 잴 수 있는 유일한 구간이다.
 *
 * ── 페이로드는 건드리지 않는다 ────────────────────────────────────────────
 * 받은 데이터그램을 **그대로** 다시 보낸다. 재인코딩을 섞으면 여기서 재는 지연에
 * 인코딩 비용이 들어가고, 그러면 "중계 구조가 만드는 지연"이 아니라
 * "중계 + 인코딩"을 재게 된다. 인코딩 비용은 3-11에서 따로 봤다.
 */
UCLASS()
class MINIOSCRECEIVER_API AMulticastBoneRelayActor : public AActor
{
	GENERATED_BODY()

public:
	AMulticastBoneRelayActor();

	virtual void Tick(float DeltaSeconds) override;

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	/** 입력 그룹·포트. 파이썬 송신기가 여기로 쏜다. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "중계")
	FString InGroup = TEXT("224.0.0.1");

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "중계")
	int32 InPort = 5500;

	/** 출력 그룹·포트. 기본은 같은 그룹의 다음 포트다. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "중계")
	FString OutGroup = TEXT("224.0.0.1");

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "중계")
	int32 OutPort = 5501;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "중계")
	FString MulticastInterface = TEXT("0.0.0.0");

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "중계")
	int32 Ttl = 1;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "중계")
	int32 ReceiveBufferSize = 1 << 20;

	/**
	 * 한 틱에 여러 개가 쌓였을 때 마지막 것만 보낼지.
	 *
	 * false (기본) : 쌓인 것을 순서대로 전부 보낸다. 프레임은 안 버리지만
	 *                버스트가 나가고 오래된 프레임의 지연이 그대로 쌓인다.
	 * true         : 최신 하나만 보내고 나머지는 버린다. 지연은 최소가 되지만
	 *                관객이 보는 움직임이 건너뛴다.
	 *
	 * 3-5 결론에 "지연을 줄이려면 오래된 프레임을 버리는 정책을 따로 봐야 한다"고
	 * 적어뒀다. 그 정책을 실제로 고르는 자리가 여기다.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "중계")
	bool bLatestOnly = false;

	/** 초. 0이면 끌 때까지. 워밍업이 끝난 시점부터 센다. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "중계")
	float Duration = 0.0f;

	/** 엔진 부팅 구간을 측정에서 뺀다. 3-11에서 첫 1초가 90.4 FPS로 찍혔던 그 문제. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "중계")
	float WarmupSeconds = 1.5f;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "중계")
	bool bQuitWhenDone = false;

private:
	void ApplyCommandLineOverrides();
	bool StartRelay();
	void StopRelay();

	/** ⚠️ 수신 전용 스레드에서 호출된다. 게임 스레드 물건을 만지면 안 된다. */
	void HandleDataReceived(const FArrayReaderPtr& Data, const FIPv4Endpoint& Sender);

	void ReportAndReset(double Now);
	void Finish();

	/** 큐에 실어 나르는 한 프레임. 페이로드를 그대로 들고 간다. */
	struct FRelayFrame
	{
		TArray<uint8> Payload;
		int32 FrameIndex = -1;
		/** 수신 스레드가 이 패킷을 받은 시각. 지연의 시작점이다. */
		double RecvTime = 0.0;
	};

	/** 생산자 하나(수신 스레드) · 소비자 하나(게임 스레드)라 SPSC로 충분하다. */
	TQueue<FRelayFrame, EQueueMode::Spsc> Pending;

	/** TQueue는 개수를 안 알려준다. 큐 깊이를 보려면 직접 센다. */
	FThreadSafeCounter QueueDepth;
	/** 수신 스레드가 올린 총 개수. 게임 스레드에서 읽는다. */
	FThreadSafeCounter ReceivedCount;
	/** 매직이 안 맞아 버린 패킷. */
	FThreadSafeCounter MalformedCount;

	FSocket* InSocket = nullptr;
	FUdpSocketReceiver* Receiver = nullptr;
	FSocket* OutSocket = nullptr;
	TSharedPtr<FInternetAddr> Destination;

	bool bRunning = false;
	bool bWarmedUp = false;
	double SpawnTime = 0.0;
	double StartTime = 0.0;
	double LastReportTime = 0.0;

	/** 중계 지연(ms). 끝날 때 정렬해 백분위를 낸다. */
	TArray<double> LatenciesMs;

	int32 SentThisWindow = 0;
	int32 RecvBaseThisWindow = 0;
	double LatencySumThisWindow = 0.0;
	double LatencyMaxThisWindow = 0.0;
	int32 MaxQueueDepthThisWindow = 0;

	int32 TotalSent = 0;
	int32 TotalDroppedByPolicy = 0;
	int32 TotalSendFailures = 0;
	int32 TotalReceivedAtStart = 0;
};
