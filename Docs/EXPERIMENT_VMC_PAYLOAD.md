# 실험 — 실제 프로젝트 조건으로 다시 잰 RPC 재전송

> 상태: 진행중 · 갱신 2026-09-05 · 관련: [RPC vs OSC 실험](EXPERIMENT_RPC_vs_OSC.md), [WAN 실험](EXPERIMENT_WAN_RPC.md), [데이터 흐름](DATAFLOW.md)
> 무엇: VirtualIdol의 실패 커밋(3f3d48ba)에서 RPC 구조를 그대로 떼어와 MiniOsc에 옮겨 심고,
> "본 단위 RPC 24,000회/초"가 아니라 "프레임당 1회 · 본 전체를 한 덩어리로"라는 실제 조건에서 다시 잰 기록.

## 왜 다시 재는가

[앞 실험](EXPERIMENT_RPC_vs_OSC.md)은 **본 하나당 RPC 한 번**으로 쟀다.
본 200개 × 120Hz = 초당 24,000회 호출. 그 조건에서 Reliable은 연결이 끊겼고
Unreliable은 0.47%만 도착했다.

그런데 실제 프로젝트(VirtualIdol)는 그렇게 보내지 않았다.
**프레임당 한 번, 본 전체를 구조체 하나에 담아** 보냈다. 호출 횟수로 치면 400분의 1이다.
그런데도 안 됐다.

그러면 앞 실험의 결론 — "호출이 너무 잦아서 무너졌다" — 은 실제 프로젝트의 실패를
설명하지 못한다. 호출 횟수가 아니라 **한 번에 실리는 크기**가 원인일 수 있다.
그걸 분리해서 재려고 다시 만들었다.

---

# 1단계 — 원본 구조 확인

대상: `VirtualIdol` @ `origin/JJH_ProtoV2`, 커밋 `3f3d48ba` ("본 트랜스폼 이동 동기화(미완 2)", 2024-10-21).

## 1-1. RPC 지정자 — Multicast가 Reliable에서 **Unreliable로 바뀌어 있었다**

| 커밋 | 클래스 | Server | NetMulticast |
|---|---|---|---|
| `52f4e96a` | `AJJH_IdolGameModeBase` | Unreliable | **Reliable** |
| `3f3d48ba` (재현 대상) | `AJJH_IdolPlayerController` | Unreliable | **Unreliable** |

`Source/VirtualIdol/Public/JJH/JJH_IdolPlayerController.h:25-29`
```cpp
UFUNCTION(Server, Unreliable )
void ServerGetVMCData(const FVMCData& Data);

UFUNCTION(NetMulticast, Unreliable)
void MulticastSendVMCData(const FVMCData& Data);
```

`52f4e96a`의 `JJH_IdolGameModeBase.h:22-25`는 `NetMulticast, Reliable`이었다.
즉 두 커밋 사이에 **클래스가 GameMode → PlayerController로 옮겨졌고, 동시에
Multicast의 신뢰성 지정자도 Reliable → Unreliable로 바뀌었다.**
두 변경이 한 커밋에 섞여 있어서, 증상이 달라졌다면 어느 쪽 때문인지 커밋만 봐서는 못 가른다.

> 이 이동 자체는 방향이 맞다. GameMode는 서버에만 존재하는 액터라
> 거기 건 NetMulticast는 클라이언트로 갈 수 없다. `52f4e96a` 구조에서는
> 애초에 아무것도 전달되지 않았다.

## 1-2. 호출 흐름

`Source/VirtualIdol/Private/JJH/JJH_IdolPlayerController.cpp:6-20`
```cpp
void AJJH_IdolPlayerController::ServerGetVMCData_Implementation(const FVMCData& Data)
{
    MyData = Data;
    if (HasAuthority()) { MulticastSendVMCData(MyData); }
}

void AJJH_IdolPlayerController::MulticastSendVMCData_Implementation(const FVMCData& Data)
{
    MyData = Data;
    bIsReceived = true;
}
```
(그 아래 22-183행은 전부 주석 처리된 본 적용 코드다. 즉 이 커밋 시점에는
받은 데이터를 실제로 포즈에 적용하는 코드가 살아 있지 않았다.)

## 1-3. 발화 지점과 플래그 핑퐁

`Plugins/VRM4U/Source/VRM4UCapture/Private/AnimNode_VrmVMC.cpp:151-184`
— 함수는 `EvaluateSkeletalControl_AnyThread` (106-444행) 안이다. 즉 애님 평가 스레드다.

```cpp
if (bCanSendData == true) {                                   // 136행
    ...
    AsyncTask(ENamedThreads::GameThread, [SMC, this]() {      // 151행
        PC = Cast<AJJH_IdolPlayerController>(SMC->GetWorld()->GetFirstPlayerController());
        if (PC && PC->IsLocalController()) {
            PC->ServerGetVMCData(this->VMCData);               // 157행 ← 송신
            bCanSendData = false;                              // 158행
            bCanReceiveData = false;
        }
    });
}
if (PC == nullptr || PC->bIsReceived == false) return;         // 166행
...
AsyncTask(ENamedThreads::GameThread, [SMC, this]() {           // 171행
    if (PC && PC->bIsReceived) {
        PC->bIsReceived = false;
        this->VMCData = (PC->MyData);
        bCanSendData = true;                                   // 179행 ← 다시 열림
        bCanReceiveData = true;
    }
});
```

읽어야 할 것 세 가지.

1. **핑퐁 구조다.** `bCanSendData`는 한 번 보내면 닫히고, 멀티캐스트가 돌아와
   `bIsReceived`가 서야 다시 열린다. 즉 **동시에 떠 있는 것이 항상 1개**다.
   돌아오지 않으면 영원히 다시 보내지 않는다 — 유실 하나로 스트림이 멎는다.
2. **발화 빈도는 프레임당 1회다.** `EvaluateSkeletalControl_AnyThread`가 프레임당
   한 번 돌기 때문이다. 앞 실험의 "본당 1회"와 400배 차이 난다.
3. **`PC`가 초기화되어 있지 않다.** `AnimNode_VrmVMC.h:92`가 `class AJJH_IdolPlayerController* PC;`
   로 끝나 있고 `= nullptr`이 없다. 166행이 초기화 전의 값을 읽는다.
   USTRUCT라 zero-init 되어 사실상 널이 되는 경우가 많지만, 보장된 것이 아니다.

## 1-4. 페이로드 — 여기가 결정적이다

`Plugins/VRM4U/Source/VRM4UCapture/Public/VrmVMCObject.h:24-88`
```cpp
USTRUCT(BlueprintType)
struct FVMCData
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    FString ServerAddress;

    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    int Port;

    // 원본 데이터
    TMap<FString, FTransform> BoneData;   // ← UPROPERTY 없음
    TMap<FString, float> CurveData;       // ← UPROPERTY 없음
    ...
};
// 90-98행: WithNetSerializer 를 주려던 TStructOpsTypeTraits 특수화가 통째로 주석 처리됨
```

**본 데이터와 커브 데이터에 `UPROPERTY`가 없다.**

언리얼의 RPC 인자 직렬화는 리플렉션이 아는 프로퍼티만 훑는다. `UPROPERTY`가 없는
멤버는 리플렉션에 존재하지 않으므로 **한 바이트도 회선에 실리지 않는다.**
게다가 `WithNetSerializer`도 없다(90-98행이 주석). 커스텀 직렬화도 없다는 뜻이다.

즉 `3f3d48ba`에서 `ServerGetVMCData(Data)`가 실제로 보낸 것은
`ServerAddress`(FString)와 `Port`(int32)뿐이다. 본은 처음부터 가지 않았다.

> 39-44행과 46-76행에 `ReplicatedBoneData` / `PrepareForReplication()` /
> `ApplyReplicatedData()`가 통째로 주석 처리되어 남아 있다. 저자도 이 문제를
> 알고 배열로 푸는 작업을 하다 만 상태다. 커밋 메시지 "미완 2"와 맞는다.

## 1-5. 두 번째 경로 — `UVrmVMCObject`의 배열 멀티캐스트

같은 커밋에 RPC 경로가 하나 더 있다.

`VrmVMCObject.h:126-127`
```cpp
UFUNCTION(NetMulticast, Unreliable)
void MulticastSetVMCData(const TArray<FString>& BoneNames, const TArray<FTransform>& BoneTransforms,
                         const TArray<FString>& CurveNames, const TArray<float>& CurveValues);
```

이게 "본 전체를 배열로 묶어 보낸다"에 해당하는 코드다. 그런데 두 가지가 어긋나 있다.

**① 프레임당 1회가 아니라 OSC 메시지당 1회다.**
`VrmVMCObject.cpp:43-86`의 `OSCReceivedMessageEvent`가 마지막 줄(84행)에서
곧바로 `SetVMCData()`를 부른다. VMC는 본 하나에 OSC 메시지 하나를 보내므로,
한 프레임에 (본 수 + 커브 수 + α)번 호출된다. 그때마다 TMap 전체를 배열 넷으로
새로 복사한다(142-161행).

**② 그런데 이 RPC는 네트워크를 타지 못한다.**
`UVrmVMCObject`는 액터가 아니라 평범한 `UObject`고, `GetWorld()`가 `nullptr`을
돌려준다(`VrmVMCObject.cpp:128-135`, 본문이 전부 주석 처리되고 `return nullptr`만 남음).
넷드라이버로 라우팅될 수 없으므로 로컬 함수 호출로 끝난다.
코드에도 `//아우터가 Engine/Transient`, `//넷모드 못 얻어옴` 이라고 적혀 있다(101, 109행).

정리하면 — **크기를 감당할 만한 형태(배열)로 만든 쪽은 회선을 타지 못했고,
회선을 타는 쪽(PlayerController)은 본을 담지 못하는 구조체를 보내고 있었다.**

## 1-6. 본 수 · 커브 수

| 항목 | 값 | 근거 |
|---|---|---|
| VRM4U가 매핑을 들고 있는 휴머노이드 본 | **52** | `Plugins/VRM4U/Source/VRM4U/Private/VrmUtil.cpp` `table_ue4_vrm` 중 VRM 이름이 빈 문자열이 아닌 항목 수 (전체 행 73개) |
| VMC가 추가로 보내는 것 | root, leftEye, rightEye, jaw | root는 `/VMC/Ext/Root/Pos`로 별도 수신(`VrmVMCObject.cpp:67-69`). 눈/턱은 VRM 휴머노이드 정의에는 있으나 UE 마네킹 대응 본이 없어 매핑 테이블에서 빠짐 |
| 재현에 쓴 본 수 | **56** | 위 52 + 4. → **2026-09-05 확인됨.** `VrmUtil.cpp:202`의 `vrm_humanoid_bone_list`가 **55개**이고, root는 `/VMC/Ext/Root/Pos`로 따로 오므로 **55 + root 1 = 56**. 추측으로 고른 값이 규격과 일치했다 |
| 시연 모델의 실제 스켈레톤 | **332본** | `VirtualIdol` `SKEL_FreeIdol.uasset` 실측 — 몸/손/발 98 + `Shake_` 계열 234(치마 92·머리카락 88·소매 12·리본 18·꼬리 9 등). **이 234개는 회선을 타지 않는다** — `AnimNode_VrmVMC.cpp:166`이 `humanoidBoneTable`만 순회하고, 흔들림 본은 받는 쪽에서 물리로 처리한다 |
| 커브 수 | **52** | ARKit 퍼펙트싱크 기준. `bApplyPerfectSync`가 기본 `true`이고 `"BlendShape."` 접두어를 잘라내는 코드가 있다(`AnimNode_VrmVMC.cpp:190-196`). **추측** — 역시 실측치 없음 |

## 1-7. 여기까지에서 이미 나온 구조적 결론

**PlayerController에 건 NetMulticast는 보낸 클라이언트에게만 되돌아온다.**

- `AController` 생성자가 `bOnlyRelevantToOwner = true`로 둔다 — `Engine/Private/Controller.cpp:63`
- `AActor::IsNetRelevantFor`는 소유자가 아니면 `false`를 돌려준다 — `Engine/Private/ActorReplication.cpp:384-397`

그래서 A의 모션 데이터는 **B에게 갈 수 없다.** A → 서버 → A로 되돌아올 뿐이다.
가상 콘서트에서 "다른 사람의 아바타가 움직이는 것을 본다"가 목적이었다면
이 구조로는 크기 문제를 해결해도 목적을 달성하지 못한다.

---

# 2단계 — MiniOsc에 재현

## 파일

| 파일 | 무엇 |
|---|---|
| `Source/MiniOscReceiver/VmcPayload.h` | 원본 `FVMCData`를 그대로 옮긴 구조체 + 사다리 단계별 구조체 + 바이트 계측기 |
| `Source/MiniOscReceiver/VmcReproPlayerController.h/.cpp` | RPC 쌍 복제, 프레임당 1회 발화, 계측 |
| `Source/MiniOscReceiver/VmcReproGameMode.h/.cpp` | 위 컨트롤러를 물려주기만 하는 게임모드. 중계 액터를 서버에서 스폰한다 |
| `Source/MiniOscReceiver/VmcRelayActor.h/.cpp` | 같은 페이로드를 모두에게 릴러번트한 액터에서 쏘는 대조군 |

## 단계

| 단계 | 페이로드 | 지정자 | 대응하는 원본 |
|---|---|---|---|
| **0-A** | 원본 `FVMCData` 그대로 (본/커브에 UPROPERTY 없음) | Server Unreliable / Multicast Unreliable | `3f3d48ba` 그 자체 |
| **0-B** | 본 이름 FString + FTransform + 커브 이름 + 커브값, 전부 배열로 | 동일 | 저자가 의도했던 것 (`MulticastSetVMCData` 시그니처) |
| **0-C** | 0-B와 같은 페이로드 | Server Unreliable / **Multicast Reliable** | `52f4e96a`의 지정자 조합 |
| **1** | 이름 제거, 인덱스 순서로 | Unreliable | 사다리 1번 |
| **2** | 회전 int16 ×4 양자화, 위치는 루트만(`FVector_NetQuantize10`), 커브 uint8 | Unreliable | 사다리 2번 |
| **3** | 2단계 + `SendHz=30` | Unreliable | 사다리 3번 (클라 보간은 미구현 — 수치에는 영향 없음) |

## 원본과 다르게 한 것 (의도적)

| 바꾼 것 | 왜 |
|---|---|
| 발화 지점이 AnimNode가 아니라 `PlayerController::Tick` | 원본도 프레임당 1회다. 애님 스레드 → 게임 스레드 마샬링만 뺐다 |
| 플래그 핑퐁 기본 꺼짐 | **크기 문제만 먼저 분리해서 재기 위해서다.** 핑퐁을 켜면 "한 번에 하나만 떠 있게" 되어 유실률이 왜곡된다. `VmcPingPong 1`로 따로 켤 수 있다 |
| OSC 수신 대신 합성 데이터로 최신값 덮어쓰기 | 원본의 OSC 경로도 TMap에 덮어쓰기만 했다(`VrmVMCObject.cpp:67-75`). RPC 다리를 재는 데는 차이가 없다. **수신 즉시 발화는 하지 않는다** — 원본이 그랬던 것(84행)과 달리, 발화는 Tick이 프레임당 한 번만 한다 |
| `SenderId` / `FrameIndex` / `SendTimeSeconds` 추가 | 누락률·지연·"다른 클라에게 갔는가"를 재기 위한 계측 필드. 빈 페이로드 크기를 따로 재서 오버헤드로 분리 보고한다 |

## 바이트를 어떻게 재는가

`VmcPayload.h`의 `FVmcByteMeter::MeasureRpcParamBytes`.

언리얼은 RPC를 보낼 때 `UFunction`의 파라미터 프로퍼티를 순서대로
`NetSerializeItem` 한다. 그래서 같은 `UFunction`에서 파라미터 프로퍼티를 꺼내
같은 함수를 직접 부르면 엔진이 만드는 것과 같은 바이트열이 나온다.

여기 **포함되지 않은 것**: 번치 헤더, 채널 헤더, 함수 인덱스 비트, 패킷 헤더/트레일러
(`Engine/Classes/Engine/NetConnection.h:84-88`). 아래 숫자는 페이로드 하한이고
실제 회선 바이트는 이보다 크다.

## 실행 방법

**PIE**
1. 월드 세팅 → GameMode Override → `VmcReproGameMode`
2. Play 설정 → Net Mode: **Play As Listen Server**, Number of Players: **2**
3. 클라이언트 창 콘솔(`~`)에서 조건을 바꾼다

| 콘솔 명령 | 뜻 |
|---|---|
| `VmcStage 0` ~ `VmcStage 4` | 0-A / 0-B / 0-C / 1단계 / 2단계 |
| `VmcBones 56` | 본 개수 |
| `VmcCurves 52` | 커브 개수 |
| `VmcHz 30` | 송신 빈도 (0이면 프레임당 1회) |
| `VmcPingPong 1` | 원본의 `bCanSendData` 핑퐁 켜기 |
| `VmcReset` | 카운터 초기화 |
| `VmcRelay 1` | 멀티캐스트를 중계 액터에서 쏜다 (0이면 PlayerController) |
| `VmcReport` | 지금까지 누적된 결과를 표 한 줄로 + 송신자별 도착률 |

**헤드리스 (스크립트로 단계를 도는 쪽)**
```
UnrealEditor-Cmd.exe MiniOscReceiver.uproject /Game/Untitled?listen?game=/Script/MiniOscReceiver.VmcReproGameMode -game ...
UnrealEditor-Cmd.exe MiniOscReceiver.uproject 127.0.0.1 -game ... -vmcstage=1 -vmcbones=56 -vmcduration=20
```
`-vmcstage= -vmcbones= -vmccurves= -vmchz= -vmcpingpong= -vmcrelay= -vmcduration=` 을 커맨드라인으로 받는다.

---

# 3단계 — 측정

## 조건

- 리슨서버 1 + 클라이언트 1. `UnrealEditor-Cmd` **두 프로세스**, 로컬 루프백(127.0.0.1).
  PIE 2인과 같은 구성이지만 프로세스가 갈려 있어 실제 UDP를 탄다.
- 본 56 / 커브 52 / 프레임당 1회 발화 / 핑퐁 꺼짐 / `t.MaxFPS 60`
- 측정 구간 15초. 지연은 **왕복**(클라→서버→클라)이고, 두 프로세스가 같은 기계라
  실제 회선 RTT는 들어 있지 않다.

## 0단계 결과

| 단계 | 호출당 | 빈 페이로드 | 페이로드 몫 | 클라 송신 | **서버 도착(회선)** | 클라 도착 | 누락률 | 지연 평균/최대 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| **0-A** 원본 그대로 | 33B | 33B | **0B** | 60/s | 60/s | 60/s | **0%** | 39.3 / 50.1ms |
| **0-B** 이름+Transform | 6,868B | 41B | 6,827B | 48/s | **11/s** | 12/s | **76.6%** | 77.9 / 138.2ms |
| **0-C** 0-B + MC Reliable | 6,868B | 41B | 6,827B | 49/s | **11/s** | 11/s | **76.9%** | 33.5 / 47.0ms |

## 사다리 (4단계)

| 단계 | 호출당 | 페이로드 몫 | 0-B 대비 | 클라 송신 | 서버 도착 | 클라 도착 | 누락률 |
|---|---:|---:|---:|---:|---:|---:|---:|
| 0-B 기준 | 6,868B | 6,827B | 100% | 48/s | 11/s | 12/s | 76.6% |
| **1** 이름 → 인덱스 | 4,261B | 4,240B | 62% | 47/s | 18/s | 17/s | 62.7% |
| **2** 양자화 + 루트만 | 526B | 503B | **7.7%** | 60/s | 60/s | 60/s | **0.14%** |
| **3** 2단계 + 30Hz | 526B | 503B | 7.7% | 24/s | 24/s | 24/s | **0%** |

## 바이트 분해 — 무엇이 얼마를 먹나

본 개수와 커브 개수를 따로 0으로 두고 차이를 재서 뽑았다. 산술 추정이 아니라 실측이다.

### 본 (커브 0으로 고정)

| 단계 | 본 0개 | 본 28개 | 본 56개 | 본당 |
|---|---:|---:|---:|---:|
| 0-B (이름 + `FTransform`) | 41B | 2,599B | 5,134B | **약 91B** |
| 1 (`FTransform`만) | — | — | 4,053B | **72B** (4,032 ÷ 56, 정확) |
| 2 (`int16` ×4) | — | — | 474B | **8B** (448 + 루트 위치 3B) |

본 이름 하나가 약 19B(91 − 72)다. 매 프레임 똑같은 문자열이다.
본 0개일 때 호출당 41B / 페이로드 0B로 정확히 떨어진다.

### ARKit 커브 (본 56으로 고정)

얼굴 데이터는 별도 경로가 아니다. **본과 같은 RPC에 같이 실린다.**
원본도 그랬다 — `FVMCData`의 `TMap<FString, float> CurveData`이고,
본과 똑같이 `UPROPERTY`가 없어 `3f3d48ba`에서는 이것도 0바이트였다.

| 단계 | 커브 0개 | 커브 52개 | 커브 52개 몫 | 내역 |
|---|---:|---:|---:|---|
| 0-B | 5,134B | 6,868B | **1,734B** | 이름 1,526B + `float` 값 208B |
| 1 | 4,053B | 4,261B | **208B** | `float` 52개 (52 × 4, 정확) |
| 2 | 474B | 526B | **52B** | `uint8` 52개 |

**블렌드셰이프 이름만 매 프레임 1,526B다.** 0-B 페이로드 6,827B의 22%이고,
그 이름은 프레임마다 한 글자도 바뀌지 않는다.
게다가 받은 쪽은 `"BlendShape."` 11글자를 잘라 버린다(`AnimNode_VrmVMC.cpp:190-196`).
보내고 받아서 버리는 데 프레임당 1.5KB를 쓰고 있었던 셈이다.

값 자체는 ARKit이 0~1로 주므로 `uint8`(1/255 단위)이면 충분하다. 52B로 끝난다.

> ⚠️ 이 측정에서 재현 코드 결함을 하나 잡았다 — 지우지 않고 남긴다.
> 처음에는 본 0개로 줘도 0-B가 6,868B를 그대로 보냈다.
> `Tick`이 `BeginPlay`보다 먼저 한 번 돌면서 기본값(본 56 / 커브 52)으로
> `LatestBoneData`를 채워버리고, 그 뒤 `BeginPlay`가 커맨드라인을 적용해
> 이름표를 줄여도 **0-B는 이름표가 아니라 이 TMap을 순회**하므로 옛 데이터를
> 계속 보낸 것이다. 1·2단계는 이름표를 순회해서 드러나지 않았다.
> `RebuildNameTables()`에서 TMap도 같이 비우도록 고쳤다.
> 위쪽 3단계 표는 전부 본 56 / 커브 52 조건이라 이 결함의 영향을 받지 않았다.

## 읽어야 할 것

### ① 원본(0-A)은 유실이 0이다. 본을 안 보내기 때문이다

`호출당 33B / 페이로드 몫 0B`. 1-4에서 소스로 본 것이 수치로 확인됐다.
`UPROPERTY` 없는 `TMap` 두 개는 리플렉션에 없으므로 한 바이트도 나가지 않는다.

**"모션이 동기화되지 않았다"의 원인은 네트워크 유실이 아니라 직렬화 누락이다.**
대역폭을 늘리든 Reliable로 바꾸든 이 상태로는 아무것도 달라지지 않는다.

### ② 유실은 Multicast 다리가 아니라 **클라→서버 Server RPC 다리**에서 난다

서버측 로그를 호스트 PC와 원격 클라 PC로 나눠 찍고 나서야 보였다.
리슨서버에는 PlayerController가 둘 있다 — 호스트 자신의 것(Server RPC가 로컬 호출이라
네트워크를 안 탄다)과 원격 클라의 서버측 복제본(회선을 탄다). 처음에는 이 둘을
구분하지 않아 "서버는 60/s 다 받았다"로 잘못 읽었다.

```
0-B :  클라 송신 48/s ──[Server, Unreliable]──▶ 서버 11/s ──[Multicast]──▶ 클라 12/s
                            ↑ 여기서 77%가 사라진다        ↑ 여기는 멀쩡하다
```

서버가 받은 수와 클라가 되받은 수가 거의 같다(11 vs 12, 11 vs 11, 18 vs 17, 60 vs 60).
**Multicast 다리는 손실이 없다.**

그래서 0-C(Multicast만 Reliable)의 누락률이 0-B와 같다 — 76.6% vs 76.9%.
연결 종료도 없었다(로그에 잡힌 `Closing connection`은 종료 시점 컨트롤 채널 ChIndex:0 하나뿐).

**이것이 1단계에서 확인한 지정자 변경에 대한 답이다.**
`52f4e96a`와 `3f3d48ba`는 둘 다 첫 다리를 `Server, Unreliable`로 뒀다.
Multicast를 Reliable에서 Unreliable로 바꾼 것은 이 실패와 무관하다.

> ⚠️ 앞 실험([EXPERIMENT_RPC_vs_OSC.md](EXPERIMENT_RPC_vs_OSC.md))에서 관측한
> "Reliable RPC는 버퍼 오버플로로 연결을 끊는다"는 여기서 재현되지 않았다.
> 앞 실험은 서버→클라 Multicast를 초당 24,000회 불렀고, 여기는 프레임당 1회다.
> 호출 횟수가 400분의 1이라 Reliable 버퍼(RELIABLE_BUFFER = 512,
> `Engine/Classes/Engine/NetConnection.h:81`)에 닿지 않는다.
> **두 실험은 다른 고장을 보고 있다.**

### ③ 이름을 빼는 것만으로는 못 산다

6,868 → 4,261B. 38% 줄었는데 누락률은 76.6% → 62.7%로 여전히 무너져 있다.
줄어든 2,607B가 본 이름 56개 + 커브 이름 52개다.

남은 4,240B의 대부분은 `FTransform` 배열이다.
`(4,240 − 커브 52개 몫) ÷ 56 ≈ 본당 72B`.
**이 72B의 내부 구성(회전·위치·스케일이 각각 몇 바이트인지)은 확인하지 않았다 — 총량에서 나눈 산술값이다.**

회전을 int16 4개로 양자화하고 위치를 루트만 보내자 **526B / 누락 0.14%**.
0-B의 7.7%다. 여기서 처음으로 스트림이 성립한다.

### ④ 큰 페이로드는 프레임레이트도 떨어뜨린다

0-B·0-C·1단계에서 클라 송신이 목표 60/s가 아니라 47~49/s로 내려앉았다.
`t.MaxFPS 60`을 걸었는데도 그렇다. 2단계·3단계에서는 60/s를 지킨다.
매 프레임 6.8KB를 만들고 직렬화하고 조각내는 비용이 게임 스레드에 그대로 실린다.

### ⑤ 왜 크기가 그렇게 치명적인가 — 부분 번치

단일 번치 상한은 `MaxPacket * 8 - 헤더들` 이다
(`Engine/Classes/Engine/NetConnection.h:1301-1304`). 기본 `MaxPacket`이 1024B이므로
페이로드 기준 대략 1KB 아래다. 6,868B는 여기 안 들어가므로 **부분 번치로 쪼개진다**
(`Engine/Private/DataChannel.cpp:1372-1402`).

부분 번치는 원자적이다 — 전부 도착해야 쓸 수 있다. 조각 하나가 유실되면 그 프레임 전체가 버려진다.
조각이 7개면 프레임 하나가 살아남을 확률은 조각 도달률의 7제곱이 된다.

> 조각 수가 `net.PartialBunchReliableThreshold`(기본 8, `DataChannel.cpp:93-97`) 이상이면
> 언리얼은 **Unreliable로 부른 RPC를 Reliable로 승격시킨다**(`DataChannel.cpp:1417-1428`).
> 6,868B는 조각 7개 근처라 이 문턱 바로 아래다.
> **추측** — 본이 조금만 더 많았다면 승격이 일어나 앞 실험에서 본 Reliable 버퍼
> 오버플로 경로로 넘어갔을 것이다. 이 경계는 아직 재보지 않았다.

### ⑥ 릴러번시가 원인이 맞다 — 액터만 바꿔 대조 실험

1-7의 소스 근거는 "PlayerController는 소유자에게만 릴러번트하다"였다. 다만 관측만으로는
안 간 이유가 릴러번시인지 다른 무엇인지 못 가른다. 그래서 **딱 한 가지만 바꾼 대조군**을 만들었다.

```
경로 A  클라 PC ──Server RPC──▶ 서버 ──▶ PlayerController.Multicast   (bOnlyRelevantToOwner)
경로 B  클라 PC ──Server RPC──▶ 서버 ──▶ VmcRelayActor.Multicast       (bAlwaysRelevant)
```

페이로드(2단계 526B)·Server RPC 다리·지정자·발화 빈도가 전부 같다.
`AVmcRelayActor`가 PC와 다른 것은 `bReplicates = true` + `bAlwaysRelevant = true` 두 줄뿐이다.

리슨서버 + 클라 2대, 15초.

| 받는 쪽 | 보낸 쪽 | 경로 A (PC) | 경로 B (중계 액터) |
|---|---|---:|---:|
| 클라1 | 자기 자신 | 1,139 / **100%** | 710 / 62.4% |
| 클라1 | 호스트 | **0** | 229 / 62.9% |
| 클라1 | 클라2 | **0** | 483 / 62.3% |
| 클라2 | 자기 자신 | 899 / **100%** | 560 / 62.2% |
| 클라2 | 클라1 | **0** | 486 / 62.4% |
| 클라2 | 호스트 | **0** | 78 / 8.6% |
| | 지연 평균 | 22.9 / 22.7ms | 24.2 / 25.7ms |

**경로 A에서 다른 플레이어의 데이터는 한 건도 오지 않는다.** 상대는 초당 60개를 보내고 있다.
경로 B에서는 셋 다 온다. **원인은 릴러번시가 맞다.**

(경로 A의 `남` 열에 `SenderId = -1`이 2건씩 잡힌다. PlayerState 복제 전에 나간 첫 송신이다.
실제 플레이어 id(256/257/258)로부터 온 것은 0이다.)

> ⚠️ 여기서 한 번 틀렸다 — 지우지 않고 남긴다.
> 처음 만든 중계 액터에 `SetNetUpdateFrequency(10.f)`를 줬다. `PlayerController`의
> 기본값은 100이다. 그러면 두 경로가 릴러번시 말고 **갱신 빈도까지** 달라진다.
> 그 상태에서 잰 경로 B의 도착률은 14.6%였고, 100으로 맞추자 **62.4%**가 됐다.
> 통제 안 된 변수 하나가 도착률을 4배 넘게 흔든 것이다.
> 도달 여부(0이냐 아니냐)는 이 변수와 무관하므로 결론은 그대로다.

#### 남은 38% — 원인 미확정

경로 B는 526B에서도 약 38%를 잃는다. 경로 A는 같은 조건에서 0%다.

처음에는 "중계 액터가 송신자 셋의 트래픽을 한 채널로 모으니 부하가 3배"라고 봤다.
**틀렸다.** 클라 1대(송신자 2인)로 다시 재니 도착률이 62.0~62.1%로 3인일 때와 같았다.

| 송신자 수 | 커넥션에 제시된 양 | 도착 | 도착률 |
|---:|---:|---:|---:|
| 2 (호스트+클라1) | 120/s | 74/s | **62.0%** |
| 3 (호스트+클라1+클라2) | 180/s | 112/s | **62.4%** |

부하가 1.5배 늘어도 손실 **비율**이 그대로다. 고정 대역폭 상한이라면 도착 개수가
일정해야 하는데 74 → 112로 늘었다. 즉 포화가 아니다. **원인을 모른다.**
클라2가 호스트로부터 8.6%만 받은 것도 설명 못 한다.

> **후속 (2026-09-05) — 커넥션 대역폭 상한은 아니다.**
> [WAN 실험](EXPERIMENT_WAN_RPC.md)에서 엔진의 기본 커넥션 상한이 **100 KB/s**임을
> 확인하고(UE 5.6 `BaseEngine.ini`), 200본 quant(100.7 KB/s)가 그 상한을 넘어
> 8.8%를 잃는 것을 재현·해소했다. 그러나 **여기 38%는 그것이 아니다.**
> 같은 조건(56본 quant)은 초당 31.6 KB로 상한의 3분의 1이고, 실제로 다시 재보니
> **유실 0**(도착 2,623 / 누락 0)이었다. 이 항목은 여전히 열려 있다.
>
> 다만 그때 측정에 **계측 오염**이 섞였을 가능성은 새로 생겼다 — `-nullrhi` 프로세스에
> `t.MaxFPS`를 걸지 않으면 CPU 경쟁만으로 유실이 5배까지 부풀려진다
> ([WAN 실험 4-2](EXPERIMENT_WAN_RPC.md)). 재현할 때 그 조건부터 맞춰야 한다.

## 미확인 · 추측으로 남긴 것

| 항목 | 상태 |
|---|---|
| 0-C의 지연이 0-B보다 낮은 이유 (33.5ms vs 77.9ms) | **설명 못 함.** Reliable 번치가 다른 큐를 타는 것으로 보이나 확인 안 함 |
| 본당 72B의 내부 구성 | 총량에서 나눈 산술값. 회전/위치/스케일 분해 안 함 |
| 부분 번치 승격 문턱(조각 8개)을 넘기는 본 수 | 안 재봄 |
| 본 56 / 커브 52 | VMC 규격 기준. 원본이 돌던 시점의 실측치는 없다 |
| `남이보낸것` 카운터에 `SenderId = -1`이 2건씩 잡히는 것 | PlayerState 복제 전 첫 송신으로 **추정**. 카운터에 `id >= 0` 가드를 넣은 뒤 실제 플레이어 id로부터의 도착은 정확히 0이 됐다 |
| 경로 B(중계 액터)가 526B에서도 38%를 잃는 이유 | **모른다.** 송신자 2인/3인에서 손실 비율이 같아 대역폭 포화는 아니다 |
| 경로 B에서 클라2가 호스트 데이터를 8.6%만 받은 것 | **설명 못 함.** 다른 쌍은 모두 62%대 |
| `FTransform` 72B의 내부 구성 | 총량에서 나눈 값. 회전/위치/스케일 분해 안 함 |

## stat net

(PIE에서 찍을 것 — 헤드리스는 `-nullrhi`라 화면 통계를 못 찍는다)

# 이 실험의 한계

- 로컬 루프백이다. 실제 회선의 왕복 지연과 패킷 손실은 들어 있지 않다.
- ~~본 수 56은 추측이다.~~ → **확인됐다.** VRM 휴머노이드 55 + root 1 = 56으로 규격과 일치한다
  (`Plugins/VRM4U/Source/VRM4U/Private/VrmUtil.cpp:202`). 다만 **커브 수 52**는 여전히
  ARKit 규격 기준의 값이고 실측이 아니다. 원본이 돌던
  시점에 실제로 몇 개가 왔는지는 기록이 없다.
- 원본의 실패를 *재현*한 것이지 원본을 *실행*한 것이 아니다. VRM4U 애님 노드,
  실제 OSC 수신, 포즈 적용은 빠져 있다.
