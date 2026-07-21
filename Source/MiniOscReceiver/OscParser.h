#pragma once

#include "CoreMinimal.h"

/**
 * 파싱이 끝난 OSC 메시지 한 개.
 *
 * OSC 메시지는 "주소 패턴 + 타입 태그 + 인자들"로 이루어진다.
 *   예)  /cube/pos  ,fff  100.0  0.0  50.0
 * 타입별로 배열을 나눠 담되, 원본 순서를 알 수 있도록 TypeTags를 그대로 보존한다.
 */
struct FOscMessage
{
	/** 주소 패턴. 예: "/cube/pos" — 어떤 데이터인지 구분하는 경로 */
	FString Address;

	/** 타입 태그 문자열. 예: ",fff" — 맨 앞 콤마는 규격상 고정 */
	FString TypeTags;

	TArray<float>   Floats;
	TArray<int32>   Ints;
	TArray<FString> Strings;

	/** 로그 출력용 요약 문자열 */
	FString ToDebugString() const;
};

/**
 * OSC 1.0 바이트 스트림을 직접 파싱한다.
 *
 * 이 클래스가 이 프로젝트의 존재 이유다.
 * 언리얼 OSC 플러그인(UOSCServer)을 쓰면 이 과정이 전부 감춰지지만,
 * 실제로는 아래 세 가지 규칙을 지켜가며 바이트를 읽어야 한다.
 *
 *  1) 모든 요소는 4바이트 경계에 정렬된다.
 *     문자열은 널 종료 문자를 포함한 뒤, 4의 배수가 될 때까지 0으로 패딩된다.
 *     (규격이 32비트 워드 단위 접근을 전제로 하기 때문)
 *
 *  2) 숫자는 전부 빅엔디안(네트워크 바이트 오더)이다.
 *     x86/x64는 리틀엔디안이므로 바이트 순서를 뒤집어야 한다.
 *
 *  3) float는 IEEE754 32비트다. 바이트를 uint32로 조립한 뒤 비트 패턴을
 *     그대로 float로 재해석해야 한다. (형변환이 아니라 재해석)
 */
class FOscParser
{
public:
	/**
	 * UDP로 받은 단일 OSC 메시지를 파싱한다.
	 * @param Data   수신 버퍼 시작 주소
	 * @param Size   수신 바이트 수
	 * @param OutMessage  성공 시 채워지는 결과
	 * @return 파싱 성공 여부. 형식이 어긋나면 false (예외 대신 방어적 반환)
	 *
	 * 주의: OSC 번들(#bundle)은 이 학습용 구현에서 다루지 않는다.
	 *       번들은 타임태그 + 하위 메시지들의 중첩 구조라 별도 처리가 필요하다.
	 */
	static bool ParseMessage(const uint8* Data, int32 Size, FOscMessage& OutMessage);

private:
	/**
	 * 널 종료 문자열을 읽고, 4바이트 경계까지 오프셋을 밀어준다.
	 * OSC의 주소 패턴과 타입 태그가 모두 이 형식이다.
	 */
	static bool ReadPaddedString(const uint8* Data, int32 Size, int32& InOutOffset, FString& OutString);

	/** 빅엔디안 int32를 읽는다. */
	static bool ReadInt32BE(const uint8* Data, int32 Size, int32& InOutOffset, int32& OutValue);

	/** 빅엔디안 float32를 읽는다. */
	static bool ReadFloatBE(const uint8* Data, int32 Size, int32& InOutOffset, float& OutValue);

	/** Value를 4의 배수로 올림. OSC 패딩 계산에 사용. */
	static FORCEINLINE int32 Align4(int32 Value)
	{
		// (Value + 3) & ~3 → 4의 배수로 올림하는 관용구.
		// 하위 2비트를 버리면 4의 배수가 되므로, 먼저 3을 더해 올림 효과를 준다.
		return (Value + 3) & ~3;
	}
};
