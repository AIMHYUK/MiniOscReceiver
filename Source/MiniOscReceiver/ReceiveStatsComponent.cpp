#include "ReceiveStatsComponent.h"

#include "Engine/Engine.h"

UReceiveStatsComponent::UReceiveStatsComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
}

void UReceiveStatsComponent::RecordReceived()
{
	// 수신 스레드에서 호출될 수 있다.
	// 일반 ++ 는 "읽고-더하고-쓰는" 세 동작이라 중간에 끼어들면 값이 어긋난다.
	FPlatformAtomics::InterlockedIncrement(&TotalReceived);
}

void UReceiveStatsComponent::RecordFailure()
{
	FPlatformAtomics::InterlockedIncrement(&TotalFailures);
}

void UReceiveStatsComponent::RecordApplied(int32 SequenceNumber)
{
	// 여기는 게임 스레드에서만 호출된다는 전제이므로 원자적 연산이 필요 없다.
	++TotalApplied;
	++AppliedThisFrame;	// 프레임 경계에서 TickComponent가 집계·리셋한다

	if (SequenceNumber < 0)
	{
		return;	// 일련번호를 안 쓰는 경로
	}

	if (LastSequence >= 0)
	{
		const int32 Expected = LastSequence + 1;

		if (SequenceNumber > Expected)
		{
			// 번호가 건너뛰었다 = 중간 패킷이 사라졌다.
			// UDP는 재전송이 없으므로 그대로 유실이다.
			TotalDropped += (SequenceNumber - Expected);
		}
		else if (SequenceNumber <= LastSequence)
		{
			// 이미 지나간 번호가 뒤늦게 도착했다 = 순서 역전.
			// UDP는 순서를 보장하지 않으므로 발생할 수 있다.
			++TotalOutOfOrder;
			return;	// 오래된 값이므로 LastSequence를 되돌리지 않는다
		}
	}

	LastSequence = SequenceNumber;
}

void UReceiveStatsComponent::TickComponent(float DeltaTime, ELevelTick TickType,
	FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	// ── 직전 프레임의 버스트 집계 ──
	// 컴포넌트 틱 순서에 따라 한 프레임 밀릴 수 있으나, 통계로 보면 영향이 없다.
	++FramesTotal;
	if (AppliedThisFrame > 0)
	{
		++FramesWithData;
		MaxBurstInWindow = FMath::Max(MaxBurstInWindow, AppliedThisFrame);
	}
	AppliedThisFrame = 0;

	if (ReportInterval <= 0.f)
	{
		return;
	}

	TimeSinceReport += DeltaTime;
	if (TimeSinceReport < ReportInterval)
	{
		return;
	}

	const int32 CurrentReceived = TotalReceived;
	const int32 ReceivedDelta = CurrentReceived - LastReportedReceived;
	const int32 AppliedDelta = TotalApplied - LastReportedApplied;

	const float ReceiveHz = ReceivedDelta / TimeSinceReport;
	const float AppliedHz = AppliedDelta / TimeSinceReport;

	// ── 버스트 지표 ──
	// 평균 버스트 = 데이터가 온 프레임에서 한 번에 몇 개씩 왔는가.
	//   1.0 에 가까우면 균등하게 도착 (부드러움)
	//   4.0 이면 4개씩 뭉쳐서 도착 → 화면에는 마지막 값만 보이므로 실질 갱신률은 1/4
	const float AvgBurst = (FramesWithData > 0)
		? static_cast<float>(AppliedDelta) / FramesWithData
		: 0.f;

	// 데이터가 하나라도 온 프레임의 비율. 낮을수록 띄엄띄엄 온다는 뜻.
	const float FrameCoverage = (FramesTotal > 0)
		? static_cast<float>(FramesWithData) / FramesTotal * 100.f
		: 0.f;

	// 실질 갱신률 — 화면에 실제로 반영되는 빈도.
	// 한 프레임에 여러 개를 적용해도 보이는 것은 마지막 값 하나뿐이다.
	const float EffectiveHz = FramesWithData / TimeSinceReport;

	// ⚠️ 프레임레이트를 함께 봐야 해석이 된다.
	// 실질 갱신 Hz는 절대 FPS를 넘을 수 없다. 프레임이 없으면 화면도 안 바뀌기 때문이다.
	//   EffectiveHz ≈ FPS  → 프레임레이트가 상한 (네트워크는 병목이 아님)
	//   EffectiveHz <  FPS → 데이터가 덜 오고 있다 (네트워크 쪽 문제)
	const float FrameHz = FramesTotal / TimeSinceReport;

	UE_LOG(LogTemp, Log,
		TEXT("[%s] 수신 %.1f Hz / 실질갱신 %.1f Hz / FPS %.1f / 평균버스트 %.2f / 최대버스트 %d / 프레임점유 %.0f%% / 유실 %d / 순서역전 %d / 실패 %d"),
		*Label, ReceiveHz, EffectiveHz, FrameHz, AvgBurst, MaxBurstInWindow, FrameCoverage,
		TotalDropped, TotalOutOfOrder, TotalFailures);

	if (GEngine != nullptr)
	{
		GEngine->AddOnScreenDebugMessage(
			DebugMessageKey,
			ReportInterval + 0.1f,
			DebugColor,
			FString::Printf(TEXT("%-6s 수신 %6.1f | 갱신 %6.1f | FPS %5.1f | 버스트 %.2f | 유실 %d"),
				*Label, ReceiveHz, EffectiveHz, FrameHz, AvgBurst, TotalDropped));
	}

	LastReportedReceived = CurrentReceived;
	LastReportedApplied = TotalApplied;
	MaxBurstInWindow = 0;
	FramesWithData = 0;
	FramesTotal = 0;
	TimeSinceReport = 0.f;
}
