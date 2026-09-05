"""
multicast_bones.py 가 뿌린 본 데이터를 받는 수신기.

여러 개를 동시에 띄워도 송신 측 패킷 수는 그대로다 — 그게 멀티캐스트다.
Stage On에서 호스트가 관객마다 따로 쏘려다 무너졌던 것과 대비되는 지점이다.

재는 것:
  수신 프레임 수 / 유실(프레임 번호 건너뜀) / 지연 / 초당 바이트

사용:
    python multicast_recv.py                    # 기본 239.1.1.1:5500
    python multicast_recv.py --label 관객PC2    # 여러 개 띄울 때 구분용
"""

from __future__ import annotations

import argparse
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
HEADER = struct.Struct("<4sBHHId")
ENC_NAME = {0: "full", 1: "indexed", 2: "quant"}


def main() -> None:
    p = argparse.ArgumentParser(description="본 데이터 멀티캐스트 수신기")
    p.add_argument("--group", default="239.1.1.1")
    p.add_argument("--port", type=int, default=5500)
    p.add_argument("--label", default="수신기")
    p.add_argument("--iface", default="0.0.0.0",
                   help="이 랜카드로 그룹에 가입한다. 랜카드가 여럿이면 그 PC의 랜 IP를 준다 "
                        "(예: 192.168.45.23). 기본값은 OS가 고르게 둔다")
    p.add_argument("--duration", type=float, default=12.0)
    p.add_argument("--report", type=float, default=1.0, help="중간 보고 주기(초)")
    p.add_argument("--expect", type=int, default=0,
                   help="송신 측이 보낸 총 프레임 수(= hz x duration). 주면 그 기준으로도 "
                        "유실을 낸다. 뒷부분이 통째로 사라지면 도착 구간 기준 유실률이 "
                        "실제보다 작게 나오기 때문이다")
    p.add_argument("--rcvbuf", type=int, default=1 << 20,
                   help="소켓 수신 버퍼(바이트). 작게 주면 커널이 패킷을 버리는 지점을 볼 수 있다")
    p.add_argument("--work-ms", type=float, default=0.0,
                   help="프레임당 게임스레드 처리 시간 흉내(ms). 수신이 밀리는 상황을 만든다")
    p.add_argument("--stall-ms", type=float, default=0.0,
                   help="주기적으로 이만큼 멈춘다(ms). 렌더 히치·GC를 흉내낸 것")
    p.add_argument("--stall-every", type=int, default=60,
                   help="몇 프레임마다 멈출지")
    args = p.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    # 수신 버퍼를 키운다. 작으면 버스트에서 커널이 조용히 버린다.
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, args.rcvbuf)
    sock.bind(("", args.port))
    # 멀티캐스트 그룹 가입.
    # 실패해도 죽이지 않는다 — 유니캐스트 시험은 가입 없이도 되어야 하기 때문이다.
    # (랜카드가 여러 개인 노트북에서 엉뚱한 인터페이스로 가입이 안 되는 일이 흔하다)
    try:
        mreq = struct.pack("=4s4s", socket.inet_aton(args.group),
                           socket.inet_aton(args.iface))
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, mreq)
        joined = True
    except OSError as e:
        joined = False
        print(f"[{args.label}] ⚠ 멀티캐스트 가입 실패 ({e}) — 유니캐스트만 받습니다")
    sock.settimeout(0.5)

    # 이 PC의 IP를 찍어준다. 두 대로 실험할 때 어느 랜카드를 쓰는지 확인용.
    try:
        host_ips = sorted({a[4][0] for a in socket.getaddrinfo(socket.gethostname(), None,
                                                              socket.AF_INET)})
        print(f"[{args.label}] 이 PC의 IP: {', '.join(host_ips)}")
    except OSError:
        pass
    actual = sock.getsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF)
    print(f"[{args.label}] {args.group}:{args.port} 가입, {args.duration}초 수신 "
          f"(수신버퍼 {actual:,}B, 그룹가입 {'성공' if joined else '실패'})")

    received = dropped = out_of_order = bad = 0
    win_t0 = time.perf_counter()
    total_bytes = 0
    last_frame = -1
    first_frame = None
    lat_sum = 0.0
    lat_max = 0.0
    t0 = time.perf_counter()
    next_report = t0 + args.report
    win_recv = win_bytes = 0

    while time.perf_counter() - t0 < args.duration:
        try:
            data, _ = sock.recvfrom(65535)
        except socket.timeout:
            pass
        else:
            total_bytes += len(data)
            win_bytes += len(data)
            if len(data) < HEADER.size or data[:4] != MAGIC:
                bad += 1
            else:
                magic, enc, bones, curves, frame, send_t = HEADER.unpack(data[:HEADER.size])
                now = time.perf_counter()
                lat = (now - send_t) * 1000.0
                lat_sum += lat
                lat_max = max(lat_max, lat)
                received += 1
                win_recv += 1
                if first_frame is None:
                    first_frame = frame
                if last_frame >= 0:
                    gap = frame - last_frame
                    if gap > 1:
                        dropped += gap - 1
                    elif gap <= 0:
                        out_of_order += 1
                last_frame = max(last_frame, frame)
                # ── 히치 흉내 ──
                # 멈춰 있는 동안 들어온 패킷은 커널 수신 버퍼에 쌓인다.
                # 버퍼는 "프레임 개수"가 아니라 "바이트"로 제한되므로,
                # 페이로드가 작을수록 더 많은 프레임이 살아남는다. 그게 요점이다.
                if args.stall_ms > 0 and received % max(1, args.stall_every) == 0:
                    spin = time.perf_counter() + args.stall_ms / 1000.0
                    while time.perf_counter() < spin:
                        pass
                if args.work_ms > 0:
                    spin = time.perf_counter() + args.work_ms / 1000.0
                    while time.perf_counter() < spin:
                        pass

        now = time.perf_counter()
        if now >= next_report:
            span = max(1e-6, now - win_t0)
            print(f"[{args.label}] {win_recv / span:>6.1f}Hz  {win_bytes / 1024 / span:>7.1f} KB/s  "
                  f"누적 수신 {received:,}  유실 {dropped:,}")
            win_recv = win_bytes = 0
            win_t0 = now
            next_report = now + args.report

    expected = (last_frame - first_frame + 1) if first_frame is not None else 0
    loss_pct = (dropped / expected * 100.0) if expected else 0.0
    print(f"\n── [{args.label}] 결과 ──")
    print(f"   수신 {received:,} 프레임 / 도착구간 {expected:,} / 유실 {dropped:,} ({loss_pct:.2f}%)")
    if args.expect:
        # 도착 구간 기준은 "마지막으로 온 것"까지만 센다. 뒤가 통째로 끊기면
        # 기대값 자체가 줄어들어 유실률이 실제보다 작게 나온다.
        # 송신 총량을 알면 그게 진짜 유실률이다.
        true_loss = args.expect - received
        print(f"   ★ 송신 {args.expect:,} 기준 : 유실 {true_loss:,} "
              f"({true_loss / args.expect * 100.0:.2f}%)")
    print(f"   순서역전 {out_of_order} / 형식오류 {bad}")
    print(f"   누적 {total_bytes / 1024:,.1f} KB")
    if received:
        avg = lat_sum / received
        if abs(avg) > 10_000:
            # perf_counter()는 프로세스마다 원점이 다른 단조 시계다.
            # 송신기와 수신기가 다른 기계면 두 시계를 뺄 수 없다 — 의미 없는 값이 나온다.
            print("   지연 : 측정 불가 (송신·수신이 다른 기계라 시계 원점이 다르다)")
        else:
            print(f"   지연 평균 {avg:.3f} ms / 최대 {lat_max:.3f} ms "
                  f"(같은 기계일 때만 의미 있는 값)")
    sock.close()


if __name__ == "__main__":
    main()
