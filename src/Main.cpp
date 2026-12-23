#include "PCH.h"

// Follower Barter, by tonycubed2.
//
// In the Barter menu a row of buttons ("You", then each follower by name) sits at the top of the screen.
// Click a follower and the "your side" list shows that follower's items instead of yours; sell them as usual.
// With Nether's Follower Framework, a follower's NFF Extra Storage and outfit satchel get their own buttons
// ("<name>'s storage", "<name>'s satchel") when they hold items. Custom followers with their own storage chest
// (Auri from Song of the Green) get a "<name>'s storage" button the same way.
// The item goes from the follower straight to the merchant, the gold goes to you. Click "You" to go back.
// Controller (5): hold the chosen button (View/Back by default) and press the D-pad left or right to go to the
// previous or next button of the row. While that button is held the D-pad's left and right are kept from the
// menu, so they only switch; everything else works as always.
//
// Works on Skyrim SE 1.5.97 and AE 1.6.x (Steam and GOG): each version finds its own hook sites at startup
// (see "finding the hook sites" below). Not for Skyrim VR.
//
// How it works (checked in the 1.6.1170 game code, see README.txt):
//  - The Barter menu fills its "your side" list from the player's inventory in one place (BarterMenu full
//    list build, ID 50959). While a follower is chosen, that one call is given the follower's inventory.
//    Everything else stays the game's own code: prices, Speech, merchant gold, which items this merchant
//    buys, the stolen-item rule (a merchant who is not a fence still refuses stolen items).
//  - The game puts items not owned by the player on the merchant's tab (filter flag shifted 10 bits); for the
//    chosen follower's items that shift is undone so they show on the sell side.
//  - Selling: the game always takes the sold item from the player (ItemSelect handler, AE ID 50951). While a
//    follower is chosen, that one RemoveItem call is made on the follower instead. Gold, Speech skill gain
//    and sounds are untouched, so they still go to the player.
//  - Items the follower is wearing or holding are left off the list. Quest items are already left off by
//    the game.
// No items are ever moved to the player, so nothing has to be put back and nothing is lost in a crash.
//
// Log: Documents\My Games\Skyrim Special Edition\SKSE\FollowerBarter.log
// INI: Data\SKSE\Plugins\FollowerBarter.ini

#include <Windows.h>

#include "SKSEMenuFramework.h"

SKSEPluginInfo(
	.Version = REL::Version{ 5, 0, 0, 0 },
	.Name = "FollowerBarter"sv,
	.Author = "tonycubed2"sv,
	.StructCompatibility = SKSE::StructCompatibility::Independent,
	.RuntimeCompatibility = SKSE::VersionIndependence::AddressLibrary)

namespace logger = SKSE::log;

namespace
{
	constexpr auto kIniPath = L"Data/SKSE/Plugins/FollowerBarter.ini";
	constexpr const char* kBarName = "FollowerBarterBar";
	constexpr const char* kBarPath = "_root.FollowerBarterBar";

	// ---------------- settings ----------------

	struct Settings
	{
		bool  enabled{ true };
		float barY{ 0.03f };   // top of the bar, as a share of the screen height
		float barX{ 0.0f };    // sideways offset from the centre, as a share of the screen width
		int   textSize{ 20 };
		bool  logSales{ true };
		bool  nffStorage{ true };  // extra buttons for Nether's Follower Framework storage / satchel
		bool  pad{ true };         // (5) controller: hold padHold + D-pad left/right switches between the buttons
		int   padHold{ 0 };        // index in kPadButtons
	};
	// Buttons free in the Barter menu (the item menus' controlmap uses A, B, X, Y, the D-pad, both sticks, R3 and the
	// triggers; LB/RB only in the console). Gamepad button IDs as the game's controlmap.txt gives them.
	struct PadButton
	{
		const char*   name;
		std::uint32_t id;
	};
	constexpr PadButton kPadButtons[] = { { "View / Back", 0x0020 }, { "LB (left bumper)", 0x0100 }, { "RB (right bumper)", 0x0200 },
		{ "Left stick click (L3)", 0x0040 }, { "Menu / Start", 0x0010 } };
	constexpr std::uint32_t kPadLeft = 0x0004, kPadRight = 0x0008;
	Settings g_set;

	float ReadFloat(const wchar_t* a_key, float a_default)
	{
		wchar_t buf[64]{};
		GetPrivateProfileStringW(L"General", a_key, std::to_wstring(a_default).c_str(), buf, 64, kIniPath);
		try {
			return std::stof(buf);
		} catch (...) {
			return a_default;
		}
	}

	void LoadSettings()
	{
		g_set.enabled = GetPrivateProfileIntW(L"General", L"bEnabled", 1, kIniPath) != 0;
		g_set.barY = std::clamp(ReadFloat(L"fBarY", 0.03f), 0.0f, 0.95f);
		g_set.barX = std::clamp(ReadFloat(L"fBarX", 0.0f), -0.5f, 0.5f);
		g_set.textSize = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"General", L"iTextSize", 20, kIniPath)), 10, 40);
		g_set.logSales = GetPrivateProfileIntW(L"General", L"bLogSales", 1, kIniPath) != 0;
		g_set.nffStorage = GetPrivateProfileIntW(L"General", L"bNFFStorage", 1, kIniPath) != 0;
		g_set.pad = GetPrivateProfileIntW(L"General", L"bController", 1, kIniPath) != 0;
		g_set.padHold = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"General", L"iControllerHold", 0, kIniPath)), 0,
			static_cast<int>(std::size(kPadButtons)) - 1);
		logger::info("settings: enabled={} barY={:.2f} barX={:.2f} textSize={} logSales={} nffStorage={} controller={} hold={}", g_set.enabled,
			g_set.barY, g_set.barX, g_set.textSize, g_set.logSales, g_set.nffStorage, g_set.pad, kPadButtons[g_set.padHold].name);
	}

	void WriteIni(const wchar_t* a_key, const std::wstring& a_value)
	{
		WritePrivateProfileStringW(L"General", a_key, a_value.c_str(), kIniPath);
	}

	// ---------------- state (all on the main thread) ----------------

	bool                          g_hooksOk{ false };
	std::uintptr_t                g_fullBuild{ 0 };    // BarterMenu full list build (found at startup)
	// What the sell side shows: a follower, or a follower's Nether's Follower Framework container.
	struct Source
	{
		RE::ObjectRefHandle ref;
		std::string         label;
	};
	RE::ObjectRefHandle           g_view;              // empty = "You"
	std::vector<Source>           g_followers;         // buttons 1..n
	std::vector<double>           g_btnW;
	std::vector<double>           g_btnH;
	int                           g_hover{ -1 };
	bool                          g_buildingFollowerSide{ false };
	std::atomic<bool>             g_refreshQueued{ false };

	bool BarterOpen()
	{
		auto* ui = RE::UI::GetSingleton();
		return ui && ui->IsMenuOpen(RE::BarterMenu::MENU_NAME);
	}

	// The follower (or NFF container) whose items the sell side shows right now, or null for "You".
	RE::NiPointer<RE::TESObjectREFR> ViewActor()
	{
		if (!g_hooksOk || !g_set.enabled || !g_view || !BarterOpen()) {
			return {};
		}
		auto ref = g_view.get();
		if (!ref || ref->IsDeleted()) {
			return {};
		}
		return ref;
	}

	std::string NameOf(RE::TESObjectREFR* a_ref)
	{
		const char* n = a_ref ? a_ref->GetDisplayFullName() : nullptr;
		return (n && *n) ? std::string(n) : std::string("Follower");
	}

	std::string LabelOf(const RE::ObjectRefHandle& a_handle)
	{
		for (auto& src : g_followers) {
			if (src.ref == a_handle) {
				return src.label;
			}
		}
		auto ref = a_handle.get();
		return NameOf(ref.get());
	}

	// ---------------- hooks into the Barter menu ----------------

	// BarterMenu full list build (50959) -> build the sell side (50962) from the player's inventory.
	struct BuildSideHook
	{
		static void thunk(void* a_list, RE::InventoryChanges* a_changes, void* a_filter)
		{
			if (auto follower = ViewActor()) {
				if (auto* changes = follower->GetInventoryChanges()) {
					g_buildingFollowerSide = true;
					func(a_list, changes, a_filter);
					g_buildingFollowerSide = false;
					return;
				}
			}
			func(a_list, a_changes, a_filter);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Leaves the follower's worn/held items off the list: takes the worn stacks out of the list's own copy
	// of the entry, the same way the game takes stolen stacks out of it in the same function.
	void StripWorn(RE::InventoryEntryData* a_entry)
	{
		if (!a_entry->extraLists || a_entry->extraLists->empty()) {
			return;
		}
		std::vector<RE::ExtraDataList*> keep;
		std::int32_t worn = 0;
		bool any = false;
		for (auto* xList : *a_entry->extraLists) {
			if (!xList) {
				continue;
			}
			if (xList->HasType(RE::ExtraDataType::kWorn) || xList->HasType(RE::ExtraDataType::kWornLeft)) {
				worn += xList->GetCount();
				any = true;
			} else {
				keep.push_back(xList);
			}
		}
		if (!any) {
			return;
		}
		a_entry->extraLists->clear();
		for (auto it = keep.rbegin(); it != keep.rend(); ++it) {
			a_entry->extraLists->push_front(*it);
		}
		a_entry->countDelta -= worn;
	}

	// 50962 -> per-item check (51001): is this item shown, and how many.
	struct FilterHook
	{
		static bool thunk(void* a_filter, RE::InventoryEntryData* a_entry)
		{
			if (g_buildingFollowerSide && a_entry) {
				StripWorn(a_entry);
				if (a_entry->countDelta <= 0) {
					return false;  // the caller frees the copy
				}
			}
			return func(a_filter, a_entry);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// 50958 picks a partial update (50960, built from the player's inventory) when single items changed.
	// While a follower is chosen the full build (50959) is used instead, and the list of changed items cleared
	// the same way 50960 clears it.
	struct PartialUpdateHook
	{
		static void thunk(RE::BarterMenu* a_menu)
		{
			if (ViewActor()) {
				reinterpret_cast<void (*)(RE::BarterMenu*)>(g_fullBuild)(a_menu);
				auto& pending = a_menu->GetRuntimeData().unk80;
				*reinterpret_cast<std::uint32_t*>(reinterpret_cast<std::uintptr_t>(&pending) + 0x10) = 0;
				return;
			}
			func(a_menu);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// ItemSelect (50951), sell branch: PlayerCharacter::RemoveItem(item, count, kSelling, extraList, merchant).
	struct SellHook
	{
		static RE::ObjectRefHandle* thunk(RE::TESObjectREFR* a_this, RE::ObjectRefHandle* a_out, RE::TESBoundObject* a_item,
			std::int32_t a_count, RE::ITEM_REMOVE_REASON a_reason, RE::ExtraDataList* a_extra, RE::TESObjectREFR* a_moveTo,
			const RE::NiPoint3* a_drop, const RE::NiPoint3* a_rotate)
		{
			RE::TESObjectREFR* from = a_this;
			auto follower = ViewActor();
			if (follower && a_this == RE::PlayerCharacter::GetSingleton()) {
				from = follower.get();
				if (g_set.logSales) {
					logger::info("sold {} x '{}' [{:08X}] from {} [{:08X}]", a_count, a_item ? a_item->GetName() : "?",
						a_item ? a_item->GetFormID() : 0, LabelOf(g_view), follower->GetFormID());
				}
			}
			std::construct_at(a_out, from->RemoveItem(a_item, a_count, a_reason, a_extra, a_moveTo, a_drop, a_rotate));
			return a_out;
		}
	};

	// Item filter flag (vtable 214924, slot 4): items not owned by the player get flag << 10 (merchant tab).
	struct FilterFlagHook
	{
		static std::uint32_t thunk(RE::StandardItemData* a_this)
		{
			auto flag = func(a_this);
			if (flag >= 1024 && g_view) {
				if (auto follower = ViewActor(); follower && a_this->owner == follower->GetHandle().native_handle()) {
					flag >>= 10;
				}
			}
			return flag;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// ---------------- finding the hook sites (every game version) ----------------
	//
	// Each game version finds its own hook sites at startup, starting from two Barter menu functions whose
	// Address Library IDs are documented for both SE and AE (SE<->AE ID matching database):
	//   BarterMenu::Accept           SE 50003 / AE 50947  (registers the Flash callbacks, "ItemSelect" among them)
	//   BarterMenu list update       SE 50014 / AE 50958  (full build or partial update, then sort)
	// and the StandardItemData vtable from CommonLib (SE 267990 / AE 214924). The rest is found by the exact
	// instruction patterns that were read in the 1.6.1170 game code. If any pattern is missing or not unique,
	// the mod stays off and the log says which one. On AE every site found is also checked against its own
	// AE Address Library ID (50951, 50959, 50960, 50962, 51001).

	std::uintptr_t g_textBegin{ 0 };
	std::uintptr_t g_textEnd{ 0 };
	std::uintptr_t g_rdataBegin{ 0 };
	std::uintptr_t g_rdataEnd{ 0 };

	bool InText(std::uintptr_t a) { return a >= g_textBegin && a < g_textEnd; }
	std::uint8_t   B(std::uintptr_t a) { return *reinterpret_cast<const std::uint8_t*>(a); }
	std::int32_t   Rel32(std::uintptr_t a) { return *reinterpret_cast<const std::int32_t*>(a); }

	// end of a function: its "ret" followed by int3 padding
	std::uintptr_t FnEnd(std::uintptr_t a_fn, std::size_t a_max = 0x2000)
	{
		for (std::uintptr_t i = a_fn; i + 1 < a_fn + a_max && i + 1 < g_textEnd; ++i) {
			if (B(i) == 0xC3 && B(i + 1) == 0xCC) {
				return i + 1;
			}
		}
		return 0;
	}

	struct CallSite
	{
		std::uintptr_t at;
		std::uintptr_t target;
	};

	std::vector<CallSite> Calls(std::uintptr_t a_begin, std::uintptr_t a_end)
	{
		std::vector<CallSite> out;
		for (std::uintptr_t i = a_begin; i + 5 <= a_end; ++i) {
			if (B(i) == 0xE8) {
				const auto t = i + 5 + Rel32(i + 1);
				if (InText(t)) {
					out.push_back({ i, t });
				}
			}
		}
		return out;
	}

	struct Sites
	{
		std::uintptr_t partialCall{ 0 }, partialFn{ 0 }, fullFn{ 0 };
		std::uintptr_t buildCall{ 0 }, buildFn{ 0 };
		std::uintptr_t filterCall{ 0 }, filterFn{ 0 };
		std::uintptr_t itemSelect{ 0 }, sellCall{ 0 };
		std::uintptr_t itemVtbl{ 0 };
	};

	bool Fail(const char* a_why)
	{
		logger::error("hook site not found: {}. Follower Barter stays off (other game build, or another mod changed this code).", a_why);
		return false;
	}

	// list update: cmp dword ptr [rcx+pendingCount], 0 / je +7 / call PARTIAL / jmp +5 / call FULL
	bool FindUpdate(Sites& s, std::uintptr_t a_update)
	{
		for (std::uintptr_t i = a_update; i < a_update + 0x40; ++i) {
			if (B(i) == 0x83 && B(i + 1) == 0xB9 && B(i + 6) == 0x00 && B(i + 7) == 0x74 && B(i + 8) == 0x07 && B(i + 9) == 0xE8 &&
				B(i + 14) == 0xEB && B(i + 15) == 0x05 && B(i + 16) == 0xE8) {
				s.partialCall = i + 9;
				s.partialFn = i + 14 + Rel32(i + 10);
				s.fullFn = i + 21 + Rel32(i + 17);
				return InText(s.partialFn) && InText(s.fullFn);
			}
		}
		return false;
	}

	// sell-side builder: starts with "test rdx, rdx"; its per-item check is the first call followed by "test al, al"
	bool BuilderFilter(std::uintptr_t a_fn, CallSite& a_filter)
	{
		if (B(a_fn) != 0x48 || B(a_fn + 1) != 0x85 || B(a_fn + 2) != 0xD2) {
			return false;
		}
		const auto end = FnEnd(a_fn);
		if (!end) {
			return false;
		}
		for (auto& c : Calls(a_fn, end)) {
			if (B(c.at + 5) == 0x84 && B(c.at + 6) == 0xC0) {
				a_filter = c;
				return true;
			}
		}
		return false;
	}

	// full build: calls the builder twice (your side first, then the merchant's)
	bool FindBuild(Sites& s)
	{
		const auto end = FnEnd(s.fullFn);
		if (!end) {
			return false;
		}
		const auto calls = Calls(s.fullFn, end);
		std::uintptr_t found = 0;
		CallSite filter{};
		for (auto& c : calls) {
			const auto n = std::ranges::count_if(calls, [&](auto& o) { return o.target == c.target; });
			CallSite f{};
			if (n >= 2 && BuilderFilter(c.target, f)) {
				if (found && found != c.target) {
					return false;  // not unique
				}
				if (!found) {
					found = c.target;
					s.buildCall = c.at;  // first call = your side
					filter = f;
				}
			}
		}
		if (!found) {
			return false;
		}
		s.buildFn = found;
		s.filterCall = filter.at;
		s.filterFn = filter.target;
		return true;
	}

	// Accept: lea rdx, "ItemSelect" ... lea r8, callback
	bool FindItemSelect(Sites& s, std::uintptr_t a_accept)
	{
		const auto end = FnEnd(a_accept, 0x1000);
		if (!end) {
			return false;
		}
		for (std::uintptr_t i = a_accept; i + 7 <= end; ++i) {
			if (B(i) == 0x48 && B(i + 1) == 0x8D && B(i + 2) == 0x15) {
				const auto str = i + 7 + Rel32(i + 3);
				if (str >= g_rdataBegin && str + 11 <= g_rdataEnd && std::memcmp(reinterpret_cast<const void*>(str), "ItemSelect", 11) == 0) {
					for (std::uintptr_t j = i + 7; j < i + 0x30; ++j) {
						if (B(j) == 0x4C && B(j + 1) == 0x8D && B(j + 2) == 0x05) {
							s.itemSelect = j + 7 + Rel32(j + 3);
							return InText(s.itemSelect);
						}
					}
				}
			}
		}
		return false;
	}

	// ItemSelect sell branch: the only "call qword ptr [reg+0x2B0]" (RemoveItem), with reason kSelling (2) on the stack
	bool FindSell(Sites& s)
	{
		const auto end = FnEnd(s.itemSelect);
		if (!end) {
			return false;
		}
		std::vector<std::uintptr_t> hits;
		for (std::uintptr_t i = s.itemSelect + 1; i + 6 <= end; ++i) {
			const auto modrm = B(i + 1);
			if (B(i) == 0xFF && (modrm & 0xF8) == 0x90 && modrm != 0x94 && B(i + 2) == 0xB0 && B(i + 3) == 0x02 && B(i + 4) == 0x00 &&
				B(i + 5) == 0x00 && (B(i - 1) & 0xF0) != 0x40) {
				hits.push_back(i);
			}
		}
		if (hits.size() != 1) {
			logger::error("ItemSelect: {} RemoveItem calls found, expected 1", hits.size());
			return false;
		}
		const auto h = hits[0];
		constexpr std::array<std::uint8_t, 8> kSelling{ 0xC7, 0x44, 0x24, 0x20, 0x02, 0x00, 0x00, 0x00 };  // mov dword [rsp+20h], 2
		for (std::uintptr_t k = h - 0x40; k < h; ++k) {
			if (std::memcmp(reinterpret_cast<const void*>(k), kSelling.data(), kSelling.size()) == 0) {
				s.sellCall = h;
				return true;
			}
		}
		logger::error("ItemSelect: the RemoveItem call is not the sell call (no kSelling argument)");
		return false;
	}

	// StandardItemData::GetFilterFlag must shift the flag by 10 for items you don't own ("shl reg, 0Ah")
	bool CheckFilterFlag(std::uintptr_t a_fn)
	{
		if (!InText(a_fn)) {
			logger::warn("item filter flag function is already hooked by another mod ({:X}); chaining to it", a_fn);
			return true;
		}
		const auto end = FnEnd(a_fn);
		for (std::uintptr_t i = a_fn; end && i + 3 <= end; ++i) {
			if (B(i) == 0xC1 && (B(i + 1) & 0xF8) == 0xE0 && B(i + 2) == 0x0A) {
				return true;
			}
		}
		return false;
	}

	bool SameAsId(const char* a_what, std::uintptr_t a_found, std::uint64_t a_aeId)
	{
		const auto expected = REL::ID(a_aeId).address();
		if (a_found != expected) {
			logger::error("self-check: {} found at {:X}, but AE Address Library ID {} is {:X}", a_what, a_found, a_aeId, expected);
			return false;
		}
		return true;
	}

	bool InstallHooks()
	{
		const auto& mod = REL::Module::get();
		const auto accept = REL::Relocation<std::uintptr_t>{ REL::RelocationID(50003, 50947) }.address();
		const auto update = REL::Relocation<std::uintptr_t>{ REL::RelocationID(50014, 50958) }.address();
		const auto itemVtbl = REL::Relocation<std::uintptr_t>{ RE::VTABLE_StandardItemData[0] }.address();

		// code range = the executable section holding the update function; strings = the ".rdata" section
		{
			const auto base = mod.base();
			const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
			const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
			const auto* sec = IMAGE_FIRST_SECTION(nt);
			for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
				const auto b = base + sec->VirtualAddress;
				const auto e = b + sec->Misc.VirtualSize;
				if ((sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) && update >= b && update < e) {
					g_textBegin = b;
					g_textEnd = e;
				}
				if (std::memcmp(sec->Name, ".rdata", 6) == 0 && !g_rdataBegin) {
					g_rdataBegin = b;
					g_rdataEnd = e;
				}
			}
		}
		if (!g_textBegin || !g_rdataBegin || !InText(accept)) {
			return Fail("game code sections");
		}
		logger::info("game {} ({})", mod.version().string(), REL::Module::IsAE() ? "AE" : "SE");

		Sites s;
		if (!FindUpdate(s, update)) {
			return Fail("Barter list update (full/partial switch)");
		}
		if (!FindBuild(s)) {
			return Fail("Barter list build (your side)");
		}
		if (!FindItemSelect(s, accept)) {
			return Fail("Barter ItemSelect callback");
		}
		if (!FindSell(s)) {
			return Fail("Barter sell RemoveItem call");
		}
		const auto filterFlagFn = *reinterpret_cast<const std::uintptr_t*>(itemVtbl + 4 * sizeof(std::uintptr_t));
		if (!CheckFilterFlag(filterFlagFn)) {
			return Fail("item filter flag (merchant-tab shift)");
		}
		const auto base = mod.base();
		logger::info("sites: update +{:X} partial-call +{:X}, full build +{:X} side-call +{:X}, builder +{:X} check-call +{:X}, "
					 "ItemSelect +{:X} sell-call +{:X}, filter flag +{:X}",
			update - base, s.partialCall - base, s.fullFn - base, s.buildCall - base, s.buildFn - base, s.filterCall - base,
			s.itemSelect - base, s.sellCall - base, filterFlagFn - base);

		if (REL::Module::IsAE()) {
			const bool ok = SameAsId("full build", s.fullFn, 50959) && SameAsId("partial update", s.partialFn, 50960) &&
			                SameAsId("side builder", s.buildFn, 50962) && SameAsId("item check", s.filterFn, 51001) &&
			                SameAsId("ItemSelect", s.itemSelect, 50951);
			if (!ok) {
				return Fail("AE self-check against Address Library IDs");
			}
			logger::info("self-check: every site matches its AE Address Library ID");
		}
		g_fullBuild = s.fullFn;

		SKSE::AllocTrampoline(64);
		auto& t = SKSE::GetTrampoline();
		BuildSideHook::func = t.write_call<5>(s.buildCall, BuildSideHook::thunk);
		FilterHook::func = t.write_call<5>(s.filterCall, FilterHook::thunk);
		PartialUpdateHook::func = t.write_call<5>(s.partialCall, PartialUpdateHook::thunk);
		(void)t.write_call<6>(s.sellCall, SellHook::thunk);
		REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_StandardItemData[0] };
		FilterFlagHook::func = vtbl.write_vfunc(4, FilterFlagHook::thunk);

		logger::info("barter hooks installed");
		return true;
	}

	// ---------------- the button row ----------------

	RE::GPtr<RE::GFxMovieView> BarterView()
	{
		auto* ui = RE::UI::GetSingleton();
		if (!ui) {
			return {};
		}
		auto menu = ui->GetMenu(RE::BarterMenu::MENU_NAME);
		return menu ? menu->uiMovie : RE::GPtr<RE::GFxMovieView>{};
	}

	void AS(RE::GFxValue& a_obj, const char* a_fn, std::initializer_list<RE::GFxValue> a_args, RE::GFxValue* a_result = nullptr)
	{
		std::vector<RE::GFxValue> args(a_args);
		a_obj.Invoke(a_fn, a_result, args.empty() ? nullptr : args.data(), args.size());
	}

	void DrawButton(RE::GFxValue& a_btn, double a_w, double a_h, bool a_active, bool a_hover)
	{
		double fill = 0x000000, fillAlpha = 65, line = 0x7F7F7F, lineAlpha = 80;
		if (a_active) {
			fill = 0x6B5320;
			fillAlpha = 90;
			line = 0xE0C070;
			lineAlpha = 100;
		} else if (a_hover) {
			fill = 0x3A3A3A;
			fillAlpha = 85;
			line = 0xFFFFFF;
			lineAlpha = 100;
		}
		AS(a_btn, "clear", {});
		AS(a_btn, "lineStyle", { 1.0, line, lineAlpha });
		AS(a_btn, "beginFill", { fill, fillAlpha });
		AS(a_btn, "moveTo", { 0.0, 0.0 });
		AS(a_btn, "lineTo", { a_w, 0.0 });
		AS(a_btn, "lineTo", { a_w, a_h });
		AS(a_btn, "lineTo", { 0.0, a_h });
		AS(a_btn, "lineTo", { 0.0, 0.0 });
		AS(a_btn, "endFill", {});
	}

	bool IsActive(int a_index)
	{
		if (a_index == 0) {
			return !g_view;
		}
		return a_index - 1 < static_cast<int>(g_followers.size()) && g_view == g_followers[a_index - 1].ref;
	}

	void RedrawButtons()
	{
		auto view = BarterView();
		if (!view) {
			return;
		}
		for (std::size_t i = 0; i < g_btnW.size(); ++i) {
			RE::GFxValue btn;
			const auto path = std::format("{}.b{}", kBarPath, i);
			if (view->GetVariable(&btn, path.c_str()) && btn.IsDisplayObject()) {
				DrawButton(btn, g_btnW[i], g_btnH[i], IsActive(static_cast<int>(i)), g_hover == static_cast<int>(i));
			}
		}
	}

	void RefreshList()
	{
		g_refreshQueued = false;
		auto* ui = RE::UI::GetSingleton();
		if (!ui) {
			return;
		}
		auto menu = ui->GetMenu<RE::BarterMenu>();
		if (!menu || !menu->GetRuntimeData().itemList) {
			return;
		}
		// the same two steps the game takes after a sale: mark the list as updating, send an inventory update
		menu->GetRuntimeData().itemList->Update(RE::PlayerCharacter::GetSingleton());
	}

	void Choose(int a_index)
	{
		RE::ObjectRefHandle wanted;
		if (a_index > 0 && a_index - 1 < static_cast<int>(g_followers.size())) {
			wanted = g_followers[a_index - 1].ref;
			if (!wanted.get()) {
				wanted = {};
			}
		}
		if (wanted == g_view) {
			return;
		}
		g_view = wanted;
		logger::info("sell side now shows: {}", g_view ? LabelOf(g_view) : std::string("You"));
		RE::PlaySound("UIMenuFocus");
		RedrawButtons();
		if (!g_refreshQueued.exchange(true)) {
			SKSE::GetTaskInterface()->AddUITask(RefreshList);
		}
	}

	class ButtonHandler : public RE::GFxFunctionHandler
	{
	public:
		void Call(Params& a_params) override
		{
			const auto code = reinterpret_cast<std::uintptr_t>(a_params.userData);
			const int index = static_cast<int>(code & 0xFFFF);
			const int action = static_cast<int>(code >> 16);
			switch (action) {
			case 0:
				Choose(index);
				break;
			case 1:
				g_hover = index;
				RedrawButtons();
				break;
			default:
				if (g_hover == index) {
					g_hover = -1;
				}
				RedrawButtons();
				break;
			}
		}
	};
	RE::GPtr<ButtonHandler> g_handler;

	// ---------------- controller (5) ----------------
	//
	// MenuControls (the game's listener that turns input into menu actions) gets every input event first. Its
	// ProcessEvent is wrapped: while the Barter menu is open and the hold button is down, D-pad left/right presses
	// switch the row instead and are taken out of the event chain for that one call (the chain is put back after).

	bool g_holdDown{ false };

	int CurrentIndex()
	{
		for (int i = 0; i <= static_cast<int>(g_followers.size()); ++i) {
			if (IsActive(i)) {
				return i;
			}
		}
		return 0;
	}

	struct MenuControlsHook
	{
		using Event = RE::InputEvent* const*;
		using Source = RE::BSTEventSource<RE::InputEvent*>;
		static RE::BSEventNotifyControl thunk(RE::MenuControls* a_this, Event a_event, Source* a_source)
		{
			if (!a_event || !*a_event || !g_set.pad || !g_set.enabled || !BarterOpen()) {
				g_holdDown = false;
				return func(a_this, a_event, a_source);
			}
			const auto holdId = kPadButtons[g_set.padHold].id;
			std::vector<RE::InputEvent*> all, keep;
			int step = 0;
			for (auto* e = *a_event; e && all.size() < 64; e = e->next) {
				all.push_back(e);
				auto* b = e->AsButtonEvent();
				if (!b || b->GetDevice() != RE::INPUT_DEVICE::kGamepad) {
					keep.push_back(e);
					continue;
				}
				const auto id = b->GetIDCode();
				if (id == holdId) {
					g_holdDown = b->IsPressed();
					keep.push_back(e);
					continue;
				}
				if (g_holdDown && (id == kPadLeft || id == kPadRight)) {
					if (b->IsDown()) {
						step += id == kPadLeft ? -1 : 1;
					}
					continue;  // kept from the menu while the hold button is down
				}
				keep.push_back(e);
			}
			if (step && !g_followers.empty()) {
				const int n = static_cast<int>(g_followers.size()) + 1;
				const int next = ((CurrentIndex() + step) % n + n) % n;
				logger::info("controller: {} + D-pad {} -> button {}", kPadButtons[g_set.padHold].name, step < 0 ? "left" : "right", next);
				Choose(next);
			}
			if (keep.size() == all.size()) {
				return func(a_this, a_event, a_source);
			}
			if (keep.empty()) {
				return RE::BSEventNotifyControl::kContinue;
			}
			std::vector<RE::InputEvent*> saved(all.size());
			for (std::size_t i = 0; i < all.size(); ++i) {
				saved[i] = all[i]->next;
			}
			for (std::size_t i = 0; i < keep.size(); ++i) {
				keep[i]->next = i + 1 < keep.size() ? keep[i + 1] : nullptr;
			}
			RE::InputEvent* head = keep.front();
			const auto      r = func(a_this, &head, a_source);
			for (std::size_t i = 0; i < all.size(); ++i) {
				all[i]->next = saved[i];
			}
			return r;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	void InstallPadHook()
	{
		REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_MenuControls[0] };
		MenuControlsHook::func = vtbl.write_vfunc(1, MenuControlsHook::thunk);
		logger::info("controller: hold {} + D-pad left/right switches the row (MenuControls hooked)", kPadButtons[g_set.padHold].name);
	}

	// ---------------- Nether's Follower Framework containers ----------------
	//
	// Read from NFF's own scripts and plugin (nwsFollowerFramework.esp and its compiled .pex scripts):
	//  - Extra Storage: quest nwsFollowerXStorage (local 0x4220F4, script nwsFollowerXStoreScript). Aliases 0-9
	//    (storageFollower00-09) hold the followers, aliases 10-19 (StorageContainer00-09) are forced to the
	//    persistent containers nwsFFXStorage_000-009 (CONT nwsFFXSatchel, "Extra Storage"). Follower in alias i
	//    -> container in alias i+10 (OpenStorage / AddContainer).
	//  - Outfit satchel: followers with an NFF outfit set are in faction nwsFF_storedFac (local 0x0487D2); the
	//    rank is their slot in formlist nwsFFSatchelList (local 0x4AF847, 200 persistent containers
	//    nwsFFSatchel_000-199). NFF moves the Extra Storage items and spare armor there (SwitchInventory,
	//    MoveToSatchel) and opens it with OpenSatchel.
	// All are ordinary persistent container references, so the same Barter hooks sell from them.

	constexpr const char* kNFF = "nwsFollowerFramework.esp";

	struct NFF
	{
		bool            checked{ false };
		RE::TESQuest*   xStore{ nullptr };
		RE::TESFaction* storedFac{ nullptr };
		RE::BGSListForm* satchels{ nullptr };
	};
	NFF g_nff;

	void LoadNFF()
	{
		g_nff = {};
		g_nff.checked = true;
		auto* dh = RE::TESDataHandler::GetSingleton();
		if (!dh || !dh->LookupModByName(kNFF)) {
			logger::info("Nether's Follower Framework not loaded: no follower storage buttons");
			return;
		}
		auto* quest = dh->LookupForm<RE::TESQuest>(0x4220F4, kNFF);
		if (quest && quest->aliases.size() >= 20) {
			g_nff.xStore = quest;
		} else {
			logger::warn("NFF: Extra Storage quest not found as expected (other NFF version?): no Extra Storage buttons");
		}
		auto* fac = dh->LookupForm<RE::TESFaction>(0x0487D2, kNFF);
		auto* list = dh->LookupForm<RE::BGSListForm>(0x4AF847, kNFF);
		if (fac && list && !list->forms.empty()) {
			g_nff.storedFac = fac;
			g_nff.satchels = list;
		} else {
			logger::warn("NFF: outfit satchel faction/list not found as expected (other NFF version?): no satchel buttons");
		}
		logger::info("NFF found: Extra Storage {}, outfit satchels {}", g_nff.xStore ? "yes" : "no",
			g_nff.satchels ? std::to_string(g_nff.satchels->forms.size()) : std::string("no"));
	}

	bool HasItems(RE::TESObjectREFR* a_ref)
	{
		if (!a_ref) {
			return false;
		}
		for (auto& [obj, count] : a_ref->GetInventoryCounts()) {
			if (count > 0) {
				return true;
			}
		}
		return false;
	}

	// ---------------- custom followers with their own storage chest ----------------
	//
	// Auri (Song of the Green, 018Auri.esp): quest 018AuriController (script A18_AuriController) has
	// FollowerTrade() { AuriStorageContainer.Activate(PlayerREF) }; that property points to the persistent
	// container reference 0x559FF8 (CONT 018AuriStorageContainer). Auri herself is NPC_ 018Auri (0x000D63).
	// Read from 018Auri.esp 2.2 (VMAD of the quest) and its .psc scripts.

	struct CustomStore
	{
		const char*    plugin;
		RE::FormID     npc;        // base NPC of the follower
		RE::FormID     container;  // persistent container reference
		RE::TESNPC*    npcForm{ nullptr };
		RE::TESObjectREFR* box{ nullptr };
	};
	std::vector<CustomStore> g_custom{
		{ "018Auri.esp", 0x000D63, 0x559FF8 },
	};
	bool g_customChecked{ false };

	void LoadCustom()
	{
		g_customChecked = true;
		auto* dh = RE::TESDataHandler::GetSingleton();
		for (auto& c : g_custom) {
			c.npcForm = nullptr;
			c.box = nullptr;
			if (!dh || !dh->LookupModByName(c.plugin)) {
				continue;
			}
			auto* npc = dh->LookupForm<RE::TESNPC>(c.npc, c.plugin);
			auto* ref = dh->LookupForm<RE::TESObjectREFR>(c.container, c.plugin);
			auto* base = ref ? ref->GetBaseObject() : nullptr;
			if (npc && ref && !ref->As<RE::Actor>() && base && base->Is(RE::FormType::Container)) {
				c.npcForm = npc;
				c.box = ref;
				logger::info("{}: follower storage found ({:08X})", c.plugin, ref->GetFormID());
			} else {
				logger::warn("{}: follower storage not found as expected (other version?): no storage button", c.plugin);
			}
		}
	}

	void AddCustomContainers(RE::Actor* a_actor, const std::string& a_name, std::vector<Source>& a_out)
	{
		if (!g_customChecked) {
			LoadCustom();
		}
		auto* base = a_actor->GetActorBase();
		for (auto& c : g_custom) {
			if (!c.box || !base) {
				continue;
			}
			if (base == c.npcForm || base->GetRootFaceNPC() == c.npcForm) {
				if (HasItems(c.box)) {
					a_out.push_back({ c.box->GetHandle(), a_name + "'s storage" });
				}
			}
		}
	}

	void AddNFFContainers(RE::Actor* a_actor, const std::string& a_name, std::vector<Source>& a_out)
	{
		if (!g_set.nffStorage) {
			return;
		}
		AddCustomContainers(a_actor, a_name, a_out);
		if (!g_nff.checked) {
			LoadNFF();
		}
		if (auto* q = g_nff.xStore) {
			for (std::uint32_t i = 0; i < 10; ++i) {
				auto who = q->GetAliasedRef(i).get();
				if (who.get() != a_actor) {
					continue;
				}
				auto box = q->GetAliasedRef(i + 10).get();
				if (box && !box->As<RE::Actor>() && HasItems(box.get())) {
					a_out.push_back({ box->GetHandle(), a_name + "'s storage" });
				}
				break;
			}
		}
		if (g_nff.storedFac && a_actor->IsInFaction(g_nff.storedFac)) {
			const auto rank = a_actor->GetFactionRank(g_nff.storedFac, false);
			if (rank >= 0 && static_cast<std::size_t>(rank) < g_nff.satchels->forms.size()) {
				if (auto* form = g_nff.satchels->forms[rank]; form) {
					if (auto* box = form->As<RE::TESObjectREFR>(); box && !box->As<RE::Actor>() && HasItems(box)) {
						a_out.push_back({ box->GetHandle(), a_name + "'s satchel" });
					}
				}
			}
		}
	}

	void CollectFollowers()
	{
		g_followers.clear();
		auto* lists = RE::ProcessLists::GetSingleton();
		if (!lists) {
			return;
		}
		const auto target = RE::BarterMenu::GetTargetRefHandle();
		std::vector<std::pair<std::string, RE::NiPointer<RE::Actor>>> found;
		for (auto& handle : lists->highActorHandles) {
			auto actor = handle.get();
			if (!actor || actor.get() == RE::PlayerCharacter::GetSingleton() || actor->IsDeleted() || actor->IsDisabled() || actor->IsDead()) {
				continue;
			}
			if (!actor->IsPlayerTeammate() || actor->IsSummoned() || actor->IsCommandedActor()) {
				continue;
			}
			if (actor->GetHandle().native_handle() == target) {
				continue;  // the merchant itself
			}
			found.emplace_back(NameOf(actor.get()), actor);
		}
		std::ranges::sort(found, [](auto& a, auto& b) { return a.first < b.first; });
		for (auto& [name, actor] : found) {
			g_followers.push_back({ actor->GetHandle(), name });
			AddNFFContainers(actor.get(), name, g_followers);
		}
	}

	void RemoveBar(RE::GFxMovieView* a_view)
	{
		RE::GFxValue old;
		if (a_view && a_view->GetVariable(&old, kBarPath) && old.IsDisplayObject()) {
			AS(old, "removeMovieClip", {});
		}
		g_btnW.clear();
		g_btnH.clear();
		g_hover = -1;
	}

	void BuildBar()
	{
		auto view = BarterView();
		if (!view) {
			return;
		}
		RemoveBar(view.get());
		if (!g_hooksOk || !g_set.enabled) {
			return;
		}
		CollectFollowers();
		if (g_followers.empty()) {
			logger::info("barter opened: no followers with you, no buttons");
			return;
		}

		RE::GFxValue root;
		if (!view->GetVariable(&root, "_root") || !root.IsDisplayObject()) {
			logger::warn("barter menu has no _root: no buttons");
			return;
		}
		RE::GFxValue depth;
		AS(root, "getNextHighestDepth", {}, &depth);
		RE::GFxValue bar;
		if (!root.CreateEmptyMovieClip(&bar, kBarName, depth.IsNumber() ? static_cast<std::int32_t>(depth.GetNumber()) : 15000) ||
			!bar.IsDisplayObject()) {
			logger::warn("could not make the button row");
			return;
		}

		if (!g_handler) {
			g_handler = RE::make_gptr<ButtonHandler>();
		}

		RE::GFxValue fmt;
		view->CreateObject(&fmt, "TextFormat");
		fmt.SetMember("font", "$EverywhereMediumFont");
		fmt.SetMember("size", static_cast<double>(g_set.textSize));
		fmt.SetMember("color", static_cast<double>(0xFFFFFF));

		std::vector<std::string> labels{ "You" };
		for (auto& src : g_followers) {
			labels.push_back(src.label);
		}

		constexpr double padX = 14.0, padY = 5.0, gap = 8.0;
		double x = 0.0;
		std::string names;
		for (std::size_t i = 0; i < labels.size(); ++i) {
			RE::GFxValue btn;
			const auto btnName = std::format("b{}", i);
			if (!bar.CreateEmptyMovieClip(&btn, btnName.c_str(), static_cast<std::int32_t>(i + 1))) {
				continue;
			}
			AS(btn, "createTextField", { "t", 1.0, 0.0, 0.0, 600.0, 60.0 });
			RE::GFxValue tf;
			btn.GetMember("t", &tf);
			double w = 80.0, h = g_set.textSize + 2.0 * padY + 4.0;
			if (tf.IsDisplayObject()) {
				tf.SetMember("selectable", false);
				tf.SetMember("multiline", false);
				tf.SetMember("wordWrap", false);
				tf.SetMember("autoSize", "left");
				AS(tf, "setNewTextFormat", { fmt });
				RE::GFxValue text;
				view->CreateString(&text, labels[i].c_str());
				tf.SetMember("text", text);
				AS(tf, "setTextFormat", { fmt });
				RE::GFxValue tw, th;
				tf.GetMember("textWidth", &tw);
				tf.GetMember("textHeight", &th);
				if (tw.IsNumber() && tw.GetNumber() > 0.0) {
					w = tw.GetNumber() + 2.0 * padX + 4.0;
				}
				if (th.IsNumber() && th.GetNumber() > 0.0) {
					h = th.GetNumber() + 2.0 * padY + 4.0;
				}
				tf.SetMember("_x", padX);
				tf.SetMember("_y", padY);
			}
			g_btnW.push_back(w);
			g_btnH.push_back(h);
			DrawButton(btn, w, h, IsActive(static_cast<int>(i)), false);
			btn.SetMember("_x", x);
			btn.SetMember("_y", 0.0);

			for (std::uintptr_t action = 0; action < 3; ++action) {
				RE::GFxValue fn;
				view->CreateFunction(&fn, g_handler.get(), reinterpret_cast<void*>(i | (action << 16)));
				btn.SetMember(action == 0 ? "onRelease" : (action == 1 ? "onRollOver" : "onRollOut"), fn);
			}
			x += w + gap;
			names += (i ? ", " : "") + labels[i];
		}
		const double total = x > 0.0 ? x - gap : 0.0;

		// place it like SkyUI places its panels: from Stage.visibleRect
		double left = 0.0, top = 0.0, width = 1280.0, height = 720.0;
		RE::GFxValue rect;
		if (view->GetVariable(&rect, "Stage.visibleRect") && rect.IsObject()) {
			RE::GFxValue v;
			if (rect.GetMember("x", &v) && v.IsNumber()) left = v.GetNumber();
			if (rect.GetMember("y", &v) && v.IsNumber()) top = v.GetNumber();
			if (rect.GetMember("width", &v) && v.IsNumber() && v.GetNumber() > 0.0) width = v.GetNumber();
			if (rect.GetMember("height", &v) && v.IsNumber() && v.GetNumber() > 0.0) height = v.GetNumber();
		}
		bar.SetMember("_x", left + (width - total) / 2.0 + g_set.barX * width);
		bar.SetMember("_y", top + g_set.barY * height);
		logger::info("barter opened: buttons {} (screen {:.0f}x{:.0f} at {:.0f},{:.0f})", names, width, height, left, top);
	}

	// ---------------- menu events ----------------

	class MenuSink : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
	public:
		static MenuSink* Get()
		{
			static MenuSink sink;
			return &sink;
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
		{
			if (a_event && a_event->menuName == RE::BarterMenu::MENU_NAME) {
				g_view = {};
				g_hover = -1;
				if (a_event->opening) {
					SKSE::GetTaskInterface()->AddUITask(BuildBar);
				} else {
					g_followers.clear();
					g_btnW.clear();
					g_btnH.clear();
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};

	// ---------------- F1 menu ----------------

	std::wstring F(float a_v) { return std::format(L"{:.2f}", a_v); }

	void __stdcall Render()
	{
		using namespace ImGuiMCP;
		if (!g_hooksOk) {
			TextWrapped("Follower Barter is OFF: it could not hook the Barter menu (see FollowerBarter.log).");
			return;
		}
		TextWrapped("In the Barter menu, click a follower's name at the top to sell that follower's items. Click \"You\" to go back to your own items.");
		SeparatorText("Settings");
		if (Checkbox("Sell from followers in the Barter menu", &g_set.enabled)) {
			WriteIni(L"bEnabled", g_set.enabled ? L"1" : L"0");
			if (!g_set.enabled) {
				g_view = {};
			}
		}
		if (SliderFloat("Button row height on screen", &g_set.barY, 0.0f, 0.95f, "%.2f")) {
			WriteIni(L"fBarY", F(g_set.barY));
		}
		if (SliderFloat("Button row left/right", &g_set.barX, -0.5f, 0.5f, "%.2f")) {
			WriteIni(L"fBarX", F(g_set.barX));
		}
		if (SliderInt("Button text size", &g_set.textSize, 10, 40)) {
			WriteIni(L"iTextSize", std::to_wstring(g_set.textSize));
		}
		TextDisabled("Position and size changes show the next time you open the Barter menu.");
		if (Checkbox("Buttons for follower storage (NFF storage and satchels, Auri)", &g_set.nffStorage)) {
			WriteIni(L"bNFFStorage", g_set.nffStorage ? L"1" : L"0");
		}
		TextDisabled("Adds \"<name>'s storage\" (NFF Extra Storage, Auri's storage) and \"<name>'s satchel\" (NFF outfit satchel) when they hold items.");
		SeparatorText("Controller");
		if (Checkbox("Switch with the controller: hold a button and press the D-pad left or right", &g_set.pad)) {
			WriteIni(L"bController", g_set.pad ? L"1" : L"0");
		}
		Text("Button to hold:");
		for (int i = 0; i < static_cast<int>(std::size(kPadButtons)); ++i) {
			if (RadioButton(kPadButtons[i].name, g_set.padHold == i)) {
				g_set.padHold = i;
				WriteIni(L"iControllerHold", std::to_wstring(i));
			}
		}
		TextDisabled("While it is held, the D-pad's left and right only switch between You and your followers; the menu does not see them.");
		if (Checkbox("Write each follower sale to the log", &g_set.logSales)) {
			WriteIni(L"bLogSales", g_set.logSales ? L"1" : L"0");
		}
	}

	void RegisterMenu()
	{
		if (!SKSEMenuFramework::IsInstalled()) {
			logger::info("SKSE Menu Framework not installed: no F1 menu page");
			return;
		}
		SKSEMenuFramework::SetSection("Follower Barter");
		SKSEMenuFramework::AddSectionItem("Settings", Render);
		logger::info("page added to the F1 menu");
	}

	void OnMessage(SKSE::MessagingInterface::Message* a_msg)
	{
		switch (a_msg->type) {
		case SKSE::MessagingInterface::kDataLoaded:
			LoadNFF();
			LoadCustom();
			if (auto* ui = RE::UI::GetSingleton()) {
				ui->AddEventSink<RE::MenuOpenCloseEvent>(MenuSink::Get());
			}
			RegisterMenu();
			break;
		case SKSE::MessagingInterface::kPreLoadGame:
		case SKSE::MessagingInterface::kNewGame:
			g_view = {};
			g_followers.clear();
			break;
		default:
			break;
		}
	}
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
	SKSE::Init(a_skse);
	spdlog::set_level(spdlog::level::info);
	spdlog::flush_on(spdlog::level::info);
	logger::info("Follower Barter 5 loading; game runtime {}", REL::Module::get().version().string());
	LoadSettings();
	g_hooksOk = InstallHooks();
	if (g_hooksOk) {
		InstallPadHook();
	}
	SKSE::GetMessagingInterface()->RegisterListener(OnMessage);
	return true;
}
