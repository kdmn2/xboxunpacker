#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <locale.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app.h"
#include "xu_archive.h"
#include "extract.h"
#include "name.h"
#include "scan.h"
#include "safefs.h"
#include "ui.h"
#include "util.h"

#define XU_VERSION "1.0.1"
#define DEFAULT_MAX_TOTAL (64ull * 1024ull * 1024ull * 1024ull)

typedef struct {
    const char *output;
    bool all;
    bool list;
    bool dry_run;
    bool recursive;
    bool quiet;
    bool verbose;
    ExistPolicy existing;
    const char *temp_dir;
    uint64_t max_total_bytes;
} Options;

static void on_signal(int sig)
{
    (void)sig;
    g_interrupted = 1;
}

static void install_signals(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);
    (void)sigaction(SIGHUP, &sa, NULL);
}

static void usage(FILE *out)
{
    fputs(
        "Usage: xboxunpacker [OPTIONS] [PATH...]\n"
        "\n"
        "Scan for original Xbox / Xbox 360 XDVDFS ISO images and ZIP, 7z or RAR\n"
        "archives that contain them, then extract each game into a folder named\n"
        "after its ISO file name.\n"
        "\n"
        "With no arguments, scan the current directory recursively and open an\n"
        "interactive checkbox picker.\n"
        "\n"
        "Options:\n"
        "  -o, --output DIR          parent directory for extracted games (default: .)\n"
        "  -a, --all, -y, --yes      select all candidates (non-interactive)\n"
        "  -l, --list                list discovered candidates and exit\n"
        "  -n, --dry-run             show planned output names without writing\n"
        "      --existing POLICY     error | skip | suffix (default: error)\n"
        "  -r, --recursive           recurse into subdirectories (default)\n"
        "      --no-recursive        do not descend into subdirectories\n"
        "      --temp-dir DIR        where to spool ISOs embedded in archives\n"
        "                            (default: the output directory)\n"
        "      --max-total-bytes N   extracted-size limit (default: 64 GiB; 0 = off)\n"
        "      --no-color            accepted for compatibility (output is plain)\n"
        "  -v, --verbose             show per-file progress\n"
        "  -q, --quiet               suppress warnings and the summary\n"
        "  -h, --help                show this help\n"
        "  -V, --version             show version\n"
        "\n"
        "Supported input:\n"
        "  XDVDFS images at base 0 and the standard XGD1/XGD2/XGD3 offsets;\n"
        "  ZIP, 7z and RAR (including RAR multi-volume when all parts are present).\n"
        "  Split ZIP/7z and encrypted archives are rejected.\n"
        "\n"
        "Exit status: 0 success, 1 one or more games failed, 2 usage error,\n"
        "             3 no candidates found, 130 cancelled or interrupted.\n",
        out);
}

static int parse_existing(const char *text, ExistPolicy *policy)
{
    if (strcmp(text, "error") == 0) {
        *policy = EXIST_ERROR;
        return 0;
    }
    if (strcmp(text, "skip") == 0) {
        *policy = EXIST_SKIP;
        return 0;
    }
    if (strcmp(text, "suffix") == 0) {
        *policy = EXIST_SUFFIX;
        return 0;
    }
    return -1;
}

static void print_candidate(const Candidate *c)
{
    char sizebuf[32];

    (void)format_size(c->size, sizebuf, sizeof(sizebuf));
    printf("[%s] %s (%s)", c->kind == CAND_ISO ? "ISO" : "ARCHIVE", c->path,
           sizebuf);
    if (!c->usable)
        printf("  [unusable: %s]", c->problem);
    printf("\n");
}

static int list_candidates(const CandidateList *list)
{
    size_t i;

    for (i = 0; i < list->count; i++)
        print_candidate(&list->items[i]);
    return 0;
}

static int plan_candidate(const Candidate *c, const Options *opt,
                          XErr *err)
{
    char name[XU_MAX_NAME + 1];

    if (!c->usable) {
        printf("%s -> skipped: %s\n", c->path, c->problem);
        return 1;
    }
    if (c->kind == CAND_ISO) {
        if (name_from_iso(c->path, name, sizeof(name), err) != 0) {
            fprintf(stderr, "error: %s: %s\n", c->path, err->msg);
            return -1;
        }
        printf("%s -> %s/%s (ISO)\n", c->path, opt->output, name);
        return 0;
    }
    {
        ArchiveInfo info;
        size_t i;
        int rc = archive_inspect(c, &info, NULL, err);

        if (rc != 0) {
            fprintf(stderr, "error: %s: %s\n", c->path, err->msg);
            return -1;
        }
        if (info.n_iso > 0) {
            for (i = 0; i < info.n_iso; i++) {
                if (name_from_member(info.iso_members[i], name, sizeof(name),
                                     err) != 0) {
                    fprintf(stderr, "error: %s: %s\n", c->path, err->msg);
                    archive_info_free(&info);
                    return -1;
                }
                printf("%s[%s] -> %s/%s (ISO)\n", c->path,
                       info.iso_members[i], opt->output, name);
            }
        } else {
            if (name_from_archive(c->path, name, sizeof(name), err) != 0) {
                fprintf(stderr, "error: %s: %s\n", c->path, err->msg);
                archive_info_free(&info);
                return -1;
            }
            printf("%s -> %s/%s (loose archive)\n", c->path, opt->output,
                   name);
        }
        archive_info_free(&info);
        return 0;
    }
}

static int dry_run(const CandidateList *list, const Options *opt)
{
    size_t i;
    unsigned int bad = 0;
    XErr err;

    for (i = 0; i < list->count; i++) {
        int rc;

        xerr_clear(&err);
        rc = plan_candidate(&list->items[i], opt, &err);
        if (rc < 0)
            bad++;
    }
    return bad == 0 ? 0 : 1;
}

static int open_iso(const char *path, int *fd_out, uint64_t *size_out,
                    XErr *err)
{
    struct stat st;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);

    if (fd < 0) {
        xerr_set(err, "cannot open image: %s", strerror(errno));
        return -1;
    }
    if (fstat(fd, &st) != 0) {
        xerr_set(err, "cannot stat image: %s", strerror(errno));
        close(fd);
        return -1;
    }
    if (!S_ISREG(st.st_mode)) {
        xerr_set(err, "image is not a regular file");
        close(fd);
        return -1;
    }
    *fd_out = fd;
    *size_out = (uint64_t)st.st_size;
    return 0;
}

static int process_iso(const Candidate *c, const ExtractCtx *ctx, Stats *stats,
                       XErr *err)
{
    char name[XU_MAX_NAME + 1];
    char sizebuf[32];
    int fd;
    uint64_t size;
    int rc;

    if (name_from_iso(c->path, name, sizeof(name), err) != 0)
        return -1;
    if (open_iso(c->path, &fd, &size, err) != 0)
        return -1;
    progress_note(ctx->progress, "Extracting %s -> %s (%s) ...", c->path,
                  name, format_size(size, sizebuf, sizeof(sizebuf)));
    rc = extract_iso_fd(fd, size, name, ctx, err);
    close(fd);
    if (rc == 0)
        stats->ok++;
    else if (rc == 1)
        stats->skipped++;
    return rc;
}

static void process_candidates(const CandidateList *list, const bool *selected,
                               const Options *opt, Progress *progress,
                               Stats *stats)
{
    int parent_fd = -1;
    ExtractCtx ctx;
    size_t i;
    XErr err;

    memset(&ctx, 0, sizeof(ctx));
    memset(stats, 0, sizeof(*stats));

    if (mkdir_p(opt->output, &err) != 0) {
        fprintf(stderr, "error: %s\n", err.msg);
        stats->failed++;
        return;
    }
    if (dest_parent_open(opt->output, &parent_fd, &err) != 0) {
        fprintf(stderr, "error: %s\n", err.msg);
        stats->failed++;
        return;
    }
    if (opt->temp_dir != NULL) {
        if (mkdir_p(opt->temp_dir, &err) != 0) {
            fprintf(stderr, "error: %s\n", err.msg);
            close(parent_fd);
            stats->failed++;
            return;
        }
    }
    ctx.parent_fd = parent_fd;
    ctx.parent_path = opt->output;
    ctx.temp_dir = opt->temp_dir;
    ctx.existing = opt->existing;
    ctx.progress = progress;
    ctx.verbose = opt->verbose;
    ctx.quiet = opt->quiet;
    ctx.max_total_bytes = opt->max_total_bytes;

    for (i = 0; i < list->count; i++) {
        const Candidate *c = &list->items[i];
        unsigned int before_failed;
        int rc;

        if (selected != NULL && !selected[i])
            continue;
        if (g_interrupted)
            break;
        if (!c->usable) {
            fprintf(stderr, "error: %s: %s\n", c->path, c->problem);
            stats->failed++;
            continue;
        }
        xerr_clear(&err);
        before_failed = stats->failed;
        if (c->kind == CAND_ISO) {
            rc = process_iso(c, &ctx, stats, &err);
            if (rc < 0)
                stats->failed++;
        } else {
            rc = archive_extract(c, &ctx, stats, &err);
            /*
             * archive_extract() accounts for per-member failures itself.
             * A failure before it reaches any member (e.g. reopening the
             * archive) must still be counted, even when an earlier member
             * was skipped.
             */
            if (rc != 0 && stats->failed == before_failed)
                stats->failed++;
        }
        if (rc < 0) {
            fprintf(stderr, "error: %s: %s\n", c->path,
                    err.msg[0] != '\0' ? err.msg : "extraction failed");
        } else if (rc == 0 && opt->verbose && !opt->quiet) {
            fprintf(stderr, "done: %s\n", c->path);
        }
        if (g_interrupted)
            break;
    }
    close(parent_fd);
}

int main(int argc, char **argv)
{
    static const struct option long_opts[] = {
        {"output", required_argument, NULL, 'o'},
        {"all", no_argument, NULL, 'a'},
        {"yes", no_argument, NULL, 'y'},
        {"list", no_argument, NULL, 'l'},
        {"dry-run", no_argument, NULL, 'n'},
        {"existing", required_argument, NULL, 'E'},
        {"recursive", no_argument, NULL, 'r'},
        {"no-recursive", no_argument, NULL, 1000},
        {"temp-dir", required_argument, NULL, 1001},
        {"max-total-bytes", required_argument, NULL, 1002},
        {"no-color", no_argument, NULL, 1003},
        {"verbose", no_argument, NULL, 'v'},
        {"quiet", no_argument, NULL, 'q'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0}
    };
    Options opt;
    CandidateList list;
    Progress progress;
    bool *selected = NULL;
    XErr err;
    int c;
    int exit_code = 0;
    size_t i;

    memset(&opt, 0, sizeof(opt));
    opt.output = ".";
    opt.recursive = true;
    opt.existing = EXIST_ERROR;
    opt.max_total_bytes = DEFAULT_MAX_TOTAL;

    (void)setlocale(LC_CTYPE, "C.UTF-8");
    install_signals();

    while ((c = getopt_long(argc, argv, "o:aylnrEvqhV", long_opts, NULL)) !=
           -1) {
        switch (c) {
        case 'o':
            opt.output = optarg;
            break;
        case 'a':
        case 'y':
            opt.all = true;
            break;
        case 'l':
            opt.list = true;
            break;
        case 'n':
            opt.dry_run = true;
            break;
        case 'E':
            if (parse_existing(optarg, &opt.existing) != 0) {
                fprintf(stderr, "error: invalid --existing value '%s'\n",
                        optarg);
                return 2;
            }
            break;
        case 'r':
            opt.recursive = true;
            break;
        case 1000:
            opt.recursive = false;
            break;
        case 1001:
            opt.temp_dir = optarg;
            break;
        case 1002:
            if (!parse_uint64(optarg, &opt.max_total_bytes)) {
                fprintf(stderr, "error: invalid --max-total-bytes value '%s'\n",
                        optarg);
                return 2;
            }
            break;
        case 1003:
            break;
        case 'v':
            opt.verbose = true;
            break;
        case 'q':
            opt.quiet = true;
            break;
        case 'h':
            usage(stdout);
            return 0;
        case 'V':
            printf("xboxunpacker %s\n", XU_VERSION);
            return 0;
        default:
            usage(stderr);
            return 2;
        }
    }
    if (opt.quiet)
        opt.verbose = false;
    if (opt.list && opt.dry_run) {
        fprintf(stderr, "error: --list and --dry-run are mutually exclusive\n");
        return 2;
    }

    progress_init(&progress, opt.quiet, opt.verbose);

    xerr_clear(&err);
    if (optind < argc) {
        for (i = (size_t)optind; i < (size_t)argc; i++)
            progress_note(&progress, "Scanning %s ...", argv[i]);
        if (scan_paths(argv + optind, (size_t)(argc - optind), opt.recursive,
                       &list, &err) != 0) {
            progress_finish(&progress);
            fprintf(stderr, "error: %s\n", err.msg);
            return 2;
        }
    } else {
        progress_note(&progress, "Scanning . ...");
        if (scan_cwd(opt.recursive, &list, &err) != 0) {
            progress_finish(&progress);
            fprintf(stderr, "error: %s\n", err.msg);
            return 2;
        }
    }
    progress_note(&progress, "Scan complete: %zu candidate(s) in %.1fs.",
                  list.count, progress_elapsed(&progress));

    if (list.count == 0) {
        if (!opt.quiet)
            fprintf(stderr, "No Xbox ISO images or supported archives found.\n");
        progress_finish(&progress);
        candidates_free(&list);
        return 3;
    }

    if (opt.list) {
        progress_finish(&progress);
        list_candidates(&list);
        candidates_free(&list);
        return 0;
    }
    if (opt.dry_run) {
        exit_code = dry_run(&list, &opt);
        progress_finish(&progress);
        candidates_free(&list);
        return exit_code;
    }

    if (optind == argc && !opt.all) {
        int rc;
        bool *chosen = NULL;

        rc = ui_select(&list, &chosen, &err);
        if (rc < 0) {
            fprintf(stderr, "error: %s\n", err.msg);
            candidates_free(&list);
            return 2;
        }
        if (rc != 0) {
            if (!opt.quiet)
                fprintf(stderr, "Cancelled.\n");
            candidates_free(&list);
            return 130;
        }
        selected = chosen;
    } else if (optind == argc && opt.all) {
        selected = xcalloc(list.count, sizeof(selected[0]));
        for (i = 0; i < list.count; i++)
            selected[i] = true;
    } else {
        selected = xcalloc(list.count, sizeof(selected[0]));
        for (i = 0; i < list.count; i++)
            selected[i] = true;
    }

    {
        Stats stats;
        process_candidates(&list, selected, &opt, &progress, &stats);
        progress_note(&progress,
                      "Complete: %u extracted, %u skipped, %u failed in %.1fs.",
                      stats.ok, stats.skipped, stats.failed,
                      progress_elapsed(&progress));
        progress_finish(&progress);
        if (!opt.quiet) {
            printf("Extracted %u game(s), skipped %u, failed %u.\n",
                   stats.ok, stats.skipped, stats.failed);
        }
        if (g_interrupted) {
            if (!opt.quiet)
                fprintf(stderr, "Interrupted; partial output was removed.\n");
            exit_code = 130;
        } else if (stats.failed > 0) {
            exit_code = 1;
        } else {
            exit_code = 0;
        }
    }

    free(selected);
    candidates_free(&list);
    return exit_code;
}