// Copyright (C) 2026 youfa.song <vsyfar@gmail.com>

#include "base/net/mdns/mdns_manager_platform.h"

#include "base/android/jni/jvm.h"
#include "jni_headers/base/android/generated_base_jni/MdnsManager_jni.h"

namespace ave::base::net::mdns {
namespace {

class AndroidMdnsManager final : public MdnsManager {
 public:
  explicit AndroidMdnsManager(const jni_zero::JavaRef<jobject>& java_manager)
      : java_manager_(java_manager) {}

  MdnsError Initialize() override { return MdnsError::kOk; }
  void Deinitialize() override {}

  MdnsError RegisterService(MdnsServiceInfo,
                            MdnsRegistrationCallbacks,
                            std::unique_ptr<MdnsRegistration>*) override {
    return MdnsError::kUnsupported;
  }
  MdnsError StartDiscovery(std::string,
                           MdnsNetworkScope,
                           MdnsDiscoveryCallbacks,
                           std::unique_ptr<MdnsDiscovery>*) override {
    return MdnsError::kUnsupported;
  }
  MdnsError ResolveService(MdnsServiceInfo,
                           MdnsResolveCallbacks,
                           std::unique_ptr<MdnsResolution>*) override {
    return MdnsError::kUnsupported;
  }

 private:
  jni_zero::ScopedJavaGlobalRef<jobject> java_manager_;
};

}  // namespace

std::unique_ptr<MdnsManager> CreatePlatformMdnsManager(
    MdnsManagerConfig /*config*/) {
  JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded();
  auto java_manager = MdnsManagerJni::createForNative(env);
  auto manager = std::make_unique<AndroidMdnsManager>(java_manager);
  java_manager->setNativeMdnsManager(env,
                                     reinterpret_cast<jlong>(manager.get()));
  return manager;
}

std::unique_ptr<MdnsManager> CreateAndroidMdnsManagerFromJava(
    JNIEnv* /*env*/,
    const jni_zero::JavaRef<jobject>& java_manager) {
  return std::make_unique<AndroidMdnsManager>(java_manager);
}

}  // namespace ave::base::net::mdns
