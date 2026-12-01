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

	// main thread, where everything of the body is read: a body back by now keeps its casters' lights (a caster holding one lights it as
	// the game means); otherwise each casting light still held is taken out of the scene, then let go
	void PutOut(const RE::NiPointer<RE::Character>& a_actor)
	{
		if (!a_actor || a_actor->Is3DLoaded()) {
			return;
		}
		auto* scene = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
		for (auto* caster : a_actor->GetActorRuntimeData().magicCasters) {
			if (caster && caster->light) {
				if (scene) {
					TakeOff(scene, caster->light);
					gCastOut.fetch_add(1, std::memory_order_relaxed);
				}
				caster->light.reset();
			}
		}
	}

	// a body that goes mid-cast (a summon running out, Disable, its cell unloading) leaves its caster's casting light in the scene, lighting
	// the ground where nobody is. Any thread: only whether a caster holds a light is looked at (pointer loads off an actor alive for its own
	// Set3D call, no reference taken); the actor is held and every read and change of its casters happens in one main-thread task
	void Left(RE::Character* a_actor) noexcept
	{
		try {
			const auto lit = [](const RE::ActorMagicCaster* a_caster) { return a_caster && a_caster->light; };
			if (gSaveLoading.load(std::memory_order_acquire) || !std::ranges::any_of(a_actor->GetActorRuntimeData().magicCasters, lit)) {
				return;
			}
			if (const auto* tasks = SKSE::GetTaskInterface()) {
				tasks->AddTask([actor = RE::NiPointer<RE::Character>(a_actor)]() { PutOut(actor); });
			}
		} catch (...) {
		}
	}

	// what a vtable slot holds before it is replaced: the game's own code (inside its exe's .text) or another plugin's hook (outside the
	// exe, chained to); a null, or anything else inside the exe, is no function this hook was written to wrap
	[[nodiscard]] bool SlotIsCode(std::uintptr_t a_target) noexcept
	{
		const auto& module = REL::Module::get();
		const auto  text = module.segment(REL::Segment::textx);
		if (a_target >= text.address() && a_target < text.address() + text.size()) {
			return true;
		}
		std::uintptr_t                              end = module.base();
		constexpr std::array<REL::Segment::Name, 8> kSegments{ REL::Segment::textx, REL::Segment::idata, REL::Segment::rdata, REL::Segment::data,
			REL::Segment::pdata, REL::Segment::tls, REL::Segment::textw, REL::Segment::gfids };
		for (const auto name : kSegments) {
			const auto segment = module.segment(name);
			end = (std::max)(end, segment.address() + segment.size());
		}
		return a_target != 0 && (a_target < module.base() || a_target >= end);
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
			const auto                      slot = *reinterpret_cast<const std::uintptr_t*>(character.address() + 0x6C * sizeof(std::uintptr_t));
			if (SlotIsCode(slot)) {
				Set3D::original = REL::Relocation<decltype(&Set3D::Thunk)>{ character.write_vfunc(0x6C, Set3D::Thunk) };
				SKSE::log::info("casting lights: watching every character's body leaving");
			} else {
				SKSE::log::warn("casting lights not watched: Character's Set3D slot holds no code this hook was written for ({:X})", slot);
			}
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
