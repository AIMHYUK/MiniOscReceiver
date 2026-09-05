#pragma once

#include "CoreMinimal.h"
#include "GameFramework/GameModeBase.h"
#include "VmcReproGameMode.generated.h"

/**
 * VmcReproPlayerController를 물려주기만 하는 게임모드.
 *
 * 월드 세팅에서 GameMode Override를 이걸로 두면 PIE에서 두 창 모두
 * AVmcReproPlayerController를 쓴다. 블루프린트를 따로 만들 필요가 없다.
 */
UCLASS()
class MINIOSCRECEIVER_API AVmcReproGameMode : public AGameModeBase
{
	GENERATED_BODY()

public:
	AVmcReproGameMode();

	virtual void BeginPlay() override;
};
