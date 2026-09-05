#include "VmcRelayActor.h"

#include "VmcReproPlayerController.h"
#include "Engine/World.h"

AVmcRelayActor::AVmcRelayActor()
{
	PrimaryActorTick.bCanEverTick = false;

	bReplicates = true;

	// 이 한 줄이 대조군의 전부다.
	// AActor::IsNetRelevantFor 가 bAlwaysRelevant 를 가장 먼저 본다
	// (Engine/Private/ActorReplication.cpp:386). PlayerController 는 반대로
	// bOnlyRelevantToOwner 가 서 있어 소유자 아닌 커넥션에서 false 가 된다.
	bAlwaysRelevant = true;

	// ⚠️ PlayerController와 같은 값으로 맞춘다.
	// 처음엔 10으로 뒀는데, 그러면 경로 A(PC, 기본 100)와 경로 B가 릴러번시 말고도
	// 갱신 빈도까지 달라진다. 통제되지 않은 변수가 하나 끼면 도착률 차이를
	// 릴러번시 탓으로 돌릴 수 없다.
	SetNetUpdateFrequency(100.f);
}

void AVmcRelayActor::BeginPlay()
{
	Super::BeginPlay();

	UE_LOG(LogTemp, Warning, TEXT("[VMC][중계기] 준비됨 — 역할=%s / bAlwaysRelevant=%s"),
		HasAuthority() ? TEXT("서버") : TEXT("클라"),
		bAlwaysRelevant ? TEXT("true") : TEXT("false"));
}

void AVmcRelayActor::ForwardArrival(int32 InSenderId, int32 InFrameIndex, double InSendTime)
{
	UWorld* World = GetWorld();
	if (World == nullptr)
	{
		return;
	}

	// 이 프로세스의 로컬 PC로 넘긴다. 계측은 PC 쪽에 한 벌만 두어야
	// 경로 A와 경로 B가 같은 자로 재진다.
	if (AVmcReproPlayerController* PC =
		Cast<AVmcReproPlayerController>(World->GetFirstPlayerController()))
	{
		PC->NotifyArrival(InSenderId, InFrameIndex, InSendTime);
	}
}

void AVmcRelayActor::MulticastRelayAsIs_Implementation(const FVmcDataAsIs& Data)
{
	ForwardArrival(Data.SenderId, Data.FrameIndex, Data.SendTimeSeconds);
}

void AVmcRelayActor::MulticastRelayFull_Implementation(const FVmcDataFull& Data)
{
	ForwardArrival(Data.SenderId, Data.FrameIndex, Data.SendTimeSeconds);
}

void AVmcRelayActor::MulticastRelayFullReliable_Implementation(const FVmcDataFull& Data)
{
	ForwardArrival(Data.SenderId, Data.FrameIndex, Data.SendTimeSeconds);
}

void AVmcRelayActor::MulticastRelayIndexed_Implementation(const FVmcDataIndexed& Data)
{
	ForwardArrival(Data.SenderId, Data.FrameIndex, Data.SendTimeSeconds);
}

void AVmcRelayActor::MulticastRelayQuantized_Implementation(const FVmcDataQuantized& Data)
{
	ForwardArrival(Data.SenderId, Data.FrameIndex, Data.SendTimeSeconds);
}
