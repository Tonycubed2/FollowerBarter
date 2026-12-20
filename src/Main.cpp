#include "PCH.h"

// Follower Barter, by tonycubed2.
//
// In the Barter menu a row of buttons ("You", then each follower by name) sits at the top of the screen.
// Click a follower and the "your side" list shows that follower's items instead of yours; sell them as usual.
// The item goes from the follower straight to the merchant, the gold goes to you. Click "You" to go back.
//
// How it works (checked in the 1.6.1170 game code, see README.txt):
//  - The Barter menu fills its "your side" list from the player's inventory in one place (BarterMenu full
//    list build, ID 50959). While a follower is chosen, that one call is given the follower's inventory.
//    Everything else stays the game's own code: prices, Speech, merchant gold, which items this merchant
//    buys, the stolen-item rule (a merchant who is not a fence still refuses stolen items).
//  - The game puts items not owned by the player on the merchant's tab (filter flag shifted 10 bits); for the
//    chosen follower's items that shift is undone so they show on the sell side.
//  - Selling: the game always takes the sold item from the player (ItemSelect handler, ID 50951). While a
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
	.Version = REL::Version{ 1, 0, 0, 0 },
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
	};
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
		logger::info("settings: enabled={} barY={:.2f} barX={:.2f} textSize={} logSales={}", g_set.enabled, g_set.barY, g_set.barX,
			g_set.textSize, g_set.logSales);
	}

	void WriteIni(const wchar_t* a_key, const std::wstring& a_value)
	{
		WritePrivateProfileStringW(L"General", a_key, a_value.c_str(), kIniPath);
	}

	// ---------------- state (all on the main thread) ----------------

	bool                          g_hooksOk{ false };
	RE::ActorHandle               g_view;              // empty = "You"
	std::vector<RE::ActorHandle>  g_followers;         // buttons 1..n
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

	// The follower whose items the sell side shows right now, or null for "You".
	RE::NiPointer<RE::Actor> ViewActor()
	{
		if (!g_hooksOk || !g_set.enabled || !g_view || !BarterOpen()) {
			return {};
		}
		auto actor = g_view.get();
		if (!actor || actor->IsDeleted()) {
			return {};
		}
		return actor;
	}

	std::string NameOf(RE::Actor* a_actor)
	{
		const char* n = a_actor ? a_actor->GetDisplayFullName() : nullptr;
		return (n && *n) ? std::string(n) : std::string("Follower");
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
				static REL::Relocation<void (*)(RE::BarterMenu*)> full{ REL::ID(50959) };
				full(a_menu);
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
						a_item ? a_item->GetFormID() : 0, NameOf(follower.get()), follower->GetFormID());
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

	bool CheckCall(std::uintptr_t a_at, std::uint64_t a_expectedTargetId, const char* a_what)
	{
		const auto* p = reinterpret_cast<const std::uint8_t*>(a_at);
		if (p[0] != 0xE8) {
			logger::error("{}: no call at {:X} (another mod may have patched it): mod stays off", a_what, a_at);
			return false;
		}
		const auto target = a_at + 5 + *reinterpret_cast<const std::int32_t*>(p + 1);
		const auto expected = REL::ID(a_expectedTargetId).address();
		if (target != expected) {
			logger::error("{}: call at {:X} goes to {:X}, expected {:X} (patched by another mod?): mod stays off", a_what, a_at, target,
				expected);
			return false;
		}
		return true;
	}

	bool InstallHooks()
	{
		if (!REL::Module::IsAE()) {
			logger::error("this build is for Skyrim AE (1.6.x) only: mod stays off");
			return false;
		}
		const auto build = REL::ID(50959).address() + 0xBC;
		const auto filter = REL::ID(50962).address() + 0xA6;
		const auto partial = REL::ID(50958).address() + 0x3B;
		const auto sell = REL::ID(50951).address() + 0x232;

		if (!CheckCall(build, 50962, "list build") || !CheckCall(filter, 51001, "item check") ||
			!CheckCall(partial, 50960, "partial update")) {
			return false;
		}
		constexpr std::array<std::uint8_t, 6> sellBytes{ 0xFF, 0x96, 0xB0, 0x02, 0x00, 0x00 };  // call [rsi+0x2B0] (RemoveItem)
		if (std::memcmp(reinterpret_cast<const void*>(sell), sellBytes.data(), sellBytes.size()) != 0) {
			logger::error("sell: RemoveItem call not found at {:X} (patched by another mod?): mod stays off", sell);
			return false;
		}

		SKSE::AllocTrampoline(64);
		auto& t = SKSE::GetTrampoline();
		BuildSideHook::func = t.write_call<5>(build, BuildSideHook::thunk);
		FilterHook::func = t.write_call<5>(filter, FilterHook::thunk);
		PartialUpdateHook::func = t.write_call<5>(partial, PartialUpdateHook::thunk);
		(void)t.write_call<6>(sell, SellHook::thunk);

		REL::Relocation<std::uintptr_t> itemVtbl{ REL::ID(214924) };
		FilterFlagHook::func = itemVtbl.write_vfunc(4, FilterFlagHook::thunk);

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
		return a_index - 1 < static_cast<int>(g_followers.size()) && g_view == g_followers[a_index - 1];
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
		RE::ActorHandle wanted;
		if (a_index > 0 && a_index - 1 < static_cast<int>(g_followers.size())) {
			wanted = g_followers[a_index - 1];
			if (!wanted.get()) {
				wanted = {};
			}
		}
		if (wanted == g_view) {
			return;
		}
		g_view = wanted;
		auto follower = g_view.get();
		logger::info("sell side now shows: {}", follower ? NameOf(follower.get()) : std::string("You"));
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

	void CollectFollowers()
	{
		g_followers.clear();
		auto* lists = RE::ProcessLists::GetSingleton();
		if (!lists) {
			return;
		}
		const auto target = RE::BarterMenu::GetTargetRefHandle();
		std::vector<std::pair<std::string, RE::ActorHandle>> found;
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
			found.emplace_back(NameOf(actor.get()), handle);
		}
		std::ranges::sort(found, [](auto& a, auto& b) { return a.first < b.first; });
		for (auto& [name, handle] : found) {
			g_followers.push_back(handle);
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
		for (auto& h : g_followers) {
			auto a = h.get();
			labels.push_back(NameOf(a.get()));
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
	logger::info("Follower Barter 1 loading; game runtime {}", REL::Module::get().version().string());
	LoadSettings();
	g_hooksOk = InstallHooks();
	SKSE::GetMessagingInterface()->RegisterListener(OnMessage);
	return true;
}
