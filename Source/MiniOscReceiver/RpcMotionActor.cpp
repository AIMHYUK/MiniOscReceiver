#include "RpcMotionActor.h"

#include "ReceiveStatsComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/NetDriver.h"
#include "Engine/World.h"

ARpcMotionActor::ARpcMotionActor()
{
	PrimaryActorTick.bCanEverTick = true;

	CubeMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("CubeMesh"));
	RootComponent = CubeMesh;
	CubeMesh->SetSimulatePhysics(false);
	CubeMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);

	Stats = CreateDefaultSubobject<UReceiveStatsComponent>(TEXT("Stats"));
	Stats->Label = TEXT("RPC");
	Stats->DebugMessageKey = 2;			// OSC(1)와 겹치지 않게
	Stats->DebugColor = FColor::Orange;

	// RPC를 쓰려면 액터가 복제 대상이어야 한다.
	bReplicates = true;

	// ⚠️ 실험 설계상 가장 중요한 한 줄.
	// 이걸 켜두면 언리얼이 Transform을 자동으로 복제해버려서,
	// 우리가 보낸 RPC가 아니라 자동 복제가 큐브를 움직이게 된다.
	// 그러면 "RPC가 몇 번 도착했는가"를 재는 실험이 오염된다.
	SetReplicateMovement(false);

	// 액터 단위 복제 빈도. 서버 전체 상한(NetServerMaxTickRate)과는 별개이며,
	// 둘 중 낮은 쪽이 실질 상한이 된다.
	SetNetUpdateFrequency(100.f);
}

void ARpcMotionActor::BeginPlay()
{
	Super::BeginPlay();

	UE_LOG(LogTemp, Log, TEXT("[RPC] 시작 — 역할=%s, 송신목표=%.0fHz, 모드=%s"),
		HasAuthority() ? TEXT("서버") : TEXT("클라이언트"),
		SendHz,
		bUseReliable ? TEXT("Reliable") : TEXT("Unreliable"));

	if (!HasAuthority())
	{
		return;
	}

	// ── 서버 네트워크 틱레이트 확인 및 변경 ──
	// NetServerMaxTickRate는 UNetDriver의 config 프로퍼티다.
	// 콘솔 변수(CVar)가 아니므로 콘솔에 입력해도 바뀌지 않는다. 여기서 직접 다룬다.
	UNetDriver* NetDriver = GetWorld() ? GetWorld()->GetNetDriver() : nullptr;

	if (NetDriver == nullptr)
	{
		UE_LOG(LogTemp, Warning,
			TEXT("[RPC] NetDriver가 없다 — 스탠드얼론으로 실행 중인 것 같다. "
				 "Play 설정에서 Net Mode를 'Play As Listen Server', Players를 2로 두어야 측정이 된다."));
		return;
	}

	// UE 5.6부터 NetServerMaxTickRate 직접 접근은 deprecated 되었다.
	// 멤버가 private으로 바뀔 예정이라 접근자를 써야 다음 버전에서도 컴파일된다.
	if (OverrideNetServerMaxTickRate > 0)
	{
		const int32 Previous = NetDriver->GetNetServerMaxTickRate();
		NetDriver->SetNetServerMaxTickRate(OverrideNetServerMaxTickRate);

		UE_LOG(LogTemp, Warning, TEXT("[RPC] NetServerMaxTickRate %d → %d 로 변경"),
			Previous, OverrideNetServerMaxTickRate);
	}

	UE_LOG(LogTemp, Warning,
		TEXT("[RPC] 현재 NetServerMaxTickRate = %d  ← 클라이언트 수신 Hz는 이 값을 넘지 못한다 (송신 목표 %.0fHz)"),
		NetDriver->GetNetServerMaxTickRate(), SendHz);
}

FVector ARpcMotionActor::ComputeLocation(float TimeSeconds) const
{
	// send_osc.py 와 동일한 궤도 식.
	// 두 경로가 같은 움직임을 만들어야 육안 비교가 의미 있다.
	const float X = FMath::Cos(TimeSeconds * 2.f) * OrbitRadius;
	const float Y = FMath::Sin(TimeSeconds * 2.f) * OrbitRadius;
	const float Z = 150.f + FMath::Sin(TimeSeconds * 5.f) * 50.f;

	return FVector(X, Y, Z);
}

void ARpcMotionActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	// 송신은 서버만 한다.
	if (!HasAuthority())
	{
		return;
	}

	const float SendInterval = 1.f / FMath::Max(SendHz, 1.f);
	TimeSinceLastSend += DeltaSeconds;

	// 프레임이 길어져 여러 번 보낼 시점이 지났다면 그만큼 보낸다.
	// (프레임당 1회로 제한하면 프레임레이트가 곧 송신 상한이 되어버린다)
	while (TimeSinceLastSend >= SendInterval)
	{
		TimeSinceLastSend -= SendInterval;

		++SequenceCounter;
		++AttemptedSends;

		const FVector Location = ComputeLocation(GetWorld()->GetTimeSeconds());

		// 여기서 RPC를 "호출"하지만, 실제 네트워크 송신은 이 순간이 아니다.
		// 엔진의 네트워크 틱에서 묶여 나가며, 그 빈도가 NetServerMaxTickRate다.
		if (bUseReliable)
		{
			MulticastMotionReliable(Location, SequenceCounter);
		}
		else
		{
			MulticastMotionUnreliable(Location, SequenceCounter);
		}
	}

	// ── 서버 측 송신 시도 빈도 리포트 ──
	// 클라이언트의 수신 Hz와 대조하기 위한 기준값이다.
	TimeSinceServerReport += DeltaSeconds;
	if (TimeSinceServerReport >= 1.f)
	{
		const int32 Delta = AttemptedSends - LastReportedAttempts;
		const float AttemptHz = Delta / TimeSinceServerReport;

		UE_LOG(LogTemp, Log, TEXT("[RPC][서버] 송신 시도 %.1f Hz (누적 %d)"), AttemptHz, AttemptedSends);

		if (GEngine != nullptr)
		{
			GEngine->AddOnScreenDebugMessage(3, 1.1f, FColor::Yellow,
				FString::Printf(TEXT("%-16s 송신시도 %6.1f Hz"), TEXT("RPC(서버)"), AttemptHz));
		}

		LastReportedAttempts = AttemptedSends;
		TimeSinceServerReport = 0.f;
	}
}

void ARpcMotionActor::MulticastMotionReliable_Implementation(FVector Location, int32 SequenceNumber)
{
	HandleMotion(Location, SequenceNumber);
}

void ARpcMotionActor::MulticastMotionUnreliable_Implementation(FVector Location, int32 SequenceNumber)
{
	HandleMotion(Location, SequenceNumber);
}

void ARpcMotionActor::HandleMotion(const FVector& Location, int32 SequenceNumber)
{
	// Multicast RPC는 서버 자신에서도 즉시 실행된다.
	// 서버의 호출은 네트워크를 타지 않으므로 계측에 포함하면 안 된다.
	// (포함하면 항상 100% 수신으로 보여 실험이 무의미해진다)
	if (HasAuthority())
	{
		SetActorLocation(Location);
		return;
	}

	// 여기부터는 클라이언트 — 실제로 네트워크를 건너온 데이터다.
	if (Stats != nullptr)
	{
		Stats->RecordReceived();
		Stats->RecordApplied(SequenceNumber);
	}

	SetActorLocation(Location);
}
