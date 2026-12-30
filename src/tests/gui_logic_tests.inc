// Hovercraft Audio - tests for the window's logic (src/gui/gui_logic.h), read
// into unit_tests.cpp's main(). Each part names the bug it guards against
// (review, 2026-12-12).
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
{
    namespace gl = ar::gui;
    auto R = [](const char* text) {
        ar::Route r;
        std::string e;
        ar::ParseRoute(text, r, e);
        return r;
    };
    auto Texts = [](const std::vector<ar::Route>& v) {
        std::vector<std::string> t;
        for (const ar::Route& r : v) t.push_back(r.text());
        return t;
    };
    auto Has = [](const std::vector<std::string>& v, const std::string& s) {
        return std::find(v.begin(), v.end(), s) != v.end();
    };
    auto App = [](const std::string& key, const std::string& name, int slot, std::vector<int> in, std::vector<int> out) {
        gl::Node n;
        n.key = key;
        n.app = name;
        n.slot = slot;
        n.inCh = in;
        n.outCh = out;
        return n;
    };
    gl::Node devIn, devOut;
    devIn.key = "dev:in";
    devIn.devIn = true;
    devIn.outCh = {0, 1};
    devOut.key = "dev:out";
    devOut.devOut = true;
    devOut.inCh = {0, 1};
    auto CableOf = [](const std::vector<gl::Cable>& cables, const std::string& from, int fc, const std::string& to, int tc) {
        for (const gl::Cable& c : cables)
            if (c.from.box == from && c.from.ch == fc && c.to.box == to && c.to.ch == tc) return c;
        return gl::Cable{};
    };

    // 3) Disconnecting one cable kept only the cables shown at that moment, under
    // the app's exact name: Live's outputs 3-8 (not switched on yet) were lost
    // and "Ableton Live*" became "Ableton Live 12 Suite".
    {
        const std::vector<gl::Node> boxes = {App("app:Ableton Live 12 Suite", "Ableton Live 12 Suite", 0, {0, 1}, {0, 1}), devOut};
        const std::vector<ar::Route> routes = {R("Ableton Live*/out/1-8 -> dev/out/1-8")};
        const auto cables = gl::Resolve(routes, boxes);
        CHECK(cables.size() == 2);  // only the channels shown
        const gl::Cable c = CableOf(cables, "app:Ableton Live 12 Suite", 0, "dev:out", 0);
        CHECK(c.route == 0);
        const gl::Cut cut = gl::WithoutCables(boxes, routes, {c});
        CHECK(Texts(cut.routes) == std::vector<std::string>{"Ableton Live*/out/2-8 -> dev/out/2-8"});
        CHECK(!cut.pinned && !cut.shared);
    }
    // ...a range split where a pair leaves its middle, the level kept.
    {
        const std::vector<gl::Node> boxes = {App("app:virtualdj", "virtualdj", 0, {}, {0, 1, 2, 3, 4, 5}),
                                             App("app:Ableton Live 12", "Ableton Live 12", 1, {0, 1, 2, 3, 4, 5, 6, 7}, {})};
        const std::vector<ar::Route> routes = {R("virtualdj/out/1-16 -> Ableton Live*/in/3-18  -6")};
        const gl::Cable c = CableOf(gl::Resolve(routes, boxes), "app:virtualdj", 4, "app:Ableton Live 12", 6);
        CHECK(c.route == 0);
        const auto t = Texts(gl::WithoutCables(boxes, routes, {c}).routes);
        CHECK(t.size() == 2 && Has(t, "virtualdj/out/1-4 -> Ableton Live*/in/3-6  -6") &&
              Has(t, "virtualdj/out/6-16 -> Ableton Live*/in/8-18  -6"));
    }
    // ...a fanned-out route keeps its other destinations.
    {
        const std::vector<gl::Node> boxes = {App("app:A", "A", 0, {}, {0}), App("app:B", "B", 1, {0, 1, 2, 3}, {})};
        const std::vector<ar::Route> routes = {R("A/out/1 -> B/in/1-4")};
        const gl::Cable c = CableOf(gl::Resolve(routes, boxes), "app:A", 0, "app:B", 1);
        const auto t = Texts(gl::WithoutCables(boxes, routes, {c}).routes);
        CHECK(t.size() == 2 && Has(t, "A/out/1 -> B/in/1") && Has(t, "A/out/1 -> B/in/3-4"));
    }
    // ...a route for every app: the app cut loses the pair, the others keep it
    // as routes of their own, the rest of the pattern stays.
    {
        const std::vector<gl::Node> boxes = {App("app:Live", "Live", 0, {}, {0, 1}), App("app:VirtualDJ", "VirtualDJ", 1, {}, {0, 1}),
                                             devOut};
        const std::vector<ar::Route> routes = {R("*/out/1-2 -> dev/out/1-2"), R("dev/in/1-2 -> */in/1-2")};
        const gl::Cable c = CableOf(gl::Resolve(routes, boxes), "app:VirtualDJ", 0, "dev:out", 0);
        const gl::Cut cut = gl::WithoutCables(boxes, routes, {c});
        const auto t = Texts(cut.routes);
        CHECK(t.size() == 3 && Has(t, "*/out/2 -> dev/out/2") && Has(t, "Live/out/1 -> dev/out/1") &&
              Has(t, "dev/in/1-2 -> */in/1-2"));
        CHECK(cut.pinned);
        // Every cable but the one cut is still made.
        const auto after = gl::Resolve(cut.routes, boxes);
        CHECK(after.size() == 3 && CableOf(after, "app:VirtualDJ", 0, "dev:out", 0).route < 0 &&
              CableOf(after, "app:Live", 0, "dev:out", 0).route >= 0);
    }

    // 5) Two copies of one program: a box each, every cable once, no route that
    // overlaps (it played channels twice), and '*' tells apps apart by slot.
    {
        const auto keys = gl::AppKeys({"VirtualDJ", "Live", "VirtualDJ"});
        CHECK(keys.size() == 3 && keys[0].key == "app:VirtualDJ" && keys[1].key == "app:Live" && keys[2].key == "app:VirtualDJ#2");
        CHECK(keys[0].copy == 1 && keys[2].copy == 2);
        const std::vector<gl::Node> boxes = {App(keys[0].key, "VirtualDJ", 0, {0}, {0, 1}), App(keys[2].key, "VirtualDJ", 2, {0}, {0, 1}),
                                             devOut};
        const std::vector<ar::Route> routes = {R("VirtualDJ/out/1-2 -> dev/out/1-2")};
        const auto cables = gl::Resolve(routes, boxes);
        CHECK(cables.size() == 4);
        std::set<std::pair<gl::PortRef, gl::PortRef>> distinct;
        for (const gl::Cable& c : cables) distinct.insert({c.from, c.to});
        CHECK(distinct.size() == 4);
        const gl::Cut cut = gl::WithoutCables(boxes, routes, {CableOf(cables, "app:VirtualDJ#2", 0, "dev:out", 0)});
        CHECK(Texts(cut.routes) == std::vector<std::string>{"VirtualDJ/out/2 -> dev/out/2"});
        CHECK(cut.shared);
        // Connecting both copies' out 1 gives one route, not two that overlap.
        const auto made = gl::RoutesFor(boxes,
                                        {{{"app:VirtualDJ", true, 0}, {"dev:out", false, 0}},
                                         {{"app:VirtualDJ#2", true, 0}, {"dev:out", false, 0}},
                                         {{"app:VirtualDJ#2", true, 1}, {"dev:out", false, 1}}},
                                        0.0f);
        CHECK(Texts(made) == std::vector<std::string>{"VirtualDJ/out/1-2 -> dev/out/1-2"});
        // "*" never feeds an app to itself, but the two copies (two slots) feed each other, as in the router.
        const auto loop = gl::Resolve(std::vector<ar::Route>{R("*/out/1 -> */in/1")}, boxes);
        CHECK(loop.size() == 2);
        bool self = false;
        for (const gl::Cable& c : loop) self = self || c.from.box == c.to.box;
        CHECK(!self);
    }

    // 16) Two boxes chosen: Disconnect takes every cable between them (not only
    // 1-1, 2-2), and Connect is not put on top of another mapping.
    {
        const gl::Node live = App("app:Live", "Live", 0, {0, 1}, {0, 1});
        const gl::Node vdj = App("app:VirtualDJ", "VirtualDJ", 1, {0, 1}, {0, 1});
        const std::vector<gl::Node> boxes = {live, vdj, devOut};
        const auto other = gl::Resolve(std::vector<ar::Route>{R("Live/out/1 -> VirtualDJ/in/2"), R("VirtualDJ/out/1 -> Live/in/1"),
                                                              R("Live/out/1-2 -> dev/out/1-2")},
                                       boxes);
        CHECK(gl::CablesBetween(other, "app:Live", "app:VirtualDJ").size() == 2);
        std::vector<gl::PortPair> pairs;
        CHECK(gl::PlanBoxes(live, vdj, other, pairs) == gl::BoxPlan::OtherWay && pairs.empty());
        CHECK(gl::PlanBoxes(live, vdj, std::vector<gl::Cable>{}, pairs) == gl::BoxPlan::Some && pairs.size() == 2);
        const auto half = gl::Resolve(std::vector<ar::Route>{R("Live/out/1 -> VirtualDJ/in/1")}, boxes);
        CHECK(gl::PlanBoxes(live, vdj, half, pairs) == gl::BoxPlan::Some && pairs.size() == 1 && pairs[0].first.ch == 1 &&
              pairs[0].second.ch == 1);
        const auto full = gl::Resolve(std::vector<ar::Route>{R("Live/out/1-2 -> VirtualDJ/in/1-2")}, boxes);
        CHECK(gl::PlanBoxes(live, vdj, full, pairs) == gl::BoxPlan::Already);
        // A cable drawn by two overlapping routes goes from both.
        const auto twice = gl::Resolve(std::vector<ar::Route>{R("*/out/1 -> dev/out/1"), R("Live/out/1 -> dev/out/1")}, boxes);
        const gl::Cable one = CableOf(twice, "app:Live", 0, "dev:out", 0);
        const auto both = gl::WithoutCables(boxes, std::vector<ar::Route>{R("*/out/1 -> dev/out/1"), R("Live/out/1 -> dev/out/1")},
                                            gl::SameCables(twice, {one}));
        CHECK(CableOf(gl::Resolve(both.routes, boxes), "app:Live", 0, "dev:out", 0).route < 0);
    }

    // 20 b) Connected counts what was made; chosen ports of apps that left go.
    {
        const std::vector<gl::Node> boxes = {App("app:Live", "Live", 0, {0, 1}, {0, 1}), devOut};
        const auto cables = gl::Resolve(std::vector<ar::Route>{R("Live/out/1 -> dev/out/1")}, boxes);
        CHECK(gl::CountMade({{{"app:Live", true, 0}, {"dev:out", false, 0}}, {{"app:Live", true, 1}, {"dev:out", false, 1}}}, cables) == 1);
        std::set<gl::PortRef> picked = {{"app:Live", true, 0}, {"app:Gone", true, 0}, {"app:Live", true, 5}};
        std::vector<std::string> pickedBoxes = {"app:Gone", "app:Live"};
        gl::PrunePicks(boxes, picked, pickedBoxes);
        CHECK(picked.size() == 1 && picked.count({"app:Live", true, 0}) == 1);
        CHECK(pickedBoxes == std::vector<std::string>{"app:Live"});
    }

    // 20 c) A lost "routes" answer keeps the routes the window has.
    {
        std::vector<ar::Route> routes = {R("dev/in/1 -> */in/1")};
        CHECK(!gl::RoutesFromReply("", routes) && routes.size() == 1);
        CHECK(gl::RoutesFromReply("(no routes)\n", routes) && routes.empty());
        CHECK(gl::RoutesFromReply("1: dev/in/1-2 -> */in/1-2\n2: */out/1-2 -> dev/out/1-2  -3\n", routes) && routes.size() == 2 &&
              routes[1].gainDb == -3.0f);
    }

    // 6) The Log reads a new router's lines from the start.
    CHECK(!gl::NewRouterRun(0, 42));
    CHECK(!gl::NewRouterRun(42, 42));
    CHECK(gl::NewRouterRun(42, 77));
    CHECK(!gl::NewRouterRun(42, 0));
    CHECK(gl::LogNumbersBelow("log none 3\n", 120));
    CHECK(!gl::LogNumbersBelow("log none 130\n", 120));
    CHECK(!gl::LogNumbersBelow("121 0 10:00:00.000 hello\n", 120));
    // ...and on opening, only what came since the tab was last looked at counts
    // as new (owner, 2026-12-12).
    CHECK(!gl::LogLineIsNew(1, false, 42, 10, 42, 15));  // seen before the window closed
    CHECK(gl::LogLineIsNew(1, false, 42, 16, 42, 15));   // came after
    CHECK(gl::LogLineIsNew(2, false, 77, 3, 42, 15));    // a router run never seen
    CHECK(!gl::LogLineIsNew(0, false, 77, 3, 42, 15));   // plain information
    CHECK(!gl::LogLineIsNew(2, true, 77, 3, 42, 15));    // the tab is open
    CHECK(gl::LogLineIsNew(1, false, 42, 1, 0, 0));      // nothing seen yet

    // 7, 9 b) Read every 150 ms while the router runs, every 500 ms while it is
    // off or starting; never in a drag or on the level slider, and a focused
    // preset name does not stop it.
    CHECK(!gl::RefreshDue(1100, 1000, true, false, false));
    CHECK(gl::RefreshDue(1150, 1000, true, false, false));
    CHECK(!gl::RefreshDue(1300, 1000, false, false, false));
    CHECK(gl::RefreshDue(1500, 1000, false, false, false));
    CHECK(!gl::RefreshDue(9000, 1000, true, true, false));
    CHECK(!gl::RefreshDue(9000, 1000, true, false, true));

    // 17) A typed level stays within the slider: +20 was sent and refused unseen.
    CHECK(gl::LevelToSend(20.0f) == gl::kLevelMax);
    CHECK(gl::LevelToSend(-100.0f) == gl::kLevelMin);
    CHECK(std::fabs(gl::LevelToSend(-6.04f) + 6.0f) < 1e-4f);

    // 10) Preset names Windows can take.
    CHECK(!gl::PresetNameProblem("").empty());
    CHECK(!gl::PresetNameProblem("   ").empty());
    CHECK(!gl::PresetNameProblem("a/b").empty());
    CHECK(!gl::PresetNameProblem("why?").empty());
    CHECK(!gl::PresetNameProblem("con").empty());
    CHECK(!gl::PresetNameProblem("COM1.live").empty());
    CHECK(!gl::PresetNameProblem("Nul ").empty());
    CHECK(!gl::PresetNameProblem("set.").empty());
    CHECK(!gl::PresetNameProblem(" set").empty());
    CHECK(gl::PresetNameProblem("My set 2").empty());
    CHECK(gl::PresetNameProblem("Caf\xC3\xA9").empty());
    CHECK(gl::PresetNameProblem("console").empty());

    // 11) The preset folder before the router has said where its state is.
    CHECK(gl::PresetDir("", L"C:\\State") == std::filesystem::path(L"C:\\State\\presets"));
    CHECK(gl::PresetDir("D:\\st", L"C:\\State") == std::filesystem::path(L"D:\\st\\presets"));

    // 2, 10) Presets with names outside the ANSI code page: listed, read and
    // deleted by their own names; a failed read or a bad line changes nothing.
    {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        const std::filesystem::path dir =
            std::filesystem::path(tmp) / (L"ar_gui_presets_" + std::to_wstring(GetCurrentProcessId())) / L"presets";
        std::error_code ec;
        std::filesystem::remove_all(dir.parent_path(), ec);
        const std::string bengali = "\xE0\xA6\x86\xE0\xA6\xAE\xE0\xA6\xBE\xE0\xA6\xB0 \xE0\xA6\xB8\xE0\xA7\x87\xE0\xA6\x9F";  // "amar set"
        const std::string cafe = "Caf\xC3\xA9";
        const std::string text = "Ableton Live*/out/1-2 -> dev/out/1-2\n";
        std::string why, back;
        CHECK(gl::WritePreset(gl::PresetFile(dir, bengali), text, why));
        CHECK(gl::WritePreset(gl::PresetFile(dir, cafe), text, why));
        CHECK(gl::WritePreset(gl::PresetFile(dir, cafe), text + "dev/in/1-2 -> */in/1-2\n", why));  // replaced
        const auto names = gl::ListPresets(dir);
        CHECK(names.size() == 2 && Has(names, bengali) && Has(names, cafe));
        CHECK(gl::ReadPreset(gl::PresetFile(dir, bengali), back) && back == text);
        CHECK(gl::ReadPreset(gl::PresetFile(dir, cafe), back) && back == text + "dev/in/1-2 -> */in/1-2\n");
        CHECK(!std::filesystem::exists(gl::PresetFile(dir, cafe).wstring() + L".new"));
        CHECK(!gl::ReadPreset(gl::PresetFile(dir, "Cafe"), back));  // the broken name of before reads nothing
        CHECK(gl::DeletePreset(gl::PresetFile(dir, bengali), why));
        CHECK(!std::filesystem::exists(gl::PresetFile(dir, bengali)));
        CHECK(!gl::DeletePreset(gl::PresetFile(dir, bengali), why) && !why.empty());
        CHECK(gl::ListPresets(dir) == std::vector<std::string>{cafe});
        std::filesystem::remove_all(dir.parent_path(), ec);
        CHECK(gl::ListPresets(dir).empty());  // no folder: none, no exception

        std::vector<ar::Route> routes;
        CHECK(!gl::PresetRoutes("nonsense\n", routes, why) && !why.empty());
        CHECK(!gl::PresetRoutes("dev/in/1 -> Live/in/1\nLive/out/1 -> dev/out/1 +20\n", routes, why));
        CHECK(gl::PresetRoutes("", routes, why) && routes.empty());  // a preset saved with no cables
        CHECK(gl::PresetRoutes(text, routes, why) && routes.size() == 1);
    }

    // 21) Apps' own sound from Windows ("sound:<program>", owner 2026-12-12): a
    // box of its own that only its own routes draw from, never an app on the
    // driver with the same name; its routes stay "sound:" through Connect,
    // Disconnect and the rest; the router's lines about it are read.
    {
        auto Sound = [](const std::string& program, int slot) {
            gl::Node n;
            n.key = gl::SoundKey(program);
            n.app = program;
            n.sound = true;
            n.slot = slot;
            n.outCh = {0, 1};
            return n;
        };
        CHECK(gl::SoundKey("chrome") == "sound:chrome" && gl::SoundKey("chrome") != gl::AppKeys({"chrome"})[0].key);
        gl::Node out4 = devOut;
        out4.inCh = {0, 1, 2, 3};
        // An app on the driver called "chrome" in slot 0, and Chrome's own sound in sound box 0.
        const gl::Node chromeApp = App("app:chrome", "chrome", 0, {0, 1}, {0, 1});
        const gl::Node live = App("app:Ableton Live 12", "Ableton Live 12", 1, {0, 1, 2, 3}, {});
        const gl::Node chrome = Sound("chrome", 0);
        CHECK(gl::SideKey(chrome, true) == "sound:chrome/out" && gl::SideKey(chromeApp, true) == "chrome/out");

        // Each route's cables from its own box only; "*" never takes the sound box in.
        {
            const std::vector<gl::Node> boxes = {chromeApp, chrome, out4};
            const std::vector<ar::Route> routes = {R("sound:chrome/out/1-2 -> dev/out/1-2"), R("chrome/out/1-2 -> dev/out/3-4"),
                                                   R("*/out/1-2 -> dev/out/1-2")};
            const auto cables = gl::Resolve(routes, boxes);
            bool own = true;
            for (const gl::Cable& c : cables) own = own && (c.route == 0) == (c.from.box == "sound:chrome");
            CHECK(cables.size() == 6 && own);
            CHECK(CableOf(cables, "sound:chrome", 1, "dev:out", 1).route == 0 && CableOf(cables, "app:chrome", 0, "dev:out", 2).route == 1);
            // A sound box is no destination, and its number is no app's slot: a
            // sound route into "*" feeds the app in slot 0 too, as the router does.
            const auto wild = gl::Resolve(std::vector<ar::Route>{R("sound:chrome/out/1-2 -> */in/1-2")}, boxes);
            CHECK(wild.size() == 2 && CableOf(wild, "sound:chrome", 1, "app:chrome", 1).route == 0);
            CHECK(gl::Resolve(std::vector<ar::Route>{R("*/out/1-2 -> */in/1-2")}, std::vector<gl::Node>{chrome, live}).empty());
        }
        // Connect: a cable from the sound box makes a "sound:" route, never one
        // from the app of that name, and the two are never joined into one.
        {
            const std::vector<gl::Node> boxes = {chromeApp, chrome, live, out4};
            const auto made = gl::RoutesFor(boxes,
                                            {{{"sound:chrome", true, 0}, {"app:Ableton Live 12", false, 2}},
                                             {{"sound:chrome", true, 1}, {"app:Ableton Live 12", false, 3}}},
                                            0.0f);
            CHECK(Texts(made) == std::vector<std::string>{"sound:chrome/out/1-2 -> Ableton Live 12/in/3-4"});
            ar::Route back;
            std::string e;
            CHECK(ar::ParseRoute(made[0].text(), back, e) && back.src.sound && back.src.app == "chrome");
            const auto both = Texts(gl::RoutesFor(
                boxes, {{{"sound:chrome", true, 0}, {"dev:out", false, 0}}, {{"app:chrome", true, 0}, {"dev:out", false, 0}}}, 0.0f));
            CHECK(both.size() == 2 && Has(both, "sound:chrome/out/1 -> dev/out/1") && Has(both, "chrome/out/1 -> dev/out/1"));
            // Two boxes chosen, the sound box first: its two outputs into the other's inputs.
            std::vector<gl::PortPair> pairs;
            CHECK(gl::PlanBoxes(chrome, live, std::vector<gl::Cable>{}, pairs) == gl::BoxPlan::Some && pairs.size() == 2);
            CHECK(gl::PlanBoxes(live, chrome, std::vector<gl::Cable>{}, pairs) == gl::BoxPlan::None);
        }
        // Disconnect: the route keeps "sound:", its other channel, its pattern and
        // level; an app on the driver called "chrome" is not "another copy".
        {
            const std::vector<gl::Node> boxes = {chromeApp, chrome, live, out4};
            const std::vector<ar::Route> routes = {R("sound:chrome/out/1-2 -> Ableton Live*/in/3-4  -6")};
            const gl::Cable c = CableOf(gl::Resolve(routes, boxes), "sound:chrome", 0, "app:Ableton Live 12", 2);
            CHECK(c.route == 0);
            const gl::Cut cut = gl::WithoutCables(boxes, routes, {c});
            CHECK(Texts(cut.routes) == std::vector<std::string>{"sound:chrome/out/2 -> Ableton Live*/in/4  -6"});
            CHECK(!cut.shared && !cut.pinned);
        }
        // ...into "*": the other apps keep the pair as "sound:" routes of their
        // own, the app called "chrome" too (no loop: it is another side).
        {
            const std::vector<gl::Node> boxes = {chromeApp, live, chrome};
            const std::vector<ar::Route> routes = {R("sound:chrome/out/1-2 -> */in/1-2")};
            const auto cables = gl::Resolve(routes, boxes);
            CHECK(cables.size() == 4);
            const gl::Cut cut = gl::WithoutCables(boxes, routes, {CableOf(cables, "sound:chrome", 0, "app:Ableton Live 12", 0)});
            const auto t = Texts(cut.routes);
            CHECK(t.size() == 2 && Has(t, "sound:chrome/out/2 -> */in/2") && Has(t, "sound:chrome/out/1 -> chrome/in/1"));
            CHECK(cut.pinned);
            const auto after = gl::Resolve(cut.routes, boxes);
            CHECK(after.size() == 3 && CableOf(after, "sound:chrome", 0, "app:Ableton Live 12", 0).route < 0 &&
                  CableOf(after, "sound:chrome", 0, "app:chrome", 0).route >= 0);
        }

        // The router's lines: "status" (one a box), "peaks", "sounds".
        {
            const std::string status =
                "router pid=4 state=\"C:\\st\"\n"
                "app slot=0 name=\"chrome\" state=\"running\" inmask=3 outmask=3\n"
                "sound slot=2 name=\"chrome\" pid=1234 state=\"plays\"\n"
                "sound slot=5 name=\"spotify\" pid=0 state=\"Windows would not give that app's sound (0x80070005)\"\n"
                "plan toApps=0 toDevice=2\n";
            std::istringstream in(status);
            std::string line;
            std::vector<gl::SoundBoxInfo> got;
            gl::SoundBoxInfo si;
            while (std::getline(in, line))
                if (gl::SoundLine(line, si)) got.push_back(si);
            CHECK(got.size() == 2 && got[0].slot == 2 && got[0].name == "chrome" && got[0].pid == 1234 && got[0].state == "plays");
            CHECK(got.size() == 2 && got[1].slot == 5 && got[1].name == "spotify" && got[1].pid == 0 &&
                  got[1].state == "Windows would not give that app's sound (0x80070005)");
            CHECK(!gl::SoundLine("sound 2 out 0.5 0.25", si));

            int k = -1;
            std::vector<float> peaks;
            CHECK(gl::SoundPeaksLine("sound 2 out 0.5 0.25", k, peaks) && k == 2 && (peaks == std::vector<float>{0.5f, 0.25f}));
            CHECK(!gl::SoundPeaksLine("app 0 out 0.5 0.25", k, peaks));
            CHECK(!gl::SoundPeaksLine("sound slot=2 name=\"chrome\" pid=1234 state=\"plays\"", k, peaks));
            CHECK(!gl::SoundPeaksLine("sound x out 1 1", k, peaks));

            std::vector<gl::SoundApp> apps;
            CHECK(gl::SoundAppsFromReply("sound app=chrome pid=12440 title=\"Google Chrome\"\nsound app=spotify pid=3 title=\"Spotify\"\n",
                                         apps) &&
                  apps.size() == 2 && apps[0].app == "chrome" && apps[0].pid == 12440 && apps[0].title == "Google Chrome");
            CHECK(apps.size() == 2 && gl::SoundMenuLabel(apps[0]) == "Google Chrome (chrome)" && gl::SoundMenuLabel(apps[1]) == "Spotify");
            CHECK(gl::SoundMenuLabel(gl::SoundApp{"msedge", "", 0}) == "msedge");
            CHECK(gl::SoundAppsFromReply("(no app has sound in Windows now)\n", apps) && apps.empty());
            CHECK(!gl::SoundAppsFromReply("", apps) && !gl::SoundAppsFromReply("error commands: status, peaks\n", apps));
        }

        // What the box, its tooltip and the messages say.
        CHECK(gl::SoundDisplayName("chrome", "") == "Chrome" && gl::SoundDisplayName("chrome", "Google Chrome") == "Google Chrome");
        CHECK(gl::SoundStateShort("plays").empty() && gl::SoundStateShort("waiting") == "waiting" &&
              gl::SoundStateShort("the app is not running") == "not running" &&
              gl::SoundStateShort("no sound device yet") == "no device yet" &&
              gl::SoundStateShort("Windows would not give that app's sound (0x5)") == "refused");
        CHECK(gl::SoundStateLong("plays") == "Its sound comes in." &&
              gl::SoundStateLong("Windows would not give that app's sound (0x5)") == "Windows would not give that app's sound (0x5).");
        // The way to hear it once is another output, never muting (that silences the copy too).
        const std::string hint = gl::SoundHint("Google Chrome");
        CHECK(hint.rfind("Google Chrome also still plays on Windows.", 0) == 0 && hint.find("Volume mixer") != std::string::npos &&
              hint.find("mute") == std::string::npos);
        const std::string added = gl::CaptureAddMessage("ok\n", "chrome", "Google Chrome");
        CHECK(added.rfind("Sound: chrome is added", 0) == 0 && added.find("Google Chrome also still plays on Windows.") != std::string::npos);
        CHECK(gl::CaptureAddMessage("ok (it is there already)\n", "chrome", "Chrome") == "Sound: chrome is there already.");
        CHECK(gl::CaptureAddMessage("error 8 apps' sound at most\n", "chrome", "Chrome") == "App sound: 8 apps' sound at most");
        CHECK(gl::CaptureAddMessage("", "chrome", "Chrome") == "Hovercraft Audio did not answer.");
        CHECK(gl::CaptureDelMessage("ok\n", "chrome").rfind("Sound: chrome is taken out.", 0) == 0);
        CHECK(gl::CaptureDelMessage("error no box for chrome\n", "chrome") == "App sound: no box for chrome");
    }
    // The version, small in the window (owner, 2026-12-12): the window's own, and
    // the running router's too when it is another one (started before an update).
    {
        CHECK(gl::VersionLabel("0.3.8", "") == "0.3.8");
        CHECK(gl::VersionLabel("0.3.8", "0.3.8") == "0.3.8");
        CHECK(gl::VersionLabel("0.3.8", "0.3.7") == "0.3.8 (running 0.3.7)");
        CHECK(gl::VersionTip("0.3.8", "") == "Hovercraft Audio 0.3.8.");
        const std::string tip = gl::VersionTip("0.3.8", "0.3.7");
        CHECK(tip.rfind("Hovercraft Audio 0.3.8. The Hovercraft Audio running now is 0.3.7", 0) == 0 && tip.find("off and on") != std::string::npos);
        // The ON/OFF switch is at the right of the cables: it said "the switch on the left" (audit of 1.2.0, GUI-9).
        CHECK(tip.find("left") == std::string::npos && tip.find("the ON/OFF switch at the right") != std::string::npos);
        // The number apps are given by ASIO's getDriverVersion follows the version text.
        int a = 0, b = 0, c = 0;
        CHECK(std::sscanf(AR_VERSION_TEXT, "%d.%d.%d", &a, &b, &c) == 3 && AR_VERSION_NUMBER == a * 10000 + b * 100 + c);
        CHECK(AR_VERSION_NUMBER_OF(0, 3, 8, 0) == 308 && AR_VERSION_NUMBER_OF(1, 12, 3, 0) == 11203);
    }

    // --- 1.0.0 bug round (2026-12-13): the window's findings W1-W11.

    // W1) A program whose name has a space (Serato DJ Pro) could not be brought
    // in by App sound: "sounds" was read up to the first space. Quoted by the
    // router now, unquoted up to " pid=" by an older one; the add command
    // passes the name whole, unquoted, as the router reads it.
    {
        std::vector<gl::SoundApp> apps;
        CHECK(gl::SoundAppsFromReply("sound app=\"serato dj pro\" pid=77 title=\"Serato DJ Pro\"\n"
                                     "sound app=\"chrome\" pid=3 title=\"Google Chrome\"\n",
                                     apps) &&
              apps.size() == 2 && apps[0].app == "serato dj pro" && apps[0].pid == 77 && apps[0].title == "Serato DJ Pro" &&
              apps[1].app == "chrome" && apps[1].pid == 3);
        CHECK(gl::SoundAppsFromReply("sound app=serato dj pro pid=77 title=\"Serato DJ Pro\"\nsound app=chrome pid=3 title=\"Chrome\"\n",
                                     apps) &&
              apps.size() == 2 && apps[0].app == "serato dj pro" && apps[0].pid == 77 && apps[0].title == "Serato DJ Pro" &&
              apps[1].app == "chrome");
        CHECK(gl::SoundMenuLabel(apps[0]) == "Serato DJ Pro");
        CHECK(gl::SoundAppProgram("sound app=virtual dj 2 pid=5") == "virtual dj 2" && gl::SoundAppProgram("sound app=obs64") == "obs64");
        const std::string req = gl::CaptureCommand(true, "serato dj pro");
        CHECK(req == "capture add serato dj pro" && gl::CaptureCommand(false, "serato dj pro") == "capture del serato dj pro");
        // The router's own reading of it (main.cpp's Handle: the rest after "add ").
        const std::string arg = req.substr(req.find(' ') + 1);
        CHECK(arg.rfind("add ", 0) == 0 && SoundAppName(arg.substr(4)) == "serato dj pro");
        gl::SoundBoxInfo si;
        CHECK(gl::SoundLine("sound slot=1 name=\"serato dj pro\" pid=5 state=\"plays\"", si) && si.name == "serato dj pro" && si.pid == 5);
        ar::Route sr;
        std::string e;
        CHECK(ar::ParseRoute("sound:serato dj pro/out/1-2 -> Ableton Live 12/in/3-4", sr, e) && sr.src.sound &&
              sr.src.app == "serato dj pro" && sr.dst.app == "Ableton Live 12");
    }

    // W2) A cable taken out of a '*' route: the apps that open later lose that
    // channel, which is said now ("the other apps on that route keep it" was
    // wrong for them); the level's tooltip says a '*' route is every app's.
    {
        const std::vector<gl::Node> boxes = {App("app:Live", "Live", 0, {}, {0, 1}), App("app:VirtualDJ", "VirtualDJ", 1, {}, {0, 1}),
                                             devOut};
        const std::vector<ar::Route> routes = {R("*/out/1-2 -> dev/out/1-2")};
        const gl::Cut cut = gl::WithoutCables(boxes, routes, {CableOf(gl::Resolve(routes, boxes), "app:VirtualDJ", 0, "dev:out", 0)});
        CHECK(cut.pinned && cut.narrowed.size() == 1 && cut.narrowed[0].route == "*/out/1-2 -> dev/out/1-2" &&
              cut.narrowed[0].pairs == (std::vector<std::pair<int, int>>{{0, 0}}));
        const std::string m = gl::DisconnectMessage(1, cut);
        CHECK(m.rfind("Disconnected 1 cable.", 0) == 0);
        CHECK(m.find("Apps that open later no longer get channel 1 from */out/1-2 -> dev/out/1-2.") != std::string::npos);
        CHECK(m.find("open now keep those channels") != std::string::npos && m.find("on that route keep it") == std::string::npos);
        // Alone on the route: nobody keeps it, and apps that open later still lose it.
        const std::vector<gl::Node> alone = {App("app:VirtualDJ", "VirtualDJ", 1, {}, {0, 1}), devOut};
        const gl::Cut one = gl::WithoutCables(alone, routes, {CableOf(gl::Resolve(routes, alone), "app:VirtualDJ", 1, "dev:out", 1)});
        const std::string m1 = gl::DisconnectMessage(1, one);
        CHECK(!one.pinned && m1.find("open now keep") == std::string::npos &&
              m1.find("Apps that open later no longer get channel 2 from */out/1-2 -> dev/out/1-2.") != std::string::npos);
        // No '*': nothing is said about apps that open later.
        const std::vector<ar::Route> plain = {R("VirtualDJ/out/1-2 -> dev/out/1-2")};
        const gl::Cut p = gl::WithoutCables(alone, plain, {CableOf(gl::Resolve(plain, alone), "app:VirtualDJ", 0, "dev:out", 0)});
        CHECK(p.narrowed.empty() && gl::DisconnectMessage(1, p) == "Disconnected 1 cable.");
        // Pairs that change channel, several of them, and a long list cut short.
        CHECK(gl::PairText({4, 6}) == "5\xE2\x86\x92" "7" && gl::PairText({0, 0}) == "1");
        gl::Cut many;
        many.narrowed.push_back({"*/out/1-8 -> dev/out/1-8", {{0, 0}, {1, 1}, {2, 2}, {3, 3}, {4, 4}, {5, 5}}});
        CHECK(gl::DisconnectMessage(6, many).find("no longer get channels 1, 2, 3, 4 and 2 more from */out/1-8 -> dev/out/1-8.") !=
              std::string::npos);
        // The level's tooltip.
        CHECK(gl::LevelTip(R("*/out/1-2 -> dev/out/1-2"), 1).find("for every app it matches") != std::string::npos);
        CHECK(gl::LevelTip(R("Ableton Live*/out/1-2 -> dev/out/1-2"), 1).find("for every app it matches") != std::string::npos);
        CHECK(gl::LevelTip(R("Live/out/1-2 -> dev/out/1-2"), 1).rfind("The level of this cable.", 0) == 0);
        CHECK(gl::LevelTip(R("Live/out/1-2 -> dev/out/1-2"), 2).find("all 2 cables") != std::string::npos);
    }

    // W3) What is said while a cable, several or a sound box is chosen: each
    // saying is numbered (the same words again too), so the chosen thing's row
    // shows what was said after the choice.
    {
        gl::MessageLine m;
        CHECK(m.empty() && m.seq == 0 && !gl::MessageIsNew(m, 0));
        const unsigned long chosen = m.seq;
        m = "Preset x was not saved: cannot write in C:\\x.";
        CHECK(gl::MessageIsNew(m, chosen) && m.text == "Preset x was not saved: cannot write in C:\\x.");
        const unsigned long again = m.seq;
        CHECK(!gl::MessageIsNew(m, again));
        m = std::string("Preset x was not saved: cannot write in C:\\x.");
        CHECK(gl::MessageIsNew(m, again));
    }

    // W6) Boxes never moved by hand: the apps in rows of six, rows as tall as
    // their tallest box; up to six, the one row of before. Fit to window may go below
    // 0.3 to fit them.
    {
        const auto g = gl::AppGrid({64, 100, 64, 64, 64, 64, 80, 64}, 1, 6, 230.0f, 10.0f, 24.0f);
        CHECK(g.size() == 8 && g[0].x == 230.0f && g[0].y == 10.0f && g[5].x == 6 * 230.0f && g[5].y == 10.0f);
        CHECK(g.size() == 8 && g[6].x == 230.0f && g[6].y == 10.0f + 100.0f + 24.0f && g[7].x == 460.0f && g[7].y == g[6].y);
        const auto few = gl::AppGrid({64, 300, 64}, 1, 6, 230.0f, 10.0f, 24.0f);
        CHECK(few.size() == 3 && few[0].y == 10.0f && few[2].y == 10.0f && few[2].x == 3 * 230.0f);
        CHECK(gl::GridColumnsUsed(8, 6) == 6 && gl::GridColumnsUsed(3, 6) == 3 && gl::GridColumnsUsed(0, 6) == 0);
        CHECK(gl::AppGrid({}, 0, 6, 230.0f, 10.0f, 24.0f).empty());
        const float fit = gl::FitZoom(1100.0f, 600.0f, 1880.0f, 2900.0f, 1.0f);
        CHECK(fit < 0.3f && fit >= gl::kZoomMin);
        CHECK(gl::FitZoom(1100.0f, 600.0f, 300.0f, 200.0f, 1.0f) == gl::kFitZoomMax);
        CHECK(gl::FitZoom(100.0f, 100.0f, 1e6f, 1e6f, 1.0f) == gl::kZoomMin);
    }

    // W7b) A new box never lands on another one. GitHub issue #1 (2026-12-21):
    // "Device out" had been moved by hand to column 1; a new app's box went to
    // column 1 as well and was drawn under it, so only its cables showed.
    {
        const std::vector<gl::Area> taken = {{230.0f, 10.0f, 150.0f, 64.0f}};  // the moved "Device out"
        const gl::GridSpot at = gl::Unblocked({230.0f, 10.0f}, 150.0f, 80.0f, taken, 24.0f);
        CHECK(at.x == 230.0f && at.y == 10.0f + 64.0f + 24.0f);
        CHECK(!gl::Overlap({at.x, at.y, 150.0f, 80.0f}, taken[0]));
        // Partly over it (a box moved a little) counts too.
        const gl::GridSpot part = gl::Unblocked({200.0f, 40.0f}, 150.0f, 80.0f, taken, 24.0f);
        CHECK(part.y == 98.0f);
        // Free room: it stays where it was going.
        const gl::GridSpot room = gl::Unblocked({460.0f, 10.0f}, 150.0f, 80.0f, taken, 24.0f);
        CHECK(room.x == 460.0f && room.y == 10.0f);
        // Several in a column: below the lowest of them it overlaps, one after the other.
        const std::vector<gl::Area> stack = {{0.0f, 10.0f, 150.0f, 64.0f}, {0.0f, 98.0f, 150.0f, 300.0f}};
        const gl::GridSpot low = gl::Unblocked({0.0f, 10.0f}, 150.0f, 64.0f, stack, 24.0f);
        CHECK(low.y == 98.0f + 300.0f + 24.0f);
        // Side by side is not over.
        CHECK(!gl::Overlap({0.0f, 0.0f, 150.0f, 64.0f}, {150.0f, 0.0f, 150.0f, 64.0f}));
    }

    // W8) Connecting a program open twice: both copies get the cable, said as
    // Disconnect says it.
    {
        const std::vector<gl::Node> boxes = {devIn, App("app:VirtualDJ", "VirtualDJ", 0, {0, 1}, {0, 1}),
                                             App("app:VirtualDJ#2", "VirtualDJ", 1, {0, 1}, {0, 1}), App("app:Live", "Live", 2, {0, 1}, {0, 1}),
                                             devOut};
        CHECK(gl::PairsShared(boxes, {{{"app:VirtualDJ#2", true, 0}, {"dev:out", false, 0}}}));
        CHECK(gl::PairsShared(boxes, {{{"dev:in", true, 0}, {"app:VirtualDJ", false, 1}}}));
        CHECK(!gl::PairsShared(boxes, {{{"dev:in", true, 0}, {"app:Live", false, 0}}, {{"app:Live", true, 1}, {"dev:out", false, 1}}}));
        CHECK(gl::ConnectMessage(1, 1, true) == "Connected 1 cable. Two copies of one program share their cables.");
        CHECK(gl::ConnectMessage(2, 2, false) == "Connected 2 cables.");
        CHECK(gl::ConnectMessage(1, 2, false) == "Connected 1 of 2 cables.");
    }

    // W9) An app whose name holds " #" ("Synth #2") could never be cabled: the
    // line was cut there as a comment. A comment still begins at the start of
    // a line, and after a space when no port follows or a whole route is before it.
    {
        std::vector<std::string> errs;
        auto rs = ar::ParseRoutes("Synth #2/out/1-2 -> dev/out/1-2\n", errs);
        CHECK(errs.empty() && rs.size() == 1 && rs[0].src.app == "Synth #2");
        rs = ar::ParseRoutes("Synth #2/out/1-2 -> dev/out/1-2  # note\n", errs);
        CHECK(errs.empty() && rs.size() == 1 && rs[0].src.app == "Synth #2" && rs[0].gainDb == 0.0f);
        rs = ar::ParseRoutes("# only a comment\n", errs);
        CHECK(errs.empty() && rs.empty());
        rs = ar::ParseRoutes("  # Synth #2/out/1-2 -> dev/out/1-2\n", errs);  // a route put aside
        CHECK(errs.empty() && rs.empty());
        rs = ar::ParseRoutes("dev/in/1-2 -> Synth #2/in/1-2  -6  # main L/R\n", errs);
        CHECK(errs.empty() && rs.size() == 1 && rs[0].dst.app == "Synth #2" && rs[0].gainDb == -6.0f);
        // The router saves routes as text and reads them back: the name stays whole.
        CHECK(rs.size() == 1 && ar::ParseRoutes(ar::RoutesText(rs), errs).size() == 1 && errs.empty());
        // ...and the window draws its cable.
        const std::vector<gl::Node> boxes = {App("app:Synth #2", "Synth #2", 0, {}, {0, 1}), devOut};
        CHECK(gl::Resolve(ar::ParseRoutes("Synth #2/out/1-2 -> dev/out/1-2\n", errs), boxes).size() == 2);
    }

    // W10, E12) What a refusal says: the router's words, "did not answer" only
    // when nothing came back; a router that could not be started says Windows'
    // reason, and an antivirus as the likely cause when the file is gone or refused.
    {
        CHECK(gl::TurnOffProblem("") == "Hovercraft Audio did not answer: it is still on.");
        CHECK(gl::TurnOffProblem("error busy\n") == "Hovercraft Audio did not turn off: busy");
        CHECK(gl::ReplyProblem("Update", "error the download failed\n") == "Update: the download failed");
        CHECK(gl::ReplyProblem("Start with Windows", "error cannot write autostart.txt\n") == "Start with Windows: cannot write autostart.txt");
        CHECK(gl::ReplyProblem("Update", "") == "Update: Hovercraft Audio did not answer.");
        const std::string missing = gl::StartFailedMessage(ERROR_FILE_NOT_FOUND, "The system cannot find the file specified.\r\n");
        CHECK(missing.find("hovercraft_audio.exe is missing") != std::string::npos &&
              missing.find("(Windows error 2: The system cannot find the file specified).") != std::string::npos &&
              missing.find("antivirus") != std::string::npos);
        const std::string denied = gl::StartFailedMessage(ERROR_ACCESS_DENIED, "Access is denied.");
        CHECK(denied.find("missing") == std::string::npos && denied.find("(Windows error 5: Access is denied).") != std::string::npos &&
              denied.find("antivirus") != std::string::npos);
        const std::string other = gl::StartFailedMessage(ERROR_NOT_ENOUGH_MEMORY, "");
        CHECK(other.find("antivirus") == std::string::npos && other.find("missing") == std::string::npos &&
              other.find("(Windows error 8).") != std::string::npos);
    }

    // W11) A preset that cannot be put in place says Windows' error for that,
    // not the one the clean-up after it left.
    {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        const std::filesystem::path dir = std::filesystem::path(tmp) / (L"ar_gui_w11_" + std::to_wstring(GetCurrentProcessId()));
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        const std::filesystem::path file = gl::PresetFile(dir, "taken");
        std::filesystem::create_directories(file, ec);  // a folder where the preset's file goes
        std::string why;
        CHECK(!gl::WritePreset(file, "dev/in/1 -> */in/1\n", why) && why.find("(error 5)") != std::string::npos);
        CHECK(!std::filesystem::exists(file.wstring() + L".new"));
        std::filesystem::remove_all(dir, ec);
    }
    // The Settings tab (owner, 2026-12-13): the router's "settings" line read,
    // and Save sending only what changed.
    {
        gl::ChosenSettings c;
        CHECK(!gl::SettingsLine("device name=\"x\" rate=48000", c) && !c.known);
        CHECK(gl::SettingsLine("settings rate=44100 frames=256 capture=1 rates=\"44100,48000,96000\" note=\"'Focusrite' does not take 44100 Hz\"", c));
        CHECK(c.known && c.rate == 44100 && c.frames == 256 && c.capture && c.rates.size() == 3 && c.rates[2] == 96000 &&
              c.note == "'Focusrite' does not take 44100 Hz");
        CHECK(gl::SettingsLine("settings rate=0 frames=0 capture=0 rates=\"\" note=\"\"", c) && c.rate == 0 && c.frames == 0 &&
              !c.capture && c.rates.empty() && c.note.empty());
        gl::ChosenSettings now;
        now.known = true;
        now.rate = 48000;
        now.frames = 0;
        now.capture = false;
        CHECK(gl::SettingsCommand(now, 48000, 0, false, true).empty());
        CHECK(gl::SettingsCommand(now, 44100, 0, false, true) == "config rate=44100");
        CHECK(gl::SettingsCommand(now, 0, 256, true, true) == "config rate=0 frames=256 capture=1");
        // An interface's inputs are always there: no microphone switch for it.
        CHECK(gl::SettingsCommand(now, 48000, 0, true, false).empty());
        CHECK(gl::FramesText(480, 48000) == "480 frames (10.0 ms)" && gl::FramesText(256, 0) == "256 frames");
    }
    // Smaller buffers on Windows sound (1.2.2; owner, 2026-12-28, after a review:
    // "the lowest buffer was 480 ... while Windows Audio goes down much more").
    // The sizes Windows shares carry a tick; smaller ones take the device for
    // Hovercraft Audio alone and are asked about first.
    {
        using K = gl::BufferKind;
        // A built-in chip, shared: Windows gives 480 alone. With the router of
        // 1.2.2 (it says what Windows shares: smin, smax) the smaller sizes are
        // offered as "alone", 480 has the tick, nothing larger is offered.
        CHECK(gl::BufferKindOf(480, false, 480, 480, 480, 480) == K::Shared);
        CHECK(gl::BufferKindOf(128, false, 480, 480, 480, 480) == K::Alone);
        CHECK(gl::BufferKindOf(64, false, 480, 480, 480, 480) == K::Alone);
        CHECK(gl::BufferKindOf(512, false, 480, 480, 480, 480) == K::No);
        // The same device held alone: it allows any size now (fmin, fmax 0), and
        // the tick still sits where Windows shares.
        CHECK(gl::BufferKindOf(480, false, 0, 0, 480, 480) == K::Shared);
        CHECK(gl::BufferKindOf(144, false, 0, 0, 480, 480) == K::Alone);
        CHECK(gl::BufferKindOf(1024, false, 0, 0, 480, 480) == K::No);
        // A driver that shares small sizes too (128..480): those have the tick.
        CHECK(gl::BufferKindOf(128, false, 128, 480, 128, 480) == K::Shared);
        CHECK(gl::BufferKindOf(256, false, 128, 480, 128, 480) == K::Shared);
        CHECK(gl::BufferKindOf(96, false, 128, 480, 128, 480) == K::Alone);
        // An older router (no smin): the list as it was, nothing "alone".
        CHECK(gl::BufferKindOf(480, false, 480, 480, 0, 0) == K::Shared);
        CHECK(gl::BufferKindOf(128, false, 480, 480, 0, 0) == K::No);
        CHECK(gl::BufferKindOf(128, false, 0, 0, 0, 0) == K::Shared);  // nothing known: every size, as before
        // An interface: its own sizes, no tick and nothing to warn of.
        CHECK(gl::BufferKindOf(128, true, 16, 1024, 0, 0) == K::Plain);
        CHECK(gl::BufferKindOf(2048, true, 16, 1024, 0, 0) == K::No);
        CHECK(gl::BufferKindOf(128, true, 0, 0, 480, 480) == K::Plain);

        // The device's own smallest when held alone (a laptop's Realtek chip: 3 ms,
        // 144 frames): smaller sizes became that one, so they are not offered.
        CHECK(gl::BufferKindOf(144, false, 480, 480, 480, 480, 144) == K::Alone);
        CHECK(gl::BufferKindOf(128, false, 480, 480, 480, 480, 144) == K::No);
        CHECK(gl::BufferKindOf(256, false, 480, 480, 480, 480, 144) == K::Alone);
        CHECK(gl::BufferKindOf(480, false, 480, 480, 480, 480, 144) == K::Shared);
        // ...and it is in the list even when it is none of the usual sizes.
        const std::vector<int> usual = gl::BufferSizes(480, 144), odd = gl::BufferSizes(441, 133);
        CHECK(usual.size() == 11 && usual.front() == 64 && usual.back() == 2048);
        CHECK(odd.size() == 12 && std::find(odd.begin(), odd.end(), 133) != odd.end() && std::is_sorted(odd.begin(), odd.end()));
        CHECK(gl::BufferSizes(0, 133).size() == 11 && gl::BufferSizes(128, 144).size() == 11);  // an older router; nothing below what is shared

        CHECK(gl::BufferText(128, 48000, true) == "128 frames (2.7 ms), alone");
        CHECK(gl::BufferText(480, 48000, false) == "480 frames (10.0 ms)");

        // The warning names what it costs: the very thing sharing was chosen for.
        const std::string w = gl::AloneWarning(128, 48000, 480);
        CHECK(w.find("480 frames (10.0 ms)") != std::string::npos && w.find("128 frames (2.7 ms)") != std::string::npos);
        CHECK(w.find("for itself alone") != std::string::npos && w.find("other programs") != std::string::npos &&
              w.find("silent") != std::string::npos && w.find("with a tick") != std::string::npos);

        // The line under the field.
        CHECK(gl::BufferHint(false, 480, 480, 480, 480, 48000).find("here 480 frames (10.0 ms) only") != std::string::npos);
        CHECK(gl::BufferHint(false, 480, 480, 480, 480, 48000).find("for Hovercraft Audio alone") != std::string::npos);
        CHECK(gl::BufferHint(false, 128, 480, 128, 480, 48000).find("128 frames (2.7 ms) and larger") != std::string::npos);
        CHECK(gl::BufferHint(false, 480, 480, 0, 0, 48000).find("needs an interface's own ASIO driver") != std::string::npos);  // an older router
        CHECK(gl::BufferHint(true, 16, 1024, 0, 0, 48000).find("the interface may round it") != std::string::npos);

        // The router's words about it, read; Save sends the way with the buffer.
        gl::ChosenSettings c;
        CHECK(gl::SettingsLine("settings rate=0 frames=128 capture=1 rates=\"44100,48000\" note=\"\" alone=1 smin=480 smax=480 amin=144 "
                               "alonenow=0 alonenote=\"'Speakers (Realtek(R) Audio)': exclusive mode is turned off in Windows' sound settings\"", c));
        CHECK(c.alone && c.smin == 480 && c.smax == 480 && c.amin == 144 && !c.aloneNow && c.frames == 128 &&
              c.aloneNote == "'Speakers (Realtek(R) Audio)': exclusive mode is turned off in Windows' sound settings");
        CHECK(gl::SettingsLine("settings rate=0 frames=0 capture=0 rates=\"\" note=\"\"", c) && !c.alone && c.smin == 0 && !c.aloneNow &&
              c.aloneNote.empty());  // an older router's line
        gl::ChosenSettings now;
        now.known = true;
        CHECK(gl::SettingsCommand(now, 0, 128, false, true, true) == "config frames=128 mode=auto");
        now.frames = 128;
        now.alone = true;
        CHECK(gl::SettingsCommand(now, 0, 128, false, true, true).empty());
        CHECK(gl::SettingsCommand(now, 0, 0, false, true, false) == "config frames=0 mode=shared");  // a size with a tick again
        CHECK(gl::SettingsCommand(now, 0, 64, false, true, true) == "config frames=64");
        now.alone = false;
        CHECK(gl::SettingsCommand(now, 0, 256, false, false, true) == "config frames=256");  // an interface: never

        // What came of it, under the field.
        gl::ChosenSettings s;
        CHECK(gl::AloneLine(s, 480, 48000).text.empty());  // not chosen: nothing
        s.alone = true;
        s.frames = 128;
        CHECK(gl::AloneLine(s, 480, 48000).text.empty());  // chosen, the router has not said yet
        s.aloneNow = true;
        gl::AloneSaid said = gl::AloneLine(s, 128, 48000);
        CHECK(!said.warn && said.text.find("for itself") != std::string::npos && said.text.find("took") == std::string::npos);
        said = gl::AloneLine(s, 144, 48000);  // the device's smallest is 3 ms
        CHECK(!said.warn && said.text.find("The device took 144 frames (3.0 ms), the nearest it has to 128.") != std::string::npos);
        s.aloneNow = false;
        s.aloneNote = "'Speakers (Realtek(R) Audio)': exclusive mode is turned off in Windows' sound settings";
        said = gl::AloneLine(s, 480, 48000);
        CHECK(said.warn && said.text.find("it plays shared, at 480 frames (10.0 ms)") != std::string::npos &&
              said.text.find("Allow applications to take exclusive control of this device") != std::string::npos &&
              said.text.find("Try again") != std::string::npos);
        s.aloneNote = "'Speakers' is held by another program in exclusive mode";
        said = gl::AloneLine(s, 480, 48000);
        CHECK(said.warn && said.text.find("another program holds the device") != std::string::npos &&
              said.text.find("Close the program") != std::string::npos);
        s.aloneNote = "'Speakers' does not take 44100 Hz in exclusive mode (0x88890008)";
        said = gl::AloneLine(s, 480, 48000);
        CHECK(said.warn && said.text.find("does not take this sample rate") != std::string::npos &&
              said.text.find("Windows' own") != std::string::npos);
        s.aloneNote = "something else";
        CHECK(gl::AloneLine(s, 480, 48000).text.find("(something else)") != std::string::npos);
        CHECK(gl::AloneLine(s, 480, 48000).again);  // Windows did not give it: "Try again" is offered

        // Held alone, the device does not keep time at this buffer (the studio's
        // interface through its Windows driver, 2026-12-29: 1684 periods lost in
        // 10 seconds at 144 frames, and only the Log said so): the Settings say
        // it, and what to do. One lost period in minutes (a laptop's own chip)
        // is not that.
        gl::ChosenSettings lost;
        CHECK(gl::SettingsLine("settings rate=0 frames=144 capture=1 rates=\"48000\" note=\"\" alone=1 smin=480 smax=480 amin=144 "
                               "alonenow=1 alonenote=\"\" alonelost=1684", lost));
        CHECK(lost.aloneNow && lost.aloneLost == 1684 && lost.aloneNote.empty());
        CHECK(gl::AloneLosing(lost));
        said = gl::AloneLine(lost, 144, 48000);
        CHECK(said.warn && !said.again);  // nothing to ask Windows again for
        CHECK(said.text.find("does not keep time at 144 frames (3.0 ms)") != std::string::npos);
        CHECK(said.text.find("1684 periods lost in the last 10 seconds") != std::string::npos);
        CHECK(said.text.find("Choose a bigger buffer") != std::string::npos && said.text.find("with a tick") != std::string::npos);
        CHECK(said.text.find("for itself") == std::string::npos);  // in place of the plain line
        lost.aloneLost = 1;  // one in the last 10 seconds: the plain line
        CHECK(!gl::AloneLosing(lost));
        said = gl::AloneLine(lost, 144, 48000);
        CHECK(!said.warn && !said.again && said.text.find("for itself") != std::string::npos);
        lost.aloneLost = gl::kAloneLostMany;  // one a second: said
        CHECK(gl::AloneLosing(lost) && gl::AloneLine(lost, 144, 48000).warn);
        lost.aloneLost = gl::kAloneLostMany - 1;
        CHECK(!gl::AloneLosing(lost));
        lost.aloneLost = 500;
        lost.aloneNow = false;  // not alone (shared): the count is of nothing
        CHECK(!gl::AloneLosing(lost));
        lost.aloneNow = true;
        lost.alone = false;  // not chosen
        CHECK(!gl::AloneLosing(lost) && gl::AloneLine(lost, 144, 48000).text.empty());
        // An older router's line has no such field: nothing lost.
        CHECK(gl::SettingsLine("settings rate=0 frames=144 capture=1 rates=\"\" note=\"\" alone=1 smin=480 smax=480 amin=144 alonenow=1 alonenote=\"\"", lost) &&
              lost.aloneLost == 0 && !gl::AloneLosing(lost));
        // A reason that only looks like the field does not become the count.
        CHECK(gl::SettingsLine("settings rate=0 frames=144 capture=1 rates=\"\" note=\"\" alone=1 smin=480 smax=480 amin=144 alonenow=0 "
                               "alonenote=\"exclusive mode is turned off\" alonelost=0", lost) &&
              lost.aloneLost == 0 && lost.aloneNote == "exclusive mode is turned off");
    }
    // L1) Cable links (owner, 2026-12-20): linking VirtualDJ's L and R to the
    // speakers gives each its own route at its own level; a link level adds to
    // both; unlinking keeps the sound; the link rides along in undo and presets.
    {
        const std::vector<gl::Node> boxes = {App("app:virtualdj", "virtualdj", 0, {0, 1}, {0, 1}), devOut};
        const std::vector<ar::Route> routes = {R("virtualdj/out/1-2 -> dev/out/1-2  -2")};
        const auto cables = gl::Resolve(routes, boxes);
        CHECK(cables.size() == 2 && cables[0].route == 0 && cables[1].route == 0);
        const gl::Cable l = CableOf(cables, "app:virtualdj", 0, "dev:out", 0);
        const gl::Cable r = CableOf(cables, "app:virtualdj", 1, "dev:out", 1);
        CHECK(gl::CableKey(boxes, l) == "virtualdj/out:1>dev/out:1" && gl::CableKey(boxes, r) == "virtualdj/out:2>dev/out:2");
        // Linked: one route each, own levels kept (L -2, R -2), then R alone to 0.
        const auto own = gl::WithOwnLevels(boxes, routes, {l, r}, {-2.0f, -2.0f});
        const auto t = Texts(own);
        CHECK(own.size() == 2 && Has(t, "virtualdj/out/1 -> dev/out/1  -2") && Has(t, "virtualdj/out/2 -> dev/out/2  -2"));
        const auto c2 = gl::Resolve(own, boxes);
        CHECK(CableOf(c2, "app:virtualdj", 0, "dev:out", 0).route != CableOf(c2, "app:virtualdj", 1, "dev:out", 1).route);
        // The link at -6: each cable is its own level plus the link's.
        const auto linked = gl::WithOwnLevels(boxes, own, {CableOf(c2, "app:virtualdj", 0, "dev:out", 0), CableOf(c2, "app:virtualdj", 1, "dev:out", 1)},
                                              {-2.0f - 6.0f, 0.0f - 6.0f});
        const auto t2 = Texts(linked);
        CHECK(linked.size() == 2 && Has(t2, "virtualdj/out/1 -> dev/out/1  -8") && Has(t2, "virtualdj/out/2 -> dev/out/2  -6"));
        // Levels stay within the slider's limits.
        const auto loud = gl::WithOwnLevels(boxes, own, {CableOf(c2, "app:virtualdj", 0, "dev:out", 0)}, {30.0f});
        CHECK(Has(Texts(loud), "virtualdj/out/1 -> dev/out/1  12"));
        // Kept as comment lines: the router skips them, the window reads them back.
        std::vector<gl::Link> links(1);
        links[0].gainDb = -6.0f;
        links[0].members = {gl::CableKey(boxes, l), gl::CableKey(boxes, r)};
        const std::string text = RoutesText(linked) + gl::LinksText(links);
        std::vector<std::string> errors;
        CHECK(ar::ParseRoutes(text, errors).size() == 2 && errors.empty());
        const auto back = gl::ParseLinks(text);
        CHECK(back.size() == 1 && back[0].gainDb == -6.0f && back[0].members == links[0].members);
        CHECK(gl::LinkOf(back, "virtualdj/out:2>dev/out:2") == 0 && gl::LinkOf(back, "virtualdj/out:3>dev/out:3") == -1);
        // An app name with spaces, and a line with one cable only, are read right.
        const auto spaced = gl::ParseLinks("# link\t-1.5\tAbleton Live 12 Suite/out:1>dev/out:1\tAbleton Live 12 Suite/out:2>dev/out:2\r\n# link\t0\tx/out:1>dev/out:1\n");
        CHECK(spaced.size() == 1 && spaced[0].gainDb == -1.5f && spaced[0].members[1] == "Ableton Live 12 Suite/out:2>dev/out:2");
        // Disconnecting a linked cable takes it out; a link of one cable ends.
        CHECK(gl::WithoutMembers(links, {"virtualdj/out:1>dev/out:1"}).empty());
        std::vector<gl::Link> three(1);
        three[0].members = {"a/out:1>dev/out:1", "a/out:2>dev/out:2", "a/out:3>dev/out:3"};
        const auto two = gl::WithoutMembers(three, {"a/out:2>dev/out:2"});
        CHECK(two.size() == 1 && two[0].members.size() == 2);
        // The link level moves its routes even with the app closed (no cables drawn).
        CHECK(gl::RouteKey(linked[0]) == "virtualdj/out:1>dev/out:1" && gl::RouteKey(R("virtualdj/out/1-2 -> dev/out/1-2")).empty());
        const auto moved = gl::WithLinkLevel(linked, links[0], -6.0f, -10.0f);
        const auto t3 = Texts(moved);
        CHECK(Has(t3, "virtualdj/out/1 -> dev/out/1  -12") && Has(t3, "virtualdj/out/2 -> dev/out/2  -10"));
        const auto other = gl::WithLinkLevel({R("vlc/out/1 -> dev/out/1  -3")}, links[0], -6.0f, -10.0f);
        CHECK(other[0].gainDb == -3.0f);
    }
    // GUI-1 (audit of 1.2.0): a link moved into the slider's end and back gives
    // every cable the level it had. A cable's own level was never kept, only
    // worked out as its route's level less the link's: at -60 or +12 dB it was
    // lost, and with the link back at 0 dB a cable of -10 dB played at 0 dB, and
    // one of -30 dB at 0 dB too.
    {
        const std::string k1 = "virtualdj/out:1>dev/out:1", k2 = "virtualdj/out:2>dev/out:2";
        const std::vector<ar::Route> routes = {R("virtualdj/out/1 -> dev/out/1  -10"), R("virtualdj/out/2 -> dev/out/2  -30")};
        // As the window does it: the link's line with the own levels after it,
        // then the link's slider moved, each time from the routes the router has.
        std::vector<gl::Link> links = gl::ParseLinks("# link\t0\t" + k1 + "\t" + k2 + "\n# linkown\t-10\t-30\n");
        CHECK(links.size() == 1 && links[0].members == (std::vector<std::string>{k1, k2}) && links[0].gainDb == 0.0f);
        std::vector<ar::Route> now = routes;
        auto moveTo = [&](float db) {
            const float old = links[0].gainDb;
            links[0].gainDb = gl::LevelToSend(db);
            now = gl::WithLinkLevel(now, links[0], old, links[0].gainDb);
        };
        moveTo(-60.0f);
        CHECK(Texts(now) == (std::vector<std::string>{"virtualdj/out/1 -> dev/out/1  -60", "virtualdj/out/2 -> dev/out/2  -60"}));
        moveTo(0.0f);
        CHECK(Texts(now) == Texts(routes));
        // The cable's own slider shows the same before, with the link at the end, and after.
        CHECK(gl::OwnLevel(links[0], k1, now[0].gainDb) == -10.0f && gl::OwnLevel(links[0], k2, now[1].gainDb) == -30.0f);
        moveTo(-60.0f);
        CHECK(gl::OwnLevel(links[0], k1, now[0].gainDb) == -10.0f && gl::OwnLevel(links[0], k2, now[1].gainDb) == -30.0f);
        CHECK(!gl::SyncOwnLevels(links, now));  // (the router has what the window sent: nothing to work out)
        moveTo(0.0f);
        CHECK(Texts(now) == Texts(routes));
        CHECK(gl::OwnLevel(links[0], k1, now[0].gainDb) == -10.0f && gl::OwnLevel(links[0], k2, now[1].gainDb) == -30.0f);
        // Part of the way is enough to meet the end: -30 with the link at -40.
        moveTo(-40.0f);
        CHECK(now[0].gainDb == -50.0f && now[1].gainDb == -60.0f);
        moveTo(0.0f);
        CHECK(Texts(now) == Texts(routes));
        // The mirror at the top: +6 and 0 dB, the link to +12 and back.
        const std::vector<ar::Route> loud = {R("virtualdj/out/1 -> dev/out/1  6"), R("virtualdj/out/2 -> dev/out/2")};
        links = gl::ParseLinks("# link\t0\t" + k1 + "\t" + k2 + "\n# linkown\t6\t0\n");
        now = loud;
        moveTo(12.0f);
        CHECK(now[0].gainDb == 12.0f && now[1].gainDb == 12.0f && gl::OwnLevel(links[0], k1, 12.0f) == 6.0f);
        moveTo(0.0f);
        CHECK(Texts(now) == Texts(loud) && gl::OwnLevel(links[0], k1, now[0].gainDb) == 6.0f);
        // A cable's own level set while the link holds it at the end is kept as
        // it was set (the one cable's row: only the sum sent is held).
        moveTo(-60.0f);
        gl::SetOwnLevel(links[0], k1, -20.0f);
        now[0].gainDb = gl::LevelToSend(-20.0f + links[0].gainDb);
        CHECK(now[0].gainDb == -60.0f && !gl::SyncOwnLevels(links, now) && gl::OwnLevel(links[0], k1, now[0].gainDb) == -20.0f);
        moveTo(0.0f);
        CHECK(now[0].gainDb == -20.0f && now[1].gainDb == 0.0f);

        // The own levels ride along with the link's line: in the ini, presets and
        // undo steps; the router skips both lines.
        links = gl::ParseLinks("# link\t-6\t" + k1 + "\t" + k2 + "\n# linkown\t-10\t-30\n");
        const std::string text = gl::LinksText(links);
        CHECK(text == "# link\t-6\t" + k1 + "\t" + k2 + "\n# linkown\t-10\t-30\n");
        const auto again = gl::ParseLinks(RoutesText(routes) + text);
        CHECK(again.size() == 1 && again[0].gainDb == -6.0f && again[0].members == links[0].members &&
              again[0].own == (std::vector<float>{-10.0f, -30.0f}));
        std::vector<std::string> errors;
        CHECK(ar::ParseRoutes(RoutesText(routes) + text, errors).size() == 2 && errors.empty());
        // (A window of 1.2.0 or older reads only lines that begin "# link<tab>": the own levels' line is none.)
        CHECK(std::string("# linkown\t-10\t-30").rfind("# link\t", 0) != 0);
        // A file of 1.2.0 or older has no such line: it loads as before, the own
        // level worked out as the route's level less the link's.
        std::vector<gl::Link> old = gl::ParseLinks("# link\t-6\t" + k1 + "\t" + k2 + "\n");
        CHECK(old.size() == 1 && old[0].own.empty() && gl::LinksText(old) == "# link\t-6\t" + k1 + "\t" + k2 + "\n");
        const std::vector<ar::Route> played = {R("virtualdj/out/1 -> dev/out/1  -16"), R("virtualdj/out/2 -> dev/out/2  -36")};
        CHECK(gl::OwnLevel(old[0], k1, -16.0f) == -10.0f);
        CHECK(Texts(gl::WithLinkLevel(played, old[0], -6.0f, -10.0f)) ==
              (std::vector<std::string>{"virtualdj/out/1 -> dev/out/1  -20", "virtualdj/out/2 -> dev/out/2  -40"}));
        CHECK(gl::SyncOwnLevels(old, played) && old[0].own == (std::vector<float>{-10.0f, -30.0f}) && !gl::SyncOwnLevels(old, played));
        // Lines that are not a link's own levels change nothing: another number
        // of them, one not right after its link, one not known ("?").
        CHECK(gl::ParseLinks("# link\t0\t" + k1 + "\t" + k2 + "\n# linkown\t-10\n")[0].own.empty());
        CHECK(gl::ParseLinks("# link\t0\t" + k1 + "\t" + k2 + "\ndev/in/1 -> */in/1\n# linkown\t-10\t-30\n")[0].own.empty());
        const auto part = gl::ParseLinks("# link\t0\t" + k1 + "\t" + k2 + "\n# linkown\t?\t-30\n");
        CHECK(part[0].own.size() == 2 && !std::isfinite(part[0].own[0]) && part[0].own[1] == -30.0f &&
              gl::OwnLevel(part[0], k1, -7.0f) == -7.0f && gl::LinksText(part).find("# linkown\t?\t-30\n") != std::string::npos);

        // Routes changed from outside the window (hovercraft_audio_ctl): the
        // router is the one to believe, and that cable's own level is worked out
        // again; the other cable keeps its own.
        links = gl::ParseLinks("# link\t0\t" + k1 + "\t" + k2 + "\n# linkown\t-10\t-30\n");
        const std::vector<ar::Route> outside = {R("virtualdj/out/1 -> dev/out/1  -3"), R("virtualdj/out/2 -> dev/out/2  -30")};
        CHECK(gl::SyncOwnLevels(links, outside) && links[0].own == (std::vector<float>{-3.0f, -30.0f}));
        CHECK(!gl::SyncOwnLevels(links, outside));
        // ...a level below the slider (the router takes -96): read once, not again and again.
        const std::vector<ar::Route> deep = {R("virtualdj/out/1 -> dev/out/1  -90"), R("virtualdj/out/2 -> dev/out/2  -30")};
        CHECK(gl::SyncOwnLevels(links, deep) && links[0].own[0] == -90.0f && !gl::SyncOwnLevels(links, deep));
        // ...a cable whose route is gone keeps the own level it has.
        CHECK(!gl::SyncOwnLevels(links, {R("virtualdj/out/2 -> dev/out/2  -30")}) && links[0].own[0] == -90.0f);
        // A cable taken out of a link takes its own level with it.
        std::vector<gl::Link> three = gl::ParseLinks("# link\t0\ta/out:1>dev/out:1\ta/out:2>dev/out:2\ta/out:3>dev/out:3\n# linkown\t-1\t-2\t-3\n");
        const auto two = gl::WithoutMembers(three, {"a/out:2>dev/out:2"});
        CHECK(two.size() == 1 && two[0].members == (std::vector<std::string>{"a/out:1>dev/out:1", "a/out:3>dev/out:3"}) &&
              two[0].own == (std::vector<float>{-1.0f, -3.0f}));
    }
    // GUI-7 (audit of 1.2.0): the cables of two copies of one program are one
    // route to the router. Linked as drawn (the cables of both copies chosen),
    // that route was written twice, and played twice as loud.
    {
        const std::vector<gl::Node> boxes = {App("app:VirtualDJ", "VirtualDJ", 0, {0}, {0, 1}), App("app:VirtualDJ#2", "VirtualDJ", 2, {0}, {0, 1}),
                                             devOut};
        const std::vector<ar::Route> routes = {R("VirtualDJ/out/1-2 -> dev/out/1-2  -4")};
        const auto cables = gl::Resolve(routes, boxes);
        CHECK(cables.size() == 4);
        const auto own = gl::WithOwnLevels(boxes, routes, cables, {-4.0f, -4.0f, -4.0f, -4.0f});
        CHECK(Texts(own).size() == 2 && Has(Texts(own), "VirtualDJ/out/1 -> dev/out/1  -4") && Has(Texts(own), "VirtualDJ/out/2 -> dev/out/2  -4"));
        // The link's cables: one for each the router tells apart.
        const auto distinct = gl::DistinctCables(boxes, cables);
        CHECK(distinct.size() == 2 && gl::CableKey(boxes, distinct[0]) != gl::CableKey(boxes, distinct[1]));
        // The same cable of both copies is one cable: nothing to link.
        CHECK(gl::DistinctCables(boxes, {CableOf(cables, "app:VirtualDJ", 0, "dev:out", 0), CableOf(cables, "app:VirtualDJ#2", 0, "dev:out", 0)}).size() == 1);
        // One copy's cables alone are as they were.
        const auto one = gl::WithOwnLevels(boxes, routes, {CableOf(cables, "app:VirtualDJ", 0, "dev:out", 0), CableOf(cables, "app:VirtualDJ", 1, "dev:out", 1)},
                                           {-4.0f, -1.0f});
        CHECK(Texts(one).size() == 2 && Has(Texts(one), "VirtualDJ/out/1 -> dev/out/1  -4") && Has(Texts(one), "VirtualDJ/out/2 -> dev/out/2  -1"));
    }
    // A refused sample rate (owner, 2026-12-20): what the window and the log say.
    {
        CHECK(ar::AskedRateLine("FL Studio", 44100, 48000) == "FL Studio asks for 44100 Hz; Hovercraft Audio plays at 48000 Hz.");
        const std::string help = ar::AskedRateHelp("FL Studio", 44100, 48000);
        CHECK(help.find("Set FL Studio to 48000 Hz") == 0 && help.find("choose 44100 Hz in Hovercraft Audio's Settings tab") != std::string::npos);
        CHECK(gl::Num("app slot=0 name=\"FL Studio\" pid=7 state=running late=0 cycles=1 inmask=3 outmask=3 asked=44100", "asked") == 44100);
        CHECK(gl::Num("app slot=0 name=\"FL Studio\" pid=7 state=running late=0 cycles=1 inmask=3 outmask=3", "asked") == 0);
    }
    // W7c) Device in at the left corner, Device out at the right corner, both at
    // the top, apps between, no box on another (owner, 2026-12-21).
    {
        using LB = gl::LayoutBox;
        auto box = [](LB::Kind k, float x, float y, float h, bool moved = false) {
            LB b;
            b.kind = k;
            b.a = {x, y, 150.0f, h};
            b.moved = moved;
            return b;
        };
        auto noOverlap = [](const std::vector<LB>& v) {
            for (size_t i = 0; i < v.size(); ++i)
                for (size_t j = i + 1; j < v.size(); ++j)
                    if (gl::Overlap(v[i].a, v[j].a)) return false;
            return true;
        };
        auto sides = [](const std::vector<LB>& v, float top = 10.0f, bool atTop = true) {
            const LB* in = nullptr;
            const LB* out = nullptr;
            for (const LB& b : v) {
                if (b.kind == LB::DevIn) in = &b;
                if (b.kind == LB::DevOut) out = &b;
            }
            for (const LB& b : v) {
                if (in && &b != in && !(b.kind == LB::Sound && b.a.x == in->a.x) && b.a.x < in->a.x + in->a.w) return false;
                if (out && &b != out && b.a.x + b.a.w > out->a.x) return false;
            }
            return !atTop || ((!in || in->a.y == top) && (!out || out->a.y == top));
        };
        // As the grid puts them: unchanged.
        std::vector<LB> v = {box(LB::DevIn, 0, 10, 60), box(LB::App, 230, 10, 80), box(LB::App, 460, 10, 80), box(LB::DevOut, 690, 10, 60)};
        gl::PlaceBoxes(v, 80, 24);
        CHECK(v[0].a.x == 0 && v[1].a.x == 230 && v[3].a.x == 690 && noOverlap(v) && sides(v));
        // An app moved by hand onto Device out's place: Device out goes right, never down.
        v = {box(LB::DevIn, 0, 10, 60), box(LB::App, 230, 10, 80), box(LB::App, 700, 20, 80, true), box(LB::DevOut, 460, 10, 60)};
        gl::PlaceBoxes(v, 80, 24);
        CHECK(v[3].a.y == 10 && v[3].a.x == 930 && noOverlap(v) && sides(v));
        // An app moved by hand to the far left: Device in goes left of it, its sound under it.
        v = {box(LB::DevIn, 0, 10, 60), box(LB::App, -100, 30, 80, true), box(LB::Sound, 0, 94, 50), box(LB::DevOut, 230, 10, 60)};
        gl::PlaceBoxes(v, 80, 24);
        CHECK(v[0].a.x == -330 && v[0].a.y == 10 && v[2].a.x == -330 && v[2].a.y >= 94 && noOverlap(v) && sides(v));
        // Device out moved by hand where the next app would go: the app goes below it.
        v = {box(LB::DevIn, 0, 10, 60), box(LB::DevOut, 240, 0, 60, true), box(LB::App, 230, 10, 80)};
        gl::PlaceBoxes(v, 80, 24);
        CHECK(v[1].a.x == 240 && v[1].a.y == 0 && v[2].a.x == 230 && v[2].a.y == 84 && noOverlap(v));
        // Many apps in rows, a few moved by hand: still no box on another.
        v = {box(LB::DevIn, 0, 10, 60)};
        for (int i = 0; i < 12; ++i) v.push_back(box(LB::App, 230.0f * (1 + i % 6), i < 6 ? 10.0f : 120.0f, 90));
        v.push_back(box(LB::App, 470, 60, 90, true));
        v.push_back(box(LB::App, 1400, 10, 90, true));
        v.push_back(box(LB::DevOut, 1610, 10, 60));
        gl::PlaceBoxes(v, 80, 24);
        CHECK(noOverlap(v) && sides(v));
        // Docked to what the window shows (owner, 2026-12-22): alone, Device out is
        // at the right side, not the left; Device in at the left side; both half way
        // down (Device in with the apps' sounds under it, as one column).
        const gl::Area view{-20, -10, 1400, 800};
        v = {box(LB::DevOut, 230, 10, 60)};
        gl::PlaceBoxes(v, 80, 24, view, 12);
        CHECK(v[0].a.x == 1218 && v[0].a.y == 360);
        v = {box(LB::DevIn, 0, 10, 60), box(LB::Sound, 0, 94, 50), box(LB::App, 230, 10, 80), box(LB::DevOut, 460, 10, 60)};
        gl::PlaceBoxes(v, 80, 24, view, 12);
        CHECK(v[0].a.x == -8 && v[0].a.y == 323 && v[1].a.x == -8 && v[1].a.y == 407 && v[2].a.x == 222 && v[2].a.y == 2 &&
              v[3].a.x == 1218 && v[3].a.y == 360 && noOverlap(v) && sides(v, 0, false));
        // Docked, the apps go between the two, as many to a row as fit: a narrow
        // window puts the second app under the first, Device out stays in sight.
        v = {box(LB::DevIn, 0, 10, 60), box(LB::App, 230, 10, 80), box(LB::App, 460, 10, 80), box(LB::DevOut, 690, 10, 60)};
        gl::PlaceBoxes(v, 80, 24, gl::Area{0, 0, 700, 400}, 12);
        CHECK(v[1].a.x == 242 && v[1].a.y == 12 && v[2].a.x == 242 && v[2].a.y == 116 && v[3].a.x == 538 && noOverlap(v) &&
              v[0].a.y == 170 && v[3].a.y == 170 && sides(v, 0, false));
        // Wide: in one row, Device out at the far right.
        gl::PlaceBoxes(v, 80, 24, gl::Area{0, 0, 1400, 400}, 12);
        CHECK(v[1].a.y == 12 && v[2].a.y == 12 && v[2].a.x == 472 && v[3].a.x == 1238 && noOverlap(v) && sides(v, 0, false));
        // The window looking further down the canvas: the rows start at its top too.
        gl::PlaceBoxes(v, 80, 24, gl::Area{0, -300, 1400, 400}, 12);
        CHECK(v[0].a.y == -130 && v[1].a.y == -288 && v[3].a.y == -130 && noOverlap(v));
        // Too narrow even for one app: Device out right of it, never on it.
        gl::PlaceBoxes(v, 80, 24, gl::Area{0, 0, 300, 400}, 12);
        CHECK(noOverlap(v) && sides(v, 0, false));
        // A window lower than a device box: it stays `margin` from the top.
        v = {box(LB::DevOut, 0, 0, 300)};
        gl::PlaceBoxes(v, 80, 24, gl::Area{0, 0, 700, 200}, 12);
        CHECK(v[0].a.y == 12);
        // Moved by hand: stays where it was put.
        v = {box(LB::DevOut, 300, 300, 60, true)};
        gl::PlaceBoxes(v, 80, 24, view, 12);
        CHECK(v[0].a.x == 300 && v[0].a.y == 300);
        // Fit to window (laptop test of 1.2.0, 2026-12-22): the largest zoom at which every
        // box, laid out as the window lays it, is in the window. It never zoomed in.
        auto fitsAt = [&](const std::vector<LB>& b, const gl::Fit& f, float cw, float ch, float dpi) {
            const float s = f.zoom * dpi;
            gl::Area w{f.x, f.y, cw / s, ch / s};
            std::vector<LB> lay = b;
            gl::PlaceBoxes(lay, 80, 24, w, 12 / s);
            for (const LB& x : lay)
                if (x.a.x < w.x - 0.5f || x.a.y < w.y - 0.5f || x.a.x + x.a.w > w.x + w.w + 0.5f || x.a.y + x.a.h > w.y + w.h + 0.5f)
                    return false;
            return true;
        };
        {
            // One app: as big as Fit to window makes it.
            std::vector<LB> one = {box(LB::DevIn, 0, 0, 60), box(LB::App, 0, 0, 100), box(LB::DevOut, 0, 0, 60)};
            const gl::Fit f = gl::FitView(one, 1800, 700, 1.25f, 80, 24, 12);
            CHECK(f.zoom == gl::kFitZoomMax && fitsAt(one, f, 1800, 700, 1.25f));
            // Five apps of 32 channels in a big window: all in, and no bigger zoom would do.
            std::vector<LB> five = {box(LB::DevIn, 0, 0, 60), box(LB::DevOut, 0, 0, 60)};
            for (int i = 0; i < 5; ++i) five.push_back(box(LB::App, 0, 0, 583));
            const gl::Fit g = gl::FitView(five, 1800, 700, 1.25f, 80, 24, 12);
            CHECK(g.zoom > 0.6f && fitsAt(five, g, 1800, 700, 1.25f));
            CHECK(!fitsAt(five, {g.zoom * 1.06f, g.x, g.y}, 1800, 700, 1.25f));
            // A box placed by hand far off: still in.
            five.push_back(box(LB::App, 3000, 2000, 100, true));
            const gl::Fit h = gl::FitView(five, 1800, 700, 1.25f, 80, 24, 12);
            CHECK(fitsAt(five, h, 1800, 700, 1.25f) || h.zoom == gl::kZoomMin);
        }
        {
            // The empty space (owner, 2026-12-22): the hand moves the view; Ctrl draws
            // a box (Ctrl+Shift adds); turned off, the hand only.
            using EP = gl::EmptyPress;
            CHECK(gl::OnEmptyPress(false, false, false) == EP::Hand);
            CHECK(gl::OnEmptyPress(false, true, false) == EP::Hand);
            CHECK(gl::OnEmptyPress(true, false, false) == EP::Box);
            CHECK(gl::OnEmptyPress(true, true, false) == EP::BoxAdd);
            CHECK(gl::OnEmptyPress(true, false, true) == EP::Hand);
            CHECK(gl::HandCursor(true, false, false) == 2 && gl::HandCursor(true, true, true) == 2);
            CHECK(gl::HandCursor(false, true, false) == 1);
            CHECK(gl::HandCursor(false, true, true) == 0 && gl::HandCursor(false, false, false) == 0);
        }
        {
            // Center (owner, 2026-12-22: Center and Fit to window, both): the same
            // zoom, the boxes moved by hand in the middle of the window.
            std::vector<LB> v = {box(LB::DevIn, 0, 0, 60), box(LB::App, 0, 0, 100), box(LB::DevOut, 0, 0, 60)};
            const gl::ViewAt stay = gl::CenterView(v, 1000, 600, 1.0f, 1.0f, {30, 40});
            CHECK(stay.x == 30 && stay.y == 40);  // none moved: they keep to the window already
            v.push_back(box(LB::App, 1000, 800, 300, true));  // 150 wide (as box() makes them), 300 high
            const gl::ViewAt c = gl::CenterView(v, 1000, 600, 1.0f, 1.0f, {0, 0});
            CHECK(c.x + 500 == v.back().a.x + v.back().a.w / 2 && c.y + 300 == 950);
            // At zoom 2 and a scale of 1.25 the window shows 400 x 240 of the world.
            const gl::ViewAt z = gl::CenterView(v, 1000, 600, 2.0f, 1.25f, {0, 0});
            CHECK(z.x + 200 == v.back().a.x + v.back().a.w / 2 && z.y + 120 == 950);
            // Two moved: the middle of both.
            v.push_back(box(LB::DevOut, 3000, 100, 60, true));
            const gl::ViewAt two = gl::CenterView(v, 1000, 600, 1.0f, 1.0f, {0, 0});
            CHECK(two.x + 500 == (1000 + 3000 + v.back().a.w) / 2 && two.y + 300 == (100 + 1100) / 2);
        }
    }
    // An app that asks about one rate, is told no and closes without buffers
    // (FL Studio, laptop test 2026-12-22): that rate is told; listing several, or
    // playing, is not.
    {
        CHECK(ar::RateToTell(false, false, {44100}) == 44100);
        CHECK(ar::RateToTell(false, false, {44100, 44100}) == 44100);
        CHECK(ar::RateToTell(true, false, {44100}) == 0 && ar::RateToTell(false, true, {44100}) == 0);
        CHECK(ar::RateToTell(false, false, {}) == 0);
        CHECK(ar::RateToTell(false, false, {44100, 88200, 96000}) == 0);
        // butt tries ten rates, one driver opening each, then plays at the router's:
        // nothing said (laptop test of 1.2.0, 2026-12-22). FL Studio asks once and
        // gives up: said after the wait, with the rate it asked for.
        {
            std::vector<ar::AskWait> w, tell;
            uint64_t t = 1000;
            for (uint32_t hz : {8000u, 11025u, 44100u, 96000u}) ar::AskAdd(w, "butt", hz, t++);
            CHECK(w.size() == 1 && w[0].rate == 8000 && w[0].at == 1003);
            ar::AskStep(w, {}, 2000, tell);
            CHECK(w.size() == 1 && tell.empty());
            ar::AskStep(w, {"butt"}, 2200, tell);
            CHECK(w.empty() && tell.empty());
            ar::AskAdd(w, "FL64", 44100, 5000);
            ar::AskStep(w, {"butt"}, 7999, tell);
            CHECK(w.size() == 1 && tell.empty());
            ar::AskStep(w, {"butt"}, 8000, tell);
            CHECK(w.empty() && tell.size() == 1 && tell[0].app == "FL64" && tell[0].rate == 44100);
        }
        uint32_t rate = 0;
        std::string app;
        CHECK(ar::ParseAsked("44100 FL64", rate, app) && rate == 44100 && app == "FL64");
        CHECK(ar::ParseAsked("44100 FL \"Studio\"", rate, app) && app == "FL 'Studio'");
        CHECK(!ar::ParseAsked("44100", rate, app) && !ar::ParseAsked("x44100 FL", rate, app) &&
              !ar::ParseAsked("100 FL", rate, app) && !ar::ParseAsked("99999999 FL", rate, app) &&
              !ar::ParseAsked("44100 " + std::string(65, 'a'), rate, app));
    }
    // The right-drag's message goes with its cables (laptop test, 2026-12-22).
    {
        gl::MessageLine m;
        m = "2 cables chosen. Disconnect, Delete or right-click one of them.";
        CHECK(gl::ChosenCablesSaid(m));
        m = "Disconnected 2 cables.";
        CHECK(!gl::ChosenCablesSaid(m));
        m = "The line crossed no cable.";
        CHECK(!gl::ChosenCablesSaid(m));
    }
    // The names people know on the boxes (laptop test, 2026-12-22).
    {
        CHECK(gl::ShownAppName("FL64") == "FL Studio" && gl::ShownAppName("reaper") == "REAPER" &&
              gl::ShownAppName("BitwigAudioEngine-X64-AVX2") == "Bitwig Studio" && gl::ShownAppName("virtualdj") == "VirtualDJ" &&
              gl::ShownAppName("mixxx") == "Mixxx");
        CHECK(gl::ShownAppName("Ableton Live 12 Suite") == "Ableton Live 12 Suite" && gl::ShownAppName("Traktor DJ") == "Traktor DJ" &&
              gl::ShownAppName("flapper") == "flapper");
    }
    // A level (owner, 2026-12-22, the new look): the slider follows the mouse's
    // movement, never jumps to it; the number is typed in its own box.
    {
        CHECK(gl::LevelFromDrag(-6.0f, 0.0f, 200.0f) == -6.0f);
        CHECK(std::fabs(gl::LevelFromDrag(-6.0f, 50.0f, 200.0f) - 12.0f) < 1e-4f);   // a quarter of 72 dB
        CHECK(gl::LevelFromDrag(-6.0f, 1000.0f, 200.0f) == gl::kLevelMax && gl::LevelFromDrag(-6.0f, -1000.0f, 200.0f) == gl::kLevelMin);
        CHECK(gl::LevelFromDrag(-6.0f, 30.0f, 0.0f) == -6.0f);
        CHECK(gl::LevelShare(gl::kLevelMin) == 0.0f && gl::LevelShare(gl::kLevelMax) == 1.0f && gl::LevelShare(99.0f) == 1.0f);
        float db = 1.0f;
        CHECK(gl::ParseLevel("-6", db) && db == -6.0f);
        CHECK(gl::ParseLevel("  -7.5 dB", db) && db == -7.5f);
        CHECK(gl::ParseLevel("+3db", db) && db == 3.0f);
        CHECK(gl::ParseLevel("-6,5", db) && db == -6.5f);
        CHECK(gl::ParseLevel("20", db) && db == gl::kLevelMax && gl::ParseLevel("-100 dB", db) && db == gl::kLevelMin);
        db = 1.0f;
        CHECK(!gl::ParseLevel("", db) && !gl::ParseLevel("dB", db) && !gl::ParseLevel("loud", db) && !gl::ParseLevel("-6 x", db) &&
              !gl::ParseLevel("nan", db) && db == 1.0f);
        CHECK(std::string(gl::LevelTip(R("Live/out/1-2 -> dev/out/1-2"), 1)).find("type a number in the box") != std::string::npos);
    }
    // A box's own name (owner, 2026-12-23): typed by the user, shown by the window
    // only; kept in the ini by the box's key.
    {
        // What is typed, made fit to keep: no spaces at its ends, one line, 40 letters at most.
        CHECK(gl::CleanBoxName("  Mixer \t") == "Mixer" && gl::CleanBoxName("My\tmic\r\n") == "My mic");
        CHECK(gl::CleanBoxName("").empty() && gl::CleanBoxName("   ").empty() && gl::CleanBoxName("\t\n").empty());
        CHECK(gl::CleanBoxName("Main out (L/R) #2") == "Main out (L/R) #2");
        CHECK(gl::kBoxNameMax == 40 && gl::CleanBoxName(std::string(60, 'a')) == std::string(40, 'a'));
        CHECK(gl::CleanBoxName(std::string(39, 'a') + " b") == std::string(39, 'a'));  // (cut at 40, and no space left at its end)
        // English letters, digits and signs only (owner, 2026-12-23): letters of another
        // writing are left out, and a name of only those is no name.
        const std::string ka = "\xE0\xA6\x95";
        CHECK(gl::CleanBoxName(ka + "Mix" + ka + "er " + ka) == "Mixer" && gl::CleanBoxName(ka + ka).empty() &&
              gl::CleanBoxName("caf\xC3\xA9 1") == "caf 1");
        CHECK(gl::BoxNameChar('A') && gl::BoxNameChar('~') && gl::BoxNameChar(' ') && !gl::BoxNameChar(0x7F) &&
              !gl::BoxNameChar(0x995) && !gl::BoxNameChar('\t') && !gl::BoxNameChar(0xE9));
        // A real name with such letters, left as the field held it, is no new name.
        CHECK(gl::BoxNameToKeep("M\xC3\xBCsic", "M\xC3\xBCsic").empty() && gl::BoxNameToKeep("M\xC3\xBCsic 2", "M\xC3\xBCsic") == "Msic 2");
        CHECK(gl::Utf8Prefix("a\xC3\xA9z", 2) == 3 && gl::Utf8Prefix("a\xC3\xA9z", 1) == 1 && gl::Utf8Prefix("abc", 10) == 3 &&
              gl::Utf8Prefix("", 5) == 0 && gl::Utf8Prefix(ka + ka, 1) == 3);
        // The name a box shows: the user's own, else its real one.
        std::map<std::string, std::string> names;
        CHECK(gl::ShownBoxName(names, "app:Ableton Live 12 Suite", "Ableton Live 12 Suite") == "Ableton Live 12 Suite");
        names["app:Ableton Live 12 Suite"] = "Mixer";
        names["dev:in"] = "Mic";
        CHECK(gl::ShownBoxName(names, "app:Ableton Live 12 Suite", "Ableton Live 12 Suite") == "Mixer" &&
              gl::ShownBoxName(names, "dev:in", "Device in") == "Mic" && gl::ShownBoxName(names, "dev:out", "Device out") == "Device out" &&
              gl::ShownBoxName(names, "app:Ableton Live 12 Suite#2", "Ableton Live 12 Suite (2)") == "Ableton Live 12 Suite (2)");
        // What a typed name becomes: nothing typed, or the real name itself, and the box has its real name again.
        CHECK(gl::BoxNameToKeep("  Mixer ", "Ableton Live 12 Suite") == "Mixer");
        CHECK(gl::BoxNameToKeep("", "Device in").empty() && gl::BoxNameToKeep("   ", "Device in").empty() &&
              gl::BoxNameToKeep("Device in", "Device in").empty() && gl::BoxNameToKeep(" Device in ", "Device in").empty());
        CHECK(gl::BoxNameToKeep(std::string(40, 'x'), std::string(55, 'x')).empty());  // (a long real name, as the field holds it)
        CHECK(gl::BoxNameToKeep("Mic", "").size() == 3);                               // (its app closed meanwhile)
        // The ini's line, written and read back; any other line is none.
        const std::string line = gl::BoxNameLine("app:Ableton Live 12 Suite", "Mixer");
        CHECK(line == "name\tapp:Ableton Live 12 Suite\tMixer");
        std::string key, name;
        CHECK(gl::ParseBoxNameLine(line, key, name) && key == "app:Ableton Live 12 Suite" && name == "Mixer");
        CHECK(gl::ParseBoxNameLine(gl::BoxNameLine("sound:serato dj pro", "Decks 1+2") + "\r", key, name) && key == "sound:serato dj pro" &&
              name == "Decks 1+2");
        // (A line written with letters of another writing, by hand: they are left out; none left, no name.)
        CHECK(gl::ParseBoxNameLine(gl::BoxNameLine("dev:in", ka + "Mic" + ka), key, name) && name == "Mic");
        CHECK(!gl::ParseBoxNameLine(gl::BoxNameLine("dev:in", ka + ka), key, name));
        CHECK(gl::ParseBoxNameLine("name\tapp:Synth #2#2\tPad  two", key, name) && key == "app:Synth #2#2" && name == "Pad  two");
        key = name = "untouched";
        CHECK(!gl::ParseBoxNameLine("box\tdev:in\t10\t20", key, name) && !gl::ParseBoxNameLine("name\tdev:in", key, name) &&
              !gl::ParseBoxNameLine("name\tdev:in\t  ", key, name) && !gl::ParseBoxNameLine("name\t\tMic", key, name) &&
              !gl::ParseBoxNameLine("soundtitle\tchrome\tGoogle Chrome", key, name) && key == "untouched" && name == "untouched");
        // What the window says: both names in a renamed box's tooltip, and what was done.
        CHECK(gl::RenamedLine("Mixer", "Ableton Live 12 Suite") == "Shown as \"Mixer\". Its real name: Ableton Live 12 Suite.");
        CHECK(gl::RenameMessage("Mixer", "Ableton Live 12 Suite").rfind("The box is shown as \"Mixer\" now; its real name is Ableton Live 12 Suite.", 0) == 0);
        CHECK(gl::RenameMessage("Mic", "").rfind("The box is shown as \"Mic\" now. Only the window shows", 0) == 0);
        CHECK(gl::RenameMessage("", "Device in") == "The box shows its real name again: Device in.");
        // The routes never see it: a cable of a renamed box is its app's, as before.
        const std::vector<gl::Node> boxes = {App("app:Ableton Live 12 Suite", "Ableton Live 12 Suite", 0, {}, {0, 1}), devOut};
        CHECK(Texts(gl::RoutesFor(boxes, {{{"app:Ableton Live 12 Suite", true, 0}, {"dev:out", false, 0}}}, 0.0f)) ==
              std::vector<std::string>{"Ableton Live 12 Suite/out/1 -> dev/out/1"});
    }
    // GUI-3 (audit of 1.2.0): Windows' fonts are where Windows says they are, not
    // in "C:\\Windows\\Fonts" as was written into the window.
    {
        CHECK(gl::FontFile(L"D:\\Windows\\Fonts", L"D:\\Windows", L"seguisb.ttf") == L"D:\\Windows\\Fonts\\seguisb.ttf");
        CHECK(gl::FontFile(L"", L"E:\\WINNT", L"segoeui.ttf") == L"E:\\WINNT\\Fonts\\segoeui.ttf");
        CHECK(gl::FontFile(L"", L"", L"segoeui.ttf").empty());
    }
    // UPD-5 (audit of 1.2.0): the Update panel promised Windows' question
    // ("Windows asks \"Yes\" once", "Say \"Yes\" when Windows asks"). Run as
    // administrator, Hovercraft Audio starts the setup without one.
    for (const char* said : {gl::kUpdateMayAsk, gl::kUpdateIfAsked}) {
        const std::string t = said;
        CHECK(t.find("\"Yes\"") != std::string::npos && (t.find("may ask") != std::string::npos || t.rfind("If Windows asks", 0) == 0));
        CHECK(t.find("asks \"Yes\" once") == std::string::npos && t.find("when Windows asks") == std::string::npos);
    }
    // RTR-2 / GUI-5 (audit of 1.2.0): the window and hovercraft_audio_ctl asked
    // the old pipe name every session shares whenever no router of this session
    // answered; no router since 1.0.0 serves it, and any program could. A pipe
    // of that name that takes no reader stands in for such a program: asked, it
    // answers "access denied"; left alone, the call ends as "no router".
    {
        HANDLE old = CreateNamedPipeW(ar::kOldPipeName, PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                      PIPE_TYPE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 1, 0, 0, 0, nullptr);
        if (old != INVALID_HANDLE_VALUE) {
            std::string reply;
            SetLastError(0);
            const bool there = ar::PipeCall("status", reply, 300, true);  // (true: this session's own router is running)
            const DWORD e = GetLastError();
            CHECK(there || e == ERROR_FILE_NOT_FOUND);
            CHECK(!ar::PipeCall("status", reply, 300, true, true) || there);  // (asked for, the old name is still tried)
            CloseHandle(old);
        }
    }
    // The window opens at a zoom where the boxes read well (owner, 2026-12-22).
    CHECK(gl::StartZoom(0.4f) == gl::kStartZoom && gl::StartZoom(1.0f) == 1.05f && gl::StartZoom(1.8f) == 1.8f &&
          gl::StartZoom(9.0f) == gl::kZoomMax);
}
