// Copyright (C) 2026 youfa.song <vsyfar@gmail.com>

#include "base/net/mdns/mdns_manager_platform.h"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "base/android/jni/jni_string.h"
#include "base/android/jni/jvm.h"
#include "base/task_util/default_task_runner_factory.h"
#include "base/task_util/task_runner.h"
#include "jni_headers/base/android/generated_base_jni/MdnsManager_jni.h"

namespace ave::base::net::mdns {
namespace {

struct RegistrationEntry {
  MdnsServiceInfo service_info;
  MdnsRegistrationCallbacks callbacks;
};

struct AndroidManagerState {
  explicit AndroidManagerState(const jni_zero::JavaRef<jobject>& j_manager,
                               TaskRunner* runner)
      : java_manager(j_manager), callback_runner(runner) {}

  jni_zero::ScopedJavaGlobalRef<jobject> java_manager;
  TaskRunner* const callback_runner;
  std::mutex mutex;
  bool initialized = false;
  uint64_t next_operation_id = 1;
  std::map<uint64_t, RegistrationEntry> registrations;
};

void StopAndroidRegistration(const std::shared_ptr<AndroidManagerState>& state,
                             uint64_t operation_id) {
  {
    std::scoped_lock lock(state->mutex);
    if (state->registrations.find(operation_id) == state->registrations.end()) {
      return;
    }
  }
  if (JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded()) {
    ave::jni::Java_MdnsManager_unregisterServiceFromNative(
        env, state->java_manager, static_cast<jlong>(operation_id));
  }
}

class AndroidRegistrationOperation final : public MdnsOperation {
 public:
  AndroidRegistrationOperation(std::shared_ptr<AndroidManagerState> state,
                               uint64_t operation_id)
      : state_(std::move(state)), operation_id_(operation_id) {}

  ~AndroidRegistrationOperation() override { Stop(); }

  void Stop() override {
    if (active_.exchange(false)) {
      StopAndroidRegistration(state_, operation_id_);
    }
  }

  bool is_active() const override { return active_.load(); }

 private:
  const std::shared_ptr<AndroidManagerState> state_;
  const uint64_t operation_id_;
  std::atomic<bool> active_{true};
};

class AndroidMdnsManager final : public MdnsManager {
 public:
  AndroidMdnsManager(const jni_zero::JavaRef<jobject>& java_manager,
                     TaskRunnerFactory* task_runner_factory)
      : owned_task_runner_factory_(
            task_runner_factory ? nullptr : CreateDefaultTaskRunnerFactory()) {
    TaskRunnerFactory* factory = task_runner_factory
                                     ? task_runner_factory
                                     : owned_task_runner_factory_.get();
    callback_runner_ = std::make_unique<TaskRunner>(factory->CreateTaskRunner(
        "mdns_android_cb", TaskRunnerFactory::Priority::NORMAL));
    state_ = std::make_shared<AndroidManagerState>(java_manager,
                                                   callback_runner_.get());
  }

  ~AndroidMdnsManager() override { Deinitialize(); }

  MdnsError Initialize() override {
    std::scoped_lock lock(state_->mutex);
    if (state_->initialized) {
      return MdnsError::kAlreadyActive;
    }
    state_->initialized = true;
    return MdnsError::kOk;
  }

  void Deinitialize() override {
    std::vector<uint64_t> active_ids;
    {
      std::scoped_lock lock(state_->mutex);
      if (!state_->initialized) {
        return;
      }
      state_->initialized = false;
      for (const auto& [id, entry] : state_->registrations) {
        active_ids.push_back(id);
      }
      state_->registrations.clear();
    }
    if (JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded()) {
      for (uint64_t id : active_ids) {
        ave::jni::Java_MdnsManager_unregisterServiceFromNative(
            env, state_->java_manager, static_cast<jlong>(id));
      }
    }
  }

  MdnsError RegisterService(
      MdnsServiceInfo service_info,
      MdnsRegistrationCallbacks callbacks,
      std::unique_ptr<MdnsRegistration>* registration) override {
    if (!registration ||
        NormalizeMdnsServiceInfo(&service_info, true) != MdnsError::kOk) {
      return MdnsError::kInvalidArgument;
    }

    uint64_t op_id = 0;
    {
      std::scoped_lock lock(state_->mutex);
      if (!state_->initialized) {
        return MdnsError::kNotInitialized;
      }
      op_id = state_->next_operation_id++;
      state_->registrations.emplace(
          op_id, RegistrationEntry{.service_info = service_info,
                                   .callbacks = std::move(callbacks)});
    }

    JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded();
    if (!env) {
      std::scoped_lock lock(state_->mutex);
      state_->registrations.erase(op_id);
      return MdnsError::kInternal;
    }

    std::vector<std::string> txt_keys;
    std::vector<std::string> txt_values;
    txt_keys.reserve(service_info.txt_records.size());
    txt_values.reserve(service_info.txt_records.size());
    for (const auto& [k, v] : service_info.txt_records) {
      txt_keys.push_back(k);
      txt_values.emplace_back(v.begin(), v.end());
    }

    ave::jni::Java_MdnsManager_registerServiceFieldsFromNative(
        env, state_->java_manager, static_cast<jlong>(op_id),
        service_info.service_name, service_info.service_type,
        static_cast<jint>(service_info.port), txt_keys, txt_values);

    *registration =
        std::make_unique<AndroidRegistrationOperation>(state_, op_id);
    return MdnsError::kOk;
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

  void HandleRegistrationResult(uint64_t operation_id,
                                int32_t error_code,
                                bool unregistered) {
    MdnsServiceInfo info;
    MdnsRegistrationCallbacks callbacks;
    {
      std::scoped_lock lock(state_->mutex);
      auto it = state_->registrations.find(operation_id);
      if (it == state_->registrations.end()) {
        return;
      }
      info = it->second.service_info;
      callbacks = it->second.callbacks;
      if (unregistered || error_code != 0) {
        state_->registrations.erase(it);
      }
    }

    state_->callback_runner->PostTask([info = std::move(info),
                                       callbacks = std::move(callbacks),
                                       error_code, unregistered]() {
      if (unregistered) {
        if (error_code == 0 && callbacks.on_unregistered) {
          callbacks.on_unregistered(info);
        } else if (error_code != 0 && callbacks.on_unregistration_failed) {
          callbacks.on_unregistration_failed(info, MdnsError::kInternal);
        }
      } else {
        if (error_code == 0 && callbacks.on_registered) {
          callbacks.on_registered(info);
        } else if (error_code != 0 && callbacks.on_registration_failed) {
          callbacks.on_registration_failed(info, MdnsError::kInternal);
        }
      }
    });
  }

 private:
  std::unique_ptr<TaskRunnerFactory> owned_task_runner_factory_;
  std::unique_ptr<TaskRunner> callback_runner_;
  std::shared_ptr<AndroidManagerState> state_;
};

}  // namespace

std::unique_ptr<MdnsManager> CreatePlatformMdnsManager(
    MdnsManagerConfig config) {
  JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded();
  auto java_manager = ave::jni::Java_MdnsManager_createForNative(env);
  auto manager = std::make_unique<AndroidMdnsManager>(
      java_manager, config.task_runner_factory);
  ave::jni::Java_MdnsManager_setNativeMdnsManager(
      env, java_manager, reinterpret_cast<jlong>(manager.get()));
  return manager;
}

std::unique_ptr<MdnsManager> CreateAndroidMdnsManagerFromJava(
    JNIEnv* /*env*/,
    const jni_zero::JavaRef<jobject>& java_manager) {
  return std::make_unique<AndroidMdnsManager>(java_manager, nullptr);
}

void OnAndroidMdnsRegistrationResult(MdnsManager* manager,
                                     uint64_t operation_id,
                                     int32_t error_code,
                                     bool unregistered) {
  if (!manager) {
    return;
  }
  static_cast<AndroidMdnsManager*>(manager)->HandleRegistrationResult(
      operation_id, error_code, unregistered);
}

}  // namespace ave::base::net::mdns
