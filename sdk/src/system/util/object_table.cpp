/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/stream.h>
#include <rex/system/util/object_table.h>
#include <rex/system/xobject.h>
#include <rex/system/xthread.h>
#include <rex/sys_counters.h>

#include "../global_lock_spin.h"

REXCVAR_DEFINE_INT32(global_lock_spin, 48, "Kernel",
                     "Handle-table lookups and guest-object resolution try the global critical region this many "
                     "times (CPU yield between tries, ~1 us in total) before blocking in the kernel. 0 = block at "
                     "once (the original behaviour)");

namespace rex::system::util {

namespace {
// Striped per-slot mutexes for lockless-to-global-region LookupObject() on the primary ObjectTable.
// Lock order is strictly: global_critical_region_ -> stripe_locks[0..kLookupStripes-1].
// Writers always hold global_critical_region_ and take the slot stripe(s) only around table_ mutations,
// releasing stripe_locks before calling RemoveNameMapping() or object->Release().
constexpr uint32_t kLookupStripes = 64;
struct alignas(64) LookupStripe {
  std::mutex mutex;
};
std::array<LookupStripe, kLookupStripes> g_lookup_stripes;
std::atomic<const ObjectTable*> g_primary_object_table{nullptr};
}  // namespace

ObjectTable::ObjectTable() {
  const ObjectTable* expected = nullptr;
  g_primary_object_table.compare_exchange_strong(expected, this, std::memory_order_acq_rel);
}

ObjectTable::~ObjectTable() {
  Reset();
  const ObjectTable* expected = this;
  g_primary_object_table.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
}

void ObjectTable::Reset() {
  auto global_lock = global_critical_region_.Acquire();

  std::vector<XObject*> to_release;
  to_release.reserve(table_capacity_);
  if (g_primary_object_table.load(std::memory_order_acquire) == this) {
    for (auto& stripe : g_lookup_stripes) {
      stripe.mutex.lock();
    }
  }
  for (uint32_t n = 0; n < table_capacity_; n++) {
    ObjectTableEntry& entry = table_[n];
    if (entry.object) {
      to_release.push_back(entry.object);
      entry.object = nullptr;
      entry.handle_ref_count = 0;
    }
  }
  table_capacity_ = 0;
  last_free_entry_ = 0;
  free(table_);
  table_ = nullptr;
  if (g_primary_object_table.load(std::memory_order_acquire) == this) {
    for (size_t i = kLookupStripes; i > 0; --i) {
      g_lookup_stripes[i - 1].mutex.unlock();
    }
  }

  // Release outside stripe locks in case Release() drops the last ref and destroys the object.
  for (XObject* obj : to_release) {
    obj->Release();
  }
}

X_STATUS ObjectTable::FindFreeSlot(uint32_t* out_slot) {
  // Find a free slot.
  uint32_t slot = (last_free_entry_ > 0 && last_free_entry_ < table_capacity_) ? last_free_entry_ : 1;
  for (uint32_t scan_count = 1; scan_count < table_capacity_; ++scan_count) {
    ObjectTableEntry& entry = table_[slot];
    if (!entry.object) {
      *out_slot = slot;
      last_free_entry_ = (slot + 1 < table_capacity_) ? (slot + 1) : 1;
      return X_STATUS_SUCCESS;
    }
    if (++slot >= table_capacity_) {
      // Never allow 0 handles.
      slot = 1;
    }
  }

  // Table out of slots, expand.
  uint32_t new_table_capacity = std::max(16 * 1024u, table_capacity_ * 2);
  if (!Resize(new_table_capacity)) {
    return X_STATUS_NO_MEMORY;
  }

  // Never allow 0 handles.
  slot = std::max(1u, last_free_entry_);
  last_free_entry_ = (slot + 1 < table_capacity_) ? (slot + 1) : 1;
  *out_slot = slot;

  return X_STATUS_SUCCESS;
}

bool ObjectTable::Resize(uint32_t new_capacity) {
  uint32_t new_size = new_capacity * sizeof(ObjectTableEntry);
  uint32_t old_size = table_capacity_ * sizeof(ObjectTableEntry);
  // realloc may move/free the old table: no striped LookupObject() may be reading it meanwhile.
  const bool lock_stripes = g_primary_object_table.load(std::memory_order_acquire) == this;
  if (lock_stripes) {
    for (auto& stripe : g_lookup_stripes) {
      stripe.mutex.lock();
    }
  }
  auto new_table = reinterpret_cast<ObjectTableEntry*>(realloc(table_, new_size));
  if (new_table) {
    // Zero out new entries.
    if (new_size > old_size) {
      std::memset(reinterpret_cast<uint8_t*>(new_table) + old_size, 0, new_size - old_size);
    }
    last_free_entry_ = table_capacity_;
    table_capacity_ = new_capacity;
    table_ = new_table;
  }
  if (lock_stripes) {
    for (size_t i = kLookupStripes; i > 0; --i) {
      g_lookup_stripes[i - 1].mutex.unlock();
    }
  }

  return new_table != nullptr;
}

X_STATUS ObjectTable::AddHandle(XObject* object, X_HANDLE* out_handle) {
  X_STATUS result = X_STATUS_SUCCESS;

  uint32_t handle = 0;
  {
    auto global_lock = global_critical_region_.Acquire();

    // Find a free slot.
    uint32_t slot = 0;
    result = FindFreeSlot(&slot);

    // Stash.
    if (XSUCCEEDED(result)) {
      handle = XObject::kHandleBase + (slot << 2);
      object->handles().push_back(handle);

      // Retain before exposing entry.object so concurrent LookupObject() never observes
      // an object with refcount 0.
      object->Retain();

      if (g_primary_object_table.load(std::memory_order_acquire) == this) {
        std::lock_guard<std::mutex> stripe_lock(g_lookup_stripes[slot & (kLookupStripes - 1)].mutex);
        ObjectTableEntry& entry = table_[slot];
        entry.object = object;
        entry.handle_ref_count = 1;
      } else {
        ObjectTableEntry& entry = table_[slot];
        entry.object = object;
        entry.handle_ref_count = 1;
      }

      REXSYS_NOISY_DEBUG("Added handle:{:08X} for {}", handle, typeid(*object).name());
    }
  }

  if (XSUCCEEDED(result)) {
    if (out_handle) {
      *out_handle = handle;
    }
  }

  return result;
}

X_STATUS ObjectTable::DuplicateHandle(X_HANDLE handle, X_HANDLE* out_handle) {
  X_STATUS result = X_STATUS_SUCCESS;
  handle = TranslateHandle(handle);

  XObject* object = LookupObject(handle, false);
  if (object) {
    result = AddHandle(object, out_handle);
    object->Release();  // Release the ref that LookupObject took
  } else {
    result = X_STATUS_INVALID_HANDLE;
  }

  return result;
}

X_STATUS ObjectTable::RetainHandle(X_HANDLE handle) {
  auto global_lock = global_critical_region_.Acquire();

  ObjectTableEntry* entry = LookupTable(handle);
  if (!entry) {
    return X_STATUS_INVALID_HANDLE;
  }

  entry->handle_ref_count++;
  return X_STATUS_SUCCESS;
}

X_STATUS ObjectTable::ReleaseHandle(X_HANDLE handle) {
  auto global_lock = global_critical_region_.Acquire();

  ObjectTableEntry* entry = LookupTable(handle);
  if (!entry) {
    return X_STATUS_INVALID_HANDLE;
  }

  if (--entry->handle_ref_count == 0) {
    // No more references. Remove it from the table.
    return RemoveHandle(handle);
  }

  // FIXME: Return a status code telling the caller it wasn't released
  // (but not a failure code)
  return X_STATUS_SUCCESS;
}

X_STATUS ObjectTable::RemoveHandle(X_HANDLE handle) {
  X_STATUS result = X_STATUS_SUCCESS;

  handle = TranslateHandle(handle);
  if (!handle) {
    return X_STATUS_INVALID_HANDLE;
  }

  auto global_lock = global_critical_region_.Acquire();
  ObjectTableEntry* entry = LookupTable(handle);
  if (!entry) {
    return X_STATUS_INVALID_HANDLE;
  }

  if (entry->object) {
    auto object = entry->object;
    const uint32_t slot = GetHandleSlot(handle);
    if (g_primary_object_table.load(std::memory_order_acquire) == this) {
      std::lock_guard<std::mutex> stripe_lock(g_lookup_stripes[slot & (kLookupStripes - 1)].mutex);
      entry->object = nullptr;
      assert_zero(entry->handle_ref_count);
      entry->handle_ref_count = 0;
    } else {
      entry->object = nullptr;
      assert_zero(entry->handle_ref_count);
      entry->handle_ref_count = 0;
    }
    if (slot > 0 && slot < last_free_entry_) {
      last_free_entry_ = slot;
    }

    // Walk the object's handles and remove this one.
    auto handle_entry = std::find(object->handles().begin(), object->handles().end(), handle);
    if (handle_entry != object->handles().end()) {
      object->handles().erase(handle_entry);
    }

    REXSYS_NOISY_DEBUG("Removed handle:{:08X} for {}", handle, typeid(*object).name());

    // Remove object name from mapping to prevent naming collision.
    if (!object->name().empty()) {
      RemoveNameMapping(object->name());
    }
    // Release now that the object has been removed from the table.
    object->Release();
  }

  return X_STATUS_SUCCESS;
}

std::vector<object_ref<XObject>> ObjectTable::GetAllObjects() {
  auto lock = global_critical_region_.Acquire();
  std::vector<object_ref<XObject>> results;

  for (uint32_t slot = 0; slot < table_capacity_; slot++) {
    auto& entry = table_[slot];
    if (entry.object && std::find(results.begin(), results.end(), entry.object) == results.end()) {
      entry.object->Retain();
      results.push_back(object_ref<XObject>(entry.object));
    }
  }

  return results;
}

void ObjectTable::PurgeAllObjects() {
  auto lock = global_critical_region_.Acquire();
  std::vector<XObject*> to_release;
  const bool lock_stripes = g_primary_object_table.load(std::memory_order_acquire) == this;
  if (lock_stripes) {
    for (auto& stripe : g_lookup_stripes) {
      stripe.mutex.lock();
    }
  }
  for (uint32_t slot = 0; slot < table_capacity_; slot++) {
    auto& entry = table_[slot];
    if (entry.object && !entry.object->is_host_object()) {
      entry.handle_ref_count = 0;
      to_release.push_back(entry.object);
      entry.object = nullptr;
    }
  }
  last_free_entry_ = 1;
  if (lock_stripes) {
    for (size_t i = kLookupStripes; i > 0; --i) {
      g_lookup_stripes[i - 1].mutex.unlock();
    }
  }
  for (XObject* obj : to_release) {
    obj->Release();
  }
}

ObjectTable::ObjectTableEntry* ObjectTable::LookupTable(X_HANDLE handle) {
  handle = TranslateHandle(handle);
  if (!handle) {
    return nullptr;
  }

  auto global_lock = global_critical_region_.Acquire();

  // Lower 2 bits are ignored.
  uint32_t slot = GetHandleSlot(handle);
  if (slot < table_capacity_) {
    return &table_[slot];
  }

  return nullptr;
}

// Generic lookup
template <>
object_ref<XObject> ObjectTable::LookupObject<XObject>(X_HANDLE handle) {
  auto object = ObjectTable::LookupObject(handle, false);
  auto result = object_ref<XObject>(reinterpret_cast<XObject*>(object));
  return result;
}

XObject* ObjectTable::LookupObject(X_HANDLE handle, bool already_locked) {
  handle = TranslateHandle(handle);
  if (!handle) {
    return nullptr;
  }

  XObject* object = nullptr;
  const uint32_t slot = GetHandleSlot(handle);
  if (!already_locked && g_primary_object_table.load(std::memory_order_acquire) == this) {
    std::lock_guard<std::mutex> stripe_lock(g_lookup_stripes[slot & (kLookupStripes - 1)].mutex);
    REX_SYS_COUNT(rex::syscount::kObjLookup, 1);
    if (slot < table_capacity_) {
      ObjectTableEntry& entry = table_[slot];
      if (entry.object) {
        object = entry.object;
        object->Retain();
      }
    }
    return object;
  }

  std::unique_lock<std::recursive_mutex> region;
  if (!already_locked) {
    region = AcquireGlobalSpin(global_critical_region_.mutex(), rex::syscount::kObjBlocked);
  }
  REX_SYS_COUNT(rex::syscount::kObjLookup, 1);

  // Verify slot.
  if (slot < table_capacity_) {
    ObjectTableEntry& entry = table_[slot];
    if (entry.object) {
      object = entry.object;
    }
  }

  // Retain the object pointer.
  if (object) {
    object->Retain();
  }

  return object;
}

void ObjectTable::GetObjectsByType(XObject::Type type, std::vector<object_ref<XObject>>* results) {
  auto global_lock = global_critical_region_.Acquire();
  for (uint32_t slot = 0; slot < table_capacity_; ++slot) {
    auto& entry = table_[slot];
    if (entry.object) {
      if (entry.object->type() == type) {
        entry.object->Retain();
        results->push_back(object_ref<XObject>(entry.object));
      }
    }
  }
}

X_HANDLE ObjectTable::TranslateHandle(X_HANDLE handle) {
  if (handle == 0xFFFFFFFF) {
    // CurrentProcess
    // assert_always();
    return 0;
  } else if (handle == 0xFFFFFFFE) {
    // CurrentThread
    return XThread::GetCurrentThreadHandle();
  } else {
    return handle;
  }
}

X_STATUS ObjectTable::AddNameMapping(const std::string_view name, X_HANDLE handle) {
  std::lock_guard<std::mutex> name_lock(name_mutex_);
  if (name_table_.count(string::string_key_case(name))) {
    return X_STATUS_OBJECT_NAME_COLLISION;
  }
  name_table_.insert({string::string_key_case::create(name), handle});
  return X_STATUS_SUCCESS;
}

void ObjectTable::RemoveNameMapping(const std::string_view name) {
  // Names are case-insensitive.
  std::lock_guard<std::mutex> name_lock(name_mutex_);
  auto it = name_table_.find(string::string_key_case(name));
  if (it != name_table_.end()) {
    name_table_.erase(it);
  }
}

X_STATUS ObjectTable::GetObjectByName(const std::string_view name, X_HANDLE* out_handle) {
  // Names are case-insensitive.
  // Look up handle under name lock only -- do NOT hold name_mutex_ while
  // acquiring global lock (RemoveHandle takes global -> name ordering).
  X_HANDLE handle;
  {
    std::lock_guard<std::mutex> name_lock(name_mutex_);
    auto it = name_table_.find(string::string_key_case(name));
    if (it == name_table_.end()) {
      *out_handle = X_INVALID_HANDLE_VALUE;
      return X_STATUS_OBJECT_NAME_NOT_FOUND;
    }
    handle = it->second;
  }
  *out_handle = handle;

  // Retain under global lock via normal LookupObject path.
  // The handle may have been removed between releasing name_mutex_ and
  // acquiring global lock -- LookupObject returns nullptr in that case.
  auto obj = LookupObject(handle, false);
  if (obj) {
    obj->RetainHandle();
    obj->Release();
  }

  return X_STATUS_SUCCESS;
}

bool ObjectTable::Save(stream::ByteStream* stream) {
  stream->Write<uint32_t>(table_capacity_);
  for (uint32_t i = 0; i < table_capacity_; i++) {
    auto& entry = table_[i];
    stream->Write<int32_t>(entry.handle_ref_count);
  }

  return true;
}

bool ObjectTable::Restore(stream::ByteStream* stream) {
  Resize(stream->Read<uint32_t>());
  for (uint32_t i = 0; i < table_capacity_; i++) {
    auto& entry = table_[i];
    // entry.object = nullptr;
    entry.handle_ref_count = stream->Read<int32_t>();
  }

  return true;
}

X_STATUS ObjectTable::RestoreHandle(X_HANDLE handle, XObject* object) {
  auto global_lock = global_critical_region_.Acquire();
  uint32_t slot = GetHandleSlot(handle);
  assert_true(table_capacity_ > slot);

  if (table_capacity_ > slot) {
    object->Retain();
    if (g_primary_object_table.load(std::memory_order_acquire) == this) {
      std::lock_guard<std::mutex> stripe_lock(g_lookup_stripes[slot & (kLookupStripes - 1)].mutex);
      auto& entry = table_[slot];
      entry.object = object;
    } else {
      auto& entry = table_[slot];
      entry.object = object;
    }
  }

  return X_STATUS_SUCCESS;
}

}  // namespace rex::system::util
