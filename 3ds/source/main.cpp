/*
 *   This file is part of Checkpoint
 *   Copyright (C) 2017-2025 Bernardo Giordano, FlagBrew
 *
 *   This program is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation, either version 3 of the License, or
 *   (at your option) any later version.
 *
 *   This program is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *   GNU General Public License for more details.
 *
 *   You should have received a copy of the GNU General Public License
 *   along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 *   Additional Terms 7.b and 7.c of GPLv3 apply to this file:
 *       * Requiring preservation of specified reasonable legal notices or
 *         author attributions in that material or in the Appropriate Legal
 *         Notices displayed by works containing it.
 *       * Prohibiting misrepresentation of the origin of that material,
 *         or requiring that modified versions of such material be marked in
 *         reasonable ways as different from the original version.
 */

#include "main.hpp"
#include "ChoiceOverlay.hpp"
#include "MainScreen.hpp"
#include "ScriptScreen.hpp"
#include "UpdateOverlay.hpp"
#include "autoupdater.hpp"
#include "backupsize.hpp"
#include "colors.hpp"
#include "configuration.hpp"
#include "ftpserver.hpp"
#include "i18n.hpp"
#include "io.hpp"
#include "loader.hpp"
#include "paths.hpp"
#include "scriptlogview.hpp"
#include "scriptrunner.hpp"
#include "server.hpp"
#include "textpool.hpp"
#include "thread.hpp"
#include "transfer.hpp"
#include "transferjob.hpp"
#include "util.hpp"
#include <atomic>
#include <chrono>
#include <optional>
#include <sys/stat.h>

// Autosync: the launch-time half of a config.json "autorun" (Configuration has
// the keys, ScriptScreen the leave-on-finish half).
namespace {
    // Is this launch the /boot.3dsx, either autobooted by Luma or opened by the
    // HOME Menu's Homebrew Launcher? Decides the hold-L hand-over to hbmenu and
    // whether autorun_leave "reboot" applies.
    bool runningAsBoot(const std::string& executablePath)
    {
        const std::string mode = Configuration::getInstance().autoboot();
        if (mode == "on" || mode == "off") {
            return mode == "on";
        }
        return aptGetMenuAppID() != APPID_HOMEMENU || executablePath.ends_with("boot.3dsx");
    }

    // One attempt to bring Wi-Fi up from the console's saved connections, for an
    // autoboot where no HOME Menu has connected yet. The frame loop keeps
    // polling ACU_GetWifiStatus, so this does not wait for the outcome.
    void connectWifi(void)
    {
        acuConfig config;
        Handle event = 0;
        Result res   = ACU_CreateDefaultConfig(&config);
        if (R_SUCCEEDED(res)) {
            res = svcCreateEvent(&event, RESET_ONESHOT);
        }
        if (R_SUCCEEDED(res)) {
            res = ACU_ConnectAsync(&config, event);
        }
        if (event != 0) {
            svcCloseHandle(event);
        }
        Logging::info("[autorun] no Wi-Fi link after 5 s, ACU_ConnectAsync returned 0x{:08X}", (u32)res);
    }

    // Starts the autorun script the way MainScreen's script picker does, with no
    // title selected and flagged unattended. An SD copy wins over the bundled one.
    void startAutorun(const std::string& file)
    {
        std::string path = Paths::universalScriptsDir() + "/" + file;
        struct stat st;
        if (stat(path.c_str(), &st) != 0) {
            path = Paths::bundledUniversalScriptsDir() + "/" + file;
        }
        const std::string name = file.ends_with(".c") ? file.substr(0, file.size() - 2) : file;
        // HOME stays blocked for the whole run, as for any script.
        aptSetHomeAllowed(false);
        if (ScriptRunner::get().start(path, name, "", true)) {
            g_pendingScreen = std::make_shared<ScriptScreen>(g_screen, name);
        }
        else {
            aptSetHomeAllowed(true);
            Logging::error("[autorun] could not start '{}'", path);
        }
    }
}

int main(int argc, char* argv[])
{
    auto start = std::chrono::high_resolution_clock::now();

    Result res;
    try {
        res = servicesInit();
    }
    catch (const std::exception& e) {
        res = consoleDisplayError(std::string("Error during services init. ") + e.what(), -1);
        exit(res);
    }
    catch (...) {
        res = consoleDisplayError("Unknown error during startup", -2);
        exit(res);
    }

    if (R_FAILED(res)) {
        // at this point we already had an error message displayed
        exit(res);
    }

    const std::string executablePath = argc > 0 && argv[0] ? argv[0] : "";
    bool shouldExit                  = false;

    // Autosync. Y held at launch skips the autorun (stock Checkpoint). As the
    // boot.3dsx, L held, or an opening from the HOME Menu, hands over to
    // /3ds/hbmenu.3dsx instead, with the same hb:ldr target-then-exit hbmenu
    // itself launches with.
    hidScanInput();
    const u32 heldAtLaunch        = hidKeysHeld();
    const std::string autorunFile = (heldAtLaunch & KEY_Y) ? "" : Configuration::getInstance().autorun();
    bool autorunPending           = !autorunFile.empty();
    const bool asBoot             = runningAsBoot(executablePath);
    // At a power-on autoboot no HOME Menu is registered with APT yet; when the
    // HOME Menu's Homebrew Launcher icon opens /boot.3dsx it is. That icon is
    // for hbmenu (the sync already ran at power-on), so it hands over at once.
    bool homeRunning = false;
    {
        u64 programId    = 0;
        u8 mediaType     = 0;
        bool registered  = false;
        bool loadState   = false;
        APT_AppletAttr a = 0;
        if (R_SUCCEEDED(APT_GetAppletInfo(APPID_HOMEMENU, &programId, &mediaType, &registered, &loadState, &a))) {
            homeRunning = registered;
        }
    }
    if (asBoot) {
        Logging::info("[autorun] running as /boot.3dsx, HOME Menu {}", homeRunning ? "running" : "not running");
    }
    if (asBoot && !(heldAtLaunch & KEY_Y) && ((heldAtLaunch & KEY_L) || homeRunning)) {
        if (io::fileExists(std::string("/3ds/hbmenu.3dsx")) && AutoUpdater::requestRelaunch("sdmc:/3ds/hbmenu.3dsx")) {
            Logging::info("[autorun] {}: handing over to /3ds/hbmenu.3dsx", homeRunning ? "opened from the HOME Menu" : "L held");
            shouldExit     = true;
            autorunPending = false;
        }
        else {
            Logging::info("[autorun] L held, but /3ds/hbmenu.3dsx is missing or hb:ldr refused it");
        }
    }
    // Under Luma's autoboot no HOME Menu is running: an exit makes the system
    // start /boot.3dsx again (this app, so it would loop), and a reboot
    // autoboots again too. Leaving is therefore what the HOME button does:
    // open the HOME Menu, this app stays suspended behind it. Once the HOME
    // Menu has run, a plain exit returns to it. Not after the hold-L hand-over.
    bool homeFirst = asBoot && !shouldExit;
    u64 wifiWaitStart       = 0;
    bool wifiConnectTried   = false;

    // No update check while an autorun is configured: nobody may be there to
    // answer the prompt, and the updater would replace this fork with stock
    // Checkpoint.
    const bool checkUpdates = Configuration::getInstance().autoUpdate() && Configuration::getInstance().autorun().empty() && !shouldExit;
    std::optional<AutoUpdater::Update> availableUpdate;
    std::atomic<bool> updateCheckFinished{!checkUpdates};
    bool updatePrompted = false;

    try {
        // Remove temp transfer archives a previous crash/power-loss left behind.
        Transfer::sweepTempFiles();

        // Match the color tokens to the persisted theme before any screen draws.
        Colors::apply(Configuration::getInstance().theme());

        // Fixes the script log pane's wrap column before any script can print.
        ScriptScreen::configureLogWidth();

        g_screen       = std::make_unique<MainScreen>();
        auto uiIsReady = std::chrono::high_resolution_clock::now();
        Logging::info("Loading took {} ms", std::chrono::duration_cast<std::chrono::milliseconds>(uiIsReady - start).count());

        if (checkUpdates) {
            // Main thread, before the worker exists: see AutoUpdater::init().
            AutoUpdater::init();
            if (!Threads::create(Threads::WORKER_STACK, [&availableUpdate, &updateCheckFinished, executablePath]() {
                    availableUpdate = AutoUpdater::check(executablePath);
                    updateCheckFinished.store(true, std::memory_order_release);
                })) {
                Logging::warning("Could not start auto-update check thread.");
                updateCheckFinished.store(true, std::memory_order_release);
            }
        }

        while (aptMainLoop() && !shouldExit) {
            touchPosition touch;
            hidScanInput();
            hidTouchRead(&touch);

            bool leave = g_leaveApp;
            if (hidKeysDown() & KEY_START) {
                if (g_screen->allowsExit() && !TitleCatalog::get().progress().active && !TransferJob::get().active() &&
                    !ScriptRunner::get().active() && !AutoUpdater::busy()) {
                    leave = true;
                }
            }
            if (leave) {
                g_leaveApp = false;
                if (!homeFirst) {
                    break;
                }
                // Back here only if the user resumes this app from the HOME
                // Menu; from then on START exits normally.
                homeFirst = false;
                Logging::info("[autorun] opening the HOME Menu (autoboot)");
                aptSetHomeAllowed(true);
                // A resume lands back here in Checkpoint. Handing over to hbmenu
                // on resume crashed the next 3dsx (prefetch abort, 2026-10-19),
                // so a resume just shows Checkpoint; close it from the HOME Menu.
                aptJumpToHomeMenu();
                continue;
            }

            // Script kill switch: hold B to abort the running script (picoc
            // fails the run at its next statement, so even an infinite loop
            // dies without rebooting the console). Lives here rather than in
            // MainScreen::update so it keeps counting while a script-raised
            // overlay is swallowing that screen's update.
            static int scriptCancelHold = 0;
            if (ScriptRunner::get().active() && (hidKeysHeld() & KEY_B)) {
                if ((hidKeysDown() & KEY_B) && g_screen->hasOverlay()) {
                    // That press is the overlay's own B (dismiss a gui_message,
                    // back out of a picker), so the abort count starts from it
                    // rather than from whatever was already accumulated. Only
                    // the press is swallowed: holding B on through the overlays
                    // still aborts, which is what aborttest case 3 exercises.
                    scriptCancelHold = 0;
                }
                else if (++scriptCancelHold >= 45 && !ScriptRunner::get().cancelRequested()) {
                    ScriptRunner::get().requestCancel();
                }
            }
            else {
                scriptCancelHold = 0;
            }

            // Log pane scrolling, here for the same reason as the kill switch:
            // a script-raised overlay owns update(), and the pane underneath it
            // must stay scrollable while the user answers.
            static int scrollHold = 0;
            if (ScriptScreen::showing()) {
                // D-Pad left/right pages, but only while no overlay is using the
                // pad for its own selection.
                const u32 kDown = hidKeysDown();
                if ((kDown & (KEY_DLEFT | KEY_DRIGHT)) && !g_screen->hasOverlay()) {
                    ScriptLogView::get().scrollPages((kDown & KEY_DLEFT) ? -1 : 1);
                }

                // Line scrolling: D-Pad up/down, and L/R doing exactly the same.
                // The shoulders are what makes the pane reachable while a script
                // raises a picker on the bottom screen — its list owns the D-Pad
                // for as long as the dialog is up, so L/R are ungated where the
                // pad is not.
                u32 kHeld = hidKeysHeld() & (KEY_L | KEY_R);
                if (!g_screen->hasOverlay()) {
                    kHeld |= hidKeysHeld() & (KEY_DUP | KEY_DDOWN);
                }
                if (kHeld) {
                    // Tap moves one line; holding waits out a short delay and
                    // then repeats every other frame, so a long transcript is
                    // still reachable without mashing.
                    constexpr int DELAY = 20, RATE = 2;
                    if (scrollHold == 0 || (scrollHold >= DELAY && (scrollHold - DELAY) % RATE == 0)) {
                        ScriptLogView::get().scrollLines((kHeld & (KEY_DUP | KEY_L)) ? 1 : -1);
                    }
                    scrollHold++;
                }
                else {
                    scrollHold = 0;
                }
            }
            else {
                scrollHold = 0;
            }

            C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
            g_screen->doDrawTop();
            C2D_SceneBegin(g_bottom);
            g_screen->doDrawBottom();
            Gui::frameEnd();
            TextPool::get().frameTick();
            g_screen->doUpdate(InputState{touch});

            // Apply any deferred screen swap requested during doUpdate (e.g.
            // opening or leaving the Settings page) now that it has returned.
            if (g_pendingScreen) {
                g_screen        = std::move(g_pendingScreen);
                g_pendingScreen = nullptr;
            }

            // Autorun: once the catalog has loaded, give Wi-Fi up to 15 s (one
            // connect attempt after 5 s), then start the script. Polled per
            // frame so the UI keeps drawing while it waits. generation() > 1
            // means the first load has finished, not merely not started yet.
            if (autorunPending && TitleCatalog::get().generation() > 1 && !TitleCatalog::get().progress().active && !g_screen->hasOverlay() &&
                !TransferJob::get().active() && !ScriptRunner::get().active()) {
                if (wifiWaitStart == 0) {
                    wifiWaitStart = osGetTime();
                    if (R_SUCCEEDED(acInit())) {
                        ATEXIT(acExit);
                    }
                }
                u32 wifi         = 0;
                const bool link  = R_SUCCEEDED(ACU_GetWifiStatus(&wifi)) && wifi != 0;
                const u64 waited = osGetTime() - wifiWaitStart;
                if (!link && !wifiConnectTried && waited >= 5000) {
                    wifiConnectTried = true;
                    connectWifi();
                }
                if (link || waited >= 15000) {
                    autorunPending = false;
                    Logging::info("[autorun] {} after {} ms, starting '{}'", link ? "Wi-Fi up" : "no Wi-Fi", waited, autorunFile);
                    startAutorun(autorunFile);
                }
            }

            // Network work starts only after the UI exists. Raise the prompt on
            // the UI thread, and wait for any dialog already in use to close.
            // The catalog scan reads romfs assets, and installing unmounts romfs
            // to replace the running build, so the prompt also waits it out.
            if (!updatePrompted && updateCheckFinished.load(std::memory_order_acquire) && availableUpdate && !g_screen->hasOverlay() &&
                !TitleCatalog::get().progress().active) {
                updatePrompted                  = true;
                const auto update               = *availableUpdate;
                auto screen                     = g_screen;
                std::shared_ptr<Overlay> prompt = std::make_shared<YesNoOverlay>(
                    *screen, i18n::t("updater.update_available", {update.version}),
                    [screen, update, executablePath, &shouldExit]() {
                        // Hand the transfer to UpdateOverlay: it runs download
                        // and install on a worker and draws the progress bar,
                        // so the console never looks frozen mid-update.
                        std::shared_ptr<Overlay> progress = std::make_shared<UpdateOverlay>(*screen, update, [executablePath, &shouldExit]() {
                            if (!AutoUpdater::requestRelaunch(executablePath)) {
                                Logging::warning("Update installed, but automatic relaunch is unavailable.");
                            }
                            shouldExit = true;
                        });
                        screen->setOverlay(progress);
                    },
                    [screen]() { screen->removeOverlay(); });
                g_screen->setOverlay(prompt);
            }
        }
    }
    catch (const std::exception& e) {
        consoleDisplayError(std::string("Error during main. ") + e.what(), -5);
    }
    catch (...) {
        res = consoleDisplayError("Unknown error during main", -6);
    }

    // Stop and join every background thread BEFORE calling exit(). This cannot be
    // left to the atexit-registered Threads::exit: exit() runs atexit handlers and
    // static destructors in one LIFO chain ordered by registration time, and the
    // lazily-constructed singletons workers use (BackupSizeCache, TitleCatalog, …)
    // are created after servicesInit registered its handlers — so their destructors
    // run before that Threads::exit would, freeing the maps a live size-walk is
    // still inserting into (heap corruption, data abort in free()). Raise every
    // stop flag first, then join; the atexit registrations stay as a backstop for
    // early-error exits (Threads::exit is idempotent).
    TitleCatalog::clearCartScanFlag();
    Server::requestStop();
    FTPServer::requestStop();
    BackupSizeCache::shutdownStatic();
    // A forced APT exit (or an exception out of doUpdate) can end the loop
    // mid-script. The worker may be parked on the UI bridge waiting for the
    // loop that just ended, so it has to be aborted and unparked before
    // Threads::exit() tries to join it — see ScriptRunner::shutdown().
    ScriptRunner::get().shutdown();
    Threads::exit();
    // Stops the ftpd core's own thread and joins it, closing the listen socket
    // and every live session. Runs here, before the singletons its loop reads
    // (Configuration, Logging) are torn down.
    FTPServer::exit();

    exit(0);
}
