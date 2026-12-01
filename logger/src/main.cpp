// Lingering Light Logger - SKSE plugin, an optional file for finding a light left on the floors
// Copyright (C) 2026 izzydoingit
// GPL-3.0-or-later; see LICENSE.
//
// The game takes a light out of the scene in places that leave it on the floors it lit, and the floors keep drawing it for as long
// as anything still holds it (the Floor Light Fix clears them there). This logs, to LingeringLightLogger.log, each light the scene drops
// while floors still list it and something besides the scene still holds it for half a second or more - its name, the node it hangs
// on, the reference and plugin it belongs to, where it is, its radius and color, how many surfaces listed it - with how long it stayed
// and the modules on the call stack that finally let it go (the mod that held it), or, at each save, the ones still held. It hooks the
// same two calls as the fix, after every plugin has loaded, so it sees each drop before the fix acts.
#include "PCH.h"

#include "FloorLightMath.h"
#include "RuntimeGuard.h"

#include <Windows.h>

namespace
{
	using Lights = RE::BSTArray<RE::NiPointer<RE::BSLight>>;
	using Clock = std::chrono::steady_clock;

	constexpr DWORD         kModuleOf = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
	constexpr std::size_t   kMaxWatched = 512;
	constexpr std::size_t   kTrampolineBytes = 2 * 14;
	constexpr std::uint32_t kSceneRef = 1;  // the reference the scene's own list holds while the erase runs

	// a light held this long after the scene dropped it is the one a player sees left on the floors; one let go sooner is not logged
	constexpr double kLeftOverSeconds = 0.5;

	// a light dropped while still held, until its destructor runs
	struct Watched
	{
		std::string       what;
		Clock::time_point dropped;
	};

	std::mutex                               gLock;
	std::unordered_map<const void*, Watched> gWatched;
	std::atomic<std::size_t>                 gWatchedCount{ 0 };
	std::atomic<std::uint64_t>               gLogged{ 0 };
	// held drops left unwatched while the list was full: said once until the next save, counted on the save line
	std::atomic<std::uint64_t> gUnwatched{ 0 };
	std::atomic<bool>          gFullSaid{ false };

	[[nodiscard]] std::string Name(const RE::NiAVObject* a_object)
	{
		return a_object && a_object->name.c_str() && *a_object->name.c_str() ? a_object->name.c_str() : "(no name)";
	}

	// the reference the light's node belongs to: the first node up its parents that carries one
	[[nodiscard]] RE::TESObjectREFR* Owner(const RE::NiAVObject* a_object)
	{
		for (auto* node = a_object; node; node = node->parent) {
			if (auto* ref = node->GetUserData()) {
				return ref;
			}
		}
		return nullptr;
	}

	[[nodiscard]] std::string Describe(RE::BSLight* a_light)
	{
		auto*       light = a_light->light.get();
		std::string text = std::format("light '{}'", Name(light));
		if (light && light->parent) {
			text += std::format(" on node '{}'", Name(light->parent));
		}
		if (auto* ref = light ? Owner(light) : nullptr) {
			const auto* base = ref->GetBaseObject();
			const auto* file = ref->GetFile(0);
			text += std::format(", owner {:08X} ({}){}", ref->GetFormID(), base ? base->GetName() : "", file ? std::format(" from {}", file->GetFilename()) : "");
		}
		if (light) {
			const auto& p = light->world.translate;
			const auto& data = light->GetLightRuntimeData();
			text += std::format(", at {:.0f} {:.0f} {:.0f}, radius {:.0f}, color {:.2f} {:.2f} {:.2f}", p.x, p.y, p.z, data.radius.x,
				data.diffuse.red, data.diffuse.green, data.diffuse.blue);
		}
		return text;
	}

	[[nodiscard]] std::uint32_t Surfaces(RE::BSLight* a_light)
	{
		std::uint32_t n = 0;
		for (auto it = a_light->geomList.begin(); it != a_light->geomList.end(); ++it) {
			++n;
		}
		return n;
	}

	// the modules on the call stack, nearest first, each once, the game's own exe and this plugin left out
	[[nodiscard]] std::string Modules()
	{
		std::array<void*, 24> frames{};
		const auto            n = ::RtlCaptureStackBackTrace(2, static_cast<DWORD>(frames.size()), frames.data(), nullptr);
		const HMODULE         exe = ::GetModuleHandleW(nullptr);
		static const int      anchor = 0;  // an address inside this plugin
		HMODULE               self = nullptr;
		::GetModuleHandleExW(kModuleOf, reinterpret_cast<LPCWSTR>(&anchor), &self);
		std::string text;
		HMODULE     last = nullptr;
		for (WORD i = 0; i < n; ++i) {
			HMODULE module = nullptr;
			if (!::GetModuleHandleExW(kModuleOf, static_cast<LPCWSTR>(frames[i]), &module) || !module || module == exe || module == self ||
				module == last) {
				continue;
			}
			last = module;
			std::array<char, MAX_PATH> path{};
			const auto                 len = ::GetModuleFileNameA(module, path.data(), static_cast<DWORD>(path.size()));
			std::string_view           name(path.data(), len);
			if (const auto slash = name.find_last_of("\\/"); slash != std::string_view::npos) {
				name.remove_prefix(slash + 1);
			}
			const auto offset = reinterpret_cast<std::uintptr_t>(frames[i]) - reinterpret_cast<std::uintptr_t>(module);
			text += std::format("{}{}+{:X}", text.empty() ? "" : " > ", name, offset);
		}
		return text.empty() ? "only the game's own code" : text;
	}

	// the lights the erase is about to take: one left on floors and still held is logged and watched until it is let go
	void Look(Lights* a_array, std::uint32_t a_index, std::uint32_t a_count, const char* a_site) noexcept
	{
		try {
			if (!a_array) {
				return;
			}
			const auto [first, last] = FloorLightMath::ErasedRange(a_index, a_count, a_array->size());
			for (auto i = first; i < last; ++i) {
				auto* light = (*a_array)[i].get();
				if (!light) {
					continue;
				}
				if (light->geomList.empty() || light->GetRefCount() <= kSceneRef) {
					// a light given back to the scene after an earlier held drop, now dropped with nothing holding it: its old watch is stale
					if (gWatchedCount.load(std::memory_order_acquire) != 0) {
						std::scoped_lock lock{ gLock };
						if (gWatched.erase(light) != 0) {
							gWatchedCount.store(gWatched.size(), std::memory_order_release);
						}
					}
					continue;
				}
				const auto       what = std::format("{} (dropped at {} while {} surface(s) listed it)", Describe(light), a_site, Surfaces(light));
				std::scoped_lock lock{ gLock };
				if (gWatched.size() < kMaxWatched || gWatched.contains(light)) {
					gWatched.insert_or_assign(light, Watched{ what, Clock::now() });
					gWatchedCount.store(gWatched.size(), std::memory_order_release);
				} else {
					gUnwatched.fetch_add(1, std::memory_order_relaxed);
					if (!gFullSaid.exchange(true)) {
						SKSE::log::warn("{} held lights are watched already: further ones are not, until some are let go - {}", kMaxWatched, what);
					}
				}
			}
		} catch (...) {
		}
	}

	template <std::size_t N>
	struct Erase
	{
		static void Thunk(Lights* a_array, std::uint32_t a_index, std::uint32_t a_count)
		{
			Look(a_array, a_index, a_count, N == 0 ? "the per-light pass" : "the RemoveLight queue drain");
			original(a_array, a_index, a_count);
		}
		static inline REL::Relocation<decltype(&Thunk)> original{};
	};

	// a watched light's last holder lets go: how long it stayed after the drop, and who let go
	void Released(const void* a_light) noexcept
	{
		try {
			std::optional<Watched> found;
			{
				std::scoped_lock lock{ gLock };
				if (const auto it = gWatched.find(a_light); it != gWatched.end()) {
					found = std::move(it->second);
					gWatched.erase(it);
					gWatchedCount.store(gWatched.size(), std::memory_order_release);
				}
			}
			if (found) {
				const auto stayed = std::chrono::duration<double>(Clock::now() - found->dropped).count();
				if (stayed >= kLeftOverSeconds) {
					SKSE::log::info("LEFT OVER {:.1f} s, then let go by: {} - {}", stayed, Modules(), found->what);
					gLogged.fetch_add(1, std::memory_order_relaxed);
				}
			}
		} catch (...) {
		}
	}

	// one destructor hook per light class (vtable slot 0, the deleting destructor)
	template <std::size_t N>
	struct Destroy
	{
		static void* Thunk(RE::BSLight* a_this, std::uint32_t a_flags)
		{
			// every light the game destroys passes here: one relaxed read while nothing is watched
			if (gWatchedCount.load(std::memory_order_relaxed) != 0) {
				Released(a_this);
			}
			return original(a_this, a_flags);
		}
		static inline REL::Relocation<decltype(&Thunk)> original{};
	};

	template <std::size_t N>
	void HookDestructor(const REL::VariantID& a_vtable)
	{
		REL::Relocation<std::uintptr_t> vtable{ a_vtable };
		Destroy<N>::original = REL::Relocation<decltype(&Destroy<N>::Thunk)>{ vtable.write_vfunc(0, Destroy<N>::Thunk) };
	}

	[[nodiscard]] std::array<std::uint8_t, 5> ReadCall(std::uintptr_t a_site) noexcept
	{
		std::array<std::uint8_t, 5> bytes{};
		std::memcpy(bytes.data(), reinterpret_cast<const void*>(a_site), bytes.size());
		return bytes;
	}

	template <std::size_t N>
	[[nodiscard]] bool HookSite(std::uintptr_t a_site, std::uintptr_t a_erase, const REL::Segment& a_text, const char* a_name)
	{
		const auto target = FloorLightMath::CallTarget(ReadCall(a_site), a_site);
		const auto state = FloorLightMath::Judge(target, a_erase, a_text.address(), a_text.address() + a_text.size());
		if (state == FloorLightMath::Site::kLeave) {
			SKSE::log::warn("not watching {}: it does not hold the call onto the erase", a_name);
			return false;
		}
		Erase<N>::original = REL::Relocation<decltype(&Erase<N>::Thunk)>{ *target };
		static_cast<void>(SKSE::GetTrampoline().write_call<5>(a_site, Erase<N>::Thunk));
		SKSE::log::info("watching {}{}", a_name, state == FloorLightMath::Site::kChain ? " (in front of the Floor Light Fix or another plugin there)" : "");
		return true;
	}

	// after every plugin's own load, so this sits in front of any fix already on these calls and sees each drop before it acts
	void Install() noexcept
	{
		try {
			const auto game = REL::Module::get().version();
			if (REL::Module::IsVR() || !FloorLightMath::SitesRead(game[0], game[1], game[2])) {
				SKSE::log::info("not watching: the call sites were read in Skyrim 1.5.97, 1.6.1170 and 1.7.104, and this game is {}", game.string("."));
				return;
			}
			const auto erase = REL::Relocation<std::uintptr_t>{ RELOCATION_ID(99773, 106419) }.address();
			const auto text = REL::Module::get().segment(REL::Segment::textx);
			if (REL::Module::IsAE()) {
				static_cast<void>(HookSite<0>(REL::Relocation<std::uintptr_t>{ REL::ID(106335), FloorLightMath::Game1170::kPassCall }.address(), erase, text, "the per-light pass"));
			}
			static_cast<void>(HookSite<1>(
				REL::Relocation<std::uintptr_t>{ RELOCATION_ID(99699, 106333), REL::VariantOffset(FloorLightMath::Game1597::kDrainCall, FloorLightMath::Game1170::kDrainCall, 0x0) }.address(), erase, text,
				"the RemoveLight queue drain"));
			HookDestructor<0>(RE::VTABLE_BSLight[0]);
			HookDestructor<1>(RE::VTABLE_BSShadowLight[0]);
			HookDestructor<2>(RE::VTABLE_BSShadowDirectionalLight[0]);
			HookDestructor<3>(RE::VTABLE_BSShadowFrustumLight[0]);
			HookDestructor<4>(RE::VTABLE_BSShadowParabolicLight[0]);
			std::array<wchar_t, 8> mark{};
			const bool             fix = ::GetEnvironmentVariableW(L"FLOOR_LIGHT_FIX_INSTALLED", mark.data(), static_cast<DWORD>(mark.size())) != 0;
			SKSE::log::info("Floor light fix in this game (Lingering Light Fix or a mod of ours carrying it): {}", fix ? "yes - the surfaces of each light logged here are cleared at the drop" : "no - each light logged here stays on its surfaces until it is let go");
		} catch (...) {
			try {
				SKSE::log::error("the install stopped on an exception (low memory?)");
			} catch (...) {
			}
		}
	}

	void OnMessage(SKSE::MessagingInterface::Message* a_message) noexcept
	{
		try {
			if (!a_message) {
				return;
			}
			if (a_message->type == SKSE::MessagingInterface::kPostLoad) {
				Install();
			} else if (a_message->type == SKSE::MessagingInterface::kSaveGame) {
				// a holder that never lets go never reaches the destructor's line: each such light is named at the save
				std::vector<std::string> held;
				const auto               now = Clock::now();
				{
					std::scoped_lock lock{ gLock };
					for (const auto& [light, watched] : gWatched) {
						const auto stayed = std::chrono::duration<double>(now - watched.dropped).count();
						if (stayed >= kLeftOverSeconds) {
							held.push_back(std::format("STILL HELD {:.0f} s after the drop: {}", stayed, watched.what));
						}
					}
				}
				for (const auto& line : held) {
					SKSE::log::info("{}", line);
				}
				SKSE::log::info("saved: {} left-over light(s) let go since the last save, {} still held now, {} held drop(s) not watched (the list was full)",
					gLogged.exchange(0), held.size(), gUnwatched.exchange(0));
				gFullSaid.store(false);
			}
		} catch (...) {
		}
	}
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
	try {
		SKSE::InitInfo info{};
		info.trampoline = true;
		info.trampolineSize = kTrampolineBytes;
		SKSE::Init(a_skse, info);
		if (!RuntimeGuard::RightGame("Lingering Light Logger", "Lingering Light Logger", "")) {
			return true;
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
