"""
MiniOscReceiver 데모용 OSC 송신 스크립트.

언리얼 쪽 AOscReceiverActor 가 듣고 있는 포트로
  /cube/pos   ,fff  (x, y, z)      → 큐브 위치
  /face/blend ,ff   (blend0, blend1) → 페이셜(로그로만 확인)
두 종류를 함께 흘려보낸다.
주소 패턴에 따라 수신 측에서 처리가 갈리는 것을 보여주기 위한 구성이다.

사용:
    pip install python-osc
    python send_osc.py                 # 기본 60Hz 로 30초 송신
    python send_osc.py --hz 120        # 송신 빈도 변경
    python send_osc.py --hz 60 --duration 10
"""

import argparse
import math
import time

from pythonosc.udp_client import SimpleUDPClient


def main() -> None:
    parser = argparse.ArgumentParser(description="MiniOscReceiver 데모 송신기")
    parser.add_argument("--ip", default="127.0.0.1", help="수신 측 IP")
    parser.add_argument("--port", type=int, default=7000, help="수신 측 포트")
    parser.add_argument("--hz", type=float, default=60.0, help="초당 송신 횟수")
    parser.add_argument("--duration", type=float, default=30.0, help="송신 시간(초)")
    parser.add_argument("--radius", type=float, default=3.0, help="원 궤도 반지름(언리얼에서 PositionScale 배율이 곱해진다)")
    parser.add_argument(
        "--bones",
        type=int,
        default=1,
        help="한 프레임에 보낼 본 개수. RPC 실험의 BoneCount와 맞추면 동등 비교가 된다. "
             "초당 패킷 수 = bones × hz",
    )
    args = parser.parse_args()

    client = SimpleUDPClient(args.ip, args.port)

    interval = 1.0 / args.hz
    total_frames = int(args.duration * args.hz)

    packets_per_second = args.hz * (args.bones + 1)
    print(
        f"송신 시작: {args.ip}:{args.port}  {args.hz}Hz × 본 {args.bones}개  "
        f"= 초당 {packets_per_second:.0f} 패킷  ({args.duration}초)"
    )

    start = time.perf_counter()
    sent = 0

    for frame in range(total_frames):
        t = frame / args.hz

        # 큐브를 XY 평면에서 원을 그리며 돌리고, Z는 사인파로 위아래 흔든다.
        # 수신이 끊기면 움직임이 눈에 띄게 튀므로 육안 확인이 쉽다.
        x = math.cos(t * 2.0) * args.radius
        y = math.sin(t * 2.0) * args.radius
        z = 1.5 + math.sin(t * 5.0) * 0.5

        # ── 본 개수만큼 전송 ──
        # 실제 모션캡처는 본 단위로 데이터가 온다. RPC 실험의 BoneCount와 같은 조건을 만든다.
        #
        # 일련번호는 연속된 정수가 되도록 frame*bones + bone 으로 만든다.
        # 수신 측이 번호가 건너뛴 것을 보고 유실을, 되돌아온 것을 보고 순서 역전을 판정한다.
        # UDP는 재전송도 순서 보장도 없으므로 둘 다 실제로 발생할 수 있다.
        for bone in range(args.bones):
            seq = frame * args.bones + bone

            # 0번 본만 큐브를 움직인다. 나머지는 부하를 만들기 위한 것이다.
            address = "/cube/pos" if bone == 0 else f"/bone/{bone}/pos"

            client.send_message(
                address,
                [float(x), float(y), float(z + bone * 0.02), int(seq)],
            )

        # 페이셜 데이터는 위치와 다른 주소로 보낸다.
        blend_a = (math.sin(t * 3.0) + 1.0) * 0.5
        blend_b = (math.cos(t * 4.0) + 1.0) * 0.5
        client.send_message("/face/blend", [float(blend_a), float(blend_b)])

        sent += args.bones + 1

        # 다음 송신 시각까지 대기.
        # time.sleep(interval) 로 고정 대기하면 처리 시간이 누적돼 실제 Hz가 낮아진다.
        # 시작 시각 기준으로 목표 시각을 계산해 드리프트를 막는다.
        target = start + (frame + 1) * interval
        remaining = target - time.perf_counter()
        if remaining > 0:
            time.sleep(remaining)

    elapsed = time.perf_counter() - start
    print(f"송신 완료: {sent} 패킷 / {elapsed:.2f}초 (실측 {sent / elapsed:.1f} pkt/s)")


if __name__ == "__main__":
    main()
