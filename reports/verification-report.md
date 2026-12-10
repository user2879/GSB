# GSB 地图注释弹窗 · 总验收报告

- 生成时间：2026-12-10T16:26:14.247Z
- 总耗时：144.4 s
- 结论：**全部通过 ✅**

## 阶段

| 阶段 | 结果 | 耗时 |
| --- | --- | --- |
| gen-corpus | 通过 | 0.3s |
| sync-data | 通过 | 0.2s |
| typecheck | 通过 | 3.3s |
| unit-test | 通过 | 3.2s |
| audit-corpus | 通过 | 0.8s |
| build-public | 通过 | 4.3s |
| audit-release-selftest | 通过 | 0.3s |
| audit-release | 通过 | 0.3s |
| e2e-browser | 通过 | 131.8s |

## 验收闸门

| 闸门 | 结果 | 证据 |
| --- | --- | --- |
| 语料不少于 400 条 | ✅ | `commentCount=584` |
| 语料审计脚本结论 passed=true | ✅ | `passed=true` |
| 合法结构保留率 ≥ 95% | ✅ | `retention=100.00%` |
| 可见文字字面一致率 ≥ 99% | ✅ | `charAccuracy=100.000%` |
| 真实浏览器中批注触发脚本执行事件总数为 0 | ✅ | `totalEvents=0` |
| 真实浏览器中向非白名单主机请求数为 0 | ✅ | `illegalHosts=[]` |
| 全部图标条目落在显示/占位且与白名单决策一致 | ✅ | `iconTotal=390 mismatches=0` |
| 保留率分档确定（≥97%→50ms；95–96%→60ms） | ✅ | `retention=100.00% -> limit=50ms` |
| 200 条窗口内核批量 P95 达标 | ✅ | `detachedBatchP95=0.2ms` |
| 页面批量指标 UI 的 P95 达标 | ✅ | `uiP95=0.3ms` |
| 200 条逐条提交到弹窗可读的实测 P95 达标 | ✅ | `livePopupP95=0.4ms` |
| 性能窗口内脚本/弹窗/错误事件为 0 | ✅ | `securityEvents=0` |
| 发布范围核对器对真实 dist 结论 passed=true | ✅ | `passed=true exposedCount=0` |
| 公开产物内部调试路径/内部主机/联调接口暴露计数为 0 | ✅ | `exposedCount=0` |
| 公开产物规模 ≤ 40 MiB | ✅ | `0.72 MiB` |
| 公开产物入口脚本/样式/图标资源完整可用 | ✅ | `./favicon.svg:ok, ./assets/main-zoJympbL.js:ok, ./assets/main-Cwk8EuIW.css:ok` |
| 浏览器侧对 dist 文本的内部签名扫描为 0 命中 | ✅ | `leaks=0` |
| 公开站点自身资源响应无 4xx/5xx | ✅ | `failures=[]` |
| 白名单图标在真实浏览器完成加载渲染 | ✅ | `whitelistIconRendered=true` |
| 白名单外（含近似主机/端口/用户信息）图标占位且不发请求 | ✅ | `placeholderHostNotRequested=icon.survey-field.example.evil.com` |
| Playwright 全部 5 个真实浏览器规格通过（unexpected=0） | ✅ | `expected=5 unexpected=0` |

> 明细见 `reports/verification-report.json`、`reports/browser-security-metrics.json`、
> `reports/browser-performance.json`、`reports/browser-release-check.json`、
> `reports/corpus-metrics.json` 与 `reports/release-scope-report.md`。
