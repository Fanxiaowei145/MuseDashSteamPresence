// Native Linux controller for Muse Dash Steam Presence (Proton/Wine adaptation).
#include <cctype>
// Runs as a Linux process launched by the Windows MelonLoader mod through
// `start.exe /unix`, and talks to Steam's native linux64/steamclient.so using
// the same private interfaces as the original Windows controller.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

const uint64_t kAppId = 774171;
const char* kGameTitle = "Muse Dash";
const char* kVersion = "0.5.6-linux.1";

long long nowMs()
{
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

std::string base64Encode(const std::string& in)
{
    static const char* table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    int val = 0, valb = -6;
    for (unsigned char c : in) {
        val = (val << 8) + c;
        valb += 8;
        while (valb >= 0) {
            out.push_back(table[(val >> valb) & 0x3F]);
            valb -= 6;
        }
    }
    if (valb > -6) out.push_back(table[((val << 8) >> (valb + 8)) & 0x3F]);
    while (out.size() % 4) out.push_back('=');
    return out;
}

std::string base64Decode(const std::string& in)
{
    static const int8_t T[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1};
    std::string out;
    int val = 0, valb = -8;
    for (unsigned char c : in) {
        int8_t d = T[c];
        if (d < 0) { if (c == '=') break; continue; }
        val = (val << 6) + d;
        valb += 6;
        if (valb >= 0) {
            out.push_back(char((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    return out;
}

std::string trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
    return s.substr(a, b - a);
}

std::string truncateUtf8(const std::string& value, size_t maxBytes)
{
    if (value.size() <= maxBytes) return value;
    size_t len = maxBytes;
    while (len > 0 && (static_cast<unsigned char>(value[len]) & 0xC0) == 0x80) len--;
    return value.substr(0, len);
}

std::string cleanCustom(const std::string& text)
{
    std::string out = text;
    for (char& c : out) if (static_cast<unsigned char>(c) < 0x20) c = ' ';
    return out;
}

std::string normalizeText(const std::string& value)
{
    // The in-game plugin already applies PublicationPolicy.Normalize. Keep a
    // light fallback here for requests written by older plugin builds.
    std::string out;
    size_t i = 0;
    while (i < value.size()) {
        if (value[i] == '<') {
            size_t e = value.find('>', i + 1);
            if (e != std::string::npos) { i = e + 1; continue; }
        }
        out.push_back(value[i++]);
    }
    std::string collapsed;
    bool inSpace = false;
    for (unsigned char c : out) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!inSpace) collapsed.push_back(' ');
            inSpace = true;
        } else {
            collapsed.push_back((char)c);
            inSpace = false;
        }
    }
    return trim(collapsed);
}

struct Settings
{
    bool showIdle = false;
    std::string idleText = "选歌中……";
    bool showSong = true;
    bool showAuthor = false;
    std::string separator = "_";

    std::string fingerprint() const
    {
        return std::string(showIdle ? "1" : "0") + "|" + base64Encode(idleText) + "|" +
            (showSong ? "1" : "0") + "|" + (showAuthor ? "1" : "0") + "|" + base64Encode(separator);
    }
};

std::string decodeXml(const std::string& text)
{
    std::string out;
    for (size_t i = 0; i < text.size();) {
        if (text[i] != '&') { out.push_back(text[i++]); continue; }
        size_t semi = text.find(';', i + 1);
        if (semi == std::string::npos) { out.push_back(text[i++]); continue; }
        std::string ent = text.substr(i + 1, semi - i - 1);
        if (ent == "amp") out += '&';
        else if (ent == "lt") out += '<';
        else if (ent == "gt") out += '>';
        else if (ent == "quot") out += '"';
        else if (ent == "apos") out += '\'';
        else if (!ent.empty() && ent[0] == '#') {
            unsigned long cp = 0;
            try {
                cp = (ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X'))
                    ? std::stoul(ent.substr(2), nullptr, 16) : std::stoul(ent.substr(1));
            } catch (...) { cp = 0; }
            if (cp && cp <= 0x10FFFF) {
                if (cp < 0x80) out.push_back((char)cp);
                else if (cp < 0x800) {
                    out.push_back((char)(0xC0 | (cp >> 6)));
                    out.push_back((char)(0x80 | (cp & 0x3F)));
                } else if (cp < 0x10000) {
                    out.push_back((char)(0xE0 | (cp >> 12)));
                    out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                    out.push_back((char)(0x80 | (cp & 0x3F)));
                } else {
                    out.push_back((char)(0xF0 | (cp >> 18)));
                    out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
                    out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                    out.push_back((char)(0x80 | (cp & 0x3F)));
                }
            }
        } else out += '&' + ent + ';';
        i = semi + 1;
    }
    return out;
}

bool readTag(const std::string& xml, const std::string& tag, std::string& value)
{
    std::string open = "<" + tag + ">";
    std::string close = "</" + tag + ">";
    size_t a = xml.find(open);
    if (a == std::string::npos) return false;
    a += open.size();
    size_t b = xml.find(close, a);
    if (b == std::string::npos) return false;
    value = decodeXml(xml.substr(a, b - a));
    return true;
}

bool parseBool(const std::string& s, bool fallback, bool& out)
{
    std::string v = trim(s);
    std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c){ return (char)std::tolower(c); });
    if (v == "true" || v == "1") { out = true; return true; }
    if (v == "false" || v == "0") { out = false; return true; }
    out = fallback; return false;
}

bool loadSettings(const std::string& path, Settings& out, std::string& error)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) { out = Settings(); return true; }
    std::ostringstream ss; ss << f.rdbuf();
    std::string xml = ss.str();
    if (xml.size() > 32768) { error = "配置文件过大。"; return false; }
    if (xml.find("<MuseDashPresence") == std::string::npos ||
        xml.find("version=\"1\"") == std::string::npos) {
        error = "无法识别的配置格式。"; return false;
    }
    Settings s;
    std::string v;
    if (readTag(xml, "ShowIdle", v) && !parseBool(v, s.showIdle, s.showIdle)) { error = "无法解析 ShowIdle"; return false; }
    if (readTag(xml, "IdleText", v)) s.idleText = v;
    if (readTag(xml, "ShowSong", v) && !parseBool(v, s.showSong, s.showSong)) { error = "无法解析 ShowSong"; return false; }
    if (readTag(xml, "ShowAuthor", v) && !parseBool(v, s.showAuthor, s.showAuthor)) { error = "无法解析 ShowAuthor"; return false; }
    if (readTag(xml, "Separator", v)) s.separator = v;
    if (s.idleText.size() > 512 || s.separator.size() > 32) { error = "配置文本过长。"; return false; }
    out = s;
    return true;
}

std::string idleTitle(const Settings& s)
{
    std::string text = trim(cleanCustom(s.idleText));
    if (s.showIdle && !text.empty()) return truncateUtf8(std::string(kGameTitle) + " : " + text, 240);
    return kGameTitle;
}

std::string songTitle(const std::string& rawSong, const std::string& rawAuthor, const Settings& s)
{
    std::string song = s.showSong ? normalizeText(rawSong) : "";
    std::string author = s.showAuthor ? normalizeText(rawAuthor) : "";
    if (song.empty() && author.empty()) return kGameTitle;
    if (song.empty()) return truncateUtf8(std::string(kGameTitle) + " : " + author, 240);
    std::string basic = std::string(kGameTitle) + " : " + song;
    std::string sep = cleanCustom(s.separator);
    std::string value = truncateUtf8(basic + (author.empty() ? "" : sep + author), 240);
    if (!author.empty() && !sep.empty() && value.size() > basic.size() &&
        value.size() <= basic.size() + sep.size())
        return truncateUtf8(basic, 240);
    return value;
}

struct PublicationPolicy
{
    std::string displayedSong;
    long long lastPublicationMs = 0;
    bool hasPublication = false;
    bool isPlaying = false;

    bool eligibleAtSongStart(const std::string& song, long long now) const
    {
        std::string s = normalizeText(song);
        if (s.empty()) return false;
        if (!hasPublication) return true;
        std::string left = s, right = displayedSong;
        std::transform(left.begin(), left.end(), left.begin(), [](unsigned char c){ return (char)std::tolower(c); });
        std::transform(right.begin(), right.end(), right.begin(), [](unsigned char c){ return (char)std::tolower(c); });
        if (isPlaying && left == right) return false;
        return now >= lastPublicationMs;
    }
    void commitSuccessful(const std::string& song, long long now)
    {
        displayedSong = normalizeText(song);
        lastPublicationMs = now;
        hasPublication = true;
        isPlaying = true;
    }
    bool eligibleForSelection(long long now) const
    {
        return !hasPublication || (isPlaying && now >= lastPublicationMs);
    }
    void commitSelection(long long now)
    {
        displayedSong.clear();
        lastPublicationMs = now;
        hasPublication = true;
        isPlaying = false;
    }
    void invalidate() { hasPublication = false; }
};

std::string readFile(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return "";
    std::ostringstream ss; ss << f.rdbuf();
    return ss.str();
}

std::vector<std::string> splitLines(const std::string& text)
{
    std::vector<std::string> out;
    std::string cur;
    for (char c : text) {
        if (c == '\n') { if (!cur.empty() && cur.back() == '\r') cur.pop_back(); out.push_back(cur); cur.clear(); }
        else cur.push_back(c);
    }
    if (!cur.empty()) { if (cur.back() == '\r') cur.pop_back(); out.push_back(cur); }
    return out;
}

void atomicWrite(const std::string& path, const std::string& contents)
{
    std::string temp = path + ".tmp";
    {
        std::ofstream f(temp, std::ios::binary | std::ios::trunc);
        f.write(contents.data(), (std::streamsize)contents.size());
        f.close();
    }
    if (rename(temp.c_str(), path.c_str()) != 0) {
        ::remove(path.c_str());
        rename(temp.c_str(), path.c_str());
    }
}

class Logger
{
public:
    std::string path;
    void init(const std::string& p) { path = p; }
    void log(const std::string& text)
    {
        try {
            std::time_t t = std::time(nullptr);
            std::tm tmv{};
            localtime_r(&t, &tmv);
            char stamp[32];
            std::strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &tmv);
            std::ofstream f(path, std::ios::binary | std::ios::app);
            f << stamp << " " << text << "\n";
        } catch (...) {}
    }
};

std::string readLink(const std::string& path)
{
    char buf[4096];
    ssize_t n = readlink(path.c_str(), buf, sizeof(buf) - 1);
    if (n < 0) return "";
    buf[n] = 0;
    return std::string(buf);
}

std::string canonical(const std::string& path)
{
    char buf[4096];
    if (!realpath(path.c_str(), buf)) return path;
    return std::string(buf);
}

int findGamePid(const std::string& gameRoot)
{
    DIR* d = opendir("/proc");
    if (!d) return 0;
    std::string wanted = canonical(gameRoot);
    int fallback = 0;
    struct dirent* ent;
    while ((ent = readdir(d)) != nullptr) {
        if (ent->d_name[0] < '0' || ent->d_name[0] > '9') continue;
        int pid = atoi(ent->d_name);
        std::string base = std::string("/proc/") + ent->d_name;
        std::string comm = trim(readFile(base + "/comm"));
        bool exact = (comm == "MuseDash.exe" || comm == "musedash.exe");
        if (!exact) continue;
        std::string cwd = readLink(base + "/cwd");
        if (!cwd.empty() && canonical(cwd) == wanted) { fallback = pid; break; }
        if (fallback == 0) fallback = pid;
    }
    closedir(d);
    return fallback;
}

// ---------------------------------------------------------------------------
// Native Linux Steam client bridge (linux64/steamclient.so)

typedef void* (*CreateInterfaceFn)(const char*, void*);
typedef bool (*BGetCallbackFn)(int, void*);
typedef void (*FreeLastCallbackFn)(int);

class LinuxSteam
{
public:
    void* library = nullptr;
    void* client = nullptr;
    void* engine = nullptr;
    void* shared = nullptr;
    void* friends = nullptr;
    int pipe = 0;
    int user = 0;
    uint32_t connection = 0;
    uint64_t steamid = 0;
    BGetCallbackFn getCallback = nullptr;
    FreeLastCallbackFn freeCallback = nullptr;

    static void** vtable(void* obj) { return *reinterpret_cast<void***>(obj); }
    template <typename T> T fn(void* obj, int slot) { return reinterpret_cast<T>(vtable(obj)[slot]); }

    bool initialize(std::string& error)
    {
        std::string steamRoot = steamRootDir();
        if (steamRoot.empty()) { error = "Steam path not found."; return false; }
        std::string dll = steamRoot + "/linux64/steamclient.so";
        if (access(dll.c_str(), R_OK) != 0) { error = "Native steamclient.so not found: " + dll; return false; }
        library = dlopen(dll.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!library) { error = std::string("Cannot load native Steam runtime: ") + dlerror(); return false; }
        auto create = reinterpret_cast<CreateInterfaceFn>(dlsym(library, "CreateInterface"));
        getCallback = reinterpret_cast<BGetCallbackFn>(dlsym(library, "Steam_BGetCallback"));
        freeCallback = reinterpret_cast<FreeLastCallbackFn>(dlsym(library, "Steam_FreeLastCallback"));
        if (!create || !getCallback || !freeCallback) { error = "Steam runtime exports unavailable."; cleanup(); return false; }
        client = create("SteamClient020", nullptr);
        engine = create("CLIENTENGINE_INTERFACE_VERSION005", nullptr);
        if (!client || !engine) { error = "Steam interface unavailable."; cleanup(); return false; }

        typedef int (*CreatePipeFn)(void*);
        typedef int (*ConnectUserFn)(void*, int);
        pipe = fn<CreatePipeFn>(client, 0)(client);
        user = pipe ? fn<ConnectUserFn>(client, 2)(client, pipe) : 0;
        if (!pipe || !user) { error = "Steam must be running and signed in."; cleanup(); return false; }

        typedef void* (*GetInterfaceFn)(void*, int, int);
        friends = fn<GetInterfaceFn>(engine, 13)(engine, user, pipe);
        shared = fn<GetInterfaceFn>(engine, 69)(engine, user, pipe);
        if (!friends || !shared) { error = "Steam interfaces unavailable."; cleanup(); return false; }

        steamid = readSteamId(steamRoot);
        if (!steamid) { error = "Steam account is not signed in."; cleanup(); return false; }

        typedef uint32_t (*AllocateSharedFn)(void*);
        connection = fn<AllocateSharedFn>(shared, 0)(shared);
        if (!connection) { error = "Shared connection allocation failed."; cleanup(); return false; }
        pumpCallbacks();
        return true;
    }

    uint64_t readCurrentGameId()
    {
        if (!friends) return 0;
        typedef bool (*GetPlayedFn)(void*, uint64_t, void*);
        unsigned char info[24] = {};
        if (!fn<GetPlayedFn>(friends, 23)(friends, steamid, info)) return 0;
        uint64_t value = 0;
        memcpy(&value, info, sizeof(value));
        return value;
    }

    std::string readCurrentTitle()
    {
        if (!friends) return "";
        typedef const char* (*GetExtraFn)(void*, uint64_t);
        const char* value = fn<GetExtraFn>(friends, 24)(friends, steamid);
        if (!value) return "";
        size_t count = 0;
        while (count < 4096 && value[count] != 0) count++;
        return std::string(value, count);
    }

    bool trySend(const std::string& title, uint32_t gamePid)
    {
        uint64_t current = readCurrentGameId();
        if (current != 0 && current != kAppId) return false;
        std::vector<unsigned char> packet = createPacket(title, gamePid);
        if (packet.empty()) return false;
        typedef int (*SendMessageFn)(void*, uint32_t, const void*, uint32_t);
        return fn<SendMessageFn>(shared, 2)(shared, connection, packet.data(), (uint32_t)packet.size()) != 0;
    }

    void pumpCallbacks()
    {
        if (!pipe || !getCallback || !freeCallback) return;
        unsigned char buffer[32] = {};
        for (int count = 0; count < 1024 && getCallback(pipe, buffer); count++) freeCallback(pipe);
    }

    void cleanup()
    {
        if (shared && connection) {
            typedef void (*ReleaseSharedFn)(void*, uint32_t);
            fn<ReleaseSharedFn>(shared, 1)(shared, connection);
            connection = 0;
        }
        if (client && pipe) {
            if (user) {
                typedef void (*ReleaseUserFn)(void*, int, int);
                fn<ReleaseUserFn>(client, 4)(client, pipe, user);
                user = 0;
            }
            typedef int (*ReleasePipeFn)(void*, int);
            fn<ReleasePipeFn>(client, 1)(client, pipe);
            pipe = 0;
        }
        friends = nullptr;
        shared = nullptr;
        engine = nullptr;
        client = nullptr;
        if (library) { dlclose(library); library = nullptr; }
    }

private:
    static std::string steamRootDir()
    {
        const char* env = getenv("STEAM_COMPAT_CLIENT_INSTALL_PATH");
        if (env && *env && access((std::string(env) + "/linux64/steamclient.so").c_str(), R_OK) == 0) return env;
        const char* home = getenv("HOME");
        if (home) {
            std::string a = std::string(home) + "/.local/share/Steam";
            if (access((a + "/linux64/steamclient.so").c_str(), R_OK) == 0) return a;
            std::string b = std::string(home) + "/.steam/steam";
            if (access((b + "/linux64/steamclient.so").c_str(), R_OK) == 0) return b;
        }
        return "";
    }

    static uint64_t readSteamId(const std::string& steamRoot)
    {
        std::string text = readFile(steamRoot + "/config/loginusers.vdf");
        if (text.empty()) return 0;
        uint64_t first = 0, best = 0;
        long long bestStamp = -1;
        size_t pos = 0;
        while (pos < text.size()) {
            size_t quote = text.find('"', pos);
            if (quote == std::string::npos) break;
            size_t end = text.find('"', quote + 1);
            if (end == std::string::npos) break;
            std::string key = text.substr(quote + 1, end - quote - 1);
            pos = end + 1;
            if (key.size() != 17 || key.find_first_not_of("0123456789") != std::string::npos ||
                key.compare(0, 5, "76561") != 0) continue;
            uint64_t id = std::strtoull(key.c_str(), nullptr, 10);
            if (!first) first = id;
            size_t brace = text.find('{', pos);
            if (brace == std::string::npos) continue;
            int depth = 0; size_t scan = brace; size_t blockEnd = text.size();
            while (scan < text.size()) {
                if (text[scan] == '{') depth++;
                else if (text[scan] == '}') { depth--; if (depth == 0) { blockEnd = scan; break; } }
                scan++;
            }
            std::string block = text.substr(brace, blockEnd - brace);
            bool autoLogin = block.find("\"AutoLogin\"") != std::string::npos &&
                block.find("\"1\"", block.find("\"AutoLogin\"")) != std::string::npos;
            long long stamp = 0;
            size_t ts = block.find("\"timestamp\"");
            if (ts != std::string::npos) {
                size_t q1 = block.find('"', ts + 11);
                size_t q2 = q1 == std::string::npos ? std::string::npos : block.find('"', q1 + 1);
                if (q2 != std::string::npos) stamp = std::atoll(block.substr(q1 + 1, q2 - q1 - 1).c_str());
            }
            if (autoLogin && stamp >= bestStamp && best == 0) { best = id; bestStamp = stamp; }
            else if (autoLogin && stamp > bestStamp) { best = id; bestStamp = stamp; }
            else if (best == 0 && stamp > bestStamp) { bestStamp = stamp; }
        }
        return best ? best : first;
    }

    static void varint(std::vector<unsigned char>& out, uint32_t value)
    {
        while (value > 127) { out.push_back((unsigned char)((value & 127) | 128)); value >>= 7; }
        out.push_back((unsigned char)value);
    }

    static std::vector<unsigned char> createPacket(const std::string& title, uint32_t gamePid)
    {
        if (trim(title).empty() || gamePid == 0 || title.size() > 240) return {};
        std::vector<unsigned char> game;
        game.push_back(0x11);
        for (int i = 0; i < 8; i++) game.push_back((unsigned char)((kAppId >> (8 * i)) & 0xFF));
        game.push_back(0x3a);
        varint(game, (uint32_t)title.size());
        game.insert(game.end(), title.begin(), title.end());
        game.push_back(0x48);
        varint(game, gamePid);

        std::vector<unsigned char> packet;
        uint32_t envelope = 5410u | 0x80000000u;
        for (int i = 0; i < 4; i++) packet.push_back((unsigned char)((envelope >> (8 * i)) & 0xFF));
        for (int i = 0; i < 4; i++) packet.push_back(0);
        packet.push_back(0x0a);
        varint(packet, (uint32_t)game.size());
        packet.insert(packet.end(), game.begin(), game.end());
        return packet;
    }
};

bool fileExists(const std::string& path)
{
    struct stat st{};
    return stat(path.c_str(), &st) == 0;
}

void writeLedger(const std::string& stem, const PublicationPolicy& policy, long long attempt,
    const std::string& delivery, const std::string& author, const std::string& title,
    const std::string& fingerprint)
{
    atomicWrite(stem + ".ledger",
        std::to_string(attempt) + "\n" +
        std::to_string(policy.lastPublicationMs) + "\n" +
        base64Encode(policy.displayedSong) + "\n" +
        (policy.isPlaying ? "playing" : "selecting") + "\n" +
        delivery + "\n" +
        base64Encode(author) + "\n" +
        base64Encode(title) + "\n" +
        fingerprint);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 4) return 0;
    std::string session = argv[3];
    // Validate session token format (32 hex chars).
    if (session.size() != 32 || session.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return 0;
    for (char& c : session) c = (char)std::tolower(c);

    std::string exePath = readLink("/proc/self/exe");
    if (exePath.empty()) return 0;
    size_t slash = exePath.find_last_of('/');
    std::string root = slash == std::string::npos ? "." : exePath.substr(0, slash);
    // <game>/UserData/MuseDashSteamPresence/PresenceController
    std::string gameRoot = root;
    for (int i = 0; i < 2; i++) {
        size_t p = gameRoot.find_last_of('/');
        if (p == std::string::npos) break;
        gameRoot = gameRoot.substr(0, p);
    }
    std::string stateDir = root + "/state";
    mkdir(stateDir.c_str(), 0755);
    std::string stem = stateDir + "/" + session;

    int lockFd = open((stem + ".lock").c_str(), O_CREAT | O_RDWR, 0644);
    if (lockFd < 0 || flock(lockFd, LOCK_EX | LOCK_NB) != 0) {
        if (lockFd >= 0) close(lockFd);
        return 0;
    }

    Logger log;
    log.init(stem + ".log");
    int gamePid = findGamePid(gameRoot);
    if (!gamePid) {
        log.log("Stopped: Muse Dash process not found under " + gameRoot);
        close(lockFd);
        return 0;
    }
    atomicWrite(stem + ".controller", "linux\n" + std::to_string(getpid()) + "\n" + std::to_string(gamePid));
    log.log(std::string("Controller ") + kVersion + " started; native Steam transport on Linux/Proton.");

    PublicationPolicy policy;
    long long lastAttempt = -1;
    std::string lastEvent, pendingTitle;
    long long pendingUntil = 0, nextCacheCheck = 0;
    bool wantedSelecting = false;
    Settings settings;
    std::string configPath = root + "/settings.xml";
    std::string configError;
    if (!loadSettings(configPath, settings, configError)) {
        log.log("Settings unavailable; using defaults: " + configError);
        settings = Settings();
    }
    std::string fingerprint = settings.fingerprint(), savedFingerprint = fingerprint;
    long long nextSettingsCheck = 0;
    std::string currentSong, currentAuthor, lastTitle;
    bool hasState = false;
    {
        std::string ledger = readFile(stem + ".ledger");
        auto lines = splitLines(ledger);
        if (lines.size() >= 2) {
            try {
                lastAttempt = std::stoll(lines[0]);
                long long committed = std::stoll(lines[1]);
                if (lines.size() > 3 && lines[3] == "selecting") policy.commitSelection(committed);
                else if (lines.size() > 2 && !lines[2].empty()) policy.commitSuccessful(base64Decode(lines[2]), committed);
                if (lines.size() > 4 && lines[4] == "uncertain") policy.invalidate();
                currentSong = policy.displayedSong;
                currentAuthor = lines.size() > 5 ? base64Decode(lines[5]) : "";
                hasState = policy.hasPublication;
                wantedSelecting = !policy.isPlaying;
                if (lines.size() > 6) lastTitle = base64Decode(lines[6]);
                else lastTitle = wantedSelecting ? idleTitle(settings) : songTitle(currentSong, currentAuthor, settings);
                if (lines.size() > 7) savedFingerprint = lines[7];
            } catch (...) {
                policy = PublicationPolicy();
                lastAttempt = -1; hasState = false; wantedSelecting = false;
            }
        }
    }
    bool sawPlaying = policy.hasPublication && policy.isPlaying;
    long long bootUntil = nowMs() + 60000;
    int bootRepairs = 0;
    bool refreshSettings = savedFingerprint != fingerprint;

    LinuxSteam steam;
    bool steamReady = false;
    long long nextSteamAttempt = 0;

    while (true) {
        if (!fileExists("/proc/" + std::to_string(gamePid))) break;
        if (fileExists(stem + ".stop")) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        long long now = nowMs();
        if (now >= nextSettingsCheck) {
            nextSettingsCheck = now + 500;
            Settings updated;
            std::string err;
            if (loadSettings(configPath, updated, err)) {
                std::string newFp = updated.fingerprint();
                if (newFp != fingerprint) {
                    settings = updated; fingerprint = newFp; refreshSettings = true;
                    log.log("Settings reloaded.");
                }
            }
        }
        if (steamReady) {
            steam.pumpCallbacks();
            bool bootSync = !sawPlaying && wantedSelecting && now < bootUntil;
            if ((!pendingTitle.empty() || bootSync) && now >= nextCacheCheck) {
                nextCacheCheck = now + 400;
                uint64_t app = steam.readCurrentGameId();
                std::string cached = steam.readCurrentTitle();
                if (!pendingTitle.empty() && app == kAppId && cached == pendingTitle) {
                    atomicWrite(stem + ".status", "published\n" + pendingTitle);
                    log.log("Confirmed real Steam AppID 774171: " + pendingTitle);
                    pendingTitle.clear();
                } else if (!pendingTitle.empty() && now >= pendingUntil) {
                    log.log("Submitted state not fully reflected in local cache; state transitions remain enabled. Cached=" + cached);
                    atomicWrite(stem + ".status", "sent-unconfirmed\n" + pendingTitle);
                    pendingTitle.clear();
                }
                if (bootSync && bootRepairs < 5 && now - lastAttempt >= 1000 && app == kAppId &&
                    (cached.empty() || cached == "Muse Dash" || cached == "MuseDash")) {
                    bootRepairs++; lastAttempt = now;
                    std::string idle = idleTitle(settings);
                    if (steam.trySend(idle, (uint32_t)gamePid)) {
                        pendingTitle = idle; pendingUntil = now + 6000;
                        log.log("Restored selecting after Steam's plain-name startup override.");
                    }
                }
            }
        }
        bool stateEvent = false;
        long long eventTime = policy.lastPublicationMs;
        auto request = splitLines(readFile(stem + ".request"));
        if (request.size() >= 3 && request[0] != lastEvent) {
            lastEvent = request[0];
            try {
                std::string song = normalizeText(base64Decode(request[2]));
                std::string author = request.size() > 3 ? base64Decode(request[3]) : "";
                std::string mode = request.size() > 4 ? request[4] : "playing";
                std::stoll(request[1]); // validate timestamp field
                // Use the controller's own monotonic clock for event ordering:
                // Windows/Wine Environment.TickCount64 and native CLOCK_MONOTONIC
                // have different epochs, and file requests are delivered live.
                long long normalizedRequest = now;
                if (mode == "selecting" || (mode == "playing" && !song.empty())) {
                    bool selecting = mode == "selecting";
                    if (!selecting) sawPlaying = true;
                    bool eligible = selecting ? policy.eligibleForSelection(normalizedRequest)
                        : policy.eligibleAtSongStart(song, normalizedRequest);
                    if (normalizedRequest < policy.lastPublicationMs) eligible = false;
                    std::string rendered = selecting ? idleTitle(settings) : songTitle(song, author, settings);
                    stateEvent = eligible || rendered != lastTitle;
                    wantedSelecting = selecting; currentSong = song; currentAuthor = author;
                    hasState = true; eventTime = normalizedRequest;
                }
            } catch (...) { log.log("Ignored invalid state request."); }
        }
        if (!hasState || (!stateEvent && !refreshSettings)) continue;
        refreshSettings = false;
        std::string title = wantedSelecting ? idleTitle(settings) : songTitle(currentSong, currentAuthor, settings);
        if (title == lastTitle && policy.hasPublication) {
            if (wantedSelecting) policy.commitSelection(eventTime);
            else policy.commitSuccessful(currentSong, eventTime);
            writeLedger(stem, policy, lastAttempt, "submitted", currentAuthor, lastTitle, fingerprint);
            continue;
        }
        if (!steamReady && now >= nextSteamAttempt) {
            std::string error;
            if (steam.initialize(error)) {
                steamReady = true;
                log.log("Presence locator: native Linux steamclient.so interfaces ready.");
            } else {
                log.log("Steam connection failed: " + error);
                nextSteamAttempt = now + 2000;
                lastTitle = ""; // retry next state/settings tick
                refreshSettings = true;
                continue;
            }
        }
        if (!steamReady) continue;
        lastAttempt = now;
        writeLedger(stem, policy, lastAttempt, "uncertain", currentAuthor, lastTitle, fingerprint);
        if (steam.trySend(title, (uint32_t)gamePid)) {
            if (wantedSelecting) policy.commitSelection(eventTime);
            else policy.commitSuccessful(currentSong, eventTime);
            lastTitle = title;
            writeLedger(stem, policy, lastAttempt, "submitted", currentAuthor, lastTitle, fingerprint);
            atomicWrite(stem + ".status", "sent\n" + title);
            pendingTitle = title; pendingUntil = now + 6000; nextCacheCheck = now;
            log.log("Submitted real Steam AppID 774171: " + title);
        } else {
            policy.invalidate();
            writeLedger(stem, policy, lastAttempt, "uncertain", currentAuthor, lastTitle, fingerprint);
            pendingTitle.clear();
            atomicWrite(stem + ".status", "send-failed\n" + title);
            log.log("Steam did not accept state; later transitions will still be sent.");
        }
    }
    steam.cleanup();
    log.log("Controller stopped; original game remains tracked by Steam.");
    ::remove((stem + ".controller").c_str());
    close(lockFd);
    return 0;
}
