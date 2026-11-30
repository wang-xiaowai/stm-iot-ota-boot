# 本地救援 DATA 重发修复

## 修改行为

- DATA 先检查帧长、升级长度及写指针范围，再识别上一块的重发，最后检查新数据的剩余空间。
- 只接受紧邻上一块的重发，要求序号、长度和 Flash 中的实际内容全部一致；成功时只回 ACK，不再次写入、不推进写指针和序号。
- 新增上一块成功写入长度记录；新 START 清除该记录。通过 Flash 回读比较重发内容，无需增加整块数据缓存。
- 序号回绕按 8 位规则处理；更早的旧块、超前块、内容冲突、长度冲突和越界数据均回 NACK。
- 抽出 process_rescue_data()，由原 process_frame() 的 CMD_DATA 分支调用。

## 验证结果

- Keil Target 1 / ARMCC 5.06 update 5：0 error、0 warning。
- Python 测试共 48 项通过，包含此前的 VALID 收尾回归。
- 新增 Cortex-M3 仿真回归覆盖 19 个救援场景：短尾块、满长尾块、剩余空间小于重发长度、同序号内容/长度冲突、更早旧块、超前序号、未开始升级、空块、缓冲区越界、写失败重试、序号回绕、新 START、写满后追加、多次补 ACK、补 ACK 后 END、奇数长度尾块、首块前伪装旧序号及 Flash 内容不一致。
- 使用修复前的 process_frame() 执行同一组检查，检出 7 个失败场景，其中包含短尾块和满长尾块 ACK 丢失后的重发。

仿真提取当前 main.c 的实际全局变量声明，以及 transaction_is_unfinished()、process_rescue_data() 和 process_frame()，编译为 Cortex-M3 指令后执行。测试检查 ACK/NACK、写入调用次数、写指针与序号，重发内容与模拟 Flash 实际字节比较。硬件 Flash 操作和事务存储使用桩函数，不替代真实 Flash 擦写、物理串口或断电测试。本次未烧录设备。

仿真运行条件沿用 VALID 收尾测试：可选 Python 依赖 unicorn，以及 KEIL_ARMCLANG、KEIL_ARMLINK 环境变量。

```powershell
python -m unittest discover -s tests -v
```
