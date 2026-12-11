# MiniOscReceiver — 플러그인 없이 만든 OSC 수신기

언리얼 OSC 플러그인을 쓰지 않고, **UDP 소켓 생성부터 OSC 바이트 파싱, 게임 스레드 마샬링까지** 직접 구현한 학습용 프로젝트입니다.

**Unreal Engine 5.6 / C++**

---

## 왜 만들었나

가상 콘서트 플랫폼 **Stage On**에서 실시간 모션 동기화 병목을 해결하며 RPC 방식을 UDP 기반 OSC 수신 구조로 전환했습니다. 다만 그때 실제 수신은 **VRM4U 플러그인**을 통해 처리했고, 그 아래는 언리얼 OSC 플러그인이 담당했습니다.

```
VRM4U (VMC Protocol)  →  UOSCServer  →  UDP 소켓 / 수신 스레드 / 바이트 파싱
                                          └─ 이 계층이 전부 감춰져 있었다
```

구조를 선택하고 연결한 것은 제 작업이지만, **소켓과 스레드, 바이트 파싱은 제가 다룬 적이 없었습니다.** 플러그인이 무엇을 대신해주고 있었는지 알고 싶어서, 같은 일을 하는 최소 수신기를 직접 만들었습니다.

> 면접에서 "OSC를 어떻게 구현했나요"라는 질문에 정확히 답하기 위한 프로젝트이기도 합니다. Stage On에서는 플러그인을 썼고, 그 내부가 궁금해서 따로 만들어봤다 — 이것이 사실 그대로입니다.

> 📄 **[Docs/DATAFLOW.md](Docs/DATAFLOW.md)** — 파이썬이 보낸 숫자 하나가 큐브 위치가 되기까지 8단계를 추적한 문서입니다. 각 단계에서 어떤 함수가 무엇을 하고 왜 그 처리가 필요한지 정리했습니다. 코드의 `▶ 흐름 ④` 주석이 이 문서의 단계와 대응합니다.
>
> 🧪 **[Docs/EXPERIMENT_RPC_vs_OSC.md](Docs/EXPERIMENT_RPC_vs_OSC.md)** — 같은 데이터를 언리얼 RPC로 보냈을 때와 비교하는 실험입니다. "RPC가 느리다"가 아니라 **"RPC 경로는 `NetServerMaxTickRate`에 묶이고 OSC는 묶이지 않는다"** 를 수치로 확인하는 것이 목적입니다.

> 📐 **[Docs/EXPERIMENT_VMC_PAYLOAD.md](Docs/EXPERIMENT_VMC_PAYLOAD.md)** — 위 실험의 **조건이 실제 프로젝트와 달랐다는 걸 알고 다시 잰 기록**입니다. VirtualIdol의 실패 커밋(`3f3d48ba`)에서 RPC 구조를 그대로 떼어와, "본 단위 24,000회/초"가 아니라 **"프레임당 1회 · 본 전체를 한 덩어리로"** 조건에서 다시 측정했습니다. 원본이 안 움직인 이유가 유실이 아니라 **페이로드에 `UPROPERTY`가 없어 애초에 직렬화되지 않은 것**이었다는 게 여기서 나옵니다.

> 📡 **[Docs/EXPERIMENT_MULTICAST_BONES.md](Docs/EXPERIMENT_MULTICAST_BONES.md)** — RPC를 아예 빼고, 본 전체를 프레임 단위로 묶어 **UDP 멀티캐스트**로 뿌린 기록입니다. 200본 기준 12,057B → 1,685B(7.2배)까지 줄였고, 유선→Wi-Fi 실측에서 압축 전 약 70% 유실 / 양자화 후 0%가 나왔습니다. 원인이 IP 단편이 아니라 **AP의 멀티캐스트 대역폭 상한(~350KB/s)**이라는 것, 그리고 **가정용 공유기가 `239.x`를 무선으로 넘기지 않는다(IGMP 스누핑)**는 것까지 확인했습니다. 언리얼 수신기·송신기·중계기를 모두 만들어 파이썬 대조군과 나란히 쟀습니다.

> 🌐 **[Docs/EXPERIMENT_WAN_RPC.md](Docs/EXPERIMENT_WAN_RPC.md)** — 호스트가 방을 열고 **다른 네트워크(휴대폰 핫스팟)의 관객이 공인 IP로 접속**해 본 200개를 60Hz로 받는 것까지 세운 기록입니다. 처음 25% 나던 유실의 원인이 회선이 아니라 **언리얼 커넥션 대역폭 상한(기본 100KB/s)**이었음을 상한을 바꿔가며 특정했고, 올리자 유실이 0이 됐습니다. 원인을 재지 않고 "CPU 경쟁"이라 단정했다가 틀렸음을 확인하고 정정한 과정도 남겼습니다.

## 무엇을 직접 구현했나

| 계층 | 플러그인이 하던 일 | 이 프로젝트의 구현 |
|---|---|---|
| 소켓 | 내부에서 생성·바인딩 | `FUdpSocketBuilder`로 직접 생성, 논블로킹·재사용·버퍼 크기 설정 |
| 스레드 | 내부 수신 스레드 | `FUdpSocketReceiver`(Wait 최대 1ms, 도착 즉시 읽음), 수명 직접 관리 |
| 파싱 | `FOSCMessage`로 완성해서 전달 | 바이트 배열에서 주소·타입태그·인자를 직접 해석 |
| 스레드 안전 | 내부 처리 | SPSC 큐로 게임 스레드에 마샬링 |

## 핵심 구현

### 1. OSC 바이트 파싱 — `OscParser.cpp`

OSC 1.0 메시지는 이렇게 생겼습니다. 실제 패킷을 덤프한 결과입니다.

```
  0: 2f 63 75 62   |/cub|   ┐
  4: 65 2f 70 6f   |e/po|   ├ 주소 패턴 "/cube/pos" (9자 + 널 + 패딩 = 12바이트)
  8: 73 00 00 00   |s...|   ┘
 12: 2c 66 66 66   |,fff|   ┐ 타입 태그 ",fff" (4자 + 널 + 패딩 = 8바이트)
 16: 00 00 00 00   |....|   ┘
 20: 3f c0 00 00   |?...|   → float  1.50
 24: c0 10 00 00   |....|   → float -2.25
 28: 42 c8 00 00   |B...|   → float 100.00
```

읽으면서 지켜야 할 규칙이 세 가지입니다.

**① 모든 요소는 4바이트 경계에 정렬된다.**
문자열은 널 종료 문자를 포함한 뒤 4의 배수가 될 때까지 0으로 채웁니다. `/cube/pos`는 9글자지만 실제로는 12바이트를 소비합니다.

```cpp
// (Value + 3) & ~3 → 4의 배수로 올림
// 하위 2비트를 버리면 4의 배수가 되므로, 먼저 3을 더해 올림 효과를 준다
InOutOffset += Align4(Length + 1);   // +1은 널 문자
```

**② 숫자는 빅엔디안(네트워크 바이트 오더)이다.**
x86은 리틀엔디안이라 그대로 읽으면 값이 뒤집힙니다.

```cpp
const uint32 Raw =
    (static_cast<uint32>(P[0]) << 24) |   // 가장 앞 바이트가 최상위
    (static_cast<uint32>(P[1]) << 16) |
    (static_cast<uint32>(P[2]) <<  8) |
    (static_cast<uint32>(P[3]));
```

**③ float는 변환이 아니라 재해석이다.**
가장 헷갈렸던 부분입니다. `(float)AsInt`로 캐스팅하면 "정수 0x3FC00000을 실수로 변환"해서 약 10억이 나옵니다. 필요한 건 **같은 32비트를 float로 다시 해석**하는 것입니다.

```cpp
// reinterpret_cast는 strict aliasing 규칙을 위반할 수 있으므로
// 비트를 그대로 복사한다
FMemory::Memcpy(&OutValue, &AsInt, sizeof(float));
```

버퍼 경계 검사도 매 읽기마다 넣었습니다. 이 검사가 없으면 조작된 짧은 패킷 하나로 버퍼 오버리드가 발생합니다.

### 2. 스레드 마샬링 — `OscReceiverActor.cpp`

`FUdpSocketReceiver`의 델리게이트는 **게임 스레드가 아닌 전용 수신 스레드에서** 호출됩니다. 여기서 액터를 직접 건드리면 안 됩니다.

```cpp
void AOscReceiverActor::HandleDataReceived(const FArrayReaderPtr& DataPtr, const FIPv4Endpoint&)
{
    // ⚠️ 게임 스레드가 아님 — SetActorLocation 같은 호출 금지
    FOscMessage Message;
    if (!FOscParser::ParseMessage(DataPtr->GetData(), DataPtr->Num(), Message))
    {
        FPlatformAtomics::InterlockedIncrement(&TotalParseFailures);
        return;
    }
    MessageQueue.Enqueue(MoveTemp(Message));   // 큐에 넣는 것까지만
}
```

**이유:** 언리얼의 `UObject`는 스레드 세이프하지 않습니다. 게임 스레드가 Tick을 도는 중에 다른 스레드가 Transform을 쓰면 값이 찢어지고(데이터 레이스), GC 타이밍과 겹치면 크래시로 이어집니다.

큐는 `EQueueMode::Spsc`(단일 생산자·단일 소비자)로 두었습니다. 생산자가 수신 스레드 하나, 소비자가 게임 스레드 하나로 확정되어 있어 **락 없이** 동작합니다. 수신 스레드가 락에서 블로킹되면 커널 수신 버퍼가 차서 패킷이 유실되기 때문에, 이 부분에서 대기를 없애는 것이 중요합니다.

게임 스레드에서는 큐를 **전부** 비웁니다.

```cpp
while (MessageQueue.Dequeue(Message)) { /* 적용 */ }
```

한 프레임에 하나씩만 꺼내면, 송신이 프레임레이트보다 빠를 때 큐가 계속 밀려 지연이 무한정 누적됩니다. 실시간 스트림에서는 전부 비우고 최신 값을 쓰는 편이 정확합니다.

### 3. 주소별 분리 처리

같은 포트로 들어오지만 주소 패턴에 따라 처리를 나눕니다. Stage On에서 모션 데이터와 페이셜 데이터를 경로별로 분리했던 것과 같은 구조입니다.

```cpp
if (Message.Address == PositionAddress)      // "/cube/pos"   → Transform 적용
else if (Message.Address == FacialAddress)   // "/face/blend" → 로그로 분리
```

### 4. 계측

수신과 적용을 나눠서 측정합니다. 둘이 갈라지면 게임 스레드가 밀리고 있다는 뜻입니다.

```
[OSC][stats] 수신 60.0 Hz / 적용 60.0 Hz / 누적 1800 패킷 / 파싱실패 0
```

## 실행 방법

**1) 에디터에서 준비**
1. `MiniOscReceiver.uproject` 실행
2. 레벨에 `OscReceiverActor` 배치
3. 디테일 패널에서 `CubeMesh`에 큐브 스태틱 메시 지정 (`/Engine/BasicShapes/Cube`)
4. 필요하면 `ListenPort`(기본 7000), `PositionScale`(기본 100) 조정

**2) 송신 스크립트 실행**
```bash
pip install python-osc
python Tools/send_osc.py --hz 60 --duration 30
```

**3) PIE 실행**
큐브가 원을 그리며 움직이고, 화면 좌상단에 수신/적용 Hz가 표시됩니다.

송신 빈도를 바꿔가며 확인해볼 수 있습니다.
```bash
python Tools/send_osc.py --hz 120     # 게임 프레임레이트보다 빠른 송신
python Tools/send_osc.py --hz 10      # 느린 송신
```

## 빌드

에디터 없이 CLI로 빌드할 수 있습니다.

```bash
"C:/Program Files/Epic Games/UE_5.6/Engine/Build/BatchFiles/Build.bat" \
  MiniOscReceiverEditor Win64 Development \
  -project="<절대경로>/MiniOscReceiver.uproject" -waitmutex
```

## 범위

- OSC **번들**(`#bundle`)은 구현하지 않았습니다. 타임태그와 중첩 메시지 처리가 필요해 범위를 넘습니다.
- 타입 태그는 `f`, `i`, `s`와 값 없는 `T/F/N/I`만 지원합니다. 알 수 없는 태그를 만나면 이후 오프셋을 신뢰할 수 없으므로 즉시 실패 처리합니다.
- VMC Protocol(`/VMC/Ext/Bone/Pos` 등) 파싱은 포함하지 않았습니다. 규약 자체는 이 파서 위에 주소 분기만 추가하면 됩니다.
