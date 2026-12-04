// pbctl: command-line client for paramBridge. Runs on the MPC (over SSH).
// MIT licence, see LICENSE in the repository root.
//
//   pbctl hello
//   pbctl tracks
//   pbctl params [filter]            pbctl params <track> plug [filter]
//   pbctl get  <track> <target> <param>
//   pbctl set  <track> <target> <param> <value>
//   pbctl ramp <track> <target> <param> <value> <ms> [lin|exp|log]
//   pbctl stop [<track> <target> <param>]
//
// Words with spaces are sent in quotes. The reply is printed as it comes; exit code 1 on "ERR".
// Socket: /run/paramBridge.sock, or $PARAMBRIDGE_SOCK.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

int main(int argc, char** argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: pbctl <hello|tracks|params|get|set|ramp|stop> ...\n");
        return 2;
    }
    const char* path = getenv("PARAMBRIDGE_SOCK");
    if (!path || !*path) path = "/run/paramBridge.sock";
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
    if (fd < 0 || connect(fd, (struct sockaddr*)&sa, sizeof sa) != 0) {
        fprintf(stderr, "pbctl: cannot connect to %s (is paramBridge loaded?)\n", path);
        return 2;
    }
    char line[2048];
    size_t n = 0;
    for (int i = 1; i < argc; ++i) {
        int q = strchr(argv[i], ' ') != NULL;
        int k = snprintf(line + n, sizeof line - n, "%s%s%s%s", i > 1 ? " " : "", q ? "\"" : "", argv[i], q ? "\"" : "");
        if (k < 0 || (size_t)k >= sizeof line - n) { fprintf(stderr, "pbctl: command too long\n"); return 2; }
        n += (size_t)k;
    }
    line[n++] = '\n';
    if (write(fd, line, n) != (ssize_t)n) return 2;

    // Read lines until one starts with OK, ERR or END.
    char buf[8192], cur[4096];
    size_t cl = 0;
    int err = 0;
    for (;;) {
        ssize_t k = read(fd, buf, sizeof buf);
        if (k <= 0) break;
        for (ssize_t i = 0; i < k; ++i) {
            if (buf[i] != '\n') { if (cl < sizeof cur - 1) cur[cl++] = buf[i]; continue; }
            cur[cl] = 0;
            puts(cur);
            int last = strncmp(cur, "OK", 2) == 0 || strncmp(cur, "ERR", 3) == 0 || strncmp(cur, "END", 3) == 0;
            if (strncmp(cur, "ERR", 3) == 0) err = 1;
            cl = 0;
            if (last) { close(fd); return err; }
        }
    }
    close(fd);
    return err ? 1 : 2;
}
