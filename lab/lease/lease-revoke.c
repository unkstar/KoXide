/* lease-revoke —— 让原 master 强制收回 lease，观察 X server 行为 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
int main(void) {
    int s = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa)); sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, "/opt/panel/lease.sock", sizeof(sa.sun_path) - 1);
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("connect"); return 1; }
    if (write(s, "REVOKE\n", 7) < 0) { perror("write"); return 1; }
    char buf[16] = {0};
    ssize_t n = read(s, buf, sizeof(buf) - 1);
    printf("reply n=%zd %s", n, buf);
    close(s);
    return 0;
}