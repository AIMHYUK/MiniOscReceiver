#include "MulticastBoneRelayActor.h"

#include "Common/UdpSocketBuilder.h"
#include "Sockets.h"
#include "SocketSubsystem.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

namespace
{
	const uint8 MVB1_MAGIC[4] = { 'M', 'V', 'B', '1' };

	/** magic(4) 인코딩(1) 본수(2) 커브수(2) 프레임(4) 송신시각(8) = 21B */
	constexpr int32 MVB1_HEADER_SIZE = 21;
	constexpr int32 MVB1_FRAME_OFFSET = 9;		// magic+enc+bones+curves 다음

	/** 리틀엔디언 uint32 읽기. 정렬을 가정할 수 없으니 바이트로 조립한다. */
	FORCEINLINE uint32 ReadU32LE(const uint8* P)
	{
		return static_cast<uint32>(P[0])
			| (static_cast<uint32>(P[1]) << 8)
			| (static_cast<uint32>(P[2]) << 16)
			| (static_cast<uint32>(P[3]) << 24);
	}

	/** 정렬된 배열에서 백분위 하나. 비어 있으면 0. */
	double Percentile(const TArray<double>& Sorted, double Fraction)
	{
		if (Sorted.Num() == 0)
		{
			return 0.0;
		}
		const int32 Index = FMath::Clamp(
			static_cast<int32>(Fraction * (Sorted.Num() - 1)), 0, Sorted.Num() - 1);
		return Sorted[Index];
	}
}

AMulticastBoneRelayActor::AMulticastBoneRelayActor()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.TickGroup = TG_PrePhysics;
}

void AMulticastBoneRelayActor::BeginPlay()
{
	Super::BeginPlay();

	ApplyCommandLineOverrides();

	if (!StartRelay())
	{
		UE_LOG(LogTemp, Error, TEXT("[Relay] 준비 실패 (입력 %s:%d → 출력 %s:%d)"),
			*InGroup, InPort, *OutGroup, OutPort);
	}
}

void AMulticastBoneRelayActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	StopRelay();
	Super::EndPlay(EndPlayReason);
}

void AMulticastBoneRelayActor::ApplyCommandLineOverrides()
{
	const TCHAR* Cmd = FCommandLine::Get();

	// 입력은 수신기와 같은 이름을 쓴다(-mcgroup/-mcport). 출력만 따로 받는다.
	FParse::Value(Cmd, TEXT("mcgroup="), InGroup);
	FParse::Value(Cmd, TEXT("mcport="), InPort);
	FParse::Value(Cmd, TEXT("mciface="), MulticastInterface);
	FParse::Value(Cmd, TEXT("mcttl="), Ttl);
	FParse::Value(Cmd, TEXT("mcrcvbuf="), ReceiveBufferSize);
	FParse::Value(Cmd, TEXT("mcduration="), Duration);
	FParse::Value(Cmd, TEXT("mcwarmup="), WarmupSeconds);

	// 출력 그룹을 안 주면 입력과 같은 그룹, 포트는 입력+1.
	// 같은 그룹·같은 포트로 두면 자기가 보낸 걸 자기가 다시 받아 무한 루프가 된다.
	OutGroup = InGroup;
	OutPort = InPort + 1;
	FParse::Value(Cmd, TEXT("mcoutgroup="), OutGroup);
	FParse::Value(Cmd, TEXT("mcoutport="), OutPort);

	if (FParse::Param(Cmd, TEXT("mclatest")))	{ bLatestOnly = true; }
	if (FParse::Param(Cmd, TEXT("mcquit")))		{ bQuitWhenDone = true; }
}

bool AMulticastBoneRelayActor::StartRelay()
{
	FIPv4Address In, Out;
	if (!FIPv4Address::Parse(InGroup, In))
	{
		UE_LOG(LogTemp, Error, TEXT("[Relay] 입력 그룹 주소를 못 읽었다: %s"), *InGroup);
		return false;
	}
	if (!FIPv4Address::Parse(OutGroup, Out))
	{
		UE_LOG(LogTemp, Error, TEXT("[Relay] 출력 그룹 주소를 못 읽었다: %s"), *OutGroup);
		return false;
	}

	if (InGroup == OutGroup && InPort == OutPort)
	{
		// 이걸 막지 않으면 자기가 보낸 패킷을 자기가 받아 프레임마다 증식한다.
		UE_LOG(LogTemp, Error,
			TEXT("[Relay] 입력과 출력이 같다(%s:%d). 자기 패킷을 자기가 받아 무한 루프가 된다"),
			*InGroup, InPort);
		return false;
	}

	FIPv4Address Iface = FIPv4Address::Any;
	if (!FIPv4Address::Parse(MulticastInterface, Iface))
	{
		UE_LOG(LogTemp, Warning, TEXT("[Relay] 인터페이스 주소를 못 읽었다: %s → Any로 간다"),
			*MulticastInterface);
		Iface = FIPv4Address::Any;
	}

	// ── 입력 소켓 : 그룹에 가입하고 전용 스레드가 받는다 ──
	InSocket = FUdpSocketBuilder(TEXT("RelayInSocket"))
		.AsNonBlocking()
		.AsReusable()
		.BoundToAddress(FIPv4Address::Any)
		.BoundToPort(static_cast<uint16>(InPort))
		.JoinedToGroup(In, Iface)
		.WithMulticastLoopback()
		.WithMulticastTtl(Ttl)
		.WithReceiveBufferSize(ReceiveBufferSize)
		.Build();

	if (InSocket == nullptr)
	{
		return false;
	}

	int32 GrantedBuffer = 0;
	InSocket->SetReceiveBufferSize(ReceiveBufferSize, GrantedBuffer);

	// ── 출력 소켓 : 가입하지 않는다. 포트도 0으로 둔다 ──
	OutSocket = FUdpSocketBuilder(TEXT("RelayOutSocket"))
		.AsNonBlocking()
		.AsReusable()
		.BoundToAddress(FIPv4Address::Any)
		.BoundToPort(0)
		.WithMulticastInterface(Iface)
		.WithMulticastLoopback()
		.WithMulticastTtl(Ttl)
		.WithSendBufferSize(1 << 20)
		.Build();

	if (OutSocket == nullptr)
	{
		return false;
	}

	ISocketSubsystem* Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	Destination = Subsystem->CreateInternetAddr();
	Destination->SetIp(Out.Value);
	Destination->SetPort(OutPort);

	// Wait의 최대 대기 시간(고정 간격 폴링 아님). 패킷이 오면 즉시 깨어난다. OscReceiverActor.cpp 주석 참고.
	const FTimespan PollingInterval = FTimespan::FromMilliseconds(1);
	Receiver = new FUdpSocketReceiver(InSocket, PollingInterval, TEXT("RelayInThread"));
	Receiver->OnDataReceived().BindUObject(this, &AMulticastBoneRelayActor::HandleDataReceived);
	Receiver->Start();

	SpawnTime = FPlatformTime::Seconds();
	StartTime = SpawnTime;
	LastReportTime = SpawnTime;
	bWarmedUp = (WarmupSeconds <= 0.0f);
	bRunning = true;

	UE_LOG(LogTemp, Log,
		TEXT("[Relay] 입력 %s:%d (iface %s, 버퍼 요청 %d / 실제 %d) → 출력 %s:%d / 정책 %s"),
		*InGroup, InPort, *Iface.ToString(), ReceiveBufferSize, GrantedBuffer,
		*OutGroup, OutPort, bLatestOnly ? TEXT("최신만") : TEXT("전부"));

	return true;
}

void AMulticastBoneRelayActor::StopRelay()
{
	bRunning = false;

	if (Receiver)
	{
		Receiver->Stop();
		delete Receiver;
		Receiver = nullptr;
	}

	ISocketSubsystem* Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	if (InSocket)
	{
		InSocket->Close();
		Subsystem->DestroySocket(InSocket);
		InSocket = nullptr;
	}
	if (OutSocket)
	{
		OutSocket->Close();
		Subsystem->DestroySocket(OutSocket);
		OutSocket = nullptr;
	}
	Destination.Reset();
}

void AMulticastBoneRelayActor::HandleDataReceived(const FArrayReaderPtr& Data,
	const FIPv4Endpoint& Sender)
{
	// ⚠️ 수신 전용 스레드다. UObject를 만지지 않는다.

	// 시각을 **여기서** 찍는 것이 이 실험의 전부다.
	// 게임 스레드에서 찍으면 큐에서 기다린 시간이 지연에서 빠져버린다.
	const double RecvTime = FPlatformTime::Seconds();

	const int32 Size = Data->Num();
	if (Size < MVB1_HEADER_SIZE || FMemory::Memcmp(Data->GetData(), MVB1_MAGIC, 4) != 0)
	{
		MalformedCount.Increment();
		return;
	}

	FRelayFrame Frame;
	Frame.RecvTime = RecvTime;
	Frame.FrameIndex = static_cast<int32>(ReadU32LE(Data->GetData() + MVB1_FRAME_OFFSET));
	Frame.Payload.Append(Data->GetData(), Size);

	ReceivedCount.Increment();
	QueueDepth.Increment();
	Pending.Enqueue(MoveTemp(Frame));
}

void AMulticastBoneRelayActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	if (!bRunning || OutSocket == nullptr)
	{
		return;
	}

	const double Now = FPlatformTime::Seconds();

	if (!bWarmedUp)
	{
		if (Now - SpawnTime < WarmupSeconds)
		{
			// 워밍업 동안 들어온 것은 흘려보낸다. 안 비우면 큐가 부풀어
			// 첫 측정 틱의 지연이 부팅 시간만큼 부풀려진다.
			FRelayFrame Discard;
			while (Pending.Dequeue(Discard))
			{
				QueueDepth.Decrement();
			}
			return;
		}

		bWarmedUp = true;
		StartTime = Now;
		LastReportTime = Now;
		TotalReceivedAtStart = ReceivedCount.GetValue();
		RecvBaseThisWindow = TotalReceivedAtStart;
		UE_LOG(LogTemp, Log, TEXT("[Relay] 워밍업 끝. 여기부터 측정한다"));
	}

	if (Duration > 0.0f && (Now - StartTime) >= Duration)
	{
		Finish();
		return;
	}

	// ── 큐를 전부 꺼낸다 ──
	// 정책이 "최신만"이면 마지막 하나만 남기고 나머지는 버린다.
	// 꺼내는 것 자체는 어느 정책이든 다 해야 한다 — 안 그러면 큐가 계속 자란다.
	TArray<FRelayFrame> Batch;
	FRelayFrame Frame;
	while (Pending.Dequeue(Frame))
	{
		QueueDepth.Decrement();
		Batch.Add(MoveTemp(Frame));
	}

	MaxQueueDepthThisWindow = FMath::Max(MaxQueueDepthThisWindow, Batch.Num());

	int32 First = 0;
	if (bLatestOnly && Batch.Num() > 1)
	{
		TotalDroppedByPolicy += Batch.Num() - 1;
		First = Batch.Num() - 1;
	}

	for (int32 i = First; i < Batch.Num(); ++i)
	{
		const FRelayFrame& F = Batch[i];

		int32 BytesSent = 0;
		const bool bOk = OutSocket->SendTo(F.Payload.GetData(), F.Payload.Num(), BytesSent, *Destination);

		// 지연은 **보낸 직후에** 찍는다. 보내기 전에 찍으면 SendTo 비용이 빠진다.
		const double SendTime = FPlatformTime::Seconds();

		if (!bOk || BytesSent != F.Payload.Num())
		{
			++TotalSendFailures;
			continue;
		}

		const double LatencyMs = (SendTime - F.RecvTime) * 1000.0;
		LatenciesMs.Add(LatencyMs);
		LatencySumThisWindow += LatencyMs;
		LatencyMaxThisWindow = FMath::Max(LatencyMaxThisWindow, LatencyMs);

		++TotalSent;
		++SentThisWindow;
	}

	if (Now - LastReportTime >= 1.0)
	{
		ReportAndReset(Now);
	}
}

void AMulticastBoneRelayActor::ReportAndReset(double Now)
{
	const double Elapsed = Now - LastReportTime;
	const int32 RecvNow = ReceivedCount.GetValue();
	const int32 RecvThisWindow = RecvNow - RecvBaseThisWindow;

	const double AvgLatency = (SentThisWindow > 0)
		? (LatencySumThisWindow / SentThisWindow) : 0.0;

	UE_LOG(LogTemp, Log,
		TEXT("[Relay] 수신 %.1f Hz / 재송신 %.1f Hz / 지연 평균 %.2f ms 최대 %.2f ms / ")
		TEXT("틱당최대 %d / 정책버림 %d / 실패 %d / 형식오류 %d"),
		RecvThisWindow / Elapsed, SentThisWindow / Elapsed,
		AvgLatency, LatencyMaxThisWindow,
		MaxQueueDepthThisWindow, TotalDroppedByPolicy, TotalSendFailures,
		MalformedCount.GetValue());

	LastReportTime = Now;
	SentThisWindow = 0;
	RecvBaseThisWindow = RecvNow;
	LatencySumThisWindow = 0.0;
	LatencyMaxThisWindow = 0.0;
	MaxQueueDepthThisWindow = 0;
}

void AMulticastBoneRelayActor::Finish()
{
	const double Elapsed = FPlatformTime::Seconds() - StartTime;
	const int32 TotalReceived = ReceivedCount.GetValue() - TotalReceivedAtStart;

	TArray<double> Sorted = LatenciesMs;
	Sorted.Sort();

	double Sum = 0.0;
	for (double V : Sorted) { Sum += V; }
	const double Avg = (Sorted.Num() > 0) ? (Sum / Sorted.Num()) : 0.0;

	UE_LOG(LogTemp, Log, TEXT("[Relay] ── 결과 ──"));
	UE_LOG(LogTemp, Log,
		TEXT("[Relay]   받은 %d / 재송신 %d / 정책으로 버린 %d / 송신실패 %d / 형식오류 %d / %.2f초"),
		TotalReceived, TotalSent, TotalDroppedByPolicy, TotalSendFailures,
		MalformedCount.GetValue(), Elapsed);
	UE_LOG(LogTemp, Log,
		TEXT("[Relay]   중계 지연(ms) 평균 %.2f / p50 %.2f / p95 %.2f / p99 %.2f / 최대 %.2f"),
		Avg, Percentile(Sorted, 0.50), Percentile(Sorted, 0.95),
		Percentile(Sorted, 0.99), Sorted.Num() > 0 ? Sorted.Last() : 0.0);
	UE_LOG(LogTemp, Log,
		TEXT("[Relay]   ※ 수신 스레드가 패킷을 받은 시각 → 게임 스레드가 재송신한 시각. ")
		TEXT("같은 기계라 시계 원점이 같다"));

	StopRelay();

	if (bQuitWhenDone)
	{
		FPlatformMisc::RequestExit(false);
	}
}
