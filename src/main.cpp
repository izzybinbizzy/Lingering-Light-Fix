// Lingering Light Fix - SKSE plugin
// Copyright (C) 2026 izzydoingit
// GPL-3.0-or-later; see LICENSE.
//
// The plugin: the Floor Light Fix module (FloorLightFix.h - what it does and why), and a casting light left up when its caster's
// body goes (below). At each save one log line with how many lights each took out since the last one.
#include "PCH.h"

#include "FloorLightFix.h"
#include "FloorLightMath.h"
#include "RuntimeGuard.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace
{
	using Light = RE::NiPointer<RE::BSLight>;

	// between a save's pre-load and its post-load: the old world's casting lights go with that world, so none is held past the load
	std::atomic<bool>          gSaveLoading{ false };
	std::atomic<std::uint64_t> gCastOut{ 0 };

	// the light out of the scene by its NiLight, the engine's own removal (a light Open Shaders' Promote made a shadow caster stays when
	// removed by its BSLight); one still in the add queue, which the lookup by NiLight does not search, goes by its BSLight
	void TakeOff(RE::ShadowSceneNode* a_scene, const Light& a_light)
	{
		bool queued = false;
		{
			auto&                     data = a_scene->GetRuntimeData();
			const RE::BSSpinLockGuard guard(data.lightQueueLock);
			queued = std::ranges::any_of(data.lightQueueAdd, [&](const Light& a_one) { return a_one.get() == a_light.get(); });
		}
		if (auto* light = a_light->light.get(); light && !queued) {
			a_scene->RemoveLight(light);
		} else {
			a_scene->RemoveLight(a_light);
		}
	}

	// main thread: a body back before this ran with a caster holding the light again keeps it; otherwise out of the scene, then let go
	void PutOut(RE::FormID a_id, const Light& a_light)
	{
		auto*      actor = RE::TESForm::LookupByID<RE::Actor>(a_id);
		const auto held = [&](const RE::ActorMagicCaster* a_caster) { return a_caster && a_caster->light.get() == a_light.get(); };
		if (actor && actor->Is3DLoaded() && std::ranges::any_of(actor->GetActorRuntimeData().magicCasters, held)) {
			return;
		}
		if (auto* scene = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0]) {
			TakeOff(scene, a_light);
			gCastOut.fetch_add(1, std::memory_order_relaxed);
		}
		if (actor) {
			for (auto* caster : actor->GetActorRuntimeData().magicCasters) {
				if (held(caster)) {
					caster->light.reset();
				}
			}
		}
	}

	// a body that goes mid-cast (a summon running out, Disable, its cell unloading) leaves its caster's casting light in the scene, lighting
	// the ground where nobody is. Any thread: the caster slots are read straight off the actor, the work goes to one main-thread task
	void Left(RE::Character* a_actor) noexcept
	{
		try {
			std::array<Light, 4> up{};
			std::size_t          count = 0;
			for (auto* caster : a_actor->GetActorRuntimeData().magicCasters) {
				if (caster && caster->light && count < up.size()) {
					up[count++] = caster->light;
				}
			}
			if (count == 0 || gSaveLoading.load(std::memory_order_acquire)) {
				return;
			}
			if (const auto* tasks = SKSE::GetTaskInterface()) {
				tasks->AddTask([id = a_actor->GetFormID(), up, count]() {
					for (std::size_t i = 0; i < count; ++i) {
						PutOut(id, up[i]);
					}
				});
			}
		} catch (...) {
		}
	}

	// a character's 3D let go: Disable, a cell's unload and a replaced body come through this slot (the plugin framework section 7a)
	struct Set3D
	{
		static void Thunk(RE::Character* a_this, RE::NiAVObject* a_object, bool a_queue3DTasks)
		{
			original(a_this, a_object, a_queue3DTasks);
			if (!a_object && a_this) {
				Left(a_this);
			}
		}
		static inline REL::Relocation<decltype(&Thunk)> original{};
	};

	void OnMessage(SKSE::MessagingInterface::Message* a_message) noexcept
	{
		try {
			if (!a_message) {
				return;
			}
			switch (a_message->type) {
			case SKSE::MessagingInterface::kPreLoadGame:
				gSaveLoading.store(true, std::memory_order_release);
				break;
			case SKSE::MessagingInterface::kPostLoadGame:
				gSaveLoading.store(false, std::memory_order_release);
				break;
			case SKSE::MessagingInterface::kSaveGame:
				if (FloorLightFix::Installed()) {
					SKSE::log::info("saved: {} light(s) taken off the floors, {} casting light(s) put out since the last save",
						FloorLightFix::TakeCleared(), gCastOut.exchange(0));
				} else {
					// the floor fix went in from another copy, or not at all: a 0 here would read as a fix that did nothing
					SKSE::log::info("saved: {} casting light(s) put out since the last save (the floor fix is not in from this plugin)",
						gCastOut.exchange(0));
				}
				break;
			default:
				break;
			}
		} catch (...) {
		}
	}
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
	// nothing may leave the plugin into the game: the log's own setup or a log line can throw (a locked log file, low memory)
	try {
		SKSE::InitInfo info{};
		info.trampoline = true;
		info.trampolineSize = FloorLightFix::kTrampolineBytes;
		SKSE::Init(a_skse, info);
		// the wrong game: loaded but idle (a false here adds SKSE's own "exit game?" box over the guard's)
		if (!RuntimeGuard::RightGame("Lingering Light Fix", "Lingering Light Fix", "")) {
			return true;
		}
		FloorLightFix::Install();
		// the casting-light hook only on the builds whose code was read, as the erase hooks: on any other build the plugin changes
		// nothing and makes no Address Library lookup
		if (const auto game = REL::Module::get().version(); FloorLightMath::SitesRead(game[0], game[1], game[2])) {
			REL::Relocation<std::uintptr_t> character{ RE::VTABLE_Character[0] };
			Set3D::original = REL::Relocation<decltype(&Set3D::Thunk)>{ character.write_vfunc(0x6C, Set3D::Thunk) };
			SKSE::log::info("casting lights: watching every character's body leaving");
		} else {
			SKSE::log::info("casting lights not watched: Skyrim 1.5.97, 1.6.1170 and 1.7.104 were read, and this game is {}", game.string("."));
		}
		if (const auto* messaging = SKSE::GetMessagingInterface()) {
			static_cast<void>(messaging->RegisterListener(OnMessage));
		}
	} catch (...) {
		try {
			SKSE::log::error("the plugin's load stopped on an exception (low memory?)");
		} catch (...) {
		}
	}
	return true;
}
