#include "VmcReproGameMode.h"

#include "VmcReproPlayerController.h"
#include "VmcRelayActor.h"
#include "Engine/World.h"

AVmcReproGameMode::AVmcReproGameMode()
{
	PlayerControllerClass = AVmcReproPlayerController::StaticClass();
}

void AVmcReproGameMode::BeginPlay()
{
	Super::BeginPlay();

	// 중계 액터는 서버가 하나만 스폰한다. 클라이언트에는 복제로 내려간다.
	// -vmcrelay=0 이어도 스폰해 둔다 — 스폰 여부가 조건에 섞이지 않게 하려는 것이다.
	if (HasAuthority() && GetWorld() != nullptr)
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		AVmcRelayActor* Relay = GetWorld()->SpawnActor<AVmcRelayActor>(
			AVmcRelayActor::StaticClass(), FTransform::Identity, Params);

		UE_LOG(LogTemp, Warning, TEXT("[VMC] 중계 액터 스폰 %s"),
			Relay != nullptr ? TEXT("성공") : TEXT("실패"));
	}
}
