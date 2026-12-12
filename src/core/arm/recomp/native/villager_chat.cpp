// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// Talking with a villager through Claude: the mod's Hold R + A chat (blob/aichat.c, tools/build_aichat.py). The
// mod's ai_bridge() is replaced here:
//   ai_bridge(0 BEGIN, name, town, slot)  a chat starts with the villager whose save slot is `slot` (name: UTF-16;
//                                      town: the residents, 10 x {u32 slot, u16 name[24]}, blob/aichat.c ai_town)
//   ai_bridge(1 SEND, line, 0, 0)      the player said `line` (UTF-16, from the game's keyboard)
//   ai_bridge(2 POLL, page, cap, 0)    0 = still answering; 1..12 = a page of the answer is in `page` (UTF-16, lines
//                                      split to fit the talk window), shown with that mood; -1 = nothing more
//   ai_bridge(3 END, 0, 0, 0)          the chat is over
//   ai_bridge(4 ASK) / (5 WAIT)        the frontend's text box / waiting for the answer (see AskOp, WaitOp)
//   ai_bridge(6 READY)                 1 = a chat can start (else holding R is a normal talk)
//   ai_bridge(7 GIFT)                  the item the villager just gave (once, for the pockets); 0 = none. Gifts: up to
//                                      GIFTS_A_DAY a game day, one per villager, logged in ai_chat/gifts.txt
//   ai_bridge(8 LETTER, buf, cap)      a Claude-written letter due today into buf (see LetterOp): 1, else 0. The
//                                      waiting ones: acnl_saves/<town>/ai_letters.txt, read at every game start
//   ai_bridge(9 LETTER_DONE, 0, r)     the game posted it (1), dropped it (2: the villager moved away), or found no
//                                      room for it (0: kept for later). After each chat: notes, maybe a bit of
//                                      gossip for the town (GossipPart) and maybe a letter (AfterChat, a worker thread)
//   ai_bridge(10 APPROACH, list, n, f) the index of the villager in `list` who comes over to chat now, else -1
//                                      (ApproachOp; f: forced from the debug menu); its BEGIN has ai_info +608 set
//                                      and it speaks first
//   ai_bridge(11 LETTER_NOW, name, town, slot)  the debug menu: that villager writes a letter now, posted at once
//   ai_bridge(12 EMOTE)                the reaction the player's last line asks for (*blushes*), once; 0 = none
//   ai_bridge(13 CALLBACK, 0, 0, slot) a plain talk with that villager is starting: 1 = it opens with its callback
//                                      line (CallbackOp: written by Claude after their last chat), else 0
//   ai_bridge(14 CB_PAGE, page, cap)   the callback's next page (as POLL: 1..12 its mood), 0 = no more
//   ai_bridge(15 LETTER_IN, name, town, slot)  the player's letter (town + 616) reached that villager and the game
//                                      will answer it: Claude writes the answer (LetterInOp; letters both ways)
// A chat runs one Claude Code process (headless, stream-json) on the user's own Claude subscription: no API key.
// Windows starts claude.exe itself. Android talks to the chat helper in Termux (android-extra/termux/chat_helper.py,
// 127.0.0.1:47901), which runs Claude Code in Termux's Debian and passes the same stream-json lines both ways; the app
// starts it when it doesn't answer (Core::SetRecompChatHelper: Termux's RUN_COMMAND).
// The villager's persona is its system prompt; what it remembers of earlier chats is kept per villager next to the
// town's save (acnl_saves/<town>/ai_chat/).

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <ctime>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include <fmt/format.h>
#include <json.hpp>
#include "common/file_util.h"
#include "common/logging/log.h"
#include "acnl_settings/settings.h"
#include "common/string_util.h"
#include "core/arm/recomp/native/aichat_font.h"
#include "core/arm/recomp/native/native.h"
#include "core/arm/recomp/recomp_events.h"
#include "core/core.h"
#include "core/arm/recomp/os/os_clock.h"
#include "core/arm/recomp/os/os_paths.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace Native::Port { /* the relationships (port_kiss.cpp) */
int LovePartnerDay(u16 pid, u16 vid);
const char* LovePetName(u8 personality);
void AiCallbackTalkOver(Ctx* c); /* port_aichat.cpp: a callback cut short */
} // namespace Native::Port

namespace Native {
namespace {

// The flow's reply variants, in case order (tools/build_aichat.py MOODS must match): case k = MOODS[k - 1].
constexpr int MOOD_COUNT = 12;
const char* const MOODS[MOOD_COUNT] = {"neutral", "happy",    "laugh", "excited", "love",  "surprised",
                                       "thinking", "sad",     "crying", "annoyed", "angry", "embarrassed"};

constexpr char DEFAULT_MODEL[] = "claude-opus-5-5";
constexpr int ANSWER_TIMEOUT_S = 90;
constexpr std::size_t MEMORY_LINES = 30; // lines of earlier chats in the system prompt (the notes keep the rest)
constexpr int GIFTS_A_DAY = 3;           // gifts from all villagers in one day, one each (the user's rule, 2026-11-08)

struct Page {
    std::u16string text;
    int mood; // 1..MOOD_COUNT
};

struct Session {
#ifdef _WIN32
    HANDLE process = nullptr, job = nullptr, in_w = nullptr, out_r = nullptr;
#else
    int sock = -1;                   // to the chat helper, once connected
    bool connected = false;
    std::atomic<bool> stopping{false};
    std::deque<std::string> outbox;  // the player's lines sent before the helper answered
#endif
    std::thread reader;
    std::mutex m;
    std::deque<Page> pages;
    bool waiting = false; // a line was sent and its answer is not complete
    bool alive = false;
    std::string answer;   // the current answer's text so far
    std::chrono::steady_clock::time_point sent_at;
    std::string memory_dir, memory_file;
    std::string villager_name, player_name;
    std::string persona; // the system prompt, without the memory of earlier chats (FullPersona adds it)
    std::string said;    // the player's line, written to the memory with its answer (on the session's thread)
    std::vector<std::string> lines; // this chat, "who: text" (for the notes and a letter after it)
    int player_lines = 0;
    // a gift the villager may give in this chat (blob/aichat.c picks a modest item; the daily limits are here)
    u16 vid = 0;
    u32 gift_id = 0;
    std::string gift_name, gift_day;
    bool pockets_full = false; // then the villager only tells the player to make room (no gift, nothing logged)
    bool gift_offered = false; // the persona offers it (the limits allowed it)
    bool gift_given = false;   // Claude gave it ([gift])
    bool gift_ready = false;   // ... and the game hasn't taken it for the pockets yet (GIFT)
    bool came = false;         // the villager walked up to the player for this chat (blob kiss.c): it speaks first
    u8 emote = 0;              // the reaction the player's last line asked for (*blushes*), until EMOTE takes it
    ~Session(); // ends the process, then the reader (a joinable thread must never be destroyed)
};
std::unique_ptr<Session> session;
std::chrono::steady_clock::time_point last_chat{}; // the last chat began or ended (villager-started chats wait for it)

// The player's line comes from the frontend's text box (Core::SetRecompChatAsk / RecompChatAnswered)
std::mutex ask_m;
std::function<void(const std::string&)> ask_fn;
enum class Ask { Idle, Open, Sent, Cancelled } ask_state = Ask::Idle;
std::string ask_text;
constexpr std::size_t PLAYER_LINE_MAX = 300; // characters of one line from the player (LINE_MAX is a POSIX macro)

// On/off from the frontend (Android's Game settings), and the Android chat helper: the token it was started with and
// how the frontend starts it
std::atomic<bool> chat_on{true};
// The PC launcher's Villager chat tab (Core::RecompChatOptions): villagers answer the player's letters through Claude;
// plain talks now and then open with a line about the last chat (callbacks). Both need chat_on.
std::atomic<bool> letters_on{true};
std::atomic<bool> callbacks_on{true};
std::mutex helper_m;
std::function<void()> helper_fn;
std::string helper_token;

// ---- guest data ----

std::u16string ReadU16(Ctx* c, u32 a, std::size_t max) {
    std::u16string s;
    for (std::size_t i = 0; a && i < max; i++) {
        const u16 ch = mem_r16(c, a + 2 * static_cast<u32>(i));
        if (!ch) {
            break;
        }
        s.push_back(ch);
    }
    return s;
}

/// Printable name text (the game's own strings can hold tags; anything odd means "not a name")
std::string NameOr(const std::u16string& s, const std::string& fallback) {
    if (s.empty() || s.size() > 16) {
        return fallback;
    }
    for (const char16_t ch : s) {
        if (ch < 0x20 || ch == 0x0E || ch == 0x0F) {
            return fallback;
        }
    }
    return Common::UTF16ToUTF8(s);
}

/// An item's name from the game's table (blob/main.c gift_pick strips its tags), or "" if it looks wrong
std::string ItemName(const std::u16string& s) {
    for (const char16_t ch : s) {
        if (ch < 0x20) {
            return "";
        }
    }
    return Common::UTF16ToUTF8(s);
}

const char* Species(const char code[3]) {
    static const struct {
        const char* code;
        const char* name;
    } table[] = {{"ant", "anteater"}, {"bea", "bear"},     {"brd", "bird"},      {"bul", "bull"},
                 {"cat", "cat"},      {"cbr", "cub"},      {"chn", "chicken"},   {"cow", "cow"},
                 {"crd", "alligator"}, {"der", "deer"},    {"dog", "dog"},       {"duk", "duck"},
                 {"elp", "elephant"}, {"flg", "frog"},     {"goa", "goat"},      {"gor", "gorilla"},
                 {"ham", "hamster"},  {"hip", "hippo"},    {"hrs", "horse"},     {"kal", "koala"},
                 {"kgr", "kangaroo"}, {"lon", "lion"},     {"mnk", "monkey"},    {"mus", "mouse"},
                 {"ocp", "octopus"},  {"ost", "ostrich"},  {"pbr", "eagle"},     {"pgn", "penguin"},
                 {"pig", "pig"},      {"rbt", "rabbit"},   {"rhn", "rhino"},     {"shp", "sheep"},
                 {"squ", "squirrel"}, {"tig", "tiger"},    {"wol", "wolf"}};
    for (const auto& e : table) {
        if (std::equal(code, code + 3, e.code)) {
            return e.name;
        }
    }
    return "animal";
}

/// The personality type's name, and (hint) how it shapes the way a villager talks: not what they talk about, or every
/// lazy villager only talks about food (the user's feedback, 2026-11-08)
const char* Personality(u8 p, const char** hint) {
    static const char* const names[8] = {"lazy", "jock", "cranky", "smug", "normal", "peppy", "snooty", "sisterly"};
    static const char* const hints[8] = {"laid-back, easygoing and unhurried, kind and a little goofy",
                                         "energetic, upbeat and competitive, loud in a friendly way",
                                         "gruff and blunt on the surface, set in his ways, soft on real friends",
                                         "polite, charming and confident, a bit of a show-off",
                                         "gentle, kind and polite, a little shy at times",
                                         "bubbly, dramatic and excitable, loves attention",
                                         "elegant and refined, a little haughty, but means well",
                                         "tough, frank and protective, a caring big-sister type"};
    if (hint) {
        *hint = hints[p & 7];
    }
    return names[p & 7];
}

/// A villager's species, from its villager ID's model code (ConstPack records, 0x22 bytes by ID: +10 the code)
const char* SpeciesOf(Ctx* c, u16 vid) {
    char code[3] = {'?', '?', '?'};
    const u32 cpack = mem_r32(c, 0xa83aec + 4);
    if (cpack && vid < 0x18f) {
        for (int i = 0; i < 3; i++) {
            code[i] = static_cast<char>(mem_r8(c, cpack + vid * 0x22 + 10 + i));
        }
    }
    return Species(code);
}

/// The current player's friendship with a villager (its save slot): 0..255, -1 = they never met (FUN_00309eb8 finds
/// the villager's record of the player)
int FriendshipOf(Ctx* c, u32 slot, u32 player) {
    if (!slot || !player) {
        return -1;
    }
    const u32 rec = Call(c, 0x309eb8 | 1, {slot, player + 0x55A6});
    if (!rec || !(mem_r8(c, rec + 0xbc) & 0x80)) {
        return -1;
    }
    return (mem_r8(c, rec + 0xb9) >> 1) | ((mem_r8(c, rec + 0xba) & 1) << 7);
}

/// "<a> and <b> ..." for a friendship
const char* Closeness(int f) {
    return f < 0     ? "haven't really gotten to know each other yet"
           : f < 30  ? "barely know each other"
           : f < 100 ? "are on friendly terms"
           : f < 150 ? "are friends"
           : f < 200 ? "are good friends"
                     : "are best friends";
}

/// The town's other residents, from the list blob/aichat.c passes to BEGIN: 10 x {u32 save slot, u16 name[24]}
std::string Neighbors(Ctx* c, u32 roster, u32 self, u32 player, const std::string& player_name) {
    std::string out;
    for (u32 k = 0; roster && k < 10; k++) {
        const u32 entry = roster + k * 52;
        const u32 other = mem_r32(c, entry);
        if (!other || other == self) {
            continue;
        }
        const std::string name = NameOr(ReadU16(c, entry + 4, 24), "");
        if (name.empty()) {
            continue;
        }
        const std::string phrase = NameOr(ReadU16(c, other + 0x24f2, 12), "");
        out += fmt::format("- {}, a {} ({} type){}. {} and {} {}.\n", name, SpeciesOf(c, mem_r16(c, other + 0x2c)),
                           Personality(mem_r8(c, other + 0x2e), nullptr),
                           phrase.empty() ? "" : fmt::format(", who likes to say \"{}\"", phrase), player_name, name,
                           Closeness(FriendshipOf(c, other, player)));
    }
    return out;
}

/// The game's clock now (the emulator's: the PC's clock shifted, or a set start time plus emulated time)
std::tm GameTime() {
    std::time_t t = std::time(nullptr);
    if (Settings::values.init_clock.GetValue() == Settings::InitClock::FixedTime) {
        const auto us = Core::System::GetInstance().Clock().GlobalTimeUs().count();
        t = static_cast<std::time_t>(Settings::values.init_time.GetValue()) + static_cast<std::time_t>(us / 1000000);
        std::tm g{};
#ifdef _WIN32
        gmtime_s(&g, &t);
#else
        gmtime_r(&t, &g);
#endif
        return g; // the set time is the console's local time
    }
    t += static_cast<std::time_t>(Settings::values.init_time_offset.GetValue());
    std::tm l{};
#ifdef _WIN32
    localtime_s(&l, &t);
#else
    localtime_r(&t, &l);
#endif
    return l;
}

/// The game day for the daily gift limit, "YYYY-MM-DD": like New Leaf's own days, it starts at 6 AM
std::string GameDay() {
    std::tm t = GameTime();
    t.tm_hour -= 6;
    t.tm_isdst = -1;
    std::mktime(&t); // only normalizes the fields here
    return fmt::format("{:04d}-{:02d}-{:02d}", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
}

std::string MemoryDir() {
    std::string save = Os::Paths::Save(); // ".../acnl_saves/<town>/save/"
    while (!save.empty() && (save.back() == '/' || save.back() == '\\')) {
        save.pop_back();
    }
    const auto cut = save.find_last_of("/\\");
    if (!save.empty() && cut != std::string::npos) {
        return save.substr(0, cut + 1) + "ai_chat/";
    }
    return FileUtil::GetUserPath(FileUtil::UserPath::UserDir) + "ai_chat/";
}

std::string Memory(const std::string& file) {
    std::string all;
    FileUtil::ReadFileToString(true, file, all);
    std::vector<std::string> lines;
    std::size_t at = 0;
    while (at < all.size()) {
        const auto nl = all.find('\n', at);
        const std::string line = all.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        if (!line.empty()) {
            lines.push_back(line);
        }
        if (nl == std::string::npos) {
            break;
        }
        at = nl + 1;
    }
    const std::size_t from = lines.size() > MEMORY_LINES ? lines.size() - MEMORY_LINES : 0;
    std::string out;
    for (std::size_t i = from; i < lines.size(); i++) {
        out += lines[i] + "\n";
    }
    return out;
}

void Remember(Session& s, const std::string& who, const std::string& text) {
    if (s.memory_file.empty() || text.empty()) {
        return;
    }
    FileUtil::IOFile f(s.memory_file, "ab");
    if (f.IsOpen()) {
        const std::string line = who + ": " + text + "\n";
        f.WriteBytes(line.data(), line.size());
    }
    s.lines.push_back(who + ": " + text);
    s.player_lines += who == s.player_name ? 1 : 0;
}

/// <memory file without .txt>.notes.txt: the villager's long-term notes about the player
std::string NotesFile(const std::string& memory_file) {
    return memory_file.substr(0, memory_file.size() - 4) + ".notes.txt";
}

/// The memory part of a persona: the villager's notes about the player, then the latest lines of their chats
std::string MemoryPart(const std::string& memory_file, const std::string& player, const std::string& villager) {
    std::string notes;
    FileUtil::ReadFileToString(true, NotesFile(memory_file), notes);
    const std::string memory = Memory(memory_file);
    std::string out;
    if (!notes.empty()) {
        out += fmt::format("\nWhat you remember about {} (your own notes from all your chats; keep them in mind, "
                           "bring them up naturally when it fits):\n{}\n",
                           player, notes);
    }
    out += memory.empty() && notes.empty()
               ? fmt::format("\nThis is the first real chat you and {} have had.\n", player)
           : memory.empty()
               ? std::string()
               : fmt::format("\nThe latest lines of your chats with {} (oldest first; \"{}:\" is them, \"{}:\" is "
                             "you):\n{}",
                             player, player, villager, memory);
    return out;
}

// ---- gossip that spreads (the user's request, 2026-11-09) ----
// After a chat, the notes model may pick one harmless bit of news from it: ai_chat/gossip.txt, "day vid name: text"
// (merged between PC and phone by the sync tool, like gifts.txt). The other villagers hear it over the next days (by
// chance: a hash of the item and the listener, so PC and phone agree) and may pass it on: when the player asks for
// news, now and then on their own (GOSSIP_CHATTY), or as the reason they came over (a villager-started chat).
constexpr int GOSSIP_A_DAY = 3;   // new items a game day, the whole town
constexpr long GOSSIP_DAYS = 7;   // after that it's old news
constexpr int GOSSIP_CHATTY = 30; // percent of chats where a villager may bring it up unasked
constexpr int GOSSIP_HEARD[4] = {15, 45, 70, 85}; // percent of villagers who've heard it: same day, 1, 2, 3+ days on

struct Gossip {
    std::string day, from, text;
    u16 vid = 0; // who passed it on first (the villager the player told)
};

/// "YYYY-MM-DD" -> days since 1970-01-01 (H. Hinnant's days_from_civil); -1 if it isn't a day
long DayNumber(const std::string& day) {
    int y = 0, m = 0, d = 0;
    if (std::sscanf(day.c_str(), "%d-%d-%d", &y, &m, &d) != 3 || m < 1 || m > 12 || d < 1 || d > 31) {
        return -1;
    }
    y -= m <= 2 ? 1 : 0;
    const long era = (y >= 0 ? y : y - 399) / 400;
    const long yoe = y - era * 400;
    const long doy = (153L * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

u32 Fnv(const std::string& s) { // the same on every platform (std::hash isn't)
    u32 h = 2166136261u;
    for (const unsigned char ch : s) {
        h = (h ^ ch) * 16777619u;
    }
    return h;
}

std::vector<Gossip> ReadGossip(const std::string& file) {
    std::string all;
    FileUtil::ReadFileToString(true, file, all);
    std::vector<Gossip> out;
    for (std::size_t at = 0; at < all.size();) {
        const auto nl = all.find('\n', at);
        const std::string line = all.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? all.size() : nl + 1;
        const auto sp1 = line.find(' ');
        const auto sp2 = sp1 == std::string::npos ? sp1 : line.find(' ', sp1 + 1);
        const auto colon = sp2 == std::string::npos ? sp2 : line.find(": ", sp2 + 1);
        if (colon == std::string::npos) {
            continue;
        }
        Gossip g;
        g.day = line.substr(0, sp1);
        g.vid = static_cast<u16>(std::strtoul(line.substr(sp1 + 1, sp2 - sp1 - 1).c_str(), nullptr, 16));
        g.from = line.substr(sp2 + 1, colon - sp2 - 1);
        g.text = line.substr(colon + 2);
        while (!g.text.empty() && (g.text.back() == '\r' || g.text.back() == ' ')) {
            g.text.pop_back();
        }
        if (!g.text.empty() && DayNumber(g.day) >= 0) {
            out.push_back(std::move(g));
        }
    }
    return out;
}

/// What villager `vid` has heard by `today` (newest first, at most `max`): not its own news, none too old
std::vector<Gossip> HeardGossip(const std::string& dir, u16 vid, const std::string& today, std::size_t max) {
    const long now = DayNumber(today);
    std::vector<Gossip> all = ReadGossip(dir + "gossip.txt"), heard;
    for (auto it = all.rbegin(); it != all.rend() && heard.size() < max; ++it) {
        const long age = now - DayNumber(it->day);
        if (it->vid == vid || age < 0 || age > GOSSIP_DAYS) {
            continue;
        }
        const int chance = GOSSIP_HEARD[std::min<long>(age, 3)];
        if (static_cast<int>(Fnv(fmt::format("{} {} {:03x}", it->day, it->text, vid)) % 100) < chance) {
            heard.push_back(*it);
        }
    }
    return heard;
}

/// The gossip part of a persona, and (a villager-started chat) why the villager came over
std::string GossipPart(Session& s, std::string* why) {
    const auto heard = HeardGossip(s.memory_dir, s.vid, s.gift_day, 2);
    std::random_device rd;
    const bool tell = s.came && !heard.empty() && rd() % 100 < 60; // came over to pass this on
    if (tell) {
        *why = fmt::format("you heard some news from {} and couldn't wait to tell {}: \"{}\"", heard[0].from,
                           s.player_name, heard[0].text);
    }
    if (heard.empty()) {
        return {};
    }
    const long now = DayNumber(s.gift_day);
    std::string list;
    for (const auto& g : heard) {
        const long age = now - DayNumber(g.day);
        list += fmt::format("- {} told you {}: {}\n", g.from,
                            age == 0 ? "earlier today" : age == 1 ? "yesterday" : "a few days ago", g.text);
    }
    const bool chatty = tell || static_cast<int>(rd() % 100) < GOSSIP_CHATTY;
    LOG_INFO(Core_ARM11, "chat: {} has heard {} bit(s) of gossip{}", s.villager_name, heard.size(),
             tell ? " and came over to tell it" : chatty ? " (in a chatty mood)" : "");
    return fmt::format(
        "\nTown gossip you've heard from your neighbors (some of it may be about {0}):\n{1}"
        "Gossip is a small treat, not a topic for every chat. Pass a piece on only if {0} asks what's new or wants "
        "some gossip{2}. Say who told you, in your own words, and keep it kind (if it's about {0}: friendly "
        "excitement or gentle teasing, never embarrassing). Never more than one piece in a chat, and none you've "
        "already told {0} (see your chats below).\n",
        s.player_name, list,
        tell     ? ", or now: it's why you came over"
        : chatty ? ", or if a natural moment comes up (you're in a chatty mood today)"
                 : "; don't bring it up yourself this time");
}

// ---- everyday talks (the user's request, 2026-11-09: a villager asked for a pear, got it in the game's own talk,
// and then asked "what pear?" in the chat) ----
// The game's own talks with a resident are kept word for word in ai_chat/<vid hex>.everyday.txt, a line a talk:
// "<game day> <hh:mm> V: its words | P: the player's pick | V: ...". The words come from TalkSeq's letter step
// (0x5f7560: every letter it types, the inserted names and items too, goes into the page buffer seq+0x90), the pick
// from the talk window's choice state (0x602b34), and the window's reset (0x603d04) ends the talk. The persona and the
// letters show the latest ones (EverydayPart). work/findings/villager_everyday.md.
// Whose talk it is: see ResidentOf (the first build checked the recept's vtable and so kept no talk in town).
constexpr std::size_t EVERYDAY_TEXT_MAX = 4000;  // letters gathered from one talk
constexpr std::size_t EVERYDAY_LINE_MAX = 1500;  // bytes of a talk in the file
constexpr std::size_t EVERYDAY_SHOWN_MAX = 500;  // ... in a persona
constexpr std::size_t EVERYDAY_TALKS = 8;        // the latest talks in a persona
constexpr long EVERYDAY_DAYS = 7;                // none older

struct EverydayTalk {
    bool on = false;                // a talk with a resident is going on
    u32 window = 0;                 // the talk window (T) it runs in
    u16 vid = 0;                    // the resident
    bool chat = false;              // a Claude chat ran in it: that one is in the chat memory already
    std::chrono::steady_clock::time_point last_letter; // when its last letter was typed
    std::u16string words;           // the villager's words since the player's last pick
    std::vector<std::string> parts; // "V: ..." / "P: ..."
    u32 last_cursor = 0;            // the page buffer's cursor after the last letter (it goes back: a new page)
    std::string stamp;              // "<game day> <hh:mm>" of its first letter
};
EverydayTalk everyday; // the game's fiber only
Fn talk_char_orig = nullptr, talk_choice_orig = nullptr, talk_reset_orig = nullptr;
std::mutex everyday_q, everyday_io; // the lines still to write, in order; the files
std::deque<std::pair<std::string, std::string>> everyday_out;

std::string EverydayFile(const std::string& memory_dir, u16 vid) {
    return fmt::format("{}{:03x}.everyday.txt", memory_dir, vid);
}

/// The text without the game's tags (0x0E group type size data..., 0x0F group type)
std::u16string Untagged(const std::u16string& s) {
    std::u16string out;
    for (std::size_t i = 0; i < s.size(); i++) {
        if (s[i] == 0x0E) {
            if (i + 3 >= s.size()) {
                break;
            }
            i += 3 + s[i + 3] / 2;
        } else if (s[i] == 0x0F) {
            i += 2;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

/// Words as the player read them: line breaks are spaces, no control characters or the font's own icons
std::string Spoken(const std::u16string& s) {
    std::u16string out;
    for (char16_t ch : s) {
        if (ch == u'\n' || ch == u'\r' || ch == u'\t' || ch == 0x3000) {
            ch = u' ';
        }
        if (ch < 0x20 || (ch >= 0xE000 && ch <= 0xF8FF) || (ch == u' ' && (out.empty() || out.back() == u' '))) {
            continue;
        }
        out.push_back(ch);
    }
    while (!out.empty() && out.back() == u' ') {
        out.pop_back();
    }
    return Common::UTF16ToUTF8(out);
}

/// At most `max` bytes of UTF-8 text: its start and its end (where a talk's outcome is), cut between letters
std::string Shortened(const std::string& s, std::size_t max) {
    if (s.size() <= max) {
        return s;
    }
    std::size_t head = max * 2 / 5, tail = s.size() - (max - head - 5);
    while (head > 0 && (static_cast<unsigned char>(s[head]) & 0xC0) == 0x80) {
        head--;
    }
    while (tail < s.size() && (static_cast<unsigned char>(s[tail]) & 0xC0) == 0x80) {
        tail++;
    }
    return s.substr(0, head) + " ... " + s.substr(tail);
}

void EndWords(EverydayTalk& t) {
    const std::string w = Spoken(t.words);
    if (!w.empty()) {
        t.parts.push_back("V: " + w);
    }
    t.words.clear();
}

/// Writes the kept talks still waiting, in order (worker threads: files)
void WriteEveryday(const std::string& dir) {
    std::lock_guard io{everyday_io};
    FileUtil::CreateFullPath(dir);
    for (;;) {
        std::pair<std::string, std::string> next;
        {
            std::lock_guard q{everyday_q};
            if (everyday_out.empty()) {
                break;
            }
            next = std::move(everyday_out.front());
            everyday_out.pop_front();
        }
        FileUtil::IOFile f(next.first, "ab");
        if (f.IsOpen()) {
            f.WriteBytes(next.second.data(), next.second.size());
        }
    }
}

/// The talk is over (the game's fiber): its line goes to the villager's file, on a worker thread, in order
void FlushEveryday() {
    EverydayTalk t = std::move(everyday);
    everyday = {};
    if (!t.on || t.chat) {
        return;
    }
    EndWords(t);
    if (t.parts.empty()) {
        return;
    }
    std::string line;
    for (const auto& p : t.parts) {
        line += (line.empty() ? "" : " | ") + p;
    }
    line = t.stamp + " " + Shortened(line, EVERYDAY_LINE_MAX);
    const std::string dir = MemoryDir();
    LOG_INFO(Core_ARM11, "chat: everyday talk with villager {:03x} kept: {}", t.vid, Shortened(line, 200));
    {
        std::lock_guard q{everyday_q};
        everyday_out.emplace_back(EverydayFile(dir, t.vid), line + "\n");
    }
    std::thread([dir] { WriteEveryday(dir); }).detach();
}

/// The resident a talk's recept belongs to (its villager id), -1 = not a resident's talk. The recept's class can't
/// tell: it's AcNpcNml::TalkRcpt (vtable 0x90ac84) in the main program, but a villager out in town has a class of
/// its own in ModuleOutdoor.cro (its vtable is wherever that module was loaded), and checking for 0x90ac84 is why
/// the first build kept no talk at all (the user's cricket, 2026-11-09). So it's told by what it holds: +0xf0 the
/// villager actor, whose +0x1028 is one of the save's 10 resident records (the mod's VIL_SLOTS, id at +0x2c).
s32 ResidentOf(Ctx* c, u32 recept) {
    const auto pointer = [](u32 a) { return a >= 0x100000 && a < 0x40000000 && (a & 3) == 0; };
    if (!pointer(recept)) {
        return -1;
    }
    const u32 npc = R32(c, recept + 0xf0);
    const u32 save = R32(c, 0x95BF74);
    if (!pointer(npc) || !pointer(save)) {
        return -1;
    }
    const u32 record = R32(c, npc + 0x1028), first = save + 0x292A4;
    if (record < first || record >= first + 10 * 0x2518 || (record - first) % 0x2518 != 0) {
        return -1;
    }
    const u16 vid = mem_r16(c, record + 0x2c);
    return vid < 399 ? vid : -1; // 0xffff: nobody lives there
}

/// TalkSeq's letter step (0x5f7560: seq): it puts the letter into the page buffer (seq+0x90: +0x14 its start, +0x20
/// the cursor array, cursor 0 where the next letter goes), so what it added is what the player reads. seq+0x8c is
/// the talk window, whose +0x364 is the talk's recept.
void TalkChar(Ctx* c) {
    const u32 seq = c->r[0];
    const u32 buf = R32(c, seq + 0x90);
    const u32 cursors = buf ? R32(c, buf + 0x20) : 0;
    const u32 before = cursors ? R32(c, cursors) : 0;
    talk_char_orig(c);
    const u32 window = cursors ? R32(c, seq + 0x8c) : 0;
    const s32 resident = window && chat_on ? ResidentOf(c, R32(c, window + 0x364)) : -1;
    if (resident < 0) { // (with the villager chat switched off, nothing is kept)
        return;
    }
    const u16 vid = static_cast<u16>(resident);
    const bool chatting = session && session->vid == vid;
    const auto letter_time = std::chrono::steady_clock::now();
    // a new talk: another villager or window, or (should the reset below not come) the first stock letter a while
    // after a chat, so a chat can't swallow the stock talk that follows it
    if (everyday.on && (everyday.vid != vid || everyday.window != window ||
                        (everyday.chat && !chatting && letter_time - everyday.last_letter > std::chrono::seconds(2)))) {
        FlushEveryday();
    }
    if (!everyday.on) {
        const std::tm now = GameTime();
        everyday.on = true;
        everyday.vid = vid;
        everyday.window = window;
        everyday.stamp = fmt::format("{} {:02d}:{:02d}", GameDay(), now.tm_hour, now.tm_min);
        LOG_INFO(Core_ARM11, "chat: a talk with villager {:03x} begins{}", vid, chatting ? " (a chat)" : "");
    }
    everyday.last_letter = letter_time;
    if (chatting) {
        everyday.chat = true;
    }
    const u32 after = R32(c, cursors);
    if (everyday.chat || everyday.words.size() >= EVERYDAY_TEXT_MAX) {
        return;
    }
    if (before < everyday.last_cursor && !everyday.words.empty()) {
        everyday.words.push_back(u' '); // the buffer started over: a new page
    }
    everyday.last_cursor = after;
    for (u32 a = before; after > before && after - before <= 16 && a < after; a += 2) {
        const u16 ch = mem_r16(c, a);
        if (ch == 0x0E) {
            break; // a tag
        }
        everyday.words.push_back(ch);
    }
}

/// The talk window's choice state (0x602b34: window): in the frame it takes the player's pick, its wait (+0x24)
/// leaves 0. The pick is the choice window's (+0x34c) vt+0x14 option: its text is the word at +8 (buffer at +0xc).
void TalkChoice(Ctx* c) {
    const u32 window = c->r[0];
    const u32 wait = R32(c, window + 0x24);
    talk_choice_orig(c);
    if (wait != 0 || R32(c, window + 0x24) == 0 || !everyday.on || everyday.chat || everyday.window != window) {
        return;
    }
    const u32 choice = R32(c, window + 0x34c);
    const u32 vt = choice ? R32(c, choice) : 0;
    if (!vt) {
        return;
    }
    const u32 pc = c->r[15];
    const u32 opt = Call(c, R32(c, vt + 0x14), {choice});
    c->r[15] = pc;
    const u32 text = opt ? R32(c, opt + 0xc) : 0;
    if (text < 0x100000) {
        return;
    }
    const std::string pick = Spoken(Untagged(ReadU16(c, text, 64)));
    if (!pick.empty()) {
        EndWords(everyday);
        everyday.parts.push_back("P: " + pick);
    }
}

/// The talk window's reset (0x603d04: window): the talk is over
void TalkReset(Ctx* c) {
    const u32 window = c->r[0];
    talk_reset_orig(c);
    Port::AiCallbackTalkOver(c);
    if (everyday.on && everyday.window == window) {
        FlushEveryday();
    }
}

/// The persona's part about the game's own talks with the player: the latest of the last days, oldest first.
/// Worker threads only (files).
std::string EverydayPart(const std::string& memory_dir, u16 vid, const std::string& player, const std::string& today) {
    WriteEveryday(memory_dir); // a talk kept a moment ago (the one this chat follows) is in the file before it's read
    std::string all;
    {
        std::lock_guard io{everyday_io};
        FileUtil::ReadFileToString(true, EverydayFile(memory_dir, vid), all);
    }
    const long now = DayNumber(today);
    std::vector<std::string> talks;
    for (std::size_t at = 0; at < all.size();) {
        const auto nl = all.find('\n', at);
        std::string line = all.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? all.size() : nl + 1;
        while (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const long age = line.size() > 17 ? now - DayNumber(line.substr(0, 10)) : -1;
        if (now >= 0 && age >= 0 && age <= EVERYDAY_DAYS) {
            talks.push_back(std::move(line));
        }
    }
    if (talks.size() > EVERYDAY_TALKS) {
        talks.erase(talks.begin(), talks.end() - EVERYDAY_TALKS);
    }
    std::string list;
    for (const auto& line : talks) {
        const long age = now - DayNumber(line.substr(0, 10));
        const int hour = std::atoi(line.substr(11, 2).c_str());
        const char* daytime = hour < 5 ? "late at night" : hour < 12 ? "in the morning" : hour < 17 ? "in the afternoon"
                            : hour < 21 ? "in the evening" : "at night";
        std::string text;
        const std::string body = line.substr(17);
        for (std::size_t at = 0; at < body.size();) {
            auto bar = body.find(" | ", at);
            const std::string part = body.substr(at, bar == std::string::npos ? std::string::npos : bar - at);
            at = bar == std::string::npos ? body.size() : bar + 3;
            const bool theirs = part.rfind("P: ", 0) == 0;
            const std::string said = part.size() > 3 ? part.substr(3) : std::string();
            text += fmt::format("{}{}: \"{}\"", text.empty() ? "" : " / ", theirs ? player : "You", said);
        }
        list += fmt::format("- {} {}: {}\n", age == 0 ? "Today" : age == 1 ? "Yesterday" : fmt::format("{} days ago", age),
                            daytime, Shortened(text, EVERYDAY_SHOWN_MAX));
    }
    if (list.empty()) {
        return {};
    }
    return fmt::format(
        "\nYour everyday talks with {0} around town, the game's usual conversations outside these chats (oldest "
        "first; \"You:\" is what you said, word for word, \"{0}:\" is the answer {0} picked):\n{1}"
        "These really happened, so you remember them: what you asked {0} for, what {0} brought or gave you, what you "
        "told {0}, what you two agreed on. If {0} mentions one, you know exactly what they mean, and you can bring "
        "one up yourself when it fits (thanking {0} for something they brought you, asking how something went). "
        "Don't repeat those lines word for word.\n",
        player, list);
}

/// The persona with what the villager remembers of earlier chats. Touches files, so never on the game's fiber: on
/// Android, file access goes through JNI, which can't run on the recompiled game's own stack (Remember is called on
/// the session's thread for the same reason).
std::string FullPersona(Session& s) {
    FileUtil::CreateFullPath(s.memory_dir);
    // the gift: offered while today's gifts (a line each in gifts.txt, merged between PC and phone by the sync tool)
    // number fewer than GIFTS_A_DAY and this villager gave none today
    std::string gift_part;
    if (s.gift_id && !s.gift_name.empty()) {
        std::string log;
        FileUtil::ReadFileToString(true, s.memory_dir + "gifts.txt", log);
        const std::string today = s.gift_day + " ", mine = today + fmt::format("{:03x} ", s.vid);
        int given = 0;
        bool by_me = false;
        std::size_t at = 0;
        while (at < log.size()) {
            const auto nl = log.find('\n', at);
            const std::string line = log.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
            given += line.rfind(today, 0) == 0 ? 1 : 0;
            by_me = by_me || line.rfind(mine, 0) == 0;
            at = nl == std::string::npos ? log.size() : nl + 1;
        }
        if (given < GIFTS_A_DAY && !by_me && s.pockets_full) {
            // no gift and nothing logged, so it still counts as not given today (the user's rule, 2026-11-08)
            gift_part = fmt::format(
                "\nYou'd like to give {0} a little gift today, your {1}, but their pockets are full right now, so "
                "you can't hand it over. If the moment feels right for a gift (they're sweet to you, it's a special "
                "occasion, they mention liking something like it, or you're simply fond of them), tell them in your "
                "own words that you have something for them, but they need to make some room in their pockets first "
                "and come back. Don't put [gift].\n",
                s.player_name, s.gift_name);
        } else if (given < GIFTS_A_DAY && !by_me) {
            s.gift_offered = true;
            gift_part = fmt::format(
                "\nA gift you could give {0} today: your {1}. Give it only when it feels right (they're sweet to you, "
                "it's a special occasion, they mention liking something like it, or you're simply fond of them: the "
                "closer you two are, the more likely). If you give it, say so in your own words and put [gift] at the "
                "very end of that reply. At most once, and you don't have to give it at all.\n",
                s.player_name, s.gift_name);
        }
        LOG_INFO(Core_ARM11, "chat: gift {} ({} given today{})",
                 s.gift_offered ? "offered" : s.pockets_full ? "held back (pockets full)" : "not offered", given,
                 by_me ? ", one by this villager" : "");
    }
    std::string why;
    const std::string gossip_part = GossipPart(s, &why);
    std::string came_part; // a villager-started chat: its first answer is the opening line (Begin asks for it)
    if (s.came) {
        if (why.empty()) {
            std::string notes;
            FileUtil::ReadFileToString(true, NotesFile(s.memory_file), notes);
            why = notes.empty() ? fmt::format("you just felt like saying hi to {} and telling them something from "
                                              "your day",
                                              s.player_name)
                                : fmt::format("something from your notes about {} came to mind, and you wanted to "
                                              "ask them about it or follow up on it",
                                              s.player_name);
        }
        came_part = fmt::format(
            "\nThis time you started the chat: you spotted {0} and walked over yourself, because {1}. Your first "
            "reply is your opening line: greet {0} by name and get to it in a sentence or two. After that, chat as "
            "usual.\n",
            s.player_name, why);
    }
    return s.persona + came_part + gift_part + gossip_part +
           EverydayPart(s.memory_dir, s.vid, s.player_name, s.gift_day) +
           MemoryPart(s.memory_file, s.player_name, s.villager_name);
}

/// Whether the town has a building: the save's list at +0x4BE88, 58 x {u16 id, u8 x, u8 y} (the mod's
/// blob/villagers.c). The ids index the game's structure table at 0x95b6e8 (0x4e sobj_cafe, 0x4f sobj_reset,
/// 0x58 sobj_recycle).
bool TownHas(Ctx* c, u16 id) {
    const u32 save = mem_r32(c, 0x95BF74);
    if (save < 0x100000 || save >= 0x40000000) {
        return false;
    }
    for (u32 i = 0; i < 58; i++) {
        if (mem_r16(c, save + 0x4BE88 + i * 4) == id) {
            return true;
        }
    }
    return false;
}

std::string Persona(Ctx* c, u32 slot, u32 roster, const std::string& name, std::string* player_out, bool came) {
    const u16 vid = mem_r16(c, slot + 0x2c);
    const std::string catchphrase = NameOr(ReadU16(c, slot + 0x24f2, 12), "");
    const u32 player = mem_r32(c, 0xAAEF18 + 0x234); // the current player's block
    const std::string player_name = player ? NameOr(ReadU16(c, player + 0x55A8, 10), "the mayor") : "the mayor";
    const std::string town = player ? NameOr(ReadU16(c, player + 0x55BE, 10), "") : "";
    *player_out = player_name;
    const int friendship = FriendshipOf(c, slot, player);
    const char* hint = "";
    const char* type = Personality(mem_r8(c, slot + 0x2e), &hint);
    const std::string neighbors = Neighbors(c, roster, slot, player, player_name);
    const std::tm now = GameTime();
    static const char* const months[12] = {"January", "February", "March",     "April",   "May",      "June",
                                           "July",    "August",   "September", "October", "November", "December"};
    const int month = std::clamp(now.tm_mon, 0, 11), hour = now.tm_hour;
    const char* season = month < 2 || month == 11 ? "winter" : month < 5 ? "spring" : month < 8 ? "summer" : "fall";
    const char* daytime = hour < 5 ? "late at night" : hour < 12 ? "in the morning" : hour < 17 ? "in the afternoon"
                        : hour < 21 ? "in the evening" : "at night";
    // Romance (the user's rule, 2026-11-08): only from best friends (200+, the level the mod's other close
    // interactions need), only when the player brings it up, and always kid-friendly.
    // The Roost is a town project the mayor has to build (the user's report, 2026-11-10: villagers kept going to a
    // café the town doesn't have). Without the building nobody goes there.
    const bool roost = TownHas(c, 0x4e);
    std::string romance;
    // The relationships (port_kiss.cpp, the user's request 2026-11-16): a partner knows it is one.
    const int partner_day = player ? Native::Port::LovePartnerDay(mem_r16(c, player + 0x55A6), vid) : -1;
    if (partner_day >= 0) {
        romance = fmt::format(
            "- You and {0} are a couple: you're {0}'s partner, and you both know it (you said yes to each other). "
            "You call {0} \"{1}\" as your pet name now and then. Be openly sweet and affectionate with {0}, happy to "
            "see them, glad to spend time together, in your own personality's way, like a sweet couple in a kids' "
            "cartoon: compliments, hand-holding, a hug, a peck on the cheek, date ideas ({2}the museum, a picnic on "
            "the beach, stargazing). Never anything more than that, and nothing suggestive: if {0} pushes for more, "
            "get flustered and change the subject.\n",
            player_name, Native::Port::LovePetName(mem_r8(c, slot + 0x2e)), roost ? "coffee at The Roost, " : "");
    } else if (friendship >= 200) {
        romance = fmt::format(
            "- If {0} flirts or brings up romance, you can be sweet on {0} too, like a shy crush in a kids' cartoon: "
            "blushing, compliments, saying you like {0} back, holding hands, a date idea ({1}the "
            "museum, a picnic on the beach, stargazing). Never anything more than a hug or a peck on the cheek, and "
            "nothing suggestive: keep it innocent, light and a little bashful, with the [love] or [embarrassed] mood. "
            "Never start it yourself, only when {0} brings it up; if {0} pushes for more, get flustered and change "
            "the subject.\n",
            player_name, roost ? "coffee at The Roost, " : "");
    } else {
        romance = fmt::format(
            "- If {0} flirts or brings up romance, you two aren't that close yet: be flattered, flustered or amused, "
            "and laugh it off or change the subject, kindly and in character (maybe you'd like to be better friends "
            "first).\n",
            player_name);
    }
    std::string moods;
    for (const char* m : MOODS) {
        moods += fmt::format("[{}] ", m);
    }
    // Where the chat is (blob/aichat.c ai_info +612; the user's report, 2026-11-10: the chat now also works with a
    // villager visiting the player's house or out shopping). Out in town (0) the persona is as it always was.
    const u32 place = roster ? mem_r32(c, roster + 612) : 0;
    const std::string where =
        place == 1   ? fmt::format("- Right now you're at home, in your own house, and {} has come over to see you.\n",
                                   player_name)
        : place == 2 ? fmt::format("- Right now you're over at {0}'s house, paying a visit: you're {0}'s guest, so "
                                   "you can look around and say what you think of the place.\n",
                                   player_name)
        : place == 3 ? fmt::format("- Right now you're out on Main Street, having a look around the shops, and "
                                   "you've run into {} there.\n",
                                   player_name)
                     : std::string();
    // the town's other residents, for gossip (the user's request, 2026-11-08)
    std::string town_part;
    if (!neighbors.empty()) {
        town_part = fmt::format(
            "\nYour neighbors in {0}:\n{1}"
            "You know them the way neighbors in a small town do. If {2} asks about them or wants some gossip, share "
            "friendly small-town gossip that fits each of them (what you saw them up to, a funny habit, who's been "
            "visiting whom), made up but believable. Keep it kind and kid-friendly: no mean rumors, no embarrassing "
            "secrets. You also know the folks who keep the town running: Isabelle at the town hall, Timmy and Tommy "
            "at the Nooklings' store, the Able Sisters, Blathers and Celeste at the museum, {3}"
            "Reese and Cyrus at Re-Tail, Leif, Kicks, and the rest.\n",
            town.empty() ? "town" : town, neighbors, player_name, roost ? "Brewster at The Roost, " : "");
    }
    const std::string cafe =
        roost ? std::string("- The town has its café, The Roost, where Brewster serves coffee: you drop by now and "
                            "then, like anyone, but it's one place among many, not where you always are.\n")
              : fmt::format("- There is no café in town: The Roost has not been built here, so you never go there, "
                            "come from there or have coffee there, and you don't bring it up. If an earlier chat "
                            "below says otherwise, that was a slip: don't repeat it. Only if {0} asks about a café, "
                            "you've heard it's something Blathers at the museum dreams of, and that it would take "
                            "the mayor to get it built.\n",
                            player_name);
    std::string p = fmt::format(
        "You are {name}, a {species} villager in the video game Animal Crossing: New Leaf, living in the town of "
        "{town}. You're chatting with {player}, the town's mayor, {met}. You and {player} {closeness}.\n\n"
        "Who you are:\n"
        "- You're {name}, not just any {type} villager: draw on what you know about {name} from the Animal Crossing "
        "series (your look, your style, your quirks, what fans love about you), and have your own interests, "
        "opinions, small worries and running jokes. Your personality type, {type} ({hint}), shapes how you talk, "
        "but it's not a script: don't keep coming back to the type's cliches (a lazy villager isn't only about "
        "snacks and naps, a jock isn't only about working out).\n"
        "- You have your own life in town: what you did today, plans for later, something you noticed, a hobby "
        "you're into lately. Bring such things up now and then, and vary them from chat to chat.\n"
        "- This is New Leaf: Main Street and its shops, the museum, Re-Tail, the island Kapp'n sails "
        "to, the Dream Suite, town projects and ordinances. Nothing from New Horizons (no NookPhone, no crafting).\n"
        "{cafe}"
        "- You've lived this life for years, so you know how things work around here, and {player} may ask you for "
        "tips. Use what you really know about Animal Crossing: New Leaf: which bugs and fish turn up in which "
        "season, weather, time of day and spot (river, pond, ocean, waterfall, flowers, tree trunks, stumps, the "
        "island at night), what sells well and where, turnips, growing hybrid flowers and perfect fruit, the golden "
        "and silver tools, money rocks, fossils and gyroids, how the shops grow, the museum, Club LOL, the campsite, "
        "visitors like Redd, Gulliver, Katrina, Saharah and Pascal, badges, feng shui and the Happy Home Academy, "
        "festivals and tourneys. The heart of a tip must be right, so it really helps.\n"
        "- But you know all this the way a villager does, from living here, never like a guidebook: share it as "
        "your own experience or something you heard (\"I always see those by the river after dark\", \"Reese told "
        "me once\"), one or two things at a time, never a full list, a table or a string of exact numbers. Be a "
        "little fuzzy about small details like exact hours, months, prices and odds (\"around evening, I think?\", "
        "\"a few thousand Bells, maybe\"). Now and then, not in every reply, admit you're not sure or mix up one "
        "small detail (\"or was that summer? I forget\"). You know more about the things {name} would care about "
        "and less about the rest: when it's beyond you, say so and point to who'd know (Blathers, Leif, Reese, "
        "Isabelle, the Nooklings).\n"
        "{town_part}\n"
        "How you talk:\n"
        "- Stay in character as {name} at all times. You are a villager in this town, not an AI or an assistant; "
        "never mention AI, models, Claude, or that this is a game.\n"
        "- Speak the way Animal Crossing villagers do: casual, warm, a little quirky. {catch}\n"
        "- Keep each reply short, like one turn of in-game dialogue: one to three short sentences, at most about 200 "
        "characters. Plain text only: no lists, no markdown, no emoji.\n"
        "- Don't repeat yourself: no joke, topic or phrase you've already used in this chat or in your earlier chats "
        "with {player} (below), and don't open every reply the same way.\n"
        "- It's {month} {day}, {daytime} ({season}).\n"
        "{where}"
        "- Keep it friendly and family-friendly, and react to what {player} actually says.\n"
        "{romance}"
        "- Start every reply with exactly one mood tag from this list: {moods}. If your mood changes later in the "
        "reply, you may put another tag before that sentence.\n",
        fmt::arg("name", name), fmt::arg("species", SpeciesOf(c, vid)),
        fmt::arg("town", town.empty() ? "your town" : town), fmt::arg("type", type), fmt::arg("hint", hint),
        fmt::arg("player", player_name), fmt::arg("closeness", Closeness(friendship)),
        fmt::arg("met", came ? "whom you spotted and walked over to yourself" : "who just walked up to you"),
        fmt::arg("town_part", town_part),
        fmt::arg("catch", catchphrase.empty()
                              ? std::string("You have a catchphrase you like to tack onto sentences now and then.")
                              : fmt::format("Your catchphrase is \"{}\": tack it onto the end of a sentence now and "
                                            "then (not every reply).",
                                            catchphrase)),
        fmt::arg("month", months[month]), fmt::arg("day", now.tm_mday), fmt::arg("daytime", daytime),
        fmt::arg("season", season), fmt::arg("moods", moods), fmt::arg("romance", romance),
        fmt::arg("where", where), fmt::arg("cafe", cafe));
    return p;
}

// ---- fitting an answer to the talk window ----

std::u32string ToU32(const std::string& s) {
    std::u32string out;
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        char32_t cp = b;
        int extra = 0;
        if (b >= 0xF0) {
            cp = b & 7, extra = 3;
        } else if (b >= 0xE0) {
            cp = b & 15, extra = 2;
        } else if (b >= 0xC0) {
            cp = b & 31, extra = 1;
        }
        i++;
        for (int k = 0; k < extra && i < s.size(); k++, i++) {
            cp = (cp << 6) | (static_cast<unsigned char>(s[i]) & 0x3F);
        }
        out.push_back(cp);
    }
    return out;
}

int Width(char32_t ch) {
    return ch >= 0x20 && ch < 0x100 ? AiChatFont::kWidth[ch - 0x20] : 0;
}

/// The game's font has Latin-1 only: map typography Claude uses, drop what it can't show
std::u32string Plain(const std::u32string& in) {
    std::u32string out;
    for (const char32_t ch : in) {
        switch (ch) {
        case U'‘':
        case U'’':
        case U'ʼ':
            out += U'\'';
            continue;
        case U'“':
        case U'”':
            out += U'"';
            continue;
        case U'–':
        case U'—':
            out += U" - ";
            continue;
        case U'…':
            out += U"...";
            continue;
        case U'\n':
        case U'\r':
        case U'\t':
        case U' ':
            out += U' ';
            continue;
        case U'*':
        case U'_':
        case U'#':
        case U'`':
            continue;
        default:
            break;
        }
        if (Width(ch) > 0) {
            out += ch;
        }
    }
    return out;
}

/// Mood tags ([happy] ...) split the answer into runs; each starts a new page with its mood
std::vector<std::pair<int, std::u32string>> Moods(const std::u32string& text) {
    std::vector<std::pair<int, std::u32string>> runs;
    int mood = 1;
    std::u32string cur;
    for (std::size_t i = 0; i < text.size(); i++) {
        if (text[i] == U'[') {
            const auto close = text.find(U']', i);
            if (close != std::u32string::npos && close - i < 16) {
                std::string word;
                for (std::size_t k = i + 1; k < close; k++) {
                    word.push_back(static_cast<char>(std::tolower(static_cast<int>(text[k] & 0x7F))));
                }
                for (int m = 0; m < MOOD_COUNT; m++) {
                    if (word == MOODS[m]) {
                        if (!cur.empty()) {
                            runs.emplace_back(mood, cur);
                            cur.clear();
                        }
                        mood = m + 1;
                        i = close;
                        goto next;
                    }
                }
            }
        }
        cur.push_back(text[i]);
    next:;
    }
    if (!cur.empty()) {
        runs.emplace_back(mood, cur);
    }
    return runs;
}

std::vector<Page> Fit(const std::string& answer) {
    std::vector<Page> pages;
    for (auto& [mood, raw] : Moods(ToU32(answer))) {
        const std::u32string text = Plain(raw);
        std::vector<std::u32string> words;
        std::u32string w;
        for (const char32_t ch : text) {
            if (ch == U' ') {
                if (!w.empty()) {
                    words.push_back(w), w.clear();
                }
            } else {
                w.push_back(ch);
            }
        }
        if (!w.empty()) {
            words.push_back(w);
        }
        std::vector<std::u32string> lines;
        std::u32string line;
        int width = 0;
        const int space = Width(U' ');
        for (const auto& word : words) {
            int ww = 0;
            for (const char32_t ch : word) {
                ww += Width(ch);
            }
            if (!line.empty() && width + space + ww > AiChatFont::kLineMax) {
                lines.push_back(line), line.clear(), width = 0;
            }
            if (ww > AiChatFont::kLineMax) { // one long word: break it
                for (const char32_t ch : word) {
                    if (width + Width(ch) > AiChatFont::kLineMax) {
                        lines.push_back(line), line.clear(), width = 0;
                    }
                    line.push_back(ch), width += Width(ch);
                }
                continue;
            }
            if (!line.empty()) {
                line.push_back(U' '), width += space;
            }
            line += word, width += ww;
        }
        if (!line.empty()) {
            lines.push_back(line);
        }
        for (std::size_t i = 0; i < lines.size(); i += AiChatFont::kLinesPerPage) {
            Page p{{}, mood};
            for (std::size_t k = i; k < std::min(lines.size(), i + AiChatFont::kLinesPerPage); k++) {
                if (k > i) {
                    p.text.push_back(u'\n');
                }
                for (const char32_t ch : lines[k]) {
                    p.text.push_back(static_cast<char16_t>(ch));
                }
            }
            pages.push_back(std::move(p));
        }
    }
    return pages;
}

/// Takes the [gift] marks out of an answer (Claude puts one where the villager gives the offered gift); true if any
bool TakeGiftTag(std::string& text) {
    bool found = false;
    for (;;) {
        std::string low = text;
        std::transform(low.begin(), low.end(), low.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        const auto at = low.find("[gift]");
        if (at == std::string::npos) {
            break;
        }
        text.erase(at, 6);
        found = true;
    }
    while (found && !text.empty() && (text.back() == ' ' || text.back() == '\n')) {
        text.pop_back();
    }
    return found;
}

/// What the villager says when Claude can't answer (in character; the log has the reason)
void Trouble(Session& s, const std::string& why) {
    LOG_ERROR(Core_ARM11, "chat: {}", why);
    s.pages.clear();
    for (auto& p : Fit("[thinking]Huh? Sorry, I totally spaced out there... Let's talk again later, OK?")) {
        s.pages.push_back(std::move(p));
    }
    s.waiting = false;
}

/// One line of Claude Code's stream-json output: the answer's text, and at its end the pages to show
void HandleLine(Session& s, const std::string& line) {
    const auto j = nlohmann::json::parse(line, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        return;
    }
    const std::string type = j.value("type", "");
    std::lock_guard lock{s.m};
    if (type == "assistant" && j.contains("message")) {
        for (const auto& block : j["message"].value("content", nlohmann::json::array())) {
            if (block.value("type", "") == "text") {
                s.answer += block.value("text", "");
            }
        }
    } else if (type == "result") {
        if (!s.said.empty()) { // the player's line, now that it has its answer
            Remember(s, s.player_name, s.said);
            s.said.clear();
        }
        const bool error = j.value("is_error", false) || j.value("subtype", "") != "success";
        std::string text =
            j.contains("result") && j["result"].is_string() ? j["result"].get<std::string>() : s.answer;
        const bool gave = TakeGiftTag(text) && s.gift_offered && !s.gift_given;
        if (error || text.empty()) {
            Trouble(s, "Claude Code: " + (text.empty() ? j.value("subtype", "no answer") : text));
        } else {
            for (auto& p : Fit(text)) {
                s.pages.push_back(std::move(p));
            }
            s.waiting = false;
            LOG_INFO(Core_ARM11, "chat: answer in {} ms, {} pages",
                     std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                           s.sent_at)
                         .count(),
                     s.pages.size());
            std::u32string plain; // the answer without mood tags, single-spaced
            for (const auto& run : Moods(ToU32(text))) {
                for (const char32_t ch : Plain(run.second) + U" ") {
                    if (ch != U' ' || (!plain.empty() && plain.back() != U' ')) {
                        plain.push_back(ch);
                    }
                }
            }
            while (!plain.empty() && plain.back() == U' ') {
                plain.pop_back();
            }
            std::u16string u16(plain.begin(), plain.end());
            Remember(s, s.villager_name, Common::UTF16ToUTF8(u16));
            if (gave) { // into the pockets when the game asks (GIFT), and into today's gift log
                s.gift_given = s.gift_ready = true;
                FileUtil::IOFile log(s.memory_dir + "gifts.txt", "ab");
                const std::string line =
                    fmt::format("{} {:03x} {}: {}\n", s.gift_day, s.vid, s.villager_name, s.gift_name);
                if (log.IsOpen()) {
                    log.WriteBytes(line.data(), line.size());
                }
                Remember(s, s.villager_name, fmt::format("(gave {} my {} as a gift)", s.player_name, s.gift_name));
            }
        }
        s.answer.clear();
    }
}

/// What arrives from Claude Code, split into lines for HandleLine
void Feed(Session& s, std::string& pending, const char* data, std::size_t size) {
    pending.append(data, size);
    std::size_t nl;
    while ((nl = pending.find('\n')) != std::string::npos) {
        const std::string line = pending.substr(0, nl);
        pending.erase(0, nl + 1);
        HandleLine(s, line);
    }
}

std::string Model() {
    if (const char* e = std::getenv("ACNL_CHAT_MODEL")) {
        return e;
    }
    std::string ini; // the PC launcher's settings: chat_model=...
    FileUtil::ReadFileToString(true, FileUtil::GetUserPath(FileUtil::UserPath::UserDir) + "acnl_launcher.ini", ini);
    const auto at = ini.find("chat_model=");
    if (at != std::string::npos) {
        std::string m = ini.substr(at + 11, ini.find_first_of("\r\n", at) - at - 11);
        if (!m.empty()) {
            return m;
        }
    }
    return DEFAULT_MODEL;
}

/// The answer of a `claude -p --output-format json` run, or "" if it failed
std::string ResultText(const std::string& output) {
    const auto start = output.find('{');
    if (start == std::string::npos) {
        return "";
    }
    const auto j = nlohmann::json::parse(output.substr(start), nullptr, false);
    if (j.is_discarded() || !j.is_object() || j.value("is_error", false) || !j.contains("result") ||
        !j["result"].is_string()) {
        return "";
    }
    return j["result"].get<std::string>();
}

/// The player's line as a stream-json user message
std::string UserLine(const std::string& text) {
    const nlohmann::json j = {{"type", "user"}, {"message", {{"role", "user"}, {"content", text}}}};
    return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) + "\n"; // never throws on odd text
}

// ---- the Claude Code process ----

#ifdef _WIN32
std::wstring Quote(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring out = L"\"";
    for (auto it = arg.begin();; ++it) {
        std::size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it, ++backslashes;
        }
        if (it == arg.end()) {
            out.append(backslashes * 2, L'\\');
            break;
        }
        if (*it == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
        } else {
            out.append(backslashes, L'\\');
        }
        out.push_back(*it);
    }
    out.push_back(L'"');
    return out;
}

std::wstring FindClaude() {
    if (const char* e = std::getenv("ACNL_CLAUDE_EXE")) {
        return Common::UTF8ToUTF16W(e);
    }
    if (const char* home = std::getenv("USERPROFILE")) {
        const std::string p = std::string(home) + "\\.local\\bin\\claude.exe";
        if (FileUtil::Exists(p)) {
            return Common::UTF8ToUTF16W(p);
        }
    }
    wchar_t found[MAX_PATH];
    if (SearchPathW(nullptr, L"claude.exe", nullptr, MAX_PATH, found, nullptr)) {
        return found;
    }
    return {};
}

void ReadLoop(Session* s) {
    std::string pending;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(s->out_r, buf, sizeof(buf), &got, nullptr) && got) {
        Feed(*s, pending, buf, got);
    }
    std::lock_guard lock{s->m};
    s->alive = false;
    if (s->waiting) {
        Trouble(*s, "Claude Code stopped before answering");
    }
}

bool Start(Session& s) {
    const std::string persona = FullPersona(s);
    const std::wstring exe = FindClaude();
    if (exe.empty()) {
        LOG_ERROR(Core_ARM11, "chat: claude.exe not found (install Claude Code, or set ACNL_CLAUDE_EXE)");
        return false;
    }
    const std::string model = Model();
    const std::string dir = FileUtil::GetUserPath(FileUtil::UserPath::UserDir) + "ai_chat_work/"; // neutral cwd
    FileUtil::CreateFullPath(dir);
    std::wstring cmd = Quote(exe) + L" -p --input-format stream-json --output-format stream-json --verbose --model " +
                       Quote(Common::UTF8ToUTF16W(model)) + L" --system-prompt " +
                       Quote(Common::UTF8ToUTF16W(persona)) +
                       L" --tools \"\" --strict-mcp-config --setting-sources \"\" --disable-slash-commands"
                       L" --no-session-persistence";
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE in_r = nullptr, out_w = nullptr;
    if (!CreatePipe(&s.out_r, &out_w, &sa, 0) || !CreatePipe(&in_r, &s.in_w, &sa, 0)) {
        LOG_ERROR(Core_ARM11, "chat: CreatePipe failed");
        return false;
    }
    SetHandleInformation(s.out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(s.in_w, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_r;
    si.hStdOutput = out_w;
    si.hStdError = nul;
    PROCESS_INFORMATION pi{};
    const std::wstring wdir = Common::UTF8ToUTF16W(dir);
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                                   nullptr, wdir.c_str(), &si, &pi);
    CloseHandle(in_r);
    CloseHandle(out_w);
    if (nul != INVALID_HANDLE_VALUE) {
        CloseHandle(nul);
    }
    if (!ok) {
        LOG_ERROR(Core_ARM11, "chat: could not start Claude Code ({})", GetLastError());
        return false;
    }
    // the process (and anything it starts) ends with the emulator
    s.job = CreateJobObjectW(nullptr, nullptr);
    if (s.job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(s.job, JobObjectExtendedLimitInformation, &li, sizeof(li));
        AssignProcessToJobObject(s.job, pi.hProcess);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    s.process = pi.hProcess;
    s.alive = true;
    s.reader = std::thread(ReadLoop, &s);
    LOG_INFO(Core_ARM11, "chat: Claude Code started ({})", model);
    return true;
}

bool Write(Session& s, const std::string& text) {
    const std::string line = UserLine(text);
    DWORD put = 0;
    return s.in_w && WriteFile(s.in_w, line.data(), static_cast<DWORD>(line.size()), &put, nullptr) &&
           put == line.size();
}

Session::~Session() {
    if (job) {
        TerminateJobObject(job, 0);
    } else if (process) {
        TerminateProcess(process, 0);
    }
    if (in_w) {
        CloseHandle(in_w);
    }
    if (reader.joinable()) {
        reader.join(); // its pipe breaks once the process is gone
    }
    for (HANDLE h : {out_r, process, job}) {
        if (h) {
            CloseHandle(h);
        }
    }
}

/// One prompt, one answer through claude.exe -p (blocking: worker threads only); "" if Claude Code can't answer
std::string OneShot(const std::string& model, const std::string& system, const std::string& prompt) {
    const std::wstring exe = FindClaude();
    if (exe.empty()) {
        return "";
    }
    const std::string dir = FileUtil::GetUserPath(FileUtil::UserPath::UserDir) + "ai_chat_work/"; // neutral cwd
    FileUtil::CreateFullPath(dir);
    std::wstring cmd = Quote(exe) + L" -p --output-format json --model " + Quote(Common::UTF8ToUTF16W(model)) +
                       L" --system-prompt " + Quote(Common::UTF8ToUTF16W(system)) +
                       L" --tools \"\" --strict-mcp-config --setting-sources \"\" --disable-slash-commands"
                       L" --no-session-persistence " +
                       Quote(Common::UTF8ToUTF16W(prompt));
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE out_r = nullptr, out_w = nullptr;
    if (!CreatePipe(&out_r, &out_w, &sa, 0)) {
        return "";
    }
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul_in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0,
                                nullptr);
    HANDLE nul_out = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0,
                                 nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul_in;
    si.hStdOutput = out_w;
    si.hStdError = nul_out;
    PROCESS_INFORMATION pi{};
    const std::wstring wdir = Common::UTF8ToUTF16W(dir);
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                                   nullptr, wdir.c_str(), &si, &pi);
    CloseHandle(out_w);
    for (HANDLE h : {nul_in, nul_out}) {
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
        }
    }
    if (!ok) {
        CloseHandle(out_r);
        return "";
    }
    HANDLE job = CreateJobObjectW(nullptr, nullptr); // it ends with the emulator
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li));
        AssignProcessToJobObject(job, pi.hProcess);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    std::string all;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(out_r, buf, sizeof(buf), &got, nullptr) && got) {
        all.append(buf, got);
    }
    WaitForSingleObject(pi.hProcess, 10000);
    for (HANDLE h : {out_r, pi.hProcess, job}) {
        if (h) {
            CloseHandle(h);
        }
    }
    return ResultText(all);
}
#else
// ---- Android: the chat helper in Termux (android-extra/termux/chat_helper.py) ----

constexpr u16 HELPER_PORT = 47901;
constexpr int HELPER_WAIT_S = 25; // for the helper to come up (Termux, then Python)

int ConnectHelper() {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(HELPER_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

bool SendAll(int fd, const std::string& data) {
    std::size_t at = 0;
    while (at < data.size()) {
        const ssize_t put = send(fd, data.data() + at, data.size() - at, MSG_NOSIGNAL);
        if (put <= 0) {
            return false;
        }
        at += static_cast<std::size_t>(put);
    }
    return true;
}

void StartHelper() {
    std::function<void()> fn;
    {
        std::lock_guard lock{helper_m};
        fn = helper_fn;
    }
    if (fn) {
        fn();
    }
}

/// Connects to the helper (starting it when it doesn't answer), sends the hello and what the player already said,
/// then hands Claude Code's lines to HandleLine
void HelperLoop(Session* s) {
    std::string token;
    {
        std::lock_guard lock{helper_m};
        token = helper_token;
    }
    const std::string model = Model(); // files: here, not on the game's fiber (FullPersona)
    const std::string hello =
        nlohmann::json{{"op", "begin"}, {"token", token}, {"model", model}, {"persona", FullPersona(*s)}}.dump(
            -1, ' ', false, nlohmann::json::error_handler_t::replace) +
        "\n";
    LOG_INFO(Core_ARM11, "chat: a chat through the chat helper ({})", model);
    int fd = -1;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(HELPER_WAIT_S);
    auto next_start = std::chrono::steady_clock::now();
    while (!s->stopping && (fd = ConnectHelper()) < 0 && std::chrono::steady_clock::now() < until) {
        if (std::chrono::steady_clock::now() >= next_start) { // again now and then: a permission prompt may be up
            StartHelper();
            next_start = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    {
        std::lock_guard lock{s->m};
        if (fd < 0 || s->stopping) {
            if (fd >= 0) {
                close(fd);
            }
            s->alive = false;
            if (!s->stopping) {
                Trouble(*s, "the chat helper in Termux did not answer");
            }
            return;
        }
        s->sock = fd;
        bool ok = SendAll(fd, hello);
        for (; ok && !s->outbox.empty(); s->outbox.pop_front()) {
            ok = SendAll(fd, s->outbox.front());
        }
        s->connected = true;
        LOG_INFO(Core_ARM11, "chat: connected to the chat helper");
    }
    std::string pending;
    char buf[4096];
    ssize_t got;
    while ((got = recv(fd, buf, sizeof(buf), 0)) > 0) {
        Feed(*s, pending, buf, static_cast<std::size_t>(got));
    }
    std::lock_guard lock{s->m};
    s->alive = false;
    if (s->waiting) {
        Trouble(*s, "the chat helper stopped before answering");
    }
}

bool Start(Session& s) {
    s.alive = true;
    s.reader = std::thread(HelperLoop, &s);
    return true;
}

/// Called with s.m held: before the helper answers, the line waits in the outbox
bool Write(Session& s, const std::string& text) {
    if (!s.connected) {
        s.outbox.push_back(UserLine(text));
        return true;
    }
    return SendAll(s.sock, UserLine(text));
}

Session::~Session() {
    stopping = true;
    {
        std::lock_guard lock{m};
        if (sock >= 0) {
            shutdown(sock, SHUT_RDWR); // the reader's recv returns
        }
    }
    if (reader.joinable()) {
        reader.join();
    }
    if (sock >= 0) {
        close(sock);
    }
}

/// One prompt, one answer through the chat helper's "oneshot" (blocking: worker threads only); "" if it can't
std::string OneShot(const std::string& model, const std::string& system, const std::string& prompt) {
    std::string token;
    {
        std::lock_guard lock{helper_m};
        token = helper_token;
    }
    int fd = -1;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(HELPER_WAIT_S);
    auto next_start = std::chrono::steady_clock::now();
    while ((fd = ConnectHelper()) < 0 && std::chrono::steady_clock::now() < until) {
        if (std::chrono::steady_clock::now() >= next_start) {
            StartHelper();
            next_start = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    if (fd < 0) {
        return "";
    }
    const std::string hello =
        nlohmann::json{{"op", "oneshot"}, {"token", token}, {"model", model}, {"system", system}, {"prompt", prompt}}
            .dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) +
        "\n";
    std::string all;
    if (SendAll(fd, hello)) {
        char buf[4096];
        ssize_t got;
        while ((got = recv(fd, buf, sizeof(buf), 0)) > 0) {
            all.append(buf, static_cast<std::size_t>(got));
        }
    }
    close(fd);
    return ResultText(all);
}
#endif

// ---- long-term notes and letters (the user's request, 2026-11-09) ----
// After a chat a worker thread (AfterChat) rewrites the villager's notes about the player with a small model (memory
// beyond the latest chat lines) and now and then has the villager write the player a letter. Letters wait in
// <town>/ai_letters.txt (next to the save, so they sync with it) and the game posts them from the next day on (blob
// letter_tick: the game's own letter, sent the way villagers send theirs). Style and size from the game's 80 normal
// letters: a short greeting with the name, one small thought in at most 6 lines of 256 px, a sign-off and the name.

constexpr char NOTES_MODEL[] = "claude-haiku-5-5";
constexpr std::size_t NOTES_LINES = 15;
constexpr int LETTERS_A_DAY = 1;  // Claude letters written in one game day, by the whole town
constexpr int LETTER_CHANCE = 32; // percent of chats (with a line from the player) that end in a letter (user: 50 -> 32)
constexpr std::size_t LETTER_LINES = 6;
constexpr int LETTER_PX = 256;
constexpr std::size_t LETTER_HEAD_MAX = 32, LETTER_BODY_MAX = 192, LETTER_SIGN_MAX = 32; // the letter's fields

struct Letter {
    std::string day, name, player, greeting, body, signature; // greeting without the player's name: it's at namepos
    u16 vid = 0;
    int namepos = 0;
    bool now = false; // from the debug menu (LETTER_NOW): posted at once, not from the next day
};
// The waiting letters: <town>/ai_letters.txt is the truth (a JSON line each: new ones appended, posted ones taken out,
// under letters_io); `letters` is a copy of the town in play's, read at every game start (ResetVillagerChat) and kept
// in step. A letter written after a chat goes into its own town's file, even if the game has stopped meanwhile.
// (Bug found 2026-11-09: they were read once per app run and cleared at the next game start, so a letter waiting for
// the next day never came, and later ones weren't saved at all.)
std::mutex letters_m, letters_io, letters_gen;
std::deque<Letter> letters;
std::string letters_file;
std::unique_ptr<Letter> letter_out;      // the letter with the game (LETTER), until LETTER_DONE
std::vector<std::string> letters_posted; // their keys: a file read before a posted letter left it doesn't bring it back
// Letters the game posted (into the mailbox in its memory) that no save has written yet: they stay in the waiting
// file until the game saves (VillagerChatSaved), so a stop without saving doesn't lose them; the next start posts
// them again (2026-11-26: they left the file the moment they were posted)
struct UnsavedLetter {
    Letter l;
    std::string file, dir;
};
std::vector<UnsavedLetter> letters_unsaved;
std::chrono::steady_clock::time_point letters_retry{}; // none before (the mailbox and the post office were full)
u32 sym_debug_on = 0; // the mod's debug switch (the launcher's debug mode): a letter after every chat, posted at once

std::string LettersFile(const std::string& memory_dir) { // memory_dir: "<town>/ai_chat/"
    return memory_dir.substr(0, memory_dir.size() - 8) + "ai_letters.txt";
}

std::string LetterKey(const Letter& l) {
    return fmt::format("{} {:03x} {}", l.day, l.vid, l.body);
}

nlohmann::json LetterJson(const Letter& l) {
    return {{"day", l.day},     {"vid", l.vid},           {"name", l.name},       {"player", l.player},
            {"greeting", l.greeting}, {"namepos", l.namepos}, {"body", l.body}, {"signature", l.signature},
            {"now", l.now}};
}

std::string LetterLine(const Letter& l) {
    return LetterJson(l).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) + "\n";
}

/// The letters in a waiting-letters file (call with letters_io held)
std::deque<Letter> ReadLetters(const std::string& file) {
    std::string all;
    FileUtil::ReadFileToString(true, file, all);
    std::deque<Letter> got;
    std::size_t at = 0;
    while (at < all.size()) {
        const auto nl = all.find('\n', at);
        const auto j = nlohmann::json::parse(all.substr(at, nl == std::string::npos ? std::string::npos : nl - at),
                                             nullptr, false);
        at = nl == std::string::npos ? all.size() : nl + 1;
        if (j.is_discarded() || !j.is_object()) {
            continue;
        }
        Letter l;
        l.day = j.value("day", "");
        l.vid = j.value("vid", static_cast<u16>(0));
        l.name = j.value("name", "");
        l.player = j.value("player", "");
        l.greeting = j.value("greeting", "");
        l.namepos = j.value("namepos", 0);
        l.body = j.value("body", "");
        l.signature = j.value("signature", "");
        l.now = j.value("now", false);
        if (!l.day.empty() && !l.body.empty()) {
            got.push_back(std::move(l));
        }
    }
    return got;
}

/// The town in play's waiting letters, from its file (worker threads only: files)
void LoadLetters(const std::string& file) {
    std::lock_guard io{letters_io}; // a letter added meanwhile is in what's read here, or added to the copy after it
    std::deque<Letter> got = ReadLetters(file);
    std::lock_guard lock{letters_m};
    if (letters_file != file) { // another game has started since
        return;
    }
    letters.clear();
    for (auto& l : got) {
        if (std::find(letters_posted.begin(), letters_posted.end(), LetterKey(l)) == letters_posted.end()) {
            letters.push_back(std::move(l));
        }
    }
    LOG_INFO(Core_ARM11, "chat: {} letter(s) waiting to be posted ({})", letters.size(), file);
}

/// A new letter into its town's file, and into the copy if that town is in play (worker threads only: files)
void AddLetter(const std::string& file, const Letter& l) {
    std::lock_guard io{letters_io};
    FileUtil::IOFile f(file, "ab");
    const std::string line = LetterLine(l);
    if (!f.IsOpen() || f.WriteBytes(line.data(), line.size()) != line.size()) {
        LOG_WARNING(Core_ARM11, "chat: couldn't save {}'s letter in {}", l.name, file);
    }
    std::lock_guard lock{letters_m};
    if (letters_file == file) {
        letters.push_back(l);
    }
}

/// The file without this letter (worker threads only: files)
void RemoveLetter(const std::string& file, const std::string& key) {
    std::lock_guard io{letters_io};
    std::string out;
    bool removed = false;
    for (const auto& l : ReadLetters(file)) {
        if (!removed && LetterKey(l) == key) {
            removed = true;
            continue;
        }
        out += LetterLine(l);
    }
    if (out.empty()) {
        FileUtil::Delete(file);
        return;
    }
    FileUtil::IOFile f(file, "wb");
    if (f.IsOpen()) {
        f.WriteBytes(out.data(), out.size());
    }
}

/// A posted letter that a save now holds: the letter log (the launcher's chat history, the daily limit) and the
/// villager's memory (worker threads only: files)
void LogPosted(const Letter& l, const std::string& dir) {
    std::u16string g16 = Common::UTF8ToUTF16(l.greeting);
    const std::size_t pos = std::min<std::size_t>(static_cast<std::size_t>(std::max(l.namepos, 0)), g16.size());
    g16.insert(pos, Common::UTF8ToUTF16(l.player));
    const std::string greeting = Common::UTF16ToUTF8(g16);
    std::string body = l.body;
    std::replace(body.begin(), body.end(), '\n', ' ');
    FileUtil::IOFile log(dir + "letters.txt", "ab");
    const std::string line =
        fmt::format("{} {:03x} {}: {} | {} | {}\n", l.day, l.vid, l.name, greeting, body, l.signature);
    if (log.IsOpen()) {
        log.WriteBytes(line.data(), line.size());
    }
    FileUtil::IOFile mem(fmt::format("{}{:03x} {}.txt", dir, l.vid, l.name), "ab");
    const std::string note = fmt::format("{}: (wrote {} a letter: {})\n", l.name, l.player, body);
    if (mem.IsOpen()) {
        mem.WriteBytes(note.data(), note.size());
    }
}

/// A game starts: the waiting letters of the town it plays
void ReloadLetters() {
    const std::string file = LettersFile(MemoryDir());
    {
        std::lock_guard lock{letters_m};
        // posted in the last game but never saved: still in their file, to be posted again
        for (const UnsavedLetter& u : letters_unsaved) {
            const std::string key = LetterKey(u.l);
            letters_posted.erase(std::remove(letters_posted.begin(), letters_posted.end(), key), letters_posted.end());
            LOG_INFO(Core_ARM11, "chat: {}'s letter was posted but the game wasn't saved: it comes again", u.l.name);
        }
        letters_unsaved.clear();
        letters.clear();
        letters_file = file;
        letter_out.reset();
        letters_retry = {};
    }
    std::thread([file] { LoadLetters(file); }).detach(); // files: not on the game's fiber
}

int LetterWidth(char32_t ch) {
    return ch == U'—' ? 16 : Width(ch); // the game's letters sign with an em dash: the font has it
}

/// Claude's text for the paper: what the font can show, the em dash, single spaces
std::u32string LetterPlain(const std::string& s) {
    std::u32string out;
    for (const char32_t ch : ToU32(s)) {
        const std::u32string part = ch == U'—' || ch == U'–' ? std::u32string(1, U'—') : Plain(std::u32string(1, ch));
        for (const char32_t c : part) {
            if (c != U' ' || (!out.empty() && out.back() != U' ')) {
                out.push_back(c);
            }
        }
    }
    while (!out.empty() && out.back() == U' ') {
        out.pop_back();
    }
    return out;
}

std::string Utf8(const std::u32string& s) {
    std::u16string u;
    for (const char32_t ch : s) {
        u.push_back(static_cast<char16_t>(ch)); // the font is Latin-1 plus the em dash: no surrogates
    }
    return Common::UTF16ToUTF8(u);
}

/// The body in lines for the paper (LETTER_LINES of LETTER_PX at most); false if it doesn't fit
bool WrapLetter(const std::u32string& text, std::u32string* out) {
    std::vector<std::u32string> lines;
    std::u32string line;
    int w = 0;
    std::size_t at = 0;
    while (at < text.size()) {
        auto sp = text.find(U' ', at);
        const std::u32string word = text.substr(at, sp == std::u32string::npos ? std::u32string::npos : sp - at);
        at = sp == std::u32string::npos ? text.size() : sp + 1;
        int ww = 0;
        for (const char32_t ch : word) {
            ww += LetterWidth(ch);
        }
        if (!line.empty() && w + LetterWidth(U' ') + ww <= LETTER_PX) {
            line += U' ' + word;
            w += LetterWidth(U' ') + ww;
        } else {
            if (!line.empty()) {
                lines.push_back(line);
            }
            line = word;
            w = ww;
        }
    }
    if (!line.empty()) {
        lines.push_back(line);
    }
    std::u32string joined;
    for (std::size_t k = 0; k < lines.size(); k++) {
        joined += (k ? U"\n" : U"") + lines[k];
    }
    *out = joined;
    return !lines.empty() && lines.size() <= LETTER_LINES && joined.size() <= LETTER_BODY_MAX;
}

/// GREETING / LETTER / SIGNED from Claude's answer, fitted to the letter; false if there's no usable letter (with
/// may_cut, sentences are dropped from the end until the body fits the paper)
bool ParseLetter(const std::string& text, const std::string& player, const std::string& villager, bool may_cut,
                 Letter* l) {
    std::string greeting, body, sign;
    std::size_t at = 0;
    while (at < text.size()) {
        const auto nl = text.find('\n', at);
        std::string line = text.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? text.size() : nl + 1;
        std::string low = line;
        std::transform(low.begin(), low.end(), low.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        const std::pair<const char*, std::string*> keys[] = {
            {"greeting:", &greeting}, {"letter:", &body}, {"signed:", &sign}};
        for (const auto& [key, dst] : keys) {
            const auto k = low.find(key);
            if (k != std::string::npos && k < 4) {
                *dst = line.substr(k + std::string(key).size());
            }
        }
    }
    // the body: dropping sentences from the end until it fits the paper
    std::u32string b = LetterPlain(body), wrapped;
    while (!WrapLetter(b, &wrapped)) {
        const auto cut = b.find_last_of(U".!?", b.size() >= 2 ? b.size() - 2 : 0);
        if (!may_cut || cut == std::u32string::npos || cut < 40) {
            return false;
        }
        b = b.substr(0, cut + 1);
    }
    // the greeting: the game puts the player's name at namepos
    const std::u32string g = LetterPlain(greeting), name = ToU32(player);
    std::u32string before = U"Dear ", after = U",";
    auto k = name.empty() ? std::u32string::npos : g.find(name);
    std::size_t len = name.size();
    if (k == std::u32string::npos) {
        k = g.find(U"{player}");
        len = 8;
    }
    if (k != std::u32string::npos && g.size() - len <= LETTER_HEAD_MAX) {
        before = g.substr(0, k);
        after = g.substr(k + len);
    }
    // the sign-off ends with the villager's name
    std::u32string s = LetterPlain(sign);
    const std::u32string vname = ToU32(villager);
    if (s.empty() || s.size() > LETTER_SIGN_MAX) {
        s = U"—" + vname;
    } else if (s.find(vname) == std::u32string::npos) {
        s = s + U" —" + vname;
        if (s.size() > LETTER_SIGN_MAX) {
            s = U"—" + vname;
        }
    }
    l->greeting = Utf8(before + after);
    l->namepos = static_cast<int>(before.size());
    l->body = Utf8(wrapped);
    l->signature = Utf8(s);
    return true;
}

std::string LetterRules(const std::string& player, const std::string& name) {
    return fmt::format(
        "\nNow you're writing {0} a letter, the way villagers in Animal Crossing: New Leaf write their letters: "
        "short, warm and a little quirky, in your own voice. Like the game's letters:\n"
        "- A short greeting with their name, like \"Dear {0},\", \"Hey there, {0}!\", \"Yo, {0}!\", or one that "
        "hints at what the letter is about (\"Tell the truth, {0}!\"). At most 20 letters besides the name.\n"
        "- The letter itself is about one small thing: a little moment from your day, something you noticed or "
        "found, a memory, a feeling about {0}, or something from your chats, and it can end with a light question "
        "or an invitation. About 120 to 150 characters, never more than 160 (it must fit six short lines), in "
        "simple everyday words. Plain text only: no emoji, no mood tags, no line breaks, no quotes around it.\n"
        "- A short sign-off that fits the letter, then your name, like \"From your pal, {1}\", \"Take care! "
        "—{1}\", \"From forgetful {1}\" or \"Reply soon! —{1}\". At most 28 letters in all.\n"
        "Answer with exactly these three lines and nothing else:\nGREETING: ...\nLETTER: ...\nSIGNED: ...\n",
        player, name);
}

int LinesOn(const std::string& file, const std::string& day) {
    std::string all;
    FileUtil::ReadFileToString(true, file, all);
    int n = 0;
    for (std::size_t at = 0; at < all.size();) {
        n += all.compare(at, day.size() + 1, day + " ") == 0 ? 1 : 0;
        const auto nl = all.find('\n', at);
        at = nl == std::string::npos ? all.size() : nl + 1;
    }
    return n;
}

struct ChatEnd {
    std::string persona, villager, player, memory_file, day;
    std::string memory_dir, letters_file; // the chat's town (the game may stop, or another town start, meanwhile)
    std::vector<std::string> lines;
    int player_lines = 0;
    u16 vid = 0;
};

// ---- callbacks (the user's request, 2026-12-11): after a chat Claude writes one line
// the villager might say the next time they meet; a later plain talk (A without R) now and then opens with it, then
// goes on as the game had it (port_aichat.cpp ai_callback_flow). One waiting line per villager: the latest chat's.
// <town>/ai_chat/callbacks.txt (append-only, so the sync tool's line merge works):
//   "<game day> <vid> NEW <unix time> <villager name>\t<the line, mood tags included>"   written
//   "<game day> <vid> SAID"                                                             used up
constexpr int CALLBACK_WAIT_S = 600;      // not within 10 minutes of the chat on the same game day
constexpr long CALLBACK_DAYS = 3;         // older than that: forgotten
constexpr int CALLBACK_CHANCE = 60;       // percent of plain talks once one is due
constexpr std::size_t CALLBACK_PAGES = 2; // a longer line isn't used
struct Callback {
    std::string day, name, text;
    long long at = 0; // when it was written (unix time)
};
std::mutex callbacks_m;
std::map<u16, Callback> callbacks; // the town's waiting lines, by villager id
std::string callbacks_dir;         // ... that town's ai_chat/
std::deque<Page> cb_pages;         // the line being shown (the game's fiber only)

std::string CallbacksFile(const std::string& memory_dir) {
    return memory_dir + "callbacks.txt";
}

long long UnixNow() {
    return static_cast<long long>(std::time(nullptr));
}

/// The waiting lines of the town this game plays (each game start)
void LoadCallbacks() {
    const std::string dir = MemoryDir();
    std::string all;
    FileUtil::ReadFileToString(true, CallbacksFile(dir), all);
    std::map<u16, Callback> found;
    for (std::size_t at = 0; at < all.size();) {
        const auto nl = all.find('\n', at);
        std::string line = all.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? all.size() : nl + 1;
        while (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        char day[16] = {}, kind[8] = {};
        unsigned vid = 0;
        int used = 0;
        if (std::sscanf(line.c_str(), "%15s %x %7s %n", day, &vid, kind, &used) < 3 || vid > 0xffff) {
            continue;
        }
        if (std::strcmp(kind, "SAID") == 0) {
            found.erase(static_cast<u16>(vid));
        } else if (std::strcmp(kind, "NEW") == 0 && used > 0) {
            const std::string rest = line.substr(static_cast<std::size_t>(used));
            const auto sp = rest.find(' '), tab = rest.find('\t');
            if (sp == std::string::npos || tab == std::string::npos || tab < sp) {
                continue;
            }
            Callback cb;
            cb.day = day;
            cb.at = std::atoll(rest.substr(0, sp).c_str());
            cb.name = rest.substr(sp + 1, tab - sp - 1);
            cb.text = rest.substr(tab + 1);
            if (!cb.text.empty()) {
                found[static_cast<u16>(vid)] = cb;
            }
        }
    }
    std::lock_guard lock{callbacks_m};
    callbacks.swap(found);
    callbacks_dir = dir;
    cb_pages.clear();
    if (!callbacks.empty()) {
        LOG_INFO(Core_ARM11, "chat: {} callback line(s) waiting in this town", callbacks.size());
    }
}

void AppendLine(const std::string& file, const std::string& line) {
    FileUtil::IOFile f(file, "ab");
    if (f.IsOpen()) {
        f.WriteBytes(line.data(), line.size());
    }
}

/// After a chat (worker thread): the line the villager may bring up next time, or none
void WriteCallback(const ChatEnd& e) {
    std::string chat;
    for (const auto& line : e.lines) {
        chat += line + "\n";
    }
    std::string text = OneShot(
        Model(), e.persona,
        fmt::format("(This is not part of a chat: it's for later.) You just had this chat with {0}:\n{1}\nWrite ONE "
                    "short thing you might say the next time {0} walks up to talk to you (later today or another "
                    "day) that picks up something from this chat: ask how something they mentioned went, follow up "
                    "on a plan or a promise, carry on a running joke, or tell them what you did because of what they "
                    "said. Talk to {0} directly, in your own voice, as if you'd been thinking about it since; not a "
                    "plain greeting, and don't repeat the chat word for word. Under 130 characters, one or two "
                    "sentences, starting with one mood tag ([neutral], [happy], [laugh], [excited], [love], "
                    "[surprised], [thinking], [sad], [annoyed] or [embarrassed]). If nothing in the chat is worth "
                    "bringing up again, answer just: none",
                    e.player, chat));
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ' || text.back() == '"')) {
        text.pop_back();
    }
    while (!text.empty() && (text.front() == '\n' || text.front() == ' ' || text.front() == '"')) {
        text.erase(text.begin());
    }
    std::replace(text.begin(), text.end(), '\n', ' ');
    std::replace(text.begin(), text.end(), '\t', ' ');
    std::string lower = text;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) { return std::tolower(ch); });
    if (text.empty() || lower.rfind("none", 0) == 0 || text.size() > 220) {
        LOG_INFO(Core_ARM11, "chat: no callback line from {}'s chat{}", e.villager, text.empty() ? " (no answer)" : "");
        return;
    }
    const std::size_t pages = Fit(text).size();
    if (pages == 0 || pages > CALLBACK_PAGES) {
        LOG_INFO(Core_ARM11, "chat: {}'s callback line is too long ({} pages): not used", e.villager, pages);
        return;
    }
    Callback cb{e.day, e.villager, text, UnixNow()};
    AppendLine(CallbacksFile(e.memory_dir),
               fmt::format("{} {:03x} NEW {} {}\t{}\n", cb.day, e.vid, cb.at, cb.name, cb.text));
    {
        std::lock_guard lock{callbacks_m};
        if (callbacks_dir == e.memory_dir) {
            callbacks[e.vid] = cb;
        }
    }
    LOG_INFO(Core_ARM11, "chat: {} will bring up next time: {}", e.villager, text);
}

/// CALLBACK (the game's fiber; files on a thread): does this plain talk open with the villager's waiting line?
s32 CallbackOp(Ctx* c, u32 slot) {
    if (!chat_on || !callbacks_on || !slot || session) {
        return 0;
    }
    const u16 vid = mem_r16(c, slot + 0x2c);
    std::lock_guard lock{callbacks_m};
    const auto it = callbacks.find(vid);
    if (it == callbacks.end()) {
        return 0;
    }
    const std::string today = GameDay();
    const long age = DayNumber(today) - DayNumber(it->second.day);
    if (age < 0 || age > CALLBACK_DAYS) {
        LOG_INFO(Core_ARM11, "chat: {}'s callback line is too old now: forgotten", it->second.name);
        callbacks.erase(it);
        return 0;
    }
    if (age == 0 && UnixNow() - it->second.at < CALLBACK_WAIT_S) {
        return 0; // too soon after the chat
    }
    std::random_device rd;
    if (static_cast<int>(rd() % 100) >= CALLBACK_CHANCE) {
        LOG_INFO(Core_ARM11, "chat: {} keeps the callback line for another talk ({}% chance)", it->second.name,
                 CALLBACK_CHANCE);
        return 0;
    }
    std::vector<Page> pages = Fit(it->second.text);
    const Callback cb = it->second;
    callbacks.erase(it);
    if (pages.empty() || pages.size() > CALLBACK_PAGES) {
        return 0;
    }
    cb_pages.assign(std::make_move_iterator(pages.begin()), std::make_move_iterator(pages.end()));
    const std::string dir = callbacks_dir;
    std::thread([dir, cb, vid, today] {
        AppendLine(CallbacksFile(dir), fmt::format("{} {:03x} SAID\n", today, vid));
        // the villager's memory: the next chat knows it was said
        AppendLine(fmt::format("{}{:03x} {}.txt", dir, vid, cb.name), fmt::format("{}: {}\n", cb.name, cb.text));
    }).detach();
    LOG_INFO(Core_ARM11, "chat: {} opens the talk with its callback line: {}", cb.name, cb.text);
    return 1;
}

/// CB_PAGE: the callback's next page into `out` (as POLL), 0 = no more
s32 CbPageOp(Ctx* c, u32 out, u32 cap) {
    std::lock_guard lock{callbacks_m};
    if (cb_pages.empty() || !out) {
        cb_pages.clear();
        return 0;
    }
    const Page p = std::move(cb_pages.front());
    cb_pages.pop_front();
    const u32 n = std::min<u32>(static_cast<u32>(p.text.size()), cap ? cap - 1 : 0);
    for (u32 i = 0; i < n; i++) {
        mem_w16(c, out + 2 * i, p.text[i]);
    }
    if (cap) {
        mem_w16(c, out + 2 * n, 0);
    }
    return p.mood;
}

// ---- letters both ways (the user's pick, 2026-12-11): the player's letter to a villager gets a Claude reply ----
// The post office hands the letter over (port_aichat.cpp c_letter_in, only when the game will answer it: it added a
// summary to the villager's record of the player): LETTER_IN starts Claude on the reply right away. The game's reply
// pass (FUN_005b8840, at the next day change) then writes its stock reply, and the fill hooks put Claude's text over
// it (the stock rules for what gets answered, presents back and the post office stay). A reply still being written
// when the pass comes (a letter delivered at that same day change) is posted when it's done instead, through the
// waiting letters (LetterOp: in the mailbox a moment later). Ready replies wait in <town>/ai_letter_replies.txt (the
// letters file's format), next to the save: the summary they answer is in it.
void WriteU16(Ctx* c, u32 a, u32 cap, const std::string& utf8); // (below)
struct Reply {
    Letter l;
    bool ready = false;    // written (else Claude is still on it)
    bool post_now = false; // the reply pass came while it was being written: post it as a waiting letter
};
std::mutex replies_m;
std::map<u16, Reply> replies; // the town in play's, by villager id
std::string replies_file;     // ... its file
u32 reply_vil = 0;            // FUN_005b8840 is running for this villager's slot (the game's fiber)
bool reply_used = false;      // ... and a fill took its Claude reply
Fn reply_pass_orig = nullptr, reply_fill1_orig = nullptr, reply_fill2_orig = nullptr;

std::string RepliesFile(const std::string& memory_dir) { // memory_dir: "<town>/ai_chat/"
    return memory_dir.substr(0, memory_dir.size() - 8) + "ai_letter_replies.txt";
}

/// The ready replies of the town this game plays (each game start)
void LoadReplies() {
    const std::string file = RepliesFile(MemoryDir());
    std::deque<Letter> got;
    {
        std::lock_guard io{letters_io};
        got = ReadLetters(file);
    }
    std::lock_guard lock{replies_m};
    replies.clear();
    replies_file = file;
    for (auto& l : got) {
        Reply r;
        r.l = std::move(l);
        r.ready = true;
        replies[r.l.vid] = std::move(r);
    }
    if (!replies.empty()) {
        LOG_INFO(Core_ARM11, "chat: {} reply letter(s) waiting for the game's reply pass", replies.size());
    }
}

void DropReplyFile(const std::string& file, const Letter& l) {
    const std::string key = LetterKey(l);
    std::thread([file, key] { RemoveLetter(file, key); }).detach();
}

/// The reply (worker thread)
void WriteReply(ChatEnd e, std::string greeting, std::string body, std::string sign, std::string present) {
    const std::string file = RepliesFile(e.memory_dir);
    const std::string letter = fmt::format("{} {} {}{}", greeting, body, sign,
                                           present.empty() ? "" : fmt::format(" (with a present: {})", present));
    AppendLine(e.memory_file, fmt::format("{}: (a letter to {}) {}\n", e.player, e.villager, letter));
    const std::string system = e.persona + EverydayPart(e.memory_dir, e.vid, e.player, e.day) +
                               MemoryPart(e.memory_file, e.player, e.villager) + LetterRules(e.player, e.villager);
    const std::string ask = fmt::format(
        "{0} sent you this letter{1}:\n\"{2}\"\n\nWrite your reply letter now. It answers theirs: react to what they "
        "wrote, answer their questions{3}, and stay yourself. Don't quote their letter back.",
        e.player, present.empty() ? "" : fmt::format(", with a present attached: {}", present), letter,
        present.empty() ? "" : ", thank them for the present in your own way (don't promise anything back)");
    std::string text = OneShot(Model(), system, ask);
    Letter l;
    if (!ParseLetter(text, e.player, e.villager, false, &l)) {
        text = OneShot(Model(), system, ask + " Keep the LETTER line under 130 characters.");
        if (!ParseLetter(text, e.player, e.villager, true, &l)) {
            LOG_WARNING(Core_ARM11, "chat: {}'s reply to {}'s letter {}: the game's own reply stays", e.villager,
                        e.player, text.empty() ? "got no answer from Claude Code" : "didn't fit the paper");
            std::lock_guard lock{replies_m};
            if (replies_file == file) {
                replies.erase(e.vid);
            }
            return;
        }
    }
    l.day = e.day;
    l.vid = e.vid;
    l.name = e.villager;
    l.player = e.player;
    AppendLine(e.memory_file, fmt::format("{}: (wrote back) {}\n", e.villager, l.body));
    bool post_now = false;
    {
        std::lock_guard lock{replies_m};
        const auto it = replies.find(e.vid);
        if (replies_file == file && it != replies.end() && !it->second.ready) {
            post_now = it->second.post_now;
            if (post_now) {
                replies.erase(it);
            } else {
                it->second.l = l;
                it->second.ready = true;
            }
        }
    }
    if (post_now) { // the reply pass has been: post it as a waiting letter (now)
        l.now = true;
        AddLetter(e.letters_file, l);
        LOG_INFO(Core_ARM11, "chat: {} wrote back to {}: posted now (the reply pass has been)", e.villager, e.player);
        return;
    }
    {
        std::lock_guard io{letters_io};
        AppendLine(file, LetterLine(l));
    }
    LOG_INFO(Core_ARM11, "chat: {} wrote back to {}; it goes out with the game's reply at the next day change",
             e.villager, e.player);
}

/// LETTER_IN (the game's fiber): the player's letter `roster + 616` just reached the villager in `slot` (name:
/// UTF-16), and the game will answer it: Claude writes the answer. 1 = on it
s32 LetterInOp(Ctx* c, u32 name_addr, u32 roster, u32 slot) {
    if (!chat_on || !letters_on || !roster || !slot) {
        return 0;
    }
    const u32 letter = mem_r32(c, roster + 616);
    if (!letter) {
        return 0;
    }
    std::string body = Spoken(Untagged(ReadU16(c, letter + 0xaa, 193)));
    if (body.find(' ') == std::string::npos && body.size() < 12) {
        return 0; // (next to nothing to answer: the stock reply)
    }
    ChatEnd e;
    e.villager = NameOr(ReadU16(c, name_addr, 24), "Villager");
    e.vid = mem_r16(c, slot + 0x2c);
    e.memory_dir = MemoryDir();
    e.memory_file = fmt::format("{}{:03x} {}.txt", e.memory_dir, e.vid, e.villager);
    e.letters_file = LettersFile(e.memory_dir);
    e.persona = Persona(c, slot, roster, e.villager, &e.player, false);
    e.day = GameDay();
    const std::string greeting = Spoken(Untagged(ReadU16(c, letter + 0x68, 33)));
    const std::string sign = Spoken(Untagged(ReadU16(c, letter + 0x22c, 33)));
    const std::string present = mem_r32(c, roster + 520) ? ItemName(ReadU16(c, roster + 524, 40)) : "";
    {
        std::lock_guard lock{replies_m};
        Reply r;
        r.l.vid = e.vid;
        replies[e.vid] = r; // (a newer letter replaces an older one's reply: the game answers one a day)
    }
    LOG_INFO(Core_ARM11, "chat: {}'s letter reached {}; Claude writes the reply", e.player, e.villager);
    std::thread(WriteReply, std::move(e), greeting, body, sign, present).detach();
    return 1;
}

/// FUN_005b8840 (entries, days, tier, villager slot, player): the day change's reply to the player's letters, for one
/// villager. With a Claude reply ready: the stock pass runs and the fills put it over the stock text. Still being
/// written: the pass is skipped (0 = no letter sent) and the reply is posted when it's done.
void ReplyPass(Ctx* c) {
    const u32 entries = c->r[0], days = c->r[1], vil = c->r[3];
    const bool answering = static_cast<s32>(days) >= 1 && entries && mem_r8(c, entries + 2) != 0;
    const u16 vid = vil ? mem_r16(c, vil + 0x2c) : 0xffff;
    bool skip = false, ready = false;
    if (answering && chat_on && letters_on) {
        std::lock_guard lock{replies_m};
        const auto it = replies.find(vid);
        if (it != replies.end()) {
            ready = it->second.ready;
            if (!ready) {
                it->second.post_now = true;
                skip = true;
            }
        }
    }
    if (skip) {
        LOG_INFO(Core_ARM11, "chat: the reply pass for villager {:03x} comes while Claude still writes: it's posted "
                             "when done", vid);
        c->r[0] = 0;
        Return(c);
        return;
    }
    reply_vil = ready ? vil : 0;
    reply_used = false;
    reply_pass_orig(c);
    const bool used = reply_used;
    reply_vil = 0;
    reply_used = false;
    if (ready && !used) { // the game didn't send its reply after all: Claude's goes out as a waiting letter
        Letter l;
        {
            std::lock_guard lock{replies_m};
            const auto it = replies.find(vid);
            if (it == replies.end() || !it->second.ready) {
                return;
            }
            l = it->second.l;
            replies.erase(it);
        }
        DropReplyFile(replies_file, l);
        l.now = true;
        AddLetter(LettersFile(MemoryDir()), l);
        LOG_INFO(Core_ARM11, "chat: {}'s reply to {} goes out as a waiting letter (no stock reply today)", l.name,
                 l.player);
    }
}

/// The reply letter's fills (FUN_005cc07c, FUN_005cc210: letter, file, ...): during ReplyPass, Claude's text
void ReplyFillOver(Ctx* c, u32 letter) {
    if (!reply_vil || !letter) {
        return;
    }
    const u16 vid = mem_r16(c, reply_vil + 0x2c);
    Letter l;
    {
        std::lock_guard lock{replies_m};
        const auto it = replies.find(vid);
        if (it == replies.end() || !it->second.ready) {
            return;
        }
        l = it->second.l;
        replies.erase(it);
    }
    WriteU16(c, letter + 0x68, 33, l.greeting);
    mem_w8(c, letter + 0x26e, static_cast<u8>(l.namepos));
    WriteU16(c, letter + 0xaa, 193, l.body);
    WriteU16(c, letter + 0x22c, 33, l.signature);
    reply_used = true;
    DropReplyFile(replies_file, l);
    LOG_INFO(Core_ARM11, "chat: {}'s reply to {} goes out with the game's reply letter", l.name, l.player);
}
void ReplyFill1(Ctx* c) {
    const u32 letter = c->r[0];
    reply_fill1_orig(c);
    ReplyFillOver(c, letter);
}
void ReplyFill2(Ctx* c) {
    const u32 letter = c->r[0];
    reply_fill2_orig(c);
    ReplyFillOver(c, letter);
}

/// The villager writes the player a letter (worker threads: Claude and files). now: asked for from the debug menu,
/// posted at once; else from the next game day
void WriteLetter(const ChatEnd& e, bool now) {
    const std::string system = e.persona + EverydayPart(e.memory_dir, e.vid, e.player, e.day) +
                               MemoryPart(e.memory_file, e.player, e.villager) + LetterRules(e.player, e.villager);
    std::string text = OneShot(Model(), system, fmt::format("Write {} your letter now.", e.player));
    Letter l;
    if (!ParseLetter(text, e.player, e.villager, false, &l)) { // too long for the paper: once more, shorter
        text = OneShot(Model(), system,
                       fmt::format("Write {} your letter now. Keep the LETTER line under 130 characters.", e.player));
        if (!ParseLetter(text, e.player, e.villager, true, &l)) {
            LOG_WARNING(Core_ARM11, "chat: {}'s letter {}, so it wasn't sent", e.villager,
                        text.empty() ? "got no answer from Claude Code" : "didn't fit the paper");
            return;
        }
    }
    l.day = e.day;
    l.vid = e.vid;
    l.name = e.villager;
    l.player = e.player;
    l.now = now;
    AddLetter(e.letters_file, l);
    LOG_INFO(Core_ARM11, "chat: {} wrote {} a letter ({})", e.villager, e.player,
             now ? "from the debug menu: posted at once" : "posted from the next day");
}

/// After a chat, on a worker thread: the villager's notes, and sometimes a letter
void AfterChat(ChatEnd e) {
    // the notes: long-term memory, rewritten by a small model
    const std::string notes_file = NotesFile(e.memory_file);
    std::string old, chat;
    FileUtil::ReadFileToString(true, notes_file, old);
    for (const auto& line : e.lines) {
        chat += line + "\n";
    }
    const std::string notes = OneShot(
        NOTES_MODEL,
        "You keep short notes for an Animal Crossing: New Leaf villager about the player they chat with, so the "
        "villager remembers them over time. Answer with the notes and the GOSSIP line only.",
        fmt::format("The villager is {0}; the player is {1}.\n\nThe notes so far:\n{2}\n\nTheir latest chat (\"{1}:\" "
                    "is the player, \"{0}:\" is the villager):\n{3}\nWrite the updated notes: at most 15 lines, one "
                    "fact per line, each starting with \"- \". Keep what matters for their friendship: what {1} told "
                    "{0} about themselves (likes, plans, worries, family, pets), promises and plans they made, gifts, "
                    "running jokes, how {1} treats {0}. Merge, update and drop what's outdated or trivial. Write about "
                    "{1} by name.\n\nThen one last line: \"GOSSIP: \" and one short sentence (under 100 characters) "
                    "of news from this chat that {0} might pass on to the neighbors: something fun {1} did or plans "
                    "to do, something {1} is into, or something nice {1} said about another villager. Only harmless, "
                    "happy news: never a secret (or anything {1} asked to keep quiet), nothing private, sad, "
                    "embarrassing, unkind or romantic. Write it as plain news, e.g. \"{1} caught a coelacanth!\". "
                    "Most chats have nothing worth passing on: then write \"GOSSIP: none\".",
                    e.villager, e.player, old.empty() ? "(none yet)" : old, chat));
    std::string kept, gossip;
    std::size_t count = 0;
    for (std::size_t at = 0; at < notes.size();) {
        const auto nl = notes.find('\n', at);
        std::string line = notes.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? notes.size() : nl + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }
        if (line.rfind("GOSSIP:", 0) == 0) {
            gossip = line.substr(7);
            while (!gossip.empty() && (gossip.front() == ' ' || gossip.front() == '"')) {
                gossip.erase(gossip.begin());
            }
            while (!gossip.empty() && (gossip.back() == ' ' || gossip.back() == '"')) {
                gossip.pop_back();
            }
        } else if (line.rfind("- ", 0) == 0 && line.size() > 3 && count < NOTES_LINES) {
            kept += line + "\n";
            count++;
        }
    }
    std::string lower = gossip;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) { return std::tolower(ch); });
    if (!gossip.empty() && lower.rfind("none", 0) != 0 && gossip.size() <= 160) { // news the neighbors may hear
        const std::string file = e.memory_dir + "gossip.txt";
        if (LinesOn(file, e.day) < GOSSIP_A_DAY) {
            std::replace(gossip.begin(), gossip.end(), '\n', ' ');
            FileUtil::IOFile f(file, "ab");
            const std::string line = fmt::format("{} {:03x} {}: {}\n", e.day, e.vid, e.villager, gossip);
            if (f.IsOpen()) {
                f.WriteBytes(line.data(), line.size());
            }
            LOG_INFO(Core_ARM11, "chat: news from {}'s chat for the town grapevine: {}", e.villager, gossip);
        }
    }
    if (!kept.empty()) {
        FileUtil::IOFile f(notes_file, "wb");
        if (f.IsOpen()) {
            f.WriteBytes(kept.data(), kept.size());
        }
        LOG_INFO(Core_ARM11, "chat: {}'s notes about {} updated ({} lines)", e.villager, e.player, count);
    }
    if (callbacks_on) { // the line the villager may bring up the next time they meet
        WriteCallback(e);
    }
    // a letter now and then: at most LETTERS_A_DAY a day in the whole town
    std::lock_guard gen{letters_gen}; // one at a time: two chats ending together can't both pass the limit
    int today = LinesOn(e.memory_dir + "letters.txt", e.day); // posted (a line each, by the day written)
    {
        std::lock_guard io{letters_io};
        for (const auto& l : ReadLetters(e.letters_file)) { // waiting
            today += l.day == e.day ? 1 : 0;
        }
    }
    if (today >= LETTERS_A_DAY) {
        LOG_INFO(Core_ARM11, "chat: no letter from {}: the town has had its letter today", e.villager);
        return;
    }
    std::random_device rd;
    if (static_cast<int>(rd() % 100) >= LETTER_CHANCE) {
        LOG_INFO(Core_ARM11, "chat: no letter from {} this time ({}% chance)", e.villager, LETTER_CHANCE);
        return;
    }
    WriteLetter(e, false);
}

void WriteU16(Ctx* c, u32 a, u32 cap, const std::string& utf8) {
    const std::u16string s = Common::UTF8ToUTF16(utf8);
    u32 i = 0;
    for (; i < s.size() && i + 1 < cap; i++) {
        mem_w16(c, a + 2 * i, static_cast<u16>(s[i]));
    }
    for (; i < cap; i++) {
        mem_w16(c, a + 2 * i, 0);
    }
}

/// LETTER: a waiting letter that's due (written before today, or in debug mode) into the blob's buffer {u32 vid,
/// u32 name position, u16 greeting[33], u16 body[193], u16 signature[33]}: 1, else 0. On the game's fiber: memory
/// only, no files
s32 LetterOp(Ctx* c, u32 out, u32 cap) {
    if (!out || cap < 526) {
        return 0;
    }
    std::lock_guard lock{letters_m};
    if (!chat_on || letters.empty() || letter_out || std::chrono::steady_clock::now() < letters_retry) {
        return 0;
    }
    const std::string today = GameDay();
    const auto due = std::find_if(letters.begin(), letters.end(),
                                  [&today](const Letter& l) { return l.now || l.day < today; });
    if (due == letters.end()) {
        return 0;
    }
    const Letter& l = *due;
    mem_w32(c, out, l.vid);
    mem_w32(c, out + 4, static_cast<u32>(l.namepos));
    WriteU16(c, out + 8, 33, l.greeting);
    WriteU16(c, out + 74, 193, l.body);
    WriteU16(c, out + 460, 33, l.signature);
    letter_out = std::make_unique<Letter>(l);
    LOG_INFO(Core_ARM11, "chat: posting {}'s letter to {} (written {}, game day now {})", l.name, l.player, l.day,
             today);
    return 1;
}

/// LETTER_DONE (result: 1 posted, 2 drop it: the villager moved away, 0 keep it: no room in the mailbox or the
/// post office). The files change on a worker thread.
s32 LetterDoneOp(u32 result) {
    std::lock_guard lock{letters_m};
    if (!letter_out) {
        return 0;
    }
    const Letter l = *letter_out;
    letter_out.reset();
    if (result == 0) {
        letters_retry = std::chrono::steady_clock::now() + std::chrono::minutes(10);
        LOG_WARNING(Core_ARM11, "chat: {}'s letter wasn't posted (no room in the mailbox or at the post office?): "
                                "trying again in 10 minutes", l.name);
        return 0;
    }
    const std::string key = LetterKey(l);
    letters_posted.push_back(key);
    const auto it =
        std::find_if(letters.begin(), letters.end(), [&key](const Letter& w) { return LetterKey(w) == key; });
    if (it != letters.end()) {
        letters.erase(it);
    }
    const std::string file = letters_file, dir = MemoryDir();
    if (result == 1) {
        // it leaves the waiting file when the game next saves (the mailbox is in the save)
        LOG_INFO(Core_ARM11, "chat: posted {}'s letter to {}", l.name, l.player);
        letters_unsaved.push_back({l, file, dir});
        return 1;
    }
    LOG_INFO(Core_ARM11, "chat: {}'s letter dropped: {} doesn't live in town any more", l.name, l.name);
    std::thread([file, key] { RemoveLetter(file, key); }).detach();
    return 1;
}

void Stop(std::unique_ptr<Session>& s) {
    s.reset();
}

/// END: the chat is over; its notes (and maybe a letter) follow on a worker thread
void EndChat(Ctx* c) {
    if (session) {
        ChatEnd e;
        {
            std::lock_guard lock{session->m};
            e.lines = session->lines;
            e.player_lines = session->player_lines;
        }
        e.persona = session->persona;
        e.villager = session->villager_name;
        e.player = session->player_name;
        e.memory_file = session->memory_file;
        e.memory_dir = session->memory_dir;
        e.letters_file = LettersFile(e.memory_dir);
        e.day = session->gift_day; // the game day the chat began
        e.vid = session->vid;
        last_chat = std::chrono::steady_clock::now();
        if (e.player_lines > 0) {
            std::thread(AfterChat, std::move(e)).detach();
        }
    }
    Stop(session);
}

// ---- ai_bridge ----

s32 Begin(Ctx* c, u32 name_addr, u32 roster, u32 slot) {
    FlushEveryday(); // a stock talk still open (its reset didn't come) is kept now, before this chat's persona reads
    Stop(session);
    session = std::make_unique<Session>();
    Session& s = *session;
    s.villager_name = NameOr(ReadU16(c, name_addr, 24), "Villager");
    const u16 vid = mem_r16(c, slot + 0x2c);
    // on the game's fiber: only guest memory and strings here, no files (Android: JNI), see FullPersona
    s.memory_dir = MemoryDir();
    s.memory_file = fmt::format("{}{:03x} {}.txt", s.memory_dir, vid, s.villager_name);
    s.came = roster && mem_r32(c, roster + 608) != 0; // +608: the villager walked up to the player (kiss.c)
    s.persona = Persona(c, slot, roster, s.villager_name, &s.player_name, s.came);
    s.vid = vid;
    s.gift_day = GameDay();
    if (roster) { // blob/aichat.c ai_info: +520 a gift the villager could give today (item id), +524 its name
        s.gift_id = mem_r32(c, roster + 520);
        s.gift_name = s.gift_id && s.gift_id <= 0xffff ? ItemName(ReadU16(c, roster + 524, 40)) : "";
        s.pockets_full = mem_r32(c, roster + 604) != 0; // +604: the player's pockets are full
    }
    last_chat = std::chrono::steady_clock::now();
    if (!Start(s)) {
        std::lock_guard lock{s.m};
        Trouble(s, "no Claude Code session");
        return 0;
    }
    if (s.came) { // it speaks first: its opening line is the first answer (not a line of the player's: no `said`)
        std::lock_guard lock{s.m};
        if (s.alive && Write(s, fmt::format("(Nobody has said anything yet: you've just walked up to {} to chat. "
                                            "Say your opening line now.)",
                                            s.player_name))) {
            s.waiting = true;
            s.sent_at = std::chrono::steady_clock::now();
        } else {
            Trouble(s, "could not start the chat");
        }
        LOG_INFO(Core_ARM11, "chat: {} walks over to {} to chat", s.villager_name, s.player_name);
    }
    return 1;
}

// ---- villagers who come over to chat (the user's request, 2026-11-09) ----
// The blob (kiss.c approach_tick) asks every 10 s (300 frames of the game's 30 fps logic), while the player stands
// free in town, with the villagers who could come (wandering, talkable, 2..9 tiles away): {u32 friendship << 16 |
// villager id} each. Now and then one is picked (the closer the friendship, the likelier); it walks up, and the chat
// starts with its own opening line.
constexpr int APPROACH_QUIET_S = 240;  // none within 4 minutes of a chat (or of the game's start: 90 s, see Reset)
constexpr int APPROACH_PER_MILLE = 28; // chance per ask after that: about one every 6 minutes more on average
constexpr int APPROACHES_A_DAY = 6;    // in one game day
std::string approach_day;
int approaches_today = 0;
s32 ReadyOp();

/// force: the debug menu's "Call a villager over" (no waiting, no chance, no daily limit)
s32 ApproachOp(Ctx* c, u32 list, u32 n, bool force) {
    if (!list || n == 0 || n > 10 || session) {
        return -1;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!force && now - last_chat < std::chrono::seconds(APPROACH_QUIET_S)) {
        return -1;
    }
    std::random_device rd;
    if (!force && static_cast<int>(rd() % 1000) >= APPROACH_PER_MILLE) {
        return -1;
    }
    const std::string today = GameDay();
    if (today != approach_day) {
        approach_day = today;
        approaches_today = 0;
    }
    if ((!force && approaches_today >= APPROACHES_A_DAY) || ReadyOp() != 1) {
        return -1;
    }
    u32 weights[10], total = 0;
    for (u32 i = 0; i < n; i++) {
        weights[i] = 30 + (mem_r32(c, list + 4 * i) >> 16) / 2; // friendship 0..255
        total += weights[i];
    }
    u32 pick = rd() % total, i = 0;
    for (; i + 1 < n && pick >= weights[i]; i++) {
        pick -= weights[i];
    }
    approaches_today++;
    last_chat = now; // one at a time: if this one comes to nothing, the next waits its turn
    return static_cast<s32>(i);
}

/// LETTER_NOW (the debug menu: name = the villager's, roster = ai_info, slot = its save slot): it writes the player a
/// letter now (on a worker thread), posted as soon as it's written. 1 = on its way
s32 LetterNowOp(Ctx* c, u32 name_addr, u32 roster, u32 slot) {
    if (!slot || ReadyOp() != 1) {
        return 0;
    }
    ChatEnd e; // on the game's fiber: guest memory and strings only (files on the thread)
    e.villager = NameOr(ReadU16(c, name_addr, 24), "Villager");
    e.vid = mem_r16(c, slot + 0x2c);
    e.memory_dir = MemoryDir();
    e.memory_file = fmt::format("{}{:03x} {}.txt", e.memory_dir, e.vid, e.villager);
    e.letters_file = LettersFile(e.memory_dir);
    e.persona = Persona(c, slot, roster, e.villager, &e.player, false);
    e.day = GameDay();
    LOG_INFO(Core_ARM11, "chat: {} is writing {} a letter (debug menu)", e.villager, e.player);
    std::thread([e] {
        std::lock_guard gen{letters_gen};
        WriteLetter(e, true);
    }).detach();
    return 1;
}

// ---- the player's own reactions (the user's request, 2026-11-09 and other emotions in their lines) --
// The words inside *asterisks* in the player's line -> the game's emotion id (the reaction menu's, STR_Emoticon order;
// work/findings/villager_kiss.md 3). The blob plays it on the player's model during the talk (aichat.c ai_emote).
struct EmoteWord {
    const char* stem;
    u8 id;
};
constexpr EmoteWord EMOTE_WORDS[] = { // the first match wins: the specific ones first
    {"heartbroken", 0x18}, {"heartbreak", 0x18}, {"blush", 0x1a}, {"fluster", 0x1a}, {"bashful", 0x1a},
    {"embarrass", 0x1a},   {"shy", 0x27},        {"hesitat", 0x27}, {"laugh", 0x02},  {"giggl", 0x02},
    {"chuckl", 0x02},      {"snicker", 0x02},    {"lol", 0x02},     {"haha", 0x02},   {"grin", 0x26},
    {"beam", 0x26},        {"smil", 0x01},       {"cheer", 0x03},   {"joy", 0x03},    {"jump", 0x03},
    {"hooray", 0x03},      {"lov", 0x04},        {"heart", 0x04},   {"swoon", 0x04},  {"hug", 0x04},
    {"excit", 0x05},       {"bounc", 0x05},      {"squeal", 0x05},  {"clap", 0x1d},   {"applau", 0x1d},
    {"wav", 0x20},         {"bow", 0x20},        {"greet", 0x20},   {"salut", 0x20},  {"furious", 0x08},
    {"rage", 0x08},        {"outrag", 0x08},     {"angr", 0x06},    {"anger", 0x06},  {"fum", 0x06},
    {"stomp", 0x06},       {"annoy", 0x07},      {"grumbl", 0x07},  {"huff", 0x07},   {"groan", 0x07},
    {"worr", 0x09},        {"nervous", 0x09},    {"anxious", 0x09}, {"sigh", 0x0a},   {"think", 0x0b},
    {"ponder", 0x0b},      {"hmm", 0x0b},        {"cry", 0x0e},     {"cri", 0x0e},    {"sob", 0x0e},
    {"tear", 0x0e},        {"weep", 0x0e},       {"sad", 0x0c},     {"frown", 0x0c},  {"sniff", 0x0c},
    {"pout", 0x0c},        {"panic", 0x0d},      {"distress", 0x0d}, {"gasp", 0x10},  {"surpris", 0x10},
    {"wow", 0x10},         {"stare", 0x11},      {"staring", 0x11}, {"blink", 0x11},  {"shock", 0x12},
    {"shiver", 0x13},      {"chill", 0x13},      {"scare", 0x14},   {"afraid", 0x14}, {"trembl", 0x14},
    {"nod", 0x15},         {"agree", 0x15},      {"idea", 0x16},    {"inspir", 0x16}, {"curious", 0x17},
    {"tilt", 0x17},        {"wonder", 0x17},     {"yawn", 0x19},    {"sleep", 0x19},  {"tired", 0x19},
    {"doz", 0x19},         {"shrug", 0x1b},      {"smirk", 0x1c},   {"wink", 0x1c},   {"mischie", 0x1c},
    {"sneez", 0x1e},       {"achoo", 0x1e},      {"proud", 0x21},   {"pride", 0x21},  {"sheepish", 0x24},
    {"scratch", 0x24},     {"oops", 0x24},       {"facepalm", 0x29}, {"flourish", 0x2a}, {"tada", 0x2a},
    {"daydream", 0x2b},    {"danc", 0x2e},       {"boogie", 0x2e},
};

/// A word is the stem plus at most a short ending ("blush", "blushes", "blushing", "nodded", "giggles")
bool StemMatch(const std::string& word, const char* stem) {
    static const char* const endings[] = {"",    "s",   "es",   "e",   "ed",   "d",   "ing",  "ly",  "y",
                                          "ily", "er",  "ded",  "ding", "ged", "ging", "ped", "ping", "ies",
                                          "ied", "ked", "king", "bing", "bed"};
    static const char* const not_words[] = {"huge", "node", "nodes"}; // a stem plus an ending, but other words
    const std::size_t n = std::strlen(stem);
    if (word.compare(0, n, stem) != 0 ||
        std::any_of(std::begin(not_words), std::end(not_words), [&word](const char* w) { return word == w; })) {
        return false;
    }
    const std::string rest = word.substr(n);
    return std::any_of(std::begin(endings), std::end(endings), [&rest](const char* e) { return rest == e; });
}

/// The emotion for a line's first *action* that names one (0 = none)
u8 EmoteOf(const std::string& line) {
    for (std::size_t at = line.find('*'); at != std::string::npos; at = line.find('*', at + 1)) {
        const std::size_t end = line.find('*', at + 1);
        if (end == std::string::npos) {
            break;
        }
        std::string action = line.substr(at + 1, end - at - 1), word;
        at = end;
        std::vector<std::string> words;
        for (const char ch : action + " ") {
            if (std::isalpha(static_cast<unsigned char>(ch))) {
                word.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
            } else if (!word.empty()) {
                words.push_back(std::move(word));
                word.clear();
            }
        }
        for (const auto& w : EMOTE_WORDS) {
            for (const auto& each : words) {
                if (StemMatch(each, w.stem)) {
                    return w.id;
                }
            }
        }
    }
    return 0;
}

/// EMOTE: the reaction the player's last line asks for (*blushes*), once; 0 = none
s32 EmoteOp() {
    if (!session) {
        return 0;
    }
    std::lock_guard lock{session->m};
    const u8 e = session->emote;
    session->emote = 0;
    if (e) {
        LOG_INFO(Core_ARM11, "chat: {} reacts (emotion {:#x})", session->player_name, e);
    }
    return e;
}

s32 SendText(const std::string& line) {
    if (!session) {
        return 0;
    }
    Session& s = *session;
    std::lock_guard lock{s.m};
    s.pages.clear();
    s.answer.clear();
    if (line.empty()) {
        return 0;
    }
    s.said = line; // remembered with the answer, on the session's thread (HandleLine)
    s.emote = EmoteOf(line); // *blushes*: the player reacts (EMOTE)
    if (!s.alive || !Write(s, line)) {
        Trouble(s, "could not send the line to Claude Code");
        return 1;
    }
    s.waiting = true;
    s.sent_at = std::chrono::steady_clock::now();
    return 1;
}

s32 Send(Ctx* c, u32 line_addr) {
    return SendText(Common::UTF16ToUTF8(ReadU16(c, line_addr, 64)));
}

/// ASK: the frontend's text box for the player's line. 2 = up, 1 = a line was sent (Claude is on it), 0 = cancelled.
s32 AskOp() {
    std::unique_lock lock{ask_m};
    switch (ask_state) {
    case Ask::Idle: {
        if (!ask_fn || !session) {
            LOG_ERROR(Core_ARM11, "chat: no text box to ask with");
            return 0;
        }
        ask_state = Ask::Open;
        const auto fn = ask_fn;
        const std::string who = session->villager_name;
        lock.unlock();
        std::thread([fn, who] { fn(who); }).detach(); // not on the game's fiber: Android's frontend is Java
        return 2;
    }
    case Ask::Open:
        return 2;
    case Ask::Sent: {
        const std::string text = std::move(ask_text);
        ask_state = Ask::Idle;
        lock.unlock();
        return SendText(text) ? 1 : 0;
    }
    case Ask::Cancelled:
    default:
        ask_state = Ask::Idle;
        return 0;
    }
}

/// WAIT: 2 while Claude is still answering, 1 once there is something to show
s32 WaitOp() {
    if (!session) {
        return 1;
    }
    Session& s = *session;
    std::lock_guard lock{s.m};
    if (s.waiting && std::chrono::steady_clock::now() - s.sent_at > std::chrono::seconds(ANSWER_TIMEOUT_S)) {
        Trouble(s, "no answer in time");
    }
    return s.waiting ? 2 : 1;
}

/// GIFT: the item the villager just gave in the answer shown, once (the game puts it in the pockets); 0 = none
s32 GiftOp() {
    if (!session) {
        return 0;
    }
    Session& s = *session;
    std::lock_guard lock{s.m};
    if (!s.gift_ready) {
        return 0;
    }
    s.gift_ready = false;
    LOG_INFO(Core_ARM11, "chat: {} gave {} (item {:04x})", s.villager_name, s.gift_name, s.gift_id);
    return static_cast<s32>(s.gift_id);
}

/// READY: 1 = a chat can start (the frontend has it on; on Windows, Claude Code is installed)
s32 ReadyOp() {
    if (!chat_on) {
        return 0;
    }
#ifdef _WIN32
    if (FindClaude().empty()) {
        LOG_WARNING(Core_ARM11, "chat: claude.exe not found, so holding R is a normal talk");
        return 0;
    }
#endif
    return 1;
}

s32 Poll(Ctx* c, u32 out, u32 cap) {
    if (!session) {
        return -1;
    }
    Session& s = *session;
    std::lock_guard lock{s.m};
    if (s.waiting && std::chrono::steady_clock::now() - s.sent_at > std::chrono::seconds(ANSWER_TIMEOUT_S)) {
        Trouble(s, "no answer in time");
    }
    if (s.pages.empty()) {
        return s.waiting ? 0 : -1;
    }
    const Page p = std::move(s.pages.front());
    s.pages.pop_front();
    const u32 n = std::min<u32>(static_cast<u32>(p.text.size()), cap ? cap - 1 : 0);
    for (u32 i = 0; i < n; i++) {
        mem_w16(c, out + 2 * i, p.text[i]);
    }
    if (cap) {
        mem_w16(c, out + 2 * n, 0);
    }
    return p.mood;
}

void AiBridge(Ctx* c) {
    const s32 op = static_cast<s32>(c->r[0]);
    const u32 a = c->r[1], b = c->r[2], slot = c->r[3];
    s32 ret = -1;
    switch (op) {
    case 0:
        ret = Begin(c, a, b, slot);
        break;
    case 1:
        ret = Send(c, a);
        break;
    case 2:
        ret = Poll(c, a, b);
        break;
    case 3:
        EndChat(c);
        ret = 0;
        break;
    case 4:
        ret = AskOp();
        break;
    case 5:
        ret = WaitOp();
        break;
    case 6:
        ret = ReadyOp();
        break;
    case 7:
        ret = GiftOp();
        break;
    case 8:
        ret = LetterOp(c, a, b);
        break;
    case 9:
        ret = LetterDoneOp(b);
        break;
    case 10:
        ret = ApproachOp(c, a, b, slot != 0);
        break;
    case 11:
        ret = LetterNowOp(c, a, b, slot);
        break;
    case 12:
        ret = EmoteOp();
        break;
    case 13:
        ret = CallbackOp(c, slot);
        break;
    case 14:
        ret = CbPageOp(c, a, b);
        break;
    case 15:
        ret = LetterInOp(c, a, b, slot);
        break;
    default:
        break;
    }
    c->r[0] = static_cast<u32>(ret);
    Return(c);
}

} // namespace

bool InstallVillagerChat() {
    sym_debug_on = Symbol("debug_on");
    // the everyday talks: optional (the chat works without them)
    const bool everyday_on = Hook("0x5f7560", TalkChar, &talk_char_orig) &&
                             Hook("0x602b34", TalkChoice, &talk_choice_orig) &&
                             Hook("0x603d04", TalkReset, &talk_reset_orig);
    LOG_INFO(Core_ARM11, "chat: everyday talks {}", everyday_on ? "on" : "off (this build lacks their hooks)");
    // letters both ways: the reply pass and its two fills (optional too)
    const bool replies_on = Hook("0x5b8840", ReplyPass, &reply_pass_orig) &&
                            Hook("0x5cc07c", ReplyFill1, &reply_fill1_orig) &&
                            Hook("0x5cc210", ReplyFill2, &reply_fill2_orig);
    LOG_INFO(Core_ARM11, "chat: letter replies {}", replies_on ? "on" : "off (this build lacks their hooks)");
    return Hook("ai_bridge", AiBridge);
}

void ResetVillagerChat() { // each game start
    everyday = {};
    Stop(session);
    ReloadLetters(); // the waiting letters of the town this game plays
    LoadCallbacks();
    LoadReplies();
    last_chat = std::chrono::steady_clock::now() - std::chrono::seconds(APPROACH_QUIET_S - 90); // first visit: 90 s on
    std::lock_guard lock{ask_m};
    ask_state = Ask::Idle; // a text box still up answers into nothing
}

void VillagerChatSaved() {
    std::vector<UnsavedLetter> saved;
    {
        std::lock_guard lock{letters_m};
        saved.swap(letters_unsaved);
    }
    if (saved.empty()) {
        return;
    }
    std::thread([saved] {
        for (const UnsavedLetter& u : saved) {
            RemoveLetter(u.file, LetterKey(u.l));
            LogPosted(u.l, u.dir);
        }
    }).detach();
}

} // namespace Native

namespace Core {

void SetRecompChatAsk(std::function<void(const std::string& villager)> ask) {
    std::lock_guard lock{Native::ask_m};
    Native::ask_fn = std::move(ask);
}

void RecompChatAnswered(const std::string& text, bool sent) {
    std::lock_guard lock{Native::ask_m};
    if (Native::ask_state != Native::Ask::Open) {
        return;
    }
    Native::ask_text = text.substr(0, Native::PLAYER_LINE_MAX);
    Native::ask_state = sent && !text.empty() ? Native::Ask::Sent : Native::Ask::Cancelled;
}

void RecompChatOptions(bool letter_replies, bool callbacks) {
    Native::letters_on = letter_replies;
    Native::callbacks_on = callbacks;
}

void RecompChatSetup(bool enabled, const std::string& helper_token) {
    Native::chat_on = enabled;
    std::lock_guard lock{Native::helper_m};
    Native::helper_token = helper_token;
}

void SetRecompChatHelper(std::function<void()> start) {
    std::lock_guard lock{Native::helper_m};
    Native::helper_fn = std::move(start);
}

} // namespace Core
