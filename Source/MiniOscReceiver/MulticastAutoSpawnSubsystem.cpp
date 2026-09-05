#include "MulticastAutoSpawnSubsystem.h"

#include "MulticastBoneReceiverActor.h"
#include "MulticastBoneSenderActor.h"
#include "MulticastBoneRelayActor.h"
#include "Engine/World.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

bool UMulticastAutoSpawnSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	// 여기서는 게임 월드인지만 본다.
	// 커맨드라인 판정을 여기에 두었더니 서브시스템이 아예 안 만들어져서
	// "왜 아무 로그도 없는지"를 알 수 없었다. 판정은 OnWorldBeginPlay로 내렸다 —
	// 거기서는 최소한 "봤는데 플래그가 없더라" 를 로그로 남길 수 있다.
	const UWorld* World = Cast<UWorld>(Outer);
	return World != nullptr && World->IsGameWorld();
}

void UMulticastAutoSpawnSubsystem::OnWorldBeginPlay(UWorld& InWorld)
{
	Super::OnWorldBeginPlay(InWorld);

	const TCHAR* Cmd = FCommandLine::Get();

	FString Group;
	const bool bHasGroup  = FParse::Value(Cmd, TEXT("mcgroup="), Group);
	const bool bWantSend  = FParse::Param(Cmd, TEXT("mcsend"));
	const bool bWantRelay = FParse::Param(Cmd, TEXT("mcrelay"));

	if (!bHasGroup && !bWantSend && !bWantRelay)
	{
		// 플래그가 없으면 아무것도 안 한다. 기존 실험(OSC/RPC/VMC)에 영향 없음.
		UE_LOG(LogTemp, Verbose,
			TEXT("[MulticastAutoSpawn] -mcgroup= / -mcsend / -mcrelay 없음. 소환 안 함"));
		return;
	}

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	// 셋 중 하나만 띄운다. 한 프로세스에서 여럿을 띄우면 같은 기계에서 자기가 보낸 걸
	// 자기가 받아 숫자가 섞이고, 무엇을 재고 있는지 알 수 없게 된다.
	// 대조군이 필요하면 파이썬 쪽을 따로 띄우는 편이 낫다.
	if (bWantRelay)
	{
		AMulticastBoneRelayActor* Actor =
			InWorld.SpawnActor<AMulticastBoneRelayActor>(
				AMulticastBoneRelayActor::StaticClass(), FTransform::Identity, Params);

		UE_LOG(LogTemp, Log, TEXT("[MulticastAutoSpawn] 중계 액터 소환 %s"),
			Actor ? TEXT("성공") : TEXT("실패"));
		return;
	}

	if (bWantSend)
	{
		AMulticastBoneSenderActor* Actor =
			InWorld.SpawnActor<AMulticastBoneSenderActor>(
				AMulticastBoneSenderActor::StaticClass(), FTransform::Identity, Params);

		UE_LOG(LogTemp, Log, TEXT("[MulticastAutoSpawn] 송신 액터 소환 %s"),
			Actor ? TEXT("성공") : TEXT("실패"));
		return;
	}

	AMulticastBoneReceiverActor* Actor =
		InWorld.SpawnActor<AMulticastBoneReceiverActor>(
			AMulticastBoneReceiverActor::StaticClass(), FTransform::Identity, Params);

	// 이 줄이 로그에 없으면 소환 자체가 실패한 것이다.
	// 가입 성공/실패는 그 다음 [Multicast] 줄에서 갈린다 — 둘을 헷갈리지 말 것.
	UE_LOG(LogTemp, Log, TEXT("[MulticastAutoSpawn] 수신 액터 소환 %s (-mcgroup=%s)"),
		Actor ? TEXT("성공") : TEXT("실패"), *Group);
}
