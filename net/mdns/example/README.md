# `ave_mdns` 示例

`ave_mdns` 是基于 `ave::base::net::mdns::MdnsManager` 的 DNS-SD 示例程序。
它覆盖媒体业务通常需要的两条路径：注册服务，以及发现并解析指定服务类型。

## 构建

在 AVE checkout 根目录执行：

```sh
autoninja -C out/Default base/net:ave_mdns
```

产物为 `out/Default/ave_mdns`。

原版 `mjansson/mdns` 调试程序仍可单独构建：

```sh
autoninja -C out/Default third_party/mdns:mdns_example
```

产物为 `out/Default/mdns`。

## 用 `ave_mdns` 注册服务

`--service` 单独使用时选择注册模式。服务类型可采用标准的
`_name._tcp.local.` 写法；程序会将 `local.` 域转换为 `MdnsManager` 的
`service_type` 和 `domain` 字段。

```sh
out/Default/ave_mdns \
  --service _ave-media._tcp.local. \
  --hostname media-host \
  --port 42424 \
  --address 192.168.1.10 \
  --txt version=1 \
  --txt codec=h264
```

按 `Ctrl-C` 会注销服务并发送 mDNS goodbye。`--hostname` 同时会作为默认
服务实例名；如需单独指定实例名，增加 `--name LivingRoomCamera`。

## 用 `ave_mdns` 发现服务

默认模式是发现 `_test-mdns._tcp.local.`。指定 `--discovery` 与服务类型后，
程序会先 browse PTR 记录，再对每个实例 resolve SRV、TXT、A 和 AAAA 记录。

```sh
out/Default/ave_mdns --discovery --service _ave-media._tcp.local.
```

输出类似：

```text
Browsing _ave-media._tcp.local.
Found media-host._ave-media._tcp.local.
Resolved media-host: host=media-host.local. port=42424 address=192.168.1.10 txt=codec=h264 txt=version=1
```

## 与原版 `mdns` 互操作

两者都使用标准 mDNS/DNS-SD 记录，因此可以混合验证。

### 原版注册，`ave_mdns` 发现

终端 A：

```sh
out/Default/mdns --service _ave-media._tcp.local. --hostname original-host --port 42424
```

终端 B：

```sh
out/Default/ave_mdns --discovery --service _ave-media._tcp.local.
```

### `ave_mdns` 注册，原版发现/查询

终端 A：

```sh
out/Default/ave_mdns \
  --service _ave-media._tcp.local. \
  --hostname ave-host \
  --port 42424 \
  --address 192.168.1.10
```

终端 B 可以发现服务类型：

```sh
out/Default/mdns --discovery
```

或查询该服务类型的 PTR 记录：

```sh
out/Default/mdns --query _ave-media._tcp.local.
```

## 调试边界

`MdnsManager` 只提供媒体业务需要的注册、发现和解析 API。任意 DNS 记录类型
查询以及 mDNS 流量 dump 不属于该高层接口；需要诊断时使用原版程序：

```sh
out/Default/mdns --query SRV ave-host._ave-media._tcp.local.
out/Default/mdns --dump
```
