// Tests for the ported NelMcp pure helpers:
//   - content_log_parse.hpp
//   - screen_classify.hpp
//   - modal_form.hpp
//   - key_chord.hpp
// No framework: each CHECK prints the failing expression and the run exits 1.

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "content_log_parse.hpp"
#include "key_chord.hpp"
#include "modal_form.hpp"
#include "screen_classify.hpp"

namespace {

int g_failures = 0;

#define CHECK(expr)                                                                                    \
    do                                                                                                 \
    {                                                                                                  \
        if (!(expr))                                                                                   \
        {                                                                                              \
            std::printf("%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #expr);                       \
            ++g_failures;                                                                              \
        }                                                                                              \
    } while (0)

void append_varuint32(std::string& out, std::uint32_t value)
{
    while (true)
    {
        std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7Fu);
        value >>= 7;
        if (value != 0)
            byte |= 0x80u;
        out.push_back(static_cast<char>(byte));
        if (value == 0)
            break;
    }
}

void append_string(std::string& out, const std::string& s)
{
    append_varuint32(out, static_cast<std::uint32_t>(s.size()));
    out.append(s);
}

void content_log_tests()
{
    using namespace content_log_parse;

    const Line a = parse_line("12:34:56[UI][error]-Button missing binding\r");
    CHECK(a.time == "12:34:56");
    CHECK(a.tag == "UI");
    CHECK(a.level == "error");
    CHECK(a.message == "Button missing binding");
    CHECK(a.raw == "12:34:56[UI][error]-Button missing binding");

    const Line b = parse_line("12:35:00[Scripting][inform] Ready");
    CHECK(b.time == "12:35:00");
    CHECK(b.tag == "Scripting");
    CHECK(b.level == "inform");
    CHECK(b.message == "Ready");

    const Line c = parse_line("plain fallback line");
    CHECK(c.time.empty());
    CHECK(c.tag.empty());
    CHECK(c.level.empty());
    CHECK(c.message == "plain fallback line");

    const std::string log =
        "01:00:00[UI][error]-Broken panel\n"
        "01:00:01[UI][warning]-Deprecated binding\n"
        "01:00:02[Scripting][error]-TypeError in main.js\n"
        "01:00:03[Blocks][inform]-Loaded 42 blocks\n";

    CHECK(parse_and_filter(log).size() == 4);
    CHECK(parse_and_filter(log, "panel").size() == 1);
    CHECK(parse_and_filter(log, "", "ui").size() == 2);
    CHECK(parse_and_filter(log, "", "UI", "ERROR").size() == 1);
    CHECK(parse_and_filter(log, "", "", "error").size() == 2);
    CHECK(parse_and_filter(log, "main.js", "scripting", "error").size() == 1);

    // max_kb tail cap
    std::string big;
    for (int i = 0; i < 60; ++i)
        big += "00:00:00[UI][inform]-line_" + std::to_string(i) + "_padding_padding_padding\n";
    const std::string capped = cap_tail_bytes(big, 1);
    CHECK(capped.size() <= 1024);
    CHECK(capped.find("line_59") != std::string::npos);
    CHECK(cap_tail_bytes(big, 0).size() == big.size());
}

void screen_classify_tests()
{
    using screen_classify::classify;
    CHECK(classify("") == "none");
    CHECK(classify("none") == "none");
    CHECK(classify("Unavailable") == "none");
    // What ui::current_screen() returns when no legacy screen is active.
    CHECK(classify("none (Ore UI screen, loading, or between screens)") == "none");
    CHECK(classify("third_party_server_screen") == "form");
    CHECK(classify("platform_screen") == "other");
    CHECK(classify("hud_screen") == "hud");
    CHECK(classify("chat_screen") == "chat");
    CHECK(classify("modal_form") == "form");
    CHECK(classify("custom_form") == "form");
    CHECK(classify("pause_screen") == "pause");
    CHECK(classify("inventory_screen") == "container");
    CHECK(classify("chest_screen") == "container");
    CHECK(classify("world_loading_progress_screen") == "loading");
    CHECK(classify("start_screen") == "menu");
    CHECK(classify("/main-menu") == "menu");
    CHECK(classify("play_screen") == "menu");
    CHECK(classify("custom_weird_overlay") == "other");
}

void modal_form_tests()
{
    using namespace modal_form;
    ModalFormTracker tracker;
    CHECK(!tracker.summary()["active"].get<bool>());
    CHECK(tracker.summary()["seen_count"].get<std::uint64_t>() == 0);

    // Inbound 100 ModalFormRequestPacket
    std::string req;
    append_varuint32(req, 42);
    append_string(req, R"({"type":"custom_form","title":"Shop Settings","content":[]})");
    CHECK(tracker.observe(false, kModalFormRequestId, req));
    auto s = tracker.summary();
    CHECK(s["active"].get<bool>());
    CHECK(s["form_id"].get<std::uint32_t>() == 42);
    CHECK(s["type"] == "custom_form");
    CHECK(s["title"] == "Shop Settings");
    CHECK(s["seen_count"].get<std::uint64_t>() == 1);

    // Outbound 101 ModalFormResponsePacket (cancelled with reason 0 = closed)
    std::string resp;
    append_varuint32(resp, 42);
    resp.push_back(0); // has_response_data = false
    resp.push_back(1); // has_cancel_reason = true
    resp.push_back(0); // cancel_reason = Closed
    CHECK(tracker.observe(true, kModalFormResponseId, resp));
    s = tracker.summary();
    CHECK(!s["active"].get<bool>());
    CHECK(s["last_response_form_id"].get<std::uint32_t>() == 42);
    CHECK(s["last_response_cancelled"].get<bool>());
    CHECK(s["last_cancel_reason"].get<int>() == 0);

    // Inbound 100 followed by 310 ClientboundCloseFormPacket
    std::string req2;
    append_varuint32(req2, 99);
    append_string(req2, R"({"type":"form","title":"Menu","buttons":[]})");
    CHECK(tracker.observe(false, kModalFormRequestId, req2));
    CHECK(tracker.summary()["active"].get<bool>());
    CHECK(tracker.observe(false, kClientboundCloseFormId, ""));
    CHECK(!tracker.summary()["active"].get<bool>());

    // Leaving a server ends its form without a response
    for (const auto& [outbound, id] : std::vector<std::pair<bool, int>>{
             {false, kDisconnectId}, {false, kStartGameId}, {true, kLoginId}})
    {
        CHECK(tracker.observe(false, kModalFormRequestId, req2));
        CHECK(tracker.summary()["active"].get<bool>());
        CHECK(tracker.observe(outbound, id, ""));
        CHECK(!tracker.summary()["active"].get<bool>());
    }

    // A form whose JSON does not parse is still reported, without type and title
    std::string bad;
    append_varuint32(bad, 7);
    append_string(bad, "{not json");
    CHECK(tracker.observe(false, kModalFormRequestId, bad));
    s = tracker.summary();
    CHECK(s["active"].get<bool>());
    CHECK(!s.contains("title"));
    CHECK(s["json_bytes"].get<std::size_t>() == 9);

    // Truncated request must fail safely without corrupting state
    CHECK(!tracker.observe(false, kModalFormRequestId, "\x2a\x7f"));
    // Unrelated packet ignored
    CHECK(!tracker.observe(false, 9, "hello"));
}

void key_chord_tests()
{
    using key_chord::split;
    CHECK((split("a") == std::vector<std::string>{"a"}));
    CHECK((split("ctrl+a") == std::vector<std::string>{"ctrl", "a"}));
    CHECK((split("Shift+Tab") == std::vector<std::string>{"shift", "tab"}));
    CHECK((split("ctrl + shift + S") == std::vector<std::string>{"ctrl", "shift", "s"}));
    CHECK((split("+") == std::vector<std::string>{"+"}));
    // Invalid chords
    CHECK(split("").empty());
    CHECK(split("+a").empty());
    CHECK(split("ctrl+").empty());
    CHECK(split("ctrl++a").empty());
    // One key is passed through: " " is the space key.
    CHECK((split(" ") == std::vector<std::string>{" "}));
    CHECK(split("ctrl+ ").empty());
}

} // namespace

int main()
{
    content_log_tests();
    screen_classify_tests();
    modal_form_tests();
    key_chord_tests();
    if (g_failures)
        std::printf("%d check(s) failed\n", g_failures);
    else
        std::printf("all nel_features checks passed\n");
    return g_failures ? 1 : 0;
}
