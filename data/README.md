# 工况语料约定

## 顶层格式

顶层可以是条目数组，也可以是对象。对象会依次查找 `entries`、`items`、`conditions`、`records`、`corpus`、`data` 中的数组。

```json
{
  "schemaVersion": 1,
  "entries": [
    {
      "id": "WC-0001",
      "sourceId": "GSB-0001",
      "location": "第 01 册 / 第 001 页 / 第 01 行",
      "gateId": "GATE-01",
      "gateName": "上游节制闸",
      "opening": "3.20",
      "waterLevel": "12.48",
      "template": "<p>开度 <strong>{{opening}}</strong> m，水位 {{waterLevel}} m。</p>",
      "values": {
        "note": "先与下游站确认，再按调度单执行。"
      },
      "declaredEmpty": false,
      "declaredSingleText": false
    }
  ]
}
```

## 字段与兼容别名

| 规范字段 | 兼容字段 | 说明 |
| --- | --- | --- |
| `sourceId` | `sourceNo`、`sourceNumber`、`sourceCode`、`source.id`、`source.number`、`meta.sourceId` | 资料方来源编号；缺失时按条目序号生成唯一回退值 |
| `location` | `position`、`place`、`sourceLocation`、`source.location`、`source.position`、`meta.location` | 资料中的所在位置标记 |
| `gateId` | `sluiceId`、`stationId`、`gate.id` | 闸位编号 |
| `gateName` | `sluiceName`、`title`、`gate.name`、`name` | 闸位名称 |
| `opening` | `openingValue`、`gateOpening`、`openDegree`、`metrics.opening`、`fields.opening`、`values.opening` | 开度显示值 |
| `waterLevel` | `level`、`water`、`stage`、`metrics.waterLevel`、`fields.level`、`values.level` | 水位显示值 |
| `template` | `sourceTemplate`、`templateSource`、`markup`、`richText`、`html`、`body`、`content` | HTML 片段模板；缺省时使用安全的两段式模板 |
| `values` | `placeholders`、`slots`、`bindings` | 额外占位值；开度、水位、来源、位置、闸位和备注会自动加入 |
| `declaredEmpty` | `empty` | 声明为空条目；模板为空时自动判定 |
| `declaredSingleText` | `singleText` | 声明为仅一个文本节点；无标签且无实体的模板会自动判定 |

## 占位与属性

- 占位语法为 `{{key}}` 或 `{{ key }}`，键名大小写不敏感。
- 占位值可以递归引用其他占位；循环引用会被截断，不会无限展开。
- 正文占位只作为文本处理；属性占位只作为属性值处理。资料值中的 `<`、`>`、`"`、`'`、`&` 和未加引号属性中的空白/等号均按上下文转义。
- 同名属性遵循 HTML 标准首次声明生效规则；不要依赖“最后一个属性覆盖”的行为。
- 事件属性、`style`、`srcset`、`srcdoc`、嵌入内容容器以及白名单外 URL 会被移除；链接无安全目标时保留文字而去掉 `href`，图片无安全目标时整图移除。

## 主机清单

`host-allowlist.json` 支持：

```json
{
  "imageHosts": ["assets.example.com", "https://secure.example.net:8443"],
  "linkHosts": ["links.example.org"],
  "sameOriginImagePrefixes": ["media/"]
}
```

- 主机按完整主机名或显式 `host:port` 精确匹配，不接受通配符、子域或后缀近似。
- 未写协议的清单项同时接受 HTTP 与 HTTPS 的默认端口；显式端口只匹配该端口。
- 同源图片必须落在所列目录前缀内，且扩展名必须为 `avif/gif/jpeg/jpg/png/svg/webp`。
