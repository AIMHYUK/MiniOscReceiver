# 데이터 흐름 — 숫자 하나가 큐브를 움직이기까지

파이썬이 보낸 `1.5`라는 실수가 화면 속 큐브의 위치가 되기까지, **8단계**를 거칩니다.
각 단계에서 어떤 파일의 어떤 함수가 무슨 일을 하는지, 그리고 **왜 그 처리가 필요한지**를 정리했습니다.

```mermaid
flowchart TD
    A["① Python<br/>send_osc.py<br/>float → OSC 바이트"] -->|"UDP 패킷<br/>127.0.0.1:7000"| B["② OS 커널<br/>수신 버퍼에 적재"]
    B --> C["③ 수신 스레드<br/>FUdpSocketReceiver<br/>Wait 후 즉시 RecvFrom"]
    C --> D["④ HandleDataReceived<br/>⚠️ 게임 스레드 아님"]
    D --> E["⑤ FOscParser::ParseMessage<br/>바이트 → FOscMessage"]
    E --> F["⑥ MessageQueue.Enqueue<br/>SPSC 락프리 큐"]
    F -.->|"🔀 스레드 경계"| G["⑦ Tick → DrainMessageQueue<br/>게임 스레드"]
    G --> H["⑧ 주소 분기 → SetActorLocation<br/>큐브가 움직인다"]

    style D fill:#8b2c2c,color:#fff
    style F fill:#7a5c1e,color:#fff
    style G fill:#1e5c7a,color:#fff
```

---

## ① 파이썬이 float를 OSC 바이트로 직렬화한다

**파일**: `Tools/send_osc.py` → `client.send_message("/cube/pos", [x, y, z])`

`x = 1.5`를 보내면 python-osc가 아래 32바이트를 만들어 UDP로 쏩니다.

```
  0: 2f 63 75 62   |/cub|   ┐
  4: 65 2f 70 6f   |e/po|   ├ 주소 패턴 "/cube/pos"
  8: 73 00 00 00   |s...|   ┘ (9글자 + 널 + 패딩 2 = 12바이트)
 12: 2c 66 66 66   |,fff|   ┐ 타입 태그 ",fff" = float 3개
 16: 00 00 00 00   |....|   ┘ (4글자 + 널 + 패딩 3 = 8바이트)
 20: 3f c0 00 00   |?...|   → x = 1.5
 24: c0 10 00 00   |....|   → y = -2.25
 28: 42 c8 00 00   |B...|   → z = 100.0
```

이 스크립트는 `/cube/pos`와 `/face/blend` **두 종류**를 함께 보냅니다. 주소가 다르면 수신 측에서 처리가 갈린다는 것을 보여주기 위한 구성입니다(⑧에서 갈립니다).

> **송신 타이밍**: `time.sleep(interval)`로 고정 대기하면 처리 시간이 누적돼 실제 Hz가 목표보다 낮아집니다. 시작 시각 기준으로 다음 목표 시각을 계산해 드리프트를 막았습니다.

## ② OS 커널이 패킷을 수신 버퍼에 넣는다

여기는 우리 코드가 아니라 운영체제의 영역입니다. 다만 **버퍼 크기는 우리가 정합니다.**

**파일**: `OscReceiverActor.cpp` → `StartReceiving()`

```cpp
.WithReceiveBufferSize(ReceiveBufferSize)   // 기본 1MB
```

이 버퍼가 작으면, 애플리케이션이 꺼내가기 전에 버퍼가 가득 차서 **커널이 패킷을 조용히 버립니다.** UDP는 재전송이 없으므로 그대로 유실입니다. 초당 수백 개가 몰리는 모션 데이터에서는 이 값이 중요합니다.

## ③ 수신 스레드가 소켓을 기다렸다가 읽는다

**파일**: `OscReceiverActor.cpp` → `StartReceiving()`

```cpp
const FTimespan PollingInterval = FTimespan::FromMilliseconds(1);
Receiver = new FUdpSocketReceiver(Socket, PollingInterval, TEXT("MiniOscReceiverThread"));
Receiver->Start();
```

`FUdpSocketReceiver`는 내부에 **전용 스레드**(`FRunnable`)를 만들고, `Socket->Wait(WaitForRead, 1ms)`로 소켓이 읽을 수 있게 될 때까지 기다립니다. 패킷이 오면 **즉시 깨어나** 쌓인 것을 `RecvFrom`으로 모두 읽습니다(UE 5.6 `Common/UdpSocketReceiver.h`).

**왜 별도 스레드인가?**
게임 스레드에서 소켓을 읽으면, 데이터가 올 때까지 기다리는 동안 게임 전체가 멈춥니다. 논블로킹으로 해도 프레임당 한 번(≈16ms)만 확인하게 되므로, 그 사이 도착한 패킷들이 버퍼에 쌓이다 넘칩니다.

**1ms는 무엇인가?**
고정 간격 폴링 주기가 아니라 `Wait`의 **최대 대기 시간**입니다. 데이터가 오면 1ms를 다 기다리지 않고 바로 깨어나므로 수신 지연과는 무관합니다. 데이터가 없을 때 스레드가 종료(Stop) 플래그를 확인하는 주기라서, 값을 키우면 종료 반응만 늦어집니다.

## ④ 델리게이트가 호출된다 — ⚠️ 여기가 가장 중요

**파일**: `OscReceiverActor.cpp` → `HandleDataReceived()`

```cpp
Receiver->OnDataReceived().BindUObject(this, &AOscReceiverActor::HandleDataReceived);
```

데이터가 도착하면 이 함수가 불립니다. **그런데 이 함수는 게임 스레드가 아니라 ③에서 만든 수신 스레드에서 실행됩니다.**

여기서 절대 하면 안 되는 것:
- `SetActorLocation()` 같은 액터 상태 변경
- `UPROPERTY` 접근, 컴포넌트 조작
- 대부분의 엔진 서브시스템 호출

**왜 안 되는가?**
언리얼의 `UObject`는 스레드 세이프하지 않습니다.
- 게임 스레드가 Tick을 도는 중에 다른 스레드가 Transform을 쓰면 → 값이 절반만 갱신되는 **데이터 레이스**
- GC가 객체를 정리하는 타이밍과 겹치면 → **해제된 메모리 접근으로 크래시**

그래서 이 함수는 "파싱해서 큐에 넣는 일"까지만 합니다.

```cpp
FPlatformAtomics::InterlockedIncrement(&TotalPacketsReceived);  // 원자적 증가
```

계측 카운터도 게임 스레드가 동시에 읽으므로, 일반 `++`가 아니라 원자적 연산을 씁니다. `++`는 "읽고-더하고-쓰는" 세 동작이라 중간에 끼어들면 값이 어긋납니다.

## ⑤ 바이트를 OSC 메시지로 파싱한다

**파일**: `OscParser.cpp` → `FOscParser::ParseMessage()`

플러그인이 감춰두던 부분이자, 이 프로젝트의 존재 이유입니다. 세 가지 규칙을 지켜야 합니다.

### 규칙 1 — 4바이트 정렬

```cpp
InOutOffset += Align4(Length + 1);   // +1은 널 문자
// Align4(n) = (n + 3) & ~3
```

`/cube/pos`는 9글자지만 **12바이트를 소비**합니다. 널 종료 문자(1) 포함 10바이트를, 4의 배수인 12로 올림하기 때문입니다.

`(n + 3) & ~3`은 4의 배수 올림 관용구입니다. 하위 2비트를 버리면 4의 배수가 되므로, 먼저 3을 더해 올림 효과를 냅니다.

| 문자열 | 글자 수 | +널 | 실제 소비 |
|---|---:|---:|---:|
| `/cube/pos` | 9 | 10 | **12** |
| `,fff` | 4 | 5 | **8** |
| `/ab` | 3 | 4 | **4** |

### 규칙 2 — 빅엔디안

```cpp
const uint32 Raw =
    (static_cast<uint32>(P[0]) << 24) |   // 가장 앞 바이트가 최상위(MSB)
    (static_cast<uint32>(P[1]) << 16) |
    (static_cast<uint32>(P[2]) <<  8) |
    (static_cast<uint32>(P[3]));
```

OSC는 네트워크 바이트 오더(빅엔디안)를 씁니다. x86/x64는 리틀엔디안이라, 바이트를 그대로 메모리에 복사하면 값이 뒤집힙니다.

### 규칙 3 — float는 변환이 아니라 **재해석**

가장 헷갈리는 부분입니다.

```cpp
FMemory::Memcpy(&OutValue, &AsInt, sizeof(float));
```

`3f c0 00 00`을 조립하면 `0x3FC00000`이라는 정수가 나옵니다. 여기서 `(float)AsInt`로 캐스팅하면 **"정수 1,069,547,520을 실수로 변환"** 해서 약 10억이 나옵니다. 우리가 원하는 건 값 변환이 아니라 **같은 32비트를 IEEE754 float로 다시 읽는 것**이고, 그 결과가 `1.5`입니다.

`reinterpret_cast`도 가능하지만 strict aliasing 규칙 위반 소지가 있어, 비트를 그대로 복사하는 `Memcpy`를 썼습니다.

### 방어 처리

```cpp
if (InOutOffset + 4 > Size) return false;   // 매 읽기마다 경계 검사
```

이 검사가 없으면 잘린 패킷 하나로 **버퍼 오버리드**가 발생합니다. 네트워크로 들어오는 데이터는 신뢰할 수 없다는 전제로 매번 확인합니다.

알 수 없는 타입 태그를 만나도 즉시 실패시킵니다. 크기를 모르면 이후 오프셋 전체를 신뢰할 수 없어, 계속 읽으면 쓰레기 값이 나오기 때문입니다.

## ⑥ 큐에 넣는다 — 스레드 경계

**파일**: `OscReceiverActor.cpp` → `HandleDataReceived()` 끝부분

```cpp
MessageQueue.Enqueue(MoveTemp(Message));
```

**파일**: `OscReceiverActor.h` → 선언부

```cpp
TQueue<FOscMessage, EQueueMode::Spsc> MessageQueue;
```

`Spsc` = Single Producer, Single Consumer. 생산자가 수신 스레드 하나, 소비자가 게임 스레드 하나로 **확정되어 있어** 락 없이(lock-free) 동작합니다.

**왜 락을 피하는가?**
수신 스레드가 락을 기다리며 멈추면 그동안 소켓을 읽지 못하고, ②의 커널 버퍼가 차서 **패킷이 유실**됩니다. 수신 경로에서 대기를 없애는 것이 유실 방지에 직결됩니다.

`MoveTemp`으로 이동시켜 `TArray` 복사도 피합니다.

## ⑦ 게임 스레드가 큐를 비운다

**파일**: `OscReceiverActor.cpp` → `Tick()` → `DrainMessageQueue()`

```cpp
while (MessageQueue.Dequeue(Message))
{
    ++AppliedSinceLastReport;
    // ... 적용
}
```

여기서부터는 **게임 스레드**이므로 액터를 마음껏 건드려도 안전합니다.

**왜 `while`로 전부 비우는가?**
한 프레임에 하나씩만 꺼내면, 송신이 프레임레이트보다 빠를 때 큐가 계속 밀립니다. 60fps에서 120Hz로 받으면 매 프레임 1개씩 쌓여 **지연이 무한정 누적**됩니다. 실시간 스트림에서는 전부 비우고 최신 값을 반영하는 편이 정확합니다.

> `--hz 200`으로 보내면 이걸 눈으로 확인할 수 있습니다. 수신 Hz는 200, 적용 Hz도 200으로 따라붙고 큐브가 지연 없이 움직입니다.

## ⑧ 주소로 분기해 큐브를 움직인다

**파일**: `OscReceiverActor.cpp` → `DrainMessageQueue()`

```cpp
if (Message.Address == PositionAddress)          // "/cube/pos"
{
    if (Message.Floats.Num() >= 3)
    {
        const FVector NewLocation(
            Message.Floats[0] * PositionScale,   // 1.5 × 100 = 150
            Message.Floats[1] * PositionScale,
            Message.Floats[2] * PositionScale);
        SetActorLocation(NewLocation);           // 큐브가 움직인다
    }
}
else if (Message.Address == FacialAddress)       // "/face/blend"
{
    UE_LOG(LogTemp, VeryVerbose, TEXT("[OSC][face] %s"), *Message.ToDebugString());
}
```

**`PositionScale`이 필요한 이유**: 언리얼의 기본 단위는 센티미터입니다. 파이썬에서 반지름 3.0으로 보낸 값을 그대로 쓰면 3cm짜리 궤도라 거의 움직이지 않아 보입니다. 100을 곱해 3m 궤도로 만듭니다.

**`Floats.Num() >= 3` 검사**: 인자가 부족한 패킷이 오면 배열 범위를 벗어납니다. 파싱에 성공했더라도 **내가 기대한 형태인지는 따로 확인**해야 합니다.

**주소 분기가 핵심입니다.** 같은 포트, 같은 소켓으로 들어온 데이터를 주소 패턴만으로 완전히 다른 처리로 보냅니다. 위치는 Transform에 적용하고, 페이셜은 로그로만 흘립니다. 실제 모션캡처에서 본 데이터와 표정 데이터를 분리하는 것과 같은 구조입니다.

---

## 계측이 알려주는 것

**파일**: `OscReceiverActor.cpp` → `ReportStats()`

```
[OSC][stats] 수신 60.0 Hz / 적용 60.0 Hz / 누적 1800 패킷 / 파싱실패 0
```

| 지표 | 측정 위치 | 이 값이 말해주는 것 |
|---|---|---|
| **수신 Hz** | ④ 수신 스레드 | 네트워크로 실제 도착한 양 |
| **적용 Hz** | ⑦ 게임 스레드 | 실제로 큐브에 반영된 양 |
| **파싱 실패** | ⑤ 파서 | 패킷이 깨졌거나 미지원 타입 |

**두 Hz가 갈라지면** 게임 스레드가 밀리고 있다는 뜻입니다. 수신은 되는데 적용이 안 되면 큐가 쌓이고 지연이 늘어납니다.
**수신 Hz가 송신 Hz보다 낮으면** ②에서 커널이 버렸거나 네트워크에서 유실된 것입니다.

---

## 정리 — 종료 시 순서

**파일**: `OscReceiverActor.cpp` → `StopReceiving()`

```cpp
Receiver->Stop();   // ① 스레드 먼저 멈춤
delete Receiver;
Socket->Close();    // ② 그 다음 소켓
ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(Socket);
```

**순서가 중요합니다.** 소켓을 먼저 지우면 아직 돌고 있는 수신 스레드가 해제된 소켓을 건드려 크래시합니다.

**소켓은 `delete`가 아니라 `DestroySocket`으로 반납합니다.** `new`로 만든 것이 아니라 소켓 서브시스템이 발급한 자원이기 때문입니다.

PIE를 멈춰도 스레드와 소켓은 자동 정리되지 않습니다. `EndPlay`에서 치우지 않으면 에디터에 스레드가 남아, 다음 실행 때 **포트 바인딩이 실패**합니다.

---

## 면접 대비 요약

> "Stage On에서는 일정상 VRM4U 플러그인으로 OSC를 받았습니다. 구조 선택과 연결은 제가 했지만 소켓과 파싱은 플러그인이 처리했고, 그 안이 궁금해서 직접 만들어봤습니다."

그리고 이렇게 이어가면 됩니다.

1. **UDP 소켓을 논블로킹·재사용 옵션으로 열고**, 수신 버퍼를 크게 잡아 커널 단계 유실을 줄였다
2. **전용 스레드가 `Wait`로 기다리다 패킷이 오면 즉시 읽는다.** 게임 스레드에서 읽으면 프레임당 한 번밖에 못 봐서 버퍼가 넘친다
3. **바이트를 직접 파싱**한다. 4바이트 정렬, 빅엔디안, float 비트 재해석 — 이 셋이 핵심이고 경계 검사를 매번 넣었다
4. **수신 스레드에서 액터를 건드리면 안 된다.** UObject가 스레드 세이프하지 않아 데이터 레이스와 GC 크래시가 난다. SPSC 락프리 큐로 게임 스레드에 넘긴다
5. **게임 스레드에서 큐를 전부 비운다.** 하나씩 꺼내면 지연이 누적된다
6. **주소 패턴으로 분기**해 위치와 페이셜을 나눈다
