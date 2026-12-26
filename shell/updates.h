// WinePS4's updates (v01.58): a newer release on GitHub is found and its package downloaded to /data/pkg, checked,
// for GoldHEN's Package Installer; nothing is installed here. One thread of its own does all of it, at the
// lowest priority, and stands still while a program runs; the desktop's calls here never wait for it, for the
// network or for the disk. What it decides: updateinfo.h.
#pragma once

#include <string>

#include "updateinfo.h"

namespace shell {

// Starts the thread. running: this WinePS4's version (or the one WINEPS4_UPDATE_VERSION in env.txt gives); check,
// download: the two switches of the card (Settings > System > Updates)
void updates_start(const std::string &running, bool check, bool download);
void updates_switches(bool check, bool download);
// Each turn of the desktop's loop: whether Windows is up (nothing is done before), and whether a program runs
void updates_turn(bool ready, bool program_runs);

// The card's buttons
void updates_check_now();
void updates_download_now();  // (also while a program runs, and after a stop or an error)
void updates_stop_download();

// What the card shows, as it was last told; updates_serial changes with it
UpdateStatus updates_status();
unsigned updates_serial();
// The next thing to tell the user, once for each version: call it only when it can be shown
bool updates_message(std::string &text);

// The app ends: the thread stops (at most 3 s; exit() calls it by itself, ps4-kit's hook for it). files_go: /data/WinePS4 is about to be deleted,
// so nothing is written there any more, and the package half there in /data/pkg goes too
void updates_end(bool files_go = false);

} // namespace shell
