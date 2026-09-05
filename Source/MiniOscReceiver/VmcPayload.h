#pragma once

#include "CoreMinimal.h"
#include "VmcPayload.generated.h"

/**
 * VirtualIdol @ origin/JJH_ProtoV2 (3f3d48ba) 의 RPC 페이로드를 그대로 옮겨온 것.
 *
 * 원본 근거:
 *   Plugins/VRM4U/Source/VRM4UCapture/Public/VrmVMCObject.h:24-88  (FVMCData)
 *   Source/VirtualIdol/Public/JJH/JJH_IdolPlayerController.h:25-29 (RPC 지정자)
 *
 * ── 여기서 재현하려는 것 ──
 * 기존 MiniOsc 실험은 "본 하나당 RPC 한 번"(200 x 120Hz = 24,000회/초)이었다.
 * 그건 실제 프로젝트 구조가 아니다. 실제 코드는 프레임당 한 번, 본 전체를
 * 하나의 구조체에 담아 보냈다. 호출 횟수는 400분의 1인데도 실패했다.
 * 그러므로 실패 원인은 "호출이 잦아서"가 아니라 "한 번에 너무 커서"일 수 있다.
 * 이 파일은 그 가설을 크기 단독으로 분리해 재기 위한 것이다.
 */

/** 사다리 단계. 0-A가 원본 그대로이고, 아래로 갈수록 페이로드를 줄인 안이다. */
UENUM(BlueprintType)
enum class EVmcSendStage : uint8
{
	/** 0-A. 원본 FVMCData 그대로 — BoneData/CurveData에 UPROPERTY가 없다. */
	Stage0_AsIs			UMETA(DisplayName = "0-A 원본 그대로 (본/커브에 UPROPERTY 없음)"),

	/** 0-B. 저자가 의도했던 형태 — 이름 FString + FTransform 전부 복제. */
	Stage0_Full			UMETA(DisplayName = "0-B 이름 FString + FTransform 전부 복제"),

	/** 0-C. 0-B와 같은 페이로드, Multicast만 Reliable. 52f4e96a 조건 재현. */
	Stage0_FullReliable	UMETA(DisplayName = "0-C 0-B + Multicast Reliable (52f4e96a)"),

	/** 1. 본 이름을 빼고 인덱스 순서로만 보낸다. */
	Stage1_Indexed		UMETA(DisplayName = "1 본 이름 → 인덱스"),

	/** 2. 회전은 int16 4개로 양자화, 위치는 루트만. */
	Stage2_Quantized	UMETA(DisplayName = "2 회전 양자화 + 위치는 루트만"),
};

// ─────────────────────────────────────────────────────────────────────────────
// 계측용 공통 필드에 대하여
//
// 원본에는 없던 SenderId / FrameIndex / SendTimeSeconds 세 개를 넣었다.
// 각각 다음을 재기 위한 것이며, 크기 측정에서는 "빈 페이로드 오버헤드"로
// 따로 빼서 보고한다(VmcReproPlayerController.cpp 의 MeasureOverheadBytes).
//
//   SenderId        : 이 데이터를 만든 PlayerController가 누구인가
//                     → PlayerController에 건 NetMulticast가 다른 클라에게도
//                       가는지 확인하는 용도. (가지 않는다 — 아래 주석 참고)
//   FrameIndex      : 송신 프레임 수 vs 도착 프레임 수, 누락률
//   SendTimeSeconds : 송신→수신 지연. FPlatformTime::Seconds()는 프로세스 공용
//                     시계이고 PIE는 서버/클라가 한 프로세스라 그대로 비교된다.
//                     (= 실제 회선의 왕복 지연은 이 값에 들어 있지 않다)
// ─────────────────────────────────────────────────────────────────────────────

/**
 * 0-A. 원본 FVMCData 그대로.
 *
 * BoneData / CurveData 에 UPROPERTY가 없다. 오타가 아니라 원본이 그렇다.
 * (VrmVMCObject.h:36-37 — 두 줄 다 지정자 없이 선언되어 있다)
 *
 * 언리얼의 RPC 인자 직렬화는 리플렉션이 아는 프로퍼티만 훑는다.
 * UPROPERTY가 없는 멤버는 리플렉션에 존재하지 않으므로 한 바이트도 나가지 않는다.
 * 이 구조체는 그 사실을 바이트 수로 확인하기 위한 것이다.
 */
USTRUCT()
struct FVmcDataAsIs
{
	GENERATED_BODY()

	// ── 원본에 있던 것 ──
	UPROPERTY()
	FString ServerAddress;

	UPROPERTY()
	int32 Port = 0;

	// ── 계측용 추가 ──
	UPROPERTY()
	int32 SenderId = 0;

	UPROPERTY()
	int32 FrameIndex = 0;

	UPROPERTY()
	double SendTimeSeconds = 0.0;

	// ⚠️ 원본과 동일하게 UPROPERTY를 붙이지 않는다. 이게 이 단계의 전부다.
	TMap<FString, FTransform> BoneData;
	TMap<FString, float> CurveData;
};

/**
 * 0-B. 저자가 의도했던 형태.
 *
 * 원본 VrmVMCObject.h:126-127 의 MulticastSetVMCData 시그니처가
 * (TArray<FString> BoneNames, TArray<FTransform> BoneTransforms,
 *  TArray<FString> CurveNames, TArray<float> CurveValues) 였다.
 * TMap을 배열 넷으로 풀어서 보내려던 것이다(VrmVMCObject.cpp:142-161).
 *
 * 그 네 배열을 구조체 하나로 묶었다. 인자로 늘어놓든 구조체로 묶든
 * 직렬화되는 바이트는 같다 — RPC는 인자를 순서대로 이어붙일 뿐이다.
 */
USTRUCT()
struct FVmcDataFull
{
	GENERATED_BODY()

	UPROPERTY()
	FString ServerAddress;

	UPROPERTY()
	int32 Port = 0;

	UPROPERTY()
	int32 SenderId = 0;

	UPROPERTY()
	int32 FrameIndex = 0;

	UPROPERTY()
	double SendTimeSeconds = 0.0;

	UPROPERTY()
	TArray<FString> BoneNames;

	UPROPERTY()
	TArray<FTransform> BoneTransforms;

	UPROPERTY()
	TArray<FString> CurveNames;

	UPROPERTY()
	TArray<float> CurveValues;
};

/**
 * 1단계. 본 이름을 뺀다.
 *
 * 이름은 매 프레임 똑같은 문자열이다. 양쪽이 같은 순서를 알고 있으면
 * 인덱스만으로 충분하다. 커브 이름도 같은 이유로 뺀다.
 */
USTRUCT()
struct FVmcDataIndexed
{
	GENERATED_BODY()

	UPROPERTY()
	int32 SenderId = 0;

	UPROPERTY()
	int32 FrameIndex = 0;

	UPROPERTY()
	double SendTimeSeconds = 0.0;

	/** 순서 = 양쪽이 합의한 본 인덱스. */
	UPROPERTY()
	TArray<FTransform> BoneTransforms;

	UPROPERTY()
	TArray<float> CurveValues;
};

/**
 * 2단계. 회전 양자화 + 위치는 루트만.
 *
 * 본 회전은 단위 쿼터니언이라 성분이 전부 -1..1 범위다. int16로 충분하다.
 * 본 로컬 위치는 리깅상 프레임마다 바뀌지 않는다 — 바뀌는 건 루트뿐이다.
 * 스케일은 아예 보내지 않는다.
 */
USTRUCT()
struct FVmcDataQuantized
{
	GENERATED_BODY()

	UPROPERTY()
	int32 SenderId = 0;

	UPROPERTY()
	int32 FrameIndex = 0;

	UPROPERTY()
	double SendTimeSeconds = 0.0;

	/** 루트 위치만. 나머지 본은 회전만 보낸다. */
	UPROPERTY()
	FVector_NetQuantize10 RootLocation;

	/** 본당 4개 (x, y, z, w). 각 성분을 -1..1 → int16 로 매핑. */
	UPROPERTY()
	TArray<int16> PackedRotations;

	/** 커브값 0..1 → 0..255. */
	UPROPERTY()
	TArray<uint8> PackedCurves;
};

