/*
 * OveredV Externalized UI String Table & Live Language Selector (#48, #49)
 */

#include "acv_i18n.h"
#include "acv_cjk_font.h"

#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>

namespace acv {
namespace {

constexpr I18nEntry kI18nTable[] = {
#define ACV_I18N_ENTRY(key, en, zh) { key, en, zh },
#include "acv_i18n_table.inc"
#undef ACV_I18N_ENTRY
    /* Explicit fallback-verification sentinel entry (English-only -> falls back to English in zh-CN). */
    { "internal.fallback.sentinel", "OVEREDV", nullptr },
};

constexpr size_t kI18nCount = sizeof(kI18nTable) / sizeof(kI18nTable[0]);
constexpr size_t kHashCap   = 4096; /* > 2x kI18nCount power-of-two open-addressed table */

struct I18nIndex {
    int by_key[kHashCap];
    int by_en[kHashCap];
};

std::once_flag   g_i18n_once;
I18nIndex        g_i18n_idx;
std::atomic<int> g_ui_locale{ static_cast<int>(UiLocale::En) };

uint32_t fnv1a_str(const char* s)
{
    uint32_t h = 2166136261u;
    if (!s) return h;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
        h ^= static_cast<uint32_t>(*p);
        h *= 16777619u;
    }
    return h;
}

void ensure_i18n_index()
{
    std::call_once(g_i18n_once, []() {
        for (size_t i = 0; i < kHashCap; ++i) {
            g_i18n_idx.by_key[i] = -1;
            g_i18n_idx.by_en[i]  = -1;
        }
        for (size_t i = 0; i < kI18nCount; ++i) {
            uint32_t hk = fnv1a_str(kI18nTable[i].key) & (kHashCap - 1u);
            while (g_i18n_idx.by_key[hk] != -1) hk = (hk + 1u) & (kHashCap - 1u);
            g_i18n_idx.by_key[hk] = static_cast<int>(i);

            uint32_t he = fnv1a_str(kI18nTable[i].en) & (kHashCap - 1u);
            while (g_i18n_idx.by_en[he] != -1) {
                if (std::strcmp(kI18nTable[g_i18n_idx.by_en[he]].en, kI18nTable[i].en) == 0) {
                    break;
                }
                he = (he + 1u) & (kHashCap - 1u);
            }
            if (g_i18n_idx.by_en[he] == -1) {
                g_i18n_idx.by_en[he] = static_cast<int>(i);
            }
        }
    });
}

int find_by_key(const char* key)
{
    if (!key || !*key) return -1;
    ensure_i18n_index();
    uint32_t h = fnv1a_str(key) & (kHashCap - 1u);
    for (size_t step = 0; step < kHashCap; ++step) {
        const int idx = g_i18n_idx.by_key[h];
        if (idx == -1) return -1;
        if (std::strcmp(kI18nTable[idx].key, key) == 0) return idx;
        h = (h + 1u) & (kHashCap - 1u);
    }
    return -1;
}

int find_by_en(const char* en)
{
    if (!en || !*en) return -1;
    ensure_i18n_index();
    uint32_t h = fnv1a_str(en) & (kHashCap - 1u);
    for (size_t step = 0; step < kHashCap; ++step) {
        const int idx = g_i18n_idx.by_en[h];
        if (idx == -1) return -1;
        if (std::strcmp(kI18nTable[idx].en, en) == 0) return idx;
        h = (h + 1u) & (kHashCap - 1u);
    }
    return -1;
}

const char* put_dyn_ring(const std::string& s)
{
    thread_local char     s_ring[64][512];
    thread_local unsigned s_slot = 0;
    char* dst = s_ring[s_slot++ & 63u];
    const std::string safe = utf8_truncate_bytes(s, sizeof(s_ring[0]) - 1u);
    std::memcpy(dst, safe.data(), safe.size());
    dst[safe.size()] = '\0';
    return dst;
}

bool starts_with(std::string_view s, std::string_view pfx)
{
    return s.size() >= pfx.size() && s.substr(0, pfx.size()) == pfx;
}

bool ends_with(std::string_view s, std::string_view sfx)
{
    return s.size() >= sfx.size() && s.substr(s.size() - sfx.size()) == sfx;
}

void replace_all(std::string& s, std::string_view from, std::string_view to)
{
    if (from.empty()) return;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
}

/* Translate runtime-formatted dynamic status/telemetry strings into zh-CN without
 * modifying printf format specifiers or user-entered paths/callsigns. */
const char* translate_dynamic_zh(const char* text)
{
    const std::string_view sv(text);

    /* "N blocks" (Audio Buffer Lag) */
    if (ends_with(sv, " blocks") && sv.size() <= 16u && std::isdigit(static_cast<unsigned char>(sv[0]))) {
        return put_dyn_ring(std::string(sv.substr(0, sv.size() - 7u)) + " 块");
    }
    /* "N save profile(s)" */
    if ((ends_with(sv, " save profile") || ends_with(sv, " save profiles")) &&
        std::isdigit(static_cast<unsigned char>(sv[0]))) {
        const size_t sp = sv.find(' ');
        return put_dyn_ring("共 " + std::string(sv.substr(0, sp)) + " 个存档档案");
    }
    /* Controls quick-reference summary rows */
    if (sv.find(":Move   Mouse") != std::string_view::npos) {
        std::string out(sv);
        replace_all(out, ":Move", ":移动");
        replace_all(out, "Mouse(Click/F2):Aim", "鼠标(点击/F2):瞄准");
        replace_all(out, ":Arms", ":左右武器");
        replace_all(out, ":Boost/Shldr", ":推进/肩武");
        replace_all(out, ":Jump/OK", ":跳跃/确认");
        return put_dyn_ring(out);
    }
    if (sv.find(":HiBoost   ") != std::string_view::npos) {
        std::string out(sv);
        replace_all(out, ":HiBoost", ":高速推进");
        replace_all(out, ":Scan/Back", ":扫描/返回");
        replace_all(out, ":Bay", ":切换武器");
        replace_all(out, ":Glide", ":滑翔推进");
        replace_all(out, ":Recon", ":侦察机");
        replace_all(out, ":View", ":视图");
        replace_all(out, ":Guide", ":菜单");
        return put_dyn_ring(out);
    }
    if (starts_with(sv, "KB+M Scheme: ")) {
        std::string out(sv);
        replace_all(out, "KB+M Scheme: ", "键鼠方案: ");
        replace_all(out, "[PRESET] ", "[预设] ");
        replace_all(out, "KB+M layouts expect ACV in-game Control Type A.", "键鼠映射需配合游戏内按键配置 Type A 使用。");
        return put_dyn_ring(out);
    }
    /* Inline Build, Schema & Cache Health Inspector rows (#46) */
    if (ends_with(sv, "  //  PLAY MODES") || ends_with(sv, " // PLAY MODES")) {
        std::string out(sv);
        replace_all(out, "PLAY MODES", "游玩模式");
        return put_dyn_ring(out);
    }
    if (ends_with(sv, "  //  PATCH NOTES") || ends_with(sv, " // PATCH NOTES")) {
        std::string out(sv);
        replace_all(out, "PATCH NOTES", "版本更新摘要");
        return put_dyn_ring(out);
    }
    if (starts_with(sv, "INDEPENDENT  -  slot ") || starts_with(sv, "INDEPENDENT - slot ")) {
        std::string out(sv);
        replace_all(out, "INDEPENDENT", "独立模式");
        replace_all(out, "slot ", "槽位 ");
        replace_all(out, "Offline Solo", "离线单机");
        replace_all(out, "Public Relay", "公共中继");
        replace_all(out, "Custom / LAN", "自定义 / 局域网");
        return put_dyn_ring(out);
    }
    if (starts_with(sv, "Elasticity: ")) {
        std::string out = "弹性半径: " + std::string(sv.substr(12u));
        replace_all(out, "Balanced", "均衡");
        replace_all(out, "Tight", "紧致");
        replace_all(out, "Elastic", "弹性");
        return put_dyn_ring(out);
    }
    if (starts_with(sv, "Deadzone:   ")) {
        std::string out = "死区补偿: " + std::string(sv.substr(12u));
        replace_all(out, "(soft-axial)", "(软轴向)");
        return put_dyn_ring(out);
    }
    if (starts_with(sv, "Aim Curve:  ")) {
        std::string out = "响应曲线: " + std::string(sv.substr(12u));
        replace_all(out, "Balanced", "均衡");
        replace_all(out, "Snappy", "灵敏");
        replace_all(out, "Linear", "线性");
        return put_dyn_ring(out);
    }
    if (starts_with(sv, "Optics:     ")) {
        std::string out = "光学准星: " + std::string(sv.substr(12u));
        replace_all(out, "FCS Box", "FCS 方框");
        replace_all(out, "Crosshair", "十字准星");
        replace_all(out, "Cyan", "青色");
        replace_all(out, "Blue", "蓝色");
        replace_all(out, "Green", "绿色");
        replace_all(out, "Orange", "橙色");
        replace_all(out, "White", "白色");
        replace_all(out, "| Zoom ", "| 开镜 ");
        return put_dyn_ring(out);
    }
    if (starts_with(sv, "ACTIVE INSTALL FOLDER ")) {
        std::string out(sv);
        replace_all(out, "ACTIVE INSTALL FOLDER ", "当前安装目录 ");
        replace_all(out, " FREE", " 可用");
        return put_dyn_ring(out);
    }
    if (starts_with(sv, "ACV [") || starts_with(sv, "ACVD [")) {
        std::string out(sv);
        replace_all(out, "[HEALTHY]", "[健康]");
        replace_all(out, "[READY]", "[就绪]");
        replace_all(out, "[SETUP NEEDED]", "[待安装]");
        replace_all(out, "[INTERRUPTED BUILD]", "[构建中断]");
        replace_all(out, "[STALE BUILD]", "[构建需更新]");
        replace_all(out, "not set up yet (click Setup Wizard to install)", "尚未配置（请点击安装向导进行构建）");
        replace_all(out, "NOT BUILT", "未构建");
        replace_all(out, "INTERRUPTED BUILD (partial stamps/scratch)", "构建中断（残留临时文件）");
        replace_all(out, "(CORRUPT!)", "(损坏!)");
        replace_all(out, "(STALE)", "(过期)");
        return put_dyn_ring(out);
    }
    /* "Auto (GPU Name)" */
    if (starts_with(sv, "Auto (") && ends_with(sv, ")")) {
        return put_dyn_ring("自动 (" + std::string(sv.substr(6u, sv.size() - 7u)) + ")");
    }
    /* "OVEREDV vX.Y.Z   //   N PILOTS ONLINE" */
    {
        const size_t p = sv.find("   //   ");
        if (starts_with(sv, "OVEREDV ") && p != std::string_view::npos && ends_with(sv, " PILOTS ONLINE")) {
            const auto n = sv.substr(p + 8u, sv.size() - (p + 8u) - 14u);
            return put_dyn_ring(std::string(sv.substr(0, p)) + "   //   " + std::string(n) + " 名佣兵在线");
        }
    }
    /* "LIVE ON OVERED.LINK:  N PILOTS ONLINE" */
    if (starts_with(sv, "LIVE ON OVERED.LINK:") && ends_with(sv, " PILOTS ONLINE")) {
        std::string_view mid = sv.substr(20u, sv.size() - 20u - 14u);
        while (!mid.empty() && mid.front() == ' ') mid.remove_prefix(1u);
        return put_dyn_ring("OVERED.LINK 实时在线：" + std::string(mid) + " 名佣兵");
    }
    /* "OveredV Accounts: A   |   Independent: B   |   Lobbies: C   |   Sorties: D" */
    if (starts_with(sv, "OveredV Accounts: ")) {
        std::string out(sv);
        replace_all(out, "OveredV Accounts: ", "OveredV 账号: ");
        replace_all(out, "Independent: ", "独立: ");
        replace_all(out, "Lobbies: ", "大厅: ");
        replace_all(out, "Sorties: ", "出击: ");
        return put_dyn_ring(out);
    }
    /* "Pilot Map (overed.link): A online  |  B lobbies  |  C sorties" */
    if (starts_with(sv, "Pilot Map (overed.link): ")) {
        std::string out(sv);
        replace_all(out, "Pilot Map (overed.link): ", "佣兵地图 (overed.link): ");
        replace_all(out, " online", " 在线");
        replace_all(out, " lobbies", " 大厅");
        replace_all(out, " sorties", " 出击");
        return put_dyn_ring(out);
    }
    /* "FRIENDS (N)" / "RECENT (N)" / "Showing A-B of C" */
    if (starts_with(sv, "FRIENDS (") && ends_with(sv, ")")) {
        return put_dyn_ring("好友 (" + std::string(sv.substr(9u)) );
    }
    if (starts_with(sv, "RECENT (") && ends_with(sv, ")")) {
        return put_dyn_ring("最近 (" + std::string(sv.substr(8u)));
    }
    if (starts_with(sv, "Showing ")) {
        const size_t of_p = sv.find(" of ");
        if (of_p != std::string_view::npos) {
            return put_dyn_ring("显示 " + std::string(sv.substr(8u, of_p - 8u)) +
                                " / 共 " + std::string(sv.substr(of_p + 4u)));
        }
    }
    /* In-game social & room banners */
    if (starts_with(sv, "ACTIVE ROOM #")) {
        std::string out(sv);
        replace_all(out, "ACTIVE ROOM #", "当前房间 #");
        replace_all(out, " Pilots  |  IN SORTIE", " 人  |  出击中");
        replace_all(out, " Pilots  |  LOBBY", " 人  |  大厅等待");
        return put_dyn_ring(out);
    }
    if (starts_with(sv, "ONLINE [") || starts_with(sv, "STANDBY [")) {
        std::string out(sv);
        if (starts_with(sv, "ONLINE [")) out.replace(0, 8, "在线 [");
        else out.replace(0, 9, "待命 [");
        replace_all(out, "(Own RPCN)", "(自建 RPCN)");
        replace_all(out, "(Forced Relay)", "(强制中继)");
        replace_all(out, "  PING ", "  延迟 ");
        return put_dyn_ring(out);
    }
    if (starts_with(sv, "CONNECTION LOST [")) {
        std::string out(sv);
        out.replace(0, 17, "连接断开 [");
        replace_all(out, "]: reconnecting to ", "]: 正在重连 ");
        replace_all(out, " (attempt ", " (第 ");
        replace_all(out, ")...", " 次)...");
        return put_dyn_ring(out);
    }
    if (starts_with(sv, "WORLD MODE (BETA): ACTIVE @ ")) {
        return put_dyn_ring("世界模式 (BETA): 运行中 @ " + std::string(sv.substr(28u)));
    }
    /* Server Bookmarks & VFS Mod Loader dynamic cards (#52, #57) */
    if (starts_with(sv, "CURRENT CUSTOM / LAN ENDPOINT:  ")) {
        std::string out = "当前自定义 / 局域网节点：" + std::string(sv.substr(32u));
        replace_all(out, "   //   PROFILE: ", "   //   书签: ");
        return put_dyn_ring(out);
    }
    if (starts_with(sv, "World Gate: ")) {
        std::string out = "世界模式网关: " + std::string(sv.substr(12u));
        replace_all(out, "[No RSA Key Pinned]", "[未固定 RSA 公钥]");
        replace_all(out, "[RSA Key Pinned]", "[已固定 RSA 公钥]");
        return put_dyn_ring(out);
    }
    if (starts_with(sv, "LIVE:  ")) {
        std::string out = "实时状态：" + std::string(sv.substr(7u));
        replace_all(out, "  |  Notice: ", "  |  公告: ");
        return put_dyn_ring(out);
    }
    if (starts_with(sv, "ACTIVE TITLE MOD ROOT (")) {
        std::string out(sv);
        out.replace(0, 23, "当前游戏模组目录 (");
        replace_all(out, "(gamedata not configured)", "(尚未配置游戏数据目录)");
        return put_dyn_ring(out);
    }
    if (starts_with(sv, "STATUS: ") && sv.find("mod pack(s) armed") != std::string_view::npos) {
        const size_t sp = sv.find(" mod pack(s)");
        const auto cnt = sv.substr(8u, sp - 8u);
        return put_dyn_ring("状态：已就绪 " + std::string(cnt) +
                            " 个模组包（离线/自定义局域网只读挂载；存档与可执行文件完全隔离）。");
    }
    if (starts_with(sv, "Folder: mods/")) {
        std::string out(sv);
        out.replace(0, 8, "目录: ");
        replace_all(out, "   |   Asset files: ", "   |   资源文件数: ");
        replace_all(out, "   |   Overrides Regulation / Params", "   |   包含规则 / 参数覆盖");
        return put_dyn_ring(out);
    }
    /* Setup Wizard dynamic progress & disk lines */
    if (starts_with(sv, "BUILDING GAME FILES  //  STEP ")) {
        std::string out(sv);
        out.replace(0, 30, "正在构建游戏文件  //  步骤 ");
        replace_all(out, " OF ", " / ");
        return put_dyn_ring(out);
    }
    if (sv.find("  |  Step ETA ") != std::string_view::npos) {
        std::string out(sv);
        replace_all(out, "  |  Step ETA ", "  |  预计剩余 ");
        return put_dyn_ring(out);
    }
    if (starts_with(sv, "Data folder: ")) {
        return put_dyn_ring("数据目录: " + std::string(sv.substr(13u)));
    }
    if (starts_with(sv, "Build tools: ")) {
        std::string out = "构建工具: " + std::string(sv.substr(13u));
        replace_all(out, "Scanning...", "正在扫描...");
        return put_dyn_ring(out);
    }
    if (starts_with(sv, "Game module: ")) {
        return put_dyn_ring("游戏模块: " + std::string(sv.substr(13u)));
    }
    if (starts_with(sv, "Failed during: ")) {
        const std::string_view step = sv.substr(15u);
        return put_dyn_ring(std::string("失败阶段: ") + i18n_ui(std::string(step).c_str()));
    }
    if (starts_with(sv, "Saved to: ")) {
        return put_dyn_ring("日志路径: " + std::string(sv.substr(10u)));
    }
    if (starts_with(sv, "SETUP ERROR  //  ")) {
        return put_dyn_ring("安装错误  //  " + std::string(sv.substr(17u)));
    }
    /* Common prefix status notifications */
    struct PrefixMap {
        const char* en_pfx;
        const char* zh_pfx;
    };
    static constexpr PrefixMap kPrefixes[] = {
        { "Folder path copied: ",           "已复制目录路径：" },
        { "Folder unavailable: ",           "目录不可用：" },
        { "UI Text Scale: ",                "界面文字缩放：" },
        { "GPU Adapter: ",                  "显卡适配器：" },
        { "Quality Preset: ",               "画质预设：" },
        { "Shadow & LOD Quality: ",         "阴影与 LOD 质量：" },
        { "Combat Pass Budget -> ",         "战斗渲染负载 -> " },
        { "Perf Monitor -> ",               "性能监控 -> " },
        { "Saved community server bookmark ", "已保存社区服务器书签 " },
        { "Switched to server ",            "已切换至服务器 " },
        { "Deleted server bookmark ",       "已删除服务器书签 " },
        { "Enabled mod pack ",              "已启用模组包 " },
        { "Disabled mod pack ",             "已停用模组包 " },
        { "Updated load priority for ",     "已更新模组加载优先级：" },
        { "Rescanned mods folder (",        "已重新扫描模组目录（发现 " },
        { "Voice Dubbing -> ",              "游戏语音配音 -> " },
        { "In-Game Subtitles -> ",          "游戏内文字与字幕 -> " },
        { "Secondary disc: ",               "副区光盘目录：" },
        { "ACTIVE TITLE (",                 "当前游戏 (" },
        { "SECONDARY REGIONAL DISC (",      "副区 PS3 光盘目录 (" },
        { "FALLBACK ACTIVE: ",              "已启用自动回退：" },
        { "VFS MOUNT ARMED: ",              "VFS 挂载已就绪：" },
        { "UNAC AI Chips export failed: ",  "UNAC AI 芯片导出失败：" },
        { "UNAC AI Chips import failed: ",  "UNAC AI 芯片导入失败：" },
        { "UNAC AC schematic import failed: ", "UNAC 机体配置导入失败：" },
        { "Copied UNAC ",                   "已复制 UNAC " },
        { "Imported UNAC AI Chips into slot ", "已将 UNAC AI 芯片导入槽位 " },
        { "Imported AC schematic onto UNAC slot ", "已将机体配置应用至 UNAC 槽位 " },
        { "Imported UNAC into slot ",       "已将 UNAC 导入槽位 " },
    };
    for (const auto& pm : kPrefixes) {
        const std::string_view ep(pm.en_pfx);
        if (starts_with(sv, ep)) {
            std::string out = std::string(pm.zh_pfx) + std::string(sv.substr(ep.size()));
            replace_all(out, " (applied live)", "（已实时生效）");
            replace_all(out, " (live)", "（实时生效）");
            replace_all(out, " (next launch)", "（下次启动生效）");
            replace_all(out, " pack(s) found)", " 个模组包）");
            return put_dyn_ring(out);
        }
    }

    return text;
}

} /* namespace */

const char* ui_locale_code(UiLocale loc)
{
    switch (loc) {
    case UiLocale::ZhCn: return "zh-CN";
    case UiLocale::En:
    default:             return "en";
    }
}

const char* ui_locale_display_name(UiLocale loc)
{
    switch (loc) {
    case UiLocale::ZhCn: return "\xE7\xAE\x80\xE4\xBD\x93\xE4\xB8\xAD\xE6\x96\x87"; /* 简体中文 */
    case UiLocale::En:
    default:             return "English";
    }
}

UiLocale parse_ui_locale(const char* code)
{
    if (!code || !*code) return UiLocale::En;
    char low[32];
    size_t n = 0;
    while (code[n] && n + 1u < sizeof(low)) {
        const char ch = code[n];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            ++code;
            continue;
        }
        low[n] = (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : ch;
        if (low[n] == '_') low[n] = '-';
        ++n;
    }
    low[n] = '\0';
    if (std::strcmp(low, "zh-cn") == 0 || std::strcmp(low, "zh-hans") == 0 ||
        std::strcmp(low, "zh-sg") == 0 || std::strcmp(low, "zh") == 0 ||
        std::strcmp(low, "cn") == 0 || std::strcmp(low, "chs") == 0) {
        return UiLocale::ZhCn;
    }
    return UiLocale::En;
}

UiLocale cycle_ui_locale(UiLocale cur, int dir)
{
    constexpr int kCount = 2;
    const int step = (dir < 0) ? -1 : 1;
    const int next = (static_cast<int>(cur) + step + kCount) % kCount;
    return static_cast<UiLocale>(next);
}

UiLocale i18n_locale()
{
    return static_cast<UiLocale>(g_ui_locale.load(std::memory_order_acquire));
}

void i18n_set_locale(UiLocale loc)
{
    g_ui_locale.store(static_cast<int>(loc), std::memory_order_release);
    acv_cjk_set_locale_hint(ui_locale_code(loc));
}

void i18n_set_locale_code(const char* code)
{
    i18n_set_locale(parse_ui_locale(code));
}

const char* i18n_lookup_for_locale(UiLocale loc, const char* key, bool* out_used_fallback)
{
    if (out_used_fallback) *out_used_fallback = false;
    const int idx = find_by_key(key);
    if (idx < 0) {
        if (out_used_fallback) *out_used_fallback = true;
        return key ? key : "";
    }
    const I18nEntry& e = kI18nTable[idx];
    if (loc == UiLocale::ZhCn) {
        if (e.zh_cn && e.zh_cn[0] != '\0') return e.zh_cn;
        if (out_used_fallback) *out_used_fallback = true;
        return e.en;
    }
    return e.en;
}

const char* i18n_tr(const char* key)
{
    return i18n_lookup_for_locale(i18n_locale(), key, nullptr);
}

const char* i18n_tr_or(const char* key, const char* fallback_en)
{
    const int idx = find_by_key(key);
    if (idx < 0) return fallback_en ? fallback_en : (key ? key : "");
    return i18n_lookup_for_locale(i18n_locale(), key, nullptr);
}

const char* i18n_ui(const char* en_text)
{
    if (!en_text || !*en_text) return en_text ? en_text : "";
    const UiLocale loc = static_cast<UiLocale>(g_ui_locale.load(std::memory_order_relaxed));
    if (loc == UiLocale::En) return en_text;

    const int idx = find_by_en(en_text);
    if (idx >= 0) {
        const char* zh = kI18nTable[idx].zh_cn;
        return (zh && zh[0] != '\0') ? zh : kI18nTable[idx].en;
    }
    return translate_dynamic_zh(en_text);
}

size_t i18n_entry_count()
{
    return kI18nCount;
}

I18nEntry i18n_entry_at(size_t index)
{
    if (index >= kI18nCount) return { nullptr, nullptr, nullptr };
    return kI18nTable[index];
}

} /* namespace acv */
