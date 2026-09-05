#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "MulticastAutoSpawnSubsystem.generated.h"

/**
 * 커맨드라인에 -mcgroup= 이 있으면 AMulticastBoneReceiverActor 를 자동으로 띄운다.
 *
 * ── 왜 필요한가 ───────────────────────────────────────────────────────────
 * 3-6(같은 PC 루프백)에서는 `-ExecCmds="summon MulticastBoneReceiverActor"` 로
 * 소환했다. 그런데 실제 회선 시험은 **언리얼이 안 깔린 노트북**에서 패키징 빌드로
 * 돌린다. 거기서 summon 이 안 먹으면 콘솔도 에디터도 없어 손쓸 방법이 없다.
 * 그래서 소환을 콘솔 명령이 아니라 코드로 못박는다.
 *
 * -mcgroup= 이 없으면 서브시스템 자체가 생성되지 않는다.
 * 즉 에디터와 기존 실험(OSC/RPC/VMC) 동작에는 아무 영향이 없다.
 */
UCLASS()
class MINIOSCRECEIVER_API UMulticastAutoSpawnSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
	virtual void OnWorldBeginPlay(UWorld& InWorld) override;
};
