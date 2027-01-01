// The shipped source itself, so the test cannot drift from what Linux builds.
#include "../linux/handover.c"

// Every function returns 0, or the number of the line whose check failed.
#define CHECK(ok) do { if (!(ok)) return __LINE__; } while (0)

static bool next_is(SpatterHandover *h, int fd, const char *want) {
    char *path = NULL;
    bool ok = spatter_handover_next(h, fd, &path) && (want ? path && strcmp(path, want) == 0 : !path);
    free(path);
    return ok;
}

int32_t handover_messages(void) {
    char base[] = "/tmp/spatter-handover-XXXXXX", dir[64], file[128], real[PATH_MAX];
    CHECK(mkdtemp(base));
    snprintf(dir, sizeof(dir), "%s/app", base);
    CHECK(!spatter_handover_send(dir, "/x.png", 0));  // nobody is running
    int fd = spatter_handover_open(dir);
    CHECK(fd >= 0);
    snprintf(file, sizeof(file), "%s/a b \xc3\xbc.png", base);
    int made = open(file, O_CREAT | O_WRONLY, 0600);
    CHECK(made >= 0 && realpath(file, real));
    close(made);

    SpatterHandover h = { .len = 0 };
    CHECK(spatter_handover_send(dir, file, 0) && spatter_handover_send(dir, NULL, 0) && spatter_handover_send(dir, "/gone.png", 0));
    CHECK(spatter_handover_send(dir, "gone.png", 0));
    CHECK(next_is(&h, fd, real) && next_is(&h, fd, NULL) && next_is(&h, fd, "/gone.png"));
    char here[PATH_MAX], want[PATH_MAX + 16];
    CHECK(getcwd(here, sizeof(here)));
    snprintf(want, sizeof(want), "%s/gone.png", here);
    CHECK(next_is(&h, fd, want));

    // Too long to arrive in one piece: refused, not cut.
    static char longer[SPATTER_HANDOVER_MAX + 2];
    memset(longer, 'a', sizeof(longer) - 1);
    longer[0] = '/';
    CHECK(!spatter_handover_send(dir, longer, 0));
    // What this app never sends is dropped, and what follows still arrives.
    CHECK(write(fd, "-rf\0/ok.png", 12) == 12);
    CHECK(next_is(&h, fd, "/ok.png"));

    char *path = NULL;
    CHECK(!spatter_handover_next(&h, fd, &path) && !path);
    spatter_handover_close(dir, fd);
    CHECK(!spatter_handover_send(dir, file, 0));
    unlink(file); rmdir(dir); rmdir(base);
    return 0;
}

// Neither side uses a folder or a pipe that somebody else could have prepared.
int32_t handover_private(void) {
    char base[] = "/tmp/spatter-handover-XXXXXX", dir[64], link_dir[64], name[96];
    CHECK(mkdtemp(base));
    snprintf(dir, sizeof(dir), "%s/app", base);
    snprintf(link_dir, sizeof(link_dir), "%s/link", base);
    snprintf(name, sizeof(name), "%s/open", dir);
    CHECK(mkdir(dir, 0700) == 0 && symlink(dir, link_dir) == 0);
    CHECK(spatter_handover_open(link_dir) < 0);
    CHECK(chmod(dir, 0755) == 0 && spatter_handover_open(dir) < 0);
    CHECK(chmod(dir, 0700) == 0);
    int plain = open(name, O_CREAT | O_RDWR, 0600);
    CHECK(plain >= 0 && !spatter_handover_send(dir, "/x.png", 0));
    struct stat st;
    CHECK(fstat(plain, &st) == 0 && st.st_size == 0);  // an ordinary file gets nothing
    close(plain);
    int fd = spatter_handover_open(dir);  // and is replaced by the pipe
    CHECK(fd >= 0 && fchmod(fd, 0666) == 0 && !spatter_handover_send(dir, "/x.png", 0));
    spatter_handover_close(dir, fd);
    unlink(link_dir); rmdir(dir); rmdir(base);
    return 0;
}
