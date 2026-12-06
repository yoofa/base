// Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
#include "base/net/mdns/mdns_manager.h"

#include <memory>

#include <gtest/gtest.h>

#include "base/net/socket_thread.h"

namespace ave {
namespace base {
namespace net {
namespace mdns {
namespace {

TEST(MdnsServiceInfoTest, NormalizesDefaultDomainAndServiceType) {
  MdnsServiceInfo info;
  info.service_name = "Camera";
  info.service_type = "_http._tcp";
  info.port = 8080;
  EXPECT_EQ(NormalizeMdnsServiceInfo(&info, true), MdnsError::kOk);
  EXPECT_EQ(info.domain, "local.");
  EXPECT_EQ(info.service_type, "_http._tcp.");
}

TEST(MdnsServiceInfoTest, RejectsInvalidServiceType) {
  MdnsServiceInfo info;
  info.service_name = "Camera";
  info.service_type = "http";
  info.port = 8080;
  EXPECT_EQ(NormalizeMdnsServiceInfo(&info, true), MdnsError::kInvalidArgument);
}

TEST(MdnsManagerTest, CreatesSocketThreadWhenNotProvided) {
  auto manager = MdnsManager::Create({});
  EXPECT_EQ(manager->Initialize(), MdnsError::kOk);
  manager->Deinitialize();
}

TEST(MdnsManagerTest, RegistersServiceOnSharedSocketThread) {
  SocketThread io_thread;
  io_thread.Start();
  auto manager = MdnsManager::Create({.io_thread = &io_thread});
  ASSERT_EQ(manager->Initialize(), MdnsError::kOk);

  MdnsServiceInfo info;
  info.service_name = "Camera";
  info.service_type = "_http._tcp.";
  info.port = 8080;
  std::unique_ptr<MdnsRegistration> registration;
  EXPECT_EQ(manager->RegisterService(info, {}, &registration), MdnsError::kOk);
  ASSERT_NE(registration, nullptr);
  EXPECT_TRUE(registration->is_active());
  registration->Stop();

  manager->Deinitialize();
  io_thread.Stop();
}

}  // namespace
}  // namespace mdns
}  // namespace net
}  // namespace base
}  // namespace ave
