#include <stdio.h>
#include <string.h>

#include <nx/version.h>

#define NX_CTL_EXIT_OK 0
#define NX_CTL_EXIT_NOT_IMPLEMENTED 1
#define NX_CTL_EXIT_USAGE 2

static void print_usage(FILE *out)
{
    fputs("Usage: nx-ctl [--version] [--help]\n", out);
    fputs("\nP0 scaffold only. No IPC client or management command is implemented yet.\n", out);
}

static void print_version(void)
{
    printf("nx-ctl %s (%s)\n", nx_version_string(), nx_build_type_string());
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--version") == 0) {
            print_version();
            return NX_CTL_EXIT_OK;
        }
        if (strcmp(argv[i], "--help") == 0) {
            print_usage(stdout);
            return NX_CTL_EXIT_OK;
        }

        fprintf(stderr, "nx-ctl: unknown argument: %s\n", argv[i]);
        print_usage(stderr);
        return NX_CTL_EXIT_USAGE;
    }

    print_usage(stdout);
    return NX_CTL_EXIT_NOT_IMPLEMENTED;
}
