/* penguin: launcher (default) and command-line tools (--cli). */
#include "core/fs.h"
#include "core/log.h"
#include "core/paths.h"
#include "launcher/launcher.h"

#include <SDL3/SDL_main.h>
#include <stdio.h>
#include <string.h>

#if defined(_WIN32) && !defined(PEN_CONSOLE)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
/* penguin.exe uses the WINDOWS subsystem (no console window behind the launcher); for --cli it
   reattaches to the parent console. penguin-cli.exe is a console program and doesn't need this.
   (From SBPC.) */
static void attach_console(void)
{
    /* output that already goes somewhere (a pipe or a file) stays there */
    if (GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) != FILE_TYPE_UNKNOWN)
        return;
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE *f;
        (void)freopen_s(&f, "CONOUT$", "w", stdout);
        (void)freopen_s(&f, "CONOUT$", "w", stderr);
    }
}
#else
static void attach_console(void) {}
#endif

static void usage(void)
{
    printf("penguin %s - Prinny 1 and 2 PC recompilation\n\n"
           "usage: penguin [options]                 open the launcher\n"
           "       penguin [options] --cli <cmd>     command-line tools (penguin --cli help)\n\n"
           "options:\n"
           "  --portable          keep settings/logs in ./data next to the executable\n"
           "  --data <folder>     keep settings, logs and built games in that folder (default: the\n"
           "                      RECOMPLAUNCHER_DATA variable, when set; it wins over --portable)\n"
           "  --play=<game>       play prinny1 or prinny2 as `--cli prepare` set it up, without the launcher\n"
           "                      (or a version by its id, as the launcher does: --play <id>)\n"
           "  --trace=<list>      detailed logs: core,files,launcher,cpu,gpu,audio,input,hos,ipc,all\n"
           "  --verbose           debug-level logging\n",
           PEN_VERSION_STRING);
}

int main(int argc, char **argv)
{
    bool portable = false, cli = false, verbose = false;
    const char *traces = NULL, *data = NULL, *play = NULL;
    int cli_index = argc, rc;

    for (int i = 1; i < argc; i++)   /* the command line wants its output in the console */
        if (strcmp(argv[i], "--cli") == 0 || strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) attach_console();

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--portable") == 0) portable = true;
        else if (strcmp(argv[i], "--verbose") == 0) verbose = true;
        else if (strcmp(argv[i], "--data") == 0 && i + 1 < argc) data = argv[++i];
        else if (strncmp(argv[i], "--data=", 7) == 0) data = argv[i] + 7;
        else if (strncmp(argv[i], "--trace=", 8) == 0) traces = argv[i] + 8;
        else if (strncmp(argv[i], "--play=", 7) == 0) play = argv[i] + 7;
        else if (strcmp(argv[i], "--play") == 0 && i + 1 < argc) play = argv[++i];   /* the launcher's: --play <version id> */
        else if (strcmp(argv[i], "--from-launcher") == 0) launcher_set_from_launcher(true);   /* Restart from a game our launcher started */
        else if (strcmp(argv[i], "--cli") == 0) { cli = true; cli_index = i + 1; break; }
        else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage();
            return 0;
        } else {
            fprintf(stderr, "unknown option: %s\n\n", argv[i]);
            usage();
            return 2;
        }
    }

    launcher_remember_args(portable, data);
    launcher_remember_argv(argc, argv);
    if (!paths_init(portable, data)) {
        fprintf(stderr, "could not create the data folder\n");
        return 1;
    }
    if (!log_open(paths_log_dir()))
        fprintf(stderr, "warning: could not open log files in %s\n", paths_log_dir());
    if (verbose)
        log_set_level(LOG_DEBUG);
    if (traces && !log_enable_traces(traces))
        LOGW(SUB_CORE, "unknown subsystem in --trace=%s", traces);
    LOGI(SUB_CORE, "penguin %s starting (data=%s%s)", PEN_VERSION_STRING, paths_data_dir(),
         paths_is_portable() ? ", portable" : "");

    if (cli) {
        rc = launcher_cli(argc - cli_index, argv + cli_index);
    } else if (play) {   /* RecompLauncher's Play: straight into the game its setup step prepared */
        rc = launcher_play_title(play);
    } else {
        rc = launcher_gui();
    }

    LOGI(SUB_CORE, "exit %d", rc);
    log_close();
    return rc;
}
