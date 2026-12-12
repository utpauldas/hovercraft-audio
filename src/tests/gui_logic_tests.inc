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
    // their tallest box; up to six, the one row of before. Center may go below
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
}
