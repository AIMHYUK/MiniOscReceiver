#include "OscReceiverActor.h"

#include "Components/StaticMeshComponent.h"
#include "Common/UdpSocketBuilder.h"
#include "Sockets.h"
#include "SocketSubsystem.h"

AOscReceiverActor::AOscReceiverActor()
{
	PrimaryActorTick.bCanEverTick = true;

	CubeMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("CubeMesh"));
	RootComponent = CubeMesh;

	// 수신 데이터로 위치를 직접 덮어쓰므로 물리 시뮬레이션은 끈다.
	CubeMesh->SetSimulatePhysics(false);
	CubeMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
}

void AOscReceiverActor::BeginPlay()
{
	Super::BeginPlay();

	if (!StartReceiving())
	{
		UE_LOG(LogTemp, Error, TEXT("[OSC] 수신 시작 실패. 포트 %d 가 이미 사용 중인지 확인하세요."), ListenPort);
	}
}

void AOscReceiverActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	// PIE를 멈춰도 수신 스레드와 소켓은 자동으로 정리되지 않는다.
	// 정리를 빼먹으면 에디터에 스레드가 남아 다음 실행에서 포트 바인딩이 실패한다.
	StopReceiving();

	Super::EndPlay(EndPlayReason);
}

/**
 * ▶ 흐름 ②③ — 소켓을 열고 수신 스레드를 띄운다.
 *   전체 데이터 흐름은 Docs/DATAFLOW.md 참고.
 */
bool AOscReceiverActor::StartReceiving()
{
	// ── 1) UDP 소켓 생성 ──
	// FUdpSocketBuilder는 소켓 생성·바인딩·옵션 설정을 체이닝으로 묶어주는 헬퍼다.
	// 내부적으로는 ISocketSubsystem::CreateSocket → Bind → SetReceiveBufferSize 를 호출한다.
	const FIPv4Endpoint Endpoint(FIPv4Address::Any, static_cast<uint16>(ListenPort));

	Socket = FUdpSocketBuilder(TEXT("MiniOscSocket"))
		.AsNonBlocking()			// 수신 대기에서 스레드를 붙잡지 않도록
		.AsReusable()				// 에디터 재실행 시 TIME_WAIT 상태 포트를 다시 잡을 수 있도록
		.BoundToEndpoint(Endpoint)	// 0.0.0.0:Port — 모든 인터페이스에서 수신
		.WithReceiveBufferSize(ReceiveBufferSize)
		.Build();

	if (Socket == nullptr)
	{
		return false;
	}

	// ── 2) 수신 전용 스레드 시작 ──
	// FUdpSocketReceiver는 내부에 FRunnable 스레드를 만들어
	// 소켓을 폴링하다가 데이터가 오면 델리게이트를 호출한다.
	//
	// 두 번째 인자는 폴링 대기 시간이다.
	// 너무 길면 수신 반응이 느려지고, 너무 짧으면 CPU를 낭비한다.
	// 1ms는 60~120Hz 스트림을 놓치지 않으면서 부하도 크지 않은 값이다.
	const FTimespan PollingInterval = FTimespan::FromMilliseconds(1);

	Receiver = new FUdpSocketReceiver(Socket, PollingInterval, TEXT("MiniOscReceiverThread"));
	Receiver->OnDataReceived().BindUObject(this, &AOscReceiverActor::HandleDataReceived);
	Receiver->Start();

	UE_LOG(LogTemp, Log, TEXT("[OSC] 포트 %d 수신 시작 (버퍼 %d bytes)"), ListenPort, ReceiveBufferSize);
	return true;
}

void AOscReceiverActor::StopReceiving()
{
	// 순서가 중요하다.
	// 수신기를 먼저 멈춰야 스레드가 소켓 접근을 그만둔다.
	// 소켓을 먼저 지우면 스레드가 해제된 소켓을 건드려 크래시가 난다.
	if (Receiver != nullptr)
	{
		Receiver->Stop();
		delete Receiver;
		Receiver = nullptr;
	}

	if (Socket != nullptr)
	{
		Socket->Close();
		// 소켓은 new로 만든 것이 아니라 서브시스템이 발급한 것이므로
		// delete가 아니라 반드시 DestroySocket으로 반납해야 한다.
		ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(Socket);
		Socket = nullptr;
	}

	UE_LOG(LogTemp, Log, TEXT("[OSC] 수신 종료 (총 %d 패킷, 파싱 실패 %d)"),
		TotalPacketsReceived, TotalParseFailures);
}

/**
 * ▶ 흐름 ④⑥ — 패킷 도착 → 파싱(⑤ 위임) → 큐 적재.
 *
 *   ⚠️ 이 함수는 수신 스레드에서 실행된다. 액터를 건드리면 안 된다.
 *   여기서 큐에 넣은 것을 게임 스레드(⑦)가 꺼내 적용한다.
 */
void AOscReceiverActor::HandleDataReceived(const FArrayReaderPtr& DataPtr, const FIPv4Endpoint& Endpoint)
{
	// ⚠️ 여기는 게임 스레드가 아니다. 헤더의 주석 참고.

	if (!DataPtr.IsValid())
	{
		return;
	}

	// 원자적 증가. 게임 스레드가 동시에 읽으므로 일반 ++ 는 값이 깨질 수 있다.
	FPlatformAtomics::InterlockedIncrement(&TotalPacketsReceived);

	FOscMessage Message;
	const bool bParsed = FOscParser::ParseMessage(
		DataPtr->GetData(),
		DataPtr->Num(),
		Message);

	if (!bParsed)
	{
		FPlatformAtomics::InterlockedIncrement(&TotalParseFailures);
		return;
	}

	// 파싱까지만 하고 큐에 넘긴다. 실제 적용은 게임 스레드의 몫.
	MessageQueue.Enqueue(MoveTemp(Message));
}

void AOscReceiverActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	DrainMessageQueue();
	ReportStats(DeltaSeconds);
}

/**
 * ▶ 흐름 ⑦⑧ — 게임 스레드에서 큐를 비우고 주소별로 분기해 적용한다.
 *   여기서부터는 액터를 안전하게 조작할 수 있다.
 */
void AOscReceiverActor::DrainMessageQueue()
{
	FOscMessage Message;

	// 한 프레임에 쌓인 메시지를 전부 비운다.
	//
	// 여기서 한 개만 꺼내면, 송신이 프레임레이트보다 빠를 때 큐가 계속 밀려
	// 지연이 무한정 누적된다(레이턴시 증가). 전부 비우고 마지막 값을 쓰는 편이
	// 실시간 스트림에서는 오히려 정확하다.
	while (MessageQueue.Dequeue(Message))
	{
		++AppliedSinceLastReport;

		// ── 주소별 분리 처리 ──
		// 같은 포트로 들어오지만 주소 패턴에 따라 다른 처리로 분기한다.
		if (Message.Address == PositionAddress)
		{
			// ",fff" — x, y, z
			if (Message.Floats.Num() >= 3)
			{
				const FVector NewLocation(
					Message.Floats[0] * PositionScale,
					Message.Floats[1] * PositionScale,
					Message.Floats[2] * PositionScale);

				SetActorLocation(NewLocation);
			}
		}
		else if (Message.Address == FacialAddress)
		{
			// 페이셜 데이터는 이 데모에서 큐브를 움직이지 않고 로그로만 확인한다.
			// (위치 데이터와 경로가 분리되어 있음을 보여주기 위한 처리)
			UE_LOG(LogTemp, VeryVerbose, TEXT("[OSC][face] %s"), *Message.ToDebugString());
		}
	}
}

void AOscReceiverActor::ReportStats(float DeltaSeconds)
{
	if (StatsInterval <= 0.f)
	{
		return;
	}

	TimeSinceLastReport += DeltaSeconds;
	if (TimeSinceLastReport < StatsInterval)
	{
		return;
	}

	const int32 CurrentTotal = TotalPacketsReceived;
	const int32 ReceivedInWindow = CurrentTotal - LastReportedPackets;

	const float ReceiveHz = ReceivedInWindow / TimeSinceLastReport;
	const float AppliedHz = AppliedSinceLastReport / TimeSinceLastReport;

	UE_LOG(LogTemp, Log,
		TEXT("[OSC][stats] 수신 %.1f Hz / 적용 %.1f Hz / 누적 %d 패킷 / 파싱실패 %d"),
		ReceiveHz, AppliedHz, CurrentTotal, TotalParseFailures);

	if (GEngine != nullptr)
	{
		GEngine->AddOnScreenDebugMessage(
			/* Key */ 1,
			/* TimeToDisplay */ StatsInterval + 0.1f,
			FColor::Cyan,
			FString::Printf(TEXT("OSC  수신 %.1f Hz | 적용 %.1f Hz | 누적 %d"),
				ReceiveHz, AppliedHz, CurrentTotal));
	}

	LastReportedPackets = CurrentTotal;
	AppliedSinceLastReport = 0;
	TimeSinceLastReport = 0.f;
}
