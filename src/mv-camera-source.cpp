/*
obs-multireplay — broadcast-style instant replay for OBS Studio
Copyright (C) 2026 obs-multireplay contributors
SPDX-License-Identifier: GPL-2.0-or-later

See mv-camera-source.hpp.
*/

#include <obs-module.h> // MUST precede plugin-support.h (MSVC C2375)

#include "mv-camera-source.hpp"
#include "plugin-support.h"

#include <graphics/graphics.h>

#include <memory>
#include <string>

namespace multireplay {

namespace {

struct MvCameraInstance {
	obs_source_t *self = nullptr;
	std::mutex stateMutex;
	std::atomic<int> cam0{0};
	bool showing = false;
	// Cached non-zero fallback dimensions so OBS scene item bounding boxes
	// never collapse to 0x0 during switches or when target is unavailable.
	std::atomic<uint32_t> cachedW{1920};
	std::atomic<uint32_t> cachedH{1080};
};

// Re-entrancy masks per thread: guard both video_render and get_width/height
// against circular scene references (e.g. a scene containing an MV Cam source
// that somehow points back to that same scene).
thread_local uint32_t g_renderActiveMask = 0;
thread_local uint32_t g_dimActiveMask = 0;

struct MaskGuard {
	uint32_t &mask;
	uint32_t bit;
	MaskGuard(uint32_t &m, uint32_t b) : mask(m), bit(b) { mask |= bit; }
	~MaskGuard() { mask &= ~bit; }
};

void seedDimensionsFromVideoInfo(MvCameraInstance *inst)
{
	struct obs_video_info ovi = {};
	CachedDimensions dims;
	if (obs_get_video_info(&ovi))
		dims.seed(ovi.base_width, ovi.base_height);
	inst->cachedW.store(dims.width, std::memory_order_relaxed);
	inst->cachedH.store(dims.height, std::memory_order_relaxed);
}

const char *mvGetName(void *)
{
	return obs_module_text("Source.MvCamera");
}

void mvGetDefaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, kMvCameraSettingKey, 1);
}

obs_properties_t *mvGetProperties(void *)
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *camList = obs_properties_add_list(
		props, kMvCameraSettingKey,
		obs_module_text("Source.MvCameraIndex"), OBS_COMBO_TYPE_LIST,
		OBS_COMBO_FORMAT_INT);

	const Config cfg = ReplayCore::instance().getConfig();
	for (int i = 0; i < kMaxCameras; i++) {
		const std::string &dn = cfg.cameras[i].displayName;
		const std::string label =
			std::to_string(i + 1) + " - " +
			(dn.empty() ? ("Cam " + std::to_string(i + 1)) : dn);
		obs_property_list_add_int(camList, label.c_str(), i + 1);
	}
	return props;
}

void *mvCreate(obs_data_t *settings, obs_source_t *source)
{
	auto *inst = new MvCameraInstance();
	inst->self = source;
	const int cam1 =
		static_cast<int>(obs_data_get_int(settings, kMvCameraSettingKey));
	const int cam0 = cameraIndex0From1(cam1);
	inst->cam0.store(cam0, std::memory_order_relaxed);
	seedDimensionsFromVideoInfo(inst);
	MvCameraManager::instance().onInstanceCreated(cam0);
	return inst;
}

void mvDestroy(void *data)
{
	auto *inst = static_cast<MvCameraInstance *>(data);
	if (!inst)
		return;
	int cam0 = 0;
	bool wasShowing = false;
	{
		std::lock_guard<std::mutex> lk(inst->stateMutex);
		cam0 = inst->cam0.load(std::memory_order_relaxed);
		wasShowing = inst->showing;
		inst->showing = false;
	}
	MvCameraManager::instance().onInstanceDestroyed(cam0, wasShowing);
	delete inst;
}

void mvUpdate(void *data, obs_data_t *settings)
{
	auto *inst = static_cast<MvCameraInstance *>(data);
	if (!inst)
		return;
	const int cam1 =
		static_cast<int>(obs_data_get_int(settings, kMvCameraSettingKey));
	const int newCam0 = cameraIndex0From1(cam1);
	int oldCam0 = 0;
	bool isShowing = false;
	{
		std::lock_guard<std::mutex> lk(inst->stateMutex);
		oldCam0 = inst->cam0.load(std::memory_order_relaxed);
		if (oldCam0 == newCam0)
			return;
		inst->cam0.store(newCam0, std::memory_order_relaxed);
		isShowing = inst->showing;
	}
	MvCameraManager::instance().onInstanceCameraChanged(oldCam0, newCam0,
							    isShowing);
}

void mvShow(void *data)
{
	auto *inst = static_cast<MvCameraInstance *>(data);
	if (!inst)
		return;
	int cam0 = 0;
	{
		std::lock_guard<std::mutex> lk(inst->stateMutex);
		if (inst->showing)
			return;
		inst->showing = true;
		cam0 = inst->cam0.load(std::memory_order_relaxed);
	}
	MvCameraManager::instance().onInstanceShown(cam0);
}

void mvHide(void *data)
{
	auto *inst = static_cast<MvCameraInstance *>(data);
	if (!inst)
		return;
	int cam0 = 0;
	{
		std::lock_guard<std::mutex> lk(inst->stateMutex);
		if (!inst->showing)
			return;
		inst->showing = false;
		cam0 = inst->cam0.load(std::memory_order_relaxed);
	}
	MvCameraManager::instance().onInstanceHidden(cam0);
}

std::pair<uint32_t, uint32_t> resolveTargetDimensions(MvCameraInstance *inst)
{
	CachedDimensions dims;
	dims.seed(inst->cachedW.load(std::memory_order_relaxed),
		  inst->cachedH.load(std::memory_order_relaxed));

	const int cam0 = inst->cam0.load(std::memory_order_relaxed);
	const uint32_t bit = 1u << (static_cast<uint32_t>(cam0) & 7u);
	if (g_dimActiveMask & bit)
		return {dims.width, dims.height};

	obs_source_t *target =
		MvCameraManager::instance().acquirePublishedTarget(cam0);
	if (!target || target == inst->self) {
		if (target)
			obs_source_release(target);
		return {dims.width, dims.height};
	}

	uint32_t tw = 0;
	uint32_t th = 0;
	{
		MaskGuard guard(g_dimActiveMask, bit);
		tw = obs_source_get_width(target);
		th = obs_source_get_height(target);
	}
	obs_source_release(target);

	const auto resolved = dims.resolve(tw, th);
	if (tw > 0 && th > 0) {
		inst->cachedW.store(resolved.first, std::memory_order_relaxed);
		inst->cachedH.store(resolved.second, std::memory_order_relaxed);
	}
	return resolved;
}

uint32_t mvGetWidth(void *data)
{
	auto *inst = static_cast<MvCameraInstance *>(data);
	if (!inst)
		return 1920;
	return resolveTargetDimensions(inst).first;
}

uint32_t mvGetHeight(void *data)
{
	auto *inst = static_cast<MvCameraInstance *>(data);
	if (!inst)
		return 1080;
	return resolveTargetDimensions(inst).second;
}

void mvVideoRender(void *data, gs_effect_t *)
{
	auto *inst = static_cast<MvCameraInstance *>(data);
	if (!inst)
		return;

	const int cam0 = inst->cam0.load(std::memory_order_relaxed);
	const uint32_t bit = 1u << (static_cast<uint32_t>(cam0) & 7u);
	if (g_renderActiveMask & bit)
		return;

	obs_source_t *target =
		MvCameraManager::instance().acquirePublishedTarget(cam0);
	if (!target || target == inst->self) {
		if (target)
			obs_source_release(target);
		return;
	}

	{
		MaskGuard guard(g_renderActiveMask, bit);
		const uint32_t tw = obs_source_get_width(target);
		const uint32_t th = obs_source_get_height(target);
		if (tw > 0 && th > 0) {
			inst->cachedW.store(tw, std::memory_order_relaxed);
			inst->cachedH.store(th, std::memory_order_relaxed);
			obs_source_video_render(target);
		}
	}
	obs_source_release(target);
}

} // namespace

MvCameraManager &MvCameraManager::instance()
{
	static MvCameraManager mgr;
	return mgr;
}

void MvCameraManager::load()
{
	static bool registered = false;
	if (registered)
		return;

	struct obs_source_info info = {};
	info.id = kMvCameraSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	// Video-only custom draw (deliberately no OBS_SOURCE_AUDIO so 8 MV cams
	// never flood the OBS audio mixer).
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW;
	info.get_name = mvGetName;
	info.create = mvCreate;
	info.destroy = mvDestroy;
	info.update = mvUpdate;
	info.get_defaults = mvGetDefaults;
	info.get_properties = mvGetProperties;
	info.get_width = mvGetWidth;
	info.get_height = mvGetHeight;
	info.video_render = mvVideoRender;
	info.show = mvShow;
	info.hide = mvHide;
	info.icon_type = OBS_ICON_TYPE_CAMERA;
	obs_register_source(&info);

	registered = true;
	obs_log(LOG_INFO, "[mv-cam] source type registered (%s)",
		kMvCameraSourceId);
}

void MvCameraManager::unload()
{
	releaseAllSources();
}

void MvCameraManager::ensureSourcesForConfig(const Config &cfg)
{
	for (int i = 0; i < kMaxCameras; i++) {
		if (cfg.cameras[i].sourceName.empty()) {
			obs_source_t *prev = nullptr;
			{
				std::lock_guard<std::mutex> lk(managedMutex_);
				prev = managedSources_[i];
				managedSources_[i] = nullptr;
			}
			if (prev)
				obs_source_release(prev);
			continue;
		}

		const std::string name = mvCameraSourceName(i);
		// Look up BEFORE dropping our held ref so an unplaced source is
		// kept alive across the adoption swap (same rule as
		// ReplayChannel::ensureSource).
		obs_source_t *existing = obs_get_source_by_name(name.c_str());
		if (!existing) {
			obs_data_t *settings = obs_data_create();
			obs_data_set_int(settings, kMvCameraSettingKey, i + 1);
			existing = obs_source_create(kMvCameraSourceId,
						     name.c_str(), settings,
						     nullptr);
			obs_data_release(settings);
			if (existing) {
				obs_log(LOG_INFO,
					"[mv-cam] created OBS input '%s' (cam %d)",
					name.c_str(), i + 1);
			} else {
				obs_log(LOG_ERROR,
					"[mv-cam] could not create '%s'",
					name.c_str());
			}
		}

		obs_source_t *prev = nullptr;
		{
			std::lock_guard<std::mutex> lk(managedMutex_);
			prev = managedSources_[i];
			managedSources_[i] = existing;
		}
		if (prev)
			obs_source_release(prev);
	}
}

void MvCameraManager::ensureSourcesForConfigAsync(const Config &cfg)
{
	if (!sceneCollectionReady_.load())
		return;
	if (obs_in_task_thread(OBS_TASK_UI)) {
		ensureSourcesForConfig(cfg);
		return;
	}
	auto *copy = new Config(cfg);
	obs_queue_task(
		OBS_TASK_UI,
		[](void *param) {
			std::unique_ptr<Config> c(static_cast<Config *>(param));
			if (MvCameraManager::instance().sceneCollectionReady())
				MvCameraManager::instance()
					.ensureSourcesForConfig(*c);
		},
		copy, false);
}

void MvCameraManager::setPublishedTarget(int cam0, obs_source_t *targetOwnedRef)
{
	if (cam0 < 0 || cam0 >= kMaxCameras) {
		if (targetOwnedRef)
			obs_source_release(targetOwnedRef);
		return;
	}
	obs_source_t *prev = nullptr;
	{
		std::lock_guard<std::mutex> lk(targetMutex_);
		prev = publishedTargets_[cam0];
		publishedTargets_[cam0] = targetOwnedRef;
	}
	// Released outside targetMutex_: the last release can enter the
	// graphics context while the graphics thread wants targetMutex_.
	if (prev)
		obs_source_release(prev);
}

obs_source_t *MvCameraManager::acquirePublishedTarget(int cam0) const
{
	if (cam0 < 0 || cam0 >= kMaxCameras)
		return nullptr;
	std::lock_guard<std::mutex> lk(targetMutex_);
	return publishedTargets_[cam0]
		       ? obs_source_get_ref(publishedTargets_[cam0])
		       : nullptr;
}

void MvCameraManager::clearPublishedTargets()
{
	std::array<obs_source_t *, kMaxCameras> dying{};
	{
		std::lock_guard<std::mutex> lk(targetMutex_);
		dying = publishedTargets_;
		publishedTargets_.fill(nullptr);
	}
	for (obs_source_t *s : dying)
		if (s)
			obs_source_release(s);
}

void MvCameraManager::releaseAllSources()
{
	sceneCollectionReady_.store(false);
	clearPublishedTargets();

	std::array<obs_source_t *, kMaxCameras> dyingManaged{};
	{
		std::lock_guard<std::mutex> lk(managedMutex_);
		dyingManaged = managedSources_;
		managedSources_.fill(nullptr);
	}
	int released = 0;
	for (obs_source_t *s : dyingManaged) {
		if (s) {
			obs_source_release(s);
			released++;
		}
	}
	if (released > 0)
		obs_log(LOG_INFO,
			"[mv-cam] released %d MV camera source(s) before OBS "
			"cleared scene data",
			released);
}

bool MvCameraManager::hasActiveSource(int cam0) const
{
	if (cam0 < 0 || cam0 >= kMaxCameras)
		return false;
	return instanceCount_[cam0].load(std::memory_order_relaxed) > 0 ||
	       showingCount_[cam0].load(std::memory_order_relaxed) > 0;
}

std::array<bool, kMaxCameras> MvCameraManager::activeSourceMask() const
{
	std::array<bool, kMaxCameras> mask{};
	for (int i = 0; i < kMaxCameras; i++)
		mask[i] = hasActiveSource(i);
	return mask;
}

int MvCameraManager::heldTargetRefs() const
{
	int n = 0;
	std::lock_guard<std::mutex> lk(targetMutex_);
	for (obs_source_t *s : publishedTargets_)
		n += s ? 1 : 0;
	return n;
}

int MvCameraManager::heldManagedRefs() const
{
	int n = 0;
	std::lock_guard<std::mutex> lk(managedMutex_);
	for (obs_source_t *s : managedSources_)
		n += s ? 1 : 0;
	return n;
}

void MvCameraManager::onInstanceCreated(int cam0)
{
	if (cam0 >= 0 && cam0 < kMaxCameras)
		instanceCount_[cam0].fetch_add(1, std::memory_order_relaxed);
}

void MvCameraManager::onInstanceDestroyed(int cam0, bool wasShowing)
{
	if (cam0 >= 0 && cam0 < kMaxCameras) {
		if (wasShowing)
			showingCount_[cam0].fetch_sub(1,
						      std::memory_order_relaxed);
		instanceCount_[cam0].fetch_sub(1, std::memory_order_relaxed);
	}
}

void MvCameraManager::onInstanceCameraChanged(int oldCam0, int newCam0,
					      bool isShowing)
{
	if (oldCam0 == newCam0)
		return;
	if (oldCam0 >= 0 && oldCam0 < kMaxCameras) {
		if (isShowing)
			showingCount_[oldCam0].fetch_sub(
				1, std::memory_order_relaxed);
		instanceCount_[oldCam0].fetch_sub(1, std::memory_order_relaxed);
	}
	if (newCam0 >= 0 && newCam0 < kMaxCameras) {
		instanceCount_[newCam0].fetch_add(1, std::memory_order_relaxed);
		if (isShowing)
			showingCount_[newCam0].fetch_add(
				1, std::memory_order_relaxed);
	}
}

void MvCameraManager::onInstanceShown(int cam0)
{
	if (cam0 >= 0 && cam0 < kMaxCameras)
		showingCount_[cam0].fetch_add(1, std::memory_order_relaxed);
}

void MvCameraManager::onInstanceHidden(int cam0)
{
	if (cam0 >= 0 && cam0 < kMaxCameras)
		showingCount_[cam0].fetch_sub(1, std::memory_order_relaxed);
}

} // namespace multireplay
