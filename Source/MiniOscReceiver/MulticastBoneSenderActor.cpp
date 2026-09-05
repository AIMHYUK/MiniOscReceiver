#include "MulticastBoneSenderActor.h"

#include "Common/UdpSocketBuilder.h"
#include "Sockets.h"
#include "SocketSubsystem.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

namespace
{
	const uint8 MVB1_MAGIC[4] = { 'M', 'V', 'B', '1' };

	/** 이더넷 MTU 기준 한 조각에 들어가는 UDP 페이로드. IP(20)+UDP(8)를 뺀 값. */
	constexpr int32 UdpPayloadPerFragment = 1500 - 20 - 8;	// 1472

	/**
	 * multicast_bones.py 의 _SAMPLE_BONE_NAMES 와 같은 목록.
	 * 이름 길이가 full 인코딩의 크기를 그대로 결정하므로 실제 VRM 본 이름을 쓴다.
	 * 목록을 고치면 파이썬 쪽과 페이로드 크기가 어긋나 비교가 깨진다.
	 */
	const TCHAR* const SampleBoneNames[] = {
		TEXT("Hips"), TEXT("Spine"), TEXT("Chest"), TEXT("UpperChest"), TEXT("Neck"), TEXT("Head"),
		TEXT("LeftShoulder"), TEXT("LeftUpperArm"), TEXT("LeftLowerArm"), TEXT("LeftHand"),
		TEXT("RightShoulder"), TEXT("RightUpperArm"), TEXT("RightLowerArm"), TEXT("RightHand"),
		TEXT("LeftUpperLeg"), TEXT("LeftLowerLeg"), TEXT("LeftFoot"), TEXT("LeftToes"),
		TEXT("RightUpperLeg"), TEXT("RightLowerLeg"), TEXT("RightFoot"), TEXT("RightToes"),
		TEXT("LeftThumbProximal"), TEXT("LeftThumbIntermediate"), TEXT("LeftThumbDistal"),
		TEXT("LeftIndexProximal"), TEXT("LeftIndexIntermediate"), TEXT("LeftIndexDistal"),
		TEXT("LeftMiddleProximal"), TEXT("LeftMiddleIntermediate"), TEXT("LeftMiddleDistal"),
		TEXT("LeftRingProximal"), TEXT("LeftRingIntermediate"), TEXT("LeftRingDistal"),
		TEXT("LeftLittleProximal"), TEXT("LeftLittleIntermediate"), TEXT("LeftLittleDistal"),
		TEXT("RightThumbProximal"), TEXT("RightThumbIntermediate"), TEXT("RightThumbDistal"),
		TEXT("RightIndexProximal"), TEXT("RightIndexIntermediate"), TEXT("RightIndexDistal"),
		TEXT("RightMiddleProximal"), TEXT("RightMiddleIntermediate"), TEXT("RightMiddleDistal"),
		TEXT("RightRingProximal"), TEXT("RightRingIntermediate"), TEXT("RightRingDistal"),
		TEXT("RightLittleProximal"), TEXT("RightLittleIntermediate"), TEXT("RightLittleDistal"),
	};
	constexpr int32 NumSampleBoneNames = UE_ARRAY_COUNT(SampleBoneNames);

	// ── 리틀엔디언 바이트 붙이기 ──
	// USTRUCT을 통째로 memcpy 하지 않는 이유: C++ 구조체는 정렬 패딩이 들어가서
	// 파이썬 struct "<4sBHHId"(패딩 없음)와 크기가 달라진다. 헤더가 21B가 아니라
	// 24B가 되고, 그러면 파이썬 수신기가 형식오류로 버린다.
	FORCEINLINE void PutU8(TArray<uint8>& B, uint8 V) { B.Add(V); }

	FORCEINLINE void PutU16(TArray<uint8>& B, uint16 V)
	{
		B.Add(static_cast<uint8>(V & 0xFF));
		B.Add(static_cast<uint8>((V >> 8) & 0xFF));
	}

	FORCEINLINE void PutU32(TArray<uint8>& B, uint32 V)
	{
		for (int32 i = 0; i < 4; ++i) { B.Add(static_cast<uint8>((V >> (i * 8)) & 0xFF)); }
	}

	FORCEINLINE void PutI16(TArray<uint8>& B, int16 V)
	{
		PutU16(B, static_cast<uint16>(V));
	}

	FORCEINLINE void PutFloat(TArray<uint8>& B, float V)
	{
		uint32 Bits;
		FMemory::Memcpy(&Bits, &V, sizeof(Bits));
		PutU32(B, Bits);
	}

	FORCEINLINE void PutDouble(TArray<uint8>& B, double V)
	{
		uint64 Bits;
		FMemory::Memcpy(&Bits, &V, sizeof(Bits));
		for (int32 i = 0; i < 8; ++i) { B.Add(static_cast<uint8>((Bits >> (i * 8)) & 0xFF)); }
	}

	int32 FragmentCount(int32 Size)
	{
		return FMath::Max(1, FMath::DivideAndRoundUp(Size, UdpPayloadPerFragment));
	}
}

AMulticastBoneSenderActor::AMulticastBoneSenderActor()
{
	PrimaryActorTick.bCanEverTick = true;
	// 송신을 물리 이후로 미루면 프레임 끝쪽 지연이 값에 섞인다.
	PrimaryActorTick.TickGroup = TG_PrePhysics;
}

void AMulticastBoneSenderActor::BeginPlay()
{
	Super::BeginPlay();

	ApplyCommandLineOverrides();
	BuildBoneNames();

	if (!StartSending())
	{
		UE_LOG(LogTemp, Error, TEXT("[MulticastSend] %s:%d 송신 소켓 준비 실패"),
			*MulticastGroup, Port);
	}
}

void AMulticastBoneSenderActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	StopSending();
	Super::EndPlay(EndPlayReason);
}

void AMulticastBoneSenderActor::ApplyCommandLineOverrides()
{
	// 그룹·인터페이스·포트는 수신기와 **같은 이름**을 쓴다. 일부러다 —
	// 한 명령줄에서 같은 그룹을 가리키게 해야 실수가 줄어든다.
	const TCHAR* Cmd = FCommandLine::Get();

	FParse::Value(Cmd, TEXT("mcgroup="), MulticastGroup);
	FParse::Value(Cmd, TEXT("mciface="), MulticastInterface);
	FParse::Value(Cmd, TEXT("mcport="), Port);
	FParse::Value(Cmd, TEXT("mcttl="), Ttl);
	FParse::Value(Cmd, TEXT("mcbones="), BoneCount);
	FParse::Value(Cmd, TEXT("mccurves="), CurveCount);
	FParse::Value(Cmd, TEXT("mchz="), TargetHz);
	FParse::Value(Cmd, TEXT("mcduration="), Duration);
	FParse::Value(Cmd, TEXT("mcwarmup="), WarmupSeconds);

	FString EncName;
	if (FParse::Value(Cmd, TEXT("mcenc="), EncName))
	{
		if (EncName.Equals(TEXT("full"), ESearchCase::IgnoreCase))
		{
			Encoding = EMulticastBoneEncoding::Full;
		}
		else if (EncName.Equals(TEXT("indexed"), ESearchCase::IgnoreCase))
		{
			Encoding = EMulticastBoneEncoding::Indexed;
		}
		else if (EncName.Equals(TEXT("quant"), ESearchCase::IgnoreCase))
		{
			Encoding = EMulticastBoneEncoding::Quant;
		}
		else
		{
			UE_LOG(LogTemp, Warning,
				TEXT("[MulticastSend] -mcenc=%s 를 못 읽었다. full/indexed/quant 중 하나여야 한다. quant로 간다"),
				*EncName);
		}
	}

	if (FParse::Param(Cmd, TEXT("mccatchup")))	{ bCatchUp = true; }
	if (FParse::Param(Cmd, TEXT("mcquit")))		{ bQuitWhenDone = true; }

	BoneCount  = FMath::Max(1, BoneCount);
	CurveCount = FMath::Max(0, CurveCount);
	TargetHz   = FMath::Max(0.1f, TargetHz);
}

void AMulticastBoneSenderActor::BuildBoneNames()
{
	// multicast_bones.py 의 bone_names() 와 같은 규칙:
	// 표본 개수까지는 이름 그대로, 넘어가면 "이름_인덱스" 로 늘린다.
	// full 인코딩에서 이름 길이가 곧 페이로드 크기라 규칙이 어긋나면 비교가 깨진다.
	BoneNamesUtf8.Reset();
	BoneNamesUtf8.Reserve(BoneCount);

	while (BoneNamesUtf8.Num() < BoneCount)
	{
		for (int32 i = 0; i < NumSampleBoneNames && BoneNamesUtf8.Num() < BoneCount; ++i)
		{
			const int32 Index = BoneNamesUtf8.Num();
			const FString Name = (Index < NumSampleBoneNames)
				? FString(SampleBoneNames[i])
				: FString::Printf(TEXT("%s_%d"), SampleBoneNames[i], Index);

			const FTCHARToUTF8 Converted(*Name);
			TArray<uint8>& Slot = BoneNamesUtf8.AddDefaulted_GetRef();
			Slot.Append(reinterpret_cast<const uint8*>(Converted.Get()), Converted.Length());
		}
	}
}

void AMulticastBoneSenderActor::EncodeFrame(int32 FrameIndex, TArray<uint8>& Out) const
{
	Out.Reset();

	// ── 헤더 21B : magic(4) 인코딩(1) 본수(2) 커브수(2) 프레임(4) 송신시각(8) ──
	Out.Append(MVB1_MAGIC, 4);
	PutU8(Out, static_cast<uint8>(Encoding));
	PutU16(Out, static_cast<uint16>(BoneCount));
	PutU16(Out, static_cast<uint16>(CurveCount));
	PutU32(Out, static_cast<uint32>(FrameIndex));
	PutDouble(Out, FPlatformTime::Seconds());

	// 값 자체는 의미가 없다(크기를 재는 게 목적). 다만 양자화가 성립하는지 보려면
	// 회전은 -1..1 범위의 단위 쿼터니언이어야 한다. 파이썬과 같은 식을 쓴다.
	const double Ang = FrameIndex * 0.02;
	const float Qx = static_cast<float>(FMath::Sin(Ang) * 0.3);
	const float Qy = static_cast<float>(FMath::Sin(Ang * 1.3) * 0.3);
	const float Qz = static_cast<float>(FMath::Sin(Ang * 0.7) * 0.3);
	const float Qw = static_cast<float>(FMath::Sqrt(
		FMath::Max(0.0, 1.0 - (double(Qx) * Qx + double(Qy) * Qy + double(Qz) * Qz))));

	switch (Encoding)
	{
	case EMulticastBoneEncoding::Full:
		// 원본이 의도했던 형태 — 이름 + 위치/회전/스케일 전부.
		for (const TArray<uint8>& Name : BoneNamesUtf8)
		{
			PutU16(Out, static_cast<uint16>(Name.Num()));
			Out.Append(Name);
			PutFloat(Out, 0.0f); PutFloat(Out, 0.0f); PutFloat(Out, 0.0f);	// 위치
			PutFloat(Out, Qx); PutFloat(Out, Qy); PutFloat(Out, Qz); PutFloat(Out, Qw);
			PutFloat(Out, 1.0f); PutFloat(Out, 1.0f); PutFloat(Out, 1.0f);	// 스케일
		}
		for (int32 i = 0; i < CurveCount; ++i) { PutFloat(Out, 0.5f); }
		break;

	case EMulticastBoneEncoding::Indexed:
		// 이름을 뺀다. 양쪽이 같은 순서를 알면 인덱스로 충분하다.
		for (int32 b = 0; b < BoneCount; ++b)
		{
			PutFloat(Out, 0.0f); PutFloat(Out, 0.0f); PutFloat(Out, 0.0f);
			PutFloat(Out, Qx); PutFloat(Out, Qy); PutFloat(Out, Qz); PutFloat(Out, Qw);
			PutFloat(Out, 1.0f); PutFloat(Out, 1.0f); PutFloat(Out, 1.0f);
		}
		for (int32 i = 0; i < CurveCount; ++i) { PutFloat(Out, 0.5f); }
		break;

	case EMulticastBoneEncoding::Quant:
	default:
		// 회전만 int16 4개로. 위치는 루트 하나, 스케일은 안 보낸다.
		PutFloat(Out, 0.0f); PutFloat(Out, 0.0f); PutFloat(Out, 0.0f);	// 루트 위치
		{
			// ⚠️ 파이썬의 int(v * 32767) 은 0 쪽으로 **자른다**.
			// FMath::RoundToInt 를 쓰면 값이 1 어긋나 바이트가 달라진다.
			const auto Pack = [](float V) -> int16
			{
				return static_cast<int16>(static_cast<int32>(FMath::Clamp(V, -1.0f, 1.0f) * 32767.0f));
			};
			const int16 Px = Pack(Qx), Py = Pack(Qy), Pz = Pack(Qz), Pw = Pack(Qw);
			for (int32 b = 0; b < BoneCount; ++b)
			{
				PutI16(Out, Px); PutI16(Out, Py); PutI16(Out, Pz); PutI16(Out, Pw);
			}
		}
		for (int32 i = 0; i < CurveCount; ++i) { PutU8(Out, 128); }	// 커브 0..1 → 0..255
		break;
	}
}

bool AMulticastBoneSenderActor::StartSending()
{
	FIPv4Address Group;
	if (!FIPv4Address::Parse(MulticastGroup, Group))
	{
		UE_LOG(LogTemp, Error, TEXT("[MulticastSend] 그룹 주소를 못 읽었다: %s"), *MulticastGroup);
		return false;
	}

	FIPv4Address Iface = FIPv4Address::Any;
	if (!FIPv4Address::Parse(MulticastInterface, Iface))
	{
		UE_LOG(LogTemp, Warning, TEXT("[MulticastSend] 인터페이스 주소를 못 읽었다: %s → Any로 간다"),
			*MulticastInterface);
		Iface = FIPv4Address::Any;
	}

	// 송신 소켓은 그룹에 가입하지 않는다 — 가입은 받는 쪽 일이다.
	// 포트도 0으로 둔다. 5500에 묶으면 같은 기계의 수신기와 부딪힌다.
	Socket = FUdpSocketBuilder(TEXT("MulticastBoneSendSocket"))
		.AsNonBlocking()
		.AsReusable()
		.BoundToAddress(FIPv4Address::Any)
		.BoundToPort(0)
		.WithMulticastInterface(Iface)
		.WithMulticastLoopback()
		.WithMulticastTtl(Ttl)
		.WithSendBufferSize(1 << 20)
		.Build();

	if (Socket == nullptr)
	{
		return false;
	}

	ISocketSubsystem* Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	Destination = Subsystem->CreateInternetAddr();
	Destination->SetIp(Group.Value);
	Destination->SetPort(Port);

	// 크기를 먼저 찍어둔다. 조각이 2개 이상이면 하나만 잃어도 프레임 전체가 버려진다.
	TArray<uint8> Sample;
	EncodeFrame(0, Sample);
	const int32 Frag = FragmentCount(Sample.Num());

	UE_LOG(LogTemp, Log,
		TEXT("[MulticastSend] %s:%d (iface %s, TTL %d) 인코딩 %d / 본 %d 커브 %d"),
		*MulticastGroup, Port, *Iface.ToString(), Ttl,
		static_cast<int32>(Encoding), BoneCount, CurveCount);
	UE_LOG(LogTemp, Log,
		TEXT("[MulticastSend] 프레임당 %d B / IP 단편 %d개 / 목표 %.1f Hz → 초당 %.1f KB / 정책 %s"),
		Sample.Num(), Frag, TargetHz, Sample.Num() * TargetHz / 1024.0f,
		bCatchUp ? TEXT("몰아보냄(catchup)") : TEXT("틱당 1개"));

	if (Frag > 1)
	{
		UE_LOG(LogTemp, Warning,
			TEXT("[MulticastSend] MTU 초과 — 조각 %d개 중 하나만 잃어도 프레임 전체가 버려진다"), Frag);
	}

	SpawnTime = FPlatformTime::Seconds();
	StartTime = SpawnTime;
	LastReportTime = SpawnTime;
	bWarmedUp = (WarmupSeconds <= 0.0f);
	bRunning = true;

	if (!bWarmedUp)
	{
		UE_LOG(LogTemp, Log, TEXT("[MulticastSend] 워밍업 %.1f초 — 이 동안은 보내지도 세지도 않는다"),
			WarmupSeconds);
	}
	return true;
}

void AMulticastBoneSenderActor::StopSending()
{
	bRunning = false;

	if (Socket)
	{
		Socket->Close();
		ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(Socket);
		Socket = nullptr;
	}
	Destination.Reset();
}

void AMulticastBoneSenderActor::SendOneFrame()
{
	TArray<uint8> Packet;
	EncodeFrame(NextFrameIndex, Packet);

	int32 BytesSent = 0;
	const bool bOk = Socket->SendTo(Packet.GetData(), Packet.Num(), BytesSent, *Destination);

	if (!bOk || BytesSent != Packet.Num())
	{
		// 논블로킹 소켓이라 송신 버퍼가 차면 여기로 온다.
		// 이것도 결과다 — 회선이 아니라 **보내는 쪽**에서 이미 버려진 프레임이다.
		++TotalSendFailures;
	}
	else
	{
		++TotalSent;
		++SentThisWindow;
		TotalBytes += BytesSent;
		BytesThisWindow += BytesSent;
	}

	++NextFrameIndex;
}

void AMulticastBoneSenderActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	if (!bRunning || Socket == nullptr)
	{
		return;
	}

	const double Now = FPlatformTime::Seconds();

	if (!bWarmedUp)
	{
		if (Now - SpawnTime < WarmupSeconds)
		{
			return;		// 아직 부팅 중이다. 보내지도, 세지도 않는다.
		}

		// 여기가 진짜 원점이다. 누산기도 여기서 0으로 놓는다 —
		// 워밍업 동안 쌓인 값을 들고 시작하면 첫 틱에 몰아 보내게 된다.
		bWarmedUp = true;
		StartTime = Now;
		LastReportTime = Now;
		Accumulator = 0.0;
		UE_LOG(LogTemp, Log, TEXT("[MulticastSend] 워밍업 끝. 여기부터 측정한다"));
	}

	if (Duration > 0.0f && (Now - StartTime) >= Duration)
	{
		Finish();
		return;
	}

	// ── 여기가 파이썬과 갈리는 지점 ──
	// 파이썬은 절대 시각까지 자면 그만이지만, 여기서는 다음 Tick이 언제 올지 모른다.
	// DeltaSeconds를 누산해 "지금까지 몇 개를 보냈어야 하는가"를 계산한다.
	const double Interval = 1.0 / TargetHz;
	Accumulator += DeltaSeconds;

	const int32 Ready = static_cast<int32>(Accumulator / Interval);
	const int32 ToSend = bCatchUp ? Ready : FMath::Min(Ready, 1);

	for (int32 i = 0; i < ToSend; ++i)
	{
		SendOneFrame();
	}

	// 보낸 만큼만 뺀다.
	Accumulator -= ToSend * Interval;

	if (!bCatchUp)
	{
		// 틱당 1개 정책에서는 밀린 것을 **버린다**. 안 버리면 누산기가 무한히 자라고,
		// FPS가 회복되는 순간 폭발적으로 몰아 보내게 된다 — 그건 catchup 정책이다.
		Accumulator = FMath::Min(Accumulator, Interval);
	}

	// ── 못 보낸 프레임 수는 누산기 잔여분으로 세지 않는다 ──
	// 처음엔 그렇게 했는데 720 목표에 690을 보내고도 "버림 4"가 찍혔다.
	// 누산기는 보낼 때마다 깎이므로 잔여분은 "얼마나 밀렸나"를 보존하지 못한다.
	// 경과 시간에서 곧장 계산하는 쪽이 정의가 분명하고 검산도 된다.
	const int32 ShouldHaveSent = static_cast<int32>((Now - StartTime) * TargetHz);
	TotalSkipped = FMath::Max(0, ShouldHaveSent - TotalSent);

	++TicksThisWindow;
	if (ToSend > 1)
	{
		++BurstTicksThisWindow;
	}
	MaxPerTickThisWindow = FMath::Max(MaxPerTickThisWindow, ToSend);

	if (Now - LastReportTime >= 1.0)
	{
		ReportAndReset(Now);
	}
}

void AMulticastBoneSenderActor::ReportAndReset(double Now)
{
	const double Elapsed = Now - LastReportTime;
	const double SendHz = (Elapsed > 0.0) ? (SentThisWindow / Elapsed) : 0.0;
	const double Fps = (Elapsed > 0.0) ? (TicksThisWindow / Elapsed) : 0.0;

	UE_LOG(LogTemp, Log,
		TEXT("[MulticastSend] 송신 %.1f Hz / 목표 %.1f Hz / FPS %.1f / %.1f KB/s / ")
		TEXT("틱당최대 %d / 버스트틱 %d / 누적 %d / 버림 %d / 실패 %d"),
		SendHz, TargetHz, Fps, BytesThisWindow / 1024.0 / Elapsed,
		MaxPerTickThisWindow, BurstTicksThisWindow, TotalSent, TotalSkipped, TotalSendFailures);

	LastReportTime = Now;
	SentThisWindow = 0;
	BytesThisWindow = 0;
	TicksThisWindow = 0;
	BurstTicksThisWindow = 0;
	MaxPerTickThisWindow = 0;
}

void AMulticastBoneSenderActor::Finish()
{
	const double Elapsed = FPlatformTime::Seconds() - StartTime;
	const int32 Expected = static_cast<int32>(Duration * TargetHz);

	UE_LOG(LogTemp, Log, TEXT("[MulticastSend] ── 결과 ──"));
	UE_LOG(LogTemp, Log,
		TEXT("[MulticastSend]   보낸 프레임 %d / 목표 %d (%.2f%%) / %.1f KB / %.2f초 (%.1f Hz 실측)"),
		TotalSent, Expected,
		Expected > 0 ? (100.0 * TotalSent / Expected) : 0.0,
		TotalBytes / 1024.0, Elapsed, Elapsed > 0.0 ? (TotalSent / Elapsed) : 0.0);
	UE_LOG(LogTemp, Log,
		TEXT("[MulticastSend]   프레임레이트가 못 따라가 버린 프레임 %d / 소켓 송신 실패 %d"),
		TotalSkipped, TotalSendFailures);

	StopSending();

	if (bQuitWhenDone)
	{
		FPlatformMisc::RequestExit(false);
	}
}
