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

	UE_LOG(LogTemp, Log,
		TEXT("[%s] 수신 %.1f Hz / 적용 %.1f Hz / 누적 %d / 유실 %d / 순서역전 %d / 실패 %d"),
		*Label, ReceiveHz, AppliedHz, CurrentReceived, TotalDropped, TotalOutOfOrder, TotalFailures);

	if (GEngine != nullptr)
	{
		GEngine->AddOnScreenDebugMessage(
			DebugMessageKey,
			ReportInterval + 0.1f,
			DebugColor,
			FString::Printf(TEXT("%-16s 수신 %6.1f Hz | 적용 %6.1f Hz | 유실 %d"),
				*Label, ReceiveHz, AppliedHz, TotalDropped));
	}

	LastReportedReceived = CurrentReceived;
	LastReportedApplied = TotalApplied;
	TimeSinceReport = 0.f;
}
