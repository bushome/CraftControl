// Stand-alone tests for src/CraftLogic.h. No game, server API DLL or Windows needed.
//
// Build and run from the ASA or ASE project folder (any C++20 compiler). ASA:
//   cl /std:c++20 /EHsc /I extern\AsaApi\AsaApi\Core\Public /I src tests\logic_tests.cpp && logic_tests.exe configs\config.json --shipped
//   clang++ -std=c++20 -I extern/AsaApi/AsaApi/Core/Public -I src tests/logic_tests.cpp -o logic_tests && ./logic_tests configs/config.json --shipped
// ASE: the same with extern\AseApi\version\Core\Public as the first include folder.
// With a shared API checkout, use that checkout's folder instead of extern\....
//
// The optional argument is a config.json to validate. Add --shipped after it to also check the file
// against the values of the shipped config. configs\config.commented.json holds the same values, so it
// must pass the same check.

#include <fstream>
#include <iostream>
#include <string>

#include "CraftLogic.h"

using namespace CraftControl;

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(condition) \
	do { \
		++g_checks; \
		if (!(condition)) { \
			++g_failures; \
			std::cerr << "FAILED line " << __LINE__ << ": " #condition "\n"; \
		} \
	} while (false)

static Settings Parse(const char* text)
{
	return ParseSettings(nlohmann::json::parse(text, nullptr, true, true));
}

static void TestClassKeys()
{
	const std::string key = "primalitemarmor_clothshirt_c";
	CHECK(ClassKey("PrimalItemArmor_ClothShirt_C") == key);
	CHECK(ClassKey("PrimalItemArmor_ClothShirt") == key);
	CHECK(ClassKey("  primalitemarmor_clothshirt_c ") == key);
	CHECK(ClassKey("Blueprint'/Game/PrimalEarth/CoreBlueprints/Items/Armor/Cloth/PrimalItemArmor_ClothShirt.PrimalItemArmor_ClothShirt'") == key);
	CHECK(ClassKey("BlueprintGeneratedClass'/Game/PrimalEarth/Armor/PrimalItemArmor_ClothShirt.PrimalItemArmor_ClothShirt_C'") == key);
	CHECK(ClassKey("/Game/PrimalEarth/Armor/PrimalItemArmor_ClothShirt.PrimalItemArmor_ClothShirt_C") == key);
	// A closing quote left out, as in some configs.
	CHECK(ClassKey("Blueprint'/Game/PrimalEarth/Armor/PrimalItemArmor_ClothShirt.PrimalItemArmor_ClothShirt") == key);
	// A path without the object part.
	CHECK(ClassKey("/Game/PrimalEarth/Armor/PrimalItemArmor_ClothShirt") == key);
	// Placed-structure classes, as DestroyAll takes them.
	CHECK(ClassKey("StorageBox_Huge_C") == "storagebox_huge_c");
	// Mod class names can hold a hyphen.
	CHECK(ClassKey("S-Saddle_C") == "s-saddle_c");
	CHECK(ClassKey("").empty());
	CHECK(ClassKey("   ").empty());
	CHECK(ClassKey("Not a class").empty());
	CHECK(ClassKey("Blueprint''").empty());

	CHECK(ShortName("PrimalItemArmor_ClothShirt_C") == "PrimalItemArmor_ClothShirt");
	CHECK(ShortName("Blueprint'/Game/A/PrimalItem_X.PrimalItem_X'") == "PrimalItem_X");
	CHECK(ShortName("/Game/A/PrimalItem_X.PrimalItem_X_C") == "PrimalItem_X");
	CHECK(ShortName("PrimalItem_X") == "PrimalItem_X");
}

static void TestParsing()
{
	bool threw = false;
	try { Parse("[]"); } catch (const std::exception&) { threw = true; }
	CHECK(threw);

	const Settings defaults = Parse("{}");
	CHECK(defaults.warnings.empty());
	CHECK(defaults.logging);
	CHECK(defaults.unequip_blocked);
	CHECK(defaults.include_child_classes);
	CHECK(defaults.remove_station_recipes);
	CHECK(!defaults.log_placements);
	CHECK(!defaults.log_crafts);
	CHECK(defaults.message_cooldown_seconds == 3);
	CHECK(defaults.messages.craft == "{item} can't be crafted on this map.");
	CHECK(defaults.messages.use == "{item} can't be used on this map.");
	CHECK(defaults.messages.place == "{item} can't be placed on this map.");
	CHECK(defaults.global.Empty());
	CHECK(defaults.maps.empty());

	const Settings good = Parse(R"({
		// comments are allowed
		"General": {
			"Logging": false, "UnequipBlocked": false, "IncludeChildClasses": false, "RemoveStationRecipes": false, "LogPlacements": true, "LogCrafts": true, "MessageCooldownSeconds": 10,
			"Messages": { "Craft": "No {item}", "Use": "Not here: {item} on {map}", "Place": "P" }
		},
		"Global": { "Block": [ "PrimalItem_A_C" ], "BlockCraft": [ "PrimalItem_B" ], "BlockPlace": [ "StorageBox_Huge_C" ] },
		"Maps": {
			"TheIsland_WP": { "Block": [ "Blueprint'/Game/X/PrimalItem_C.PrimalItem_C'" ] },
			"Ragnarok": { "BlockCraft": [ "PrimalItem_D_C" ] }
		} })");
	CHECK(good.warnings.empty());
	CHECK(!good.logging);
	CHECK(!good.unequip_blocked);
	CHECK(!good.include_child_classes);
	CHECK(!good.remove_station_recipes);
	CHECK(good.log_placements);
	CHECK(good.log_crafts);
	CHECK(good.message_cooldown_seconds == 10);
	CHECK(good.messages.craft == "No {item}");
	CHECK(good.messages.use == "Not here: {item} on {map}");
	CHECK(good.messages.place == "P");
	CHECK(good.global.block.count("primalitem_a_c") == 1);
	CHECK(good.global.block_craft.count("primalitem_b_c") == 1);
	CHECK(good.global.block_place.count("storagebox_huge_c") == 1);
	CHECK(good.maps.size() == 2);

	const Settings bad = Parse(R"({
		"General": { "Logging": 1, "MessageCooldownSeconds": 500, "Typo": true, "Messages": { "Craft": 5, "Other": "x" } },
		"Global": { "Block": "PrimalItem_A_C", "BlockCraft": [ 5, "two words", "PrimalItem_OK" ], "Extra": [] },
		"Maps": { "": {}, "A": [], "Island": {}, "island": { "Block": [ "X" ] } },
		"Unknown": {} })");
	CHECK(bad.logging);                           // default kept
	CHECK(bad.message_cooldown_seconds == 3);     // out of range
	CHECK(bad.messages.craft == Messages{}.craft);
	CHECK(bad.global.block.empty());              // not a list
	CHECK(bad.global.block_craft.size() == 1);    // only the good entry
	CHECK(bad.global.block_craft.count("primalitem_ok_c") == 1);
	CHECK(bad.maps.size() == 2);                  // "A" (empty rules) and "Island"; "" and the duplicate dropped
	// Logging, cooldown, Typo, Messages.Craft, Messages.Other, Block, BlockCraft x2, Extra,
	// empty map name, A not an object, duplicate island, Unknown section.
	CHECK(bad.warnings.size() == 13);

	const Settings not_objects = Parse(R"({ "General": [], "Maps": [] })");
	CHECK(not_objects.warnings.size() == 2);
}

static void TestMaps()
{
	const Settings settings = Parse(R"({
		"Global": { "Block": [ "Global_Item" ] },
		"Maps": {
			"TheIsland_WP": { "Block": [ "Island_Item" ], "BlockPlace": [ "Island_Box_C" ] },
			"Ragnarok": { "BlockCraft": [ "Rag_Item" ] }
		} })");

	CHECK(FindMapSection(settings, "TheIsland_WP") != nullptr);
	CHECK(FindMapSection(settings, "theisland_wp") != nullptr);
	CHECK(FindMapSection(settings, "TheIsland") != nullptr);     // ASE spelling finds the _WP entry
	CHECK(FindMapSection(settings, "Ragnarok_WP") != nullptr);   // and the other way round
	CHECK(FindMapSection(settings, "ScorchedEarth_WP") == nullptr);
	CHECK(FindMapSection(settings, "") == nullptr);

	const ActiveRules island = ResolveRules(settings, "TheIsland_WP");
	CHECK(island.section == "TheIsland_WP");
	CHECK(island.rules.block.count("global_item_c") == 1);
	CHECK(island.rules.block.count("island_item_c") == 1);
	CHECK(island.rules.block_place.count("island_box_c") == 1);
	CHECK(island.rules.block_craft.empty());

	const ActiveRules other = ResolveRules(settings, "Aberration_WP");
	CHECK(other.section.empty());
	CHECK(other.rules.block.size() == 1);
	CHECK(other.rules.block.count("island_item_c") == 0);

	const Decision global_item = Decide(island.rules, ClassKey("Global_Item_C"));
	CHECK(global_item.craft && global_item.use);
	const Decision free_item = Decide(island.rules, ClassKey("Rag_Item_C"));
	CHECK(!free_item.craft && !free_item.use);

	const ActiveRules rag = ResolveRules(settings, "Ragnarok_WP");
	const Decision craft_only = Decide(rag.rules, ClassKey("Rag_Item_C"));
	CHECK(craft_only.craft && !craft_only.use);
	CHECK(!Decide(rag.rules, "").craft);

	CHECK(PlaceBlocked(island.rules, ClassKey("Island_Box_C")));
	CHECK(!PlaceBlocked(rag.rules, ClassKey("Island_Box_C")));
	CHECK(!PlaceBlocked(island.rules, ""));

	// A mod's child of a listed class: its own key first, then its parents'.
	const std::vector<std::string> mod_forge = { ClassKey("CS_Forge_C"), ClassKey("Forge_C"), ClassKey("PrimalStructureItemContainer") };
	const Settings parents = Parse(R"({ "Maps": { "TheIsland_WP": {
		"Block": [ "PrimalItemStructure_Forge_C" ], "BlockCraft": [ "PrimalItemArmor_Base_C" ], "BlockPlace": [ "Forge_C" ] } } })");
	const ActiveRules parent_rules = ResolveRules(parents, "TheIsland_WP");
	CHECK(PlaceBlockedChain(parent_rules.rules, mod_forge));
	CHECK(!PlaceBlocked(parent_rules.rules, mod_forge[0]));       // the child's own name isn't listed
	CHECK(!PlaceBlockedChain(parent_rules.rules, { ClassKey("CS_Fabricator_C"), ClassKey("Fabricator_C") }));
	CHECK(!PlaceBlockedChain(parent_rules.rules, {}));
	const Decision mod_item = DecideChain(parent_rules.rules, { ClassKey("PrimalItemStructure_CS_Forge_C"), ClassKey("PrimalItemStructure_Forge_C") });
	CHECK(mod_item.craft && mod_item.use);
	const Decision mod_armor = DecideChain(parent_rules.rules, { ClassKey("CS_Shirt_C"), ClassKey("PrimalItemArmor_Base_C") });
	CHECK(mod_armor.craft && !mod_armor.use);
	CHECK(!DecideChain(parent_rules.rules, {}).craft);
}

static void TestAddEngrams()
{
	const std::string scanner = "Blueprint'/ImprovedGeneScanner/Items/PrimalItem_ImprovedGeneScanner.PrimalItem_ImprovedGeneScanner'";
	CHECK(LoadPath("/ImprovedGeneScanner/Items/PrimalItem_ImprovedGeneScanner.PrimalItem_ImprovedGeneScanner") == scanner);
	CHECK(LoadPath("/ImprovedGeneScanner/Items/PrimalItem_ImprovedGeneScanner.PrimalItem_ImprovedGeneScanner_C") == scanner);
	CHECK(LoadPath(scanner) == scanner);
	CHECK(LoadPath("/ImprovedGeneScanner/Items/PrimalItem_ImprovedGeneScanner") == scanner);
	CHECK(LoadPath("PrimalItem_ImprovedGeneScanner_C").empty());
	CHECK(LoadPath("").empty());

	const Settings settings = Parse(R"({
		"Global": { "AddEngrams": { "Forge_C": [ "/Game/A/PrimalItem_A.PrimalItem_A" ] } },
		"Maps": { "Dragontopia_WP": { "AddEngrams": {
			"CKF_Utility_Tilt_Hammer_C": [ "/ImprovedGeneScanner/Items/PrimalItem_ImprovedGeneScanner.PrimalItem_ImprovedGeneScanner" ],
			"Forge_C": [ "/Game/A/PrimalItem_A.PrimalItem_A", "/Game/B/PrimalItem_B" ] } } } })");
	CHECK(settings.warnings.empty());
	const ActiveRules active = ResolveRules(settings, "Dragontopia_WP");
	CHECK(active.rules.add_engrams.size() == 2);
	CHECK(active.rules.AddedRecipeCount() == 3);   // Forge_C's A appears in both sections, counted once
	CHECK(AddedRecipes(active.rules, { ClassKey("CKF_Utility_Tilt_Hammer_C") }).size() == 1);
	CHECK(AddedRecipes(active.rules, { ClassKey("CKF_Utility_Tilt_Hammer_C") })[0] == scanner);
	// A child station: its own key first, then the listed parent's.
	CHECK(AddedRecipes(active.rules, { ClassKey("CS_Forge_C"), ClassKey("Forge_C") }).size() == 2);
	CHECK(AddedRecipes(active.rules, { ClassKey("Fabricator_C") }).empty());
	CHECK(ResolveRules(settings, "TheIsland_WP").rules.AddedRecipeCount() == 1);

	const Settings bad = Parse(R"({ "Global": { "AddEngrams": {
		"Tilt Hammer": [ "/Game/A/PrimalItem_A.PrimalItem_A" ],
		"Forge_C": [ "PrimalItem_A_C", 5 ],
		"Smithy_C": "x" } } })");
	CHECK(bad.warnings.size() == 4);   // bad station name, bare class name, not text, not a list
	CHECK(bad.global.add_engrams.empty());
	const Settings not_object = Parse(R"({ "Global": { "AddEngrams": [] } })");
	CHECK(not_object.warnings.size() == 1);
}

static void TestMessages()
{
	CHECK(FormatMessage("{item} can't be used on this map.", "Cloth Shirt", "TheIsland_WP") == "Cloth Shirt can't be used on this map.");
	CHECK(FormatMessage("No {item} on {map}, {item}!", "X", "M") == "No X on M, X!");
	CHECK(FormatMessage("plain", "X", "M") == "plain");
	CHECK(FormatMessage("{ite", "X", "M") == "{ite");
	CHECK(FormatMessage("", "X", "M").empty());

	MessageThrottle throttle;
	CHECK(throttle.Allow(1, 100.0, 3));
	CHECK(!throttle.Allow(1, 101.0, 3));
	CHECK(throttle.Allow(2, 101.0, 3));
	CHECK(throttle.Allow(1, 103.0, 3));
	CHECK(throttle.Allow(1, 103.1, 0));  // no cooldown
	throttle.Prune(200.0, 60.0);
	CHECK(throttle.Size() == 0);
}

static void TestConfigFile(const std::string& path, bool shipped_expectations)
{
	std::ifstream file(path);
	if (!file.is_open())
	{
		++g_failures;
		std::cerr << "FAILED: cannot open " << path << "\n";
		return;
	}

	Settings settings;
	try
	{
		settings = ParseSettings(nlohmann::json::parse(file, nullptr, true, true));
	}
	catch (const std::exception& error)
	{
		++g_failures;
		std::cerr << "FAILED: " << path << ": " << error.what() << "\n";
		return;
	}
	for (const std::string& warning : settings.warnings)
		std::cout << path << ": warning: " << warning << "\n";

	if (!shipped_expectations)
		return;

	CHECK(settings.warnings.empty());
	CHECK(settings.logging);
	CHECK(settings.unequip_blocked);
	CHECK(settings.include_child_classes);
	CHECK(settings.remove_station_recipes);
	CHECK(!settings.log_placements);
	CHECK(!settings.log_crafts);
	CHECK(settings.message_cooldown_seconds == 3);
	CHECK(settings.messages.craft == Messages{}.craft);
	CHECK(settings.messages.use == Messages{}.use);
	CHECK(settings.messages.place == Messages{}.place);
	CHECK(settings.global.Empty());
	CHECK(settings.maps.size() == 1);
	CHECK(settings.maps.size() == 1 && settings.maps[0].name == "TheIsland_WP");
	CHECK(settings.maps.size() == 1 && settings.maps[0].rules.Empty());
}

int main(int argc, char** argv)
{
	TestClassKeys();
	TestParsing();
	TestMaps();
	TestAddEngrams();
	TestMessages();
	if (argc > 1)
		TestConfigFile(argv[1], argc > 2 && std::string(argv[2]) == "--shipped");

	std::cout << g_checks - g_failures << "/" << g_checks << " checks passed\n";
	return g_failures == 0 ? 0 : 1;
}
