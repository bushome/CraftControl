#pragma once

// Pure logic for CraftControl: config parsing, class-name matching, per-map rule selection, player
// messages and message throttling.
//
// No dependency on the game or on server API types (only on the nlohmann json.hpp that ships with
// both AsaApi and AseApi), so it compiles and unit-tests on any machine. The same file is used by the
// ASA and ASE builds. See tests/logic_tests.cpp.

#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "json.hpp"

namespace CraftControl
{
	constexpr int kMaxMessageCooldownSeconds = 60;

	inline std::string ToLower(std::string_view text)
	{
		std::string out(text);
		for (char& c : out)
			c = static_cast<char>((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
		return out;
	}

	inline std::string Trim(std::string_view text)
	{
		size_t begin = 0;
		size_t end = text.size();
		while (begin < end && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r' || text[begin] == '\n'))
			++begin;
		while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r' || text[end - 1] == '\n'))
			--end;
		return std::string(text.substr(begin, end - begin));
	}

	inline bool EqualsNoCase(std::string_view a, std::string_view b)
	{
		return a.size() == b.size() && ToLower(a) == ToLower(b);
	}

	// One form for every way a class is written, for comparing. All of these:
	//   PrimalItemArmor_ClothShirt_C
	//   PrimalItemArmor_ClothShirt
	//   Blueprint'/Game/PrimalEarth/.../PrimalItemArmor_ClothShirt.PrimalItemArmor_ClothShirt'
	//   /Game/PrimalEarth/.../PrimalItemArmor_ClothShirt.PrimalItemArmor_ClothShirt_C
	// become "primalitemarmor_clothshirt_c", the lower-case name of the class the game creates.
	// Empty when the text holds no usable name.
	inline std::string ClassKey(std::string_view text)
	{
		std::string name = Trim(text);
		const size_t open = name.find('\'');
		if (open != std::string::npos)
		{
			const size_t close = name.find('\'', open + 1);
			name = name.substr(open + 1, close == std::string::npos ? std::string::npos : close - open - 1);
		}
		if (name.find('/') != std::string::npos)
		{
			const size_t dot = name.rfind('.');
			const size_t slash = name.rfind('/');
			name = dot != std::string::npos && dot > slash ? name.substr(dot + 1) : name.substr(slash + 1);
		}
		name = ToLower(Trim(name));
		if (name.empty())
			return {};
		for (char c : name)
		{
			const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
			if (!ok)
				return {};
		}
		if (name.size() < 2 || name.compare(name.size() - 2, 2, "_c") != 0)
			name += "_c";
		return name;
	}

	// The form the game's class loader takes for a full asset path:
	//   /Mod/Items/PrimalItem_X.PrimalItem_X   ->  Blueprint'/Mod/Items/PrimalItem_X.PrimalItem_X'
	// Also accepts the Blueprint'...' form, a trailing _C, and a path without the object part. Empty when the
	// text is not a path (a bare class name can't be loaded).
	inline std::string LoadPath(std::string_view text)
	{
		std::string path = Trim(text);
		const size_t open = path.find('\'');
		if (open != std::string::npos)
		{
			const size_t close = path.find('\'', open + 1);
			path = path.substr(open + 1, close == std::string::npos ? std::string::npos : close - open - 1);
		}
		path = Trim(path);
		if (path.size() > 2 && (path.compare(path.size() - 2, 2, "_C") == 0 || path.compare(path.size() - 2, 2, "_c") == 0))
			path.resize(path.size() - 2);
		if (path.empty() || path[0] != '/' || path.find(' ') != std::string::npos)
			return {};
		const size_t slash = path.rfind('/');
		if (path.find('.', slash) == std::string::npos)
			path += "." + path.substr(slash + 1);
		return "Blueprint'" + path + "'";
	}

	// A class name for people: no path, no _C.
	inline std::string ShortName(std::string_view text)
	{
		std::string name = Trim(text);
		const size_t open = name.find('\'');
		if (open != std::string::npos)
		{
			const size_t close = name.find('\'', open + 1);
			name = name.substr(open + 1, close == std::string::npos ? std::string::npos : close - open - 1);
		}
		if (name.find('/') != std::string::npos)
		{
			const size_t dot = name.rfind('.');
			const size_t slash = name.rfind('/');
			name = dot != std::string::npos && dot > slash ? name.substr(dot + 1) : name.substr(slash + 1);
		}
		if (name.size() > 2 && (name.compare(name.size() - 2, 2, "_C") == 0 || name.compare(name.size() - 2, 2, "_c") == 0))
			name.resize(name.size() - 2);
		return name;
	}

	// The rules of one config section (Global or one map).
	struct RuleSet
	{
		std::unordered_set<std::string> block;       // item classes: no crafting, use, equipping or placing
		std::unordered_set<std::string> block_craft; // item classes: no crafting only
		std::unordered_set<std::string> block_place; // placed-structure classes: no placing
		// Placed-structure class key -> item load paths (LoadPath form) added to that station's own recipes.
		std::map<std::string, std::vector<std::string>> add_engrams;

		[[nodiscard]] size_t AddedRecipeCount() const
		{
			size_t count = 0;
			for (const auto& entry : add_engrams)
				count += entry.second.size();
			return count;
		}
		[[nodiscard]] bool Empty() const { return block.empty() && block_craft.empty() && block_place.empty() && add_engrams.empty(); }
		[[nodiscard]] size_t Count() const { return block.size() + block_craft.size() + block_place.size() + AddedRecipeCount(); }

		void Merge(const RuleSet& other)
		{
			block.insert(other.block.begin(), other.block.end());
			block_craft.insert(other.block_craft.begin(), other.block_craft.end());
			block_place.insert(other.block_place.begin(), other.block_place.end());
			for (const auto& [station, items] : other.add_engrams)
			{
				std::vector<std::string>& mine = add_engrams[station];
				for (const std::string& item : items)
				{
					bool have = false;
					for (const std::string& existing : mine)
						have = have || existing == item;
					if (!have)
						mine.push_back(item);
				}
			}
		}
	};

	struct MapSection
	{
		std::string name; // as written in the config
		RuleSet rules;
	};

	struct Messages
	{
		std::string craft = "{item} can't be crafted on this map.";
		std::string use = "{item} can't be used on this map.";
		std::string place = "{item} can't be placed on this map.";
	};

	struct Settings
	{
		bool logging = true;
		bool unequip_blocked = true;
		bool include_child_classes = true; // a listed class also covers every class made from it (mods' variants)
		bool remove_station_recipes = true; // take crafting-blocked recipes out of stations' own recipe lists
		bool log_placements = false;       // test aid: log every final placement check with what decided it
		bool log_crafts = false;           // test aid: log every craft request with what decided it
		int message_cooldown_seconds = 3;
		Messages messages;
		RuleSet global;
		std::vector<MapSection> maps;
		std::vector<std::string> warnings;
	};

	namespace Detail
	{
		inline void ReadClassList(const nlohmann::json& section, const char* key, const std::string& where,
			std::unordered_set<std::string>& out, std::vector<std::string>& warnings)
		{
			const auto found = section.find(key);
			if (found == section.end())
				return;
			if (!found->is_array())
			{
				warnings.push_back(where + "." + key + " must be a list of class names; ignored");
				return;
			}
			for (const nlohmann::json& entry : *found)
			{
				if (!entry.is_string())
				{
					warnings.push_back(where + "." + key + ": an entry that is not text was ignored");
					continue;
				}
				const std::string key_text = ClassKey(entry.get<std::string>());
				if (key_text.empty())
				{
					warnings.push_back(where + "." + key + ": \"" + entry.get<std::string>() + "\" is not a class name; ignored");
					continue;
				}
				out.insert(key_text);
			}
		}

		// "AddEngrams": { "<placed structure class>": [ "<full item path>", ... ] }
		inline void ReadAddEngrams(const nlohmann::json& section, const std::string& where,
			std::map<std::string, std::vector<std::string>>& out, std::vector<std::string>& warnings)
		{
			const auto found = section.find("AddEngrams");
			if (found == section.end())
				return;
			const std::string here = where + ".AddEngrams";
			if (!found->is_object())
			{
				warnings.push_back(here + " must be an object of station class -> list of item paths; ignored");
				return;
			}
			for (auto it = found->begin(); it != found->end(); ++it)
			{
				const std::string station = ClassKey(it.key());
				if (station.empty())
				{
					warnings.push_back(here + ": \"" + it.key() + "\" is not a class name; ignored");
					continue;
				}
				if (!it.value().is_array())
				{
					warnings.push_back(here + "." + it.key() + " must be a list of item paths; ignored");
					continue;
				}
				std::vector<std::string>& items = out[station];
				for (const nlohmann::json& entry : it.value())
				{
					const std::string text = entry.is_string() ? entry.get<std::string>() : std::string();
					const std::string path = LoadPath(text);
					if (path.empty())
					{
						warnings.push_back(here + "." + it.key() + ": \"" + text + "\" needs the item's full path, e.g. " +
							"/Mod/Items/PrimalItem_X.PrimalItem_X; ignored");
						continue;
					}
					bool have = false;
					for (const std::string& existing : items)
						have = have || existing == path;
					if (!have)
						items.push_back(path);
				}
				if (items.empty())
					out.erase(station);
			}
		}

		inline RuleSet ReadRuleSet(const nlohmann::json& section, const std::string& where, std::vector<std::string>& warnings)
		{
			RuleSet rules;
			if (!section.is_object())
			{
				warnings.push_back(where + " must be an object; ignored");
				return rules;
			}
			for (auto it = section.begin(); it != section.end(); ++it)
			{
				if (it.key() != "Block" && it.key() != "BlockCraft" && it.key() != "BlockPlace" && it.key() != "AddEngrams")
					warnings.push_back(where + "." + it.key() + " is not a known setting; ignored");
			}
			ReadClassList(section, "Block", where, rules.block, warnings);
			ReadClassList(section, "BlockCraft", where, rules.block_craft, warnings);
			ReadClassList(section, "BlockPlace", where, rules.block_place, warnings);
			ReadAddEngrams(section, where, rules.add_engrams, warnings);
			return rules;
		}

		inline void ReadBool(const nlohmann::json& section, const char* key, const std::string& where, bool& out,
			std::vector<std::string>& warnings)
		{
			const auto found = section.find(key);
			if (found == section.end())
				return;
			if (!found->is_boolean())
			{
				warnings.push_back(where + "." + key + " must be true or false; default kept");
				return;
			}
			out = found->get<bool>();
		}

		inline void ReadText(const nlohmann::json& section, const char* key, const std::string& where, std::string& out,
			std::vector<std::string>& warnings)
		{
			const auto found = section.find(key);
			if (found == section.end())
				return;
			if (!found->is_string())
			{
				warnings.push_back(where + "." + key + " must be text; default kept");
				return;
			}
			out = found->get<std::string>();
		}
	}

	// Throws std::runtime_error when the root is not an object. Anything else wrong is a warning and
	// the setting keeps its default.
	inline Settings ParseSettings(const nlohmann::json& root)
	{
		if (!root.is_object())
			throw std::runtime_error("the config must be a JSON object");

		Settings settings;
		auto& warnings = settings.warnings;

		for (auto it = root.begin(); it != root.end(); ++it)
		{
			if (it.key() != "General" && it.key() != "Global" && it.key() != "Maps")
				warnings.push_back(it.key() + " is not a known section; ignored");
		}

		if (const auto general = root.find("General"); general != root.end())
		{
			if (!general->is_object())
				warnings.push_back("General must be an object; defaults used");
			else
			{
				for (auto it = general->begin(); it != general->end(); ++it)
				{
					if (it.key() != "Logging" && it.key() != "UnequipBlocked" && it.key() != "IncludeChildClasses" &&
						it.key() != "RemoveStationRecipes" &&
						it.key() != "LogPlacements" && it.key() != "LogCrafts" && it.key() != "MessageCooldownSeconds" &&
						it.key() != "Messages")
						warnings.push_back("General." + it.key() + " is not a known setting; ignored");
				}
				Detail::ReadBool(*general, "Logging", "General", settings.logging, warnings);
				Detail::ReadBool(*general, "UnequipBlocked", "General", settings.unequip_blocked, warnings);
				Detail::ReadBool(*general, "IncludeChildClasses", "General", settings.include_child_classes, warnings);
				Detail::ReadBool(*general, "RemoveStationRecipes", "General", settings.remove_station_recipes, warnings);
				Detail::ReadBool(*general, "LogPlacements", "General", settings.log_placements, warnings);
				Detail::ReadBool(*general, "LogCrafts", "General", settings.log_crafts, warnings);
				if (const auto cooldown = general->find("MessageCooldownSeconds"); cooldown != general->end())
				{
					if (!cooldown->is_number_integer() || cooldown->get<long long>() < 0 || cooldown->get<long long>() > kMaxMessageCooldownSeconds)
						warnings.push_back("General.MessageCooldownSeconds must be a whole number from 0 to " +
							std::to_string(kMaxMessageCooldownSeconds) + "; default kept");
					else
						settings.message_cooldown_seconds = static_cast<int>(cooldown->get<long long>());
				}
				if (const auto messages = general->find("Messages"); messages != general->end())
				{
					if (!messages->is_object())
						warnings.push_back("General.Messages must be an object; defaults used");
					else
					{
						for (auto it = messages->begin(); it != messages->end(); ++it)
						{
							if (it.key() != "Craft" && it.key() != "Use" && it.key() != "Place")
								warnings.push_back("General.Messages." + it.key() + " is not a known message; ignored");
						}
						Detail::ReadText(*messages, "Craft", "General.Messages", settings.messages.craft, warnings);
						Detail::ReadText(*messages, "Use", "General.Messages", settings.messages.use, warnings);
						Detail::ReadText(*messages, "Place", "General.Messages", settings.messages.place, warnings);
					}
				}
			}
		}

		if (const auto global = root.find("Global"); global != root.end())
			settings.global = Detail::ReadRuleSet(*global, "Global", warnings);

		if (const auto maps = root.find("Maps"); maps != root.end())
		{
			if (!maps->is_object())
				warnings.push_back("Maps must be an object with one entry per map name; ignored");
			else
			{
				for (auto it = maps->begin(); it != maps->end(); ++it)
				{
					const std::string name = Trim(it.key());
					if (name.empty())
					{
						warnings.push_back("Maps: an entry with an empty map name was ignored");
						continue;
					}
					bool duplicate = false;
					for (const MapSection& existing : settings.maps)
						duplicate = duplicate || EqualsNoCase(existing.name, name);
					if (duplicate)
					{
						warnings.push_back("Maps." + name + " appears more than once; the first one is used");
						continue;
					}
					settings.maps.push_back({ name, Detail::ReadRuleSet(it.value(), "Maps." + name, warnings) });
				}
			}
		}

		return settings;
	}

	// The map section for a map name, or nullptr. Matching ignores case, and "TheIsland" and
	// "TheIsland_WP" find each other (ASA map names end in _WP, ASE ones don't).
	inline const MapSection* FindMapSection(const Settings& settings, std::string_view map_name)
	{
		const auto without_wp = [](std::string_view name)
		{
			std::string text = ToLower(Trim(name));
			if (text.size() > 3 && text.compare(text.size() - 3, 3, "_wp") == 0)
				text.resize(text.size() - 3);
			return text;
		};
		for (const MapSection& section : settings.maps)
		{
			if (EqualsNoCase(section.name, Trim(map_name)))
				return &section;
		}
		const std::string wanted = without_wp(map_name);
		if (wanted.empty())
			return nullptr;
		for (const MapSection& section : settings.maps)
		{
			if (without_wp(section.name) == wanted)
				return &section;
		}
		return nullptr;
	}

	// The rules in force on one map: Global plus the map's own section.
	struct ActiveRules
	{
		RuleSet rules;
		std::string section; // the map section used, empty when only Global applies
	};

	inline ActiveRules ResolveRules(const Settings& settings, std::string_view map_name)
	{
		ActiveRules active;
		active.rules = settings.global;
		if (const MapSection* section = FindMapSection(settings, map_name))
		{
			active.rules.Merge(section->rules);
			active.section = section->name;
		}
		return active;
	}

	// What may not be done with items of one class.
	struct Decision
	{
		bool craft = false; // crafting refused
		bool use = false;   // using, equipping and placing refused
	};

	inline Decision Decide(const RuleSet& rules, const std::string& class_key)
	{
		Decision decision;
		if (class_key.empty())
			return decision;
		decision.use = rules.block.count(class_key) != 0;
		decision.craft = decision.use || rules.block_craft.count(class_key) != 0;
		return decision;
	}

	inline bool PlaceBlocked(const RuleSet& rules, const std::string& structure_key)
	{
		return !structure_key.empty() && rules.block_place.count(structure_key) != 0;
	}

	// The same decisions for a class given with its parents: `chain` holds the class's own key first,
	// then its parent's, and so on. A rule on any of them counts, so listing a vanilla class also covers
	// a mod's child of it. With an empty chain nothing is refused.
	inline Decision DecideChain(const RuleSet& rules, const std::vector<std::string>& chain)
	{
		Decision decision;
		for (const std::string& key : chain)
		{
			const Decision one = Decide(rules, key);
			decision.craft = decision.craft || one.craft;
			decision.use = decision.use || one.use;
		}
		return decision;
	}

	// The recipes to add to a station, given its class chain (own key first, then parents').
	inline std::vector<std::string> AddedRecipes(const RuleSet& rules, const std::vector<std::string>& chain)
	{
		std::vector<std::string> out;
		for (const std::string& key : chain)
		{
			const auto found = rules.add_engrams.find(key);
			if (found == rules.add_engrams.end())
				continue;
			for (const std::string& item : found->second)
			{
				bool have = false;
				for (const std::string& existing : out)
					have = have || existing == item;
				if (!have)
					out.push_back(item);
			}
		}
		return out;
	}

	inline bool PlaceBlockedChain(const RuleSet& rules, const std::vector<std::string>& chain)
	{
		for (const std::string& key : chain)
		{
			if (PlaceBlocked(rules, key))
				return true;
		}
		return false;
	}

	// Replaces {item} and {map} in a message.
	inline std::string FormatMessage(std::string_view message, std::string_view item, std::string_view map)
	{
		std::string out;
		out.reserve(message.size() + item.size());
		for (size_t i = 0; i < message.size();)
		{
			if (message.compare(i, 6, "{item}") == 0)
			{
				out += item;
				i += 6;
			}
			else if (message.compare(i, 5, "{map}") == 0)
			{
				out += map;
				i += 5;
			}
			else
				out += message[i++];
		}
		return out;
	}

	// At most one message per player per cooldown, so a hook that fires several times for one click
	// (or a client that keeps retrying) doesn't flood the screen.
	class MessageThrottle
	{
	public:
		// True when a message may be sent to `player` at time `now_seconds`, and records it.
		bool Allow(std::uint64_t player, double now_seconds, int cooldown_seconds)
		{
			if (cooldown_seconds <= 0)
				return true;
			const auto found = last_.find(player);
			if (found != last_.end() && now_seconds - found->second < cooldown_seconds)
				return false;
			last_[player] = now_seconds;
			return true;
		}

		// Drops entries older than `max_age_seconds`, so the map doesn't grow with every player seen.
		void Prune(double now_seconds, double max_age_seconds)
		{
			for (auto it = last_.begin(); it != last_.end();)
			{
				if (now_seconds - it->second > max_age_seconds)
					it = last_.erase(it);
				else
					++it;
			}
		}

		void Clear() { last_.clear(); }
		[[nodiscard]] size_t Size() const { return last_.size(); }

	private:
		std::unordered_map<std::uint64_t, double> last_;
	};
}
