# `base/net/wifi_p2p` — Cross-Platform Wi-Fi Direct (P2P) Module

`base/net/wifi_p2p` provides a unified C++ Wi-Fi Direct (`WifiP2pManager`) abstraction in `base` for discovering nearby peers, publishing/reading Wi-Fi Display (WFD) subelements, forming P2P groups (Group Owner / Group Client), and establishing ready-to-use IPv4 connectivity without exposing platform-specific types.

Out of scope for `base/net/wifi_p2p` (by design): RTSP, RTP, Miracast session state machines, WFD capability negotiation semantics, and media codecs/playback.

---

## 1. Architecture Overview

```text
Upper-Layer Applications (av_cast / CLI / Test App)
                        |
          ave::base::net::wifi_p2p::WifiP2pManager
                        |
          +-------------+--------------+
          |                            |
   LinuxWifiP2pManager             AndroidWifiP2pManager
          |                            |
  WpaCtrlConnection +           p2p_jni + WifiP2pBridge.java
  LinuxIpConfigurator                  |
          |                     WifiP2pManager (Android SDK)
wpa_supplicant + rtnetlink
 + dnsmasq / DHCP client
```

### Threading & Lifetime Model
- **Event & State Loop**: All asynchronous events, timers, and state transitions execute on a single C++ `ave::base::net::SocketThread` (`WifiP2pConfig::event_thread`, or an internally owned `SocketThread` when omitted).
- **Observer Delivery**: `WifiP2pObserver` callbacks run on `WifiP2pConfig::callback_runner` (`ave::base::TaskRunner`) if supplied, or on `event_thread` otherwise. `SetObserver(nullptr)` and `Shutdown()` synchronize via a mutex-guarded gate so no use-after-free or post-shutdown callbacks can occur.
- **Linux Command Serialization**: Synchronous `wpa_ctrl_request()` calls and DHCP/IP setup run on an internal serial `TaskRunner` (`p2p_wpa_cmd`) so `event_thread` epoll dispatching never blocks.
- **Distinct Addresses**: `WifiP2pManager` strictly distinguishes:
  - **P2P Device Address** (`WifiP2pLocalDevice::device_address`, `WifiP2pPeer::device_address`)
  - **P2P Group Interface Address** (`WifiP2pGroup::local_interface_address`, `WifiP2pPeer::interface_address`)
  - **IPv4 Address** (`WifiP2pConnection::local_ip`, `WifiP2pConnection::peer_ip`)
- **Two-Phase Readiness**:
  - `OnGroupStarted(WifiP2pGroup)` indicates L2 Wi-Fi Direct group formation completed.
  - `OnConnectionReady(WifiP2pConnection)` fires **only** after both `local_ip` and `peer_ip` are confirmed and ready for TCP/UDP sockets.

---

## 2. Dependencies & System Requirements

### Linux (Ubuntu)
- **Hardware**: A Wi-Fi adapter whose driver (`nl80211` / `cfg80211`) supports `P2P-client` and `P2P-GO` modes (verify via `iw list` under `Supported interface modes`).
- **Runtime packages**:
  - `wpasupplicant` (`wpa_supplicant` v2.9+)
  - `dnsmasq` (used for Group Owner DHCP server; launched with `--port=0` so host DNS / port 53 is untouched)
  - System DHCP client: one of `dhclient` (`isc-dhcp-client`), `dhcpcd`, or `udhcpc` (launched with custom hook script so host `/etc/resolv.conf` and default routes are never modified)
- **Permissions**: Root or `CAP_NET_ADMIN` + `CAP_NET_RAW` + read/write access to the `wpa_supplicant` control socket directory (e.g. `/run/wpa_supplicant`).
- **Dedicated NIC setup** (unmanaged by NetworkManager for Phase 1):
  ```bash
  sudo nmcli dev set wlan1 managed no
  cat <<'EOF' | sudo tee /tmp/wpa_p2p.conf
  ctrl_interface=/run/wpa_supplicant
  update_config=1
  device_name=AVE-Linux-Node
  device_type=1-0050F204-1
  p2p_go_ht40=1
  EOF
  sudo wpa_supplicant -Dnl80211 -iwlan1 -c/tmp/wpa_p2p.conf -B
  ```

### Android
- **Minimum SDK**: API 26 (`targetSdkVersion` 34).
- **Standard App Permissions** (declared in `AndroidManifest.xml` and requested at runtime):
  - `ACCESS_WIFI_STATE`, `CHANGE_WIFI_STATE`, `ACCESS_NETWORK_STATE`, `CHANGE_NETWORK_STATE`, `INTERNET`
  - Android 13+ (API 33+): `NEARBY_WIFI_DEVICES` (`neverForLocation`)
  - Android 12 and below (API <= 32): `ACCESS_FINE_LOCATION` + system Location toggle enabled
- **Privileged / System Permissions** (optional, required only for WFD Sink/Source IE broadcast):
  - `android.permission.CONFIGURE_WIFI_DISPLAY` (signature/privileged permission required by `WifiP2pManager.setWfdInfo` on API 30+). Without this permission, `SetWfdSubelements()` explicitly returns `PERMISSION_DENIED`.

---

## 3. Build Instructions

Run from the workspace root (`/work/github.com/yoofa/ave`):

### Linux Build (Library, Unit Tests, and Interactive CLI)
```bash
./buildtools/linux64/gn gen out/Default --root-target="//base"
./third_party/ninja/ninja -C out/Default base:wifi_p2p_targets base/net:net_unittests base:base_unittests
```

Outputs:
- Static library: `out/Default/obj/base/net/wifi_p2p/libwifi_p2p.a`
- Interactive CLI: `out/Default/wifi_p2p_cli`
- Unit tests: `out/Default/wifi_p2p_unittests`, `out/Default/net_unittests`, `out/Default/base_unittests`

### Android Build (JNI Backend + `WifiP2pDemo.apk`)
Ensure `out/Debug_arm64/args.gn` contains `target_os = "android"` and `target_cpu = "arm64"`:
```bash
./buildtools/linux64/gn gen out/Debug_arm64 --root-target="//base"
autoninja -C out/Debug_arm64 base:wifi_p2p_targets
```

Outputs:
- Test APK: `out/Debug_arm64/apks/WifiP2pDemo.apk`
- Native shared library: `out/Debug_arm64/libwifi_p2p_demo_android.so`

---

## 4. Running Tests & Tools

### Unit Tests (No Wi-Fi Hardware or Root Required)
```bash
./out/Default/wifi_p2p_unittests
```

### Linux Interactive CLI (`wifi_p2p_cli`)
```bash
sudo ./out/Default/wifi_p2p_cli --ctrl-path /run/wpa_supplicant/wlan1
```

Example session (Primary Sink WFD broadcast + connection + TCP echo verification):
```text
p2p> name AVCast-Test
p2p> wfd_set 00000600111c440032
p2p> discover
p2p> peers
p2p> connect aa:bb:cc:dd:ee:ff
# Wait for [EVENT] Group started -> [EVENT] Connection ready
p2p> echo_server 9999
p2p> echo_send 192.168.49.2 9999 ping-over-p2p
p2p> disconnect
p2p> quit
```

### Android Test App (`WifiP2pDemo.apk`)
1. **Standard App Mode** (tests Discovery, Listen on API 33+, Connect, Cancel, Disconnect, Group status, GC IP resolution, GO IP resolution on API 35+, and TCP Echo):
   ```bash
   adb install -r out/Debug_arm64/apks/WifiP2pDemo.apk
   ```
2. **Privileged / System-Signed Mode** (additionally enables `WFD On` / `WifiP2pManager.setWfdInfo`):
   - Sign `WifiP2pDemo.apk` with the target device's platform key (`apksigner sign --ks platform.keystore ...`) or push to `/system/priv-app/WifiP2pDemo/` with a privapp-permissions allowlist granting `android.permission.CONFIGURE_WIFI_DISPLAY` on a `userdebug`/`eng` device.

---

## 5. Unified WFD Subelements Format & Known Platform Limitations

1. **Unified WFD Byte Format**:
   `SetWfdSubelements()` and `WifiP2pPeer::wfd_subelements` use concatenated WFD TLV subelements:
   `[subelem_id: 1 byte][length_be16: 2 bytes][payload: length bytes]...`
   - Example Primary Sink Device Info (`00000600111c440032`):
     - `00` = Subelement ID 0 (WFD Device Information)
     - `0006` = 6-byte payload
     - `0011` = Device Info (`Primary Sink`, `Session Available`)
     - `1c44` = RTSP Control Port `7236`
     - `0032` = Max Throughput `50` Mbps
   - On **Linux**, `LinuxWifiP2pManager` translates this to `SET wifi_display 1` + `WFD_SUBELEM_SET 0 000600111c440032`.
   - On **Android**, `AndroidWifiP2pManager` maps Subelement 0 (and R2 Subelement 9 on API 31+) onto `WifiP2pWfdInfo`. Any raw subelements or `device_info` flags that `WifiP2pWfdInfo` cannot represent losslessly are rejected with `NOT_SUPPORTED` (never silently dropped).

2. **Android Platform Restrictions**:
   - `SetDeviceName()`: Invokes Android's hidden `WifiP2pManager.setDeviceName` via reflection. Requires privileged/platform permissions (`OVERRIDE_WIFI_CONFIG` or `NETWORK_SETTINGS`, e.g., installed in `/system/priv-app/` with a `privapp-permissions` allowlist or platform-signed) on Android 11+; on unprivileged apps the asynchronous failure is logged as a warning without interrupting P2P sessions.
   - `AcceptConnection()`: Inbound P2P connection approval on standard Android apps is handled by the system confirmation dialog; programmatic `AcceptConnection()` returns `NOT_SUPPORTED`.
   - `StartListen()` / `StopListen()`: Supported on Android 13+ (API 33+); returns `NOT_SUPPORTED` on API 26–32.
   - **Peer IP when Android is Group Owner (GO)**:
     - **Android GC**: Peer (GO) IP is reliably obtained across all supported Android versions via `WifiP2pInfo.groupOwnerAddress`.
     - **Android GO on Android 15+ (API 35+)**: Peer (GC) IP is obtained directly from `WifiP2pGroup.getClientList()` via `WifiP2pDevice.getIpAddress()`.
     - **Android GO on Android 10–14 (API 29–34)**: Android restricts `/proc/net/arp` for untrusted apps and `WifiP2pDevice.getIpAddress()` is unavailable. `AndroidWifiP2pManager` never substitutes the local GO IP for `peer_ip` and never falsely emits `OnConnectionReady()`; instead, once a client joins on API 29–34, it emits `OnGroupStarted()` followed by `OnError(NOT_SUPPORTED)` (upper-layer protocols on Android 10–14 should either negotiate GC role via `group_owner_intent = 0` or have the GC initiate the TCP connection to the GO's well-known IP `192.168.49.1`).
