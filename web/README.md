# 局域网食物看板

`index.html` 是单文件中文只读看板，无外部字体、脚本、样式或 CDN 依赖，适合压缩后嵌入 ESP32 固件，由设备的 HTTP 服务提供。

## 运行方式

- 设备将 `/` 返回为 `index.html`，将 `/api/state` 返回为 JSON。
- 手机与设备连接同一个 Wi-Fi 后，在浏览器打开设备 IP 地址。
- 页面启动即读取 `/api/state`，每次请求完成后等待 2 秒再读取；请求 5 秒超时，不会重叠。
- 切换到后台、关闭或离开页面时暂停请求；回到页面后恢复。
- 断线或响应无效时保留上次有效清单，并标出连接中断和上次更新时间。首次连接失败显示等待设备数据，不填充虚构记录。
- `storage_ready: false` 单独显示显著的账本异常；保留历史记录，仅供核对。首次账本异常不显示健康空清单，库存统计显示“—”。设备响应正常时仍显示设备在线，避免把存储异常误报为断网。
- 仅在地址明确包含 `?demo=1` 时使用演示清单；顶部持续显示演示标记，完全不访问设备 API。

## 数据约定

同源只读 `GET /api/state`，返回 `Content-Type: application/json`。建议设备设置 `Cache-Control: no-store`。所有状态和剩余天数由固件计算，网页不以手机日期替代设备日期。

```json
{
  "device": {
    "name": "厨房小智",
    "firmware": "1.0.0",
    "ip": "192.168.1.86",
    "uptime_s": 3600,
    "clock_valid": true,
    "local_date": "2026-11-21",
    "battery": {
      "available": true,
      "voltage_v": 3.89,
      "level": "medium",
      "method": "voltage_estimate"
    }
  },
  "inventory": {
    "revision": 1,
    "storage_ready": true,
    "storage_error": "",
    "items": [{
      "id": 1,
      "name": "鲜牛奶",
      "quantity": 1,
      "produced_on": "2026-11-18",
      "expires_on": "2026-11-25",
      "stored_on": "2026-11-20",
      "opened_on": "2026-11-21",
      "opened_expires_on": "2026-11-23",
      "effective_expires_on": "2026-11-23",
      "days_remaining": 2,
      "status": "due_soon",
      "opened_deadline_unknown": false
    }]
  }
}
```

`id` 是正整数且不得重复；`quantity` 为 1–999 整数；`revision` 为非负整数；清单最多 100 批。`storage_ready` 表示本地账本是否可读，`storage_error` 是故障说明；未提供 `storage_ready` 时兼容为可读。日期采用 `YYYY-MM-DD`，未登记用空字符串；`days_remaining` 为整数或 `null`。电量档位为 `high`、`medium`、`low` 或 `unknown`。电压仅用于粗略档位，页面不显示精确百分比。

| `status` | 页面标签 |
| --- | --- |
| `unknown_time` | 待校时 |
| `expired` | 已超过登记期限 |
| `due_today` | 今天到期 |
| `due_soon` | 即将到期 |
| `in_date` | 未到登记期限 |

`clock_valid: false` 时，页面强制隐藏到期统计和剩余天数，只保留记录日期。`effective_expires_on` 是固件计算的提醒依据，可能早于包装到期日期；已开封且缺少开封后期限时单独提示补充。页面始终说明登记期限不能判断食物是否变质。

## 检查

从项目根目录运行：

```sh
node web/check_dashboard.mjs
```

检查使用 Node 内置模块和轻量 DOM 适配器，覆盖网络、生命周期、筛选排序、离线保留和文本渲染。手机尺寸、键盘导航和真实 ESP32 服务还需要浏览器与硬件联调检查。
