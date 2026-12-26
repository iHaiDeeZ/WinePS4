// WinePS4's updates, what is decided without the network and the disk (shell/updateinfo.h, v01.58). On any PC, from the
// repository root: g++ -std=c++20 -Wall -Wextra tests/updates.cpp -o updates && ./updates
// (with -fsanitize=address,undefined where there is one). The downloads themselves: tests/updates-net.py.
#undef NDEBUG
#include "../shell/updateinfo.h"
#include <cassert>
#include <functional>

using namespace shell;

namespace {

const std::string SHA(64, 'a'), OTHER(64, 'b');
const std::string BASE = "https://github.com/iHaiDeeZ/WinePS4/releases/download/";

struct Fake {
    std::string tag = "v01.59", name = "WinePS4-v01.59.pkg", url = BASE + "v01.59/WinePS4-v01.59.pkg", state = "uploaded";
    std::string size = "2065760256", digest = "\"sha256:" + SHA + "\"", draft = "false", prerelease = "false";
    std::string published = "\"2026-12-26T10:00:00Z\"", body = "**Faster.**\\r\\n- one", assets;

    std::string json() const {
        const std::string asset = "{\"url\": \"x\", \"name\": \"" + name + "\", \"uploader\": {\"name\": \"no\"}, \"state\": \"" + state + "\", \"size\": " + size +
                                  ", \"digest\": " + digest + ", \"browser_download_url\": \"" + url + "\"}";
        return "{\"tag_name\": \"" + tag + "\", \"draft\": " + draft + ", \"prerelease\": " + prerelease + ", \"published_at\": " + published +
               ", \"assets\": " + (assets.empty() ? "[" + asset + "]" : assets) + ", \"body\": \"" + body + "\"}";
    }
};

Fake version(const std::string &v) {
    Fake f;
    f.tag = "v" + v;
    f.name = "WinePS4-v" + v + ".pkg";
    f.url = BASE + "v" + v + "/" + f.name;
    return f;
}

UpdatePick pick(const std::vector<Fake> &list, const std::string &running = "01.58") {
    std::string text = "[";
    for (const Fake &f : list)
        text += (text.size() > 1 ? "," : "") + f.json();
    return pick_update(text + "]", running);
}

UpdatePick with(const std::function<void(Fake &)> &change) {
    Fake f;
    change(f);
    return pick({f});
}

void versions() {
    const auto less = [](const char *a, const char *b) { return *parse_version(a) < *parse_version(b); };
    assert(less("01.9", "01.10") && !less("01.10", "01.9"));
    assert(*parse_version("01.58") == *parse_version("1.58") && *parse_version("v01.58") == *parse_version("01.58.0"));
    assert(less("01.58", "01.58.1") && less("01.99", "02.00") && less("0.1", "0.2"));
    for (const char *junk : {"", "v", "latest", "v1.", ".1", "1..2", "v1.58-beta", "v1.58 ", " 1.58", "vv1", "V1.2", "1.2.3.4.5", "-1.2", "1.-2",
                             "99999999999.1", "1,58", "0x10", "1.58\n", "\xd9\xa1.\xd9\xa2"})
        assert(!parse_version(junk));
    assert(version_is_none("00.00") && version_is_none("0") && version_is_none("junk") && !version_is_none("00.01"));
}

void picking() {
    UpdatePick p = pick({version("01.59")});
    assert(p.error.empty() && p.newer && p.release.problem.empty());
    assert(p.release.version == "01.59" && p.release.size == 2065760256LL && p.release.sha256 == SHA && p.release.url == BASE + "v01.59/WinePS4-v01.59.pkg");
    assert(p.release.notes == (std::vector<std::string>{"Faster.", "one"}));
    const std::vector<Fake> one = {Fake{}};
    for (const char *running : {"01.59", "1.59", "01.60", "02.0"})
        assert(!pick(one, running).newer);
    assert(!pick({}).newer && pick({}).error.empty());
    // the highest, wherever it is; numbers, not letters
    assert(pick({version("01.59"), version("01.100"), version("01.9"), version("01.60")}).release.version == "01.100");
    assert(!pick({version("01.9")}).newer);
    // junk tags, drafts and tests are passed over, not taken for the newest
    Fake junk = version("99.0-rc1"), draft = version("03.0"), pre = version("04.0"), unpublished = version("05.0"), odd = version("06.0");
    draft.draft = "true", pre.prerelease = "true", unpublished.published = "null", odd.draft = "\"false\"";
    p = pick({junk, draft, pre, unpublished, odd, version("01.59")});
    assert(p.newer && p.release.version == "01.59");
    // a build without a version sees what there is (the thread leaves it at that)
    assert(pick(one, "00.00").newer && pick(one, "junk").newer);
    // the newest one's package is wrong: said, never an older one's instead
    Fake empty = version("01.61");
    empty.assets = "[]";
    p = pick({version("01.60"), empty});
    assert(p.newer && p.release.version == "01.61" && p.release.problem.find("no file named WinePS4-v01.61.pkg") != std::string::npos);

    // the package's name: this one only
    for (const char *name : {"WinePS4-lite-v01.59.pkg", "WinePS4-v01.59-lite.pkg", "wineps4-v01.59.pkg", "WinePS4-v1.59.pkg", "WinePS4-v01.58.pkg",
                             "WinePS4-v01.59.pkg.zip", "../WinePS4-v01.59.pkg", ""})
        assert(!with([&](Fake &f) { f.name = name; }).release.problem.empty());
    assert(!with([](Fake &f) { f.state = "starter"; }).release.problem.empty());
    // its address
    for (const std::string &url : {std::string(), std::string("http://github.com/iHaiDeeZ/WinePS4/releases/download/v01.59/WinePS4-v01.59.pkg"),
                                   std::string("https://github.com.evil.example/iHaiDeeZ/WinePS4/releases/download/v01.59/WinePS4-v01.59.pkg"),
                                   std::string("https://github.com/someone/WinePS4/releases/download/v01.59/WinePS4-v01.59.pkg"),
                                   BASE + "../../../../evil/x/releases/download/v01.59/WinePS4-v01.59.pkg", BASE + "v01.59/other.pkg",
                                   BASE + "v01.59/WinePS4-v01.59.pkg?x=1", BASE + "v01.59/x%2f/WinePS4-v01.59.pkg", BASE, BASE + "v01.59/xWinePS4-v01.59.pkg",
                                   std::string("file:///data/WinePS4-v01.59.pkg")})
        assert(!with([&](Fake &f) { f.url = url; }).release.problem.empty());
    // its size
    for (const char *size : {"0", "-5", "1000", "1e300", "1e999", "null", "\"2065760256\"", "2065760256.5", "99999999999999999999", "20000000000000", "{}"})
        assert(!with([&](Fake &f) { f.size = size; }).release.problem.empty());
    assert(with([](Fake &f) { f.size = "4500000000"; }).release.size == 4500000000LL);
    // its checksum
    for (const std::string &digest : {std::string("null"), std::string("\"\""), std::string("\"sha256:\""), "\"md5:" + SHA + "\"", "\"sha512:" + SHA + "\"",
                                      "\"sha256:" + SHA.substr(1) + "\"", "\"sha256:" + SHA + "a\"", "\"sha256:" + std::string(64, 'g') + "\"", "\"" + SHA + "\"", std::string("5")})
        assert(!with([&](Fake &f) { f.digest = digest; }).release.problem.empty());
    assert(with([](Fake &f) { f.digest = "\"sha256:" + std::string(64, 'A') + "\""; }).release.sha256 == SHA);
    // no "digest" at all, assets that are no list
    p = with([](Fake &f) { f.assets = "[{\"name\": \"WinePS4-v01.59.pkg\", \"state\": \"uploaded\", \"size\": 2065760256, \"browser_download_url\": \"" + f.url + "\"}]"; });
    assert(p.release.problem.find("SHA-256") != std::string::npos);
    for (const char *assets : {"null", "{}", "5", "[null, 5, [], {}]", "\"x\""})
        assert(!with([&](Fake &f) { f.assets = assets; }).release.problem.empty());

    // answers that are no list of releases
    for (const std::string &text : {std::string(), std::string("null"), std::string("<html>Sign in to the hotel's network</html>"), std::string("{\"message\": \"Not Found\"}"),
                                    std::string("["), std::string("[{\"tag_name\": \"v01.59\""), std::string("[{\"tag_name\" \"v\"}]"), std::string("[\"\\u12"),
                                    std::string(100000, '['), std::string("[\0]", 3), std::string("[{\"a\": \"\\")}) {
        const UpdatePick bad = pick_update(text, "01.58");
        assert(!bad.error.empty() && !bad.newer);
    }
    assert(pick_update("[null, 1, \"v9.9\", [], {}, {\"tag_name\": 9.9, \"draft\": false, \"prerelease\": false, \"published_at\": \"x\"}]", "01.58").error.empty());
    // cut anywhere: no crash, nothing taken that isn't whole
    const std::string whole = "[" + Fake{}.json() + "]";
    for (size_t n = 0; n < whole.size(); n++)
        assert(!pick_update(whole.substr(0, n), "01.58").newer);
    // a byte changed anywhere: still an address of WinePS4's, a sound checksum and size, or a reason
    for (size_t n = 0; n < whole.size(); n++)
        for (const char byte : {'\0', '"', '\\', '}', '9', '\xff'}) {
            std::string text = whole;
            text[n] = byte;
            const UpdatePick q = pick_update(text, "01.58");
            if (q.newer && q.release.problem.empty())
                assert(q.release.url.rfind(BASE, 0) == 0 && is_sha256(q.release.sha256) && q.release.size >= 64LL << 20 && parse_version(q.release.version));
        }
    // characters given by number, halves of pairs alone
    Json j;
    assert(parse_json("\"\\u00e9\\ud83d\\ude00\\ud83d\\u0041\\udc00x\"", j) && j.s == "\xc3\xa9\xf0\x9f\x98\x80\xef\xbf\xbd\xef\xbf\xbdx");
}

void names() {
    assert(update_part_name("WinePS4-v01.59.pkg.part") && update_part_name("WinePS4-v1.pkg.part"));
    for (const char *name : {"", "WinePS4-v01.59.pkg", "WinePS4-v.pkg.part", "../WinePS4-v01.59.pkg.part", "WinePS4-v../x.pkg.part", "WinePS4-vv1.pkg.part",
                             "Other-v01.59.pkg.part", "WinePS4-v01.59.pkg.part/", "WinePS4-vlite.pkg.part"})
        assert(!update_part_name(name));
}

void going_on() {
    // when to ask
    assert(check_due(1000000, 0) && !check_due(1000000, 999999) && !check_due(1000000, 1000000 - UPDATE_EVERY + 1) && check_due(1000000, 1000000 - UPDATE_EVERY));
    assert(check_due(1000, 1000000));  // (the clock was set back)
    // when to try again: longer each time, then no more
    int tries = 0;
    for (int last = 0; retry_pause(tries + 1) >= 0; tries++) {
        assert(retry_pause(tries + 1) >= last);
        last = retry_pause(tries + 1);
    }
    assert(tries == 10 && retry_pause(0) == 0 && retry_pause(1000) == -1);
    assert(recheck_pause(1) == 30 && recheck_pause(1000) == 1800);
    // the room
    const long long G = 1LL << 30;
    assert(space_missing(3 * G, 2 * G, 0, G) == 0 && space_missing(3 * G - 1, 2 * G, 0, G) == 1 && space_missing(2 * G, 2 * G, G, G) == 0);
    assert(space_missing(0, 2 * G, 2 * G, G) == G);
    // the part
    assert(plan_part(-1, SHA, SHA, 100) == PartPlan::Fresh && plan_part(0, SHA, SHA, 100) == PartPlan::Fresh);
    assert(plan_part(50, SHA, SHA, 100) == PartPlan::Continue && plan_part(100, SHA, SHA, 100) == PartPlan::Whole);
    assert(plan_part(101, SHA, SHA, 100) == PartPlan::Fresh);  // longer than the file
    assert(plan_part(50, OTHER, SHA, 100) == PartPlan::Fresh && plan_part(50, "", SHA, 100) == PartPlan::Fresh);
    // the answer
    assert(plan_answer(200, "", 100, 0, 100) == AnswerPlan::Append && plan_answer(200, "", -1, 0, 100) == AnswerPlan::Append);
    assert(plan_answer(200, "", 100, 50, 100) == AnswerPlan::Restart && plan_answer(200, "", -1, 50, 100) == AnswerPlan::Restart);
    assert(plan_answer(200, "", 99, 0, 100) == AnswerPlan::Refuse && plan_answer(200, "", 50, 50, 100) == AnswerPlan::Refuse);
    assert(plan_answer(206, "bytes 50-99/100", 50, 50, 100) == AnswerPlan::Append && plan_answer(206, "bytes 50-99/*", 50, 50, 100) == AnswerPlan::Append);
    for (const char *range : {"", "bytes", "bytes 0-99/100", "bytes 50-99/200", "bytes 50-98/100", "bytes 49-99/100", "bytes 50-99", "50-99/100", "bytes */100", "bytes 50-99/x"})
        assert(plan_answer(206, range, 50, 50, 100) == AnswerPlan::Refuse);
    assert(plan_answer(204, "", 0, 0, 100) == AnswerPlan::Refuse && plan_answer(0, "", 100, 0, 100) == AnswerPlan::Refuse);
    // SHA-256: FIPS 180-4's, in pieces too, and a copy goes on alone
    Sha256 a;
    a.add(reinterpret_cast<const unsigned char *>("a"), 1);
    Sha256 b = a;
    a.add(reinterpret_cast<const unsigned char *>("bc"), 2);
    assert(a.hex() == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert(b.hex() == "ca978112ca1bbdcafac231b39a23dc4da786eff8147c4e72b9807785afee48bb");
}

void texts() {
    assert(clean_line("- **Find** a [game](https://x.example/a) with `x` and _y_") == "Find a game with x and y");
    assert(clean_line("## What's *new*") == "What's new" && clean_line("> > quoted") == "quoted");
    assert(clean_line("WINEPS4_UPDATE_CHECK=0, 2 * 3, a_b __c__ ~~old~~ ~5") == "WINEPS4_UPDATE_CHECK=0, 2 * 3, a_b c old ~5");
    assert(clean_line("![shot](https://x.example/a.png)<b>bold</b><br/> 1 < 2 &amp;lt; &lt;b&gt;") == "bold 1 < 2 &lt; <b>");
    assert(clean_line("a\x1b[31mb\x07" "c\td\r") == "a[31mbc d");
    assert(clean_line("a\xe2\x80\xae" "b\xe2\x80\x8b" "c\xef\xbb\xbf" "d\xc2\x85" "e") == "abcde");  // (direction, no width, BOM, C1)
    assert(clean_line("a\xff" "b\xc3" "c\xed\xa0\x80" "d\xe2\x82") == "abcd");                        // (no UTF-8)
    assert(clean_line("caf\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac") == "caf\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac");
    assert(clean_line("[open") == "[open" && clean_line("") == "" && clean_line("***") == "" && clean_line("a](b") == "a](b");
    for (const char *s : {"[", "![", "](", "<", "<a", "*", "_", "`", "~", "- ", "#", "&", "\xf0\x9f", "[a](", "[](", "[]()"})
        clean_line(s);
    const std::string body = "# WinePS4 v01.59\r\n\r\n---\n```\ncode\n```\n**Faster** games\n\n* two\n* three\n";
    assert(clean_notes(body, 2) == (std::vector<std::string>{"Faster games", "two"}));
    assert(clean_notes("", 2).empty() && clean_notes("\n\n#\n", 2).empty() && clean_notes("```\nnever closed", 2).empty());
    assert(clean_notes(std::string(100000, 'x'), 1, 10)[0] == "xxxxxxxxxx...");
    assert(clean_notes("\xc3\xa9\xc3\xa9\xc3\xa9", 1, 2)[0] == "\xc3\xa9\xc3\xa9...");
}

void notes_file() {
    UpdateNotes n = {{"version", "01.59"}, {"url", "https://x/?a=b"}, {"empty", ""}, {"bad", "a\nversion=9"}};
    n = read_update_notes(write_update_notes(n));
    assert(n.size() == 2 && n["version"] == "01.59" && n["url"] == "https://x/?a=b");
    n = read_update_notes("# x=1\r\n\n=\n=v\nkey\nchecked=5\r\nlast=1");
    assert(n.size() == 2 && n["checked"] == "5" && n["last"] == "1");
}

void words() {
    UpdateStatus s;
    const auto text = [&] { return update_text(s, "01.58", "14:05"); };
    assert(text() == "WinePS4 v01.58: not checked yet");
    s.checked = 1;
    assert(text() == "WinePS4 v01.58: up to date as of 14:05");
    s.version = "01.59", s.total = 2065760256, s.done = s.total * 43 / 100 + 1, s.step = UpdateStep::Downloading;
    assert(text() == "WinePS4 v01.58: v01.59 is out, downloading 43% of 1.9 GB");
    s.step = UpdateStep::Waiting, s.program_runs = true;
    assert(text() == "WinePS4 v01.58: v01.59 is out, 43% of 1.9 GB here: waiting while a program runs");
    s.step = UpdateStep::Again, s.retry_in = 300;
    assert(text() == "WinePS4 v01.58: v01.59 is out, 43% of 1.9 GB here: trying again in 5 minutes");
    for (int i = 0; i <= static_cast<int>(UpdateStep::Failed); i++) {
        s.step = static_cast<UpdateStep>(i);
        assert(!text().empty() && text().size() < 140);
    }
    s = UpdateStatus{};
    s.checked = 1, s.error = "x";
    assert(text() == "WinePS4 v01.58: the last check failed");
    assert(update_size(1) == "1 MB" && update_size(1LL << 30) == "1.0 GB" && update_size(0) == "0 MB");
}

} // namespace

int main() {
    versions();
    picking();
    names();
    going_on();
    texts();
    notes_file();
    words();
    std::puts("updates: all right");
}
