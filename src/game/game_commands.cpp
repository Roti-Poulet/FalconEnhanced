// The commands of the game that Falcon can run: the typed text is parsed with the game's own command tree (command_tree.hpp), then the commands that mean something
// in a world without a server are carried out. The ones that need what Falcon does not have (scoreboards, teams, functions, the world border, ...) say so.
#include "falcon/audio/sound_source.hpp"
#include "falcon/game/command_tree.hpp"
#include "falcon/game/game_rules.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/overlays.hpp"
#include "falcon/text/styled_text.hpp"
#include "falcon/util/log.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/loot.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/recipes.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>

namespace falcon {

namespace {

constexpr const char* kSection = "\xC2\xA7";

// How far a position may be from zero vertically: the game's own bound, two million chunks up or down.
constexpr double kWorldEdge = 20'000'000.0;

std::string lowerCase(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string stripNamespace(std::string s) {
    if (s.rfind("minecraft:", 0) == 0) s.erase(0, 10);
    return s;
}

// "Gave %s %s to %s" with its arguments: %s (and %1$s ...) in order.
std::string fill(std::string pattern, const std::vector<std::string>& args) {
    std::string out;
    std::size_t next = 0;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] != '%' || i + 1 >= pattern.size()) {
            out += pattern[i];
            continue;
        }
        if (pattern[i + 1] == '%') {
            out += '%';
            ++i;
        } else if (pattern[i + 1] == 's') {
            if (next < args.size()) out += args[next++];
            ++i;
        } else if (std::isdigit(static_cast<unsigned char>(pattern[i + 1])) && i + 3 < pattern.size() && pattern[i + 2] == '$' && pattern[i + 3] == 's') {
            const std::size_t n = static_cast<std::size_t>(pattern[i + 1] - '1');
            if (n < args.size()) out += args[n];
            i += 3;
        } else {
            out += pattern[i];
        }
    }
    return out;
}

std::string decimals(double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%f", v);
    return buf;
}

// The name a biome is shown by ("Plains"): the game's own key for it, from the id with or without its namespace.
std::string biomeNameKey(const std::string& id) { return "biome." + (id.rfind("minecraft:", 0) == 0 ? id : "minecraft:" + id); }

// "minecraft:stone", "stone 5" or "stone[foo=bar]" (the count and the components are read as far as the name is concerned) -> a stack of that item.
ItemStack itemStackArg(const std::string& text) {
    std::string id = text.substr(0, text.find_first_of("[{ "));
    int count = 1;
    const std::size_t space = text.find(' ');
    if (space != std::string::npos) count = std::max(1, std::atoi(text.c_str() + space + 1));
    const auto item = itemRegistry().find(id);
    if (!item || *item == Item::Air) return ItemStack();
    return ItemStack(*item, count);
}

// The ids in one registry of the game's own data (registries.json: mob effects, particles, sound events, attributes ...), fully qualified and sorted.
// Empty when that registry is not in the file (the biomes, enchantments and dimensions are not: their data is a folder each).
std::vector<std::string> gameRegistry(const std::filesystem::path& dataRoot, const std::string& registry) {
    std::vector<std::string> names;
    std::ifstream in(dataRoot / "registries.json", std::ios::binary);
    if (!in) return names;
    const nlohmann::json doc = nlohmann::json::parse(in, nullptr, false);
    if (!doc.is_object()) return names;
    const auto found = doc.find(registry);
    if (found == doc.end()) return names;
    const auto entries = found->find("entries");
    if (entries == found->end() || !entries->is_object()) return names;
    for (auto it = entries->begin(); it != entries->end(); ++it) names.push_back(it.key());
    std::sort(names.begin(), names.end());
    return names;
}

// The game's game rules and their defaults live in game_rules.hpp: /gamerule, the Edit Game Rules screens and the level.dat of a new world all read them there.

}  // namespace

// ---------------------------------------------------------------------------------------------------------------

struct CommandRunner {
    explicit CommandRunner(GameSession& session, std::string commandName = std::string()) : s(session), command(std::move(commandName)) {}

    GameSession& s;
    std::vector<std::string> literals;                       // the words typed as they are
    std::vector<std::pair<std::string, std::string>> args;   // argument node name -> its text
    std::string command;                                     // "give"
    // Who and where the command is run from: the player who typed it, or what /execute's `as` and `positioned` left. Relative ~ coordinates
    // and the distance selector are measured from here, and @s is this entity.
    bool selfIsPlayer = true;
    int selfMob = 0;
    std::string selfName;  // the executor's name when it is a mob ("Zombie"), empty for the player
    GameSession::CommandOrigin origin;

    // ---- output ----
    void say(const std::string& text) { s.addChatMessage(text); }
    void fail(const std::string& text) { s.addChatMessage(std::string(kSection) + "c" + text); }
    [[nodiscard]] std::string tr(const std::string& key, const std::vector<std::string>& values = {}) const { return fill(s.services_.language.get(key), values); }
    // A command Falcon does not carry out. The game part it would need is named rather than said to be missing: a player reading the chat learns which
    // place in the game it belongs to, and which ones are simply not reimplemented.
    void unsupported(const std::string& what) {
        std::string name = what.rfind("/", 0) == 0 ? what.substr(1) : what;
        if (const std::size_t space = name.find(' '); space != std::string::npos) name.erase(space);
        const char* needs = "a part of the game Falcon does not have";
        if (name == "scoreboard" || name == "team" || name == "teammsg" || name == "trigger" || name == "execute") needs = "the scoreboard";
        else if (name == "datapack" || name == "function" || name == "reload" || name == "schedule" || name == "return" || name == "debug" || name == "jfr" ||
                 name == "perf" || name == "stopwatch" || name == "test") needs = "data packs and functions";
        else if (name == "worldborder") needs = "a world border";
        else if (name == "bossbar" || name == "dialog") needs = "the bars and windows a server keeps";
        else if (name == "whitelist" || name == "ban" || name == "ban-ip" || name == "banlist" || name == "pardon" || name == "pardon-ip" || name == "kick" ||
                 name == "op" || name == "deop" || name == "setidletimeout" || name == "stop" || name == "save-on" || name == "save-off" || name == "publish" ||
                 name == "unpublish" || name == "transfer" || name == "list") needs = "a server";
        else if (name == "waypoint") needs = "waypoints";
        else if (name == "ride" || name == "rotate" || name == "swing") needs = "an entity's own riding and animation";
        else if (name == "place") needs = "the feature and template placement";
        else if (name == "fillbiome") needs = "a biome over a whole volume";
        else if (name == "forceload") needs = "chunks a server keeps loaded";
        else if (name == "spreadplayers") needs = "a place for many bodies to be spread over";
        else if (name == "data" || name == "compute") needs = "the NBT of blocks and entities";
        else if (name == "fetchprofile" || name == "version" || name == "posteffect") needs = "what only a server knows";
        fail("Falcon cannot run " + what + " yet: it needs " + needs);
    }

    // ---- arguments ----
    [[nodiscard]] const std::string* find(const std::string& name) const {
        for (const auto& a : args) {
            if (a.first == name) return &a.second;
        }
        return nullptr;
    }
    [[nodiscard]] bool has(const std::string& literal) const { return std::find(literals.begin(), literals.end(), literal) != literals.end(); }
    [[nodiscard]] std::string arg(const std::string& name, const std::string& fallback = "") const {
        const std::string* v = find(name);
        return v != nullptr ? *v : fallback;
    }

    // ---- selectors ----
    struct Selector {
        char kind = 'N';  // s p a r e n, or N for a name
        std::string name;
        std::map<std::string, std::string> options;
        std::string error;
    };
    [[nodiscard]] Selector selector(const std::string& text) const {
        Selector sel;
        if (text.empty() || text[0] != '@') {
            sel.name = text;
            return sel;
        }
        sel.kind = text.size() > 1 ? text[1] : 's';
        if (text.size() > 3 && text[2] == '[') {
            const std::string inner = text.substr(3, text.size() - 4);
            std::size_t start = 0;
            int depth = 0;
            for (std::size_t i = 0; i <= inner.size(); ++i) {
                if (i < inner.size() && (inner[i] == '[' || inner[i] == '{')) ++depth;
                if (i < inner.size() && (inner[i] == ']' || inner[i] == '}')) --depth;
                if (i == inner.size() || (inner[i] == ',' && depth == 0)) {
                    std::string pair = inner.substr(start, i - start);
                    start = i + 1;
                    while (!pair.empty() && pair.front() == ' ') pair.erase(0, 1);
                    while (!pair.empty() && pair.back() == ' ') pair.pop_back();
                    if (pair.empty()) continue;
                    const std::size_t eq = pair.find('=');
                    if (eq == std::string::npos) {
                        sel.error = "Expected value for option '" + pair + "'";
                        continue;
                    }
                    sel.options[pair.substr(0, eq)] = pair.substr(eq + 1);
                }
            }
        }
        return sel;
    }
    // type=... accepts a name or a !name; true if the kind of entity passes.
    [[nodiscard]] static bool typePasses(const Selector& sel, const std::string& type) {
        const auto it = sel.options.find("type");
        if (it == sel.options.end()) return true;
        std::string wanted = it->second;
        bool negate = false;
        if (!wanted.empty() && wanted[0] == '!') {
            negate = true;
            wanted.erase(0, 1);
        }
        return (stripNamespace(wanted) == type) != negate;
    }
    // distance=..5, 5.., 2..5, 3: of the place the command runs from (the player's feet, or where /execute positioned it); true if the point passes.
    [[nodiscard]] bool distancePasses(const Selector& sel, double x, double y, double z) const {
        const auto it = sel.options.find("distance");
        if (it == sel.options.end()) return true;
        const double d = std::sqrt((x - origin.x) * (x - origin.x) + (y - origin.y) * (y - origin.y) + (z - origin.z) * (z - origin.z));
        const std::string& r = it->second;
        const std::size_t dots = r.find("..");
        if (dots == std::string::npos) return std::fabs(d - std::atof(r.c_str())) < 0.5;
        const std::string lo = r.substr(0, dots), hi = r.substr(dots + 2);
        return (lo.empty() || d >= std::atof(lo.c_str())) && (hi.empty() || d <= std::atof(hi.c_str()));
    }
    [[nodiscard]] bool selectorOptionsKnown(const Selector& sel) {
        for (const auto& [key, value] : sel.options) {
            if (key != "type" && key != "distance" && key != "limit") {
                fail("Falcon does not know the selector option '" + key + "' yet");
                return false;
            }
        }
        if (!sel.error.empty()) {
            fail(sel.error);
            return false;
        }
        return true;
    }

    // ---- who a command acts on ----
    // One thing a selector names: the player, or one of the world's mobs. Its place is what /execute's `at` and `positioned as` take.
    struct Target {
        bool player = true;
        int mobId = 0;
        double x = 0.0, y = 0.0, z = 0.0;
        float yaw = 0.0f, pitch = 0.0f;
        std::string name;
    };
    [[nodiscard]] std::vector<Target> targets(const std::string& text, bool report = true) {
        std::vector<Target> out;
        const Selector sel = selector(text);
        if (!selectorOptionsKnown(sel)) return out;
        const std::vector<Mob>* mobs = s.mobSim_ != nullptr ? &s.mobSim_->mobs() : nullptr;
        const auto playerTarget = [&] { return Target{true, 0, s.player_.x, s.player_.y, s.player_.z, s.player_.yaw, s.player_.pitch, s.services_.playerName}; };
        const auto mobTarget = [&](const Mob& m) {
            return Target{false, m.id, m.x, m.y, m.z, m.yaw, m.headPitch, tr("entity.minecraft." + std::string(m.species->id))};
        };
        if (sel.kind == 'N') {  // a name: the player's, or nothing (mobs have no names here)
            if (lowerCase(sel.name) == lowerCase(s.services_.playerName)) out.push_back(playerTarget());
            else if (report) fail(tr("argument.entity.notfound.player"));
            return out;
        }
        if (sel.kind == 's') {  // this command's own executor (what /execute as left)
            if (selfIsPlayer) {
                if (typePasses(sel, "player") && distancePasses(sel, s.player_.x, s.player_.y, s.player_.z)) out.push_back(playerTarget());
            } else if (const Mob* m = s.mobSim_ != nullptr ? s.mobSim_->find(selfMob) : nullptr; m != nullptr && !m->dead()) {
                if (typePasses(sel, m->species->id) && distancePasses(sel, m->x, m->y, m->z)) out.push_back(mobTarget(*m));
            }
            if (out.empty() && report) fail(tr("argument.entity.notfound.entity"));
            return out;
        }
        const bool wantsMobs = sel.kind == 'e' || sel.kind == 'n';
        // A mob of the world (not the player), with the selector's own filters.
        const auto collectMobs = [&] {
            if (mobs == nullptr) return;
            for (const Mob& m : *mobs) {
                if (m.dead() || !typePasses(sel, m.species->id) || !distancePasses(sel, m.x, m.y, m.z)) continue;
                out.push_back(mobTarget(m));
            }
        };
        if (sel.kind == 'p' || sel.kind == 'a' || sel.kind == 'r') {  // the players: there is one
            if (typePasses(sel, "player") && distancePasses(sel, s.player_.x, s.player_.y, s.player_.z)) out.push_back(playerTarget());
        } else if (wantsMobs) {
            if (typePasses(sel, "player") && distancePasses(sel, s.player_.x, s.player_.y, s.player_.z)) out.push_back(playerTarget());
            collectMobs();
            if (sel.kind == 'n' && out.size() > 1) {  // the nearest one only
                std::stable_sort(out.begin(), out.end(), [&](const Target& a, const Target& b) {
                    const auto d2 = [&](const Target& t) { return (t.x - origin.x) * (t.x - origin.x) + (t.y - origin.y) * (t.y - origin.y) + (t.z - origin.z) * (t.z - origin.z); };
                    return d2(a) < d2(b);
                });
                out.resize(1);
            }
        }
        const auto limit = sel.options.find("limit");
        if (limit != sel.options.end()) {
            const auto n = static_cast<std::size_t>(std::max(0, std::atoi(limit->second.c_str())));
            if (out.size() > n) out.resize(n);
        }
        if (out.empty() && report) fail(tr(wantsMobs ? "argument.entity.notfound.entity" : "argument.entity.notfound.player"));
        return out;
    }
    // True if the selector picks the player; `report` prints the game's "No player was found" otherwise. When it picks only mobs the game's
    // error is that the command takes players and the selector holds other entities, which is what is said here too.
    bool picksPlayer(const std::string& text, bool report = true) {
        const std::vector<Target> picked = targets(text, report);
        for (const Target& t : picked) {
            if (t.player) return true;
        }
        if (!picked.empty() && report) fail(tr("argument.player.entities"));
        return false;
    }

    // ---- positions ----
    struct Pos {
        double x = 0, y = 0, z = 0;
        bool ok = true;
    };
    // Three words: absolute, ~ or ~n (relative to where the command runs from). `block`: whole blocks; otherwise the centre of the block for x and z when they are whole numbers.
    Pos position(const std::string& text, bool block) {
        Pos p;
        std::vector<std::string> words;
        std::size_t start = 0;
        while (start <= text.size()) {
            const std::size_t e = text.find(' ', start);
            words.push_back(text.substr(start, e == std::string::npos ? std::string::npos : e - start));
            if (e == std::string::npos) break;
            start = e + 1;
        }
        if (words.size() != 3) {
            p.ok = false;
            return p;
        }
        const double base[3] = {block ? std::floor(origin.x) : origin.x, block ? std::floor(origin.y) : origin.y, block ? std::floor(origin.z) : origin.z};
        double* out[3] = {&p.x, &p.y, &p.z};
        for (int i = 0; i < 3; ++i) {
            const std::string& w = words[static_cast<std::size_t>(i)];
            if (!w.empty() && w[0] == '^') {
                fail("Falcon does not know local coordinates (^) yet");
                p.ok = false;
                return p;
            }
            if (!w.empty() && w[0] == '~') {
                *out[i] = base[i] + (w.size() > 1 ? std::atof(w.c_str() + 1) : 0.0);
            } else {
                *out[i] = std::atof(w.c_str());
                if (!block && (i == 0 || i == 2) && w.find('.') == std::string::npos) *out[i] += 0.5;
            }
        }
        if (block) {
            p.x = std::floor(p.x);
            p.y = std::floor(p.y);
            p.z = std::floor(p.z);
        }
        return p;
    }

    // ---- blocks ----
    // "oak_stairs[facing=east]{...}" -> a block state; the NBT part is ignored.
    [[nodiscard]] std::optional<Block> blockState(std::string text) const {
        const std::size_t nbt = text.find('{');
        if (nbt != std::string::npos) text.erase(nbt);
        return s.registry_->parse(text);
    }
    // A block predicate for /fill ... replace: an id (any state), an id with properties, or #tag.
    [[nodiscard]] bool matches(Block b, const std::string& filter) const {
        if (filter.empty()) return true;
        if (filter[0] == '#') return s.blockTags_ && s.blockTags_->contains(filter, static_cast<std::size_t>(s.registry_->state(b).block));
        const std::size_t bracket = filter.find('[');
        const std::string id = stripNamespace(filter.substr(0, bracket));
        if (s.registry_->type(b).name != id) return false;
        if (bracket == std::string::npos) return true;
        std::string props = filter.substr(bracket + 1);
        if (!props.empty() && props.back() == ']') props.pop_back();
        std::size_t start = 0;
        while (start < props.size()) {
            std::size_t comma = props.find(',', start);
            if (comma == std::string::npos) comma = props.size();
            const std::string pair = props.substr(start, comma - start);
            start = comma + 1;
            const std::size_t eq = pair.find('=');
            if (eq != std::string::npos && s.registry_->get(b, pair.substr(0, eq)) != pair.substr(eq + 1)) return false;
        }
        return true;
    }

    // ---- the commands ----
    void run();
    void give();
    void clear();
    void kill();
    void gamemode();
    void teleport();
    void setblock();
    void fillBlocks();
    void gamerule();
    void timeCommand();
    void experience();
    void difficulty();
    void summon();
    void spawnpoint(bool world);
    void help();
    void itemReplace();
    void messageCommands();
    void effectCommand();
    void enchant();
    void damageCommand();
    void particleCommand();
    void playSoundCommand();
    void stopSoundCommand();
    void cloneBlocks();
    void randomCommand();
    void tagCommand();
    void locateCommand();
    void titleCommand();
    void advancementCommand();
    void recipeCommand();
    void lootCommand();
    void attributeCommand();
    void tickCommand();
    void spectateCommand();
};

void CommandRunner::run() {
    if (command == "give") return give();
    if (command == "clear") return clear();
    if (command == "kill") return kill();
    if (command == "gamemode") return gamemode();
    if (command == "defaultgamemode") {
        const std::string mode = arg("gamemode");
        say(tr("commands.defaultgamemode.success", {tr("gameMode." + mode)}));  // (a new world would start in it: Falcon keeps no such setting)
        return;
    }
    if (command == "teleport") return teleport();
    if (command == "setblock") return setblock();
    if (command == "fill") return fillBlocks();
    if (command == "gamerule") return gamerule();
    if (command == "experience") return experience();
    if (command == "difficulty") return difficulty();
    if (command == "summon") return summon();
    if (command == "setworldspawn") return spawnpoint(true);
    if (command == "spawnpoint") return spawnpoint(false);
    if (command == "help") return help();
    if (command == "item") return itemReplace();
    if (command == "say" || command == "me" || command == "msg" || command == "tellraw" || command == "teammsg") return messageCommands();
    if (command == "seed") {
        say(tr("commands.seed.success", {std::string("[") + kSection + "a" + std::to_string(s.info_.seed) + kSection + "r]"}));
        return;
    }
    if (command == "list") {
        say(tr("commands.list.players", {"1", "8", s.services_.playerName}));
        return;
    }
    if (command == "save-all") {
        s.save();
        say(tr("commands.save.success"));
        return;
    }
    if (command == "time") return timeCommand();
    if (command == "effect") return effectCommand();
    if (command == "enchant") return enchant();
    if (command == "damage") return damageCommand();
    if (command == "particle") return particleCommand();
    if (command == "playsound") return playSoundCommand();
    if (command == "stopsound") return stopSoundCommand();
    if (command == "clone") return cloneBlocks();
    if (command == "random") return randomCommand();
    if (command == "tag") return tagCommand();
    if (command == "locate") return locateCommand();
    if (command == "title") return titleCommand();
    if (command == "advancement") return advancementCommand();
    if (command == "recipe") return recipeCommand();
    if (command == "loot") return lootCommand();
    if (command == "attribute") return attributeCommand();
    if (command == "tick") return tickCommand();
    if (command == "spectate") return spectateCommand();
    if (command == "weather") {  // /weather clear | rain | thunder [duration] (WeatherCommand): the counts the cycle runs on are set, not just the drops the world draws
        const std::string what = has("thunder") ? "thunder" : has("rain") ? "rain" : has("clear") ? "clear" : std::string();
        if (what.empty()) return fail("Usage: /weather clear|rain|thunder [duration]");
        int ticks = 0;
        if (find("duration") != nullptr) {
            const auto parsed = daycycle::parseTime(arg("duration"));
            if (!parsed) return fail("Invalid duration '" + arg("duration") + "'");
            ticks = static_cast<int>(*parsed);
        }
        s.applyWeatherCommand(what, ticks);
        return say(tr("commands.weather.set." + what));
    }
    unsupported("/" + command);
}

void CommandRunner::give() {
    if (!picksPlayer(arg("targets"))) return;
    std::string id = arg("item");
    const std::size_t bracket = id.find_first_of("[{");
    if (bracket != std::string::npos) id.erase(bracket);
    const auto item = itemRegistry().find(id);
    if (!item || *item == Item::Air) return fail("Unknown item '" + id + "'");
    const int count = find("count") != nullptr ? std::atoi(arg("count").c_str()) : 1;
    const int stackSize = itemRegistry().item(*item).maxStack;
    if (count > stackSize * 100) return fail(tr("commands.give.failed.toomanyitems", {std::to_string(stackSize * 100), itemDisplayName(ItemStack(*item, 1), s.services_.language)}));
    int left = count;
    while (left > 0) {
        ItemStack stack(*item, std::min(left, stackSize));
        left -= stack.count;
        s.inventory_.add(stack);
        if (!stack.isEmpty()) s.dropFromPlayer(stack);  // (what does not fit is thrown on the ground, as the game does)
    }
    say(tr("commands.give.success.single", {std::to_string(count), "[" + itemDisplayName(ItemStack(*item, 1), s.services_.language) + "]", s.services_.playerName}));
}

void CommandRunner::clear() {
    if (find("targets") != nullptr && !picksPlayer(arg("targets"))) return;
    const std::string filter = arg("item");  // an item id (an item predicate may be a tag too: those are not known here)
    std::optional<Item> item;
    if (!filter.empty()) {
        if (filter[0] == '#') return fail("Falcon does not know item tags in /clear yet");
        item = itemRegistry().find(filter.substr(0, filter.find_first_of("[{")));
        if (!item) return fail("Unknown item '" + filter + "'");
    }
    const int limit = find("maxCount") != nullptr ? std::atoi(arg("maxCount").c_str()) : -1;
    int total = 0;
    for (int slot = 0; slot < Inventory::kSize; ++slot) {
        ItemStack& stack = s.inventory_.item(slot);
        if (stack.isEmpty() || (item && stack.item != *item)) continue;
        total += stack.count;
    }
    // The game's own line for "nothing was taken": 26.3 has no failure message for /clear any more, so the test form's wording is what says it found none.
    if (total == 0) return say(tr("commands.clear.test.single", {"0", s.services_.playerName}));
    if (limit == 0) return say(tr("commands.clear.test.single", {std::to_string(total), s.services_.playerName}));
    int toRemove = limit < 0 ? total : std::min(limit, total), removed = 0;
    for (int slot = 0; slot < Inventory::kSize && toRemove > 0; ++slot) {
        ItemStack& stack = s.inventory_.item(slot);
        if (stack.isEmpty() || (item && stack.item != *item)) continue;
        const int take = std::min(stack.count, toRemove);
        stack.shrink(take);
        if (stack.isEmpty()) stack = ItemStack();
        toRemove -= take;
        removed += take;
    }
    say(tr("commands.clear.success.single", {std::to_string(removed), s.services_.playerName}));
}

void CommandRunner::kill() {
    const std::string text = find("targets") != nullptr ? arg("targets") : "@s";
    const Selector sel = selector(text);
    if (!selectorOptionsKnown(sel)) return;
    int killed = 0;
    std::string lastName;
    const bool everything = sel.kind == 'e' || sel.kind == 'n';
    const int limit = sel.options.count("limit") != 0 ? std::atoi(sel.options.at("limit").c_str()) : 1 << 30;
    if (picksPlayer(text, false) && killed < limit) {
        if (!s.dead_) {
            s.vitals_.health = 0.0f;
            s.die();
        }
        ++killed;
        lastName = s.services_.playerName;
    }
    if (everything) {
        for (ItemEntity& item : s.itemEntities_.items()) {
            if (item.stack.isEmpty() || killed >= limit || !typePasses(sel, "item") || !distancePasses(sel, item.x, item.y, item.z)) continue;
            item.stack = ItemStack();
            ++killed;
            lastName = tr("entity.minecraft.item");
        }
        if (s.physics_) {
            if (typePasses(sel, "tnt")) {
                const int n = s.physics_->killTnt([&](const PrimedTnt& e) { return killed < limit && distancePasses(sel, e.x, e.y, e.z); });
                killed += n;
                if (n > 0) lastName = tr("entity.minecraft.tnt");
            }
            if (typePasses(sel, "falling_block")) {
                const int n = s.physics_->killFalling([&](const FallingBlock& e) { return killed < limit && distancePasses(sel, e.x, e.y, e.z); });
                killed += n;
                if (n > 0) lastName = tr("entity.minecraft.falling_block");
            }
        }
        if (s.mobSim_) {  // the mobs: each is killed as a blow from nowhere would (drops and all)
            for (Mob& mob : s.mobSim_->mobs()) {
                if (mob.dead() || killed >= limit || !typePasses(sel, mob.species->id) || !distancePasses(sel, mob.x, mob.y, mob.z)) continue;
                mob.invulnerable = 0;
                s.mobSim_->hurt(mob.id, 1.0e6f, mob.x, mob.z, 0.0f, false);
                ++killed;
                lastName = tr("entity.minecraft." + std::string(mob.species->id));
            }
        }
    }
    if (killed == 0) return fail(tr("argument.entity.notfound.entity"));
    say(killed == 1 ? tr("commands.kill.success.single", {lastName}) : tr("commands.kill.success.multiple", {std::to_string(killed)}));
}

void CommandRunner::gamemode() {
    const std::string mode = arg("gamemode");
    const int type = mode == "survival" ? 0 : mode == "creative" ? 1 : mode == "adventure" ? 2 : 3;
    if (find("target") != nullptr && !picksPlayer(arg("target"))) return;
    s.setGameType(type);
    say(tr("commands.gamemode.success.self", {tr("gameMode." + mode)}));
}

void CommandRunner::teleport() {
    // teleport <location> | <destination> | <targets> <location> | <targets> <destination>, then optionally a rotation
    if (find("targets") != nullptr && !picksPlayer(arg("targets"))) return;
    Pos target;
    if (find("location") != nullptr) {
        target = position(arg("location"), false);
        if (!target.ok) return;
    } else if (find("destination") != nullptr) {
        const Selector dest = selector(arg("destination"));
        if (!selectorOptionsKnown(dest)) return;
        if (!picksPlayer(arg("destination"))) return;  // the only entity there is to go to is the player
        target = {s.player_.x, s.player_.y, s.player_.z, true};
    } else {
        return fail("Nothing to teleport to");
    }
    // The bounds of a position are the game's own (Level.isInSpawnableBounds: twenty million blocks up or down), not the height of the terrain: what is
    // above the world is a place to fall from, and asking to go there is allowed.
    if (target.y < -kWorldEdge || target.y > kWorldEdge) return fail(tr("commands.teleport.invalidPosition"));
    s.player_.setPosition(target.x, target.y, target.z);
    s.player_.vx = s.player_.vy = s.player_.vz = 0.0;
    s.player_.fallDistance = 0.0;
    s.holdForLoading();
    if (const std::string* rotation = find("rotation")) {
        const std::size_t space = rotation->find(' ');
        const auto rel = [&](const std::string& w, float base) { return !w.empty() && w[0] == '~' ? base + static_cast<float>(w.size() > 1 ? std::atof(w.c_str() + 1) : 0.0) : static_cast<float>(std::atof(w.c_str())); };
        s.player_.yaw = rel(rotation->substr(0, space), s.player_.yaw);
        s.player_.pitch = std::clamp(rel(space == std::string::npos ? "~" : rotation->substr(space + 1), s.player_.pitch), -90.0f, 90.0f);
    }
    say(tr("commands.teleport.success.location.single", {s.services_.playerName, decimals(target.x), decimals(target.y), decimals(target.z)}));
}

void CommandRunner::setblock() {
    const Pos p = position(arg("pos"), true);
    if (!p.ok) return;
    const auto block = blockState(arg("block"));
    if (!block) return fail("Unknown block type '" + arg("block") + "'");
    const int x = static_cast<int>(p.x), y = static_cast<int>(p.y), z = static_cast<int>(p.z);
    if (y < kMinY || y >= kMaxY) return fail(tr("argument.pos.outofworld"));
    if (!s.renderer_.level().isLoaded(x, z)) return fail(tr("argument.pos.unloaded"));
    const Block old = s.renderer_.level().block(x, y, z);
    const std::string mode = has("destroy") ? "destroy" : has("keep") ? "keep" : "replace";
    if (mode == "keep" && !s.registry_->isAir(old)) return fail(tr("commands.setblock.failed"));
    if (mode == "destroy" && !s.registry_->isAir(old)) s.breakBlockAt(x, y, z, false);
    if (old == *block && mode != "destroy") return fail(tr("commands.setblock.failed"));
    s.setBlock(x, y, z, *block);
    if (const Block placed = *block; s.support_ && s.support_->isLowerHalf(placed)) s.renderer_.setBlock(x, y + 1, z, s.support_->upperHalf(placed));  // (a tall plant or a door is two blocks)
    say(tr("commands.setblock.success", {std::to_string(x), std::to_string(y), std::to_string(z)}));
}

void CommandRunner::fillBlocks() {
    const Pos a = position(arg("from"), true), b = position(arg("to"), true);
    if (!a.ok || !b.ok) return;
    const auto block = blockState(arg("block"));
    if (!block) return fail("Unknown block type '" + arg("block") + "'");
    const int x0 = static_cast<int>(std::min(a.x, b.x)), x1 = static_cast<int>(std::max(a.x, b.x));
    const int y0 = static_cast<int>(std::min(a.y, b.y)), y1 = static_cast<int>(std::max(a.y, b.y));
    const int z0 = static_cast<int>(std::min(a.z, b.z)), z1 = static_cast<int>(std::max(a.z, b.z));
    if (y0 < kMinY || y1 >= kMaxY) return fail(tr("argument.pos.outofworld"));
    const long long volume = static_cast<long long>(x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1);
    const std::string maxText = s.gameRules_.count("max_block_modifications") != 0 ? s.gameRules_.at("max_block_modifications") : "32768";
    if (volume > std::atoll(maxText.c_str())) return fail(tr("commands.fill.toobig", {maxText, std::to_string(volume)}));
    for (int x = x0; x <= x1; x += 16) {
        for (int z = z0; z <= z1; z += 16) {
            if (!s.renderer_.level().isLoaded(x, z) || !s.renderer_.level().isLoaded(std::min(x + 15, x1), std::min(z + 15, z1))) return fail(tr("argument.pos.unloaded"));
        }
    }
    const std::string mode = has("destroy") ? "destroy" : has("hollow") ? "hollow" : has("keep") ? "keep" : has("outline") ? "outline" : "replace";
    const std::string filter = arg("filter");
    const Block air = Block::Air;
    int changed = 0;
    s.renderer_.beginBatch();
    for (int y = y0; y <= y1; ++y) {
        for (int z = z0; z <= z1; ++z) {
            for (int x = x0; x <= x1; ++x) {
                const bool edge = x == x0 || x == x1 || y == y0 || y == y1 || z == z0 || z == z1;
                const Block old = s.renderer_.level().block(x, y, z);
                Block now = *block;
                if (mode == "hollow" && !edge) now = air;
                else if (mode == "outline" && !edge) continue;
                else if (mode == "keep" && !s.registry_->isAir(old)) continue;
                else if (mode == "replace" && !filter.empty() && !matches(old, filter)) continue;
                if (old == now) continue;
                if (mode == "destroy" && !s.registry_->isAir(old)) s.breakBlockAt(x, y, z, false);
                if (s.setBlock(x, y, z, now)) ++changed;
            }
        }
    }
    s.renderer_.endBatch();
    if (changed == 0) return fail(tr("commands.fill.failed"));
    say(tr("commands.fill.success", {std::to_string(changed)}));
}

// /time set <time|marker>, add <time>, query <time|gametime|timeline>, pause, resume, rate <factor> (and the same after `of <clock>`: the Overworld's clock is the only one that runs)
void CommandRunner::timeCommand() {
    const std::string clock = "minecraft:overworld";
    if (has("pause")) {
        if (s.timePaused_) return fail(tr("commands.time.pause.already_paused", {clock}));
        s.timePaused_ = true;
        return say(tr("commands.time.pause", {clock}));
    }
    if (has("resume")) {
        if (!s.timePaused_) return fail(tr("commands.time.pause.already_running", {clock}));
        s.timePaused_ = false;
        return say(tr("commands.time.resume", {clock}));
    }
    if (has("rate")) {
        const double rate = std::atof(arg("rate").c_str());
        if (rate == s.timeRate_) return fail(tr("commands.time.rate.already_same", {clock, arg("rate")}));
        s.timeRate_ = rate;
        return say(tr("commands.time.rate", {clock, arg("rate")}));
    }
    if (has("query")) {
        if (has("gametime")) return say(tr("commands.time.query.gametime", {std::to_string(s.gameTime_)}));
        if (has("timeline")) {
            if (has("repetition")) return say(tr("commands.time.query.timeline.repetitions", {arg("timeline"), std::to_string(s.dayTime_ / daycycle::kTicksPerDay)}));
            return say(tr("commands.time.query.timeline", {arg("timeline"), std::to_string(s.dayTime_ % daycycle::kTicksPerDay)}));
        }
        return say(tr("commands.time.query", {std::to_string(s.dayTime_ % daycycle::kTicksPerDay)}));
    }
    long long ticks = 0;
    if (find("timemarker") != nullptr) {
        std::string marker = arg("timemarker");
        if (marker.rfind("minecraft:", 0) == 0) marker.erase(0, 10);
        if (marker == "day") ticks = 1000;
        else if (marker == "noon") ticks = 6000;
        else if (marker == "night") ticks = 13000;
        else if (marker == "midnight" || marker == "roll_village_siege") ticks = 18000;
        else if (marker == "wake_up_from_sleep") ticks = 0;
        else return fail(tr("commands.time.no_time_marker_found", {arg("timemarker"), clock}));
        // A marker is the next time of day that has it, not a day number: the day count stays.
        s.dayTime_ = s.dayTime_ - s.dayTime_ % daycycle::kTicksPerDay + ticks;
        if (s.dayTime_ < 0) s.dayTime_ = ticks;
        return say(tr("commands.time.set", {std::to_string(s.dayTime_)}));
    }
    const auto parsed = daycycle::parseTime(arg("time"));
    if (!parsed) return fail("Invalid time '" + arg("time") + "'");
    ticks = *parsed;
    if (has("add")) s.dayTime_ += ticks;
    else s.dayTime_ = ticks;
    say(tr("commands.time.set", {std::to_string(s.dayTime_)}));
}

void CommandRunner::gamerule() {
    // gamerule <rule> [<value>]: the rule is the literal typed (with or without "minecraft:")
    std::string rule;
    for (const std::string& word : literals) {
        if (word != "gamerule") rule = stripNamespace(word);
    }
    if (defaultGameRules().count(rule) == 0) return fail("Unknown game rule '" + rule + "'");
    const std::string* value = find("value");
    if (value == nullptr) {
        const std::string now = s.gameRules_.count(rule) != 0 ? s.gameRules_.at(rule) : defaultGameRules().at(rule);
        return say(tr("commands.gamerule.query", {rule, now}));
    }
    s.gameRules_[rule] = *value;
    s.applyGameRule(rule, *value);
    say(tr("commands.gamerule.set", {rule, *value}));
}

namespace {
int xpForNextLevel(int level) { return level >= 30 ? 112 + (level - 30) * 9 : level >= 15 ? 37 + (level - 15) * 5 : 7 + level * 2; }
int pointsAtLevel(int level) {
    int total = 0;
    for (int l = 0; l < level; ++l) total += xpForNextLevel(l);
    return total;
}
}  // namespace

void CommandRunner::experience() {
    if (!picksPlayer(arg("target"))) return;
    const bool levels = has("levels");
    Vitals& v = s.vitals_;
    const int totalNow = pointsAtLevel(v.level) + static_cast<int>(v.progress * static_cast<float>(xpForNextLevel(v.level)));
    const auto setTotal = [&](int total) {
        total = std::max(total, 0);
        int level = 0;
        while (total >= xpForNextLevel(level)) total -= xpForNextLevel(level++);
        v.level = level;
        v.progress = static_cast<float>(total) / static_cast<float>(xpForNextLevel(level));
    };
    if (has("query")) {
        return say(levels ? tr("commands.experience.query.levels", {s.services_.playerName, std::to_string(v.level)})
                          : tr("commands.experience.query.points", {s.services_.playerName, std::to_string(totalNow)}));
    }
    const int amount = std::atoi(arg("amount").c_str());
    if (has("set")) {
        if (amount < 0) return fail(tr("commands.experience.set.points.invalid"));
        if (levels) {
            v.level = amount;
            v.progress = 0.0f;
        } else {
            setTotal(amount);
        }
        return say(levels ? tr("commands.experience.set.levels.success.single", {std::to_string(amount), s.services_.playerName})
                          : tr("commands.experience.set.points.success.single", {std::to_string(amount), s.services_.playerName}));
    }
    if (levels) v.level = std::max(0, v.level + amount);
    else setTotal(totalNow + amount);
    say(levels ? tr("commands.experience.add.levels.success.single", {std::to_string(amount), s.services_.playerName})
               : tr("commands.experience.add.points.success.single", {std::to_string(amount), s.services_.playerName}));
}

void CommandRunner::difficulty() {
    static const char* kNames[] = {"peaceful", "easy", "normal", "hard"};
    std::string level;
    for (const std::string& word : literals) {
        for (const char* name : kNames) {
            if (word == name) level = word;
        }
    }
    if (level.empty()) return say(tr("commands.difficulty.query", {tr(std::string("options.difficulty.") + kNames[s.difficulty_])}));
    for (int i = 0; i < 4; ++i) {
        if (level == kNames[i]) s.difficulty_ = i;
    }
    say(tr("commands.difficulty.success", {tr("options.difficulty." + level)}));
}

void CommandRunner::summon() {
    const std::string entity = stripNamespace(arg("entity"));
    Pos at = find("pos") != nullptr ? position(arg("pos"), false) : Pos{s.player_.x, s.player_.y, s.player_.z, true};
    if (!at.ok) return;
    const std::string nbt = arg("nbt");
    if (entity == "tnt") {
        if (!s.physics_ || !s.physics_->tntExplodes()) return fail("TNT cannot be summoned: the game rule tnt_explodes is off");
        int fuse = 80;
        if (const std::size_t f = nbt.find("fuse:"); f != std::string::npos) fuse = std::atoi(nbt.c_str() + f + 5);
        s.physics_->spawnTnt(at.x, at.y, at.z, fuse);
    } else if (entity == "falling_block") {
        std::string name = "sand";
        if (const std::size_t n = nbt.find("Name:"); n != std::string::npos) {
            std::size_t q = nbt.find_first_of("\"'", n);
            if (q != std::string::npos) {
                const std::size_t e = nbt.find(nbt[q], q + 1);
                if (e != std::string::npos) name = nbt.substr(q + 1, e - q - 1);
            }
        }
        const auto block = s.registry_->find(name);
        if (!block || !s.physics_) return fail("Unknown block type '" + name + "'");
        s.physics_->spawnFalling(*block, at.x, at.y, at.z);
    } else if (entity == "item") {
        std::string id = "stone";
        int count = 1;
        if (const std::size_t n = nbt.find("id:"); n != std::string::npos) {
            std::size_t q = nbt.find_first_of("\"'", n);
            if (q != std::string::npos) {
                const std::size_t e = nbt.find(nbt[q], q + 1);
                if (e != std::string::npos) id = nbt.substr(q + 1, e - q - 1);
            }
        }
        if (const std::size_t c = nbt.find("count:"); c != std::string::npos) count = std::max(1, std::atoi(nbt.c_str() + c + 6));
        const auto item = itemRegistry().find(id);
        if (!item || *item == Item::Air) return fail("Unknown item '" + id + "'");
        s.itemEntities_.spawn(ItemStack(*item, count), at.x, at.y, at.z, 0.0, 0.0, 0.0, 10, s.randomFloat() * 6.2831855f);
    } else if (s.mobSim_ && mobSpecies(entity) != nullptr) {
        if (Mob* mob = s.mobSim_->spawn(entity, at.x, at.y, at.z, true)) mob->yaw = mob->yawo = s.randomFloat() * 360.0f - 180.0f;
    } else {
        return fail("Falcon has no " + tr("entity.minecraft." + entity) + " yet");
    }
    say(tr("commands.summon.success", {tr("entity.minecraft." + entity)}));
}

void CommandRunner::spawnpoint(bool world) {
    Pos at = find("pos") != nullptr ? position(arg("pos"), true) : Pos{std::floor(s.player_.x), std::floor(s.player_.y), std::floor(s.player_.z), true};
    if (!at.ok) return;
    if (!world && find("targets") != nullptr && !picksPlayer(arg("targets"))) return;
    s.spawn_ = {at.x + 0.5, at.y, at.z + 0.5};
    const std::string rotation = arg("rotation");
    const std::string angle = rotation.empty() ? "0.0" : rotation.substr(0, rotation.find(' '));
    if (world) return say(tr("commands.setworldspawn.success", {std::to_string(static_cast<int>(at.x)), std::to_string(static_cast<int>(at.y)), std::to_string(static_cast<int>(at.z)), angle}));
    say(tr("commands.spawnpoint.success.single", {std::to_string(static_cast<int>(at.x)), std::to_string(static_cast<int>(at.y)), std::to_string(static_cast<int>(at.z)), angle, "minecraft:overworld", s.services_.playerName}));
}

void CommandRunner::help() {
    const CommandTree& tree = *s.commands_;
    if (const std::string* name = find("command")) {
        std::string first = stripNamespace(name->substr(0, name->find(' ')));
        const CommandNode* node = tree.resolve({first});
        if (node == nullptr || (node->restricted && !s.info_.allowCommands)) return fail(tr("commands.help.failed"));
        const CommandNode& target = tree.continuation(*node);
        for (const auto& child : target.children) {
            if (child->restricted && !s.info_.allowCommands) continue;
            say("/" + first + " " + child->usageText() + (child->children.empty() ? "" : " ..."));
        }
        return say(commandUsageLine(tree, *node, s.info_.allowCommands));
    }
    for (const auto& root : tree.root().children) {
        if (root->restricted && !s.info_.allowCommands) continue;
        say(commandUsageLine(tree, *root, s.info_.allowCommands));
    }
}

// item replace entity <targets> <slot> with <item> [<count>]
void CommandRunner::itemReplace() {
    if (!has("replace") || !has("entity") || !has("with")) return unsupported("/item with that form");
    if (!picksPlayer(arg("target"))) return;
    const std::string slotName = arg("slots");
    std::string id = arg("item");
    id.erase(id.find_first_of("[{") == std::string::npos ? id.size() : id.find_first_of("[{"));
    const auto item = itemRegistry().find(id);
    if (!item) return fail("Unknown item '" + id + "'");
    int slot = -1;
    const auto number = [&](const std::string& prefix) { return slotName.rfind(prefix, 0) == 0 ? std::atoi(slotName.c_str() + prefix.size()) : -1; };
    if (slotName == "weapon" || slotName == "weapon.mainhand") slot = s.inventory_.selected;
    else if (slotName == "weapon.offhand") slot = Inventory::kOffhand;
    else if (slotName == "armor.feet") slot = Inventory::kFeet;
    else if (slotName == "armor.legs") slot = Inventory::kLegs;
    else if (slotName == "armor.chest") slot = Inventory::kChest;
    else if (slotName == "armor.head") slot = Inventory::kHead;
    else if (const int h = number("hotbar."); h >= 0 && h < 9) slot = h;
    else if (const int i = number("inventory."); i >= 0 && i < 27) slot = 9 + i;
    else if (const int c = number("container."); c >= 0 && c < 36) slot = c;
    if (slot < 0) return fail(tr("commands.item.target.no_such_slot", {slotName}));
    const int count = find("count") != nullptr ? std::atoi(arg("count").c_str()) : 1;
    ItemStack stack(*item, std::min(count, itemRegistry().item(*item).maxStack));
    s.inventory_.item(slot) = stack;
    say(tr("commands.item.entity.set.success.single", {s.services_.playerName, "[" + itemDisplayName(stack, s.services_.language) + "]"}));
}

void CommandRunner::messageCommands() {
    // What the line is signed with: the player, or the mob /execute as made it say it.
    const std::string name = selfName.empty() ? s.services_.playerName : selfName;
    if (command == "say") return say(tr("chat.type.announcement", {name, arg("message")}));
    if (command == "me") return say(tr("chat.type.emote", {name, arg("action")}));
    if (command == "msg") {
        if (!picksPlayer(arg("targets"))) return;
        say(std::string(kSection) + "7" + kSection + "o" + tr("commands.message.display.outgoing", {name, arg("message")}));
        say(std::string(kSection) + "7" + kSection + "o" + tr("commands.message.display.incoming", {name, arg("message")}));
        return;
    }
    if (command == "tellraw") {
        if (!picksPlayer(arg("targets"))) return;
        const StyledText styled = parseChatComponentJson(arg("message"));
        if (styled.empty()) return fail("Invalid chat component");
        std::string line;
        for (const TextSpan& span : styled) {
            line += std::string(kSection) + "r";
            if (span.hasColor) {
                // The nearest of the sixteen colour codes.
                static const std::uint32_t kColours[16] = {0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xFFAA00, 0xAAAAAA,
                                                          0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF};
                int best = 15;
                long long bestDistance = 1LL << 60;
                for (int i = 0; i < 16; ++i) {
                    const long long dr = static_cast<long long>((span.rgb >> 16) & 255) - ((kColours[i] >> 16) & 255), dg = static_cast<long long>((span.rgb >> 8) & 255) - ((kColours[i] >> 8) & 255),
                                    db = static_cast<long long>(span.rgb & 255) - (kColours[i] & 255);
                    const long long d = dr * dr + dg * dg + db * db;
                    if (d < bestDistance) {
                        bestDistance = d;
                        best = i;
                    }
                }
                line += std::string(kSection) + "0123456789abcdef"[best];
            }
            if (span.bold) line += std::string(kSection) + "l";
            if (span.italic) line += std::string(kSection) + "o";
            if (span.underlined) line += std::string(kSection) + "n";
            if (span.strikethrough) line += std::string(kSection) + "m";
            line += span.text;
        }
        return say(line);
    }
    unsupported("/" + command);
}

// ---- /effect (EffectCommands) ---------------------------------------------------------------------------------
// effect clear [<targets>] [<effect>] and effect give <targets> <effect> [<seconds>|infinite] [<amplifier>] [<hideParticles>]. The effects Falcon
// keeps are the player's own (GameSession::addEffect); a mob has none at all, so a selector that reaches one is answered the way the game answers a
// body that is immune: it is left alone and counted as nothing.
void CommandRunner::effectCommand() {
    const std::string named = stripNamespace(arg("effect"));
    if (has("clear")) {
        const std::vector<Target> picked = targets(find("targets") != nullptr ? arg("targets") : "@s");
        if (picked.empty()) return;
        int cleared = 0, ignored = 0;
        for (const Target& t : picked) {
            if (!t.player) {
                ++ignored;
                continue;
            }
            if (named.empty()) {
                if (s.activeEffects().empty()) continue;
                const std::vector<GameSession::ActiveEffect> running = s.activeEffects();
                for (const GameSession::ActiveEffect& e : running) s.removeEffect(e.id);
                ++cleared;
            } else {
                if (!s.hasEffect(named)) continue;
                s.removeEffect(named);
                ++cleared;
            }
        }
        if (ignored > 0 && cleared == 0) return fail("Falcon keeps no effects on mobs yet (only the player's own)");
        if (cleared == 0) return fail(tr(named.empty() ? "commands.effect.clear.everything.failed" : "commands.effect.clear.specific.failed"));
        const std::string effectName = named.empty() ? std::string() : tr("effect.minecraft." + named);
        if (cleared == 1) {
            return say(tr(named.empty() ? "commands.effect.clear.everything.success.single" : "commands.effect.clear.specific.success.single",
                          {effectName, s.services_.playerName}));
        }
        return say(tr(named.empty() ? "commands.effect.clear.everything.success.multiple" : "commands.effect.clear.specific.success.multiple",
                      {effectName, std::to_string(cleared)}));
    }
    if (named.empty()) return fail("Usage: /effect give <targets> <effect> [<seconds>] [<amplifier>] [<hideParticles>]");
    const CommandContext context = s.commandContext();  // (the registry names the session reads once and keeps)
    const std::vector<std::string>& known = context.names("minecraft:mob_effect");
    if (std::find(known.begin(), known.end(), "minecraft:" + named) == known.end()) return fail("Unknown effect '" + arg("effect") + "'");
    const std::vector<Target> picked = targets(arg("targets"));
    if (picked.empty()) return;
    // Infinite (the game's -1) is kept as a duration long enough that no life of a world reaches its end.
    int duration = 20 * 60 * 60 * 24;  // (a day: EffectCommands' own default when no time is given)
    if (has("infinite")) duration = 1'000'000'000;
    else if (find("seconds") != nullptr) duration = std::max(1, std::atoi(arg("seconds").c_str())) * 20;
    const int amplifier = find("amplifier") != nullptr ? std::max(0, std::atoi(arg("amplifier").c_str())) : 0;
    const bool showIcon = arg("hideParticles") != "true";
    int given = 0;
    for (const Target& t : picked) {
        if (!t.player) continue;
        s.addEffect(named, duration, amplifier, showIcon);
        ++given;
    }
    if (given == 0) return fail(tr("commands.effect.give.failed"));
    const std::string name = tr("effect.minecraft." + named) + (amplifier > 0 ? " " + tr("enchantment.level." + std::to_string(amplifier + 1)) : "");
    if (given == 1) return say(tr("commands.effect.give.success.single", {name, s.services_.playerName}));
    say(tr("commands.effect.give.success.multiple", {name, std::to_string(given)}));
}

// ---- /enchant (EnchantCommand) ----------------------------------------------------------------------------------
// enchant <targets> <enchantment> [<level>]: the enchantment goes on the item in the player's main hand, under the same rules the game keeps (the
// item must be one it supports, and the level no higher than its own maximum).
void CommandRunner::enchant() {
    if (!picksPlayer(arg("targets"))) return;
    const EnchantmentRegistry* registry = s.enchantments();
    const std::string id = "minecraft:" + stripNamespace(arg("enchantment"));
    const EnchantmentDef* def = registry != nullptr ? registry->find(id) : nullptr;
    if (def == nullptr) return fail("Unknown enchantment '" + arg("enchantment") + "'");
    ItemStack& held = s.inventory_.item(s.inventory_.selected);
    if (held.isEmpty()) return fail(tr("commands.enchant.failed.itemless", {s.services_.playerName}));
    if (!def->supports(held.item)) {
        return fail(tr("commands.enchant.failed.incompatible", {"[" + itemDisplayName(held, s.services_.language) + "]"}));
    }
    const int level = find("level") != nullptr ? std::atoi(arg("level").c_str()) : 1;
    if (level > def->maxLevel) {
        return fail(tr("commands.enchant.failed.level",
                       {std::to_string(level), tr("enchantment.minecraft." + stripNamespace(id))}));
    }
    if (level <= enchantmentLevel(held, id)) return fail(tr("commands.enchant.failed"));
    applyEnchantment(held, id, level);
    say(tr("commands.enchant.success.single", {enchantmentDisplayName(id, level, s.services_.language, def->maxLevel), s.services_.playerName}));
}

// ---- /damage (DamageCommand) ------------------------------------------------------------------------------------
// damage <target> <amount> [<damage type>] [at <pos>| by <entity> [from <cause>]]. The amount is in half hearts and goes in through the game's own
// hurt(): the armor, the absorption hearts and the half second of invulnerability all answer it. The damage type only decides what the protection
// family does (DamageKind): Falcon does not read the game's damage_type data for this.
void CommandRunner::damageCommand() {
    const std::vector<Target> picked = targets(arg("target"));
    if (picked.empty()) return;
    const float amount = static_cast<float>(std::atof(arg("amount").c_str()));
    std::string type = stripNamespace(arg("damageType"));
    DamageKind kind = DamageKind::Generic;
    if (type == "fire" || type == "on_fire" || type == "in_fire" || type == "lava" || type == "hot_floor") kind = DamageKind::Fire;
    else if (type == "explosion" || type == "player_explosion") kind = DamageKind::Explosion;
    else if (type == "arrow" || type == "mob_projectile" || type == "trident" || type == "fireball" || type == "thrown" || type == "spit") kind = DamageKind::Projectile;
    else if (type == "fall" || type == "fly_into_wall" || type == "stalagmite") kind = DamageKind::Fall;
    else if (type == "out_of_world" || type == "generic_kill") kind = DamageKind::OutOfWorld;
    // Who the blow came from, for the knockback a mob takes (the game's DamageSource.getSourcePosition).
    double fromX = origin.x, fromZ = origin.z;
    if (const std::string* at = find("location")) {
        const Pos p = position(*at, false);
        if (!p.ok) return;
        fromX = p.x;
        fromZ = p.z;
    } else if (find("entity") != nullptr) {
        const std::vector<Target> by = targets(arg("entity"), false);
        if (!by.empty()) {
            fromX = by.front().x;
            fromZ = by.front().z;
        }
    }
    int hit = 0;
    for (const Target& t : picked) {
        if (t.player) {
            if (s.hurt(amount, /*bypassCooldown=*/kind == DamageKind::OutOfWorld, /*bypassArmor=*/kind == DamageKind::OutOfWorld, kind)) ++hit;
        } else if (s.mobSim_ != nullptr) {
            Mob* mob = s.mobSim_->find(t.mobId);
            if (mob == nullptr || mob->dead()) continue;
            mob->invulnerable = 0;
            if (s.mobSim_->hurt(mob->id, amount, fromX, fromZ, 0.0f, false, kind == DamageKind::OutOfWorld)) ++hit;
        }
    }
    if (hit == 0) return fail(tr("commands.damage.invulnerable"));
    const std::string name = picked.size() == 1 ? picked.front().name : std::to_string(hit) + " entities";
    say(tr("commands.damage.success", {decimals(amount), name}));
}

// ---- /particle (ParticleCommand) --------------------------------------------------------------------------------
// particle <name> [<pos> [<delta> <speed> <count>] [force|normal] [<viewers>]]. The pictures come from this game's own particles/*.json through the
// particle engine's sprite atlas, so a name its assets do not have is not drawn (the engine says so by taking none of them). The options a few
// particles take ("dust{color:...}", "block{block_state:...}") are not read: the name is what is drawn.
void CommandRunner::particleCommand() {
    std::string name = arg("name");
    const std::size_t brace = name.find('{');
    if (brace != std::string::npos) name.erase(brace);
    name = stripNamespace(name);
    Pos at{origin.x, origin.y, origin.z, true};
    if (find("pos") != nullptr) {
        at = position(arg("pos"), false);
        if (!at.ok) return;
    }
    // ParticleCommand's own defaults: no delta, no speed, count 0 (one particle, whose velocity is the speed times the box - zero - and the particle's
    // scatter on top). The server sends this as a level_particles packet, so the client scatters it exactly as ClientPacketListener.handleParticleEvent
    // does (GameSession::addLevelParticles: nextGaussian() * box and nextGaussian() * speed for DEFAULT).
    Pos delta{0.0, 0.0, 0.0, true};
    if (find("delta") != nullptr) {
        delta = position(arg("delta"), false);
        if (!delta.ok) return;
    }
    const float speed = find("speed") != nullptr ? static_cast<float>(std::atof(arg("speed").c_str())) : 0.0f;
    const int count = find("count") != nullptr ? std::min(4096, std::max(0, std::atoi(arg("count").c_str()))) : 0;
    const bool force = std::find(literals.begin(), literals.end(), "force") != literals.end();
    if (!s.particles().hasSprites(name)) return fail(tr("commands.particle.failed") + " (this game's assets have no particle '" + name + "')");
    s.addLevelParticles(name, at.x, at.y, at.z, delta.x, delta.y, delta.z, speed, speed, speed, count, 0, force);
    say(tr("commands.particle.success", {name}));
}

// ---- /playsound and /stopsound (PlaySoundCommand, StopSoundCommand) -----------------------------------------------
// playsound <sound> <source> <targets> [<pos> <volume> <pitch> <minVolume>]: the sound events are the game's own (sounds.json), and Falcon's sound
// system plays one by its event name, so the event id without its namespace is what is handed over.
void CommandRunner::playSoundCommand() {
    std::string event = stripNamespace(arg("sound"));
    // The source literal is one of the tree's own ("master", "block", "hostile", ...); it is read back from the literals typed.
    SoundSource source = SoundSource::Master;
    for (const std::string& word : literals) {
        for (int i = 0; i < kSoundSourceCount; ++i) {
            if (word == soundSourceName(static_cast<SoundSource>(i))) source = static_cast<SoundSource>(i);
        }
    }
    if (!picksPlayer(arg("targets"))) return;
    const float volume = find("volume") != nullptr ? static_cast<float>(std::atof(arg("volume").c_str())) : 1.0f;
    const float pitch = find("pitch") != nullptr ? static_cast<float>(std::atof(arg("pitch").c_str())) : 1.0f;
    std::array<double, 3> at{origin.x, origin.y, origin.z};
    if (find("pos") != nullptr) {
        const Pos p = position(arg("pos"), false);
        if (!p.ok) return;
        at = {p.x, p.y, p.z};
    }
    s.playWorldSound(event, source, volume, pitch, &at);
    say(tr("commands.playsound.success.single", {event, s.services_.playerName}));
}

// stopsound <targets> [<source>] [<sound>]: every voice of that category (or that one event) is stopped. The sound system keeps what it started, so
// a sound that is already gone is simply not found.
void CommandRunner::stopSoundCommand() {
    if (!picksPlayer(arg("targets"))) return;
    std::string source;
    for (const std::string& word : literals) {
        for (int i = 0; i < kSoundSourceCount; ++i) {
            if (word == soundSourceName(static_cast<SoundSource>(i))) source = word;
        }
    }
    const std::string event = find("sound") != nullptr ? stripNamespace(arg("sound")) : std::string();
    const int stopped = s.services_.sounds.stopWhere(event, source);
    if (stopped == 0) return fail("No sound of that kind is playing");
    if (!event.empty()) return say(tr("commands.stopsound.success.source.sound", {event, source.empty() ? "*" : source}));
    if (!source.empty()) return say(tr("commands.stopsound.success.source.any", {source}));
    say(tr("commands.stopsound.success.sourceless.any"));
}

// ---- /clone (CloneCommands) -------------------------------------------------------------------------------------
// clone <begin> <end> <destination> [replace|masked|filtered <filter>|strict ...] [normal|force|move]. The source box is read into memory first, so a
// copy that runs into itself is the game's overlap error rather than a half-copied box (unless "force"). Blocks are what is copied: a chest's own
// contents are a block entity, and those are not moved (the game's clone carries them; Falcon's chests would go on holding what they held).
void CommandRunner::cloneBlocks() {
    const Pos begin = position(arg("begin"), true), end = position(arg("end"), true), dest = position(arg("destination"), true);
    if (!begin.ok || !end.ok || !dest.ok) return;
    if (find("targetDimension") != nullptr || find("sourceDimension") != nullptr) return fail("Falcon cannot clone between dimensions yet");
    if (has("strict")) return fail("Falcon cannot clone from another dimension's blocks with 'strict' yet (it compares block entities, which are not read here)");
    const int x0 = static_cast<int>(std::min(begin.x, end.x)), x1 = static_cast<int>(std::max(begin.x, end.x));
    const int y0 = static_cast<int>(std::min(begin.y, end.y)), y1 = static_cast<int>(std::max(begin.y, end.y));
    const int z0 = static_cast<int>(std::min(begin.z, end.z)), z1 = static_cast<int>(std::max(begin.z, end.z));
    const int dx = static_cast<int>(dest.x) - x0, dy = static_cast<int>(dest.y) - y0, dz = static_cast<int>(dest.z) - z0;
    if (y0 < kMinY || y1 >= kMaxY || y0 + dy < kMinY || y1 + dy >= kMaxY) return fail(tr("argument.pos.outofworld"));
    const long long volume = static_cast<long long>(x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1);
    const std::string maxText = s.gameRules_.count("max_block_modifications") != 0 ? s.gameRules_.at("max_block_modifications") : "32768";
    if (volume > std::atoll(maxText.c_str())) return fail(tr("commands.clone.toobig", {maxText, std::to_string(volume)}));
    // The two boxes may not share a cell unless the command says "force" (CloneCommands: the copy would read what it had already written).
    const bool overlap = x0 + dx <= x1 && x1 + dx >= x0 && y0 + dy <= y1 && y1 + dy >= y0 && z0 + dz <= z1 && z1 + dz >= z0;
    if (overlap && !has("force")) return fail(tr("commands.clone.overlap"));
    for (int x = std::min(x0, x0 + dx); x <= std::max(x1, x1 + dx); x += 16) {
        for (int z = std::min(z0, z0 + dz); z <= std::max(z1, z1 + dz); z += 16) {
            if (!s.renderer_.level().isLoaded(x, z)) return fail(tr("argument.pos.unloaded"));
        }
    }
    const bool masked = has("masked"), filtered = has("filtered");
    const std::string filter = arg("filter");
    std::vector<Block> source(static_cast<std::size_t>(volume), Block::Air);
    std::size_t i = 0;
    for (int y = y0; y <= y1; ++y) {
        for (int z = z0; z <= z1; ++z) {
            for (int x = x0; x <= x1; ++x) source[i++] = s.renderer_.level().block(x, y, z);
        }
    }
    const bool move = has("move");
    int changed = 0;
    s.renderer_.beginBatch();
    i = 0;
    for (int y = y0; y <= y1; ++y) {
        for (int z = z0; z <= z1; ++z) {
            for (int x = x0; x <= x1; ++x) {
                const Block old = source[i++];
                if (masked && s.registry_->isAir(old)) continue;
                if (filtered && !matches(old, filter)) continue;
                if (s.setBlock(x + dx, y + dy, z + dz, old)) ++changed;
                if (move) s.setBlock(x, y, z, Block::Air);
            }
        }
    }
    s.renderer_.endBatch();
    if (changed == 0) return fail(tr("commands.clone.failed"));
    say(tr("commands.clone.success", {std::to_string(changed)}));
}

// ---- /random (RandomCommand) ------------------------------------------------------------------------------------
// random value <range> | random roll <range> [<sequence>]. The world has one sequence here (the session's own dice), so the sequence name is accepted
// and ignored; reset is not offered because there is no sequence state to reset.
void CommandRunner::randomCommand() {
    if (has("reset")) return fail("Falcon keeps no random sequences to reset");
    const std::string text = arg("range");
    double lo = 0.0, hi = 0.0;
    if (!parseCommandRange(text, true, lo, hi)) return fail("Invalid range '" + text + "'");
    // RandomCommand: a range on its own is both ends; "5.." is 5 to the largest integer.
    if (hi - lo + 1.0 >= 2147483647.0) return fail(tr("commands.random.error.range_too_large"));
    if (hi < lo) return fail(tr("commands.random.error.range_too_small"));
    const int value = static_cast<int>(lo) + static_cast<int>(s.randomFloat() * static_cast<float>(hi - lo + 1.0));
    if (has("roll")) return say(tr("commands.random.roll", {s.services_.playerName, std::to_string(value), std::to_string(static_cast<int>(lo)), std::to_string(static_cast<int>(hi))}));
    say(tr("commands.random.sample.success", {std::to_string(value)}));
}

// ---- /tag (TagCommand) ------------------------------------------------------------------------------------------
// tag <targets> add|remove <name> | tag <targets> list. The tags live on the session (GameSession::tags_): the game keeps them in the scoreboard,
// which Falcon does not have, and they are not in the save yet, so they last as long as the world is open.
void CommandRunner::tagCommand() {
    const std::vector<Target> picked = targets(arg("targets"));
    if (picked.empty()) return;
    if (has("list")) {
        if (s.tags_.empty()) return say(tr(picked.size() == 1 ? "commands.tag.list.single.empty" : "commands.tag.list.multiple.empty",
                                           {picked.size() == 1 ? s.services_.playerName : std::to_string(picked.size())}));
        std::string list;
        for (const std::string& tag : s.tags_) list += (list.empty() ? "" : ", ") + tag;
        return say(tr(picked.size() == 1 ? "commands.tag.list.single.success" : "commands.tag.list.multiple.success",
                      {picked.size() == 1 ? s.services_.playerName : std::to_string(picked.size()), std::to_string(s.tags_.size()), list}));
    }
    std::string name = arg("name");
    if (name.size() >= 2 && name.front() == '"' && name.back() == '"') name = name.substr(1, name.size() - 2);
    if (name.empty()) return fail("A tag needs a name");
    if (has("add")) {
        if (s.tags_.count(name) != 0) return fail(tr("commands.tag.add.failed"));
        s.tags_.insert(name);
        return say(tr(picked.size() == 1 ? "commands.tag.add.success.single" : "commands.tag.add.success.multiple",
                      {name, picked.size() == 1 ? s.services_.playerName : std::to_string(picked.size())}));
    }
    if (has("remove")) {
        if (s.tags_.erase(name) == 0) return fail(tr("commands.tag.remove.failed"));
        return say(tr(picked.size() == 1 ? "commands.tag.remove.success.single" : "commands.tag.remove.success.multiple",
                      {name, picked.size() == 1 ? s.services_.playerName : std::to_string(picked.size())}));
    }
    unsupported("/tag with that form");
}

// ---- /locate (LocateCommand) ------------------------------------------------------------------------------------
// locate biome/structure: the same bounded nearest-site queries as LocateCommand.
void CommandRunner::locateCommand() {
    if (find("poi") != nullptr) return fail("Falcon cannot locate a point of interest: it keeps no points of interest");
    if (find("structure") != nullptr) {
        const std::string requested = stripNamespace(arg("structure"));
        const auto& dimension = s.dims_[static_cast<std::size_t>(s.dimension_)];
        if (dimension.structures == nullptr) return fail("Falcon has no structures in this dimension");
        if (std::find(dimension.structures->kinds().begin(), dimension.structures->kinds().end(), requested) == dimension.structures->kinds().end())
            return fail(tr("commands.locate.structure.invalid", {requested}));
        int x = 0, z = 0;
        if (!dimension.structures->nearestStructure(requested, static_cast<int>(std::floor(origin.x)), static_cast<int>(std::floor(origin.z)), &x, &z))
            return fail(tr("commands.locate.structure.not_found", {requested}));
        const double dx = static_cast<double>(x) - origin.x, dz = static_cast<double>(z) - origin.z;
        return say(tr("commands.locate.structure.success", {requested, std::string("[" + std::to_string(x) + ", ~, " + std::to_string(z) + "]"),
                                                               std::to_string(static_cast<int>(std::sqrt(dx * dx + dz * dz)))}));
    }
    const std::string wanted = "minecraft:" + stripNamespace(arg("biome"));
    if (wanted.rfind("minecraft:#", 0) == 0 || arg("biome").rfind('#', 0) == 0) return fail("Falcon cannot locate a biome tag yet");
    const auto generator = s.dims_[static_cast<std::size_t>(s.dimension_)].generator;
    if (generator == nullptr) return fail("Falcon has no biome map of this dimension");
    const int startX = static_cast<int>(std::floor(origin.x)), startZ = static_cast<int>(std::floor(origin.z));
    constexpr int kStep = 32;
    constexpr int kMaxRing = 6400 / kStep;  // 200 rings out: 6400 blocks
    for (int ring = 0; ring <= kMaxRing; ++ring) {
        for (int dz = -ring; dz <= ring; ++dz) {
            for (int dx = -ring; dx <= ring; ++dx) {
                if (ring != 0 && std::abs(dx) != ring && std::abs(dz) != ring) continue;  // (only the square's edge is new)
                const int x = startX + dx * kStep, z = startZ + dz * kStep;
                const int y = generator->surfaceHeightAt(x, z);
                if (generator->biomeNameAt(x, y, z) != wanted) continue;
                const double distance = std::sqrt(static_cast<double>((x - origin.x) * (x - origin.x) + (z - origin.z) * (z - origin.z)));
                return say(tr("commands.locate.biome.success",
                              {tr(biomeNameKey(wanted)), std::string("[" + std::to_string(x) + ", ~, " + std::to_string(z) + "]"),
                               std::to_string(static_cast<int>(distance))}));
            }
        }
    }
    fail(tr("commands.locate.biome.not_found", {tr(biomeNameKey(wanted))}));
}

// ---- /title (TitleCommand) --------------------------------------------------------------------------------------
// title <targets> title|subtitle|actionbar <component> | clear | reset | times <fadeIn> <stay> <fadeOut>. The big text and the line above the hotbar
// are the overlays the session already draws (the HUD's own, the same ones a mod or a server puts there).
void CommandRunner::titleCommand() {
    if (!picksPlayer(arg("targets"))) return;
    Overlays& overlays = s.overlays();
    const auto component = [&](const std::string& text) {
        const StyledText styled = parseChatComponentJson(text);
        return styled.empty() ? plainStyledText(text) : styled;
    };
    if (has("clear")) {
        overlays.clearTitles(true);
        return say(tr("commands.title.cleared.single", {s.services_.playerName}));
    }
    if (has("reset")) {
        overlays.setTitleTimes(TitleState::kDefaultFadeIn, TitleState::kDefaultStay, TitleState::kDefaultFadeOut);
        return say(tr("commands.title.reset.single", {s.services_.playerName}));
    }
    if (has("times")) {
        const auto ticks = [&](const char* name) {
            const auto parsed = daycycle::parseTime(arg(name));
            return parsed ? static_cast<int>(*parsed) : 0;
        };
        overlays.setTitleTimes(ticks("fadeIn"), ticks("stay"), ticks("fadeOut"));
        return say(tr("commands.title.times.single", {s.services_.playerName}));
    }
    const StyledText text = component(arg("title"));
    if (has("actionbar")) {
        overlays.showActionBar(text);
        return say(tr("commands.title.show.actionbar.single", {s.services_.playerName}));
    }
    if (has("subtitle")) {
        overlays.title().setSubtitle(text);  // Gui.setSubtitle: the subtitle alone does not restart anything
        return say(tr("commands.title.show.subtitle.single", {s.services_.playerName}));
    }
    if (has("title")) {
        overlays.title().show(text);
        return say(tr("commands.title.show.title.single", {s.services_.playerName}));
    }
    unsupported("/title with that form");
}

// ---- /advancement (AdvancementCommand) --------------------------------------------------------------------------
// advancement grant|revoke <targets> everything | only <id> | from <id> | through <id> | until <id>. The tree the screens draw is the one the
// command walks: a root, its parents and its children.
void CommandRunner::advancementCommand() {
    if (!picksPlayer(arg("targets"))) return;
    const AdvancementTree* tree = s.advancementTree();
    if (tree == nullptr) return fail("Falcon has not read the game's advancements");
    const bool grant = has("grant");
    if (!grant && !has("revoke")) return unsupported("/advancement with that form");
    std::vector<std::string> ids;
    if (has("everything")) {
        for (const AdvancementDef& def : tree->all()) ids.push_back(def.id);
    } else {
        const std::string path = stripNamespace(arg("advancement"));
        const int index = tree->indexOf(path);
        if (index < 0) return fail(tr("commands.advancement.advancementNotFound", {"minecraft:" + path}));
        const AdvancementDef& def = tree->all()[static_cast<std::size_t>(index)];
        if (has("only")) ids.push_back(def.id);
        else if (has("until")) {  // the parents, not this one
            for (std::string parent = def.parent; !parent.empty();) {
                ids.push_back(parent);
                const int next = tree->indexOf(parent);
                parent = next >= 0 ? tree->all()[static_cast<std::size_t>(next)].parent : std::string();
            }
        } else {  // from/through: this one and its parents
            for (std::string id = def.id; !id.empty();) {
                ids.push_back(id);
                const int next = tree->indexOf(id);
                id = next >= 0 ? tree->all()[static_cast<std::size_t>(next)].parent : std::string();
            }
        }
    }
    int changed = 0;
    for (const std::string& id : ids) {
        if (grant) {
            if (s.advancements_.insert(id).second) ++changed;
        } else if (s.advancements_.erase(id) != 0) {
            ++changed;
        }
    }
    if (changed == 0) {
        return fail(tr(grant ? (ids.size() == 1 ? "commands.advancement.grant.one.to.one.failure" : "commands.advancement.grant.many.to.one.failure")
                             : (ids.size() == 1 ? "commands.advancement.revoke.one.to.one.failure" : "commands.advancement.revoke.many.to.one.failure"),
                     {std::to_string(ids.size()), s.services_.playerName}));
    }
    say(tr(grant ? (changed == 1 ? "commands.advancement.grant.one.to.one.success" : "commands.advancement.grant.many.to.one.success")
                 : (changed == 1 ? "commands.advancement.revoke.one.to.one.success" : "commands.advancement.revoke.many.to.one.success"),
          {std::to_string(changed), s.services_.playerName}));
}

// ---- /recipe (RecipeCommand) ------------------------------------------------------------------------------------
// recipe give|take <targets> <recipe|*>.
// Where it stops: the game remembers which recipes a player has unlocked, and its book shows those. Falcon's book works the set out the other way
// round (it lists a recipe once the inventory holds something it takes; see RecipeBook), so there is no list to write to: the ids are kept in the
// session and reported as the game would, and the page goes on listing the same recipes.
void CommandRunner::recipeCommand() {
    if (!picksPlayer(arg("targets"))) return;
    const RecipeManager* recipes = recipeManager();
    if (recipes == nullptr) return fail("Falcon has not read the game's recipes");
    std::vector<std::string> ids;
    if (arg("recipe") == "*") {
        for (const ShapedRecipe& r : recipes->shaped()) ids.push_back(r.id);
        for (const ShapelessRecipe& r : recipes->shapeless()) ids.push_back(r.id);
        for (const TransmuteRecipe& r : recipes->transmute()) ids.push_back(r.id);
        for (const CookingRecipe& r : recipes->cooking()) ids.push_back(r.id);
    } else {
        const std::string path = stripNamespace(arg("recipe"));
        ids.push_back(path);
    }
    const bool give = has("give");
    int changed = 0;
    for (const std::string& id : ids) {
        if (give) {
            if (s.recipesUnlocked_.insert(id).second) ++changed;
        } else if (s.recipesUnlocked_.erase(id) != 0) {
            ++changed;
        }
    }
    if (changed == 0) return fail(tr(give ? "commands.recipe.give.failed" : "commands.recipe.take.failed"));
    say(tr(give ? "commands.recipe.give.success.single" : "commands.recipe.take.success.single", {std::to_string(changed), s.services_.playerName}));
}

// ---- /loot (LootCommand) ----------------------------------------------------------------------------------------
// loot give <players> loot <table> | mine <pos> [<tool>|mainhand|offhand] | fish <table> <pos> [<tool>|mainhand|offhand] | kill <entity>.
// The tables are the game's own (data/minecraft/loot_table): a block's own table is the one its drops come from, and a path ("gameplay/fishing")
// is rolled through the same reader.
void CommandRunner::lootCommand() {
    if (has("insert") || has("replace") || has("spawn")) return fail("Falcon can only /loot into a player's inventory (loot give), not into blocks or the ground");
    if (!has("give")) return unsupported("/loot with that form");
    if (!picksPlayer(arg("players"))) return;
    if (s.loot_ == nullptr) return fail("Falcon has not read the game's loot tables");
    std::vector<ItemStack> drops;
    std::string shownTable;  // what the message names: the table that was rolled, or the block it was mined from
    const ItemStack hand = s.inventory_.item(s.inventory_.selected);
    if (has("kill")) {
        const std::vector<Target> killed = targets(arg("target"));
        if (killed.empty()) return;
        bool any = false;
        for (const Target& t : killed) {
            if (t.player) return fail("Falcon cannot loot a player: only mobs have a loot table here");
            const Mob* mob = s.mobSim_ != nullptr ? s.mobSim_->find(t.mobId) : nullptr;
            if (mob == nullptr || mob->species == nullptr || mob->baby()) continue;
            any = true;
            // Mob.dropCustomDeathLoot's own table (the species' drops): a chance, then a count between its two ends.
            for (const MobDrop& drop : mob->species->drops) {
                if (drop.item == nullptr) break;
                if (s.randomFloat() >= drop.chance) continue;
                const auto item = itemRegistry().find(drop.item);
                const int n = drop.min + (drop.max > drop.min ? static_cast<int>(s.randomFloat() * static_cast<float>(drop.max - drop.min + 1)) : 0);
                if (n <= 0 || !item || *item == Item::Air) continue;
                drops.push_back(ItemStack(*item, n));
            }
        }
        if (!any) return fail(tr("argument.entity.notfound.entity"));
    } else if (has("mine")) {
        const Pos p = position(arg("pos"), true);
        if (!p.ok) return;
        const int x = static_cast<int>(p.x), y = static_cast<int>(p.y), z = static_cast<int>(p.z);
        if (y < kMinY || y >= kMaxY) return fail(tr("argument.pos.outofworld"));
        if (!s.renderer_.level().isLoaded(x, z)) return fail(tr("argument.pos.unloaded"));
        const ItemStack tool = find("tool") != nullptr ? itemStackArg(arg("tool")) : hand;
        const Block source = s.renderer_.level().block(x, y, z);
        shownTable = "minecraft:" + s.registry_->type(source).name;
        drops = s.loot_->drops(source, tool, s.rng_, s.lootLuck());
    } else if (has("loot") || has("fish")) {
        std::string path = stripNamespace(arg("loot_table"));
        if (path.rfind("blocks/", 0) == 0) path.erase(0, 7);
        shownTable = path;
        drops = s.loot_->roll(path, s.rng_, s.lootLuck(), has("fish"), find("tool") != nullptr ? itemStackArg(arg("tool")) : hand);
    } else {
        return unsupported("/loot with that form");
    }
    if (drops.empty()) {
        return fail(tr(shownTable.empty() ? "commands.drop.no_loot_table" : "commands.drop.no_loot_table.block",
                       {shownTable.empty() ? std::string("this entity") : shownTable}));
    }
    const std::string shown = "[" + itemDisplayName(drops.front(), s.services_.language) + "]";
    int given = 0;
    for (ItemStack& stack : drops) {
        given += stack.count;
        s.inventory_.add(stack);
        if (!stack.isEmpty()) s.dropFromPlayer(stack);
    }
    if (!shownTable.empty()) return say(tr("commands.drop.success.single_with_table", {std::to_string(given), shown, shownTable}));
    say(tr("commands.drop.success.single", {std::to_string(given), shown}));
}

// ---- /attribute (AttributeCommand) ------------------------------------------------------------------------------
// attribute <target> <attribute> get [<scale>] | base get|set|reset ...
// The attributes Falcon simulates are the ones a PlayerAttributes holds (world/player.hpp); anything else is the game's "has no attribute". The
// modifiers are left out: the effects own theirs (GameSession::applyEffectAttributes rewrites them every time an effect comes or goes).
void CommandRunner::attributeCommand() {
    if (!picksPlayer(arg("target"))) return;
    const std::string id = stripNamespace(arg("attribute"));
    struct Named {
        const char* name;
        double PlayerAttributes::*field;
    };
    static const Named kFields[] = {
        {"movement_speed", &PlayerAttributes::movementSpeed}, {"sneaking_speed", &PlayerAttributes::sneakingSpeed},
        {"step_height", &PlayerAttributes::stepHeight},       {"jump_strength", &PlayerAttributes::jumpStrength},
        {"gravity", &PlayerAttributes::gravity},              {"safe_fall_distance", &PlayerAttributes::safeFallDistance},
        {"fall_damage_multiplier", &PlayerAttributes::fallDamageMultiplier}, {"air_drag_modifier", &PlayerAttributes::airDragModifier},
        {"friction_modifier", &PlayerAttributes::frictionModifier}, {"movement_efficiency", &PlayerAttributes::movementEfficiency},
        {"water_movement_efficiency", &PlayerAttributes::waterMovementEfficiency}, {"bounciness", &PlayerAttributes::bounciness},
    };
    double PlayerAttributes::*field = nullptr;
    for (const Named& f : kFields) {
        if (id == f.name) field = f.field;
    }
    const std::string shown = "minecraft:" + id;
    if (field == nullptr) return fail(tr("commands.attribute.failed.no_attribute", {s.services_.playerName, shown}));
    PlayerAttributes& attributes = s.player_.attributes;
    if (has("modifier")) return fail("Falcon cannot add attribute modifiers from a command yet: the effects own them (see applyEffectAttributes)");
    const double scale = find("scale") != nullptr ? std::atof(arg("scale").c_str()) : 1.0;
    const auto show = [&](double value, const char* key) { say(tr(key, {shown, s.services_.playerName, decimals(value * scale)})); };
    if (has("base")) {
        if (has("set")) {
            attributes.*field = std::atof(arg("value").c_str());
            return show(attributes.*field, "commands.attribute.base_value.set.success");
        }
        if (has("reset")) {
            attributes.*field = PlayerAttributes{}.*field;
            return show(attributes.*field, "commands.attribute.base_value.reset.success");
        }
        return show(attributes.*field, "commands.attribute.base_value.get.success");
    }
    show(attributes.*field, "commands.attribute.value.get.success");
}

// ---- /tick (TickCommand) ----------------------------------------------------------------------------------------
// tick freeze|unfreeze|step|sprint|rate|query. Freezing stops the world's ticks (the picture goes on being drawn); the rate is how many game ticks a
// second the world runs at. A sprint is the ticks of that many seconds run as fast as a frame can take them, which is what the game's sprint is for.
void CommandRunner::tickCommand() {
    const auto status = [&] {
        return s.tickFrozen_ ? tr("commands.tick.status.frozen") : tr("commands.tick.status.running");
    };
    if (has("freeze")) {
        s.tickFrozen_ = true;
        return say(tr("commands.tick.status.frozen"));
    }
    if (has("unfreeze")) {
        s.tickFrozen_ = false;
        s.tickSteps_ = 0;
        return say(tr("commands.tick.status.running"));
    }
    if (has("step")) {
        if (!s.tickFrozen_) return fail(tr("commands.tick.step.fail"));
        const auto parsed = daycycle::parseTime(arg("time"));
        if (!parsed) return fail("Invalid time '" + arg("time") + "'");
        s.tickSteps_ += static_cast<int>(*parsed);
        return say(tr("commands.tick.step.success", {std::to_string(parsed ? *parsed : 0)}));
    }
    if (has("sprint")) {
        // SprintCommand: the ticks of that time run back to back. Here they are handed to the frames that follow (ten a frame, as any catch-up is),
        // so the report says the rate the world is set to rather than a rate measured over a sprint that is still going.
        if (has("stop")) {
            s.tickSteps_ = 0;
            return say(tr("commands.tick.sprint.stop.success"));
        }
        const auto parsed = daycycle::parseTime(arg("time"));
        if (!parsed) return fail("Invalid time '" + arg("time") + "'");
        s.tickFrozen_ = true;  // (the ticks that run are the ones the sprint hands over)
        s.tickSteps_ += static_cast<int>(*parsed);
        return say(tr("commands.tick.sprint.report", {decimals(s.tickRate_), decimals(1000.0 / s.tickRate_)}));
    }
    if (has("rate")) {
        const double rate = std::atof(arg("rate").c_str());
        s.tickRate_ = std::clamp(rate, 1.0, 10000.0);
        return say(tr("commands.tick.rate.success", {decimals(s.tickRate_)}));
    }
    if (has("query")) {
        const double ms = s.frameMillis();
        if (s.tickFrozen_) return say(tr("commands.tick.status.frozen"));
        return say(tr("commands.tick.query.rate.running", {decimals(s.tickRate_), decimals(ms), decimals(1000.0 / s.tickRate_)}));
    }
    say(status());
}

// ---- /spectate (SpectateCommand) --------------------------------------------------------------------------------
// spectate [<player>] <target>: the camera rides on that mob (GameSession::spectateId_ follows it every tick), which is what the game's spectator
// does. Only a spectator may do it, and only mobs can be watched (there is one player here).
void CommandRunner::spectateCommand() {
    if (s.info_.gameType != 3) return fail(tr("commands.spectate.not_spectator", {s.services_.playerName}));
    if (find("player") != nullptr && !picksPlayer(arg("player"))) return;
    const std::vector<Target> picked = targets(arg("target"));
    if (picked.empty()) return;
    for (const Target& t : picked) {
        if (t.player) return fail(tr("commands.spectate.self"));
        const Mob* mob = s.mobSim_ != nullptr ? s.mobSim_->find(t.mobId) : nullptr;
        if (mob == nullptr || mob->dead() || mob->species == nullptr) return fail(tr("commands.spectate.cannot_spectate", {t.name}));
        s.spectateId_ = t.mobId;
        return say(tr("commands.spectate.success.started", {t.name}));
    }
}


// ---------------------------------------------------------------------------------------------------------------
// GameSession

CommandContext GameSession::commandContext() const {
    CommandContext c;
    c.playerName = services_.playerName;
    c.cheats = info_.allowCommands || permissionLevel_ >= 2;  // (a server's gamemaster can run the commands that need one, as on a cheats world)
    c.names = [this](const std::string& registry) -> const std::vector<std::string>& {
        auto it = registryNames_.find(registry);
        if (it != registryNames_.end()) return it->second;
        std::vector<std::string> names;
        if (registry == "minecraft:item") {
            for (const ItemType& t : itemRegistry().items()) {
                if (t.name != "air") names.push_back("minecraft:" + t.name);
            }
        } else if (registry == "minecraft:block") {
            for (const BlockType& t : registry_->blocks()) {
                if (t.name != "air" || true) names.push_back("minecraft:" + t.name);
            }
        } else if (registry == "minecraft:entity_type") {
            names = {"minecraft:falling_block", "minecraft:item", "minecraft:tnt"};  // (what Falcon can summon)
        } else if (registry == "minecraft:mob_effect" || registry == "minecraft:particle_type" || registry == "minecraft:sound_event" ||
                   registry == "minecraft:attribute") {
            names = gameRegistry(dataRoot_, registry);
        } else if (registry == "minecraft:enchantment" && enchantments_ != nullptr) {
            for (const EnchantmentDef& def : enchantments_->all()) names.push_back(def.id);
        } else if (registry == "minecraft:recipe" && recipeManager() != nullptr) {
            const RecipeManager& recipes = *recipeManager();
            for (const ShapedRecipe& r : recipes.shaped()) names.push_back("minecraft:" + r.id);
            for (const ShapelessRecipe& r : recipes.shapeless()) names.push_back("minecraft:" + r.id);
            for (const TransmuteRecipe& r : recipes.transmute()) names.push_back("minecraft:" + r.id);
            for (const CookingRecipe& r : recipes.cooking()) names.push_back("minecraft:" + r.id);
        }
        std::sort(names.begin(), names.end());
        return registryNames_.emplace(registry, std::move(names)).first->second;
    };
    return c;
}

void GameSession::applyGameRule(const std::string& rule, const std::string& value) {
    const bool on = value == "true";
    if (rule == "random_tick_speed" && physics_) physics_->setRandomTickSpeed(std::atoi(value.c_str()));
    else if (rule == "tnt_explodes" && physics_) physics_->setTntExplodes(on);
    else if (rule == "fire_spread_radius_around_player" && physics_) physics_->setFireSpreadRadius(std::atoi(value.c_str()));
    else if (rule == "max_snow_accumulation_height" && physics_) physics_->setMaxSnowAccumulationHeight(std::atoi(value.c_str()));
}

const std::map<std::string, std::string>& GameSession::knownGameRules() { return defaultGameRules(); }

std::string GameSession::gameRuleValue(const std::string& rule) const {
    const auto it = gameRules_.find(rule);
    if (it != gameRules_.end()) return it->second;
    const auto known = defaultGameRules().find(rule);
    return known != defaultGameRules().end() ? known->second : std::string();
}

void GameSession::setGameRule(const std::string& rule, const std::string& value) {
    if (defaultGameRules().count(rule) == 0) return;
    gameRules_[rule] = value;
    applyGameRule(rule, value);
}

// A new advancement: remembered, and told to the chat the way the game does ("<name> has made the advancement [Title]") unless the game rule says not to.
bool GameSession::grantAdvancement(const std::string& id) {
    if (!advancements_.insert(id).second) return false;
    if (gameRuleOn("show_advancement_messages")) {
        const std::string slash = id.find('/') == std::string::npos ? id : id.substr(0, id.find('/')) + "." + id.substr(id.find('/') + 1);
        const std::string title = services_.language.get("advancements." + slash + ".title");
        addChatMessage(fill(services_.language.get("chat.type.advancement.task"), {services_.playerName, "[" + title + "]"}));
    }
    return true;
}

bool GameSession::gameRuleOn(const std::string& rule) const {
    const auto it = gameRules_.find(rule);
    if (it != gameRules_.end()) return it->second == "true";
    return defaultGameRules().count(rule) != 0 && defaultGameRules().at(rule) == "true";
}

void GameSession::runCommand(const std::string& text) {
    // A command typed in the chat runs as the player and from where the player stands.
    runCommandAs(text, true, 0, CommandOrigin{player_.x, player_.y, player_.z, player_.yaw, player_.pitch}, 0);
}

// One reading of /execute's modifiers, in the order they were typed: /execute's chain changes where a command runs from and which entity it runs as,
// and the command after `run` is run once for each of the frames the chain leaves (ExecuteCommand.performCommand's own loop).
void GameSession::runCommandAs(const std::string& text, bool selfIsPlayer, int selfMob, const CommandOrigin& typedOrigin, int depth) {
    if (!commands_) {
        addChatMessage(std::string(kSection) + "cThe game's command list is missing, so Falcon cannot run commands");
        return;
    }
    const CommandContext context = commandContext();
    const CommandParse parse = parseCommand(*commands_, context, text);
    if (!parse.complete) {
        // The game's own report: the error in red, then the command up to the mistake with a marker at it.
        const std::string message = parse.error.rfind("command.", 0) == 0 ? services_.language.get(parse.error) : parse.error;
        addChatMessage(std::string(kSection) + "c" + message);
        // (CommandSuggestions / Commands.performCommand: the last ten characters before the mistake, the rest underlined, then the marker)
        const std::string full = "/" + text;
        const std::size_t cursor = std::min(parse.errorAt + 1, full.size());
        const std::size_t from = cursor > 10 ? cursor - 10 : 0;
        std::string line = std::string(kSection) + "7" + (cursor > 10 ? "..." : "") + full.substr(from, cursor - from);
        if (cursor < full.size()) line += std::string(kSection) + "c" + kSection + "n" + full.substr(cursor);
        line += std::string(kSection) + "c" + kSection + "o" + services_.language.get("command.context.here");
        addChatMessage(line);
        return;
    }
    const CommandNode& first = *parse.parts.front().node;
    // A command may only be turned into another command a few times over: "execute run execute run execute ..." has to end somewhere.
    if (depth > 16) {
        addChatMessage(std::string(kSection) + "c/execute is nested too deeply");
        return;
    }
    if (first.name != "execute" || !first.redirect.empty()) {
        CommandRunner runner(*this);
        runner.selfIsPlayer = selfIsPlayer;
        runner.selfMob = selfMob;
        runner.origin = typedOrigin;
        if (!selfIsPlayer && mobSim_ != nullptr) {  // (what a mob says, or what a message that names its target calls it)
            if (const Mob* m = mobSim_->find(selfMob); m != nullptr && m->species != nullptr) runner.selfName = services_.language.get("entity.minecraft." + std::string(m->species->id));
        }
        for (const CommandPart& part : parse.parts) {
            const std::string word = text.substr(part.start, part.end - part.start);
            if (part.node->isArgument()) runner.args.emplace_back(part.node->name, word);
            else runner.literals.push_back(word);
        }
        runner.command = first.redirect.empty() ? first.name : first.redirect.front();
        runner.run();
        return;
    }

    // ---- /execute ----
    struct Frame {
        bool player = true;
        int mobId = 0;
        CommandOrigin origin;
        bool eyes = false;  // the origin is at the eyes (anchored eyes), not the feet
    };
    struct Term {
        std::string word;   // the text typed for it (a literal's own word, or an argument's value)
        std::string node;   // the node's name ("pos", "targets", "block" ...): what the modifier is, for an argument
        bool argument = false;
    };
    std::vector<Term> terms;
    std::size_t runAt = std::string::npos;  // where the command after "run" starts
    for (const CommandPart& part : parse.parts) {
        if (part.node->redirectsToRoot) {  // "run": a whole command follows
            runAt = part.end + 1;
            break;
        }
        terms.push_back({text.substr(part.start, part.end - part.start), part.node->name, part.node->isArgument()});
    }
    // What the chain may change. `frames` is who it runs as (and where); a mob is not the player, so its @s is itself.
    std::vector<Frame> frames = {Frame{selfIsPlayer, selfMob, typedOrigin, false}};
    CommandRunner probe(*this);  // (for the selectors' messages and their reading of the text)
    probe.selfIsPlayer = selfIsPlayer;
    probe.selfMob = selfMob;
    probe.origin = typedOrigin;
    const auto eyeHeight = [&](const Frame& f) {
        if (f.player) return Player::kEyeHeight;
        const Mob* m = mobSim_ != nullptr ? mobSim_->find(f.mobId) : nullptr;
        return m != nullptr ? m->eyeY() - m->y : static_cast<double>(Player::kEyeHeight);
    };
    for (std::size_t i = 1; i < terms.size();) {
        const std::string& word = terms[i].word;
        const auto argumentAt = [&](std::size_t index) -> std::string { return index < terms.size() && terms[index].argument ? terms[index].word : std::string(); };
        const auto wordAt = [&](std::size_t index) -> std::string { return index < terms.size() ? terms[index].word : std::string(); };
        const auto unsupportedModifier = [&](const std::string& what) { addChatMessage(std::string(kSection) + "cFalcon cannot run /execute " + what + " yet"); };
        if (word == "as" || word == "at") {
            probe.origin = frames.front().origin;
            probe.selfIsPlayer = frames.front().player;
            probe.selfMob = frames.front().mobId;
            const std::vector<CommandRunner::Target> picked = probe.targets(argumentAt(i + 1));
            if (picked.empty()) return;
            std::vector<Frame> next;
            for (const Frame& f : frames) {
                for (const CommandRunner::Target& t : picked) {
                    Frame made = f;
                    made.player = t.player;
                    made.mobId = t.mobId;
                    if (word == "at") {  // `at`: the frame's place and facing become the entity's
                        made.origin.x = t.x;
                        made.origin.y = t.y;
                        made.origin.z = t.z;
                        made.origin.yaw = t.yaw;
                        made.origin.pitch = t.pitch;
                    }
                    next.push_back(made);
                }
            }
            frames = std::move(next);
            i += 2;
            continue;
        }
        if (word == "positioned") {
            // "positioned <pos>" (the argument is the place), or "positioned as|over <targets|heightmap>" (a literal, then its argument).
            const bool direct = i + 1 < terms.size() && terms[i + 1].argument;
            const std::string what = i + 1 < terms.size() ? terms[i + 1].node : std::string();
            const std::string value = direct ? argumentAt(i + 1) : argumentAt(i + 2);
            const std::size_t used = direct ? 2 : 3;
            if (what == "pos") {
                probe.origin = frames.front().origin;
                const CommandRunner::Pos p = probe.position(value, false);
                if (!p.ok) return;
                for (Frame& f : frames) {
                    f.origin.x = p.x;
                    f.origin.y = p.y;
                    f.origin.z = p.z;
                }
            } else if (what == "as") {
                probe.origin = frames.front().origin;
                const std::vector<CommandRunner::Target> picked = probe.targets(value);
                if (picked.empty()) return;
                for (Frame& f : frames) {
                    f.origin.x = picked.front().x;
                    f.origin.y = picked.front().y;
                    f.origin.z = picked.front().z;
                }
            } else if (what == "over") {  // the top of the world's ground: the only heightmap Falcon has (world_surface, and the two that are nearly it)
                if (value != "world_surface" && value != "motion_blocking" && value != "motion_blocking_no_leaves" && value != "ocean_floor") {
                    unsupportedModifier("positioned over " + value);
                    return;
                }
                const auto generator = dims_[static_cast<std::size_t>(dimension_)].generator;
                if (generator == nullptr) return unsupportedModifier("positioned over (this dimension has no heightmap)");
                for (Frame& f : frames) f.origin.y = generator->surfaceHeightAt(static_cast<int>(std::floor(f.origin.x)), static_cast<int>(std::floor(f.origin.z)));
            } else {
                unsupportedModifier("positioned " + what);
                return;
            }
            i += used;
            continue;
        }
        if (word == "rotated") {
            // "rotated <rotation>" (that argument is the facing), or "rotated as <targets>".
            const bool direct = i + 1 < terms.size() && terms[i + 1].argument;
            const std::string what = i + 1 < terms.size() ? terms[i + 1].node : std::string();
            const std::string value = direct ? argumentAt(i + 1) : argumentAt(i + 2);
            if (what == "rot") {  // "yaw pitch", read against the frame's own facing when it is ~
                const std::size_t space = value.find(' ');
                const std::string yawText = value.substr(0, space), pitchText = space == std::string::npos ? std::string("~") : value.substr(space + 1);
                const auto angle = [](const std::string& w, float base) { return !w.empty() && w[0] == '~' ? base + static_cast<float>(w.size() > 1 ? std::atof(w.c_str() + 1) : 0.0) : static_cast<float>(std::atof(w.c_str())); };
                for (Frame& f : frames) {
                    f.origin.yaw = angle(yawText, f.origin.yaw);
                    f.origin.pitch = std::clamp(angle(pitchText, f.origin.pitch), -90.0f, 90.0f);
                }
            } else if (what == "as") {
                probe.origin = frames.front().origin;
                const std::vector<CommandRunner::Target> picked = probe.targets(value);
                if (picked.empty()) return;
                for (Frame& f : frames) {
                    f.origin.yaw = picked.front().yaw;
                    f.origin.pitch = picked.front().pitch;
                }
            } else {
                unsupportedModifier("rotated " + what);
                return;
            }
            i += direct ? 2 : 3;
            continue;
        }
        if (word == "align") {  // the frame is put on the block corner along each axis it names
            const std::string axes = argumentAt(i + 1);
            for (Frame& f : frames) {
                if (axes.find('x') != std::string::npos) f.origin.x = std::floor(f.origin.x);
                if (axes.find('y') != std::string::npos) f.origin.y = std::floor(f.origin.y);
                if (axes.find('z') != std::string::npos) f.origin.z = std::floor(f.origin.z);
            }
            i += 2;
            continue;
        }
        if (word == "anchored") {  // the origin moves from the feet to the eyes (or back again)
            const std::string anchor = argumentAt(i + 1);
            for (Frame& f : frames) {
                const bool eyes = anchor == "eyes";
                if (eyes == f.eyes) continue;
                f.origin.y += eyes ? eyeHeight(f) : -eyeHeight(f);
                f.eyes = eyes;
            }
            i += 2;
            continue;
        }
        if (word == "facing") {
            const std::string what = i + 1 < terms.size() ? terms[i + 1].node : std::string();
            std::size_t used = 3;
            double tx = 0.0, ty = 0.0, tz = 0.0;
            if (what == "pos") {
                probe.origin = frames.front().origin;
                const CommandRunner::Pos p = probe.position(argumentAt(i + 2), false);
                if (!p.ok) return;
                tx = p.x;
                ty = p.y;
                tz = p.z;
            } else if (what == "entity") {
                probe.origin = frames.front().origin;
                const std::vector<CommandRunner::Target> picked = probe.targets(argumentAt(i + 2));
                if (picked.empty()) return;
                tx = picked.front().x;
                ty = picked.front().y + (argumentAt(i + 3) == "eyes" ? Player::kEyeHeight : 0.0);
                tz = picked.front().z;
                if (!argumentAt(i + 3).empty()) used = 4;
            } else {
                unsupportedModifier("facing " + what);
                return;
            }
            for (Frame& f : frames) {
                const double eye = f.origin.y + (f.eyes ? 0.0 : eyeHeight(f));
                const double dx = tx - f.origin.x, dy = ty - eye, dz = tz - f.origin.z;
                const double flat = std::sqrt(dx * dx + dz * dz);
                f.origin.yaw = static_cast<float>(std::atan2(-dx, dz) * 180.0 / 3.14159265358979323846);
                f.origin.pitch = std::clamp(static_cast<float>(-std::atan2(dy, flat) * 180.0 / 3.14159265358979323846), -90.0f, 90.0f);
            }
            i += used;
            continue;
        }
        if (word == "in") {
            const std::string dimension = stripNamespace(argumentAt(i + 1));
            const int wanted = dimension == "overworld" ? 0 : dimension == "the_nether" ? 1 : dimension == "the_end" ? 2 : -1;
            if (wanted < 0) return addChatMessage(std::string(kSection) + "cUnknown dimension '" + argumentAt(i + 1) + "'");
            if (wanted != dimension_) return unsupportedModifier("in another dimension");
            i += 2;
            continue;
        }
        if (word == "summon") {
            const std::string entity = stripNamespace(argumentAt(i + 1));
            if (frames.empty()) return;
            CommandRunner summoner(*this, "summon");
            summoner.args.emplace_back("entity", entity);
            summoner.origin = frames.front().origin;
            const std::string pos = std::to_string(frames.front().origin.x) + " " + std::to_string(frames.front().origin.y) + " " + std::to_string(frames.front().origin.z);
            summoner.args.emplace_back("pos", pos);
            summoner.summon();
            i += 2;
            continue;
        }
        if (word == "if" || word == "unless") {
            const bool negate = word == "unless";
            const std::string what = i + 1 < terms.size() ? terms[i + 1].node : std::string();
            bool passed = false;
            std::size_t used = 0;
            probe.origin = frames.front().origin;
            if (what == "block") {  // if block <pos> <block predicate>
                const CommandRunner::Pos p = probe.position(argumentAt(i + 2), true);
                if (!p.ok) return;
                const int x = static_cast<int>(p.x), y = static_cast<int>(p.y), z = static_cast<int>(p.z);
                if (y < kMinY || y >= kMaxY || !renderer_.level().isLoaded(x, z)) passed = false;
                else passed = probe.matches(renderer_.level().block(x, y, z), argumentAt(i + 3));
                used = 4;
            } else if (what == "blocks") {  // if blocks <start> <end> <destination> all|masked
                const CommandRunner::Pos start = probe.position(argumentAt(i + 2), true), end = probe.position(argumentAt(i + 3), true);
                const CommandRunner::Pos dest = probe.position(argumentAt(i + 4), true);
                const std::string mode = wordAt(i + 5);  // "all" or "masked" (a literal)
                used = 6;
                if (!start.ok || !end.ok || !dest.ok) return;
                const int x0 = static_cast<int>(std::min(start.x, end.x)), x1 = static_cast<int>(std::max(start.x, end.x));
                const int y0 = static_cast<int>(std::min(start.y, end.y)), y1 = static_cast<int>(std::max(start.y, end.y));
                const int z0 = static_cast<int>(std::min(start.z, end.z)), z1 = static_cast<int>(std::max(start.z, end.z));
                const long long volume = static_cast<long long>(x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1);
                if (volume > 32768) return addChatMessage(std::string(kSection) + "c" + fill(services_.language.get("execute.blocks.toobig"), {"32768", std::to_string(volume)}));
                const int dx = static_cast<int>(dest.x) - x0, dy = static_cast<int>(dest.y) - y0, dz = static_cast<int>(dest.z) - z0;
                passed = true;
                for (int y = y0; y <= y1 && passed; ++y) {
                    for (int z = z0; z <= z1 && passed; ++z) {
                        for (int x = x0; x <= x1 && passed; ++x) {
                            const Block a = renderer_.level().block(x, y, z);
                            if (mode == "masked" && registry_->isAir(a)) continue;
                            if (a != renderer_.level().block(x + dx, y + dy, z + dz)) passed = false;
                        }
                    }
                }
            } else if (what == "entity") {
                passed = !probe.targets(argumentAt(i + 2), false).empty();
                used = 3;
            } else if (what == "dimension") {
                const std::string dimension = stripNamespace(argumentAt(i + 2));
                passed = (dimension == "overworld" && dimension_ == 0) || (dimension == "the_nether" && dimension_ == 1) || (dimension == "the_end" && dimension_ == 2);
                used = 3;
            } else if (what == "loaded") {
                const CommandRunner::Pos p = probe.position(argumentAt(i + 2), true);
                if (!p.ok) return;
                passed = renderer_.level().isLoaded(static_cast<int>(p.x), static_cast<int>(p.z));
                used = 3;
            } else if (what == "biome") {
                const CommandRunner::Pos p = probe.position(argumentAt(i + 2), true);
                if (!p.ok) return;
                const auto generator = dims_[static_cast<std::size_t>(dimension_)].generator;
                const std::string wanted = "minecraft:" + stripNamespace(argumentAt(i + 3));
                passed = generator != nullptr && generator->biomeNameAt(static_cast<int>(p.x), static_cast<int>(p.y), static_cast<int>(p.z)) == wanted;
                used = 4;
            } else {
                unsupportedModifier(word + " " + what);
                return;
            }
            if (passed == negate) {  // the test did not pass: nothing after it runs (ExecuteCommand.ifUnless)
                if (runAt == std::string::npos) addChatMessage(services_.language.get("execute.conditional.fail"));  // (an /execute that only tests says so)
                return;
            }
            i += used;
            continue;
        }
        if (word == "run") return;  // (never reached: the part with redirectsToRoot ends the walk)
        unsupportedModifier(word);
        return;
    }
    if (runAt == std::string::npos || runAt >= text.size()) {
        addChatMessage(services_.language.get("execute.conditional.pass"));  // (the chain was all tests, and they held)
        return;
    }
    const std::string sub = text.substr(runAt);
    for (const Frame& f : frames) runCommandAs(sub, f.player, f.mobId, f.origin, depth + 1);
}

}  // namespace falcon
