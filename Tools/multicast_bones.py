"""
본 데이터를 압축해 UDP 멀티캐스트로 뿌리는 송신기.

── 왜 만들었나 ────────────────────────────────────────────────────────────
Stage On에서 호스트가 받은 모션 데이터를 관객 PC로 재전송하려다 실패했다.
그때 구조는 "본 하나마다 RPC"였고, 원고에 스스로 이렇게 적어두었다.

    "다시 한다면 프레임마다 본을 묶어서 한번에 보낼 것 같다"

이 스크립트가 그 문장을 실제로 해보는 것이다. 본 전체를 프레임당 한 덩어리로
묶고, 세 가지 인코딩으로 압축해, 멀티캐스트 그룹 하나에 한 번만 보낸다.
수신자가 몇 명이든 송신은 1회다.

── 무엇을 재는가 ──────────────────────────────────────────────────────────
  1. 프레임당 바이트   : 인코딩 세 가지의 크기 차이
  2. MTU 단편화        : 이더넷 MTU(1500B)를 넘으면 IP가 조각을 낸다.
                         조각 하나만 잃어도 데이터그램 전체가 버려진다.
  3. 초당 대역폭        : 프레임당 바이트 x 송신 Hz
  4. 수신 유실          : multicast_recv.py 가 프레임 번호로 센다

기존 RPC 실험(Docs/EXPERIMENT_VMC_PAYLOAD.md)과 같은 사다리를 쓴다.
다만 그쪽은 언리얼 RPC 직렬화 바이트이고, 이쪽은 우리가 정한 와이어 포맷이다.
숫자를 직접 비교하지 말 것 — 비교 대상은 "줄어드는 비율"이다.

사용:
    python multicast_bones.py --bones 200 --encoding quant
    python multicast_bones.py --bones 56  --encoding full --hz 60 --duration 10
    python multicast_bones.py --size-only          # 보내지 않고 크기만 계산
"""

from __future__ import annotations

import argparse
import math
import socket
import struct
import sys
import time


# 한국어 윈도우 콘솔은 기본이 cp949라 ⚠ 같은 기호에서 UnicodeEncodeError로 죽는다.
# 측정 도중에 출력 한 줄 때문에 세션이 날아가면 안 되므로 stdout을 UTF-8로 바꾼다.
# (환경변수 PYTHONIOENCODING에 기대지 않는다 — 다른 기계에 들고 가서 돌리기 때문)
try:
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
except (AttributeError, OSError):
    pass

MAGIC = b"MVB1"
HEADER = struct.Struct("<4sBHHId")   # magic, encoding, bones, curves, frame, send_time
ETHERNET_MTU = 1500
# IP(20) + UDP(8) 헤더를 빼면 한 조각에 들어가는 페이로드
UDP_PAYLOAD_PER_FRAGMENT = ETHERNET_MTU - 20 - 8      # 1472

ENCODINGS = {"full": 0, "indexed": 1, "quant": 2}

# 본 이름은 길이가 크기에 직접 영향을 주므로 실제 VRM 본 이름 길이대로 만든다.
_SAMPLE_BONE_NAMES = [
    "Hips", "Spine", "Chest", "UpperChest", "Neck", "Head",
    "LeftShoulder", "LeftUpperArm", "LeftLowerArm", "LeftHand",
    "RightShoulder", "RightUpperArm", "RightLowerArm", "RightHand",
    "LeftUpperLeg", "LeftLowerLeg", "LeftFoot", "LeftToes",
    "RightUpperLeg", "RightLowerLeg", "RightFoot", "RightToes",
    "LeftThumbProximal", "LeftThumbIntermediate", "LeftThumbDistal",
    "LeftIndexProximal", "LeftIndexIntermediate", "LeftIndexDistal",
    "LeftMiddleProximal", "LeftMiddleIntermediate", "LeftMiddleDistal",
    "LeftRingProximal", "LeftRingIntermediate", "LeftRingDistal",
    "LeftLittleProximal", "LeftLittleIntermediate", "LeftLittleDistal",
    "RightThumbProximal", "RightThumbIntermediate", "RightThumbDistal",
    "RightIndexProximal", "RightIndexIntermediate", "RightIndexDistal",
    "RightMiddleProximal", "RightMiddleIntermediate", "RightMiddleDistal",
    "RightRingProximal", "RightRingIntermediate", "RightRingDistal",
    "RightLittleProximal", "RightLittleIntermediate", "RightLittleDistal",
]


def bone_names(count: int) -> list[str]:
    """count 개의 본 이름. 표본을 넘으면 번호를 붙여 늘린다."""
    out = []
    while len(out) < count:
        for n in _SAMPLE_BONE_NAMES:
            out.append(n if len(out) < len(_SAMPLE_BONE_NAMES) else f"{n}_{len(out)}")
            if len(out) == count:
                break
    return out


def encode(enc: str, names: list[str], frame: int, curves: int, t: float) -> bytes:
    """한 프레임을 통째로 인코딩한다. 본마다 따로 보내지 않는다 — 그게 실험의 전부다."""
    n = len(names)
    head = HEADER.pack(MAGIC, ENCODINGS[enc], n, curves, frame, t)
    body = bytearray()

    # 값은 크기 측정이 목적이라 내용 자체는 의미 없다. 다만 압축이 실제로
    # 성립하는지 보려면 회전은 -1..1 범위의 단위 쿼터니언이어야 한다.
    ang = frame * 0.02
    qx, qy, qz = math.sin(ang) * 0.3, math.sin(ang * 1.3) * 0.3, math.sin(ang * 0.7) * 0.3
    qw = math.sqrt(max(0.0, 1.0 - (qx * qx + qy * qy + qz * qz)))

    if enc == "full":
        # 0-B. 원본이 의도했던 형태 — 본 이름 문자열 + 위치/회전/스케일 전부.
        for name in names:
            raw = name.encode("utf-8")
            body += struct.pack("<H", len(raw)) + raw
            body += struct.pack("<10f", 0.0, 0.0, 0.0, qx, qy, qz, qw, 1.0, 1.0, 1.0)
        body += struct.pack(f"<{curves}f", *([0.5] * curves))

    elif enc == "indexed":
        # 1. 이름을 뺀다. 양쪽이 같은 순서를 알고 있으면 인덱스로 충분하다.
        for _ in names:
            body += struct.pack("<10f", 0.0, 0.0, 0.0, qx, qy, qz, qw, 1.0, 1.0, 1.0)
        body += struct.pack(f"<{curves}f", *([0.5] * curves))

    else:
        # 2. 회전만 int16 4개로 양자화. 위치는 루트 하나, 스케일은 안 보낸다.
        body += struct.pack("<3f", 0.0, 0.0, 0.0)          # 루트 위치
        q = struct.Struct("<4h")
        packed = tuple(int(max(-1.0, min(1.0, v)) * 32767) for v in (qx, qy, qz, qw))
        for _ in names:
            body += q.pack(*packed)
        body += bytes([128] * curves)                       # 커브 0..1 → 0..255

    return head + bytes(body)


def fragments(size: int) -> int:
    """이 크기의 UDP 데이터그램이 이더넷에서 몇 조각으로 쪼개지는가."""
    return max(1, math.ceil(size / UDP_PAYLOAD_PER_FRAGMENT))


def report_sizes(bones_list: list[int], curves: int) -> None:
    print(f"\n프레임당 바이트 (커브 {curves}개 포함, 헤더 {HEADER.size}B 포함)")
    print(f"{'본':>5} | {'full':>9} {'조각':>4} | {'indexed':>9} {'조각':>4} | "
          f"{'quant':>8} {'조각':>4} | {'full→quant':>10}")
    print("-" * 78)
    for n in bones_list:
        names = bone_names(n)
        sizes = {e: len(encode(e, names, 0, curves, 0.0)) for e in ENCODINGS}
        ratio = sizes["full"] / sizes["quant"]
        print(f"{n:>5} | {sizes['full']:>9,} {fragments(sizes['full']):>4} | "
              f"{sizes['indexed']:>9,} {fragments(sizes['indexed']):>4} | "
              f"{sizes['quant']:>8,} {fragments(sizes['quant']):>4} | {ratio:>9.1f}배")
    print(f"\n※ 조각 = 이더넷 MTU {ETHERNET_MTU}B 기준 IP 단편 수 "
          f"(UDP 페이로드 {UDP_PAYLOAD_PER_FRAGMENT}B/조각)")
    print("※ 조각이 2 이상이면 하나만 잃어도 데이터그램 전체가 버려진다")


def main() -> None:
    p = argparse.ArgumentParser(description="본 데이터 압축 + UDP 멀티캐스트 송신기")
    p.add_argument("--group", default="239.1.1.1", help="멀티캐스트 그룹 (Stage On에서 쓴 주소)")
    p.add_argument("--port", type=int, default=5500, help="포트 (Stage On에서 쓴 포트)")
    p.add_argument("--bones", type=int, default=200, help="본 개수")
    p.add_argument("--curves", type=int, default=52, help="커브(표정) 개수")
    p.add_argument("--encoding", choices=list(ENCODINGS), default="quant")
    p.add_argument("--hz", type=float, default=60.0)
    p.add_argument("--duration", type=float, default=10.0)
    p.add_argument("--ttl", type=int, default=1, help="1이면 같은 서브넷 밖으로 안 나간다")
    p.add_argument("--iface", default=None,
                   help="이 랜카드로 내보낸다. 랜카드가 여럿이면 이 PC의 랜 IP를 준다 "
                        "(예: 192.168.45.10). 안 주면 OS가 고른다 — Hamachi 같은 VPN이 "
                        "있으면 엉뚱한 곳으로 나갈 수 있다")
    p.add_argument("--size-only", action="store_true", help="보내지 않고 크기만 계산")
    p.add_argument("--dont-fragment", action="store_true",
                   help="IP DF 비트를 세운다. MTU를 넘으면 OS가 전송을 거부한다 — "
                        "'한 패킷에 안 들어간다'를 산수가 아니라 실측으로 보이는 용도")
    args = p.parse_args()

    if args.size_only:
        report_sizes([1, 56, 100, 200], args.curves)
        return

    names = bone_names(args.bones)
    sample = encode(args.encoding, names, 0, args.curves, 0.0)
    frag = fragments(len(sample))

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, args.ttl)
    sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
    if args.iface:
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF,
                        socket.inet_aton(args.iface))
    if args.dont_fragment:
        # IP_DONTFRAGMENT = 14 (윈속). 리눅스는 IP_MTU_DISCOVER 를 쓴다.
        try:
            sock.setsockopt(socket.IPPROTO_IP, 14, 1)
        except OSError as e:
            print(f"DF 설정 실패: {e}")

    print(f"송신 {args.group}:{args.port}  인코딩 {args.encoding}  "
          f"본 {args.bones} 커브 {args.curves}")
    print(f"프레임당 {len(sample):,}B  IP 단편 {frag}개  "
          f"초당 {len(sample) * args.hz / 1024:,.1f} KB")
    if frag > 1:
        print(f"⚠ MTU 초과 — 조각 {frag}개 중 하나만 잃어도 프레임 전체가 버려진다")

    interval = 1.0 / args.hz
    total = int(args.duration * args.hz)
    sent_bytes = 0
    t0 = time.perf_counter()
    for frame in range(total):
        pkt = encode(args.encoding, names, frame, args.curves, time.perf_counter())
        try:
            sock.sendto(pkt, (args.group, args.port))
        except OSError as e:
            print(f"✗ 전송 거부 ({len(pkt):,}B, DF 세움) — {e}")
            print("  → 이 페이로드는 한 패킷에 들어가지 않는다. OS가 쪼개기를 거부했다.")
            sock.close()
            return
        sent_bytes += len(pkt)
        nxt = t0 + (frame + 1) * interval
        while True:
            rest = nxt - time.perf_counter()
            if rest <= 0:
                break
            time.sleep(rest if rest < 0.002 else rest * 0.5)
    dt = time.perf_counter() - t0
    print(f"완료: {total:,}프레임 / {sent_bytes / 1024:,.1f} KB / {dt:.2f}초 "
          f"({total / dt:.1f} Hz 실측)")
    sock.close()


if __name__ == "__main__":
    main()
