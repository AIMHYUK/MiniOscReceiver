#include "OscReceiverActor.h"

#include "ReceiveStatsComponent.h"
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

	Stats = CreateDefaultSubobject<UReceiveStatsComponent>(TEXT("Stats"));
	Stats->Label = TEXT("OSC");
	Stats->DebugMessageKey = 1;
	Stats->DebugColor = FColor::Cyan;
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
	// Socket->Wait(WaitForRead)로 데이터를 기다리다가, 오면 쌓인 패킷을 모두 읽어
	// 패킷마다 델리게이트를 호출한다.
	//
	// 두 번째 인자는 Wait의 최대 대기 시간이다(고정 간격 폴링이 아님).
	// 데이터가 오면 즉시 깨어나므로 수신 지연과는 무관하고,
	// 데이터가 없을 때 종료(Stop) 플래그를 확인하는 주기가 된다. 길수록 종료 반응만 늦어진다.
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

	UE_LOG(LogTemp, Log, TEXT("[OSC] 수신 종료"));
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

	// 계측 컴포넌트가 내부에서 원자적 연산을 쓴다. (수신 스레드에서 호출되므로)
	if (Stats != nullptr)
	{
		Stats->RecordReceived();
	}

	FOscMessage Message;
	const bool bParsed = FOscParser::ParseMessage(
		DataPtr->GetData(),
		DataPtr->Num(),
		Message);

	if (!bParsed)
	{
		if (Stats != nullptr)
		{
			Stats->RecordFailure();
		}
		return;
	}

	// 파싱까지만 하고 큐에 넘긴다. 실제 적용은 게임 스레드의 몫.
	MessageQueue.Enqueue(MoveTemp(Message));
}

void AOscReceiverActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	// 계측 리포트는 UReceiveStatsComponent 가 자체 Tick 에서 처리한다.
	DrainMessageQueue();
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
		// 송신 측이 일련번호를 함께 보냈다면(",fffi") 유실·순서역전 추적에 쓴다.
		// RPC 경로와 동일한 방식으로 재기 위한 것이다.
		const int32 Sequence = (Message.Ints.Num() > 0) ? Message.Ints[0] : -1;

		if (Stats != nullptr)
		{
			Stats->RecordApplied(Sequence);
		}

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

// 계측 출력은 UReceiveStatsComponent 로 옮겼다.
// OSC와 RPC가 같은 방식으로 측정되어야 비교가 성립하기 때문이다.
