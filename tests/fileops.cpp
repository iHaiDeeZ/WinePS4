// The desktop's Files with the records the PS4's file system keeps of deleted files (v01.66): copying, deleting and sizes of
// folders that hold some. tests/deadentries-preload.c adds the records. Run: tests/fileops.sh
#include "../shell/fileops.h"

#include <cstdio>
#include <cstdlib>
#include <string>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace shell;

static int failures;
static void check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok:    " : "FAILED:", what);
    failures += !ok;
}

static void write_file(const std::string &path, const char *text) {
    FILE *f = std::fopen(path.c_str(), "w");
    if (!f) { std::perror(path.c_str()); std::exit(2); }
    std::fputs(text, f);
    std::fclose(f);
}

static bool there(const std::string &path) { struct stat st{}; return lstat(path.c_str(), &st) == 0; }

static std::string job_end() {
    JobStatus s;
    for (int i = 0; i < 2000 && !(s = job_status()).finished; i++)
        usleep(5000);
    if (!s.finished)
        return "never ended";
    job_acknowledge();
    return s.error;
}

// the records a plain readdir gives of a folder ('.' and '..' not counted)
static int records(const std::string &path) {
    int n = 0;
    DIR *dir = opendir(path.c_str());
    while (dirent *e = dir ? readdir(dir) : nullptr)
        n += e->d_name[0] != '.';
    if (dir) closedir(dir);
    return n;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    const std::string root = std::string(argv[1]) + "/deadtest", game = root + "/game", sub = game + "/sub", to = root + "/to";
    mkdir(root.c_str(), 0777); mkdir(game.c_str(), 0777); mkdir(sub.c_str(), 0777); mkdir(to.c_str(), 0777);
    write_file(game + "/kept.txt", "12345");
    write_file(game + "/gone.txt", "1"); unlink((game + "/gone.txt").c_str());
    write_file(game + "/again.txt", "1"); unlink((game + "/again.txt").c_str()); write_file(game + "/again.txt", "1234567");
    write_file(sub + "/gone too.txt", "1"); unlink((sub + "/gone too.txt").c_str());
    if (FILE *f = std::fopen(std::getenv("DEAD_ENTRIES_LOG"), "a")) {  // (and one without a name, as fsck leaves them)
        char real[4096];
        std::fprintf(f, "%s\t(none)\n", realpath(game.c_str(), real));
        std::fclose(f);
    }
    check(records(game) == 6, "the test's folder has three records of nothing (else this test shows nothing)");

    std::vector<std::string> names;
    check(names_in(game, names) && names.size() == 3, "the list: each file once, none that is gone");
    check(!names_in(root + "/no such folder", names) && names.empty(), "a folder that isn't there");
    long long items = 0;
    check(folder_size(game, items) == 5 + 7 && items == 4, "the folder's size and number of items");

    check(job_paste({game}, false, to) && job_end().empty(), "copying the folder ends without an error");
    check(there(to + "/game/kept.txt") && there(to + "/game/again.txt") && there(to + "/game/sub") &&
          !there(to + "/game/gone.txt"), "the copy is whole");
    if (symlink("nowhere", (game + "/link").c_str())) return 2;
    check(names_in(game, names) && names.size() == 4, "a link to nothing is there all the same");
    check(job_delete({game}) && job_end().empty(), "deleting the folder ends without an error");
    check(!there(game), "the folder is gone");
    check(job_delete({to + "/never there"}) && !job_end().empty(), "deleting what isn't there still says so");
    std::printf("fileops: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
