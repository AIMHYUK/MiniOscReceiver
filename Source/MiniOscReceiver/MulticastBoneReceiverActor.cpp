#include "MulticastBoneReceiverActor.h"

#include "ReceiveStatsComponent.h"
#include "Common/UdpSocketBuilder.h"
#include "Sockets.h"
#include "SocketSubsystem.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

namespace
{
	/** 송신기(Tools/multicast_bones.py)와 합의한 헤더. 리틀엔디안으로 고정한다. */
	constexpr int32 HeaderBytes = 21;	// magic(4) + enc(1) + bones(2) + curves(2) + frame(4) + time(8)
	const uint8 Magic[4] = { 'M', 'V', 'B', '1' };

	enum class EWireEncoding : uint8
	{
		Full = 0,		// 이름 + 위치/회전/스케일 float32
		Indexed = 1,	// 이름 제거, 위치/회전/스케일 float32
		Quantized = 2,	// 루트 위치 + 본당 회전 int16 x4
	};

	/**
	 * OSC는 빅엔디안이었지만(OscParser.cpp 참고) 이 포맷은 리틀엔디안이다.
	 * 우리가 양쪽을 다 만들었으니 x86 기준으로 맞추는 편이 변환 비용이 없다.
	 * "네트워크 바이트 오더가 항상 옳다"가 아니라, 규격을 누가 정하느냐의 문제다.
	 */
	template <typename T>
	FORCEINLINE T ReadLE(const uint8* P)
	{
		T Out;
		FMemory::Memcpy(&Out, P, sizeof(T));
		return Out;
	}
}

AMulticastBoneReceiverActor::AMulticastBoneReceiverActor()
{
	PrimaryActorTick.bCanEverTick = true;

	Stats = CreateDefaultSubobject<UReceiveStatsComponent>(TEXT("Stats"));
	Stats->Label = TEXT("Multicast");
	Stats->DebugMessageKey = 3;			// OSC(1) / RPC(2) 와 겹치지 않게
	Stats->DebugColor = FColor::Green;
}

void AMulticastBoneReceiverActor::ApplyCommandLineOverrides()
{
	// 패키징한 빌드를 다른 기계에 들고 가서 돌릴 때 필요하다.
	// 에디터가 없으면 프로퍼티를 손으로 못 고치고, 이 값들은 config도 아니라
	// ini로도 안 들어온다. 그래서 커맨드라인으로 받는다.
	//
	//   MiniOscReceiver.exe -game -mcgroup=224.0.0.1 -mciface=192.168.0.10
	//
	// ⚠️ 239.x 는 공유기가 IGMP 스누핑으로 유선↔무선 구간을 걸러내는 일이 흔하다.
	//    실제 회선 시험에서는 링크로컬 대역인 224.0.0.1 을 쓴다.
	//    (Docs/EXPERIMENT_MULTICAST_BONES.md 3-9)
	const TCHAR* Cmd = FCommandLine::Get();

	FParse::Value(Cmd, TEXT("mcgroup="), MulticastGroup);
	FParse::Value(Cmd, TEXT("mciface="), MulticastInterface);
	FParse::Value(Cmd, TEXT("mcport="), Port);
	FParse::Value(Cmd, TEXT("mcrcvbuf="), ReceiveBufferSize);
}

void AMulticastBoneReceiverActor::BeginPlay()
{
	Super::BeginPlay();

	ApplyCommandLineOverrides();

	if (!StartReceiving())
	{
		UE_LOG(LogTemp, Error, TEXT("[Multicast] %s:%d 가입 실패"), *MulticastGroup, Port);
	}
}

void AMulticastBoneReceiverActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	StopReceiving();
	Super::EndPlay(EndPlayReason);
}

bool AMulticastBoneReceiverActor::StartReceiving()
{
	FIPv4Address Group;
	if (!FIPv4Address::Parse(MulticastGroup, Group))
	{
		UE_LOG(LogTemp, Error, TEXT("[Multicast] 그룹 주소를 못 읽었다: %s"), *MulticastGroup);
		return false;
	}

	// 가입할 랜카드. 파싱에 실패하면 Any(0.0.0.0)로 두고 OS에게 맡긴다 —
	// 오타 하나로 수신이 통째로 죽는 것보다 낫고, 로그에 실제 쓴 값을 찍으므로
	// 나중에 "왜 0개냐"를 추적할 수 있다.
	FIPv4Address Iface = FIPv4Address::Any;
	if (!FIPv4Address::Parse(MulticastInterface, Iface))
	{
		UE_LOG(LogTemp, Warning, TEXT("[Multicast] 인터페이스 주소를 못 읽었다: %s → Any로 간다"),
			*MulticastInterface);
		Iface = FIPv4Address::Any;
	}

	// ── 멀티캐스트 소켓 ──
	// 유니캐스트와 다른 점은 셋이다.
	//   1) 그룹에 가입해야 커널이 그 주소로 온 패킷을 올려준다 (JoinedToGroup)
	//   2) 주소를 Any로 바인딩해야 여러 프로그램이 같은 포트를 함께 들을 수 있다
	//   3) ⚠️ 윈도우에서는 IP_MULTICAST_LOOP가 **수신 소켓** 옵션이다.
	//
	// 3번이 이 실험에서 실제로 막혔던 지점이다. 가입은 성공하는데 패킷이 하나도
	// 안 올라왔다. RFC 상 IP_MULTICAST_LOOP는 송신 측 옵션이고 리눅스도 그렇게
	// 동작하지만, 윈속은 이것을 수신 측에서 해석한다. 송신기가 루프백을 켜도
	// 받는 쪽이 꺼져 있으면 같은 기계 안에서는 아무것도 도착하지 않는다.
	// (참고: FUdpSocketBuilder::WithMulticastLoopback → SetMulticastLoopback)
	Socket = FUdpSocketBuilder(TEXT("MulticastBoneSocket"))
		.AsNonBlocking()
		.AsReusable()
		.BoundToAddress(FIPv4Address::Any)
		.BoundToPort(static_cast<uint16>(Port))
		.JoinedToGroup(Group, Iface)
		.WithMulticastLoopback()
		.WithMulticastTtl(1)			// 같은 서브넷 밖으로 내보내지 않는다
		.WithReceiveBufferSize(ReceiveBufferSize)
		.Build();

	if (Socket == nullptr)
	{
		return false;
	}

	// 실제로 잡힌 버퍼 크기를 찍는다. 요청값과 다를 수 있고,
	// 이 실험에서 유실을 가른 것이 바로 이 값이다.
	int32 GrantedBuffer = 0;
	Socket->SetReceiveBufferSize(ReceiveBufferSize, GrantedBuffer);

	// Wait의 최대 대기 시간(고정 간격 폴링 아님). 패킷이 오면 즉시 깨어난다. OscReceiverActor.cpp 주석 참고.
	const FTimespan PollingInterval = FTimespan::FromMilliseconds(1);
	Receiver = new FUdpSocketReceiver(Socket, PollingInterval, TEXT("MulticastBoneThread"));
	Receiver->OnDataReceived().BindUObject(this, &AMulticastBoneReceiverActor::HandleDataReceived);
	Receiver->Start();

	UE_LOG(LogTemp, Log, TEXT("[Multicast] %s:%d 가입 (iface %s, 수신버퍼 요청 %d / 실제 %d bytes)"),
		*MulticastGroup, Port, *Iface.ToString(), ReceiveBufferSize, GrantedBuffer);
	return true;
}

void AMulticastBoneReceiverActor::StopReceiving()
{
	if (Receiver)
	{
		Receiver->Stop();
		delete Receiver;
		Receiver = nullptr;
	}
	if (Socket)
	{
		Socket->Close();
		ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(Socket);
		Socket = nullptr;
	}
}

/**
 * ⚠️ 수신 전용 스레드. 여기서 액터 상태를 만지면 안 된다.
 * 파싱까지만 하고 큐에 넣은 뒤, 적용은 게임 스레드(Tick)가 한다.
 */
void AMulticastBoneReceiverActor::HandleDataReceived(const FArrayReaderPtr& Data,
	const FIPv4Endpoint& Sender)
{
	if (!Data.IsValid() || Data->Num() < HeaderBytes)
	{
		Stats->RecordFailure();
		return;
	}

	const uint8* P = Data->GetData();
	if (FMemory::Memcmp(P, Magic, 4) != 0)
	{
		Stats->RecordFailure();
		return;
	}

	FBoneFrame Frame;
	Frame.Encoding   = P[4];
	Frame.BoneCount  = ReadLE<uint16>(P + 5);
	Frame.CurveCount = ReadLE<uint16>(P + 7);
	Frame.FrameIndex = ReadLE<int32>(P + 9);
	Frame.Bytes      = Data->Num();

	// 양자화 인코딩만 실제로 푼다. 나머지는 크기 비교가 목적이라 헤더만 읽는다.
	if (static_cast<EWireEncoding>(Frame.Encoding) == EWireEncoding::Quantized)
	{
		const int32 Need = HeaderBytes + 12 + Frame.BoneCount * 8 + Frame.CurveCount;
		if (Data->Num() < Need)
		{
			Stats->RecordFailure();
			return;
		}

		const uint8* Body = P + HeaderBytes;
		Frame.RootLocation = FVector(
			ReadLE<float>(Body + 0), ReadLE<float>(Body + 4), ReadLE<float>(Body + 8));

		// int16 -32767..32767 → -1..1 로 되돌린다.
		// 단위 쿼터니언은 성분이 전부 이 범위라 int16으로 충분하다.
		// float32(4B) → int16(2B)이므로 회전만으로 절반이 된다.
		const uint8* Q = Body + 12;
		Frame.Rotations.Reserve(Frame.BoneCount);
		for (int32 i = 0; i < Frame.BoneCount; ++i)
		{
			const int16* C = reinterpret_cast<const int16*>(Q + i * 8);
			Frame.Rotations.Emplace(
				C[0] / 32767.0, C[1] / 32767.0, C[2] / 32767.0, C[3] / 32767.0);
		}
	}

	Stats->RecordReceived();
	PendingFrames.Enqueue(MoveTemp(Frame));
}

void AMulticastBoneReceiverActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	// 한 프레임에 여러 개가 쌓여 있을 수 있다. 전부 꺼내되 마지막 것만 남는다 —
	// 이게 ReceiveStatsComponent가 "버스트"를 따로 재는 이유다.
	FBoneFrame Frame;
	while (PendingFrames.Dequeue(Frame))
	{
		LastBoneCount = Frame.BoneCount;
		LastPayloadBytes = Frame.Bytes;
		Stats->RecordApplied(Frame.FrameIndex);
	}
}
