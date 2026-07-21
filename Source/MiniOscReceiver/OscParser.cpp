#include "OscParser.h"

FString FOscMessage::ToDebugString() const
{
	FString Result = FString::Printf(TEXT("%s %s"), *Address, *TypeTags);

	for (float F : Floats)
	{
		Result += FString::Printf(TEXT(" %.3f"), F);
	}
	for (int32 I : Ints)
	{
		Result += FString::Printf(TEXT(" %d"), I);
	}
	for (const FString& S : Strings)
	{
		Result += FString::Printf(TEXT(" \"%s\""), *S);
	}

	return Result;
}

/**
 * ▶ 흐름 ⑤ — 바이트 배열을 FOscMessage로 해석한다.
 *
 *   지켜야 할 세 규칙 (자세한 설명은 Docs/DATAFLOW.md):
 *     1) 4바이트 정렬  — "/cube/pos"는 9글자지만 12바이트를 소비
 *     2) 빅엔디안      — x86은 리틀엔디안이라 순서를 뒤집어야 함
 *     3) float 재해석  — 값 변환이 아니라 같은 32비트를 다시 읽는 것
 */
bool FOscParser::ParseMessage(const uint8* Data, int32 Size, FOscMessage& OutMessage)
{
	if (Data == nullptr || Size <= 0)
	{
		return false;
	}

	int32 Offset = 0;

	// ── 1) 주소 패턴 ──
	// 반드시 '/'로 시작해야 한다. 그렇지 않으면 메시지가 아니다.
	// (예: "#bundle"로 시작하면 번들인데, 여기서는 지원하지 않으므로 거른다)
	if (!ReadPaddedString(Data, Size, Offset, OutMessage.Address))
	{
		return false;
	}
	if (!OutMessage.Address.StartsWith(TEXT("/")))
	{
		return false;
	}

	// ── 2) 타입 태그 문자열 ──
	// 규격상 반드시 ','로 시작한다. 예: ",fff" → float 3개
	// 인자가 없는 메시지도 ","만 붙여 보내는 것이 정석이지만,
	// 타입 태그를 아예 생략하는 구형 구현도 있어 그 경우는 인자 없음으로 처리한다.
	if (Offset >= Size)
	{
		OutMessage.TypeTags = TEXT(",");
		return true;
	}

	if (!ReadPaddedString(Data, Size, Offset, OutMessage.TypeTags))
	{
		return false;
	}
	if (!OutMessage.TypeTags.StartsWith(TEXT(",")))
	{
		return false;
	}

	// ── 3) 인자 ──
	// 타입 태그를 앞에서부터 훑으며, 각 태그가 지정한 크기만큼 버퍼를 읽는다.
	// 맨 앞 ','는 구분자이므로 인덱스 1부터 시작한다.
	for (int32 TagIndex = 1; TagIndex < OutMessage.TypeTags.Len(); ++TagIndex)
	{
		const TCHAR Tag = OutMessage.TypeTags[TagIndex];

		switch (Tag)
		{
		case TEXT('f'):
		{
			float Value = 0.f;
			if (!ReadFloatBE(Data, Size, Offset, Value))
			{
				return false;
			}
			OutMessage.Floats.Add(Value);
			break;
		}
		case TEXT('i'):
		{
			int32 Value = 0;
			if (!ReadInt32BE(Data, Size, Offset, Value))
			{
				return false;
			}
			OutMessage.Ints.Add(Value);
			break;
		}
		case TEXT('s'):
		{
			FString Value;
			if (!ReadPaddedString(Data, Size, Offset, Value))
			{
				return false;
			}
			OutMessage.Strings.Add(Value);
			break;
		}
		case TEXT('T'):	// true  — 값을 따로 싣지 않는 타입
		case TEXT('F'):	// false
		case TEXT('N'):	// nil
		case TEXT('I'):	// infinitum
			// 이 네 가지는 타입 태그 자체가 값이라 버퍼를 소비하지 않는다.
			break;

		default:
			// 모르는 타입 태그를 만나면 이후 오프셋을 신뢰할 수 없다.
			// 잘못된 위치에서 계속 읽으면 쓰레기 값이 나오므로 즉시 실패시킨다.
			UE_LOG(LogTemp, Warning, TEXT("[OSC] 지원하지 않는 타입 태그 '%c' (주소: %s)"),
				Tag, *OutMessage.Address);
			return false;
		}
	}

	return true;
}

bool FOscParser::ReadPaddedString(const uint8* Data, int32 Size, int32& InOutOffset, FString& OutString)
{
	if (InOutOffset >= Size)
	{
		return false;
	}

	// 널 종료 위치를 찾는다.
	int32 End = InOutOffset;
	while (End < Size && Data[End] != 0)
	{
		++End;
	}

	// 널을 못 찾고 버퍼가 끝났다면 잘린 패킷이다.
	if (End >= Size)
	{
		return false;
	}

	const int32 Length = End - InOutOffset;

	// OSC 문자열은 ASCII다. UTF8_TO_TCHAR로 변환하되 길이를 명시해 안전하게 만든다.
	OutString = FString(Length, reinterpret_cast<const ANSICHAR*>(Data + InOutOffset));

	// 널 문자 1바이트를 포함한 전체 길이를 4의 배수로 올림한 만큼 오프셋을 민다.
	// 예) "/cube" → 5글자 + 널 1 = 6바이트 → 패딩 후 8바이트 소비
	InOutOffset += Align4(Length + 1);

	return InOutOffset <= Size;
}

bool FOscParser::ReadInt32BE(const uint8* Data, int32 Size, int32& InOutOffset, int32& OutValue)
{
	// 4바이트를 온전히 읽을 수 있는지 먼저 확인한다.
	// 이 검사를 빼먹으면 조작된 패킷 하나로 버퍼 오버리드가 발생한다.
	if (InOutOffset + 4 > Size)
	{
		return false;
	}

	const uint8* P = Data + InOutOffset;

	// 빅엔디안: 가장 앞 바이트가 최상위 바이트(MSB)다.
	// 상위부터 8비트씩 밀어 넣어 32비트를 조립한다.
	const uint32 Raw =
		(static_cast<uint32>(P[0]) << 24) |
		(static_cast<uint32>(P[1]) << 16) |
		(static_cast<uint32>(P[2]) << 8) |
		(static_cast<uint32>(P[3]));

	OutValue = static_cast<int32>(Raw);
	InOutOffset += 4;

	return true;
}

bool FOscParser::ReadFloatBE(const uint8* Data, int32 Size, int32& InOutOffset, float& OutValue)
{
	int32 AsInt = 0;
	if (!ReadInt32BE(Data, Size, InOutOffset, AsInt))
	{
		return false;
	}

	// 여기가 헷갈리기 쉬운 지점.
	// (float)AsInt 처럼 캐스팅하면 "정수를 실수로 변환"해버려 값이 완전히 달라진다.
	// 우리가 원하는 건 값 변환이 아니라 "같은 32비트를 float로 재해석"하는 것이다.
	// FMemory::Memcpy로 비트를 그대로 옮기면 strict aliasing 규칙도 위반하지 않는다.
	static_assert(sizeof(float) == sizeof(int32), "float가 4바이트가 아닌 플랫폼은 가정하지 않는다");
	FMemory::Memcpy(&OutValue, &AsInt, sizeof(float));

	return true;
}
