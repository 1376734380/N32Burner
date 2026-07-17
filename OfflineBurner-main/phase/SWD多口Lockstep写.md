# SWD 多口 Lockstep 写

> **适用工程**：`OfflineBurner-main`  
> **相关源码**：`Board/SwdsPort_Bitbang.h`、`Board/SwdsPort.c`、`Library/CMSIS-DAP/Source/SW_DP_multi.c`、`Arithmetic/SWD/SWD_host.c`、`Arithmetic/N32WB03x/N32WB03x_flash.c`、`Task/Task_Burner.c`  
> **整理目的**：说明多口同步写（lockstep write）的动机、协议约束、开关、调用链与验收要点。分层总览见 [`SWD操作逻辑分层.md`](SWD操作逻辑分层.md)。

---

## 1. 动机与纠正

有观点认为「SWD 写不需要应答，可直接对多口同时写」。**协议上不正确**：写事务同样是 Request → ACK → Data（见 `SW_DP.c` / `SWD_TransferWriteMulti`）。

正确做法是 **lockstep 广播写**：

- 同一墙钟时间内对 mask 内各口驱动相同 Request / Data 波形  
- **分别采样每口 ACK**；全部 OK 才继续数据相位  
- **读仍单口**（poll / 校验等）

这样把「相同写事务串行重复 N 次」压成约一次事务时间（外加每沿对 N 口 GPIO 操作）。

---

## 2. 开关与约束

| 宏 / 条件 | 含义 |
|-----------|------|
| `BURNER_SWD_MULTI_WRITE_ENABLE` | 默认 `1`（`SwdsPort_Bitbang.h`）。置 `0` 则 `swd_write_memory_multi` 直接失败并回退单口路径。 |
| 单线口 | 仅 `SwdsPort_MultiWriteEligibleMask` 选出的口参与；**Port0 双线首期排除**。 |
| 同内容 | 地址与数据必须相同（本工程：同一固件块 → 各目标 `N32WB03X_DATA_BUF`）。 |
| DAP 视图 | multi 写前串行对齐各口 `CSW` / `TAR`。 |

ACK 策略：

- 全员 OK → lockstep 写数据  
- 全员 WAIT → 回转后重试  
- 混合 / FAULT → 中止 multi，`fallback_cnt++`，上层走单口 `swd_write_memory`

---

## 3. 调用链

```text
Burner_TaskInterleave
  └─ Burner_TryMultiProgPrepare
        ├─ 收集 step=PROG_SPI_READ 且 FinishSize 相同的活跃口
        ├─ SPI_FLASH_Read（一次，共用某口 1024B 缓冲）
        └─ n32wb03x_write_prepare_staged_multi
              └─ swd_write_memory_multi
                    ├─ 逐口 Select + 写 CSW/TAR
                    ├─ SwdsPort_SetupMask
                    └─ SWD_TransferWriteMulti × words   // L1 lockstep
        └─ 成功：各口 substep=LAUNCH，仅 write_launch
Burner_RunStep(PROG_SPI_READ, LAUNCH)
  └─ n32wb03x_write_launch → poll（读，仍单口交错）
```

失败时不置 `LAUNCH`，各口仍走原 `Burner_N32ProgramBlock` 单口路径。

---

## 4. 计量

| 字段 | 位置 | 含义 |
|------|------|------|
| `ProgRamWriteMs` | `BurnerCtrl[].Info` | Host 写目标 RAM 累计（multi 屏障时间或单口 ProgramBlock 时间） |
| `swd_multi_stats.hit_bytes` | 全局 | multi 路径成功写入的「口×字节」累计 |
| `swd_multi_stats.fallback_cnt` | 全局 | multi 中止次数（批次开始时 `swd_multi_stats_reset`） |

---

## 5. 验收建议

1. **功能**：多口同固件烧录 + verify，结果与关闭 multi 时一致。  
2. **性能**：多口时 `ProgRamWriteMs` / 编程阶段墙钟下降；关注 `BatchTotalMs`。  
3. **稳健**：拔掉一口或制造异常 → 该口失败或回退单口，其余口仍可成功；`fallback_cnt` 可观察。  
4. **回滚**：编译定义 `BURNER_SWD_MULTI_WRITE_ENABLE=0`。

---

## 6. 非目标（本阶段不做）

- 忽略 ACK 的 fire-and-forget 写  
- 多口 lockstep 读  
- 全流程阶段屏障大重构（原规划 Step 3）  
- Port0 双线与单线混合 lockstep  
