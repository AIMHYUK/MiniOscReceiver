#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "ReceiveStatsComponent.generated.h"

/**
 * 수신 경로의 성능을 재는 계측 컴포넌트.
 *
 * OSC 경로와 RPC 경로가 **같은 컴포넌트**를 쓰는 것이 핵심이다.
 * 서로 다른 방식으로 측정하면 비교 자체가 무의미해지므로,
 * 카운트 시점과 Hz 계산식을 하나로 통일했다.
 *
 * 측정하는 것:
 *   - 수신 Hz : 데이터가 실제로 도착한 빈도
 *   - 적용 Hz : 게임 스레드에서 실제로 반영된 빈도
 *   - 유실    : 시퀀스 번호가 건너뛴 횟수 (송신 측이 번호를 붙여줄 때만)
 *   - 순서역전: 시퀀스 번호가 되돌아온 횟수
 */
UCLASS(ClassGroup = (Custom), meta = (BlueprintSpawnableComponent))
class MINIOSCRECEIVER_API UReceiveStatsComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UReceiveStatsComponent();

	virtual void TickComponent(float DeltaTime, ELevelTick TickType,
		FActorComponentTickFunction* ThisTickFunction) override;

	/**
	 * 데이터가 도착했을 때 호출한다.
	 * ⚠️ 스레드 안전 — OSC 경로에서는 수신 스레드가 호출하므로 원자적 연산을 쓴다.
	 */
	void RecordReceived();

	/** 파싱/역직렬화에 실패했을 때 호출한다. 스레드 안전. */
	void RecordFailure();

	/**
	 * 게임 스레드에서 실제로 값을 적용했을 때 호출한다.
	 * @param SequenceNumber 송신 측이 붙인 일련번호. -1이면 유실 추적을 하지 않는다.
	 */
	void RecordApplied(int32 SequenceNumber = -1);

	/** 화면 출력에 쓸 라벨. "OSC" / "RPC(Reliable)" 처럼 구분한다. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "계측")
	FString Label = TEXT("Receiver");

	/** 리포트 주기(초). 0이면 출력하지 않는다. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "계측")
	float ReportInterval = 1.f;

	/** 화면 좌상단 디버그 메시지 슬롯. 여러 수신기를 동시에 띄울 때 겹치지 않게 다른 값을 준다. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "계측")
	int32 DebugMessageKey = 1;

	/** 화면에 표시할 색. OSC와 RPC를 눈으로 구분하기 위한 것. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "계측")
	FColor DebugColor = FColor::Cyan;

private:
	/**
	 * ── 왜 "프레임당 수신 개수"를 재는가 ──
	 *
	 * 초당 수신 개수만 보면 두 경로가 똑같이 나올 수 있다.
	 * Reliable RPC는 개수를 보장하기 때문에, 네트워크 틱이 30Hz여도
	 * 120개를 "한 틱에 4개씩 묶어서" 전부 전달한다.
	 *
	 *   균등 수신 :  ┃  ┃  ┃  ┃  ┃  ┃      → 프레임당 1개
	 *   버스트    :  ┃┃┃┃        ┃┃┃┃      → 프레임당 4개, 실질 갱신은 30Hz
	 *
	 * 한 프레임에 4개를 적용해도 화면에는 마지막 값만 보인다.
	 * 앞의 3개는 이미 지나간 자세라 버려지는 것과 같고, 이것이 "끊김"으로 체감된다.
	 *
	 * 따라서 실시간성을 보려면 개수가 아니라 **분포**를 재야 한다.
	 */
	// 수신 스레드에서 증가할 수 있으므로 원자적으로 다룬다.
	volatile int32 TotalReceived = 0;
	volatile int32 TotalFailures = 0;

	// 게임 스레드 전용
	int32 TotalApplied = 0;
	int32 TotalDropped = 0;		// 시퀀스 건너뜀
	int32 TotalOutOfOrder = 0;	// 시퀀스 역전
	int32 LastSequence = -1;

	// ── 버스트 측정 (프레임 단위) ──
	int32 AppliedThisFrame = 0;		// 이번 프레임에 적용된 개수
	int32 MaxBurstInWindow = 0;		// 리포트 구간 내 최대 버스트
	int32 FramesWithData = 0;		// 데이터가 하나라도 온 프레임 수
	int32 FramesTotal = 0;			// 전체 프레임 수

	// 직전 리포트 시점 스냅샷
	int32 LastReportedReceived = 0;
	int32 LastReportedApplied = 0;
	float TimeSinceReport = 0.f;
};
