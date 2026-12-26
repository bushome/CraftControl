// CraftControl - per-map item rules for ARK: Survival Ascended: items that can't be crafted, and items
// that can't be used, equipped or placed, while players keep them in their inventories.
//
// How it works:
//   - config.json has a Global section and one section per map. The sections in force are Global plus
//     the section of the map this server runs (see CraftLogic.h).
//   - Crafting: AShooterPlayerController::ServerCraftItem (every craft a player asks for, queued or not)
//     and UPrimalInventoryComponent::AddToCraftQueue (the craft queue, which also takes crafts no player
//     started) are hooked. Both are needed: some stations craft without the queue. A blocked class is
//     refused in any inventory, station or creature. Repairs are never touched.
//   - Using: AShooterPlayerController::ServerRequestInventoryUseItem (inventory and hotbar use, which
//     also equips weapons and tools), ...UseItemWithItem and ...UseItemWithActor (an item used on
//     another item or on a creature) are hooked; a blocked item is not used.
//   - Equipping: UPrimalItem::AllowEquipItem is hooked and says no for a blocked item, whatever
//     inventory it is equipped into (armor on a player, a saddle on a creature).
//   - Placing: APrimalStructure::IsAllowedToBuild is hooked. A placement the game allows is refused
//     when the structure's class is in BlockPlace, when the item the player is placing from is in Block
//     (reported by ServerVerifyStructurePlacementItemData), or when the item it consumes (APrimalStructure::
//     ConsumesPrimalItem; every variant an item can place names that item) is in Block. Structures
//     with no consumed item fall back to the player's inventory item whose StructureToBuild they are.
//   - Station recipes: recipes a map can't craft are taken out of the recipe lists stations carry themselves
//     (General.RemoveStationRecipes), and AddEngrams recipes are put in. Done when a station sets up its
//     recipes (UPrimalInventoryComponent::InitDefaultInventory) and when a player opens one
//     (ServerViewRemoteInventory). Only structure inventories; player engrams are never touched.
//   - Items already equipped (General.UnequipBlocked): once a second, blocked items are taken out of
//     online players' equipment slots and hands. They go back into the inventory; nothing is deleted.
//   - A listed class also covers its child classes (General.IncludeChildClasses), so a mod's variant of
//     a vanilla item or structure follows the vanilla entry. Decisions are cached per class, so a hook
//     costs one hash lookup after the first time a class is seen. CraftControl.Reload re-reads the config; CraftControl.Status shows what is in force.
//
// Everything runs on the game thread (the RPC implementations, AsaApi's one-second timer and the
// commands). IsAllowedToBuild is also checked against the stored game thread before it acts.
//
// A detour that refuses an action returns without calling the game's original function: not doing the
// action is the point of the refusal. Every other path calls the original exactly once.

#include "API/ARK/Ark.h"

#include <atomic>
#include <chrono>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "CraftLogic.h"
#include "PluginGuards.h"

#ifndef PROJECT_NAME
#define PROJECT_NAME "CraftControl"
#endif

namespace
{
	using namespace CraftControl;
	using Clock = std::chrono::steady_clock;

	const char* const kCmdReload = "CraftControl.Reload";
	const char* const kCmdStatus = "CraftControl.Status";
	const char* const kTimerId = "CraftControl.Timer";

	const char* const kHookCraftRequest =
		"AShooterPlayerController.ServerCraftItem_Implementation(UPrimalInventoryComponent*,FItemNetID)";
	const char* const kHookCraftQueue =
		"UPrimalInventoryComponent.AddToCraftQueue(UPrimalItem*,AShooterPlayerController*,bool,bool,float,float)";
	const char* const kHookUseItem =
		"AShooterPlayerController.ServerRequestInventoryUseItem_Implementation(UPrimalInventoryComponent*,FItemNetID,int)";
	const char* const kHookUseWithItem =
		"AShooterPlayerController.ServerRequestInventoryUseItemWithItem_Implementation(UPrimalInventoryComponent*,FItemNetID,FItemNetID,int)";
	const char* const kHookUseWithActor =
		"AShooterPlayerController.ServerRequestInventoryUseItemWithActor_Implementation(AActor*,UPrimalInventoryComponent*,FItemNetID,int)";
	const char* const kHookAllowEquip = "UPrimalItem.AllowEquipItem(UPrimalInventoryComponent*)";
	const char* const kHookPlacingItem =
		"AShooterPlayerController.ServerVerifyStructurePlacementItemData_Implementation(FItemNetID)";
	const char* const kHookInitDefaultInventory = "UPrimalInventoryComponent.InitDefaultInventory()";
	const char* const kHookViewRemoteInventory = "UPrimalInventoryComponent.ServerViewRemoteInventory(AShooterPlayerController*)";
	const char* const kHookIsAllowedToBuild =
		"APrimalStructure.IsAllowedToBuild(APlayerController*,UE::Math::TVector<double>,UE::Math::TRotator<double>,FPlacementData&,bool,UE::Math::TRotator<double>,bool,bool,APawn*)";

	// IsAllowedToBuild returns 1 when the game allows a placement; the plugin refuses with 0.
	constexpr int kAllowedResult = 1;
	constexpr int kRefuseResult = 0;

	constexpr int kPruneSeconds = 60;

	// How long a player's "placing from this item" report counts for a placement check.
	constexpr double kPlacingRecordSeconds = 5.0;

	enum class Action
	{
		Craft,
		Use,
		Equip,
		Place
	};

	const char* ActionName(Action action)
	{
		switch (action)
		{
		case Action::Craft: return "craft";
		case Action::Use: return "use";
		case Action::Equip: return "equip";
		case Action::Place: return "place";
		}
		return "?";
	}

	struct Counters
	{
		size_t craft = 0;
		size_t use = 0;
		size_t equip = 0;
		size_t place = 0;
		size_t unequipped = 0;
		size_t recipes_removed = 0;
		size_t recipes_added = 0;
	};

	// What a placement check found out about one structure class.
	struct PlaceEntry
	{
		bool blocked = false;
		std::string item_name; // the item that builds it, for the message
	};

	// The item a player last reported placing from, and when.
	struct PlacingRecord
	{
		FItemNetID item_id{};
		double time = 0;
	};

	// Something remembered per class. The game can unload a class nobody uses and put another one at its
	// address, so the weak pointer decides whether the entry still belongs to the class asked for.
	template <typename Value>
	class ClassCache
	{
	public:
		const Value* Find(UClass* cls)
		{
			const auto found = entries_.find(cls);
			return found != entries_.end() && found->second.cls.Get() == cls ? &found->second.value : nullptr;
		}

		void Store(UClass* cls, Value value) { entries_[cls] = Entry{ GetWeakReference(cls), std::move(value) }; }
		void Clear() { entries_.clear(); }
		size_t Size() const { return entries_.size(); }

	private:
		struct Entry
		{
			TWeakObjectPtr<UClass> cls;
			Value value{};
		};
		std::unordered_map<UClass*, Entry> entries_;
	};

	// The class of an AddEngrams path.
	struct LoadedClass
	{
		TWeakObjectPtr<UClass> cls;
		bool failed = false; // could not be loaded; not tried again until the next reload
	};

	// Everything the plugin owns. Members are destroyed in reverse order: the timer and commands go
	// first, then the hooks, then the data.
	struct PluginState
	{
		Settings settings;
		bool settings_loaded = false;

		ActiveRules active;
		std::string map_name;
		bool map_known = false;

		ClassCache<Decision> item_cache;
		ClassCache<PlaceEntry> place_cache;
		std::unordered_map<std::string, LoadedClass> loaded_classes; // by AddEngrams item path
		std::unordered_set<std::string> unequip_failed;       // classes the sweep couldn't take off, logged once
		std::unordered_map<AShooterPlayerController*, PlacingRecord> placing; // key only, never dereferenced
		MessageThrottle throttle;
		Counters counters;
		Clock::time_point started = Clock::now();
		int seconds_to_prune = kPruneSeconds;

		std::vector<PluginGuards::HookGuard> hooks;
		std::vector<PluginGuards::Registration> registrations;
	};

	std::unique_ptr<PluginState> g_state;
	std::atomic<DWORD> g_game_thread{ 0 };

	std::string ToUtf8(const FString& text)
	{
		return AsaApi::Tools::Utf8Encode(std::wstring(*text));
	}

	UWorld* World()
	{
		return AsaApi::GetApiUtils().GetWorld();
	}

	std::string ClassName(UClass* cls)
	{
		return cls != nullptr ? ToUtf8(cls->NameField().ToString()) : std::string();
	}

	// The class's own key first, then each parent's, up to UObject. Without parents: the class alone.
	std::vector<std::string> ClassChain(UClass* cls, bool with_parents)
	{
		std::vector<std::string> chain;
		int depth = 0;
		for (UStruct* current = cls; current != nullptr && depth < 32; current = current->SuperStructField(), ++depth)
		{
			chain.push_back(ClassKey(ToUtf8(current->NameField().ToString())));
			if (!with_parents)
				break;
		}
		return chain;
	}

	double SecondsSinceStart(const PluginState& state)
	{
		return std::chrono::duration<double>(Clock::now() - state.started).count();
	}

	// ------------------------------------------------------------------------------------------
	// Decisions
	// ------------------------------------------------------------------------------------------

	UPrimalItem* FindItem(UPrimalInventoryComponent* inventory, const FItemNetID& id);

	Decision DecisionFor(PluginState& state, UClass* cls)
	{
		if (cls == nullptr)
			return {};
		if (const Decision* known = state.item_cache.Find(cls))
			return *known;
		const Decision decision = DecideChain(state.active.rules, ClassChain(cls, state.settings.include_child_classes));
		state.item_cache.Store(cls, decision);
		return decision;
	}

	Decision DecisionFor(PluginState& state, UPrimalItem* item)
	{
		return item != nullptr ? DecisionFor(state, item->ClassPrivateField()) : Decision{};
	}

	// Engrams and blueprints are recipes, not the item itself: crafting is checked through the craft
	// queue, and using or equipping one is left to the game.
	bool IsRecipe(UPrimalItem* item)
	{
		return item->bIsEngram()() || item->bIsBlueprint()();
	}

	bool UseBlocked(PluginState& state, UPrimalItem* item)
	{
		return item != nullptr && !IsRecipe(item) && DecisionFor(state, item).use;
	}

	std::string ItemName(UPrimalItem* item)
	{
		if (item == nullptr)
			return "This item";
		const std::string name = ToUtf8(item->DescriptiveNameBaseField());
		return name.empty() ? ShortName(ClassName(item->ClassPrivateField())) : name;
	}

	// ------------------------------------------------------------------------------------------
	// Messages and logging
	// ------------------------------------------------------------------------------------------

	void Refused(PluginState& state, Action action, AShooterPlayerController* player, const std::string& item_name,
		const std::string& class_name)
	{
		switch (action)
		{
		case Action::Craft: ++state.counters.craft; break;
		case Action::Use: ++state.counters.use; break;
		case Action::Equip: ++state.counters.equip; break;
		case Action::Place: ++state.counters.place; break;
		}

		if (player == nullptr)
			return;

		const auto key = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(player));
		if (!state.throttle.Allow(key, SecondsSinceStart(state), state.settings.message_cooldown_seconds))
			return;

		if (state.settings.logging)
			Log::GetLog()->info("Refused {} of {} for {} ({}) on {}", ActionName(action), ShortName(class_name),
				ToUtf8(AsaApi::IApiUtils::GetCharacterName(player)), ToUtf8(player->GetEOSId()),
				state.map_name.empty() ? std::string("?") : state.map_name);

		const std::string& message = action == Action::Craft ? state.settings.messages.craft
			: action == Action::Place ? state.settings.messages.place
			: state.settings.messages.use;
		const std::string text = FormatMessage(message, item_name, state.map_name);
		if (text.empty())
			return;
		const std::wstring wide = AsaApi::Tools::Utf8Decode(text);
		// The finished text is an argument, never the format string, so braces in it are safe.
		AsaApi::GetApiUtils().SendServerMessage(player, FColorList::Red, L"{}", wide.c_str());
	}

	void RefusedItem(PluginState& state, Action action, AShooterPlayerController* player, UPrimalItem* item)
	{
		Refused(state, action, player, ItemName(item), ClassName(item != nullptr ? item->ClassPrivateField() : nullptr));
	}

	// ------------------------------------------------------------------------------------------
	// Station recipes
	// ------------------------------------------------------------------------------------------

	// The class for an AddEngrams item path, loaded again when the game has unloaded it since (nullptr when it
	// can't be loaded; logged once).
	UClass* LoadItemClass(PluginState& state, const std::string& load_path)
	{
		LoadedClass& loaded = state.loaded_classes[load_path];
		if (loaded.failed)
			return nullptr;
		if (UClass* known = loaded.cls.Get())
			return known;
		UClass* cls = UVictoryCore::BPLoadClass(FString(load_path));
		UClass* item_class = UPrimalItem::GetPrivateStaticClass();
		if (cls != nullptr && (item_class == nullptr || !cls->IsChildOf(item_class)))
			cls = nullptr;
		if (cls == nullptr)
		{
			loaded.failed = true;
			Log::GetLog()->warn("AddEngrams: {} could not be loaded as an item class; skipped", load_path);
			return nullptr;
		}
		loaded.cls = GetWeakReference(cls);
		return cls;
	}

	// Keeps a station's own recipe list (the engram items the station carries itself, like the Fabricator's
	// or Industrial Forge's) in step with the rules: recipes this map can't craft are taken out
	// (General.RemoveStationRecipes), and AddEngrams recipes for the station are put in. Only inventories owned
	// by a structure: player inventories hold the player's learned engrams and are never touched, nor are
	// creature inventories.
	void SyncStationRecipes(PluginState& state, UPrimalInventoryComponent* inventory)
	{
		if (inventory == nullptr)
			return;
		const RuleSet& rules = state.active.rules;
		const bool removing = state.settings.remove_station_recipes && (!rules.block.empty() || !rules.block_craft.empty());
		if (!removing && rules.add_engrams.empty())
			return;
		AActor* owner = inventory->OwnerPrivateField();
		UClass* structure_class = APrimalStructure::GetPrivateStaticClass();
		if (owner == nullptr || structure_class == nullptr || !owner->IsA(structure_class))
			return;

		if (removing)
		{
			// Collect first: removing changes the array being walked.
			std::vector<FItemNetID> remove;
			for (UPrimalItem* item : inventory->InventoryItemsField())
			{
				if (item != nullptr && item->bIsEngram()() && DecisionFor(state, item).craft)
					remove.push_back(item->ItemIDField());
			}
			for (FItemNetID& id : remove)
				inventory->RemoveItem(&id, false, false, true, false);
			if (!remove.empty())
			{
				state.counters.recipes_removed += remove.size();
				if (state.settings.logging)
					Log::GetLog()->info("Removed {} blocked recipe(s) from {}", remove.size(), ClassName(owner->ClassPrivateField()));
			}
		}

		if (rules.add_engrams.empty())
			return;
		const std::vector<std::string> wanted = AddedRecipes(rules, ClassChain(owner->ClassPrivateField(), state.settings.include_child_classes));
		size_t added = 0;
		for (const std::string& load_path : wanted)
		{
			UClass* cls = LoadItemClass(state, load_path);
			if (cls == nullptr || DecisionFor(state, cls).craft)
				continue; // a recipe the map blocks is never added
			bool present = false;
			for (UPrimalItem* item : inventory->InventoryItemsField())
				present = present || (item != nullptr && item->bIsEngram()() && item->ClassPrivateField() == cls);
			if (present)
				continue;
			// Created outside the inventory, marked as an engram (a recipe, not the item itself), then added.
			UPrimalItem* item = UPrimalItem::AddNewItem(TSubclassOf<UPrimalItem>(cls), nullptr, false, true, 0.0f, true, 1, false, 0.0f, false,
				TSubclassOf<UPrimalItem>(), 0.0f, false, false, false, false, true, true, World());
			if (item == nullptr)
				continue;
			item->bIsEngram() = true;
			inventory->AddItemObject(item);
			++added;
		}
		if (added > 0)
		{
			state.counters.recipes_added += added;
			if (state.settings.logging)
				Log::GetLog()->info("Added {} recipe(s) to {}", added, ClassName(owner->ClassPrivateField()));
		}
	}

	// ------------------------------------------------------------------------------------------
	// Map and config
	// ------------------------------------------------------------------------------------------

	void ApplyMap(PluginState& state)
	{
		state.active = ResolveRules(state.settings, state.map_name);
		state.item_cache.Clear();
		state.place_cache.Clear();
		state.loaded_classes.clear();
		state.unequip_failed.clear();
		Log::GetLog()->info("Map {}: {} ({} rule(s) in force)", state.map_name.empty() ? std::string("not known yet") : state.map_name,
			state.active.section.empty() ? std::string("Global rules only") : "Global + Maps." + state.active.section,
			state.active.rules.Count());
	}

	// Reads config.json into `state`. On failure the old settings stay and `error` says why.
	bool LoadSettings(PluginState& state, std::string& error)
	{
		try
		{
			const std::string path = AsaApi::Tools::GetCurrentDir() + "/ArkApi/Plugins/" PROJECT_NAME "/config.json";
			std::ifstream file(path);
			if (!file.is_open())
				throw std::runtime_error("cannot open " + path);

			nlohmann::json root;
			try
			{
				// Last argument: allow // and /* */ comments in config.json.
				root = nlohmann::json::parse(file, nullptr, true, true);
			}
			catch (const nlohmann::json::exception& json_error)
			{
				throw std::runtime_error(std::string("config.json is not valid JSON: ") + json_error.what());
			}

			Settings settings = ParseSettings(root);
			for (const std::string& warning : settings.warnings)
				Log::GetLog()->warn("Config: {}", warning);

			state.settings = std::move(settings);
			state.settings_loaded = true;
			state.throttle.Clear();
			ApplyMap(state);
			return true;
		}
		catch (const std::exception& exception)
		{
			error = exception.what();
			return false;
		}
	}

	// ------------------------------------------------------------------------------------------
	// Items already equipped
	// ------------------------------------------------------------------------------------------

	void SweepPlayer(PluginState& state, AShooterPlayerController* player)
	{
		AShooterCharacter* character = player->GetPlayerCharacter();
		if (character == nullptr)
			return;
		UPrimalInventoryComponent* inventory = character->MyInventoryComponentField();

		// A blocked weapon or tool in hand goes back to the inventory.
		if (AShooterWeapon* weapon = character->CurrentWeaponField())
		{
			UPrimalItem* item = weapon->AssociatedPrimalItemField();
			if (UseBlocked(state, item))
			{
				item->UnequipWeapon(false);
				++state.counters.unequipped;
				RefusedItem(state, Action::Use, player, item);
			}
		}

		if (inventory == nullptr)
			return;

		// Collect first: unequipping changes the array being walked.
		std::vector<FItemNetID> blocked;
		for (UPrimalItem* item : inventory->EquippedItemsField())
		{
			if (UseBlocked(state, item))
				blocked.push_back(item->ItemIDField());
		}
		for (FItemNetID& id : blocked)
		{
			UPrimalItem* item = inventory->FindItem(&id, true, false, nullptr);
			if (item == nullptr || !item->bEquippedItem()())
				continue;
			const std::string item_name = ItemName(item);
			const std::string class_name = ClassName(item->ClassPrivateField());
			// The game's own way to take something off: removing a worn item with bDoDrop puts it back into the same
			// inventory. ServerEquipItem only looks at items that aren't worn, so it can't do this. `item` is not used
			// after the call: the item in the inventory is a new object.
			if (inventory->RemoveItem(&id, true, false, false, false))
			{
				++state.counters.unequipped;
				Refused(state, Action::Equip, player, item_name, class_name);
			}
			else if (state.unequip_failed.insert(class_name).second)
				Log::GetLog()->warn("{} is blocked, but the game didn't allow taking it off", class_name);
		}
	}

	void SweepPlayers(PluginState& state)
	{
		UWorld* world = World();
		if (world == nullptr || state.active.rules.block.empty())
			return;
		for (TWeakObjectPtr<APlayerController> weak : world->PlayerControllerListField())
		{
			auto* player = static_cast<AShooterPlayerController*>(weak.Get());
			if (player != nullptr)
				SweepPlayer(state, player);
		}
	}

	// ------------------------------------------------------------------------------------------
	// Timer
	// ------------------------------------------------------------------------------------------

	void OnTimer()
	{
		g_game_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
		PluginState* state = g_state.get();
		if (state == nullptr || !state->settings_loaded)
			return;
		PluginGuards::Guarded("Timer", [&]
			{
				if (!state->map_known)
				{
					if (UWorld* world = World())
					{
						FString name;
						world->GetMapName(&name);
						state->map_name = ToUtf8(name);
						state->map_known = !state->map_name.empty();
						if (state->map_known)
							ApplyMap(*state);
					}
				}
				if (state->settings.unequip_blocked)
					SweepPlayers(*state);
				if (--state->seconds_to_prune <= 0)
				{
					state->seconds_to_prune = kPruneSeconds;
					const double now = SecondsSinceStart(*state);
					state->throttle.Prune(now, kPruneSeconds);
					for (auto it = state->placing.begin(); it != state->placing.end();)
						it = now - it->second.time > kPruneSeconds ? state->placing.erase(it) : std::next(it);
				}
			}, [] {});
	}

	// ------------------------------------------------------------------------------------------
	// Commands
	// ------------------------------------------------------------------------------------------

	std::string StatusText()
	{
		const PluginState* state = g_state.get();
		if (state == nullptr)
			return "CraftControl: not running";
		if (!state->settings_loaded)
			return "CraftControl: config not loaded; fix config.json and run " + std::string(kCmdReload);
		const RuleSet& rules = state->active.rules;
		std::ostringstream out;
		out << "CraftControl on " << (state->map_name.empty() ? std::string("? (map not known yet)") : state->map_name) << ": "
			<< (state->active.section.empty() ? std::string("Global rules only") : "Global + Maps." + state->active.section)
			<< "\n  Block " << rules.block.size() << ", BlockCraft " << rules.block_craft.size() << ", BlockPlace " << rules.block_place.size()
			<< "\n  Refused since load: craft " << state->counters.craft << ", use " << state->counters.use << ", equip "
			<< state->counters.equip << ", place " << state->counters.place << "; unequipped " << state->counters.unequipped
			<< "; station recipes removed " << state->counters.recipes_removed << ", added " << state->counters.recipes_added
			<< "\n  Unequip sweep " << (state->settings.unequip_blocked ? "on" : "off") << "; " << state->item_cache.Size()
			<< " item class(es) and " << state->place_cache.Size() << " structure class(es) decided";
		return out.str();
	}

	std::string ReloadCommandText()
	{
		PluginState* state = g_state.get();
		if (state == nullptr)
			return "CraftControl reload failed: not running";
		std::string error;
		if (!LoadSettings(*state, error))
		{
			Log::GetLog()->error("Config reload failed: {}", error);
			return "CraftControl reload failed, old settings kept: " + error;
		}
		std::string text = "CraftControl reloaded: " + std::to_string(state->active.rules.Count()) + " rule(s) in force";
		if (!state->settings.warnings.empty())
			text += "; " + std::to_string(state->settings.warnings.size()) + " warning(s) in the log";
		return text;
	}

	void SendAdmin(AShooterPlayerController* player, const std::string& text, bool ok = true)
	{
		std::istringstream lines(text);
		std::string line;
		while (std::getline(lines, line))
		{
			const std::wstring wide = AsaApi::Tools::Utf8Decode(line);
			AsaApi::GetApiUtils().SendServerMessage(player, ok ? FColorList::Green : FColorList::Red, L"{}", wide.c_str());
		}
	}

	AShooterPlayerController* AdminFrom(APlayerController* controller)
	{
		auto* player = static_cast<AShooterPlayerController*>(controller);
		if (player == nullptr || !player->bIsAdmin()())
			return nullptr;
		return player;
	}

	void ConsoleStatus(APlayerController* controller, FString*, bool)
	{
		if (AShooterPlayerController* admin = AdminFrom(controller))
			SendAdmin(admin, PluginGuards::Guarded("Status", [] { return StatusText(); },
				[] { return std::string("CraftControl.Status failed; see the log"); }));
	}

	void ConsoleReload(APlayerController* controller, FString*, bool)
	{
		if (AShooterPlayerController* admin = AdminFrom(controller))
		{
			const std::string text = PluginGuards::Guarded("Reload", [] { return ReloadCommandText(); },
				[] { return std::string("CraftControl reload failed; see the log"); });
			SendAdmin(admin, text, text.find("failed") == std::string::npos);
		}
	}

	void RconReply(RCONClientConnection* connection, RCONPacket* packet, const std::string& text)
	{
		FString reply(text);
		connection->SendMessageW(packet->Id, 0, &reply);
	}

	void RconStatus(RCONClientConnection* connection, RCONPacket* packet, UWorld*)
	{
		RconReply(connection, packet, PluginGuards::Guarded("Status", [] { return StatusText(); },
			[] { return std::string("CraftControl.Status failed; see the log"); }));
	}

	void RconReload(RCONClientConnection* connection, RCONPacket* packet, UWorld*)
	{
		RconReply(connection, packet, PluginGuards::Guarded("Reload", [] { return ReloadCommandText(); },
			[] { return std::string("CraftControl reload failed; see the log"); }));
	}

	// ------------------------------------------------------------------------------------------
	// Hooks
	// ------------------------------------------------------------------------------------------

	DECLARE_HOOK(UPrimalInventoryComponent_AddToCraftQueue, void, UPrimalInventoryComponent*, UPrimalItem*,
		AShooterPlayerController*, bool, bool, float, float);

	void Hook_UPrimalInventoryComponent_AddToCraftQueue(UPrimalInventoryComponent* inventory, UPrimalItem* item,
		AShooterPlayerController* player, bool is_repair, bool repair_ignore_inventory, float repair_percentage, float repair_speed)
	{
		const bool refuse = PluginGuards::Guarded("AddToCraftQueue", [&]
			{
				PluginState* state = g_state.get();
				if (state == nullptr || is_repair || item == nullptr || !DecisionFor(*state, item).craft)
					return false;
				RefusedItem(*state, Action::Craft, player, item);
				return true;
			}, [] { return false; });
		if (refuse)
			return;
		UPrimalInventoryComponent_AddToCraftQueue_original(inventory, item, player, is_repair, repair_ignore_inventory,
			repair_percentage, repair_speed);
	}

	DECLARE_HOOK(AShooterPlayerController_ServerCraftItem_Implementation, void, AShooterPlayerController*,
		UPrimalInventoryComponent*, FItemNetID);

	// A player asks to craft (inventory, station or creature; one request per click). Checked here as well as
	// at the craft queue, because some stations craft without using the queue.
	void Hook_AShooterPlayerController_ServerCraftItem_Implementation(AShooterPlayerController* player,
		UPrimalInventoryComponent* inventory, FItemNetID item_id)
	{
		const bool refuse = PluginGuards::Guarded("ServerCraftItem", [&]
			{
				PluginState* state = g_state.get();
				if (state == nullptr)
					return false;
				// The recipe is the engram or blueprint: in the crafting inventory, or in the player's own.
				UPrimalItem* item = FindItem(inventory, item_id);
				if (item == nullptr && player != nullptr)
				{
					AShooterCharacter* character = player->GetPlayerCharacter();
					if (character != nullptr)
						item = FindItem(character->MyInventoryComponentField(), item_id);
				}
				const bool blocked = item != nullptr && DecisionFor(*state, item).craft;
				if (state->settings.log_crafts)
				{
					AActor* owner = inventory != nullptr ? inventory->OwnerPrivateField() : nullptr;
					Log::GetLog()->info("Craft request: {} | in {} | {}",
						item != nullptr ? ClassName(item->ClassPrivateField()) : std::string("(item not found)"),
						owner != nullptr ? ClassName(owner->ClassPrivateField()) : std::string("?"), blocked ? "REFUSED" : "allowed");
				}
				if (!blocked)
					return false;
				RefusedItem(*state, Action::Craft, player, item);
				return true;
			}, [] { return false; });
		if (refuse)
			return;
		AShooterPlayerController_ServerCraftItem_Implementation_original(player, inventory, item_id);
	}

	// The item an inventory holds under `id`, or nullptr.
	UPrimalItem* FindItem(UPrimalInventoryComponent* inventory, const FItemNetID& id)
	{
		return inventory != nullptr ? inventory->FindItem(&id, false, true, nullptr) : nullptr;
	}

	DECLARE_HOOK(AShooterPlayerController_ServerRequestInventoryUseItem_Implementation, void, AShooterPlayerController*,
		UPrimalInventoryComponent*, FItemNetID, int);

	void Hook_AShooterPlayerController_ServerRequestInventoryUseItem_Implementation(AShooterPlayerController* player,
		UPrimalInventoryComponent* inventory, FItemNetID item_id, int slot_index)
	{
		const bool refuse = PluginGuards::Guarded("ServerRequestInventoryUseItem", [&]
			{
				PluginState* state = g_state.get();
				if (state == nullptr || state->active.rules.block.empty())
					return false;
				UPrimalItem* item = FindItem(inventory, item_id);
				if (!UseBlocked(*state, item))
					return false;
				RefusedItem(*state, Action::Use, player, item);
				return true;
			}, [] { return false; });
		if (refuse)
			return;
		AShooterPlayerController_ServerRequestInventoryUseItem_Implementation_original(player, inventory, item_id, slot_index);
	}

	DECLARE_HOOK(AShooterPlayerController_ServerRequestInventoryUseItemWithItem_Implementation, void, AShooterPlayerController*,
		UPrimalInventoryComponent*, FItemNetID, FItemNetID, int);

	void Hook_AShooterPlayerController_ServerRequestInventoryUseItemWithItem_Implementation(AShooterPlayerController* player,
		UPrimalInventoryComponent* inventory, FItemNetID item_id1, FItemNetID item_id2, int additional_data)
	{
		const bool refuse = PluginGuards::Guarded("ServerRequestInventoryUseItemWithItem", [&]
			{
				PluginState* state = g_state.get();
				if (state == nullptr || state->active.rules.block.empty())
					return false;
				UPrimalItem* item = FindItem(inventory, item_id1);
				if (!UseBlocked(*state, item))
				{
					item = FindItem(inventory, item_id2);
					if (!UseBlocked(*state, item))
						return false;
				}
				RefusedItem(*state, Action::Use, player, item);
				return true;
			}, [] { return false; });
		if (refuse)
			return;
		AShooterPlayerController_ServerRequestInventoryUseItemWithItem_Implementation_original(player, inventory, item_id1,
			item_id2, additional_data);
	}

	DECLARE_HOOK(AShooterPlayerController_ServerRequestInventoryUseItemWithActor_Implementation, void, AShooterPlayerController*,
		AActor*, UPrimalInventoryComponent*, FItemNetID, int);

	void Hook_AShooterPlayerController_ServerRequestInventoryUseItemWithActor_Implementation(AShooterPlayerController* player,
		AActor* actor, UPrimalInventoryComponent* inventory, FItemNetID item_id, int additional_data)
	{
		const bool refuse = PluginGuards::Guarded("ServerRequestInventoryUseItemWithActor", [&]
			{
				PluginState* state = g_state.get();
				if (state == nullptr || state->active.rules.block.empty())
					return false;
				UPrimalItem* item = FindItem(inventory, item_id);
				if (!UseBlocked(*state, item))
					return false;
				RefusedItem(*state, Action::Use, player, item);
				return true;
			}, [] { return false; });
		if (refuse)
			return;
		AShooterPlayerController_ServerRequestInventoryUseItemWithActor_Implementation_original(player, actor, inventory,
			item_id, additional_data);
	}

	DECLARE_HOOK(UPrimalItem_AllowEquipItem, bool, UPrimalItem*, UPrimalInventoryComponent*);

	bool Hook_UPrimalItem_AllowEquipItem(UPrimalItem* item, UPrimalInventoryComponent* to_inventory)
	{
		const bool refuse = PluginGuards::Guarded("AllowEquipItem", [&]
			{
				PluginState* state = g_state.get();
				if (state == nullptr || state->active.rules.block.empty() || !UseBlocked(*state, item))
					return false;
				RefusedItem(*state, Action::Equip, to_inventory != nullptr ? to_inventory->GetOwnerController() : nullptr, item);
				return true;
			}, [] { return false; });
		if (refuse)
			return false;
		return UPrimalItem_AllowEquipItem_original(item, to_inventory);
	}

	// The item `player` reported placing from in the last few seconds, if it is still in their inventory.
	UPrimalItem* PlacingItem(PluginState& state, AShooterPlayerController* player)
	{
		if (player == nullptr)
			return nullptr;
		const auto found = state.placing.find(player);
		if (found == state.placing.end() || SecondsSinceStart(state) - found->second.time > kPlacingRecordSeconds)
			return nullptr;
		const FItemNetID& id = found->second.item_id;
		if (id.ItemID1 == 0 && id.ItemID2 == 0)
			return nullptr;
		AShooterCharacter* character = player->GetPlayerCharacter();
		return character != nullptr ? FindItem(character->MyInventoryComponentField(), id) : nullptr;
	}

	void RecordPlacingItem(AShooterPlayerController* player, const FItemNetID& item_id)
	{
		PluginState* state = g_state.get();
		if (state == nullptr || player == nullptr)
			return;
		state->placing[player] = PlacingRecord{ item_id, SecondsSinceStart(*state) };
	}

	// Whether placing `structure` is refused; `item_name` gets the name for the message.
	bool PlacementBlocked(PluginState& state, APrimalStructure* structure, AShooterPlayerController* player, std::string& item_name)
	{
		UClass* cls = structure->ClassPrivateField();
		if (cls == nullptr)
			return false;
		if (PlaceBlockedChain(state.active.rules, ClassChain(cls, state.settings.include_child_classes)))
		{
			item_name = ShortName(ClassName(cls));
			return true;
		}
		if (state.active.rules.block.empty())
			return false;

		// The item the player is placing from, when the client reported it: decides for every structure an
		// item can place, including variants that record a different consumed item.
		if (UPrimalItem* used = PlacingItem(state, player))
		{
			if (DecisionFor(state, used).use)
			{
				item_name = ItemName(used);
				return true;
			}
		}

		if (const PlaceEntry* known = state.place_cache.Find(cls))
		{
			item_name = known->item_name;
			return known->blocked;
		}

		AShooterCharacter* character = player != nullptr ? player->GetPlayerCharacter() : nullptr;
		UPrimalInventoryComponent* inventory = character != nullptr ? character->MyInventoryComponentField() : nullptr;

		// The item the structure uses up when placed. Every variant an item can place (size variants, tier
		// pieces, light kits) names the same item here, so this catches them all without listing each one.
		if (UClass* consumes = structure->GetConsumesPrimalItem().uClass)
		{
			PlaceEntry entry;
			entry.blocked = DecisionFor(state, consumes).use;
			entry.item_name = ShortName(ClassName(consumes));
			if (inventory != nullptr)
			{
				for (UPrimalItem* item : inventory->InventoryItemsField())
				{
					if (item != nullptr && item->ClassPrivateField() == consumes)
					{
						entry.item_name = ItemName(item);
						break;
					}
				}
			}
			state.place_cache.Store(cls, entry);
			item_name = entry.item_name;
			return entry.blocked;
		}

		// No consumed item recorded: find the item that builds this structure in the placing player's
		// inventory, once per class.
		if (inventory == nullptr)
			return false;
		for (UPrimalItem* item : inventory->InventoryItemsField())
		{
			if (item == nullptr || item->StructureToBuildField().Get() != cls)
				continue;
			PlaceEntry entry;
			entry.blocked = DecisionFor(state, item).use;
			entry.item_name = ItemName(item);
			state.place_cache.Store(cls, entry);
			item_name = entry.item_name;
			return entry.blocked;
		}
		return false;
	}

	DECLARE_HOOK(AShooterPlayerController_ServerVerifyStructurePlacementItemData_Implementation, void, AShooterPlayerController*,
		FItemNetID);

	// The client names the item it is placing from; remembered for the placement check that follows.
	void Hook_AShooterPlayerController_ServerVerifyStructurePlacementItemData_Implementation(AShooterPlayerController* player,
		FItemNetID item_id)
	{
		PluginGuards::Guarded("ServerVerifyStructurePlacementItemData", [&] { RecordPlacingItem(player, item_id); }, [] {});
		AShooterPlayerController_ServerVerifyStructurePlacementItemData_Implementation_original(player, item_id);
	}

	DECLARE_HOOK(UPrimalInventoryComponent_InitDefaultInventory, void, UPrimalInventoryComponent*);

	// A station sets up its own recipes (newly built, or the game refreshing them): bring them in line.
	void Hook_UPrimalInventoryComponent_InitDefaultInventory(UPrimalInventoryComponent* inventory)
	{
		UPrimalInventoryComponent_InitDefaultInventory_original(inventory);
		PluginGuards::Guarded("InitDefaultInventory", [&]
			{
				if (PluginState* state = g_state.get())
					SyncStationRecipes(*state, inventory);
			}, [] {});
	}

	DECLARE_HOOK(UPrimalInventoryComponent_ServerViewRemoteInventory, void, UPrimalInventoryComponent*, AShooterPlayerController*);

	// A player opens a station: stations built before a rule applied are brought in line before the player
	// sees the list.
	void Hook_UPrimalInventoryComponent_ServerViewRemoteInventory(UPrimalInventoryComponent* inventory, AShooterPlayerController* player)
	{
		PluginGuards::Guarded("ServerViewRemoteInventory", [&]
			{
				if (PluginState* state = g_state.get())
					SyncStationRecipes(*state, inventory);
			}, [] {});
		UPrimalInventoryComponent_ServerViewRemoteInventory_original(inventory, player);
	}

	DECLARE_HOOK(APrimalStructure_IsAllowedToBuild, int, APrimalStructure*, APlayerController*, UE::Math::TVector<double>,
		UE::Math::TRotator<double>, FPlacementData*, bool, UE::Math::TRotator<double>, bool, bool, APawn*);

	int Hook_APrimalStructure_IsAllowedToBuild(APrimalStructure* structure, APlayerController* controller,
		UE::Math::TVector<double> at_location, UE::Math::TRotator<double> at_rotation, FPlacementData* out_placement_data,
		bool dont_adjust_for_max_range, UE::Math::TRotator<double> player_view_rotation, bool final_placement,
		bool use_original_out_placement_data, APawn* building_pawn_override)
	{
		const int result = APrimalStructure_IsAllowedToBuild_original(structure, controller, at_location, at_rotation,
			out_placement_data, dont_adjust_for_max_range, player_view_rotation, final_placement, use_original_out_placement_data,
			building_pawn_override);

		// Only placements the game itself allows are checked; a refusal from the game stands as it is.
		if (result != kAllowedResult || structure == nullptr || g_game_thread.load(std::memory_order_relaxed) != GetCurrentThreadId())
			return result;

		const bool refuse = PluginGuards::Guarded("IsAllowedToBuild", [&]
			{
				PluginState* state = g_state.get();
				if (state == nullptr)
					return false;
				auto* player = static_cast<AShooterPlayerController*>(controller);
				std::string item_name;
				if (!PlacementBlocked(*state, structure, player, item_name))
					return false;
				if (final_placement)
					Refused(*state, Action::Place, player, item_name, ClassName(structure->ClassPrivateField()));
				return true;
			}, [] { return false; });

		if (final_placement)
		{
			PluginGuards::Guarded("LogPlacements", [&]
				{
					PluginState* state = g_state.get();
					if (state == nullptr || !state->settings.log_placements)
						return;
					auto* player = static_cast<AShooterPlayerController*>(controller);
					UPrimalItem* used = PlacingItem(*state, player);
					Log::GetLog()->info("Placement: {} | placed from {} | consumes {} | {}", ClassName(structure->ClassPrivateField()),
						used != nullptr ? ClassName(used->ClassPrivateField()) : std::string("(no recent report)"),
						ClassName(structure->GetConsumesPrimalItem().uClass), refuse ? "REFUSED" : "allowed");
				}, [] {});
		}
		return refuse ? kRefuseResult : result;
	}
} // namespace

// Called by AsaApi when the plugin is loaded.
extern "C" __declspec(dllexport) void Plugin_Init()
{
	Log::Get().Init(PROJECT_NAME);

	auto state = std::make_unique<PluginState>();
	std::string error;
	if (!LoadSettings(*state, error))
		Log::GetLog()->error("Config not loaded: {}; fix config.json and run {}", error, kCmdReload);

	// Each guard installs its hook or throws; a throw here unwinds `state`, which disables the hooks
	// already installed, and AsaApi reports the failure.
	state->hooks.emplace_back(kHookCraftRequest, &Hook_AShooterPlayerController_ServerCraftItem_Implementation,
		&AShooterPlayerController_ServerCraftItem_Implementation_original);
	state->hooks.emplace_back(kHookCraftQueue, &Hook_UPrimalInventoryComponent_AddToCraftQueue,
		&UPrimalInventoryComponent_AddToCraftQueue_original);
	state->hooks.emplace_back(kHookUseItem, &Hook_AShooterPlayerController_ServerRequestInventoryUseItem_Implementation,
		&AShooterPlayerController_ServerRequestInventoryUseItem_Implementation_original);
	state->hooks.emplace_back(kHookUseWithItem, &Hook_AShooterPlayerController_ServerRequestInventoryUseItemWithItem_Implementation,
		&AShooterPlayerController_ServerRequestInventoryUseItemWithItem_Implementation_original);
	state->hooks.emplace_back(kHookUseWithActor, &Hook_AShooterPlayerController_ServerRequestInventoryUseItemWithActor_Implementation,
		&AShooterPlayerController_ServerRequestInventoryUseItemWithActor_Implementation_original);
	state->hooks.emplace_back(kHookAllowEquip, &Hook_UPrimalItem_AllowEquipItem, &UPrimalItem_AllowEquipItem_original);
	state->hooks.emplace_back(kHookPlacingItem, &Hook_AShooterPlayerController_ServerVerifyStructurePlacementItemData_Implementation,
		&AShooterPlayerController_ServerVerifyStructurePlacementItemData_Implementation_original);
	state->hooks.emplace_back(kHookInitDefaultInventory, &Hook_UPrimalInventoryComponent_InitDefaultInventory,
		&UPrimalInventoryComponent_InitDefaultInventory_original);
	state->hooks.emplace_back(kHookViewRemoteInventory, &Hook_UPrimalInventoryComponent_ServerViewRemoteInventory,
		&UPrimalInventoryComponent_ServerViewRemoteInventory_original);
	state->hooks.emplace_back(kHookIsAllowedToBuild, &Hook_APrimalStructure_IsAllowedToBuild,
		&APrimalStructure_IsAllowedToBuild_original);

	state->registrations.push_back(PluginGuards::ConsoleCommand(kCmdStatus, &ConsoleStatus));
	state->registrations.push_back(PluginGuards::ConsoleCommand(kCmdReload, &ConsoleReload));
	state->registrations.push_back(PluginGuards::RconCommand(kCmdStatus, &RconStatus));
	state->registrations.push_back(PluginGuards::RconCommand(kCmdReload, &RconReload));
	state->registrations.push_back(PluginGuards::TimerCallback(kTimerId, &OnTimer));

	g_state = std::move(state); // published only once everything succeeded
}

// Called by AsaApi when the plugin is unloaded.
extern "C" __declspec(dllexport) void Plugin_Unload()
{
	g_state.reset(); // removes the timer and commands, then disables the hooks; safe after a failed init
}
