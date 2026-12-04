/*
 * wpa_event_parser_unittest.cc
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "base/net/wifi_p2p/linux/wpa_event_parser.h"

#include <cstdint>
#include <string>
#include <vector>

#include "base/errors.h"
#include "base/net/wifi_p2p/wfd_subelements.h"
#include "base/net/wifi_p2p/wifi_p2p_types.h"
#include "test/gtest.h"

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {
namespace {

TEST(WpaEventParserTest, ParseDeviceFoundWithQuotedNameAndWfd) {
  const std::string msg =
      "IFNAME=p2p-dev-wlan1 <3>P2P-DEVICE-FOUND aa:bb:cc:dd:ee:80 "
      "p2p_dev_addr=AA:BB:CC:DD:EE:FF pri_dev_type=10-0050F204-5 "
      "name='Living Room Sink' config_methods=0x188 dev_capab=0x25 "
      "group_capab=0x0 wfd_dev_info=0x00111c440032 wfd_r2_dev_info=0x0001 "
      "new=1";

  WpaParsedEvent ev = ParseWpaEvent(msg);
  EXPECT_EQ(ev.type, WpaEventType::kDeviceFound);
  EXPECT_EQ(ev.source_interface, "p2p-dev-wlan1");
  EXPECT_EQ(ev.severity, 3);
  EXPECT_EQ(ev.peer.device_address, "aa:bb:cc:dd:ee:ff");
  EXPECT_EQ(ev.peer.interface_address, "aa:bb:cc:dd:ee:80");
  EXPECT_EQ(ev.peer.device_name, "Living Room Sink");
  EXPECT_EQ(ev.peer.config_methods, 0x188);
  EXPECT_EQ(ev.peer.device_capability, 0x25);
  EXPECT_EQ(ev.peer.group_capability, 0x00);
  EXPECT_EQ(BytesToHex(ev.peer.wfd_subelements),
            "00000600111c4400320900020001");
}

TEST(WpaEventParserTest, ParseDeviceLostAndFindStopped) {
  WpaParsedEvent lost =
      ParseWpaEvent("<3>P2P-DEVICE-LOST p2p_dev_addr=12:34:56:78:9A:BC");
  EXPECT_EQ(lost.type, WpaEventType::kDeviceLost);
  EXPECT_EQ(lost.peer_address, "12:34:56:78:9a:bc");

  WpaParsedEvent stopped = ParseWpaEvent("<3>P2P-FIND-STOPPED");
  EXPECT_EQ(stopped.type, WpaEventType::kFindStopped);
}

TEST(WpaEventParserTest, ParseProvisionDiscoveryAndGoNegEvents) {
  WpaParsedEvent pbc = ParseWpaEvent(
      "<3>P2P-PROV-DISC-PBC-REQ 11:22:33:44:55:66 "
      "p2p_dev_addr=11:22:33:44:55:66 name='Phone A'");
  EXPECT_EQ(pbc.type, WpaEventType::kProvDiscPbcReq);
  EXPECT_EQ(pbc.peer_address, "11:22:33:44:55:66");
  EXPECT_EQ(pbc.peer_name, "Phone A");
  EXPECT_EQ(pbc.wps_method, WifiP2pWpsMethod::kPbc);

  WpaParsedEvent show_pin = ParseWpaEvent(
      "<3>P2P-PROV-DISC-SHOW-PIN 11:22:33:44:55:66 87654321 "
      "p2p_dev_addr=11:22:33:44:55:66 name='Phone A'");
  EXPECT_EQ(show_pin.type, WpaEventType::kProvDiscShowPin);
  EXPECT_EQ(show_pin.wps_method, WifiP2pWpsMethod::kDisplay);
  EXPECT_EQ(show_pin.pin, "87654321");

  WpaParsedEvent enter_pin =
      ParseWpaEvent("<3>P2P-PROV-DISC-ENTER-PIN 11:22:33:44:55:66");
  EXPECT_EQ(enter_pin.type, WpaEventType::kProvDiscEnterPin);
  EXPECT_EQ(enter_pin.wps_method, WifiP2pWpsMethod::kKeypad);

  WpaParsedEvent go_req = ParseWpaEvent(
      "<3>P2P-GO-NEG-REQUEST 11:22:33:44:55:66 dev_passwd_id=4 go_intent=6");
  EXPECT_EQ(go_req.type, WpaEventType::kGoNegRequest);
  EXPECT_EQ(go_req.peer_address, "11:22:33:44:55:66");
  EXPECT_EQ(go_req.wps_method, WifiP2pWpsMethod::kPbc);
  EXPECT_EQ(go_req.go_intent, 6);

  WpaParsedEvent go_ok = ParseWpaEvent(
      "<3>P2P-GO-NEG-SUCCESS role=GO freq=5180 ht40=1 "
      "peer_dev=11:22:33:44:55:66 peer_iface=11:22:33:44:55:e6 wps_method=PBC");
  EXPECT_EQ(go_ok.type, WpaEventType::kGoNegSuccess);
  EXPECT_EQ(go_ok.role, WifiP2pGroupRole::kOwner);
  EXPECT_EQ(go_ok.frequency_mhz, 5180);
  EXPECT_EQ(go_ok.peer_address, "11:22:33:44:55:66");
  EXPECT_EQ(go_ok.peer_interface_address, "11:22:33:44:55:e6");

  WpaParsedEvent go_fail = ParseWpaEvent("<3>P2P-GO-NEG-FAILURE status=2");
  EXPECT_EQ(go_fail.type, WpaEventType::kGoNegFailure);
  EXPECT_EQ(go_fail.status_code, 2);
}

TEST(WpaEventParserTest, ParseGroupStartedRemovedAndApStaEvents) {
  WpaParsedEvent started = ParseWpaEvent(
      "<3>P2P-GROUP-STARTED p2p-wlan1-0 GO ssid=\"DIRECT-ab-AVCast Sink\" "
      "freq=2437 passphrase=\"secret12\" go_dev_addr=02:11:22:33:44:55 "
      "[PERSISTENT]");
  EXPECT_EQ(started.type, WpaEventType::kGroupStarted);
  EXPECT_EQ(started.group_interface, "p2p-wlan1-0");
  EXPECT_EQ(started.role, WifiP2pGroupRole::kOwner);
  EXPECT_EQ(started.ssid, "DIRECT-ab-AVCast Sink");
  EXPECT_EQ(started.frequency_mhz, 2437);
  EXPECT_EQ(started.go_device_address, "02:11:22:33:44:55");

  WpaParsedEvent sta_conn = ParseWpaEvent(
      "<3>AP-STA-CONNECTED 11:22:33:44:55:e6 "
      "p2p_dev_addr=11:22:33:44:55:66 ip_addr=192.168.49.8");
  EXPECT_EQ(sta_conn.type, WpaEventType::kApStaConnected);
  EXPECT_EQ(sta_conn.sta_interface_address, "11:22:33:44:55:e6");
  EXPECT_EQ(sta_conn.sta_p2p_device_address, "11:22:33:44:55:66");
  EXPECT_EQ(sta_conn.sta_ip_address, "192.168.49.8");

  WpaParsedEvent removed =
      ParseWpaEvent("<3>P2P-GROUP-REMOVED p2p-wlan1-0 GO reason=REQUESTED");
  EXPECT_EQ(removed.type, WpaEventType::kGroupRemoved);
  EXPECT_EQ(removed.group_interface, "p2p-wlan1-0");
  EXPECT_EQ(removed.role, WifiP2pGroupRole::kOwner);
  EXPECT_EQ(removed.removal_reason, "REQUESTED");
}

TEST(WpaEventParserTest, ParseStatusAndPeerResponses) {
  const std::string status_resp =
      "bssid=02:00:00:00:01:00\n"
      "wpa_state=COMPLETED\n"
      "p2p_device_address=02:aa:bb:cc:dd:ee\n"
      "address=00:aa:bb:cc:dd:ee\n";
  WpaStatusInfo info = ParseWpaStatusResponse(status_resp);
  EXPECT_EQ(info.p2p_device_address, "02:aa:bb:cc:dd:ee");
  EXPECT_EQ(info.address, "00:aa:bb:cc:dd:ee");
  EXPECT_EQ(info.wpa_state, "COMPLETED");

  const std::string peer_resp =
      "aa:bb:cc:dd:ee:ff\n"
      "device_name=Pixel 9\n"
      "config_methods=0x188\n"
      "dev_capab=0x25\n"
      "group_capab=0x0\n"
      "intended_addr=aa:bb:cc:dd:ee:80\n"
      "wfd_subelems=00000600101c440032\n";
  WpaPeerDetail detail;
  ASSERT_TRUE(ParseWpaPeerResponse(peer_resp, &detail));
  EXPECT_EQ(detail.device_address, "aa:bb:cc:dd:ee:ff");
  EXPECT_EQ(detail.device_name, "Pixel 9");
  EXPECT_EQ(detail.intended_address, "aa:bb:cc:dd:ee:80");
  EXPECT_EQ(BytesToHex(detail.wfd_subelements), "00000600101c440032");
}

TEST(WfdSubelementsTest, ParseFormatAndAndroidConversion) {
  std::vector<uint8_t> raw;
  ASSERT_TRUE(HexToBytes("00000600111c440032", &raw));

  std::vector<WfdSubelementEntry> entries;
  ASSERT_EQ(ParseWfdSubelements(raw, &entries), OK);
  ASSERT_EQ(entries.size(), 1u);
  EXPECT_EQ(entries[0].id, 0);
  EXPECT_EQ(FormatWpaSubelementValueHex(entries[0]), "000600111c440032");

  AndroidWfdParams android_params;
  ASSERT_EQ(ConvertWfdSubelementsToAndroid(raw, &android_params), OK);
  EXPECT_TRUE(android_params.enabled);
  EXPECT_EQ(android_params.device_type, 1);
  EXPECT_TRUE(android_params.session_available);
  EXPECT_EQ(android_params.control_port, 7236);
  EXPECT_EQ(android_params.max_throughput, 50);

  std::vector<uint8_t> rebuilt =
      BuildWfdSubelementsFromAndroid(0x0011, 7236, 50, false, 0);
  EXPECT_EQ(rebuilt, raw);

  // Truncated buffer must return BAD_VALUE.
  std::vector<uint8_t> truncated = {0x00, 0x00, 0x06, 0x00, 0x11};
  EXPECT_EQ(ParseWfdSubelements(truncated, &entries), BAD_VALUE);

  // Arbitrary raw subelements unsupported by Android WifiP2pWfdInfo (e.g.
  // Extended Capability subelement ID 7) must return NOT_SUPPORTED instead of
  // silently dropping bytes.
  std::vector<uint8_t> with_ext_capab;
  ASSERT_TRUE(HexToBytes("00000600111c4400320700020000", &with_ext_capab));
  EXPECT_EQ(ParseWfdSubelements(with_ext_capab, &entries), OK);
  EXPECT_EQ(ConvertWfdSubelementsToAndroid(with_ext_capab, &android_params),
            NOT_SUPPORTED);
}

TEST(WifiP2pTypesTest, NormalizeMacAddressValidation) {
  std::string norm;
  EXPECT_TRUE(NormalizeMacAddress("AA:BB:CC:11:22:33", &norm));
  EXPECT_EQ(norm, "aa:bb:cc:11:22:33");
  EXPECT_FALSE(NormalizeMacAddress("aa-bb-cc-11-22-33", &norm));
  EXPECT_FALSE(NormalizeMacAddress("aa:bb:cc:11:22", &norm));
  EXPECT_FALSE(NormalizeMacAddress("gg:bb:cc:11:22:33", &norm));
}

}  // namespace
}  // namespace wifi_p2p
}  // namespace net
}  // namespace base
}  // namespace ave
