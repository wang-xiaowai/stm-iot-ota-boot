# -*- coding: utf-8 -*-
"""
串口升级发送端
把 app.bin 按自定义协议发给 STM32 bootloader，实现 OTA 升级。

协议（PC -> boot，一帧）:
    [0xAA][0x55][CMD][LEN_L][LEN_H][DATA*LEN][CHK]
    CMD : 0x01=START(总长+版本)  0x02=DATA(数据块)  0x03=END(结束)
    LEN : 2字节小端，DATA 长度
    CHK : CMD 到最后一个 DATA 字节的逐字节异或

boot -> PC: 0x06=ACK  0x15=NACK
"""
import serial
import sys
import time
import binascii

# ==================== 改这里 ====================
PORT     = "COM5"                                   # 串口号，设备管理器看 CH340
BAUD     = 115200
BIN_PATH = r"D:\jieli_project\app\Objects\app.bin"  # app 固件(.bin)路径
CHUNK    = 256                                      # 块大小，和 boot 端一致
VERSION  = 2                                        # 固件版本号，每次发新固件 +1（boot 拒绝 <= 当前版本的升级）
# ================================================

MAGIC1, MAGIC2 = 0xAA, 0x55
CMD_START      = 0x01
CMD_DATA       = 0x02
CMD_END        = 0x03
ACK, NACK      = 0x06, 0x15
MAX_RETRY      = 3        # 每帧最多重试次数（不含首次发送）
APP_MAX        = 0xC000   # 48KB，和 boot 端 APP_ADDR_END-APP_ADDR 一致
FW_MAGIC      = 0x4A4C4657   # 固件头魔法数，和 boot 端一致
FW_HEADER_LEN = 256          # 固件头长度；必须 256 字节，保证向量表 256 对齐（F103 VTOR 要求）


def checksum(cmd, data):
    """CHK = cmd ^ len_low ^ len_high ^ 所有 data 字节"""
    chk = cmd
    chk ^= len(data) & 0xFF
    chk ^= (len(data) >> 8) & 0xFF
    for b in data:
        chk ^= b
    return chk & 0xFF


def send_frame(ser, cmd, data):
    frame = bytearray([MAGIC1, MAGIC2, cmd,
                       len(data) & 0xFF, (len(data) >> 8) & 0xFF])
    frame += bytearray(data)
    frame.append(checksum(cmd, data))
    ser.write(frame)


def wait_ack(ser):
    r = ser.read(1)
    if not r:
        return None      # 超时
    return r[0]


def send_with_retry(ser, cmd, data, desc):
    """发一帧等 ACK；超时或 NACK 就重发同一帧，最多 MAX_RETRY 次。返回是否收到 ACK。"""
    for attempt in range(MAX_RETRY + 1):
        ser.reset_input_buffer()          # 清掉可能残留的旧 ACK，避免串扰
        send_frame(ser, cmd, data)
        a = wait_ack(ser)
        if a == ACK:
            return True
        reason = "NACK" if a == NACK else "超时"
        print(f"  {desc} {reason}，重试 {attempt + 1}/{MAX_RETRY} ...")
    return False


def main():
    # 1) 读固件
    try:
        with open(BIN_PATH, "rb") as f:
            fw = f.read()
    except FileNotFoundError:
        print(f"找不到固件: {BIN_PATH}")
        print("请先编译 app 工程，并用 fromelf 生成 .bin（见说明）")
        sys.exit(1)

    # 固件头（magic + version + 补零）拼在 app.bin 最前面，一起下发、一起存进 flash
    # 头必须凑满 256 字节：app 向量表要从 256 对齐的地址开始，否则 VTOR 错位、中断全乱
    header = FW_MAGIC.to_bytes(4, "little") + VERSION.to_bytes(4, "little")
    header += bytes(FW_HEADER_LEN - len(header))   # 补零到 256 字节
    fw = header + fw

    total = len(fw)   # 含固件头
    print(f"固件: {BIN_PATH}")
    print(f"固件头: magic=0x{FW_MAGIC:08X}  version={VERSION}")
    print(f"大小: {total} 字节 (含 {FW_HEADER_LEN} 字节头)")

    crc = binascii.crc32(fw) & 0xFFFFFFFF   # 整包 CRC32，覆盖 头+固件（与 boot 端 poly 0xEDB88320 对齐）
    print(f"CRC32: 0x{crc:08X}")

    if total == 0 or total > APP_MAX:
        print("固件大小非法(0 或 >48KB)")
        sys.exit(1)

    # 2) 开串口
    try:
        ser = serial.Serial(PORT, BAUD, timeout=2)
    except Exception as e:
        print(f"打开串口失败: {e}")
        sys.exit(1)
    ser.reset_input_buffer()
    time.sleep(0.05)
    print(f"串口 {PORT} @ {BAUD} 已打开\n")

    # 3) START 帧：总长(4字节小端) + 版本号(4字节小端)，boot 据此比较版本
    print("① 发送 START ...")
    start_data = total.to_bytes(4, "little") + VERSION.to_bytes(4, "little")
    if not send_with_retry(ser, CMD_START, start_data, "START"):
        print("  START 失败，升级中止")
        sys.exit(1)
    print("  START OK\n")

    # 4) 分块发送 DATA（每块 payload 首字节 = 块序号 seq，供 boot 去重）
    sent, n = 0, 0
    while sent < total:
        chunk = fw[sent:sent+CHUNK]
        data = bytes([n]) + chunk           # [seq][固件数据...]，seq 从 0 递增（和 boot expected_seq 对齐）
        if not send_with_retry(ser, CMD_DATA, data, f"第{n+1}块"):
            print(f"  第{n+1}块失败，升级中止")
            sys.exit(1)
        sent += len(chunk)
        n += 1
        print(f"  第{n}块: {len(chunk)} 字节 -> ACK  ({sent}/{total})")

    print("")

    # 5) END 帧（携带整包 CRC32，4 字节小端）
    print("② 发送 END (CRC32) ...")
    for attempt in range(MAX_RETRY + 1):
        send_frame(ser, CMD_END, crc.to_bytes(4, "little"))
        a = wait_ack(ser)
        if a == ACK:
            print("  END OK，boot 已跳到 app")
            break
        if a == NACK:
            print("  END 失败 (CRC 校验不过，固件损坏)，请重新升级")
            break
        if attempt < MAX_RETRY:
            print(f"  END 超时，重试 {attempt + 1}/{MAX_RETRY} ...")
        else:
            print("  END 后未收到 ACK（可能 boot 已跳到 app）")

    ser.close()
    print("\n升级流程结束")


if __name__ == "__main__":
    main()
