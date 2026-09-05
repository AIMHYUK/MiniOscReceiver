#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Interfaces/IPv4/IPv4Address.h"
#include "MulticastBoneSenderActor.generated.h"

class FSocket;
class FInternetAddr;

UENUM()
enum class EMulticastBoneEncoding : uint8
{
	Full	= 0	UMETA(DisplayName = "0 이름+위치/회전/스케일 전부"),
	Indexed	= 1	UMETA(DisplayName = "1 이름 제거"),
	Quant	= 2	UMETA(DisplayName = "2 회전만 int16 양자화"),
};

/**
 * 본 데이터를 압축해 UDP 멀티캐스트로 뿌리는 **언리얼 측** 송신기.
 *
 * ── 왜 만드나 ─────────────────────────────────────────────────────────────
 * 3-10까지 송신은 전부 Tools/multicast_bones.py 였다. 그래서 원래 시나리오
 * ("호스트가 받은 모션을 관객 PC로 재전송")의 송신 측이 비어 있었다.
 * 이 액터가 그 자리를 메운다.
 *
 * ── 파이썬 송신기와 무엇이 다른가 ─────────────────────────────────────────
 * 와이어 포맷은 **바이트 단위로 같다**(MVB1 헤더 21B + 같은 본문 배치).
 * 같지 않으면 기존 파이썬 수신기가 대조군 노릇을 못 하기 때문이다.
 *
 * 다른 것은 **타이밍**이다.
 *
 *   파이썬 : t0 + (frame+1)*interval 로 절대 시각을 잡고 그때까지 잔다.
 *            프레임레이트라는 개념이 없어 120Hz면 정확히 120Hz다.
 *   언리얼 : 게임 스레드 Tick에서 보낸다. **프레임레이트에 묶인다.**
 *
 * 이게 결함이 아니라 **재현 대상**이다. Stage On의 호스트는 돌아가는 게임이었고
 * 송신도 게임 스레드에서 일어났다. FPS가 흔들리면 송신도 흔들린다.
 *
 * ── 여기서 갈리는 두 가지 정책 ────────────────────────────────────────────
 * FPS가 목표 Hz보다 낮을 때 개발자가 고르게 되는 두 갈래를 스위치로 뒀다.
 *
 *   기본 (bCatchUp = false) : 틱당 최대 1프레임. 밀린 건 버린다.
 *                             → 송신 Hz가 FPS까지 깎인다. 버스트는 없다.
 *   -mccatchup              : 밀린 만큼 한 틱에 몰아 보낸다.
 *                             → 송신 Hz는 유지되지만 **버스트**가 생긴다.
 *
 * 3-5에서 "버퍼가 한계면 버스트가 유실을 만든다"를 이미 쟀다. 두 정책이
 * 수신 측에서 어떻게 갈리는지가 이 액터로 재려는 것이다.
 */
UCLASS()
class MINIOSCRECEIVER_API AMulticastBoneSenderActor : public AActor
{
	GENERATED_BODY()

public:
	AMulticastBoneSenderActor();

	virtual void Tick(float DeltaSeconds) override;

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	/** 멀티캐스트 그룹. 수신기와 같은 값을 쓴다. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "멀티캐스트")
	FString MulticastGroup = TEXT("239.1.1.1");

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "멀티캐스트")
	int32 Port = 5500;

	/** 내보낼 랜카드 IP. 안 주면 OS가 고른다 — VPN·가상 스위치로 새어 나갈 수 있다. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "멀티캐스트")
	FString MulticastInterface = TEXT("0.0.0.0");

	/** 1이면 같은 서브넷 밖으로 안 나간다. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "멀티캐스트")
	int32 Ttl = 1;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "페이로드")
	int32 BoneCount = 200;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "페이로드")
	int32 CurveCount = 52;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "페이로드")
	EMulticastBoneEncoding Encoding = EMulticastBoneEncoding::Quant;

	/** 목표 송신 빈도. FPS가 이보다 낮으면 실제로는 못 채운다 — 그게 측정 대상이다. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "송신")
	float TargetHz = 120.0f;

	/** 초. 0이면 끌 때까지 계속 보낸다. 워밍업이 끝난 시점부터 센다. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "송신")
	float Duration = 25.0f;

	/**
	 * 이 시간 동안은 보내지도 세지도 않는다.
	 * 엔진이 막 뜬 첫 1초는 FPS가 아직 목표에 못 올라온다(실측 90.4 FPS).
	 * 그걸 측정에 넣으면 "프레임레이트가 못 따라갔다"가 아니라
	 * "부팅 중이었다"를 재게 된다.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "송신")
	float WarmupSeconds = 1.5f;

	/**
	 * 밀린 프레임을 한 틱에 몰아 보낼지.
	 * false = 틱당 1개(송신 Hz가 FPS로 깎임) / true = 몰아보냄(버스트 발생)
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "송신")
	bool bCatchUp = false;

	/** Duration이 끝나면 프로세스를 종료한다. 배치로 여러 라운드 돌릴 때 쓴다. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "송신")
	bool bQuitWhenDone = false;

private:
	void ApplyCommandLineOverrides();
	bool StartSending();
	void StopSending();

	/** 본 이름표. multicast_bones.py 의 bone_names() 와 같은 규칙으로 만든다. */
	void BuildBoneNames();

	/** 한 프레임을 통째로 인코딩한다. 파이썬 encode() 와 바이트 단위로 같아야 한다. */
	void EncodeFrame(int32 FrameIndex, TArray<uint8>& Out) const;

	void SendOneFrame();
	void ReportAndReset(double Now);
	void Finish();

	FSocket* Socket = nullptr;
	TSharedPtr<FInternetAddr> Destination;

	/** full 인코딩에서만 쓴다. 미리 UTF-8로 굽어놓는다 — 매 프레임 변환하면 그게 비용이 된다. */
	TArray<TArray<uint8>> BoneNamesUtf8;

	bool bRunning = false;
	/** 워밍업이 끝나 실제 송신·계측이 시작됐는지. */
	bool bWarmedUp = false;
	int32 NextFrameIndex = 0;
	double Accumulator = 0.0;
	/** 액터가 뜬 시각. 워밍업 판정에만 쓴다. */
	double SpawnTime = 0.0;
	/** 워밍업이 끝난 시각. 모든 측정의 원점이다. */
	double StartTime = 0.0;
	double LastReportTime = 0.0;

	/** 이번 보고 구간 통계. */
	int32 SentThisWindow = 0;
	int64 BytesThisWindow = 0;
	int32 TicksThisWindow = 0;
	/** 한 틱에 2개 이상 보낸 횟수와 그 최대치 — catchup 정책의 버스트를 본다. */
	int32 BurstTicksThisWindow = 0;
	int32 MaxPerTickThisWindow = 0;

	/** 전체 누적. */
	int32 TotalSent = 0;
	int64 TotalBytes = 0;
	int32 TotalSendFailures = 0;
	/** 틱당 1개 정책에서 목표를 못 채워 버린 프레임 수. */
	int32 TotalSkipped = 0;
};
